#pragma once

// Port-only (Redux HD; SPEC-mco-rooms.md): MechCommander Online in the game: the player's account (signed in, a guest's
// profile, signed out), MCO's Redux rooms while INTERNET lists them, the room the player is in, and its matches, which
// the game plays itself on this computer's loopback, carried over MCO's relay by the bridge (network/MCMcoBridge.h) as
// MCO's helper carries a launcher's game. MCO's services are asked on a thread of its own (each request takes a moment,
// and the lobby and a room are polled about once a second, as MCO's launcher polls them); the screens read a copy of
// what it has heard (<see cref="MCMcoRooms::Seen"/>) and ask for what the player does. Nothing of MCO's runs.

#include "network/MCMcoApi.h"
#include "network/MCMcoBridge.h"
#include "network/MCMcoKeys.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

/// <summary>What MCO in the game is made with: the game's set at its start (Main.cpp), the tests their own.</summary>
struct MCMcoSetup
{
    /// <summary>Makes a transfer for MCO's services (the platform's): none, and there's no MCO in the game.</summary>
    std::function<std::unique_ptr<MCHttpSource::MCGet>()> Get;
    /// <summary>Who this copy is to MCO, and where its services are.</summary>
    MCMcoApi::MCClient Client;
    /// <summary>Where the sign-in is kept (none: nothing is kept between starts).</summary>
    std::shared_ptr<MCMcoKeys> Keys;
    /// <summary>A match's connections to its relay (TLS with the computer's trust; the tests' plain TCP).</summary>
    std::function<MCMcoBridge::MCDial(const MCMcoApi::MCMatch& match)> Dial;
    /// <summary>The game data's fingerprint as MCO takes it (network/MCMcoContent.h), or why it couldn't be made.</summary>
    std::function<std::expected<std::string, std::string>()> Content;
    /// <summary>A free port for the host's game, TCP and UDP (0: none); none given, the computer's own.</summary>
    std::function<uint16_t()> GamePort;
    /// <summary>How often the lobby and a room are polled: about once a second, as MCO's launcher (850-1150 ms).</summary>
    static constexpr std::chrono::milliseconds DefaultPollLeast{850};
    static constexpr std::chrono::milliseconds DefaultPollMost{1150};
    std::chrono::milliseconds PollLeast = DefaultPollLeast;
    std::chrono::milliseconds PollMost = DefaultPollMost;
    /// <summary>How long the host's game has to answer its session query before the ticket is asked (the launcher's).</summary>
    static constexpr int DefaultHostGameMs = 45000;
    int HostGameMs = DefaultHostGameMs;
    /// <summary>
    /// Port-only (Redux HD): how long a game an internet game rolled over to waits for MCO to hand it the game's room
    /// (MCMcoRooms::TakeBoth) before hosting a new one: the old host's hand-on comes as it leaves, a moment before.
    /// </summary>
    static constexpr std::chrono::milliseconds DefaultHandOnWait{10000};
    std::chrono::milliseconds HandOnWait = DefaultHandOnWait;
    /// <summary>
    /// Port-only (Redux HD): how long a room's polls may fail in a row (MCO unreachable, busy) before the room is given
    /// up: about ten of the launcher's polls, however far apart MCO's retry_after and the failures' gaps put them.
    /// </summary>
    static constexpr std::chrono::milliseconds DefaultRoomLostAfter{10000};
    std::chrono::milliseconds RoomLostAfter = DefaultRoomLostAfter;
    /// <summary>
    /// Port-only (Redux HD): set as MCO's thread is stopped (the game's quit), so a relay's connection or handshake under
    /// way (MCMcoBridge::TlsDial's, given it) gives up at once; none, they take their time limits.
    /// </summary>
    std::shared_ptr<std::atomic<bool>> Quit;
    /// <summary>How long a guest waits before trying again a match the relay or its host wasn't ready for.</summary>
    static constexpr std::chrono::milliseconds DefaultMatchRetryEvery{3000};
    std::chrono::milliseconds MatchRetryEvery = DefaultMatchRetryEvery;
};

