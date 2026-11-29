#pragma once

enum class MCRoomRefusal : uint8_t;

// Port-only (the personal build): updates for players a multiplayer lobby starts (SPEC-install-and-updates.md's
// "Players who come from a multiplayer lobby"). Their game exits back to the lobby when they leave the room or the match
// ends, so the session screen offers the update (logistics/MCUpdatePage.h), and RESTART brings the player back to the
// room:
//
// - RESTART is offered only before the match, and only when every other game in the room can rejoin
//   (MCMatchRule::RejoinsHost) and none is away updating; otherwise the update goes in as the game exits after the
//   match.
// - RESTART writes the rejoin note (network/MCRejoinNote.h) and tells the room (MCMPMessageType::Updating), then the
//   game quits and the update goes in; the new version joins or hosts again as the note says. A guest's room keeps its
//   place (its name stays in its slot), half a minute at most, and takes it back as it takes any player who joins (the
//   room takes players until START); START meanwhile asks before it starts without the guest, and a match started lets
//   the places go. A room keeps a place only for a build that says it
//   rejoins, and once a guest: a guest whose place it has kept (its restart called off, or back from its update)
//   installs its next update after the match. A host's guests say so and join the same address again for up to half a
//   minute: a new room there (the host's new version) has kept no one's place; the same room (the host's restart
//   called off) still has.
// - RESTART is off when the update fails after it (or the room's match starts before the update goes in): the note
//   goes, and the room is told (MCMPMessageType::RestartOff), dropping the place it keeps; a host keeps its guests'
//   places, as they left to wait for it.
// - A rejoin that fails (the room gone, full or started) says so, and its OK ends the game.
// - Port (Redux HD): an internet game's room the menus opened (the INTERNET screen's) restarts and comes back alike:
//   its rejoin note starts the new version as a lobby would (MCRejoinNote::InternetRoomCommandLine), and back in the
//   room the game is the menus' again (BackToMenus). A host's game keeps its place on the service through the restart
//   (its socket closed as a drop) and comes back to it with its token, so its code stays and its guests, trying the
//   code, find it again. A failed rejoin says so over the INTERNET screen.

namespace MCLobbyUpdate
{
    /// <summary>
    /// How long a room keeps a guest's place while it updates, and a guest waits for its host: a restart into a program's
    /// update, or content swapped within its aim (15 s), is back well within it.
    /// </summary>
    inline constexpr std::chrono::seconds RejoinWait{30};
    /// <summary>
    /// How long RESTART waits before the update installs, so its messages leave this game first (the game keeps
    /// sending and taking messages each frame meanwhile).
    /// </summary>
    inline constexpr std::chrono::milliseconds SendTime{500};
    /// <summary>
    /// How long a host's RESTART waits at most, after SendTime, for its guests to leave to wait for it. A guest's game
    /// busy a moment takes the word late (a screen's fade presents frames without reading the network): a host gone
    /// sooner closes its link with the word unread there, and the guest takes it for a lost connection.
    /// </summary>
    inline constexpr std::chrono::milliseconds LeaveWait{5000};
    /// <summary>How often a guest waiting for its host tries to join again.</summary>
    inline constexpr std::chrono::milliseconds TryEvery{500};
    /// <summary>
    /// Port-only (Redux HD): how long a rematch's guest (<see cref="WaitForRoom"/>) takes the games service's "in
    /// battle" for its host's handoff and tries again: the host waits for its guests to leave (MCRoomEnd::LeaveWait),
    /// closes its results and comes back to its place on the service (MCInternetSetup::DefaultServiceWait at most), its
    /// room then listed out of battle. Past it, the match has started without this guest.
    /// </summary>
    inline constexpr std::chrono::seconds RematchHandoff{22};

    /// <summary>A clock the room's waits go by.</summary>
    using MCClock = std::function<std::chrono::steady_clock::time_point()>;

    /// <summary>Whether this game is in a room a lobby started it in (RESTART brings it back).</summary>
    bool InRoom();

    /// <summary>Whether the room's match is under way (from the session screen's start): RESTART waits for its end.</summary>
    bool MatchUnderWay();

