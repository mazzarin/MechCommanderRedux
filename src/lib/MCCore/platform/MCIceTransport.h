#pragma once

// Port: the internet games' network (SPEC-in-game-lobby.md's "In the game"): MCNetTransport over ICE links
// (platform/MCIceLink), so MCDirectPlay and everything above it play an internet game as they play a LAN one.
//
// - A game is reached by its name on the service (its code): Resolve gives it an address of its own in 0.0.0.0/8, a
//   block no machine is ever reached at, and a datagram or connection to that address goes over the one link this game
//   keeps to that game, opened by the first of them. The host's side gives each guest's link such an address too, so
//   its answers and accepted connections name it.
// - A link carries frames: datagrams (each port to port, whole), and the streams a guest connects (TCP's ports, bytes
//   in order, a close). A host's link takes connections only to a port listened on; a datagram to a port nothing is
//   open on is lost, as UDP's.
// - The service only passes each link's signals while it opens (MCIceSignaling); once open, the link is the two games'.
//
// Everything is polled: each call first moves the service's signals and the links' bytes along. Thread-safe.

#include "lib/MCOptionalRef.h"
#include "main/MCTelemetry.h"
#include "platform/MCIceLink.h"
#include "platform/MCSocket.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// The service's part in an internet game's links: it passes each link's signals between the game that hosts and a game
/// that reached it, while the link opens (the game's own object on the service). Polled by MCIceTransport.
/// </summary>
class MCIceSignaling
{
public:
    /// <summary>Who sent what was heard.</summary>
    enum class From
    {
        /// <summary>A game that reached this one, as its host (Peer: the guest, as the service names it).</summary>
        Guest,
        /// <summary>The host of a game this one reached (Peer: the game's name).</summary>
        Host,
    };

    /// <summary>One thing heard, in the order its sender said it.</summary>
    struct Heard
    {
        From Sender = From::Guest;
        std::string Peer;
        /// <summary>Which of the guest's links it is about (the guest numbers them).</summary>
        uint32_t Link = 0;
        /// <summary>A signal; or none and <see cref="Bytes"/>; or neither: the peer left the service (a guest gone), or no game has that name.</summary>
        std::optional<MCIceLink::Signal> Signal;
        /// <summary>The link's bytes, for a link the service carries (see <see cref="BytesToHost"/>).</summary>
        std::vector<uint8_t> Bytes;
    };

    virtual ~MCIceSignaling() = default;

    /// <summary>
    /// What a new link with <paramref name="peer"/> (a guest, or the game reached) starts with: the service's STUN and
    /// relays, the relays' short-lived credentials made for that peer's links.
    /// </summary>
    virtual MCIceLink::Settings LinkSettings(std::string_view peer) = 0;

    /// <summary>To the host of the game <paramref name="game"/>, about this game's link <paramref name="link"/> to it.</summary>
    virtual void ToHost(std::string_view game, uint32_t link, const MCIceLink::Signal& signal) = 0;

    /// <summary>To the guest <paramref name="guest"/>, about its link <paramref name="link"/>.</summary>
    virtual void ToGuest(std::string_view guest, uint32_t link, const MCIceLink::Signal& signal) = 0;

    /// <summary>
    /// A link's bytes through the service (the WebSocket path), for a link ICE couldn't open (a network that blocks UDP),
    /// to the host of the game <paramref name="game"/>: they arrive whole and in order, after the signals said before.
    /// </summary>
    virtual void BytesToHost(std::string_view game, uint32_t link, std::span<const uint8_t> bytes) = 0;

    /// <summary>A link's bytes through the service, to the guest <paramref name="guest"/> (see <see cref="BytesToHost"/>).</summary>
    virtual void BytesToGuest(std::string_view guest, uint32_t link, std::span<const uint8_t> bytes) = 0;

    /// <summary>
    /// The bytes given to the service and not yet gone to the network: the links it carries hold their sends while it's
    /// past their window, as an ICE link's are held (MCIceLink::Unsent).
    /// </summary>
    virtual size_t Unsent() = 0;

    /// <summary>What was heard since the last call.</summary>
    virtual std::vector<Heard> Take() = 0;
};