/// <summary>
/// Port-only (Redux HD; SPEC-mco-hosting.md): an internet game this game hosts, which is also a room in MCO's lobby.
/// </summary>
struct MCMcoBoth
{
    /// <summary>The game's name and its most players.</summary>
    std::string Name;
    int32_t MaxPlayers = 0;
    /// <summary>A private game's code, the room's password; none for a public game.</summary>
    std::string Password;
    /// <summary>
    /// The host's player name: a guest's profile takes it before the room is hosted, as JOIN GAME's does (none: the
    /// name INTERNET opened with stays).
    /// </summary>
    std::string GuestName;
    /// <summary>The internet session's port in the game's own network, and the links MCO's guests come in on there.</summary>
    uint16_t GamePort = 0;
    MCMcoBridge::MCCarry Carry;
};

/// <summary>Where the player stands with MCO.</summary>
enum class MCMcoAccount : uint8_t
{
    /// <summary>Not signed in (or not yet known: a kept sign-in is being resumed while <see cref="MCMcoSeen::Busy"/>).</summary>
    SignedOut,
    /// <summary>Signed in to an account.</summary>
    SignedIn,
    /// <summary>Playing on a guest's profile.</summary>
    Guest,
    /// <summary>The account is signed in on another computer: "Sign in here instead?" waits for the player.</summary>
    OtherComputer,
};

/// <summary>A match's part the game plays, as far as it has gone.</summary>
enum class MCMcoMatchStage : uint8_t
{
    /// <summary>No match.</summary>
    None,
    /// <summary>MCO and its relay are being asked for the match: "Connecting to the match...".</summary>
    Starting,
    /// <summary>The host's game is to host the match on <see cref="MCMcoSeen::GamePort"/> (the game does it).</summary>
    HostGame,
    /// <summary>A guest's game is to join the bridge at 127.0.0.1:<see cref="MCMcoSeen::GamePort"/>.</summary>
    JoinGame,
    /// <summary>The game is in the match, carried over the relay.</summary>
    Playing,
};

/// <summary>A line of the room's chat as the screens show it.</summary>
struct MCMcoChatLine
{
    /// <summary>MCO's id for it; 0 for the player's own line on its way.</summary>
    int64_t Id = 0;
    /// <summary>Who said it; none for MCO's own line (a player joining, leaving or taken out).</summary>
    std::string Name;
    std::string Text;
    /// <summary>The player's own line's request id, by which MCO's copy of it takes its place.</summary>
    std::string RequestId;
    /// <summary>Its sayer's MCO id; empty for MCO's own line.</summary>
    std::string SenderId;
    /// <summary>MCO's own line: what happened (its room_event: "joined", "left"...) and to whom; empty otherwise.</summary>
    std::string Event;
    std::string About;
    bool operator==(const MCMcoChatLine&) const = default;
};

/// <summary>The room the player is in, as its last poll had it.</summary>
struct MCMcoRoomSeen
{
    std::string RoomId;
    std::string Name;
    bool Hosting = false;
    /// <summary>The room's players, the host first, each READY or not.</summary>
    std::vector<MCMcoApi::MCRoomPlayer> Players;
    int32_t MaxPlayers = 0;
    /// <summary>The host's name (the players' host's, else the room's).</summary>
    std::string Host;
    /// <summary>The room's chat, oldest first (its last <see cref="MCMcoRooms::ChatLinesKept"/>).</summary>
    std::vector<MCMcoChatLine> Chat;
    /// <summary>Port-only (Redux HD): the room is the internet game this game hosts (MCMcoRooms::HostBoth).</summary>
    bool Both = false;
    bool operator==(const MCMcoRoomSeen&) const = default;
};

