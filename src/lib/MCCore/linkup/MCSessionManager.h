#pragma once

// Original source: mcx\linkup\sessionmanager.cpp (and the inline getters of sessionmanager.h): the game's DirectPlay
// session layer. It enumerates connections (TCP/IP, IPX, modem, serial, lobby), hosts, lists and joins sessions, tracks
// the players and groups, runs a receive pass that sorts incoming messages into queues, and on top of DirectPlay
// implements guaranteed, ordered delivery (per-player send counters, verify lists, resends), latency measurement and
// server switching.
//
// Port: DirectPlay is the port's stand-in, MCDirectPlay (platform/MCDirectPlay.h), over TCP/UDP. It offers the TCP/IP
// and IPX connections only, so the modem, serial and lobby paths find nothing (as on a machine without them). The
// "receive thread" was never a thread: ProcessMessages calls ReceiveThread each frame. DPIDs are uint32_t.

#include "linkup/MCFidpNetworkProtocol.h"
#include "linkup/MCLinkupMessages.h"
#include "network/MCInternetPlace.h"

#include <functional>

enum class MCServiceRefusal;
class MCDirectPlay;
class MCInternetGame;
class MCFidpGroup;
class MCFidpMessage;
class MCFidpPlayer;
class MCFidpSession;

/// <summary>
/// Whether a DirectPlay lobby started the game (the session's start-up sets it from
/// <see cref="MCSessionManager::WasLaunchedFromLobby"/>). Lobby games take their player count from the session and
/// skip the pre-numbering message queues.
/// </summary>
extern bool LaunchedFromLobby;

/// <summary>
/// Command-line lobby launch arguments for hosting or joining a multiplayer session directly.
/// </summary>
struct MCLobbyLaunchArgs
{
    bool Active = false;
    bool IsHost = false;
    std::string Address;
    std::string PlayerName;
    std::string SessionName;
    int32_t MaxPlayers = 6;
    /// <summary>
    /// Port-only (the personal build): the start is a rejoin (-rejoin, from network/MCRejoinNote.h): a join that fails
    /// says why (the room gone, full or started).
    /// </summary>
    bool Rejoin = false;
    /// <summary>
    /// Port-only (Redux HD): a guest's start again into its room: the player it was there (-was, its id), for its join
    /// card (MCJoinCard), so the room takes it back as itself; 0 none.
    /// </summary>
    uint32_t WasPlayer = 0;
    /// <summary>
    /// Port-only (the personal build): the command line the lobby started the game with, whole (a restart into an
    /// update starts again with it: network/MCRejoinNote.h).
    /// </summary>
    std::string CommandLine;
    /// <summary>
    /// Port (Redux HD): an internet game (-internet): hosted on the service, or joined by its code (the Address),
    /// through network/MCInternetGame.
    /// </summary>
    bool Internet = false;
    /// <summary>
    /// Port (Redux HD): an internet game is public (-public): a host's listed and its links through relays only; a
    /// guest's links through relays only (it knew the game public: from the list, or a guest of it before).
    /// </summary>
    bool Public = false;
    /// <summary>
    /// Port (Redux HD): a host's internet game comes back to its place on the service (-place code token, from the
    /// rejoin note of a host restarting into an update): the same code, its guests joining it again.
    /// </summary>
    std::optional<MCInternetPlace> Place;
    /// <summary>
    /// Port (Redux HD): the room was one the menus opened (-menus, from the rejoin note): once the game is back in it, the
    /// game is the menus' again, its room's EXIT going back to the games rather than ending the game.
    /// </summary>
    bool FromMenus = false;
};

extern MCLobbyLaunchArgs LobbyLaunchArgs;

/// <summary>Port-only (the personal build): why a lobby's join found no room to join (rejoin's message says).</summary>
enum class MCRoomRefusal : uint8_t
{
    /// <summary>No room at the address (gone, or never there).</summary>
    Gone,
    /// <summary>The room is there, with every place taken.</summary>
    Full,
    /// <summary>The room is there, its match started (it takes no new players).</summary>
    Started,
    /// <summary>
    /// Port: the room's host refused this game at the door, as it lacks options the match plays
    /// (MCSessionManager::RefusalReason names them).
    /// </summary>
    Lacks,
    /// <summary>
    /// Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): the room's host removed this game a while ago, and it is
    /// kept out a while yet (MCInternetGame::KeptOut).
    /// </summary>
    Removed,
    /// <summary>Port-only (Redux HD), the games service's own: this game must update to play online.</summary>
    Update,
    /// <summary>Port-only (Redux HD), the games service's own: this copy is blocked from online games.</summary>
    Banned,
    /// <summary>Port-only (Redux HD), the games service's own: too many tries a while.</summary>
    TooManyTries,
    /// <summary>Port-only (Redux HD), the games service's own: too many players on the joiner's network are in games.</summary>
    Crowded,
    /// <summary>
    /// Port-only (Redux HD): the service or the room's host not reached (its link away, a dropped place), which trying
    /// again can clear.
    /// </summary>
    Unreached,
};

/// <summary>
/// Port-only (Redux HD): the one reading of an internet game's refusal by the games service (none: not reached) that
/// every way in takes: JOIN (MCGameJoin::RefuseFor), a lobby's join (MCSessionManager) and the automatic rejoin
/// (MCLobbyUpdate).
/// </summary>
MCRoomRefusal MCRoomRefusalOf(std::optional<MCServiceRefusal> refusal);

/// <summary>
/// Port-only (Redux HD): whether waiting doesn't clear <paramref name="refusal"/> (a match started, a removal's time, an
/// update, a block, too many tries, a crowded network, options lacking): the automatic rejoin stops at it, where a room
/// gone, full or not reached may come back within its wait.
/// </summary>
bool MCRefusalLasts(MCRoomRefusal refusal);