/// <summary>
/// Port-only (Redux HD): a guest's link to a hosting game carried by something on this computer instead of ICE
/// (SPEC-mco-hosting.md): MechCommander Online's relay, through network/MCMcoBridge's host. The host's game takes it as
/// one more guest link, at an address of its own in 0.0.0.0/8; its carrier speaks for the guest's game, sending its
/// datagrams and its connections to the host's ports and taking what the host's game sends back. Made by
/// MCIceTransport::Carry. Thread-safe: the carrier works it from its own thread while the transport's pump moves it along.
/// </summary>
class MCCarriedLink
{
public:
    /// <summary>Something the host's game sent the guest, in the order it sent them.</summary>
    struct MCEvent
    {
        enum class Kind
        {
            /// <summary>A datagram from the host's port <see cref="FromPort"/> to the guest's <see cref="ToPort"/>.</summary>
            Datagram,
            /// <summary>The host's game took the connection <see cref="Stream"/>.</summary>
            Accepted,
            /// <summary>Nothing listens on the port it was for, or the listener is full.</summary>
            Refused,
            /// <summary>The connection's bytes.</summary>
            Data,
            /// <summary>The host's game closed the connection: what came before is all it sends.</summary>
            Closed,
        };

        Kind What = Kind::Datagram;
        uint16_t FromPort = 0;
        uint16_t ToPort = 0;
        uint32_t Stream = 0;
        std::vector<uint8_t> Bytes;
    };

    MCCarriedLink();
    ~MCCarriedLink();
    MCCarriedLink(const MCCarriedLink&) = delete;
    MCCarriedLink& operator=(const MCCarriedLink&) = delete;

    /// <summary>A datagram from the guest's port <paramref name="fromPort"/> to the host's <paramref name="toPort"/>.</summary>
    void SendDatagram(uint16_t fromPort, uint16_t toPort, std::span<const uint8_t> bytes);
    /// <summary>
    /// The guest's connection from its port <paramref name="fromPort"/> to the host's <paramref name="toPort"/>: its
    /// number, which an Accepted or Refused event names.
    /// </summary>
    uint32_t Connect(uint16_t toPort, uint16_t fromPort);
    void SendData(uint32_t stream, std::span<const uint8_t> bytes);
    /// <summary>The guest closed its connection: the host's game reads what came, then reads it as closed.</summary>
    void CloseStream(uint32_t stream);
    /// <summary>What the host's game sent since the last call (and the doorbell quietened).</summary>
    std::vector<MCEvent> Take();
    /// <summary>Whether the host's game ended the link (it stopped hosting, or the link carried nothing for a while).</summary>
    bool Ended() const;
    /// <summary>The carrier is done: the host's game hears the link end, its connections broken.</summary>
    void End();
    /// <summary>A socket of this computer's that reads as ready when there is something to take, for a carrier's wait.</summary>
    MCSocket::Handle Doorbell() const;
    /// <summary>
    /// The guest's bytes put and not yet taken by the host's game: never past the 1 MB the transport takes unread, the
    /// link ended past it.
    /// </summary>
    size_t Unread() const;

private:
    friend class MCIceTransport;

    /// <summary>The guest's frames, as a link's are framed (the transport's side).</summary>
    std::vector<uint8_t> TakeFrames();
    /// <summary>A frame the host's game sends the guest (the transport's side).</summary>
    void Deliver(uint8_t kind, std::span<const uint8_t> head, std::span<const uint8_t> bytes);
    /// <summary>The bytes delivered and not yet taken.</summary>
    size_t Unsent() const;
    /// <summary>The host's game ended the link.</summary>
    void EndedHere();
    /// <summary>Whether the carrier ended it.</summary>
    bool EndedThere() const;
    /// <summary>Puts one frame from the guest (under the lock).</summary>
    void PutFrame(uint8_t kind, std::span<const uint8_t> head, std::span<const uint8_t> bytes);
    /// <summary>Rings the doorbell once until the next take (under the lock).</summary>
    void Ring();

    mutable std::mutex _Lock;
    std::vector<uint8_t> _FromGuest;
    std::deque<MCEvent> _ToGuest;
    size_t _ToGuestBytes = 0;
    bool _EndedHere = false;
    bool _EndedThere = false;
    bool _Rung = false;
    uint32_t _NextStream = 1;
    MCSocketTransport _Bells;
    MCSocket::Handle _Bell = MCSocket::InvalidHandle;
    MCSocket::Handle _Ringer = MCSocket::InvalidHandle;
    uint16_t _BellPort = 0;
};