/// <summary>What the screens show of MCO: a copy, taken under the model's lock.</summary>
struct MCMcoSeen
{
    MCMcoAccount Account = MCMcoAccount::SignedOut;
    /// <summary>The player's name on MCO (signed in or a guest).</summary>
    std::string Username;
    /// <summary>A request the player is waiting on is under way; <see cref="Doing"/> says what ("Signing in...").</summary>
    bool Busy = false;
    std::string Doing;
    /// <summary>The last thing the player asked for that MCO refused, one sentence; cleared by the next ask.</summary>
    std::string Refusal;
    /// <summary>The lobby has been polled: <see cref="Rooms"/> is MCO's Redux rooms on its stock build.</summary>
    bool Listed = false;
    std::vector<MCMcoApi::MCRoom> Rooms;
    /// <summary>The players online, as the lobby's poll counts them.</summary>
    size_t Online = 0;
    /// <summary>
    /// Port-only (Redux HD): changed only as <see cref="Listed"/>, <see cref="Rooms"/> or <see cref="Online"/> do, so
    /// INTERNET's list is made again only then (<see cref="MCMcoRooms::LobbyRevision"/>).
    /// </summary>
    uint64_t LobbyRevision = 0;
    /// <summary>The lobby's last poll failed: why, in the screens' words (the list keeps what it had).</summary>
    std::string LobbyTrouble;
    /// <summary>The room the player is in.</summary>
    std::optional<MCMcoRoomSeen> Room;
    /// <summary>The room the player was in closed, or they were taken out: why ("Bob left. The room has closed.").</summary>
    std::string Left;
    MCMcoMatchStage Match = MCMcoMatchStage::None;
    /// <summary>The match's port on this computer (<see cref="MCMcoMatchStage::HostGame"/>, JoinGame and on).</summary>
    uint16_t GamePort = 0;
    /// <summary>
    /// The host's game's session name ("MCO " and the match's first 12 hex digits) and its players; for an internet
    /// game hosted on both, the name MCO's players are told as they join it (MCMcoSeats::JoinName). Empty with no match.
    /// </summary>
    std::string SessionName;
    int32_t Capacity = 0;
    /// <summary>The player's name in the match, as MCO's launcher passes it to the game.</summary>
    std::string MatchName;
    /// <summary>
    /// Port-only (Redux HD): a guest of an internet game sits quietly in its host's MCO room (MCMcoRooms::Sit), with
    /// this player's MCO id, which the host's game is told.
    /// </summary>
    bool Seated = false;
    std::string ClientId;
    /// <summary>The room the last seat asked for was in, once MCO answered (<see cref="Seated"/>: taken or not).</summary>
    std::string SeatRoom;
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "When MCO doesn't answer"): the internet game's room was given up as
    /// MCO stopped answering its polls; cleared as the game's room is hosted there again.
    /// </summary>
    bool BothUnreachable = false;
    /// <summary>Each change bumps it: a screen redraws only when it has moved on.</summary>
    uint64_t Revision = 0;
};

/// <summary>MCO in the game (see the file's comment). One at a time: <see cref="Setup"/> makes it, the game owns it.</summary>
class MCMcoRooms
{
public:
    /// <summary>Makes MCO in the game with <paramref name="setup"/> (none with no transfer), the last one stopped.</summary>
    static void Setup(MCMcoSetup setup);
    /// <summary>Stops it (the game quitting): its thread ended, the player out of MCO's lobby or room.</summary>
    static void Release();
    /// <summary>Whether MCO is in the game (a transfer was set up).</summary>
    static bool Available();
    /// <summary>Whether the game is playing MCO's match (its game joining or in it): its room's end goes back to MCO's.</summary>
    static bool InMatch();
    /// <summary>MCO in the game; only while <see cref="Available"/>.</summary>
    static MCMcoRooms& Now();

    explicit MCMcoRooms(MCMcoSetup setup);
    ~MCMcoRooms();
    MCMcoRooms(const MCMcoRooms&) = delete;
    MCMcoRooms& operator=(const MCMcoRooms&) = delete;

    // The account (SIGN IN, CREATE ACCOUNT, PLAY AS GUEST, the other computer's question, SECURE PROFILE, SIGN OUT).
    // Each is a request on the model's thread; Seen says how it went.

    /// <summary>Resumes the sign-in kept from the last start, once (INTERNET's first show does it).</summary>
    void Resume();
    void SignIn(std::string email, std::string password);
    void CreateAccount(std::string name, std::string email, std::string password);
    void PlayAsGuest(std::string name);
    /// <summary>The answer to "You're signed in on another computer. Sign in here instead?".</summary>
    void TakeOver(bool here);
    void SecureProfile(std::string email, std::string password);
    void SignOut();

    // The lobby, while INTERNET shows it: the player registered in MCO's lobby and its rooms polled; out of it after.