/// <summary>
/// Port-only (Redux HD): what every way in says of a refusal of the games service's own (an update, a block, too many
/// tries, a crowded network); none for the room's.
/// </summary>
std::optional<std::string_view> MCServiceOwnText(MCRoomRefusal refusal);

/// <summary>Port: what one try at joining the lobby's room came to (MCSessionManager::TryLobbyJoin).</summary>
enum class MCLobbyJoin : uint8_t
{
    /// <summary>In the room.</summary>
    Joined,
    /// <summary>No room to join there (yet): a lobby's start tries again.</summary>
    NoRoom,
    /// <summary>The room refused the join (MCSessionManager::LastRoomRefusal says why).</summary>
    Refused,
    /// <summary>
    /// Port-only (Redux HD), a try that doesn't wait for the host: the room's join under way, its host's answers
    /// awaited; the next try moves it along.
    /// </summary>
    Joining,
};

/// <summary>
/// The game's DirectPlay session. The MultiPlayer object owns it; the ABL debugger's console can make one of its own.
/// </summary>
class MCSessionManager
{
public:
    /// <summary>
    /// Port-only (Redux HD): how long an internet game's rollover waits (MCDirectPlay::SetRolloverReach): the new host
    /// taking the game over on the service, then each guest's link to it through the relays.
    /// </summary>
    static constexpr std::chrono::milliseconds InternetRolloverWait{30000};

    /// <summary>
    /// Makes the session manager for application <paramref name="appGUID"/>: creates the DirectPlay object and
    /// enumerates the connections.
    /// </summary>
    explicit MCSessionManager(const _GUID& appGUID);
    /// <summary>Leaves the session and releases the DirectPlay object.</summary>
    ~MCSessionManager();

    MCSessionManager(const MCSessionManager&) = delete;
    MCSessionManager& operator=(const MCSessionManager&) = delete;

    /// <summary>Performance-counter ticks per millisecond.</summary>
    static uint32_t TicksPerMs();

    /// <summary>Leaves the session and releases the DirectPlay object.</summary>
    void DestroyDirectPlayInterface();

    // ---- connections, sessions, players, groups ----

