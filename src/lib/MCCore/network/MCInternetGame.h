#pragma once

// Port (Redux HD): an internet game on this machine (SPEC-in-game-lobby.md): one it hosts on the service, or one it
// joins by its code. Its links (platform/MCIceTransport, the service's signals through platform/MCServiceSignaling)
// stand in for the system's sockets while it lives (platform/MCNetSwitch), so MCDirectPlay hosts and joins it as a LAN
// game. Each step waits on the network across frames: Update moves it along and says how far it got, so the game's
// own thread never waits. It ends when it's destroyed or End is called: its links close, and its sockets close, which
// the service takes as its player leaving (it frees the place; a host's leaving ends the game).

#include "network/MCInternetPlace.h"
#include "platform/MCIceTransport.h"
#include "platform/MCServiceSignaling.h"
#include "update/MCHttpTransfer.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

class MCNetSwitch;

/// <summary>The internet games' service (tools/cloudflare/games in the workspace).</summary>
inline constexpr std::string_view MCInternetService = "wss://mechcommander-redux-games.mazzarin.workers.dev";

/// <summary>What internet games are made with: the game's set them at its start (Main.cpp), the tests their own.</summary>
struct MCInternetSetup
{
    /// <summary>Opens a socket to the service: none, and there are no internet games.</summary>
    MCWebSocketOpener Open;
    /// <summary>Makes a transfer for the service's plain requests (the count online): none, and none is asked.</summary>
    std::function<std::unique_ptr<MCHttpSource::MCGet>()> Get;
    /// <summary>The build's version, which every socket says (MC_VERSION_SHOWN).</summary>
    std::string Version;
    /// <summary>
    /// The copy's ID every socket says: empty, the one kept in the user folder (MCInternetCopyId), read once as the games
    /// are set up (<see cref="MCInternetGame::Setup"/>).
    /// </summary>
    std::string Copy;
    std::string Service = std::string(MCInternetService);
    /// <summary>How long the service gets to answer a host or a guest by default.</summary>
    static constexpr std::chrono::milliseconds DefaultServiceWait{15000};

    /// <summary>How long the service gets to answer a host or a guest.</summary>
    std::chrono::milliseconds ServiceWait = DefaultServiceWait;
    MCIceTransport::Deadlines Deadlines;
    /// <summary>The links bind to this address alone (the tests' loopback: MCServiceSignaling::BindLinksTo).</summary>
    std::string BindAddress;
};

/// <summary>An internet game on this machine (see the file's comment).</summary>
class MCInternetGame
{
    /// <summary>Only <see cref="Host"/>, <see cref="HostAgain"/> or <see cref="Join"/> makes one.</summary>
    struct Key
    {
        explicit Key() = default;
    };

public:
    enum class Stage
    {
        /// <summary>The service is answering: a host's game made, a guest's place in a game.</summary>
        Service,
        /// <summary>A guest's link to its host opening.</summary>
        Reaching,
        /// <summary>A host: its game is on the service (its code known). A guest: its link to the host is open.</summary>
        Ready,
        /// <summary>It couldn't start (<see cref="Refusal"/> says why), or it ended.</summary>
        Failed,
    };

    /// <summary>
    /// Sets what internet games are made with (the setup with no opener: none can be), the copy's ID read now when it
    /// gives none.
    /// </summary>
    static void Setup(MCInternetSetup setup);
    /// <summary>Whether internet games can be made (a socket opener is set).</summary>
    static bool Available();
    /// <summary>What internet games are made with now (a copy: the INTERNET screens' list and count use it too).</summary>
    static MCInternetSetup SetupNow();

    /// <summary>
    /// Hosts a game on <paramref name="net"/>: a public one is listed and its links take relays only, so no player
    /// learns another's address. None when <see cref="Available"/> isn't.
    /// </summary>
    static std::unique_ptr<MCInternetGame> Host(MCNetSwitch& net, bool isPublic);
    /// <summary>
    /// Hosts the game in <paramref name="place"/> again on <paramref name="net"/>, back in the place its host left as it
    /// restarted into an update (<see cref="KeepPlace"/>): the same code, its players joining it again.
    /// </summary>
    static std::unique_ptr<MCInternetGame> HostAgain(MCNetSwitch& net, bool isPublic, const MCInternetPlace& place);
    /// <summary>
    /// Joins the game whose code is <paramref name="code"/> (either case) on <paramref name="net"/>. A game this one
    /// knows is public (<paramref name="relayOnly"/>: picked from the service's list, or a guest of it before) takes
    /// relays only, whatever the service says; one it doesn't, once the service says the game is public.
    /// </summary>
    static std::unique_ptr<MCInternetGame> Join(MCNetSwitch& net, std::string_view code, bool relayOnly);
    /// <summary>A code as the service and the links name it, typed in either case.</summary>
    static std::string CodeOf(std::string_view typed);

    ~MCInternetGame();
    MCInternetGame(const MCInternetGame&) = delete;
    MCInternetGame& operator=(const MCInternetGame&) = delete;
    /// <summary>A game on <paramref name="net"/> (its makers' own).</summary>
    MCInternetGame(Key, MCNetSwitch& net, const MCInternetSetup& setup, bool hosting, bool isPublic, std::string code);