/// <summary>The network of an internet game: MCNetTransport over ICE links (see the file's comment).</summary>
class MCIceTransport final : public MCNetTransport
{
public:
    /// <summary>How long links wait (the tests' are shorter).</summary>
    struct Deadlines
    {
        /// <summary>For a link to open (ICE trying every path, the relay's last) before it fails.</summary>
        std::chrono::milliseconds Open{15000};
        /// <summary>
        /// For a guest's link to carry a connection (it asked about the game, or its connection ended): longer, and the
        /// host closes it, so idle links never keep players out. A game that asks again opens another.
        /// </summary>
        std::chrono::milliseconds Idle{30000};
        /// <summary>
        /// For a link that heard the other end to find a path before the service carries it (the WebSocket path; at
        /// once if ICE fails). ICE finds a direct or relayed path in a second or two, or none where UDP is blocked.
        /// None: the service never carries a link (a test's).
        /// </summary>
        std::optional<std::chrono::milliseconds> Service = std::chrono::milliseconds(5000);
    };

    /// <summary>
    /// Where each link's report goes as it ends: the game's reports, or a test's. Called under the transport's lock, on
    /// whichever thread pumps it.
    /// </summary>
    using LinkReports = std::function<void(const MCTelemetry::MCLink&)>;

    explicit MCIceTransport(std::shared_ptr<MCIceSignaling> signaling);
    MCIceTransport(std::shared_ptr<MCIceSignaling> signaling, Deadlines deadlines,
                   LinkReports reports = MCTelemetry::LinkEnded);
    ~MCIceTransport() override;
    MCIceTransport(const MCIceTransport&) = delete;
    MCIceTransport& operator=(const MCIceTransport&) = delete;

    /// <summary>Links open or opening now (the tests').</summary>
    size_t Links() const;

    /// <summary>Moves the service's signals and the links' bytes along, for a game with no other call to make yet.</summary>
    void Tend();

    /// <summary>How far this game's link to a game it reaches has got (<see cref="Reach"/>).</summary>
    enum class Reaching
    {
        Opening,
        /// <summary>It carries bytes: a search over it finds the game at once.</summary>
        Open,
        /// <summary>It couldn't open, or it ended (its host gone, or it closed it).</summary>
        Failed,
    };

    /// <summary>
    /// Opens this game's link to the game named <paramref name="host"/> (Resolve's) now, before the game searches over
    /// it, so a join waits for nothing on the game's own thread. The link waits for the game's connection over it; the
    /// host closes one that carries none (<see cref="Deadlines::Idle"/>).
    /// </summary>
    void Reach(std::string_view host);
    /// <summary>How far the link <see cref="Reach"/> opened to <paramref name="host"/> has got (Failed without one).</summary>
    Reaching Reached(std::string_view host);
    /// <summary>
    /// Port-only (Redux HD): one more guest link of this hosting game, carried by the caller (MCCarriedLink); none while
    /// this game doesn't host, or when it has as many guests' links as it takes.
    /// </summary>
    std::shared_ptr<MCCarriedLink> Carry();
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"), a host: whose game its guest link at <paramref name="ip"/>
    /// (a joiner's address in the game's network) carries: the guest as the service names it, empty for a carried link
    /// (an MCO player's: <see cref="Carry"/>); none when no guest link is there.
    /// </summary>
    std::optional<std::string> GuestAt(uint32_t ip);

    bool Startup() override;
    /// <summary>The address of the game named <paramref name="host"/> on the service (the same each time).</summary>
    std::optional<uint32_t> Resolve(std::string_view host) override;
    MCSocket::Handle ListenTcp(uint16_t port) override;
    MCSocket::Handle AcceptTcp(MCSocket::Handle listener, MCSocket::Address& from) override;
    /// <summary>
    /// Connects to a game's address (Resolve's), waiting up to <paramref name="timeoutMs"/> for its link to open, if it
    /// isn't, and for its host to take the connection.
    /// </summary>
    MCSocket::Handle ConnectTcp(const MCSocket::Address& to, int timeoutMs) override;
    /// <summary>
    /// Begins connecting to a game's address (Resolve's), its link opened if it isn't; made once the game's host takes
    /// the connection (<see cref="ConnectedTcp"/>).
    /// </summary>
    MCSocket::Handle BeginConnectTcp(const MCSocket::Address& to) override;
    MCSocket::Connection ConnectedTcp(MCSocket::Handle socket) override;
    /// <summary>Nothing to ask: ICE checks the path every few seconds and fails the link once the other end is gone.</summary>
    void KeepAlive(MCSocket::Handle socket) override;
    int Send(MCSocket::Handle socket, std::span<const uint8_t> data) override;
    int Receive(MCSocket::Handle socket, std::span<uint8_t> data) override;
    MCSocket::Handle OpenUdp(uint16_t port) override;
    /// <summary>To a game's address or a guest link's; anything else (a broadcast, a machine) goes nowhere.</summary>
    bool SendTo(MCSocket::Handle socket, const MCSocket::Address& to, std::span<const uint8_t> data) override;
    int ReceiveFrom(MCSocket::Handle socket, std::span<uint8_t> data, MCSocket::Address& from) override;
    uint16_t LocalPort(MCSocket::Handle socket) override;
    void Close(MCSocket::Handle socket) override;

private:
    enum class Kind
    {
        Listener,
        Stream,
        Udp,
    };