    /// <summary>The group with id <paramref name="groupID"/>, or null.</summary>
    std::shared_ptr<MCFidpGroup> GetGroup(uint32_t groupID);
    /// <summary>The player with id <paramref name="playerID"/>, or null.</summary>
    std::shared_ptr<MCFidpPlayer> GetPlayer(uint32_t playerID);
    /// <summary>The player with number <paramref name="playerNumber"/>, or null.</summary>
    std::shared_ptr<MCFidpPlayer> GetPlayerNumber(int32_t playerNumber);
    /// <summary>The session hosted or joined (one of <see cref="Sessions"/>), or null.</summary>
    std::shared_ptr<MCFidpSession> CurrentSession() const { return _CurrentSession.lock(); }
    /// <summary>This machine's player (one of <see cref="Players"/>), or null.</summary>
    std::shared_ptr<MCFidpPlayer> MyPlayer() const { return _MyPlayer.lock(); }
    /// <summary>Hosts <paramref name="session"/> and creates this machine's player <paramref name="playerName"/>.</summary>
    /// <returns>0; -1 when DirectPlay refused the session; -2 when the player could not be created.</returns>
    int32_t HostSession(const MCFidpSession& session, std::string_view playerName);
    /// <summary>The enumerated session whose instance GUID is <paramref name="sessionGUID"/>, or null.</summary>
    std::shared_ptr<MCFidpSession> FindMatchingSession(const _GUID& sessionGUID);
    /// <summary>
    /// Joins the enumerated session <paramref name="sessionGUID"/> as <paramref name="playerName"/>, waiting for its
    /// host's answers (up to 5 s each).
    /// </summary>
    /// <returns>0, -1 when no such session, or the DirectPlay error.</returns>
    int32_t JoinSession(const _GUID& sessionGUID, std::string_view playerName);
    /// <summary>
    /// Port-only (Redux HD): what <see cref="BeginJoin"/> and <see cref="TendJoin"/> say while the join waits for its
    /// host's answers (DirectPlay's DPERR_CONNECTING).
    /// </summary>
    static constexpr int32_t JoinUnderWay = static_cast<int32_t>(0x88770212u);
    /// <summary>
    /// Port-only (Redux HD): starts joining the enumerated session <paramref name="sessionGUID"/> as
    /// <paramref name="playerName"/> as <see cref="JoinSession"/> does, without its waits for the host's answers, which
    /// held the game's frames (the menus' joins: LAN, INTERNET, MCO's matches): the join goes on as they come in, moved
    /// along by <see cref="TendJoin"/> each frame. A join under way already is called off first. The session is this
    /// machine's (<see cref="CurrentSession"/>) once its player is made.
    /// </summary>
    /// <returns><see cref="JoinUnderWay"/>, or at once what JoinSession returns.</returns>
    int32_t BeginJoin(const _GUID& sessionGUID, std::string_view playerName);
    /// <summary>Port-only (Redux HD): the join under way (<see cref="BeginJoin"/>) moved along.</summary>
    /// <returns>
    /// <see cref="JoinUnderWay"/> while its host's answers are awaited; then what JoinSession returns (-1 with no join
    /// under way).
    /// </returns>
    int32_t TendJoin();
    /// <summary>Port-only (Redux HD): whether a join is under way (<see cref="BeginJoin"/>).</summary>
    bool Joining() const { return _Join.has_value(); }
    /// <summary>
    /// Port-only (Redux HD): the join under way, if any, called off (CANCEL, or the session left): its link to the host
    /// closed, this machine as it was before the join.
    /// </summary>
    void CallOffJoin();
    /// <summary>Whether every player reported its latency, so a new server can be picked.</summary>
    bool ReadyToChooseServer() const;
    /// <summary>
    /// Whether player <paramref name="fromID"/> may run the session: the server, or a player of the session's host
    /// (who numbers the players and groups while players can still join).
    /// </summary>
    bool SpeaksForSession(uint32_t fromID) const;
    /// <summary>The host closes the session to new players.</summary>
    /// <returns>Whether it was locked (false when not hosting).</returns>
    bool LockSession();
    /// <summary>
    /// Closes this machine's player and the session, and recreates the DirectPlay object. Port-only (Redux HD): a host's
    /// session goes on under another machine (MCDirectPlay::Leave) while <see cref="HandsOn"/>, else it ends for
    /// everyone (MCDirectPlay::Close); <see cref="HandsOn"/> is set again for the next session.
    /// </summary>
    /// <returns>Whether a session was left.</returns>
    bool LeaveSession();
    /// <summary>
    /// Port-only (Redux HD), a host: its leave hands the session on (<see cref="HandsOn"/>) and a machine takes it over
    /// (MCDirectPlay::HasSuccessor).
    /// </summary>
    bool LeaveHandsOn() const;
    /// <summary>
    /// Port-only (SPEC-menus.md, "In the room"), a host whose room closes: it leaves its session at once, the room's
    /// goodbye (network/MCRoomEnd.h's RoomEnds, sent first) still to reach the players <paramref name="told"/>. The
    /// session's DirectPlay, and the internet game whose links it rides, are kept apart from any game, the process's,
    /// and pumped each frame (<see cref="PumpGoodbye"/>), the room shut to new players (off the LAN's searches and the
    /// service's list), until those players have left or <paramref name="wait"/> passes; then it ends as a host's leave
    /// that hands nothing on (MCDirectPlay::Close). It outlives this manager (a way back to the main menu drops the
    /// game). This manager has no session meanwhile: hosting, or a new connection or internet game while the goodbye
    /// rides one, ends the goodbye first, in this game or the next.
    /// </summary>
    void LeaveAfterGoodbye(std::vector<uint32_t> told, std::chrono::milliseconds wait);
    /// <summary>Port-only (Redux HD): whether a goodbye (<see cref="LeaveAfterGoodbye"/>) is under way.</summary>
    static bool SaysGoodbye();
    /// <summary>Port-only (Redux HD): whether a goodbye is under way, or the links its end closed are still held.</summary>
    static bool GoodbyeLingers();
    /// <summary>
    /// Port-only (Redux HD): moves the goodbye along (its links tended, what comes in dropped, the players gone noted;
    /// ended when due), then the links its end closed, each dropped once its joiners have closed theirs: every frame,
    /// with a game or none (MCGuiSystem::RunFrameCallbacks, PumpClosed). On the game's thread only.
    /// </summary>
    static void PumpGoodbye();
    /// <summary>
    /// Port-only (Redux HD), the game's end (network/MCRoomEnd.h's FinishGoodbye): the goodbye and the links its end
    /// closed pumped until they're done (each in its own time at most); an internet game's leaving waits up to
    /// <paramref name="internetWait"/> to reach the service.
    /// </summary>
    static void FinishGoodbye(std::chrono::milliseconds internetWait);
    /// <summary>
    /// Creates group <paramref name="groupName"/> with <paramref name="data"/> attached; DirectPlay puts its id in
    /// <paramref name="groupID"/>.
    /// </summary>
    void CreateGroup(uint32_t& groupID, std::string_view groupName, std::span<const uint8_t> data, uint32_t flags);
    /// <summary>Adds player <paramref name="playerID"/> (0 = this machine's player) to group <paramref name="groupID"/>.</summary>
    /// <returns>Whether the group exists (and the player was found or already in it).</returns>
    bool AddPlayerToGroup(uint32_t groupID, uint32_t playerID);
    /// <summary>Tells <paramref name="player"/> it is out of the game (the host drops a player).</summary>
    /// <returns>0, or -1 when the player has no number (or a removal is under way).</returns>
    int RemovePlayerFromGame(MCFidpPlayer& player);
    /// <summary>Removes player <paramref name="playerID"/> (0 = this machine's player) from group <paramref name="groupID"/>.</summary>
    /// <returns>Whether it was removed.</returns>
    bool RemovePlayerFromGroup(uint32_t groupID, uint32_t playerID);
    /// <summary>Initializes DirectPlay with the connection of kind <paramref name="type"/>.</summary>
    /// <returns>0 or an error.</returns>
    int32_t SetCurrentConnection(MCNetProtocol type);
    /// <summary>Initializes an IPX connection.</summary>
    void ConnectIpx();
    /// <summary>Initializes a TCP/IP connection to <paramref name="ipAddress"/> ("" = search the LAN).</summary>
    void ConnectTcp(std::string_view ipAddress);
    /// <summary>
    /// Port-only (Redux HD): the address of the last TCP/IP connection chosen (<see cref="ConnectTcp"/>): a host's
    /// port, where its next room is hosted again (network/MCRoomEnd.h's REMATCH).
    /// </summary>
    const std::string& TcpAddress() const { return _TcpAddress; }
    /// <summary>Initializes a modem connection dialing <paramref name="phoneNumber"/> on <paramref name="modemName"/>.</summary>
    int32_t ConnectModem(std::string_view phoneNumber, std::string_view modemName);
    /// <summary>Initializes a serial connection with the given port settings.</summary>
    int32_t ConnectComPort(uint32_t port, uint32_t baudRate, uint32_t stopBits, uint32_t parity, uint32_t flowControl);
    /// <summary>Enumerates the modems.</summary>
    /// <returns>Whether the modem connection could be looked at.</returns>
    bool FindModems();
    /// <summary>Modem <paramref name="index"/>'s name, or none.</summary>
    std::optional<std::string> GetModemName(int32_t index) const;
    /// <summary>Whether the game was started by a DirectPlay lobby.</summary>
    static bool WasLaunchedFromLobby();
    /// <summary>
    /// Port-only (Redux HD): whether a launcher's join to <paramref name="address"/> ("host" or "host:port"; empty, as
    /// the launcher's default, 127.0.0.1) reaches its host through this computer's own loopback: through the launcher's
    /// relay here (MechCommander Online's), which the session's other machines can't reach this one through, so it
    /// never takes the session over (MCDirectPlay::NeverTakeOver).
    /// </summary>
    static bool JoinsThroughThisComputer(std::string_view address);
    /// <summary>
    /// Connects the session the lobby launched the game for, calling <paramref name="showStatus"/> while waiting and
    /// <paramref name="hideStatus"/> after.
    /// </summary>
    /// <returns>0 when connected; 0x8877042e (DPERR_NOTLOBBIED) when the game was not lobby-launched.</returns>
    uint32_t SetupLobbyConnection(const std::function<void()>& showStatus, const std::function<void()>& hideStatus);
    /// <summary>
    /// Port: one try at joining the lobby's room (<see cref="LobbyLaunchArgs"/>' session at its address, or the first
    /// there) as <paramref name="playerName"/>, on the connection made to it (ConnectTcp). Port-only (Redux HD): a try
    /// that doesn't <paramref name="waitForHost"/> (a wait over the menus, tried each frame) doesn't wait for the host's
    /// answers to its join (<see cref="BeginJoin"/>), which held the frames: the tries after it move the join along.
    /// </summary>
    /// <returns>
    /// Joined, no room to join found (yet), the room refused it (<see cref="LastRoomRefusal"/>), or (not waiting) the
    /// join under way.
    /// </returns>
    MCLobbyJoin TryLobbyJoin(std::string_view playerName, bool waitForHost = true);
    /// <summary>
    /// Port-only (the personal build): why the lobby's room can't be joined now: it isn't at the address, or it is,
    /// full or started (listed whatever its state, the session's name as <see cref="TryLobbyJoin"/> picks it). Port-only
    /// (Redux HD): asked over the menus (not <paramref name="waitForAnswers"/>), by what answered the searches so far.
    /// </summary>
    MCRoomRefusal LobbyRoomRefusal(bool waitForAnswers = true);

