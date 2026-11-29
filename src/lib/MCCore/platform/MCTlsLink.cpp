#include "stdafx.h"
#include "platform/MCTlsLink.h"

#include "platform/MCTlsThreading.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <format>
#include <mutex>
#include <thread>
#include <vector>

namespace
{
    using Clock = std::chrono::steady_clock;

    /// <summary>Mixed into the random generator's seed, as Mbed TLS asks: what it's for.</summary>
    constexpr std::string_view RandomPurpose = "MechCommanderReduxHD.TlsLink";
    /// <summary>Room for Mbed TLS's description of an error.</summary>
    constexpr size_t ErrorTextBytes = 160;

    /// <summary>Mbed TLS's description of <paramref name="code"/>.</summary>
    std::string ErrorText(int code)
    {
        std::array<char, ErrorTextBytes> text{};
        mbedtls_strerror(code, text.data(), text.size());
        return std::format("{} (-0x{:04x})", text.data(), static_cast<unsigned>(-code));
    }

    /// <summary>The milliseconds left until <paramref name="deadline"/> (0 once it has passed).</summary>
    int MsLeft(Clock::time_point deadline)
    {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
        return left > 0 ? static_cast<int>(left) : 0;
    }

    /// <summary>Whether <paramref name="settings"/>' quit has been set.</summary>
    bool Quitting(const MCTlsLink::MCSettings& settings)
    {
        return settings.Quit != nullptr && settings.Quit->load();
    }

    /// <summary>
    /// The sooner of <paramref name="deadline"/> and the next look at <paramref name="quit"/> (none: the deadline).
    /// </summary>
    Clock::time_point NextLook(const std::shared_ptr<const std::atomic<bool>>& quit, Clock::time_point deadline)
    {
        return quit != nullptr ? std::min(deadline, Clock::now() + std::chrono::milliseconds(MCTlsLink::QuitLookMs))
                               : deadline;
    }

    Clock::time_point NextLook(const MCTlsLink::MCSettings& settings, Clock::time_point deadline)
    {
        return NextLook(settings.Quit, deadline);
    }

    /// <summary>A name's lookup on a thread of its own, as the waiting connection reads it.</summary>
    struct MCLookup
    {
        std::mutex Lock;
        std::condition_variable Done;
        bool Finished = false;
        std::optional<uint32_t> Ip;
    };

    using MCResolve = std::function<std::optional<uint32_t>(std::string_view host)>;

    /// <summary><paramref name="host"/>'s address, by the tests' stand-in <paramref name="resolve"/> or the system's lookup.</summary>
    std::optional<uint32_t> LookUp(const std::string& host, const MCResolve& resolve)
    {
        MCSocketTransport sockets;
        return resolve ? resolve(host) : sockets.Resolve(host);
    }

    /// <summary>
    /// Port-only (Redux HD; review WIP 15, MCO 7): the server's address, the lookup (getaddrinfo, which no quit reaches)
    /// on a thread of its own that the wait leaves at the quit or <paramref name="deadline"/>: that thread finishes on its
    /// own, owning what it uses, so quitting never waits on a name server.
    /// </summary>
    std::expected<uint32_t, std::string> Resolved(const MCTlsLink::MCSettings& settings, Clock::time_point deadline)
    {
        if (settings.Quit == nullptr)
        {
            const std::optional<uint32_t> ip = LookUp(settings.Host, settings.Resolve);
            return ip.has_value() ? std::expected<uint32_t, std::string>(*ip)
                                  : std::unexpected(std::format("{} wasn't found", settings.Host));
        }

        const auto lookup = std::make_shared<MCLookup>();
        // Deliberately detached (the quit's way out): nothing joins it; it owns its name and its result's place.
        std::thread(
            [lookup, host = settings.Host, resolve = settings.Resolve]
            {
                const std::optional<uint32_t> ip = LookUp(host, resolve);
                const std::scoped_lock lock(lookup->Lock);
                lookup->Ip = ip;
                lookup->Finished = true;
                lookup->Done.notify_all();
            })
            .detach();

        std::unique_lock lock(lookup->Lock);

        while (!lookup->Finished)
        {
            if (Quitting(settings))
            {
                SDL_Log("TLS link: the quit came while %s was looked up; the lookup finishes on its own",
                        settings.Host.c_str());
                return std::unexpected(std::string(MCTlsLink::QuitText));
            }

            if (Clock::now() >= deadline)
            {
                return std::unexpected(std::format("{} took too long to look up", settings.Host));
            }

            lookup->Done.wait_until(lock, NextLook(settings, deadline));
        }

        return lookup->Ip.has_value() ? std::expected<uint32_t, std::string>(*lookup->Ip)
                                      : std::unexpected(std::format("{} wasn't found", settings.Host));
    }
}