    /// <summary>
    /// Whether RESTART brings this game back to its room now: before the match, with every other game there able to
    /// rejoin, up to hear it (a joiner's game opening the room holds it back a moment), and none away updating.
    /// Otherwise the update installs as the game exits after the match.
    /// </summary>
    bool CanRestart();

    /// <summary>
    /// Whom the room waits for: the guests away updating, whose places it keeps ("WAITING FOR ANN TO REJOIN."); empty
    /// when none is.
    /// </summary>
    std::string StartWaitsText();

    /// <summary>Port-only (SPEC-menus.md's stage 4): the same, for the remade room: "Waiting for Ann and Cal to rejoin.".</summary>
    std::string StartWaitsLine();

    /// <summary>
    /// What START asks while guests are away updating ("ANN IS UPDATING. START WITHOUT ANN?"); empty when none is. The
    /// start never waits for them: the host's OK starts the match without them (<see cref="MatchStarts"/>).
    /// </summary>
    std::string StartQuestion();

    /// <summary>
    /// Whether player <paramref name="playerId"/> is away updating: its place kept, it gone from the session. START
    /// counts only the players there (MCRoomModel::CheckGoodToGo): a team of such guests alone can't start.
    /// </summary>
    bool Away(uint32_t playerId);

    /// <summary>
    /// The UPDATE page's line for an update ready in a room: what RESTART does there, or that the update installs after
    /// the match (<see cref="CanRestart"/>); empty outside a room.
    /// </summary>
    std::string ReadyText();

    /// <summary>
    /// Port-only (SPEC-menus.md's UPDATE): the remade UPDATE's line for an update ready to join a game the INTERNET
    /// screen picked, in sentence case with the game's name as its host wrote it ("Downloaded. Restart to install it and
    /// join Steel Rain."); empty without one.
    /// </summary>
    std::string JoinAfterLine();

    /// <summary>
    /// RESTART with an update ready. In a room that can (<see cref="CanRestart"/>): the note is written, the room told,
    /// and a moment later (the messages out) the update installs, unless the room can't rejoin by then; otherwise, or
    /// with no note written, nothing happens (it installs as the game exits).
    /// </summary>
    /// <returns>Whether it took RESTART; false outside a room (the page answers as usual).</returns>
    bool Restart();

    /// <summary>
    /// Each frame: a restart's moment, and the restart called off when the update no longer installs; the places kept
    /// for updating guests; a guest's wait for its host.
    /// </summary>
    void Frame();

    /// <summary>
    /// The match starts (START, or the host's start reaching a guest), just before the teams are published: the places
    /// kept go, and a guest away updating leaves its team, so the match's teams and their slots are the players there.
    /// </summary>
    void MatchStarts();

    /// <summary>
    /// Player <paramref name="fromId"/>'s game restarts into an update (its MCMPMessageType::Updating). A guest's is
    /// ignored unless its rules say it rejoins (MCMatchRule::RejoinsHost), and once the room has kept its place.
    /// </summary>
    void Updating(uint32_t fromId);

    /// <summary>
    /// Player <paramref name="fromId"/>'s restart into an update is off (its MCMPMessageType::RestartOff): it stays, and
    /// the room no longer keeps its place (its own alone).
    /// </summary>
    void RestartOff(uint32_t fromId);

    /// <summary>Tests' hook: the room's waits go by <paramref name="clock"/> (none: the steady clock).</summary>
    void SetClock(MCClock clock);

    /// <summary>
    /// Player <paramref name="playerId"/> left the room before the match: whether it left to update (it comes back, so
    /// the game doesn't end), or this game is restarting itself.
    /// </summary>
    bool LeftToUpdate(uint32_t playerId);

    /// <summary>
    /// Player <paramref name="playerId"/> joined: a guest back from its update is shown in the room. Port-only (Redux
    /// HD): known by the player its join card says it was (<paramref name="was"/>, MCJoinCardWas), so a newcomer of its
    /// name isn't taken for it; by its name from a build whose card doesn't say, and for a rematch's guest, whose room
    /// hosted again numbers its players afresh.
    /// </summary>
    void PlayerJoined(uint32_t playerId, std::optional<uint32_t> was = std::nullopt);