    /// <summary>
    /// Port: why the host refused this machine's last join at the door (the options its game lacks, as the host names
    /// them), kept past the stand-in's reset; empty when it didn't, or gave no reason.
    /// </summary>
    std::string RefusalReason() const;
    /// <summary>Port-only (the personal build): opens the hosted session to new players again, or closes it (rejoins).</summary>
    void AdmitNewPlayers(bool admit);
    /// <summary>
    /// Port-only (the personal build): whether the host has locked this session (<see cref="LockSession"/>, as its first
    /// match started). Before that its room takes players until START.
    /// </summary>
    [[nodiscard]] bool SessionLocked() const { return _SessionLocked; }
    /// <summary>
    /// Re-enumerates the sessions of this game on the current connection: those that answered within a moment, or (not
    /// <paramref name="waitForAnswers"/>, a search repeated every few seconds) those that answered by now, the answers to
    /// this search listed by the next.
    /// </summary>
    /// <returns>The sessions listed, or none without DirectPlay.</returns>
    std::optional<std::vector<std::shared_ptr<MCFidpSession>>> GetSessions(bool waitForAnswers = true);
    /// <summary>
    /// The players of the current session (enumerated first when this machine has no player yet: those of the listed
    /// <paramref name="session"/>, or of the session joined when null).
    /// </summary>
    const std::vector<std::shared_ptr<MCFidpPlayer>>& GetPlayers(std::shared_ptr<MCFidpSession> session);
    /// <summary>
    /// The groups of the current session (enumerated first: those of the listed <paramref name="session"/>, or of the
    /// session joined when null).
    /// </summary>
    const std::vector<std::shared_ptr<MCFidpGroup>>& GetGroups(std::shared_ptr<MCFidpSession> session);
    /// <summary>Dials the modem connection.</summary>
    int32_t Dial();
    /// <summary>Hangs up a dial in progress.</summary>
    void CancelDialing();
    /// <summary>Whether TCP/IP is installed (checked once).</summary>
    bool IsTcpAvailable();
    /// <summary>Whether IPX is installed (checked once).</summary>
    bool IsIpxAvailable();
    /// <summary>Whether a modem is installed (looked for on every call, as the original did).</summary>
    bool IsModemAvailable();

    // ---- internet games ----

    /// <summary>
    /// Port (Redux HD): begins an internet game on the game's network, ending any before: hosted on the service (a
    /// public one listed, its links relayed) or joined by <paramref name="code"/> (a game known public, its links
    /// relayed whatever the service says). It moves along with <see cref="MCInternetGame::Update"/> (the INTERNET
    /// screen's timer). False when this game has no internet games. A host with <paramref name="place"/> comes back to
    /// the place it left (a restart into an update).
    /// </summary>
    bool BeginInternet(bool host, std::string_view code, bool isPublic, std::optional<MCInternetPlace> place = {});
    /// <summary>
    /// Port (Redux HD): ends the internet game, if any, once DirectPlay has let go of its links, waiting up to
    /// <paramref name="wait"/> for its leaving to reach the service (a quitting game's, which the process's end cuts off).
    /// </summary>
    void EndInternet(std::chrono::milliseconds wait = {});
    /// <summary>Port (Redux HD): the code of the internet game this machine hosts, once the service gave it.</summary>
    std::optional<std::string> HostedInternetCode() const;

    // ---- the per-frame pump ----