    enum class StreamState
    {
        /// <summary>Connecting: waiting for the host to take it.</summary>
        Asked,
        Open,
        /// <summary>No listener took it.</summary>
        Refused,
        /// <summary>The other end closed it: what arrived is read, then it reads as closed.</summary>
        Ended,
        /// <summary>Its link failed or closed.</summary>
        Broken,
    };

    struct Datagram
    {
        MCSocket::Address From;
        std::vector<uint8_t> Bytes;
    };

    struct Socket
    {
        Kind Type = Kind::Udp;
        uint16_t Port = 0;
        /// <summary>
        /// A stream: its link (this transport's number), its number on it, the other end's port, and (a guest's) the
        /// game's address it was made to.
        /// </summary>
        uint32_t Link = 0;
        uint32_t Stream = 0;
        uint16_t PeerPort = 0;
        uint32_t PeerIp = 0;
        StreamState State = StreamState::Asked;
        /// <summary>A guest's stream: its host took it (it may have closed since).</summary>
        bool Accepted = false;
        std::deque<uint8_t> Inbox;
        /// <summary>A listener: connections taken and not yet accepted.</summary>
        std::deque<MCSocket::Handle> Pending;
        /// <summary>A UDP socket: datagrams not yet read.</summary>
        std::deque<Datagram> Datagrams;
    };

    struct Link
    {
        /// <summary>Its ICE link; none for a carried one.</summary>
        std::unique_ptr<MCIceLink> Ice;
        /// <summary>A host end carried by something on this computer (Carry), not by ICE or the service.</summary>
        std::shared_ptr<MCCarriedLink> Carrier;
        /// <summary>This game reached the other (its guest end), or answered it (its host end).</summary>
        bool Guest = false;
        /// <summary>The game's name (a guest end's), or the guest's as the service names it (a host end's).</summary>
        std::string Peer;
        /// <summary>The link's number in its signals (the guest's).</summary>
        uint32_t Number = 0;
        /// <summary>The other end's address here (the game's, or the guest link's).</summary>
        uint32_t Ip = 0;
        std::chrono::steady_clock::time_point Started;
        /// <summary>A signal came from the other end (a host end's link starts with the guest's offer), and when first.</summary>
        bool Heard = false;
        std::chrono::steady_clock::time_point HeardAt;
        /// <summary>
        /// Since when the service has carried it (its WebSocket path): its ICE link closed then, kept for its report.
        /// </summary>
        std::optional<std::chrono::steady_clock::time_point> ServiceSince;
        /// <summary>What the service carried for it.</summary>
        MCIceLink::Traffic ServiceCarried;
        /// <summary>A pump saw it open (it may open and close between two: MCIceLink::OpenedAt says).</summary>
        bool WasOpen = false;
        /// <summary>The path it's on, as a pump last read it (once it opened), and when.</summary>
        MCIceLink::Path Path = MCIceLink::Path::None;
        std::chrono::steady_clock::time_point PathReadAt;
        /// <summary>Since when it has carried no connection (a host end's: <see cref="Deadlines::Idle"/>).</summary>
        std::chrono::steady_clock::time_point IdleSince;
        /// <summary>Since when nothing has used it: it closes once what was sent has gone, or after a while.</summary>
        std::optional<std::chrono::steady_clock::time_point> UnusedSince;
        /// <summary>Frames waiting for the link to open.</summary>
        std::vector<uint8_t> Early;
        /// <summary>Bytes received short of a whole frame.</summary>
        std::vector<uint8_t> Input;
        /// <summary>A guest end: the UDP sockets that sent over it (with its streams, what keeps it).</summary>
        std::set<MCSocket::Handle> Senders;
        /// <summary>A guest end <see cref="Reach"/> opened: kept until a connection goes over it.</summary>
        bool Reached = false;
        uint32_t NextStream = 1;
    };