    /// <summary>Moves it along (the service's answer, a guest's link): how far it has got.</summary>
    Stage Update();
    bool Hosting() const { return _Hosting; }
    /// <summary>
    /// Whether the game is public: a host's, listed and its links relayed; a guest's, its links relayed, as this game
    /// knew it (Join's relayOnly) or the service said (never lowered after). What a game made again for it (a rejoin, a
    /// rematch, a takeover) passes on.
    /// </summary>
    bool Public() const { return _Public; }
    /// <summary>The game's code: a host's once the service gave it (empty before), a guest's as asked for.</summary>
    const std::string& Code() const { return _Code; }
    /// <summary>A host's place on the service, once its game is there: what a restart comes back to.</summary>
    std::optional<MCInternetPlace> Place();
    /// <summary>
    /// Whether <see cref="End"/> keeps this game's places on the service (a game restarting into an update): its sockets
    /// close as drops, and a host's game waits 5 minutes for it to come back (<see cref="HostAgain"/>).
    /// </summary>
    void KeepPlace(bool kept) { _KeepPlace = kept; }
    bool KeepsPlace() const { return _KeepPlace; }
    /// <summary>Why it failed: the service's refusal, or Unreachable (no answer, or no link to the host).</summary>
    std::optional<MCServiceRefusal> Refusal() const { return _Refusal; }
    /// <summary>A host's room as it stands, for the service's list (its public setting the game's own).</summary>
    void SetRoom(MCServiceRoom room);
    /// <summary>
    /// Port-only (SPEC-menus.md, "In the room"): a host's room off the service's list as its goodbye starts, its links
    /// kept (MCServiceSignaling::Unlist).
    /// </summary>
    void Unlist();
    /// <summary>Whether the service won't list the room by its name.</summary>
    bool NameRefused();
    /// <summary>
    /// A host's: true once, when the service has said its public room isn't listed (its network lists enough public
    /// games): the room's chat says so. The game stays public.
    /// </summary>
    bool TakeUnlistedNotice();
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md), a host: makes a link of its own in the game's network for an MCO
    /// guest its bridge brings in (MCIceTransport::Carry); none once the game has ended. Safe from any thread.
    /// </summary>
    std::function<std::shared_ptr<MCCarriedLink>()> Carrier() const;
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"), a host: whose game the joiner at <paramref name="ip"/> in
    /// the game's network is: the guest as the service names it, empty for an MCO player's carried link; none when it
    /// came no way of the game's own (a game on this computer's network).
    /// </summary>
    std::optional<std::string> GuestAt(uint32_t ip) const;
    /// <summary>A host: removes its guest <paramref name="guest"/> (GuestAt's) from the game on the service.</summary>
    void Remove(std::string_view guest);
    /// <summary>
    /// Port-only (Redux HD), a guest: how long this copy is still kept out of the game (its host removed it, as the
    /// service said); none otherwise.
    /// </summary>
    std::optional<std::chrono::seconds> KeptOut() const;

    /// <summary>
    /// Port-only (Redux HD), a guest: its session rolled over to this game (SPEC-host-rollover.md), which takes the game
    /// over on the service as its host, the same code: it hosts it from now, its room listed as the old host's was. The
    /// service may keep the old host in a while (its computer gone without a word): the game asks for up to
    /// <paramref name="wait"/>, the rollover's, and fails after it.
    /// </summary>
    void TakeOver(std::chrono::milliseconds wait);
    /// <summary>
    /// Port-only (Redux HD), a guest whose session is rolling over to another guest's game: whether its link to the
    /// game's new host is open, opening one once the service says the game has a new host.
    /// </summary>
    bool HostReached();

    /// <summary>
    /// Ends it: its links close, and its sockets close as its player leaving (or as drops, its place kept:
    /// <see cref="KeepPlace"/>), waiting up to <paramref name="wait"/> for their closes to go (a quitting game's, which
    /// the process's end would cut off).
    /// </summary>
    void End(std::chrono::milliseconds wait = {});

private:
    using Clock = std::chrono::steady_clock;

    /// <summary>Fails with <paramref name="refusal"/>, saying why in the log.</summary>
    Stage Fail(MCServiceRefusal refusal, std::string_view why);
    /// <summary>The game as the log names it: its code, or that it's being hosted.</summary>
    std::string_view LogName() const;

    MCNetSwitch& _Net;
    std::shared_ptr<MCServiceSignaling> _Signaling;
    std::shared_ptr<MCIceTransport> _Transport;
    bool _Hosting = false;
    bool _Public = false;
    bool _KeepPlace = false;
    bool _UnlistedTold = false;
    std::string _Code;
    Stage _Stage = Stage::Service;
    std::optional<MCServiceRefusal> _Refusal;
    Clock::time_point _AskedAt;
    std::chrono::milliseconds _ServiceWait;
    /// <summary>Port-only (Redux HD), a guest: the new host (the service's count of them) its link was opened for.</summary>
    int32_t _ReachedFor = 0;
    /// <summary>A guest's link to its host: when it began opening, and how long it may take (the transport's own wait, and more).</summary>
    Clock::time_point _ReachingSince;
    std::chrono::milliseconds _ReachWait;
};