    /// <summary>
    /// The per-frame pump: pings when due, receives, resends unverified messages and processes the system and
    /// application queues.
    /// </summary>
    void ProcessMessages();

    /// <summary>
    /// Port-only (Redux HD): pumps the closed sessions whose joiners' links are still open (DestroyDirectPlayInterface),
    /// dropping each once they've closed, and a host's goodbye (<see cref="PumpGoodbye"/>): every frame, in or out of a
    /// session (MCGuiSystem::Run, ProcessMessages).
    /// </summary>
    void PumpClosed();
    /// <summary>Port-only (Redux HD): whether a closed session's joiners' links are still held open (PumpClosed).</summary>
    bool KeepsClosedLinks() const;
    /// <summary>Handles the queued DirectPlay system messages.</summary>
    /// <returns>How many were handled, -1 when the session was lost.</returns>
    int ProcessSystemMessages();
    /// <summary>Handles the queued application messages, then each player's in-order guaranteed ones.</summary>
    /// <returns>How many were queued, -1 when this machine was removed from the game.</returns>
    int ProcessApplicationMessages();
    /// <summary>The receive pass: sorts every received message into its queue, then sends the verifies.</summary>
    int ReceiveThread();
    /// <summary>Resends every player's overdue unverified messages.</summary>
    void UpdateGuaranteedMessages();

    // ---- sending ----

    /// <summary>The host starts the game: tells everyone.</summary>
    void StartGame();
    /// <summary>Sends the ping message (the host: with the other players by latency).</summary>
    void SendPing();
    /// <summary>
    /// Sends the guaranteed <paramref name="message"/> to every member of group <paramref name="groupID"/> (0 =
    /// everyone), or queues it until this machine has a player number.
    /// </summary>
    /// <remarks>
    /// The sends of guaranteed messages set the delivery flags and the send counters in <paramref name="message"/>
    /// itself, as the original's did.
    /// </remarks>
    void SendMessageToGroup(uint32_t groupID, std::span<uint8_t> message);
    /// <summary>The players of group <paramref name="groupID"/> (null for an id the session doesn't know).</summary>
    std::vector<std::shared_ptr<MCFidpPlayer>> GetPlayerListForGroup(uint32_t groupID);
    /// <summary>The mean of the other players' average latencies (0 alone).</summary>
    uint32_t TallyLatencies();
    /// <summary>Reports this machine's average latency to the server.</summary>
    void SendLatencyInfo();
    /// <summary>The host hands the server role to the player with the most memory.</summary>
    void SwitchServers();
    /// <summary>
    /// Sends the guaranteed <paramref name="message"/> to player <paramref name="playerID"/>: numbers it (when
    /// <paramref name="firstSend"/>), sends it and queues it for verification.
    /// </summary>
    void SendMessageToPlayerGuaranteed(uint32_t playerID, std::span<uint8_t> message, bool firstSend);
    /// <summary>Sends the guaranteed <paramref name="message"/> to the server.</summary>
    void SendMessageToServerGuaranteed(std::span<uint8_t> message);
    /// <summary>Sends the plain <paramref name="message"/> to everyone.</summary>
    void BroadcastMessage(std::span<const uint8_t> message);
    /// <summary>
    /// Sends the plain <paramref name="message"/> to the server (queued, its group flag cleared, until this machine has
    /// a player number).
    /// </summary>
    void SendMessageToServer(std::span<uint8_t> message);
    /// <summary>
    /// Sends <paramref name="message"/> to <paramref name="toID"/> through DirectPlay (at most 0x200 bytes). Port-only
    /// (tests): unless SendFault loses or holds it.
    /// </summary>
    /// <remarks>The original's <c>SendMessage</c> (renamed <c>SendMessageA</c> by windows.h).</remarks>
    int32_t SendPlainMessage(uint32_t toID, std::span<const uint8_t> message);

    /// <summary>Port-only (tests): what becomes of a message this game sends through DirectPlay.</summary>
    struct MCSendFault
    {
        bool Lost = false;
        /// <summary>How long it's held before it goes, in milliseconds (later messages may pass it).</summary>
        uint32_t LateMs = 0;
    };

    /// <summary>
    /// Port-only (tests: co-op's drift under loss and lateness, the workspace's SPEC-coop.md): each message's fault as
    /// this game sends it through DirectPlay, every one (guaranteed messages, their verifies and resends too); none
    /// sends each at once, as a game always does.
    /// </summary>
    std::function<MCSendFault(uint32_t toID, std::span<const uint8_t> message)> SendFault;
    /// <summary>Sends <paramref name="msg"/> the way its header says (group, guaranteed or plain).</summary>
    void SendMessageFromInfo(MCFidpMessage& msg);
    /// <summary>The latency statistics line (null outside a session).</summary>
    std::optional<std::string> GetStats();