    /// <summary>Moves the service's signals and the links' bytes along (under the lock).</summary>
    void Pump();
    void Hear(const MCIceSignaling::Heard& heard);
    /// <summary>What was heard about the link <paramref name="id"/>: a signal, or the service's bytes for it.</summary>
    void HearOnLink(uint32_t id, Link& link, const MCIceSignaling::Heard& heard);
    /// <summary>Reads the frames <paramref name="link"/> received; false when one can't be taken (it can't be trusted).</summary>
    bool ReadFrames(uint32_t id, Link& link);
    /// <summary>Handles one frame; false when it can't be (the link can't be trusted).</summary>
    bool HandleFrame(uint32_t id, Link& link, uint8_t kind, std::span<const uint8_t> body);
    /// <summary>Sends a frame now, or once the link opens.</summary>
    void SendFrame(Link& link, uint8_t kind, std::span<const uint8_t> head, std::span<const uint8_t> bytes = {});
    /// <summary>Sends bytes on an open link: over ICE, or through the service.</summary>
    void SendBytes(Link& link, std::span<const uint8_t> bytes);
    /// <summary>Sends a signal about <paramref name="link"/> to its other end.</summary>
    void SendSignal(const Link& link, const MCIceLink::Signal& signal);
    /// <summary>
    /// The service carries the link from now (the WebSocket path): its ICE link closes, and the other end is told unless
    /// it said so.
    /// </summary>
    void ToService(Link& link, bool tell, std::string_view why);
    /// <summary>A link's own signal to this transport (the WebSocket path's), not ICE's: true when it was one.</summary>
    bool HearTransportSignal(uint32_t id, Link& link, const MCIceLink::Signal& signal);
    /// <summary>The service's bytes for a link it carries; false when they can't be taken (too many unread).</summary>
    bool HearBytes(Link& link, std::span<const uint8_t> bytes);
    /// <summary>Whether the link carries bytes now (ICE's channel open, or the service carrying it).</summary>
    static bool IsOpen(const Link& link);
    /// <summary>What the link holds unsent: its ICE link's, or for the service's path, the service's.</summary>
    size_t Unsent(const Link& link);
    /// <summary>Ends a link: its streams break, it goes, and the reports learn how it went.</summary>
    void EndLink(uint32_t id, MCTelemetry::MCLinkEnd end, std::string_view why);
    /// <summary>How a link that never opened ended: how far it got.</summary>
    static MCTelemetry::MCLinkEnd Unopened(const Link& link);
    /// <summary>Closes the links nothing keeps any more (under the lock).</summary>
    void DropUnused();
    /// <summary>This game's link to the game at <paramref name="ip"/>, opened if it has none.</summary>
    std::optional<uint32_t> LinkToGame(uint32_t ip);
    /// <summary>The host end of the guest link at <paramref name="ip"/>.</summary>
    std::optional<uint32_t> LinkAt(uint32_t ip) const;
    /// <summary>The stream that is <paramref name="stream"/> on the link <paramref name="link"/>.</summary>
    MCOptionalRef<Socket> StreamOn(uint32_t link, uint32_t stream);
    bool Listening() const;
    MCSocket::Handle Open(Kind type, uint16_t port);
    bool PortTaken(Kind type, uint16_t port) const;
    MCOptionalRef<Socket> Find(MCSocket::Handle handle, Kind type);
    void CloseLocked(MCSocket::Handle handle);
    /// <summary>Says why the connection <paramref name="handle"/> to a game failed (under the lock).</summary>
    void ConnectFailed(MCSocket::Handle handle, std::string_view why);

    std::shared_ptr<MCIceSignaling> _Signaling;
    Deadlines _Deadlines;
    LinkReports _Reports;
    mutable std::mutex _Lock;
    std::map<MCSocket::Handle, Socket> _Sockets;
    std::map<uint32_t, Link> _Links;
    /// <summary>The games' names by their addresses here, and back.</summary>
    std::map<uint32_t, std::string> _GameNames;
    std::map<std::string, uint32_t, std::less<>> _GameIps;
    /// <summary>The games <see cref="Reach"/> reached, by their addresses here: whether that link failed.</summary>
    std::map<uint32_t, bool> _Reaches;
    MCSocket::Handle _NextHandle = 1;
    uint16_t _NextPort;
    uint32_t _NextLink = 1;
    uint32_t _NextIp;
};