struct MCTlsLink::MCState
{
    MCSocketTransport Sockets;
    MCSocket::Handle Socket = MCSocket::InvalidHandle;
    mbedtls_entropy_context Entropy{};
    mbedtls_ctr_drbg_context Random{};
    mbedtls_x509_crt Anchor{};
    mbedtls_ssl_config Config{};
    mbedtls_ssl_context Ssl{};
    /// <summary>The protocol asked for, and Mbed TLS's list of it (which must outlive the configuration).</summary>
    std::string Alpn;
    std::array<const char*, 2> AlpnList{};
    bool Open = false;
    /// <summary>Port-only (Redux HD): the game's quit (MCSettings::Quit), which a write waiting for room hears.</summary>
    std::shared_ptr<const std::atomic<bool>> Quit;

    MCState()
    {
        mbedtls_entropy_init(&Entropy);
        mbedtls_ctr_drbg_init(&Random);
        mbedtls_x509_crt_init(&Anchor);
        mbedtls_ssl_config_init(&Config);
        mbedtls_ssl_init(&Ssl);
    }

    ~MCState()
    {
        mbedtls_ssl_free(&Ssl);
        mbedtls_ssl_config_free(&Config);
        mbedtls_x509_crt_free(&Anchor);
        mbedtls_ctr_drbg_free(&Random);
        mbedtls_entropy_free(&Entropy);
        Sockets.Close(Socket);
    }

    MCState(const MCState&) = delete;
    MCState& operator=(const MCState&) = delete;

    /// <summary>Waits until <paramref name="deadline"/> for the socket to read (or write, for <paramref name="write"/>).</summary>
    bool WaitFor(bool write, Clock::time_point deadline)
    {
        std::array<MCSocketTransport::MCWaiting, 1> waiting{MCSocketTransport::MCWaiting{Socket, write}};
        return MCSocketTransport::Wait(waiting, MsLeft(deadline)) > 0;
    }

    /// <summary>Mbed TLS's sending: what the socket takes now, or "try again" when it's full.</summary>
    static int SendBytes(void* context, const unsigned char* data, size_t size)
    {
        MCState& state = *static_cast<MCState*>(context);
        const int sent = state.Sockets.Send(state.Socket, std::span<const uint8_t>(data, size));

        if (sent > 0)
        {
            return sent;
        }

        return sent == 0 ? MBEDTLS_ERR_SSL_WANT_WRITE : MBEDTLS_ERR_NET_SEND_FAILED;
    }

    /// <summary>Mbed TLS's receiving: what has arrived, or "try again" when nothing has.</summary>
    static int ReceiveBytes(void* context, unsigned char* data, size_t size)
    {
        MCState& state = *static_cast<MCState*>(context);
        const int received = state.Sockets.Receive(state.Socket, std::span<uint8_t>(data, size));

        if (received > 0)
        {
            return received;
        }

        return received == 0 ? MBEDTLS_ERR_SSL_WANT_READ : MBEDTLS_ERR_NET_CONN_RESET;
    }
};

MCTlsLink::MCTlsLink(std::unique_ptr<MCState> state) : _State(std::move(state))
{
}

MCTlsLink::~MCTlsLink()
{
    Close();
}