    /// <summary>The connections DirectPlay offers.</summary>
    std::vector<std::unique_ptr<MCFidpNetworkProtocol>> Connections;
    /// <summary>The enumerated (and hosted) sessions.</summary>
    std::vector<std::shared_ptr<MCFidpSession>> Sessions;
    /// <summary>The players of the current session.</summary>
    std::vector<std::shared_ptr<MCFidpPlayer>> Players;
    /// <summary>The groups of the current session.</summary>
    std::vector<std::shared_ptr<MCFidpGroup>> Groups;
    /// <summary>DirectPlay system messages waiting for the game thread.</summary>
    std::deque<std::shared_ptr<MCFidpMessage>> SystemMessages;
    /// <summary>Application messages waiting for the game thread.</summary>
    std::deque<std::shared_ptr<MCFidpMessage>> ApplicationMessages;
    /// <summary>
    /// Guaranteed messages received before this machine had a player number (it can't read their send counts yet);
    /// handled once the server's player numbers arrive.
    /// </summary>
    std::deque<std::shared_ptr<MCFidpMessage>> PreIDReceivedMessages;
    /// <summary>Group messages sent before this machine had a player number.</summary>
    std::deque<std::shared_ptr<MCFidpMessage>> PreIDGroupMessages;
    /// <summary>Server messages sent before this machine had a player number.</summary>
    std::deque<std::shared_ptr<MCFidpMessage>> PreIDServerMessages;
    /// <summary>The kind of the current connection.</summary>
    MCNetProtocol CurrentConnection = MCNetProtocol::None;
    /// <summary>
    /// Port-only (Redux HD): the connection is to MechCommander Online's match, through its bridge on this computer
    /// (network/MCGamesList's MCO join, SPEC-mco-rooms.md): its end goes back to MCO's room, though the room has gone
    /// (the player taken out mid-match). Each new connection clears it.
    /// </summary>
    bool McoMatch = false;
    /// <summary>This machine's player's DPID (0 when none).</summary>
    uint32_t MyPlayerID = 0;
    /// <summary>The server's DPID.</summary>
    uint32_t ServerID = 0;
    /// <summary>Whether this machine is the server (host).</summary>
    bool IsHost = false;
    /// <summary>
    /// Set once the game started (the session is locked, or the host said so); port-only (Redux HD): cleared as a
    /// session is hosted or joined, so a rematch's room isn't listed in its last match's battle.
    /// </summary>
    bool GameStarted = false;
    /// <summary>Port-only (the personal build): why the last lobby join that failed found no room (SetupLobbyConnection).</summary>
    MCRoomRefusal LastRoomRefusal = MCRoomRefusal::Gone;
    /// <summary>
    /// Port-only (Redux HD): with <see cref="LastRoomRefusal"/> Removed, the seconds the games service said this game is
    /// kept out yet (MCInternetGame::KeptOut), kept past the internet game's end for the rejoin's line.
    /// </summary>
    std::optional<std::chrono::seconds> LastKeptOut;
    /// <summary>
    /// Port: what this machine's player carries as it is created (its data): the game's join card
    /// (MCMultiPlayer::Start), which a host checks at the door.
    /// </summary>
    std::vector<uint8_t> PlayerData;
    /// <summary>
    /// Port: the game's say, as host, on each player joining (an MCDirectPlay::Admission: its name, data and its
    /// machine's IPv4 address), set on the stand-in as a session is hosted; none: every player comes in.
    /// </summary>
    std::function<std::optional<std::string>(std::string_view name, std::span<const uint8_t> data, uint32_t ip)>
        Admission;
    /// <summary>
    /// Port-only (Redux HD), the host: the session's name a joiner from an IPv4 address is told (an
    /// MCDirectPlay::JoinName), set on the stand-in with <see cref="Admission"/>; none: the session's own.
    /// </summary>
    std::function<std::optional<std::string>(uint32_t ip)> JoinName;
    /// <summary>Whether this machine's player has a player number (set at once on the host).</summary>
    bool HasPlayerNumber = false;
    /// <summary>Guards the player list and the outgoing queues.</summary>
    std::recursive_mutex CriticalSection;

    /// <summary>Port-only (tests): a message SendFault held, and when it goes (the performance counter's).</summary>
    struct MCHeldSend
    {
        uint64_t Due = 0;
        uint32_t ToID = 0;
        std::vector<uint8_t> Bytes;
    };

    /// <summary>Port-only (tests): the messages SendFault held, in the order sent.</summary>
    std::vector<MCHeldSend> _HeldSends;
    /// <summary>Port-only (tests): sends the held messages that are due.</summary>
    void SendHeldMessages();
    /// <summary>The game's handler of application messages (MultiPlayerApplicationCallback).</summary>
    std::function<void(MCFidpMessage& msg)> ApplicationCallback;
    /// <summary>The game's handler of system messages (player created/destroyed, added to group, session lost).</summary>
    std::function<void(MCFidpMessage& msg)> SystemCallback;
    /// <summary>The DirectPlay object (the port's stand-in).</summary>
    std::unique_ptr<MCDirectPlay> DirectPlay;
    /// <summary>
    /// Port (Redux HD): this machine's internet game while it hosts or joins one (network/MCInternetGame): its links
    /// stand in for the system's sockets under DirectPlay. Leaving the session ends it.
    /// </summary>
    std::unique_ptr<MCInternetGame> Internet;
    /// <summary>The <see cref="MCNetProtocol"/> bits of the connections found.</summary>
    uint32_t AvailableProtocols = 0;
    /// <summary>
    /// Port-only (Redux HD): whether this game's leave hands its session on (while its room or battle goes on), or ends
    /// it for everyone (a battle ended, its results up: the original's session ends with each battle). Set again by
    /// each leave.
    /// </summary>
    bool HandsOn = true;
    /// <summary>Player numbers 0-5 sorted by latency (the server's ping; reset to 0-5 by LeaveSession).</summary>
    std::array<int32_t, MaxLinkupPlayers> PlayersByLatency{0, 1, 2, 3, 4, 5};

private:
    /// <summary>Port-only (Redux HD): a join under way (BeginJoin).</summary>
    struct MCJoining
    {
        /// <summary>The session being joined (this machine's once its player is made).</summary>
        std::shared_ptr<MCFidpSession> Session;
        std::string PlayerName;
        /// <summary>DirectPlay has joined the session: this machine's player is asked for.</summary>
        bool Opened = false;
    };

    /// <summary>Port-only (Redux HD): closed sessions' DirectPlay objects whose joiners' links linger (PumpClosed).</summary>
    std::vector<std::unique_ptr<MCDirectPlay>> _Closed;
    /// <summary>Port-only (Redux HD): the join under way (BeginJoin), if any.</summary>
    std::optional<MCJoining> _Join;

