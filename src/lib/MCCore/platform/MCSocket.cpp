// Built without the precompiled header (see MCCore.vcxproj and MCSocket.h): the system socket headers must not meet
// the game's Win32 stand-ins.

#include "platform/MCSocket.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#include <vector>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace
{
#ifdef _WIN32
    using NativeSocket = SOCKET;
    constexpr NativeSocket NativeInvalid = INVALID_SOCKET;

    /// <summary>Whether the last call failed only because it would have blocked.</summary>
    bool WouldBlock()
    {
        const int error = WSAGetLastError();
        return error == WSAEWOULDBLOCK || error == WSAEINPROGRESS || error == WSAEALREADY;
    }

    void CloseNative(NativeSocket socket)
    {
        closesocket(socket);
    }

    bool SetNonBlocking(NativeSocket socket)
    {
        u_long enable = 1;
        return ioctlsocket(socket, FIONBIO, &enable) == 0;
    }
#else
    using NativeSocket = int;
    constexpr NativeSocket NativeInvalid = -1;

    bool WouldBlock()
    {
        return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS;
    }

    void CloseNative(NativeSocket socket)
    {
        close(socket);
    }

    bool SetNonBlocking(NativeSocket socket)
    {
        const int flags = fcntl(socket, F_GETFL, 0);
        return flags >= 0 && fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
    }
#endif

    NativeSocket ToNative(MCSocket::Handle handle)
    {
        return static_cast<NativeSocket>(handle);
    }

    MCSocket::Handle FromNative(NativeSocket socket)
    {
        return socket == NativeInvalid ? MCSocket::InvalidHandle : static_cast<MCSocket::Handle>(socket);
    }

    sockaddr_in ToSockaddr(const MCSocket::Address& address)
    {
        sockaddr_in result{};
        result.sin_family = AF_INET;
        result.sin_addr.s_addr = htonl(address.Ip);
        result.sin_port = htons(address.Port);
        return result;
    }

    MCSocket::Address FromSockaddr(const sockaddr_in& address)
    {
        return MCSocket::Address{ntohl(address.sin_addr.s_addr), ntohs(address.sin_port)};
    }

    /// <summary>The TCP option for the quiet seconds before keep-alive's first question (macOS's own name).</summary>
#ifdef TCP_KEEPIDLE
    constexpr int KeepIdleOption = TCP_KEEPIDLE;
#else
    constexpr int KeepIdleOption = TCP_KEEPALIVE;
#endif

    /// <summary>
    /// The TCP option for the seconds sent data may go unacknowledged (macOS's and Windows'; -1 where there is none,
    /// and the system's own retransmission limit stands).
    /// </summary>
#if defined(TCP_RXT_CONNDROPTIME)
    constexpr int DropOption = TCP_RXT_CONNDROPTIME;
#elif defined(TCP_MAXRT)
    constexpr int DropOption = TCP_MAXRT;
#else
    constexpr int DropOption = -1;
#endif

    /// <summary>
    /// Sets the whole-number option <paramref name="name"/> of <paramref name="level"/>. A system without it keeps its
    /// own value: the socket works as before.
    /// </summary>
    void SetOption(NativeSocket socket, int level, int name, int value)
    {
        setsockopt(socket, level, name, reinterpret_cast<const char*>(&value), sizeof(value));
    }

    /// <summary>The whole-number option <paramref name="name"/> of <paramref name="level"/>, if reported.</summary>
    std::optional<int> OptionOf(NativeSocket socket, int level, int name)
    {
        int value = 0;
        socklen_t size = sizeof(value);

        if (getsockopt(socket, level, name, reinterpret_cast<char*>(&value), &size) != 0)
        {
            return std::nullopt;
        }

        return value;
    }

    /// <summary>
    /// Port-only (Redux HD): how the non-blocking connection <paramref name="socket"/> stands, waiting up to
    /// <paramref name="waitMs"/> milliseconds for it to be made or to fail (0: not at all).
    /// </summary>
    MCSocket::Connection ConnectionOf(NativeSocket socket, int waitMs)
    {
#ifdef _WIN32
        // Winsock says a connection failed among the sockets with exceptions, never the writable ones (and WSAPoll
        // missed failures before Windows 10's 2004 update), so select asks for both.
        fd_set writable;
        fd_set failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(socket, &writable);
        FD_SET(socket, &failed);
        timeval wait{waitMs / 1000, (waitMs % 1000) * 1000};
        const int ready = select(0, nullptr, &writable, &failed, &wait);

        if (ready < 0 || (ready > 0 && FD_ISSET(socket, &failed)))
        {
            return MCSocket::Connection::Failed;
        }
#else
        pollfd poller{socket, POLLOUT, 0};
        const int ready = poll(&poller, 1, waitMs);

        if (ready < 0)
        {
            return errno == EINTR ? MCSocket::Connection::Pending : MCSocket::Connection::Failed;
        }
#endif

        if (ready == 0)
        {
            return MCSocket::Connection::Pending;
        }

        // Writable, or failed (POLLERR, POLLHUP): the connection's own error says which.
        return OptionOf(socket, SOL_SOCKET, SO_ERROR).value_or(-1) == 0 ? MCSocket::Connection::Made
                                                                        : MCSocket::Connection::Failed;
    }

    /// <summary>The connections a listener holds until they're accepted.</summary>
    constexpr int ListenBacklog = 8;
    /// <summary>
    /// Port-only (Redux HD): the system's ports of each kind a pair of ports is first asked on (as keploy's DNS port
    /// picker asks), and the ports then drawn at random from a range before every one in it is tried.
    /// </summary>
    constexpr int SystemPicks = 8;
    constexpr int PortDraws = 32;
    /// <summary>Port-only (Redux HD): the dynamic ports (IANA's; Windows' and macOS's own), searched first.</summary>
    constexpr int DynamicPortFirst = 49152;
    constexpr int DynamicPortLast = 65535;
    /// <summary>Port-only (Redux HD): the lowest port searched after the dynamic ones (as keploy's picker).</summary>
    constexpr int LowPortFirst = 16384;

    /// <summary>How a socket takes its port.</summary>
    enum class MCTake
    {
        /// <summary>As the system allows by default.</summary>
        Plain,
        /// <summary>
        /// Even while its last connections wait out TIME_WAIT: SO_REUSEADDR outside Windows (which binds then anyway,
        /// and whose SO_REUSEADDR would let another program take the port).
        /// </summary>
        Reusing,
        /// <summary>
        /// Port-only (Redux HD): only a port no other socket of the kind holds on any address, kept from others.
        /// Windows lets a socket on 127.0.0.1 take a port another program's socket holds on every address (and the
        /// connections made to it there), SO_EXCLUSIVEADDRUSE or not, but refuses an exclusive socket on every address
        /// beside any other, so such a socket tries the port first (the runners' probe, 5 Dec). macOS and Linux refuse
        /// a plain bind either way; macOS's SO_REUSEADDR would allow it.
        /// </summary>
        Alone,
    };

#ifdef _WIN32
    /// <summary>Port-only (Redux HD): whether no socket of the kind holds <paramref name="port"/> anywhere.</summary>
    bool FreeOnEveryAddress(int type, int protocol, uint16_t port)
    {
        const NativeSocket probe = ::socket(AF_INET, type, protocol);

        if (probe == NativeInvalid)
        {
            return false;
        }

        SetOption(probe, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
        const sockaddr_in any = ToSockaddr(MCSocket::Address{0, port});
        const bool free = bind(probe, reinterpret_cast<const sockaddr*>(&any), sizeof(any)) == 0;
        CloseNative(probe);
        return free;
    }
#endif

    /// <summary>
    /// Binds <paramref name="socket"/>, of <paramref name="type"/> and <paramref name="protocol"/>, to
    /// <paramref name="ip"/>:<paramref name="port"/> (host order) as <paramref name="take"/> says.
    /// </summary>
    bool BindAs(NativeSocket socket, [[maybe_unused]] int type, [[maybe_unused]] int protocol, uint32_t ip,
                uint16_t port, MCTake take)
    {
#ifdef _WIN32
        if (take == MCTake::Alone)
        {
            // A socket on every address checks the port itself; one asking the system for a port is given a free one.
            if (ip != 0 && port != 0 && !FreeOnEveryAddress(type, protocol, port))
            {
                return false;
            }

            SetOption(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, 1);
        }
#else
        if (take == MCTake::Reusing)
        {
            SetOption(socket, SOL_SOCKET, SO_REUSEADDR, 1);
        }
#endif

        const sockaddr_in local = ToSockaddr(MCSocket::Address{ip, port});
        return bind(socket, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == 0;
    }

    /// <summary>
    /// A non-blocking TCP socket listening on <paramref name="ip"/>:<paramref name="port"/> (host order), taken as
    /// <paramref name="take"/> says, or none.
    /// </summary>
    NativeSocket ListenNative(uint32_t ip, uint16_t port, MCTake take)
    {
        const NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

        if (socket == NativeInvalid)
        {
            return NativeInvalid;
        }

        if (!BindAs(socket, SOCK_STREAM, IPPROTO_TCP, ip, port, take) || listen(socket, ListenBacklog) != 0 ||
            !SetNonBlocking(socket))
        {
            CloseNative(socket);
            return NativeInvalid;
        }

        return socket;
    }

    /// <summary>
    /// A non-blocking UDP socket that may broadcast, on <paramref name="ip"/>:<paramref name="port"/> (host order),
    /// taken as <paramref name="take"/> says, or none.
    /// </summary>
    NativeSocket OpenUdpNative(uint32_t ip, uint16_t port, MCTake take)
    {
        const NativeSocket socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

        if (socket == NativeInvalid)
        {
            return NativeInvalid;
        }

        SetOption(socket, SOL_SOCKET, SO_BROADCAST, 1);

        if (!BindAs(socket, SOCK_DGRAM, IPPROTO_UDP, ip, port, take) || !SetNonBlocking(socket))
        {
            CloseNative(socket);
            return NativeInvalid;
        }

        return socket;
    }

    /// <summary>Port-only (Redux HD): a pair's TCP listener (<see cref="MCTake::Alone"/>).</summary>
    NativeSocket ListenAlone(uint32_t ip, uint16_t port)
    {
        return ListenNative(ip, port, MCTake::Alone);
    }

    /// <summary>Port-only (Redux HD): a pair's UDP socket (<see cref="MCTake::Alone"/>).</summary>
    NativeSocket OpenUdpAlone(uint32_t ip, uint16_t port)
    {
        return OpenUdpNative(ip, port, MCTake::Alone);
    }

    /// <summary>The port <paramref name="socket"/> is bound to, or 0.</summary>
    uint16_t PortOf(NativeSocket socket)
    {
        sockaddr_in local{};
        socklen_t localSize = sizeof(local);

        if (getsockname(socket, reinterpret_cast<sockaddr*>(&local), &localSize) != 0)
        {
            return 0;
        }

        return ntohs(local.sin_port);
    }

    using MCPortPair = MCSocketTransport::MCPortPair;
    using MCOpenNative = NativeSocket (*)(uint32_t ip, uint16_t port);

    /// <summary>Port-only (Redux HD): TCP listening and UDP on <paramref name="port"/>, or neither.</summary>
    std::optional<MCPortPair> PairOn(uint32_t ip, uint16_t port)
    {
        const NativeSocket listener = ListenAlone(ip, port);

        if (listener == NativeInvalid)
        {
            return std::nullopt;
        }

        const NativeSocket udp = OpenUdpAlone(ip, port);

        if (udp == NativeInvalid)
        {
            CloseNative(listener);
            return std::nullopt;
        }

        return MCPortPair{FromNative(listener), FromNative(udp), port};
    }

    /// <summary>
    /// Port-only (Redux HD): the system's free ports for TCP (<paramref name="tcpFirst"/>) or UDP, each with the other
    /// tried beside it. Windows gives each kind's ports out in order, so a pick the other refuses goes in
    /// <paramref name="refused"/>, held until the search ends.
    /// </summary>
    std::optional<MCPortPair> PairOnSystemPorts(uint32_t ip, bool tcpFirst, std::vector<NativeSocket>& refused)
    {
        const MCOpenNative first = tcpFirst ? ListenAlone : OpenUdpAlone;
        const MCOpenNative beside = tcpFirst ? OpenUdpAlone : ListenAlone;

        for (int pick = 0; pick < SystemPicks; pick++)
        {
            const NativeSocket picked = first(ip, 0);
            const uint16_t port = picked == NativeInvalid ? uint16_t{0} : PortOf(picked);

            if (port == 0)
            {
                // The system has no port of the kind to give.
                if (picked != NativeInvalid)
                {
                    CloseNative(picked);
                }

                return std::nullopt;
            }

            const NativeSocket other = beside(ip, port);

            if (other != NativeInvalid)
            {
                return tcpFirst ? MCPortPair{FromNative(picked), FromNative(other), port}
                                : MCPortPair{FromNative(other), FromNative(picked), port};
            }

            refused.push_back(picked);
        }

        return std::nullopt;
    }

    /// <summary>
    /// Port-only (Redux HD): a pair on ports drawn at random from <paramref name="first"/> to <paramref name="last"/>,
    /// then on every one of them from a random start.
    /// </summary>
    std::optional<MCPortPair> PairInRange(uint32_t ip, int first, int last, std::minstd_rand& random)
    {
        std::uniform_int_distribution<int> draw(first, last);

        for (int drawn = 0; drawn < PortDraws; drawn++)
        {
            if (auto pair = PairOn(ip, static_cast<uint16_t>(draw(random))))
            {
                return pair;
            }
        }

        const int count = last - first + 1;
        const int start = draw(random) - first;

        for (int step = 0; step < count; step++)
        {
            if (auto pair = PairOn(ip, static_cast<uint16_t>(first + (start + step) % count)))
            {
                return pair;
            }
        }

        return std::nullopt;
    }
}

namespace MCSocket
{
    std::string ToString(const Address& address)
    {
        return std::to_string((address.Ip >> 24) & 0xff) + "." + std::to_string((address.Ip >> 16) & 0xff) + "." +
               std::to_string((address.Ip >> 8) & 0xff) + "." + std::to_string(address.Ip & 0xff) + ":" +
               std::to_string(address.Port);
    }
}

bool MCSocketTransport::Startup()
{
#ifdef _WIN32
    static std::once_flag once;
    static bool started = false;
    std::call_once(once,
                   []
                   {
                       WSADATA data{};
                       started = WSAStartup(MAKEWORD(2, 2), &data) == 0;
                   });
    return started;
#else
    return true;
#endif
}

std::optional<uint32_t> MCSocketTransport::Resolve(std::string_view host)
{
    if (host.empty() || !Startup())
    {
        return std::nullopt;
    }

    const std::string name(host);
    in_addr numeric{};

    if (inet_pton(AF_INET, name.c_str(), &numeric) == 1)
    {
        return ntohl(numeric.s_addr);
    }

    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* results = nullptr;

    if (getaddrinfo(name.c_str(), nullptr, &hints, &results) != 0 || results == nullptr)
    {
        return std::nullopt;
    }

    const uint32_t ip = ntohl(reinterpret_cast<sockaddr_in*>(results->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(results);
    return ip;
}

MCSocket::Handle MCSocketTransport::ListenTcp(uint16_t port)
{
    return ListenTcpOn(0, port);
}

MCSocket::Handle MCSocketTransport::ListenTcpOn(uint32_t ip, uint16_t port)
{
    // Port (personal): a host starting again on its port (a restart into an update, network/MCLobbyUpdate.h) takes it
    // while its last run's links wait out TIME_WAIT, which would refuse the bind for half a minute. (Windows binds
    // then anyway, and its SO_REUSEADDR would let another program take the port.)
    return Startup() ? FromNative(ListenNative(ip, port, MCTake::Reusing)) : MCSocket::InvalidHandle;
}

std::optional<MCSocketTransport::MCPortPair> MCSocketTransport::ListenTcpAndUdpOn(uint32_t ip)
{
    if (!Startup())
    {
        return std::nullopt;
    }

    // The system's TCP ports first, as MCO's helper takes them, then its UDP ports.
    std::vector<NativeSocket> refused;
    std::optional<MCPortPair> pair = PairOnSystemPorts(ip, true, refused);

    if (!pair)
    {
        pair = PairOnSystemPorts(ip, false, refused);
    }

    for (const NativeSocket socket : refused)
    {
        CloseNative(socket);
    }

    std::minstd_rand random{std::random_device{}()};

    if (!pair)
    {
        pair = PairInRange(ip, DynamicPortFirst, DynamicPortLast, random);
    }

    if (!pair)
    {
        pair = PairInRange(ip, LowPortFirst, DynamicPortFirst - 1, random);
    }

    return pair;
}

MCSocket::Handle MCSocketTransport::AcceptTcp(MCSocket::Handle listener, MCSocket::Address& from)
{
    sockaddr_in remote{};
    socklen_t remoteSize = sizeof(remote);
    const NativeSocket socket = accept(ToNative(listener), reinterpret_cast<sockaddr*>(&remote), &remoteSize);

    if (socket == NativeInvalid)
    {
        return MCSocket::InvalidHandle;
    }

    if (!SetNonBlocking(socket))
    {
        CloseNative(socket);
        return MCSocket::InvalidHandle;
    }

    const int noDelay = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

    from = FromSockaddr(remote);
    return FromNative(socket);
}

MCSocket::Handle MCSocketTransport::ConnectTcp(const MCSocket::Address& to, int timeoutMs)
{
    const MCSocket::Handle socket = BeginConnectTcp(to);

    if (socket != MCSocket::InvalidHandle && ConnectionOf(ToNative(socket), timeoutMs) != MCSocket::Connection::Made)
    {
        CloseNative(ToNative(socket));
        return MCSocket::InvalidHandle;
    }

    return socket;
}

MCSocket::Handle MCSocketTransport::BeginConnectTcp(const MCSocket::Address& to)
{
    if (!Startup())
    {
        return MCSocket::InvalidHandle;
    }

    const NativeSocket socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);

    if (socket == NativeInvalid)
    {
        return MCSocket::InvalidHandle;
    }

    if (!SetNonBlocking(socket))
    {
        CloseNative(socket);
        return MCSocket::InvalidHandle;
    }

    const int noDelay = 1;
    setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    const sockaddr_in remote = ToSockaddr(to);

    // Under way (EINPROGRESS; Winsock's WSAEWOULDBLOCK), or made at once (a connection on this computer may be).
    if (connect(socket, reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) != 0 && !WouldBlock())
    {
        CloseNative(socket);
        return MCSocket::InvalidHandle;
    }

    return FromNative(socket);
}

MCSocket::Connection MCSocketTransport::ConnectedTcp(MCSocket::Handle socket)
{
    return socket != MCSocket::InvalidHandle ? ConnectionOf(ToNative(socket), 0) : MCSocket::Connection::Failed;
}

void MCSocketTransport::KeepAlive(MCSocket::Handle socket)
{
    // The three keep-alive times need Windows 10's 2017 updates; an older system asks after its own idle time (hours).
    const NativeSocket native = ToNative(socket);
    constexpr MCSocket::KeepAliveTimes times = MCSocket::LinkKeepAlive;
    SetOption(native, SOL_SOCKET, SO_KEEPALIVE, 1);
    SetOption(native, IPPROTO_TCP, KeepIdleOption, times.IdleSeconds);
    SetOption(native, IPPROTO_TCP, TCP_KEEPINTVL, times.IntervalSeconds);
    SetOption(native, IPPROTO_TCP, TCP_KEEPCNT, times.Probes);

    if constexpr (DropOption >= 0)
    {
        SetOption(native, IPPROTO_TCP, DropOption, times.DropSeconds);
    }
}

std::optional<MCSocket::KeepAliveTimes> MCSocketTransport::KeepAliveOf(MCSocket::Handle socket)
{
    const NativeSocket native = ToNative(socket);

    if (OptionOf(native, SOL_SOCKET, SO_KEEPALIVE).value_or(0) == 0)
    {
        return std::nullopt;
    }

    const auto tcp = [&](int name) { return name >= 0 ? OptionOf(native, IPPROTO_TCP, name).value_or(0) : 0; };
    return MCSocket::KeepAliveTimes{tcp(KeepIdleOption), tcp(TCP_KEEPINTVL), tcp(TCP_KEEPCNT), tcp(DropOption)};
}

int MCSocketTransport::Send(MCSocket::Handle socket, std::span<const uint8_t> data)
{
#ifdef _WIN32
    const int sent =
        send(ToNative(socket), reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0);
#else
    const int sent = static_cast<int>(send(ToNative(socket), data.data(), data.size(), MSG_NOSIGNAL));
#endif

    if (sent < 0)
    {
        return WouldBlock() ? 0 : -1;
    }

    return sent;
}

int MCSocketTransport::Receive(MCSocket::Handle socket, std::span<uint8_t> data)
{
#ifdef _WIN32
    const int received = recv(ToNative(socket), reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()), 0);
#else
    const int received = static_cast<int>(recv(ToNative(socket), data.data(), data.size(), 0));
#endif

    if (received == 0)
    {
        return -1;
    }

    if (received < 0)
    {
        return WouldBlock() ? 0 : -1;
    }

    return received;
}

MCSocket::Handle MCSocketTransport::OpenUdp(uint16_t port)
{
    return OpenUdpOn(0, port);
}

MCSocket::Handle MCSocketTransport::OpenUdpOn(uint32_t ip, uint16_t port)
{
    return Startup() ? FromNative(OpenUdpNative(ip, port, MCTake::Plain)) : MCSocket::InvalidHandle;
}

bool MCSocketTransport::SendTo(MCSocket::Handle socket, const MCSocket::Address& to, std::span<const uint8_t> data)
{
    const sockaddr_in remote = ToSockaddr(to);
#ifdef _WIN32
    return sendto(ToNative(socket), reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0,
                  reinterpret_cast<const sockaddr*>(&remote), sizeof(remote)) >= 0;
#else
    return sendto(ToNative(socket), data.data(), data.size(), 0, reinterpret_cast<const sockaddr*>(&remote),
                  sizeof(remote)) >= 0;
#endif
}

int MCSocketTransport::ReceiveFrom(MCSocket::Handle socket, std::span<uint8_t> data, MCSocket::Address& from)
{
    sockaddr_in remote{};
    socklen_t remoteSize = sizeof(remote);
#ifdef _WIN32
    const int received = recvfrom(ToNative(socket), reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()),
                                  0, reinterpret_cast<sockaddr*>(&remote), &remoteSize);

    if (received < 0)
    {
        // A datagram larger than the buffer arrives cut short with WSAEMSGSIZE; an ICMP "port unreachable" from
        // an earlier send shows up as WSAECONNRESET. Neither is a reason to stop reading.
        const int error = WSAGetLastError();

        if (error == WSAEMSGSIZE)
        {
            return static_cast<int>(data.size());
        }

        return (WouldBlock() || error == WSAECONNRESET) ? 0 : -1;
    }
#else
    const int received = static_cast<int>(
        recvfrom(ToNative(socket), data.data(), data.size(), 0, reinterpret_cast<sockaddr*>(&remote), &remoteSize));

    if (received < 0)
    {
        return WouldBlock() ? 0 : -1;
    }
#endif

    from = FromSockaddr(remote);
    return received;
}

uint16_t MCSocketTransport::LocalPort(MCSocket::Handle socket)
{
    return PortOf(ToNative(socket));
}

void MCSocketTransport::Close(MCSocket::Handle socket)
{
    if (socket != MCSocket::InvalidHandle)
    {
        CloseNative(ToNative(socket));
    }
}

bool MCSocketTransport::EndSending(MCSocket::Handle socket)
{
    if (socket == MCSocket::InvalidHandle)
    {
        return false;
    }

#ifdef _WIN32
    return shutdown(ToNative(socket), SD_SEND) == 0;
#else
    return shutdown(ToNative(socket), SHUT_WR) == 0;
#endif
}

bool MCSocketTransport::HasNetwork()
{
#ifdef _WIN32
    // The addresses Winsock binds to (as libjuice's udp.c lists them): the loopback is never among them.
    constexpr size_t AddressListBytes = 4096;

    if (!MCSocket::Startup())
    {
        return false;
    }

    const NativeSocket probe = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    if (probe == NativeInvalid)
    {
        return false;
    }

    std::vector<char> list(AddressListBytes);
    DWORD needed = 0;
    const auto query = [&]
    {
        return WSAIoctl(probe, SIO_ADDRESS_LIST_QUERY, nullptr, 0, list.data(), static_cast<DWORD>(list.size()),
                        &needed, nullptr, nullptr);
    };

    int result = query();

    if (result != 0 && WSAGetLastError() == WSAEFAULT && needed > list.size())
    {
        list.resize(needed);
        result = query();
    }

    CloseNative(probe);

    if (result != 0)
    {
        return false;
    }

    const auto& addresses = *reinterpret_cast<const SOCKET_ADDRESS_LIST*>(list.data());

    for (INT index = 0; index < addresses.iAddressCount; index++)
    {
        const sockaddr* address = addresses.Address[index].lpSockaddr;

        if (address != nullptr && address->sa_family == AF_INET &&
            !MCSocket::IsLoopback(ntohl(reinterpret_cast<const sockaddr_in*>(address)->sin_addr.s_addr)))
        {
            return true;
        }
    }

    return false;
#else
    ifaddrs* interfaces = nullptr;

    if (getifaddrs(&interfaces) != 0)
    {
        return false;
    }

    constexpr unsigned int Running = IFF_UP | IFF_RUNNING;
    bool found = false;

    for (const ifaddrs* entry = interfaces; entry != nullptr && !found; entry = entry->ifa_next)
    {
        found = entry->ifa_addr != nullptr && entry->ifa_addr->sa_family == AF_INET &&
                (entry->ifa_flags & Running) == Running && (entry->ifa_flags & IFF_LOOPBACK) == 0;
    }

    freeifaddrs(interfaces);
    return found;
#endif
}

int MCSocketTransport::Wait(std::span<MCWaiting> sockets, int timeoutMs)
{
    // Only the open sockets are asked about (where each came from kept beside it): a closed one is never ready.
    std::vector<pollfd> polled;
    std::vector<size_t> from;
    polled.reserve(sockets.size());
    from.reserve(sockets.size());

    for (size_t i = 0; i < sockets.size(); i++)
    {
        sockets[i].Ready = false;

        if (sockets[i].Socket != MCSocket::InvalidHandle)
        {
            pollfd entry{};
            entry.fd = ToNative(sockets[i].Socket);
            entry.events = sockets[i].Write ? POLLOUT : POLLIN;
            polled.push_back(entry);
            from.push_back(i);
        }
    }

    if (polled.empty())
    {
        // Nothing to wait on (WSAPoll refuses an empty set): wait out the time as poll would.
        std::this_thread::sleep_for(std::chrono::milliseconds(std::max(timeoutMs, 0)));
        return 0;
    }

#ifdef _WIN32
    const int ready = WSAPoll(polled.data(), static_cast<ULONG>(polled.size()), timeoutMs);
#else
    const int ready = poll(polled.data(), static_cast<nfds_t>(polled.size()), timeoutMs);

    if (ready < 0 && errno == EINTR)
    {
        return 0;
    }
#endif

    if (ready <= 0)
    {
        return ready < 0 ? -1 : 0;
    }

    for (size_t i = 0; i < polled.size(); i++)
    {
        sockets[from[i]].Ready = polled[i].revents != 0;
    }

    return ready;
}