std::expected<std::unique_ptr<MCTlsLink>, std::string> MCTlsLink::Connect(const MCSettings& settings)
{
    if (settings.AnchorPem.empty() && !settings.Trust.has_value())
    {
        return std::unexpected(std::string("no trust to check the server's certificates by"));
    }

    MCStartTlsThreading();

    if (const psa_status_t status = psa_crypto_init(); status != PSA_SUCCESS)
    {
        return std::unexpected(std::format("TLS's cryptography couldn't start ({})", static_cast<int>(status)));
    }

    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(settings.TimeoutMs);
    auto state = std::make_unique<MCState>();
    state->Quit = settings.Quit;
    const std::expected<uint32_t, std::string> ip = Resolved(settings, deadline);

    if (!ip.has_value())
    {
        return std::unexpected(ip.error());
    }

    if (settings.Quit == nullptr)
    {
        state->Socket = state->Sockets.ConnectTcp(MCSocket::Address{*ip, settings.Port}, settings.TimeoutMs);
    }
    else
    {
        // Port-only (Redux HD): begun without waiting, looked at until it's made, fails, times out or the game quits.
        state->Socket = state->Sockets.BeginConnectTcp(MCSocket::Address{*ip, settings.Port});
        MCSocket::Connection connection = MCSocket::Connection::Pending;

        while (state->Socket != MCSocket::InvalidHandle &&
               (connection = state->Sockets.ConnectedTcp(state->Socket)) == MCSocket::Connection::Pending &&
               !Quitting(settings) && Clock::now() < deadline)
        {
            state->WaitFor(true, NextLook(settings, deadline));
        }

        if (state->Socket != MCSocket::InvalidHandle && connection != MCSocket::Connection::Made)
        {
            state->Sockets.Close(state->Socket);
            state->Socket = MCSocket::InvalidHandle;

            if (Quitting(settings))
            {
                return std::unexpected(std::string(QuitText));
            }
        }
    }

    if (state->Socket == MCSocket::InvalidHandle)
    {
        return std::unexpected(std::format("{}:{} couldn't be reached", settings.Host, settings.Port));
    }

    const auto failed = [](std::string_view what, int code) -> std::unexpected<std::string>
    { return std::unexpected(std::format("{}: {}", what, ErrorText(code))); };

    if (const int code =
            mbedtls_ctr_drbg_seed(&state->Random, mbedtls_entropy_func, &state->Entropy,
                                  reinterpret_cast<const unsigned char*>(RandomPurpose.data()), RandomPurpose.size());
        code != 0)
    {
        return failed("TLS's random numbers", code);
    }

    if (const int code = mbedtls_ssl_config_defaults(&state->Config, MBEDTLS_SSL_IS_CLIENT,
                                                     MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        code != 0)
    {
        return failed("TLS's settings", code);
    }

    mbedtls_ssl_conf_min_tls_version(&state->Config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_rng(&state->Config, mbedtls_ctr_drbg_random, &state->Random);
    state->Alpn = settings.Alpn;
    state->AlpnList = {state->Alpn.c_str(), nullptr};

    if (const int code = mbedtls_ssl_conf_alpn_protocols(&state->Config, state->AlpnList.data()); code != 0)
    {
        return failed("TLS's application protocol", code);
    }

    if (!settings.AnchorPem.empty())
    {
        // Mbed TLS reads PEM text with its terminating NUL.
        if (const int code = mbedtls_x509_crt_parse(&state->Anchor,
                                                    reinterpret_cast<const unsigned char*>(settings.AnchorPem.c_str()),
                                                    settings.AnchorPem.size() + 1);
            code != 0)
        {
            return failed("the trusted authority", code);
        }

        mbedtls_ssl_conf_ca_chain(&state->Config, &state->Anchor, nullptr);
        mbedtls_ssl_conf_authmode(&state->Config, MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    else
    {
        // The computer's trust judges the chain once the handshake (which checks the server holds its key) is done,
        // before anything is sent: Mbed TLS has no authorities of its own to judge it by.
        mbedtls_ssl_conf_authmode(&state->Config, MBEDTLS_SSL_VERIFY_OPTIONAL);
    }

    if (const int code = mbedtls_ssl_setup(&state->Ssl, &state->Config); code != 0)
    {
        return failed("TLS", code);
    }

    if (const int code = mbedtls_ssl_set_hostname(&state->Ssl, settings.Host.c_str()); code != 0)
    {
        return failed("the server's name", code);
    }

    mbedtls_ssl_set_bio(&state->Ssl, state.get(), &MCState::SendBytes, &MCState::ReceiveBytes, nullptr);

    for (;;)
    {
        const int code = mbedtls_ssl_handshake(&state->Ssl);

        if (code == 0)
        {
            break;
        }

        if (code != MBEDTLS_ERR_SSL_WANT_READ && code != MBEDTLS_ERR_SSL_WANT_WRITE)
        {
            return failed("the TLS handshake", code);
        }

        // Port-only (Redux HD): the wait looks at the quit as it goes (MCSettings::Quit).
        while (!state->WaitFor(code == MBEDTLS_ERR_SSL_WANT_WRITE, NextLook(settings, deadline)))
        {
            if (Quitting(settings))
            {
                return std::unexpected(std::string(QuitText));
            }

            if (Clock::now() >= deadline)
            {
                return std::unexpected(std::format("{}:{} took too long to answer", settings.Host, settings.Port));
            }
        }
    }

    if (settings.AnchorPem.empty())
    {
        std::vector<std::span<const uint8_t>> chain;

        for (const mbedtls_x509_crt* certificate = mbedtls_ssl_get_peer_cert(&state->Ssl);
             certificate != nullptr && certificate->raw.p != nullptr; certificate = certificate->next)
        {
            chain.emplace_back(certificate->raw.p, certificate->raw.len);
        }

        if (chain.empty())
        {
            return std::unexpected(std::string("the server sent no certificate"));
        }

        if (const std::string distrust = settings.Trust->get().Check(chain, settings.Host); !distrust.empty())
        {
            return std::unexpected(std::format("the server's certificate isn't trusted: {}", distrust));
        }
    }

    const char* protocol = mbedtls_ssl_get_alpn_protocol(&state->Ssl);

    if (protocol == nullptr || std::string_view(protocol) != settings.Alpn)
    {
        return std::unexpected(std::format("the server doesn't speak {}", settings.Alpn));
    }

    state->Open = true;
    return std::unique_ptr<MCTlsLink>(new MCTlsLink(std::move(state)));
}

MCSocket::Handle MCTlsLink::Socket() const
{
    return _State->Open ? _State->Socket : MCSocket::InvalidHandle;
}

bool MCTlsLink::Buffered() const
{
    // Only bytes decrypted and not yet read: over TCP Mbed TLS takes a record's bytes as the record needs them, so a
    // record not yet whole waits on the socket, which the caller waits on.
    return _State->Open && mbedtls_ssl_get_bytes_avail(&_State->Ssl) > 0;
}

int MCTlsLink::Read(std::span<uint8_t> data)
{
    if (!_State->Open)
    {
        return -1;
    }

    for (;;)
    {
        const int code = mbedtls_ssl_read(&_State->Ssl, data.data(), data.size());

        if (code > 0)
        {
            return code;
        }

        if (code == MBEDTLS_ERR_SSL_WANT_READ || code == MBEDTLS_ERR_SSL_WANT_WRITE)
        {
            return 0;
        }

        // TLS 1.3's session tickets come between the records; the data may follow them.
        if (code == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        {
            continue;
        }

        // Closed (0, or the server's goodbye) or failed.
        _State->Open = false;
        return -1;
    }
}

std::expected<void, std::string> MCTlsLink::Write(std::span<const uint8_t> data, int timeoutMs)
{
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    size_t sent = 0;

    while (sent < data.size())
    {
        if (!_State->Open)
        {
            return std::unexpected(std::string("the connection is closed"));
        }

        // Port-only (Redux HD; review WIP 15, MCO 7): the game's quit is heard before its bridges are joined.
        if (_State->Quit != nullptr && _State->Quit->load())
        {
            return std::unexpected(std::string(QuitText));
        }

        const int code = mbedtls_ssl_write(&_State->Ssl, data.data() + sent, data.size() - sent);

        if (code > 0)
        {
            sent += static_cast<size_t>(code);
            continue;
        }

        if (code != MBEDTLS_ERR_SSL_WANT_READ && code != MBEDTLS_ERR_SSL_WANT_WRITE)
        {
            _State->Open = false;
            return std::unexpected(std::format("sending failed: {}", ErrorText(code)));
        }

        // Mbed TLS asks for the same bytes again once there's room. Port-only (Redux HD): the wait looks at the quit as
        // it goes (MCSettings::Quit).
        while (!_State->WaitFor(code == MBEDTLS_ERR_SSL_WANT_WRITE, NextLook(_State->Quit, deadline)))
        {
            if (_State->Quit != nullptr && _State->Quit->load())
            {
                _State->Open = false;
                return std::unexpected(std::string(QuitText));
            }

            if (Clock::now() >= deadline)
            {
                _State->Open = false;
                return std::unexpected(std::string("sending took too long"));
            }
        }
    }

    return {};
}

void MCTlsLink::Close()
{
    if (_State == nullptr || _State->Socket == MCSocket::InvalidHandle)
    {
        return;
    }

    if (_State->Open)
    {
        // One try: a goodbye that can't go out now isn't waited for.
        mbedtls_ssl_close_notify(&_State->Ssl);
        _State->Open = false;
    }

    _State->Sockets.Close(_State->Socket);
    _State->Socket = MCSocket::InvalidHandle;
}