    /// <summary>
    /// Port-only (Redux HD): the words an update with no program restarts the game with (the program's name first, as
    /// main gets them): <paramref name="arguments"/>, and a lobby's guest restarting into its room says the player it
    /// was there (MCRejoinNote::WasSwitch), as the rejoin note's words do.
    /// </summary>
    std::vector<std::string> RestartArguments(std::span<const std::string> arguments);

    /// <summary>
    /// Player <paramref name="playerId"/> left the session: a guest away updating, gone, no longer counts for START
    /// (<see cref="Away"/>) from the next <see cref="Frame"/>, once the session has let it go.
    /// </summary>
    void PlayerLeft(uint32_t playerId);

    /// <summary>
    /// What a rejoin that failed says, for <paramref name="refusal"/> (a removed game's for the time it's kept out yet,
    /// <paramref name="keptOut"/>: none, REMOVE's whole time); the games service's own refusals as JOIN says them.
    /// </summary>
    std::string RejoinFailedText(MCRoomRefusal refusal, std::optional<std::chrono::seconds> keptOut = std::nullopt);

    /// <summary>
    /// The lobby's join (or a host's room) at the game's start failed: a guest's rejoin (from the note) says why, a
    /// host's that it couldn't open the room again, another start the original's message; each OK ends the game. Port
    /// (Redux HD): a room the menus opened (-menus) says it over the INTERNET screen instead.
    /// </summary>
    void JoinFailed();

    /// <summary>Port (Redux HD): a game on the INTERNET screen that needs the update, to join once it's in.</summary>
    struct MCJoinAfter
    {
        std::string Code;
        /// <summary>The game's name, as the page says it.</summary>
        std::string Name;
        std::string PlayerName;
        /// <summary>Picked from the service's list: public, so the new version's links take relays only.</summary>
        bool RelayOnly = false;
    };

    /// <summary>
    /// Port (Redux HD): the game picked on the INTERNET screen that needs the update (JOIN GAME opens the UPDATE page for
    /// it): RESTART leaves the rejoin note so the new version joins it, as the page says; none, and RESTART only
    /// restarts.
    /// </summary>
    void JoinAfterUpdate(std::optional<MCJoinAfter> game);

    /// <summary>
    /// Port (Redux HD): a start from the rejoin note of a room the menus opened (-menus), back in it: the game is the
    /// menus' again, its room's EXIT going back to the games and its match's end to the menus, not the lobby's.
    /// </summary>
    void BackToMenus();

    /// <summary>Port-only (Redux HD): a guest of the room that has gone, whose place a room hosted again keeps.</summary>
    struct MCPlace
    {
        /// <summary>Its id in the room before.</summary>
        uint32_t Id = 0;
        std::string Name;
    };

    /// <summary>
    /// Port-only (Redux HD): a host's room hosted again for a rematch (network/MCRoomEnd.h) keeps
    /// <paramref name="guests"/>' places for <see cref="RejoinWait"/>, as it does for guests away updating: START asks
    /// before it starts without them ("ANN ISN'T BACK YET. START WITHOUT ANN?"), and each is back as it joins.
    /// </summary>
    void KeepPlacesFor(std::span<const MCPlace> guests);

    /// <summary>Port-only (Redux HD): the room a guest joins again (<see cref="WaitForRoom"/>).</summary>
    struct MCRoomAgain
    {
        /// <summary>A LAN host's address, or an internet game's code.</summary>
        std::string Address;
        bool Internet = false;
        /// <summary>An internet game this guest knew public: joined again, its links take relays only.</summary>
        bool RelayOnly = false;
        /// <summary>The name this guest joins with.</summary>
        std::string PlayerName;
        /// <summary>What the wait says ("REJOINING BOB'S GAME FOR A REMATCH...").</summary>
        std::string Text;
    };

    /// <summary>
    /// Port-only (Redux HD): this guest's host hosts its room again (network/MCRoomEnd.h's REMATCH): the game, out of the
    /// session and over its games screen, says <paramref name="room"/>'s text and joins it again for
    /// <see cref="RejoinWait"/>, as a guest whose host restarts into an update does; a room that doesn't come back says so.
    /// </summary>
    void WaitForRoom(const MCRoomAgain& room);
}