    /// <summary>
    /// The lobby opened. With <paramref name="guestName"/> (INTERNET's player name, the screens' way: they have no
    /// sign-in of their own), a player not signed in plays as a guest under it, and a guest takes it as their name.
    /// </summary>
    void OpenLobby(std::string guestName = {});
    void CloseLobby();

    // The room: JOIN GAME on a room (its password, when locked), HOST GAME, LEAVE, the host's START.

    /// <summary>JOIN GAME on a room; a guest takes <paramref name="guestName"/> as their name first, when given.</summary>
    void Join(std::string roomId, std::string password, std::string guestName = {});
    void Host(std::string name, int32_t maxPlayers, std::string password);
    void Leave();

    // Port-only (Redux HD; SPEC-mco-hosting.md): an internet game on MCO too. Nothing of it is said on the screens: a
    // room or a seat MCO refuses is only logged, and the game plays on our service alone.

    /// <summary>The internet game this game hosts is also hosted as an MCO room (left by <see cref="LeaveBoth"/>).</summary>
    void HostBoth(MCMcoBoth both);
    /// <summary>The internet game's MCO room left, if it's the room this game is in (one MCO refused, nothing).</summary>
    void LeaveBoth();
    /// <summary>
    /// SPEC-mco-hosting.md's "When the host leaves": the host's LEAVE hands its internet game on, and the game's MCO
    /// room with it: handed to the player <paramref name="clientId"/> in it (transfer_host, its match first closed),
    /// then left, so it goes on under the game's new host. Refused, the room is left all the same (it closes, and the
    /// new host hosts another: <see cref="TakeBoth"/>).
    /// </summary>
    void HandOnBoth(std::string clientId);
    /// <summary>
    /// The internet game this game was a guest of has rolled over to it: its quiet seat in the game's MCO room becomes
    /// the host's room on both (as <see cref="HostBoth"/> leaves it) once MCO says this game hosts it, the old host's
    /// hand-on; past MCMcoSetup::HandOnWait, or with the room gone (its host crashed: MCO closes it), the seat is let
    /// go and <paramref name="both"/> hosted as a new room. With no quiet seat, a new room at once.
    /// </summary>
    void TakeBoth(MCMcoBoth both);
    /// <summary>
    /// Port-only (Redux HD): the internet game's MCO room, kept through its host's REMATCH (network/MCMcoSeats.h), is the
    /// room hosted again's: MCO's guests come in on its session's <paramref name="gamePort"/> and its links
    /// (<paramref name="carry"/>), the match's game gone with its own. Nothing without such a room.
    /// </summary>
    void RetieBoth(uint16_t gamePort, MCMcoBridge::MCCarry carry);
    /// <summary>The internet game's room describes <paramref name="description"/> (its mission) for <paramref name="maxPlayers"/>.</summary>
    void Describe(std::string description, int32_t maxPlayers);
    /// <summary>
    /// A guest of an internet game sits in its host's MCO room, READY, never playing its match; with no player on MCO
    /// yet (INTERNET never opened its lobby), the kept sign-in, else a guest's profile as <paramref name="guestName"/>.
    /// </summary>
    void Sit(std::string roomId, std::string name, int32_t maxPlayers, std::string password,
             std::string guestName = {});
    /// <summary>The guest's seat is let go (the guest left the game).</summary>
    void Unsit();
    /// <summary>
    /// The internet game's room starts on MCO (MCO's START): its host's LET IN, or its BEGIN PLANNING with no one let in
    /// (<paramref name="battle"/>). MCO's players come into the game through the relay, carried into its network. A
    /// room MCO won't start leaves MCO for the battle, quietly; LET IN's failure is said (<see cref="LetInFailedText"/>).
    /// A room already started is left as it is.
    /// </summary>
    void StartBoth(bool battle);
    /// <summary>The internet game's match is over (its scenario ended): MCO's session closed, the room waiting again.</summary>
    void BothMatchOver();
    /// <summary>
    /// Port-only (Redux HD): the host's LET IN came to nothing, none of MCO's players let in having joined the game
    /// (MCMcoSeats::ArriveWait, or they all left MCO's room): MCO's match called off, the room waiting again, and LET IN
    /// said to have failed when <paramref name="failed"/> (one let in still waits in the room); with all gone there's
    /// no one to name, and the next to come waits as any player.
    /// </summary>
    void CallOffBoth(bool failed);
    /// <summary>
    /// The internet game's room takes the player <paramref name="clientId"/> out (kick_peer: the host's REMOVE, and again
    /// should they come back while kept out). MCO's refusal is only logged.
    /// </summary>
    void Kick(std::string clientId);
    void Start();
    /// <summary>The room's closing said (its OK): <see cref="MCMcoSeen::Left"/> cleared.</summary>
    void ClearLeft();
    /// <summary>
    /// Says <paramref name="text"/> in the room's chat: shown at once, MCO's copy taking its place as a poll brings it;
    /// one MCO refuses gives way to why.
    /// </summary>
    void Say(std::string text);
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "The chat"): <paramref name="text"/>, a line of the internet game's
    /// room, said in its MCO room too from this game's own seat there (the host's room on both, or a guest's quiet seat):
    /// nothing shown, a refusal only logged. Nothing without such a seat.
    /// </summary>
    void SayBoth(std::string text);

    // The match, as the game plays it (the screens act on MCMcoSeen::Match and say how it went).

    /// <summary>The game couldn't host or join the match: it's called off (the host's), or left (a guest's).</summary>
    void GameFailed();
    /// <summary>The game is in the match (its session joined, or hosted with the bridge open).</summary>
    void GameInMatch();
    /// <summary>The game's match is over (its session left or ended): the player is back in the room.</summary>
    void GameEnded();

    /// <summary>What the screens show, as last heard.</summary>
    MCMcoSeen Seen() const;
    /// <summary>The revision of what <see cref="Seen"/> would give (cheap: a screen asks each frame).</summary>
    uint64_t Revision() const;
    /// <summary>Port-only (Redux HD): <see cref="MCMcoSeen::LobbyRevision"/> alone, without the copy.</summary>
    uint64_t LobbyRevision() const;
    /// <summary>Port-only (Redux HD): MCO's Redux rooms once the lobby is listed (none before), without the rest's copy.</summary>
    std::vector<MCMcoApi::MCRoom> ListedRooms() const;
    /// <summary>Port-only (Redux HD): <see cref="MCMcoSeen::Refusal"/> alone, read each frame by the room.</summary>
    std::string Refusal() const;
    /// <summary>Port-only (Redux HD): <see cref="MCMcoSeen::SessionName"/> alone, asked at the door.</summary>
    std::string SessionName() const;

    /// <summary>What the room's host START needs: two players at least, every guest READY (MCO's launcher's rule).</summary>
    static bool Startable(const MCMcoRoomSeen& room);

    /// <summary>A refusal of MCO's in the screens' words (one sentence, sentence case).</summary>
    static std::string RefusalText(const MCMcoApi::MCError& error);
    /// <summary>
    /// Why the player is no longer in the room, in a sentence naming its host (or <paramref name="by"/>, who took the
    /// player out).
    /// </summary>
    static std::string LeftText(std::string_view why, std::string_view host, bool inMatch, std::string_view by = {});
    /// <summary>A line of the room's chat as the screens show it; none for one with nothing to show.</summary>
    static std::optional<MCMcoChatLine> ChatLineOf(const MCMcoApi::MCRoomMessage& message);

    /// <summary>
    /// Port-only (Redux HD): the wait before MCO is asked again after <paramref name="failed"/> asks in a row it refused
    /// or didn't answer: <paramref name="gap"/> (the launcher's cadence, jittered: PollGap) for the first, then twice as
    /// long each time, <see cref="FailureDoublingsMost"/> times at most (about half a minute).
    /// </summary>
    static std::chrono::milliseconds FailureGap(std::chrono::milliseconds gap, int failed);
    static constexpr int FailureDoublingsMost = 5;

    /// <summary>The room's chat lines kept, and the longest line said (the room's chat box's, as the room screen's).</summary>
    static constexpr size_t ChatLinesKept = 100;
    static constexpr size_t SayMost = 255;

    /// <summary>The screens' words.</summary>
    static constexpr std::string_view SigningInText = "Signing in...";
    static constexpr std::string_view CreatingText = "Making your account...";
    static constexpr std::string_view ResumingText = "Signing in to MechCommander Online...";
    static constexpr std::string_view JoiningFormat = "Joining {}...";
    static constexpr std::string_view HostingText = "Setting up your room...";
    static constexpr std::string_view ConnectingText = "Connecting to the match...";
    static constexpr std::string_view UnreachableText = "MechCommander Online can't be reached. Try again later.";
    static constexpr std::string_view ChangedText = "MechCommander Online has changed. Update Redux HD to play there.";
    static constexpr std::string_view WrongSignInText = "Wrong email or password.";
    static constexpr std::string_view ThreeAccountsText = "This computer has made its three accounts. Sign in to one "
                                                          "of them.";
    static constexpr std::string_view TooManyText = "Too many tries. Wait a minute.";
    static constexpr std::string_view FullFormat = "{} is full.";
    static constexpr std::string_view StartedFormat = "{} has started.";
    static constexpr std::string_view NoMatchText = "Couldn't connect to the match. Try again.";
    static constexpr std::string_view OtherDataText = "This room plays other game data than yours.";
    static constexpr std::string_view NoBuildText = "MechCommander Online names no build for its Redux rooms.";
    static constexpr std::string_view GoneText = "The room has closed.";
    /// <summary>A room the joining line can't name (gone from the list as it's asked).</summary>
    static constexpr std::string_view SomeRoom = "the room";
    static constexpr std::string_view RoomClosedFormat = "{} left. The room has closed.";
    static constexpr std::string_view MatchEndedFormat = "{} left. The match has ended.";
    static constexpr std::string_view RemovedFormat = "{} removed you from the room.";
    static constexpr std::string_view NotSentText = "Your message wasn't sent.";
    /// <summary>Port-only (Redux HD): the host's LET IN failed (MCO refused START, or its relay can't be reached).</summary>
    static constexpr std::string_view LetInFailedText = "Couldn't let them in. Try again.";
    /// <summary>A guest's name when INTERNET's isn't one MCO takes (MCO's launcher names every new guest so).</summary>
    static constexpr std::string_view GuestNameNone = "Player";
    /// <summary>INTERNET's <paramref name="name"/> as a guest's: MCO's own form of it, or GuestNameNone.</summary>
    static std::string GuestName(const std::string& name);