    /// <summary>
    /// Port-only (Redux HD): the join under way ended with DirectPlay's <paramref name="result"/>: joined, this machine's
    /// player <paramref name="playerID"/> (its session this machine's), or refused as JoinSession's is; JoinSession's
    /// result.
    /// </summary>
    int32_t EndJoin(uint32_t result, uint32_t playerID);
    /// <summary>This machine's player made (<see cref="MyPlayerID"/>): its messages, its number on the host, the session's players and groups read.</summary>
    void PlayerCreated();

    /// <summary>The closed sessions' links pumped, each dropped once its joiners have closed theirs.</summary>
    void PumpClosedLinks();
    /// <summary>This machine's session and player forgotten, as a leave does; whether it had them.</summary>
    bool ForgetSession();
    /// <summary>
    /// Port (Redux HD): the lobby's internet game started (LobbyLaunchArgs.Internet): hosted on the service, or this
    /// game's link to the host open, waiting as the lobby's join does; DP_OK, or why not.
    /// </summary>
    uint32_t StartLobbyInternetGame();
    /// <summary>Port (Redux HD): the internet game moved along, and a host's room said to the service.</summary>
    void TendInternet();
    /// <summary>Creates the DirectPlay object if needed and enumerates the connections.</summary>
    void CreateDirectPlayInterface();
    /// <summary>Whether <paramref name="player"/> is this machine's player.</summary>
    bool IsMyPlayer(const MCFidpPlayer& player) const;
    /// <summary>Clears <paramref name="msg"/> and returns it to the free queue.</summary>
    void AddMessageToEmptyQueue(std::shared_ptr<MCFidpMessage> msg);
    /// <summary>Takes a message from the free queue (a new one when the queue is empty).</summary>
    std::shared_ptr<MCFidpMessage> GetMessageFromEmptyQueue();
    /// <summary>Takes a message from the free queue and fills it with <paramref name="message"/>, for <paramref name="toID"/>.</summary>
    std::shared_ptr<MCFidpMessage> CopyToFreeMessage(std::span<const uint8_t> message, uint32_t toID);
    /// <summary>Rebuilds <see cref="Connections"/> from DirectPlay's EnumConnections.</summary>
    void EnumerateConnections();
    /// <summary>The kind of a service provider, adding it to the available set.</summary>
    MCNetProtocol ConnectionType(const _GUID& guid);
    /// <summary>EnumConnections callback: adds a connection.</summary>
    void AddConnection(const _GUID& serviceProvider, std::span<const uint8_t> connection, const DPNAME& name);
    /// <summary>EnumSessions callback: adds a session not already current.</summary>
    void AddSession(const DPSESSIONDESC2& desc);
    /// <summary>The EnumSessions callback: adds each session (see <see cref="AddSession"/>) until the timeout.</summary>
    MCEnumSessionsCallback SessionAdder();
    /// <summary>EnumPlayers callback: adds player <paramref name="playerID"/> and numbers it when needed.</summary>
    void NewPlayerEnumeration(uint32_t playerID, const DPNAME& name, uint32_t flags);
    /// <summary>EnumGroups callback: adds group <paramref name="groupID"/>.</summary>
    void NewGroupEnumeration(uint32_t groupID, const DPNAME& name, uint32_t flags);
    /// <summary>
    /// Creates this machine's player named <paramref name="playerName"/> in the current session, adds 900 messages to
    /// the pool and enumerates the players and groups.
    /// </summary>
    /// <returns>0 or the DirectPlay error.</returns>
    int32_t CreatePlayer(std::string_view playerName);
    /// <summary>Sends this machine's physical memory to the server (the server records its own).</summary>
    void SendSystemInformation();
    /// <summary>Records the physical memory reported by player <paramref name="fromID"/>.</summary>
    void ProcessSystemInfoMessage(const MCFISystemInfoMessage& msg, uint32_t fromID);
    /// <summary>Sets group <paramref name="groupID"/>'s data in DirectPlay.</summary>
    void SetGroupData(uint32_t groupID, std::span<const uint8_t> data, uint32_t flags) const;
    /// <summary>Initializes DirectPlay with a compound address.</summary>
    int32_t InitializeConnection(std::span<const DPCOMPOUNDADDRESSELEMENT> elements);
    /// <summary>Deletes every enumerated session except the current one.</summary>
    void ClearSessionList();
    /// <summary>Rebuilds the player list from DirectPlay (the listed <paramref name="session"/>'s, or the joined one's when null).</summary>
    void EnumeratePlayers(std::shared_ptr<MCFidpSession> session);
    /// <summary>Hands each player's in-order guaranteed messages to the application handler.</summary>
    void ProcessGuaranteedMessages();
    /// <summary>
    /// Whether player <paramref name="fromID"/> may send a linkup message of <paramref name="type"/>: only the server
    /// names the next server, and only <see cref="SpeaksForSession"/> numbers players, fills groups, starts the game or
    /// removes a player.
    /// </summary>
    /// <remarks>Issue #25: the original took these from anyone in the session.</remarks>
    bool MaySend(MCLinkupMessageType type, uint32_t fromID) const;
    /// <summary>Receive pass: routes one application message (verify, guaranteed, plain).</summary>
    void RTProcessApplicationMessage(std::shared_ptr<MCFidpMessage> msg);
    /// <summary>Receive pass: the server's player numbers arrived (this machine gets its number).</summary>
    void RTProcessPlayerNumbers(std::shared_ptr<MCFidpMessage> msg, MCFidpPlayer& sender);
    /// <summary>Receive pass: stores a guaranteed message from <paramref name="player"/> in order.</summary>
    void RTHandleNewGuaranteedMessage(std::shared_ptr<MCFidpMessage> msg, MCFidpPlayer& player);
    /// <summary>Receive pass: the DPID of player number <paramref name="playerNumber"/> (0 when none).</summary>
    uint32_t RTGetIDFromPlayerNumber(int playerNumber);
    /// <summary>Adds an entry for <paramref name="sendCount"/> to player number <paramref name="playerNumber"/>'s verify.</summary>
    void AddVerifyEntry(int32_t playerNumber, uint8_t sendCount);
    /// <summary>Resends <paramref name="player"/>'s unverified messages whose delay ran out at <paramref name="now"/>.</summary>
    void UpdatePlayerGuaranteedMessages(MCFidpPlayer& player, uint64_t now);
    /// <summary>Stamps each numbered player's next send count into <paramref name="message"/> for a group send.</summary>
    void SetupMessageSendCounts(std::span<uint8_t> message,
                                std::span<const std::shared_ptr<MCFidpPlayer>> players) const;
    /// <summary>Tells the players who is in each group (<paramref name="playerID"/>: only that player; 0 everyone).</summary>
    void SendPlayersInGroupMessages(uint32_t playerID);
    /// <summary>Sends the guaranteed messages queued before this machine had a player number.</summary>
    void SendPreIDGuaranteedMessages();
    /// <summary>Records the latency player <paramref name="fromID"/> reported.</summary>
    void ProcessLatencyMessage(const MCFIValueMessage& msg, uint32_t fromID);
    /// <summary>The server gives <paramref name="player"/> the lowest free player number.</summary>
    void GivePlayerAnID(MCFidpPlayer& player);
    /// <summary>A DirectPlay create-player/group system message: adds it (numbered by the server).</summary>
    void AddPlayerOrGroup(uint32_t playerType, uint32_t id, const DPNAME& name, uint32_t flags);
    /// <summary>
    /// A player or group is leaving (system message before the deletion), with the DPPLAYER_* <paramref name="flags"/>
    /// it had.
    /// </summary>
    void PlayerOrGroupLeaving(uint32_t playerType, uint32_t id, uint32_t flags);
    /// <summary>A DirectPlay destroy-player/group system message: removes and deletes it.</summary>
    void DeletePlayerOrGroup(uint32_t playerType, uint32_t id);
    /// <summary>Adds player <paramref name="playerID"/> to group <paramref name="groupID"/> as a message said.</summary>
    void PlayerJoinedGroup(uint32_t groupID, uint32_t playerID);
    /// <summary>A system message the receive pass handles before queueing it.</summary>
    void HandlePreSystemMessage(MCFidpMessage& msg);
    /// <summary>A queued system message, after the game's handler saw it.</summary>
    void HandlePostSystemMessage(MCFidpMessage& msg);
    /// <summary>
    /// An application message on the game thread: the linkup layer's own types (player numbers, system
    /// info, latency, ping) or the game's (<see cref="ApplicationCallback"/>).
    /// </summary>
    void HandleApplicationMessage(std::shared_ptr<MCFidpMessage> msg);
    /// <summary>The server's numbering in a lobby game.</summary>
    void ApplyLobbyPlayerNumbers(const MCFIPlayerNumbersMessage& numbers);
    /// <summary>A ping from the server: its latency order.</summary>
    void HandlePingUpdate(const MCFidpMessage& msg);