private:
    /// <summary>A request of the player's, run on the model's thread.</summary>
    using MCJob = std::function<void()>;

    void Post(MCJob job);
    void Run();
    /// <summary>The lobby or the room polled when due, a guest's match started; when to look again.</summary>
    std::chrono::steady_clock::time_point Tend();
    std::chrono::milliseconds PollGap();
    /// <summary>
    /// The wait before MCO is asked again, <paramref name="failed"/> asks in a row having failed (FailureGap) and MCO
    /// having asked for <paramref name="asked"/> (retry_after, RetryAfterMost at most): the longer.
    /// </summary>
    std::chrono::milliseconds RetryGap(int failed, std::chrono::seconds asked);
    /// <summary>
    /// A poll MCO refused or didn't answer: the next waits as long as it asked (retry_after), and longer after each
    /// failure in a row (FailureGap).
    /// </summary>
    void HoldPolls(const MCMcoApi::MCError& error);
    /// <summary>The internet game's room's description held (a match on, a failure's retry time) asked for once it's due.</summary>
    void DescribeHeld();

    // On the model's thread.

    /// <summary>The sign-in kept from the last start resumed, once; <paramref name="quiet"/>: the screens told nothing.</summary>
    void DoResume(bool quiet = false);
    /// <summary>
    /// Port-only (Redux HD): the player on MCO, loaded or made in the one step the lobby, hosting and seating share: the
    /// kept sign-in resumed (once), else, with <paramref name="guestName"/>, a guest's profile under it (an account's
    /// sign-in kept waits for the player). Whether there's a player on MCO now.
    /// </summary>
    bool Identified(const std::string& guestName, bool quiet);
    void Activated(const MCMcoApi::MCSignIn& signIn, bool takeOver);
    void SignedIn(const MCMcoApi::MCSignIn& signIn, std::string peerToken);
    /// <summary>
    /// A guest's profile made as <paramref name="name"/>, the player's; <paramref name="quiet"/>: the screens told
    /// nothing, a refusal only logged. Whether MCO took it.
    /// </summary>
    bool DoGuest(const std::string& name, bool quiet = false);
    /// <summary>A guest takes <paramref name="name"/> (one MCO takes, else GuestNameNone) as their name, kept.</summary>
    void Rename(const std::string& name);
    /// <summary>The guest's profile kept in the system's store (said in the log when it can't be).</summary>
    void KeepGuest();
    void DoSignOut();
    void Forget();
    bool Registered();
    void PollLobby();
    void PollRoom();
    /// <summary>The game's data read and the player registered; <paramref name="quiet"/>: the screens told nothing.</summary>
    bool Prepared(bool quiet = false);
    /// <summary>
    /// Asks MCO for the build its Redux rooms play when none is known: at the retry time (the background's), or at once
    /// (<paramref name="now"/>: a press's).
    /// </summary>
    void AskStock(bool now);
    /// <summary>Whether MCO's build is known, asked at once if not (a press's: HOST GAME, a game hosted there too).</summary>
    bool StockKnown();
    void DoJoin(const std::string& roomId, std::string password);
    void DoHost(const std::string& name, int32_t maxPlayers, std::string password);
    void DoHostBoth(MCMcoBoth both);
    void DoDescribe(const std::string& description, int32_t maxPlayers);
    void DoSit(const std::string& roomId, const std::string& name, int32_t maxPlayers, std::string password);
    /// <summary>
    /// The seat let go here, quietly, MCO not asked (a guest's seat in its host's room, the host's room on both, any
    /// room): the quiet seat's and the internet game's room's state with it, and <paramref name="left"/> said as why, when
    /// given. Leaving, the room gone and a sign-out all end here.
    /// </summary>
    void LetSeatGo(std::string left = {});
    void DoLeave();
    void DoStart();
    void DoSay(const std::string& text, const std::string& requestId);
    /// <summary>A poll's chat lines into the room's, the player's own taking their places.</summary>
    void TakeMessages(const std::vector<MCMcoApi::MCRoomMessage>& messages);
    void PlayAsGuest(const MCMcoApi::MCMatch& match);
    void HostMatch(const MCMcoApi::MCMatch& match);
    void DoStartBoth(bool battle);
    void DoKick(const std::string& clientId);
    void DoHandOnBoth(const std::string& clientId);
    void DoTakeBoth(MCMcoBoth both);
    /// <summary>The internet game's room (or the quiet seat being taken over) left, quietly.</summary>
    void DoLeaveBoth();
    /// <summary>A quiet seat being taken over (<see cref="TakeBoth"/>), as a poll found its room: hosted now, or not yet.</summary>
    void TakeOverRoom(const MCMcoApi::MCRoomState& state);
    /// <summary>The room being taken over gone or not handed on in time: hosted as a new room.</summary>
    void HostTaken();
    /// <summary>The internet game's room off MCO for the battle (MCO won't start it): left quietly, with why.</summary>
    void OffForBattle(std::string_view why);
    void EndMatch(bool played);
    /// <summary>The match's bridges stopped, their links with them.</summary>
    void StopBridges();
    /// <summary>The match let go here, MCO not asked (its bridges stopped first): none shown.</summary>
    void MatchGone();
    /// <summary>The room left behind (closed, or the player taken out), with why.</summary>
    void LeftRoom(std::string why);
    void Refused(const MCMcoApi::MCError& error);
    void Refused(std::string text);
    /// <summary>Signs the player out where MCO says their sign-in is no longer good.</summary>
    bool SignsOut(const MCMcoApi::MCError& error);
    /// <summary>
    /// Port-only (Redux HD): a room whose polls have failed for MCMcoSetup::RoomLostAfter given up now, not at the next
    /// poll MCO asked to wait for (its retry_after).
    /// </summary>
    void GiveUpLostRoom();

    /// <summary>Changes what the screens see under the lock, bumping its revision.</summary>
    template <typename Change> void Show(Change change)
    {
        const std::scoped_lock lock(_Lock);
        change(_Seen);
        _Seen.Revision++;
    }

    MCMcoSetup _Setup;
    std::unique_ptr<MCHttpSource::MCGet> _Transfer;
    std::unique_ptr<MCMcoApi::MCService> _Service;

    mutable std::mutex _Lock;
    std::condition_variable _Wake;
    std::deque<MCJob> _Jobs;
    bool _Stopping = false;
    MCMcoSeen _Seen;

    // The model's thread's own (never touched by another).
    MCMcoApi::MCPeer _Peer;
    std::optional<MCMcoApi::MCSignIn> _Waiting;
    /// <summary>
    /// The kept sign-in resumed, or there's none to resume. Port-only (Redux HD; review WIP 15, MCO 4): one MCO didn't
    /// take for a while (unreachable, busy) is tried again from _ResumeAt (RetryGap after _ResumeFailed in a row).
    /// </summary>
    bool _Resumed = false;
    std::chrono::steady_clock::time_point _ResumeAt;
    int _ResumeFailed = 0;
    /// <summary>An account's sign-in was kept: no guest is made in its place.</summary>
    bool _AccountKept = false;
    bool _LobbyWanted = false;
    bool _InLobby = false;
    std::optional<MCMcoApi::MCSeat> _Seat;
    std::string _Content;
    std::string _Stock;
    /// <summary>
    /// Port-only (Redux HD; review WIP 15, MCO 5): when the stock build is asked again after MCO's answer failed or named
    /// none (RetryGap after _StockFailed in a row, MCO's retry_after the least), never at each lobby poll.
    /// </summary>
    std::chrono::steady_clock::time_point _StockAt;
    int _StockFailed = 0;
    std::chrono::steady_clock::time_point _NextPoll;
    /// <summary>How long MCO asked the last poll's next to wait (retry_after; none after an answer).</summary>
    std::chrono::seconds _PollHeld{0};
    /// <summary>Port-only (Redux HD): the last poll failed, and the polls (the lobby's or a room's) failed in a row.</summary>
    bool _PollFailed = false;
    int _PollsFailed = 0;
    std::optional<MCMcoApi::MCMatch> _Match;
    /// <summary>The match a guest played last (not played again while its start signal stays).</summary>
    std::string _Played;
    std::unique_ptr<MCMcoBridge::MCGuest> _Guest;
    std::unique_ptr<MCMcoBridge::MCHost> _Hosted;
    bool _GameIn = false;
    /// <summary>
    /// Since when the room's polls have failed in a row (none: its last was answered); a guest's tries at the match the
    /// room started, and the last's time.
    /// </summary>
    std::optional<std::chrono::steady_clock::time_point> _RoomFailingSince;
    int _MatchTries = 0;
    std::chrono::steady_clock::time_point _MatchTried;
    /// <summary>Port-only (Redux HD; review WIP 15, MCO 3): the match (its session) the tries are at; another starts afresh.</summary>
    std::string _MatchTriesFor;
    /// <summary>Set by the screens' thread when the game couldn't host: the wait for its answer gives up at once.</summary>
    std::atomic<bool> _Cancel = false;
    /// <summary>Port-only (Redux HD): the internet game the room is (the host's), its description and seats told.</summary>
    std::optional<MCMcoBoth> _Both;
    std::string _Described;
    int32_t _DescribedMax = 0;
    /// <summary>
    /// A description asked for while a match is on MCO, which refuses a room's edit until its session closes (HTTP 409,
    /// "Finish the current game/session before editing the room."): told once the match ends. One MCO didn't take (busy,
    /// not answering): asked again at a poll's answer once its retry time has come (_DescribeAt: MCO's retry_after, or
    /// longer after each failure in a row, _DescribeFailed), a newer one held till then too.
    /// </summary>
    std::optional<std::pair<std::string, int32_t>> _HeldDescription;
    std::chrono::steady_clock::time_point _DescribeAt;
    int _DescribeFailed = 0;
    /// <summary>A guest's quiet seat, and the match its room runs (reported as running: its game is in it, on our links).</summary>
    bool _Silent = false;
    std::string _SilentMatch;

    /// <summary>Port-only (Redux HD): the quiet seat's room being taken over (TakeBoth), until when.</summary>
    struct MCTaking
    {
        MCMcoBoth Both;
        std::chrono::steady_clock::time_point Until;
    };

    std::optional<MCTaking> _Taking;

    std::thread _Thread;
};