    /// <summary>The game's DirectPlay application id.</summary>
    _GUID _AppGuid{};
    /// <summary>The session hosted or joined (one of <see cref="Sessions"/>).</summary>
    std::weak_ptr<MCFidpSession> _CurrentSession;
    /// <summary>This machine's player (one of <see cref="Players"/>).</summary>
    std::weak_ptr<MCFidpPlayer> _MyPlayer;
    /// <summary>Free message buffers (guarded by <see cref="_EmptyQueueLock"/>).</summary>
    std::deque<std::shared_ptr<MCFidpMessage>> _EmptyMessages;
    /// <summary>Guards the free-message queue.</summary>
    std::recursive_mutex _EmptyQueueLock;
    /// <summary>The "new server" message, kept ready to announce the next server.</summary>
    MCFIValueMessage _ServerMessage{};
    /// <summary>Per player number: the verify message being built.</summary>
    std::array<MCFIVerifyMessage, MaxLinkupPlayers> _VerifyMessages{};
    /// <summary>
    /// DPIDs of players the server numbered before this machine knew them: slot n holds the id given player number n.
    /// </summary>
    std::array<uint32_t, MaxLinkupPlayers> _NewPlayerNumbers{};
    /// <summary>Set once the host locked the session (no new players).</summary>
    bool _SessionLocked = false;
    /// <summary>Port-only (Redux HD): the last TCP/IP connection's address (<see cref="TcpAddress"/>).</summary>
    std::string _TcpAddress;
    /// <summary>Port: the host's reason for refusing the last join at the door (RefusalReason).</summary>
    std::string _Refusal;
    /// <summary>RemovePlayerFromGame's re-entry guard.</summary>
    bool _RemovingPlayer = false;
    /// <summary>The modems found.</summary>
    std::vector<std::string> _ModemNames;
    /// <summary>Whether <see cref="IsIpxAvailable"/> / <see cref="IsTcpAvailable"/> looked already, and what they found.</summary>
    bool _IpxChecked = false;
    bool _IpxAvailable = false;
    bool _TcpChecked = false;
    bool _TcpAvailable = false;
    /// <summary>Set when every latency report is in (<see cref="ReadyToChooseServer"/>).</summary>
    bool _LatencyReportsIn = false;
    /// <summary>Performance-counter time of the next ping.</summary>
    uint64_t _NextPingTime = 0;
    /// <summary>Milliseconds between pings.</summary>
    uint32_t _PingInterval = 2000;
};
