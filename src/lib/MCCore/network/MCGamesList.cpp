#include "stdafx.h"
#include "network/MCGamesList.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "main/MCUpdater.h"
#include "network/MCInternetGame.h"
#include "network/MCMcoRooms.h"
#include "network/MCMcoSwitch.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRemove.h"
#include "platform/MCDirectPlay.h"

#include <charconv>
#include <set>
#include <string_view>
#include <utility>

namespace
{
    using Clock = std::chrono::steady_clock;

    /// <summary>
    /// Sessions dropped from the lists because they had no players (never listed again; the 1998 game list's, which
    /// shared them).
    /// </summary>
    std::vector<_GUID>& DeletedSessions()
    {
        static std::vector<_GUID> deleted;
        return deleted;
    }

    /// <summary>Whether <paramref name="session"/> was dropped from the lists (it had no players).</summary>
    bool IsSessionDeleted(const MCFidpSession& session)
    {
        return std::ranges::any_of(DeletedSessions(), [&](const _GUID& deleted)
                                   { return MCSameGuid(session.SessionDesc.guidInstance, deleted); });
    }

    /// <summary>
    /// Asks for sessions without listing them, so the first read of a list just shown lists those that answered (a read
    /// doesn't wait for answers: they're listed by the next).
    /// </summary>
    void AskForSessions()
    {
        const std::shared_ptr<MCMultiPlayer> multiPlayer = MultiPlayer();

        if (multiPlayer != nullptr && multiPlayer->SessionManager != nullptr)
        {
            multiPlayer->SessionManager->GetSessions(false);
        }
    }

    /// <summary>This network's games read again every two seconds, as the 1998 LAN screen's poll did.</summary>
    constexpr auto LanReadEvery = std::chrono::milliseconds(2000);
    /// <summary>
    /// A guest's search for its host's room over the link: for ten seconds, each search asking again and listing what
    /// answered the ones before (MCDirectPlay's search without its 60 ms listen, which held the frame), so often that
    /// the room is found about a round trip after the first.
    /// </summary>
    constexpr auto JoinEvery = std::chrono::milliseconds(100);
    constexpr int32_t JoinTries = 100;
    /// <summary>Where an MCO match's guest's bridge listens: this computer.</summary>
    constexpr std::string_view LoopbackHost = "127.0.0.1";
    constexpr int64_t SecondsPerMinute = 60;

    constexpr std::string_view OpenText = "Open";
    constexpr std::string_view FullText = "Full";
    constexpr std::string_view LockedText = "Locked";
    /// <summary>MCO's rooms' keys, kept apart from the service's codes.</summary>
    constexpr std::string_view McoKeyPrefix = "mco:";
    /// <summary>A private game's key in the list, never a code (which joins it): its key on the service's list.</summary>
    constexpr std::string_view PrivateKeyPrefix = "private:";
    constexpr std::string_view InBattleText = "In battle";
    constexpr std::string_view InBattleForFormat = "In battle for {} min";
    constexpr std::string_view NeedsFormat = "Needs version {}";
    constexpr std::string_view PlayersFormat = "{}/{}";

    // The joins' refusals (SPEC-menus.md, "When something goes wrong").
    constexpr std::string_view FullFormat = "{} is full.";
    constexpr std::string_view StartedFormat = "{} has started.";
    constexpr std::string_view ClosedFormat = "{} has closed.";
    constexpr std::string_view UnreachableFormat = "Couldn't connect to {}.";
    constexpr std::string_view NotHostedText = "Couldn't set up your game.";
    constexpr std::string_view UpdateText = "Update to play online.";
    constexpr std::string_view TooManyText = "Too many tries. Wait a minute.";
    constexpr std::string_view CrowdedText = "Too many players on your network are in games.";
    constexpr std::string_view BannedText = "This copy is blocked from online games.";
    constexpr std::string_view NoInternetText = "This version can't play online.";
    constexpr std::string_view LacksFormat = "Your game doesn't have this match's {}. Update your game to join.";
    /// <summary>What a host's refusal names when it names nothing.</summary>
    constexpr std::string_view LacksNothing = "options";

    /// <summary>How the macOS and Windows sockets say there's no way to the internet (MCWebSocket::WhyClosed).</summary>
    constexpr std::array<std::string_view, 3> OfflineMarks = {
        "offline",             // NSURLErrorNotConnectedToInternet's words
        "could not be found",  // NSURLErrorCannotFindHost's: the service's name not looked up
        "WinHTTP error 12007", // ERROR_WINHTTP_NAME_NOT_RESOLVED
    };

    /// <summary>The continents Cloudflare names a host's location by, as the list says them.</summary>
    constexpr std::array<std::pair<std::string_view, std::string_view>, 7> Regions{{
        {"AF", "Africa"},
        {"AN", "Antarctica"},
        {"AS", "Asia"},
        {"EU", "Europe"},
        {"NA", "N. America"},
        {"OC", "Oceania"},
        {"SA", "S. America"},
    }};

    /// <summary>A version's release ("0.6.0" of "0.6.0 (812)") as numbers; none when it isn't one.</summary>
    std::optional<std::vector<int32_t>> ReleaseOf(std::string_view version)
    {
        const std::string_view release = version.substr(0, version.find(' '));
        std::vector<int32_t> parts;
        size_t at = 0;

        while (at <= release.size())
        {
            const size_t dot = std::min(release.find('.', at), release.size());
            int32_t part = 0;
            const auto [end, error] = std::from_chars(release.data() + at, release.data() + dot, part);

            if (error != std::errc() || end != release.data() + dot)
            {
                return std::nullopt;
            }

            parts.push_back(part);
            at = dot + 1;
        }

        return parts;
    }

    /// <summary>A LAN session's instance as text, the list's key for it.</summary>
    std::string KeyOf(const _GUID& guid)
    {
        std::string key = std::format("{:08x}-{:04x}-{:04x}-", guid.Data1, guid.Data2, guid.Data3);

        for (const uint8_t byte : guid.Data4)
        {
            key += std::format("{:02x}", byte);
        }

        return key;
    }

    /// <summary>
    /// The game's multiplayer when it has a SessionManager (null otherwise). Its caller holds this pin for as long as
    /// it uses the manager, which, once made, lives as long as the game.
    /// </summary>
    std::shared_ptr<MCMultiPlayer> ManagedGame()
    {
        std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
        return game != nullptr && game->SessionManager != nullptr ? game : nullptr;
    }

    /// <summary>A host's refusal at the door (the options it lacks, in the host's capitals) in a sentence.</summary>
    std::string LacksText(std::string_view options)
    {
        std::string named(options);
        std::ranges::transform(named, named.begin(),
                               [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        std::erase_if(named, [](unsigned char c) { return c < ' ' || c > '~'; });
        return std::format(LacksFormat, named.empty() ? std::string(LacksNothing) : named);
    }

    /// <summary>
    /// What a join to <paramref name="game"/> says of its host's refusal at the door <paramref name="refusal"/>: kept out
    /// since the host removed this game's player (SPEC-mco-hosting.md's "REMOVE"), else the options it lacks.
    /// </summary>
    std::string DoorText(std::string_view refusal, std::string_view game)
    {
        const std::optional<std::chrono::seconds> left = MCRemove::DoorLeft(refusal);
        return left.has_value() ? MCRemove::KeptOutLine(game, *left) : LacksText(refusal);
    }
}

std::string MCListedGame::PlayersText() const
{
    return std::format(PlayersFormat, PlayerCount(), Max);
}

std::string MCListedGame::Release() const
{
    return Version.substr(0, Version.find(' '));
}

std::string MCListedGame::NowText() const
{
    if (NeedsNewer)
    {
        return std::format(NeedsFormat, Release());
    }

    if (InBattle)
    {
        const int64_t minutes = BattleSeconds.value_or(0) / SecondsPerMinute;
        return minutes > 0 ? std::format(InBattleForFormat, minutes) : std::string(InBattleText);
    }

    if (Full())
    {
        return std::string(FullText);
    }

    return std::string(Locked ? LockedText : OpenText);
}

namespace
{
    /// <summary>Whether release <paramref name="version"/> is newer than <paramref name="ours"/> (none: never).</summary>
    bool NewerThan(std::string_view version, const std::optional<std::vector<int32_t>>& ours)
    {
        const std::optional<std::vector<int32_t>> theirs = ReleaseOf(version);
        return theirs.has_value() && ours.has_value() && *theirs > *ours;
    }
}

bool MCNeedsNewerVersion(std::string_view version)
{
    return NewerThan(version, ReleaseOf(MCInternetGame::SetupNow().Version));
}

std::string_view MCRegionName(std::string_view region)
{
    const auto found = std::ranges::find(Regions, region, &std::pair<std::string_view, std::string_view>::first);
    return found != Regions.end() ? found->second : std::string_view();
}

bool MCSocketOffline(std::string_view whyClosed)
{
    return std::ranges::any_of(OfflineMarks, [whyClosed](std::string_view mark)
                               { return whyClosed.find(mark) != std::string_view::npos; });
}

// ---- the list ----

MCGamesList::MCGamesList(MCGamesWhere where) : _Where(where)
{
}

MCGamesList::~MCGamesList() = default;

void MCGamesList::Open()
{
    _Open = true;
    _Games.clear();

    if (_Where == MCGamesWhere::Internet)
    {
        _List = MCInternetList::Open();
        _McoRevision = 0;
        _McoSwitch.reset();
        _McoHeard = false;
        _OpenedAt = Clock::now();
        _ListHeard = false;
        _ReadDue = true;
        KeepMcoLobby();
        return;
    }

    // This network asked now; its answers are read by the next read (a read doesn't wait for answers).
    _LanListed = false;
    AskForSessions();
    _NextLanRead = Clock::now() + LanReadEvery;
}

void MCGamesList::Close()
{
    _Open = false;
    // Its socket's close takes it off the service's count; MCO's lobby is left (a room the player is in stays).
    _List.reset();

    if (_McoLobby && MCMcoRooms::Available())
    {
        MCMcoRooms::Now().CloseLobby();
    }

    _McoLobby = false;
}

bool MCGamesList::KeepMcoLobby()
{
    // Port-only (Redux HD): MCO is asked nothing (its lobby's registration, a guest's profile made) before the service's
    // list has said its switch, or the wait for the list has passed without one: a switch turned off is never crossed.
    // Once heard, a drop of the list's socket leaves MCO's lobby as the switch last said.
    _McoHeard = _McoHeard || _McoSwitch.has_value() || McoWaitOver();
    const bool wanted = _Open && MCMcoRooms::Available() && MCMcoSwitch::RoomsOn() && _McoHeard;

    if (wanted == _McoLobby)
    {
        return false;
    }

    _McoLobby = wanted;

    if (wanted)
    {
        MCMcoRooms::Now().OpenLobby(_GuestName.empty() ? std::string(MCMcoRooms::GuestNameNone) : _GuestName);
    }
    else if (MCMcoRooms::Available())
    {
        MCMcoRooms::Now().CloseLobby();
    }

    return true;
}

void MCGamesList::Retry()
{
    if (!_Open)
    {
        return;
    }

    if (_Where == MCGamesWhere::Internet)
    {
        SDL_Log("Games list: RETRY: the service's list opened again");
        _List = MCInternetList::Open();
        _Games.clear();
        _ReadDue = true;
        return;
    }

    AskForSessions();
    _NextLanRead = Clock::now() + LanReadEvery;
}

bool MCGamesList::Update()
{
    if (!_Open)
    {
        return false;
    }

    if (_Where == MCGamesWhere::Internet)
    {
        bool changed = _List != nullptr && _List->Update();
        _ListHeard |= _List != nullptr && _List->Listing().has_value();

        // MCO's switch as the service says it: MCO's rooms shown or not, INTERNET's games hosted there or not.
        if (_List != nullptr && _List->McoSwitch().has_value() && _List->McoSwitch() != _McoSwitch)
        {
            _McoSwitch = _List->McoSwitch();
            MCMcoSwitch::Heard(*_McoSwitch);
            changed |= KeepMcoLobby();
        }

        // Port-only (Redux HD): MCO's lobby's own revision, changed only as its rooms do (not each of its polls).
        if (const uint64_t revision = MCMcoRooms::Available() ? MCMcoRooms::Now().LobbyRevision() : 0;
            revision != _McoRevision)
        {
            _McoRevision = revision;
            changed = true;
        }

        // Read again only as what the games are made from changes (the service's listing, MCO's rooms, the switch, the
        // end of MCO's wait for our list), not every frame INTERNET shows.
        if (const bool waitOver = McoWaitOver(); waitOver != _McoWaitWasOver)
        {
            _McoWaitWasOver = waitOver;
            changed = true;
        }

        // MCO's lobby once the list (or the wait's end) has let it be.
        changed |= KeepMcoLobby();

        if (!changed && !std::exchange(_ReadDue, false))
        {
            return false;
        }

        _ReadDue = false;
        return ReadInternetGames() || changed;
    }

    if (Clock::now() < _NextLanRead)
    {
        return false;
    }

    _NextLanRead = Clock::now() + LanReadEvery;
    const bool wasListed = _LanListed;
    _LanListed = true;
    return ReadLanGames() || !wasListed;
}

bool MCGamesList::ReadLanGames()
{
    const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();
    std::vector<MCListedGame> games;

    if (multiPlayer != nullptr)
    {
        MCSessionManager& manager = *multiPlayer->SessionManager;
        // The sessions that have players (an empty one is remembered as gone and never listed again; the scan stops at
        // the first such), as the 1998 LAN screen's list kept them, each with its players read before joining.
        const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = manager.GetSessions(false);

        for (size_t i = 0; sessions.has_value() && i < sessions->size(); i++)
        {
            const std::shared_ptr<MCFidpSession>& session = (*sessions)[i];

            if (IsSessionDeleted(*session))
            {
                break;
            }

            const std::vector<std::shared_ptr<MCFidpPlayer>>& players = manager.GetPlayers(session);

            if (players.empty())
            {
                DeletedSessions().push_back(session->SessionDesc.guidInstance);
                continue;
            }

            MCListedGame game{.Key = KeyOf(session->SessionDesc.guidInstance),
                              .Name = session->Name,
                              .Max = static_cast<int32_t>(session->SessionDesc.dwMaxPlayers),
                              .InBattle = (session->SessionDesc.dwFlags &
                                           (DPSESSION_NEWPLAYERSDISABLED | DPSESSION_JOINDISABLED)) != 0};

            for (const std::shared_ptr<MCFidpPlayer>& player : players)
            {
                game.Players.push_back(player->Name);
            }

            games.push_back(std::move(game));
        }
    }

    // Open games first, then those in battle, each in the order found.
    std::ranges::stable_partition(games, [](const MCListedGame& game) { return !game.InBattle; });

    if (games == _Games)
    {
        return false;
    }

    _Games = std::move(games);
    return true;
}

bool MCGamesList::ReadInternetGames()
{
    std::vector<MCListedGame> games;

    if (_List != nullptr && _List->Listing().has_value() && !_List->Listing()->Games.empty())
    {
        // This build's release read once for the listing, not for each game (the setup is read under its lock).
        const std::optional<std::vector<int32_t>> ours = ReleaseOf(MCInternetGame::SetupNow().Version);

        for (const MCInternetListing::Game& listed : _List->Listing()->Games)
        {
            games.push_back(
                MCListedGame{.Key = listed.Private ? std::format("{}{}", PrivateKeyPrefix, listed.Key) : listed.Code,
                             .Name = listed.Name,
                             .Players = listed.Players,
                             .Max = listed.Max,
                             .Region = std::string(MCRegionName(listed.Region)),
                             .Mission = listed.Mission,
                             .Version = listed.Version,
                             .InBattle = listed.BattleSeconds.has_value(),
                             .BattleSeconds = listed.BattleSeconds,
                             .NeedsNewer = NewerThan(listed.Version, ours),
                             .Locked = listed.Private,
                             .Private = listed.Private});
        }
    }

    // MCO's rooms among them, the service's order kept: MCO's open rooms before the first game in battle, its rooms
    // in battle last (each in MCO's order).
    std::vector<MCListedGame> mco = McoGames();
    const auto mcoInBattle =
        std::ranges::stable_partition(mco, [](const MCListedGame& game) { return !game.InBattle; }).begin();
    const auto firstInBattle = std::ranges::find_if(games, [](const MCListedGame& game) { return game.InBattle; });
    const std::ptrdiff_t at = firstInBattle - games.begin();
    games.insert(games.begin() + at, std::make_move_iterator(mco.begin()), std::make_move_iterator(mcoInBattle));
    games.insert(games.end(), std::make_move_iterator(mcoInBattle), std::make_move_iterator(mco.end()));

    if (games == _Games)
    {
        return false;
    }

    _Games = std::move(games);
    return true;
}

std::vector<MCListedGame> MCGamesList::McoGames() const
{
    std::vector<MCListedGame> games;

    if (!MCMcoRooms::Available() || !MCMcoSwitch::RoomsOn() || !McoWaitOver())
    {
        return games;
    }

    // The service's games' own MCO rooms: each MCO room with the same id and name is one of them, listed already (a game
    // naming another's room hides nothing, the names differing). Port-only (Redux HD): by a set of them, never each
    // room against every one.
    std::set<std::pair<std::string_view, std::string_view>> ours;

    if (_List != nullptr && _List->Listing().has_value())
    {
        for (const MCInternetListing::McoRoom& our : _List->Listing()->McoRooms)
        {
            ours.emplace(our.Id, our.Name);
        }
    }

    for (const MCMcoApi::MCRoom& room : MCMcoRooms::Now().ListedRooms())
    {
        if (ours.contains({room.RoomId, room.Name}))
        {
            continue;
        }

        games.push_back(MCListedGame{.Key = std::format("{}{}", McoKeyPrefix, room.RoomId),
                                     .Name = MCMcoApi::Printable(room.Name),
                                     .Players = {MCMcoApi::Printable(room.Host)},
                                     .Max = room.MaxPlayers,
                                     .InBattle = room.InGame || room.AdmissionClosed,
                                     .McoRoom = room.RoomId,
                                     .Locked = room.Locked,
                                     .Count = room.Players});
    }

    return games;
}

bool MCGamesList::McoWaitOver() const
{
    // Before the list, MCO's copies of its games would show; past the wait (the service slow, or not answering), MCO's
    // rooms show anyway, and the copies go as the list comes.
    return (_List != nullptr && _List->Listing().has_value()) ||
           (!_ListHeard && Clock::now() - _OpenedAt >= McoListWait);
}

MCGamesState MCGamesList::State() const
{
    if (_Where == MCGamesWhere::Lan)
    {
        return _LanListed ? MCGamesState::Listed : MCGamesState::Looking;
    }

    if (_List == nullptr)
    {
        return _Open && !MCInternetGame::Available() ? MCGamesState::Unavailable : MCGamesState::Looking;
    }

    if (const std::optional<MCServiceRefusal> refusal = _List->Refusal(); refusal.has_value())
    {
        return *refusal == MCServiceRefusal::Update ? MCGamesState::Update : MCGamesState::Blocked;
    }

    // MCO's rooms shown without the service's list (McoWaitOver): listed, whatever the list's trouble.
    if (_List->Listing().has_value() || !_Games.empty())
    {
        return MCGamesState::Listed;
    }

    if (const std::optional<std::string> trouble = _List->Trouble(); trouble.has_value())
    {
        return MCSocketOffline(*trouble) ? MCGamesState::Offline : MCGamesState::NotAnswering;
    }

    return MCGamesState::Looking;
}

std::optional<MCListedGame> MCGamesList::Find(std::string_view key) const
{
    const auto found = std::ranges::find(_Games, key, &MCListedGame::Key);
    return found != _Games.end() ? std::optional(*found) : std::nullopt;
}

std::optional<std::pair<int32_t, int32_t>> MCGamesList::Counts() const
{
    if (_List == nullptr || !_List->Listing().has_value())
    {
        return std::nullopt;
    }

    return std::pair{_List->Listing()->Online, _List->Listing()->InGames};
}

// ---- joining and hosting ----

bool MCGameJoin::Begin(MCAsk ask)
{
    _Ask = std::move(ask);
    _End = MCEnd::None;
    _Refusal.clear();
    _CanRetry = false;
    _NeedsUpdate = false;
    _Searches = 0;
    _NextSearch = Clock::now();
    _Joining = false;
    const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();

    if (multiPlayer == nullptr)
    {
        Refuse(_Ask->Hosting ? std::string(NotHostedText) : std::format(UnreachableFormat, _Ask->Shown), true);
        return false;
    }

    if (_Ask->Where == MCGamesWhere::Lan)
    {
        SDL_Log("Games: %s %s on this network", _Ask->Hosting ? "hosting" : "joining", _Ask->Shown.c_str());
        return true;
    }

    // MCO's match: the game joins its guest's bridge on this computer, as a launcher's game joins, and never takes the
    // session over (the bridge reaches only the host: SPEC-mco-rooms.md's "No rollover").
    if (_Ask->Where == MCGamesWhere::Mco)
    {
        MCSessionManager& manager = *multiPlayer->SessionManager;
        manager.ConnectTcp(std::format("{}:{}", LoopbackHost, _Ask->Port));
        manager.McoMatch = true;

        if (manager.DirectPlay != nullptr)
        {
            manager.DirectPlay->NeverTakeOver();
        }

        SDL_Log("Games: joining %s's match through MechCommander Online (port %u)", _Ask->Shown.c_str(),
                static_cast<unsigned>(_Ask->Port));
        return true;
    }

    // The connection is chosen first (choosing it again would leave the session, and the game with it); a guest's
    // address is its game's code, as the links name it. A public game (a host's choice, or a guest's game from the
    // service's list) takes relays only.
    MCSessionManager& manager = *multiPlayer->SessionManager;
    manager.ConnectTcp(_Ask->Hosting ? std::string_view() : std::string_view(_Ask->Key));
    const bool isPublic = _Ask->Hosting ? _Ask->Public : !_Ask->Typed;

    if (!manager.BeginInternet(_Ask->Hosting, _Ask->Hosting ? std::string_view() : std::string_view(_Ask->Key),
                               isPublic))
    {
        Refuse(std::string(NoInternetText));
        return false;
    }

    SDL_Log("Games: %s %s over the internet", _Ask->Hosting ? "hosting" : "joining", _Ask->Shown.c_str());
    return true;
}

void MCGameJoin::Refuse(std::string text, bool canRetry, bool needsUpdate)
{
    SDL_Log("Games: %s %s ended: %s", _Ask.has_value() && _Ask->Hosting ? "hosting" : "joining",
            _Ask.has_value() ? _Ask->Shown.c_str() : "a game", text.c_str());
    _Refusal = std::move(text);
    _CanRetry = canRetry;
    _NeedsUpdate = needsUpdate;
    _End = MCEnd::Refused;
    CallOffRoomJoin();

    if (const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();
        multiPlayer != nullptr && _Ask.has_value() && _Ask->Where == MCGamesWhere::Internet)
    {
        multiPlayer->SessionManager->EndInternet();
    }
}

void MCGameJoin::RefuseFor(std::optional<MCServiceRefusal> refusal, std::optional<std::chrono::seconds> keptOut)
{
    const MCAsk& ask = *_Ask;

    switch (refusal.value_or(MCServiceRefusal::Unreachable))
    {
        case MCServiceRefusal::NoGame:
        case MCServiceRefusal::GameOver:
        {
            Refuse(ask.Typed ? std::format(NoCodeFormat, ask.Key) : std::format(ClosedFormat, ask.Shown));
            return;
        }
        case MCServiceRefusal::Full:
        {
            Refuse(std::format(FullFormat, ask.Shown));
            return;
        }
        case MCServiceRefusal::InBattle:
        {
            Refuse(std::format(StartedFormat, ask.Shown));
            return;
        }
        case MCServiceRefusal::Update:
        {
            Refuse(std::string(UpdateText), false, true);
            return;
        }
        case MCServiceRefusal::TooManyTries:
        {
            Refuse(std::string(TooManyText));
            return;
        }
        case MCServiceRefusal::Banned:
        {
            Refuse(std::string(BannedText));
            return;
        }
        case MCServiceRefusal::Crowded:
        {
            Refuse(std::string(CrowdedText));
            return;
        }

        // Port-only (Redux HD; SPEC-mco-hosting.md's "REMOVE"): its host removed this game's player a while ago.
        case MCServiceRefusal::Removed:
        {
            Refuse(MCRemove::KeptOutLine(ask.Shown, keptOut.value_or(MCRemove::KeptOutFor)));
            return;
        }

        // Anything else the service refused reads as the game not reached or not set up.
        default:
        {
            Refuse(ask.Hosting ? std::string(NotHostedText) : std::format(UnreachableFormat, ask.Shown), true);
            return;
        }
    }
}

auto MCGameJoin::Tend() -> MCEnd
{
    if (!Pending())
    {
        return _End;
    }

    switch (_Ask->Where)
    {
        case MCGamesWhere::Lan:
            _End = TendLan();
            break;
        case MCGamesWhere::Internet:
            _End = TendInternet();
            break;
        case MCGamesWhere::Mco:
            _End = TendMco();
            break;
    }

    return _End;
}

auto MCGameJoin::TendLan() -> MCEnd
{
    const std::shared_ptr<MCMultiPlayer> multiPlayer = MultiPlayer();
    const MCAsk& ask = *_Ask;

    if (ask.Hosting)
    {
        if (multiPlayer->CreateSession(ask.GameName, ask.PlayerName, ask.MaxPlayers) != 0)
        {
            Refuse(std::string(NotHostedText), true);
            return _End;
        }

        return MCEnd::Joined;
    }

    MCSessionManager& manager = *multiPlayer->SessionManager;
    int32_t result = MCSessionManager::JoinUnderWay;

    if (_Joining)
    {
        result = manager.TendJoin();
    }
    else
    {
        // The session as last heard (the list's read doesn't wait for answers, nor does this).
        const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> sessions = manager.GetSessions(false);
        std::shared_ptr<MCFidpSession> room;

        for (size_t i = 0; sessions.has_value() && i < sessions->size() && room == nullptr; i++)
        {
            if (KeyOf((*sessions)[i]->SessionDesc.guidInstance) == ask.Key)
            {
                room = (*sessions)[i];
            }
        }

        if (room == nullptr)
        {
            Refuse(std::format(ClosedFormat, ask.Shown));
            return _End;
        }

        if (room->SessionDesc.dwCurrentPlayers >= room->SessionDesc.dwMaxPlayers)
        {
            Refuse(std::format(FullFormat, ask.Shown));
            return _End;
        }

        result = manager.BeginJoin(room->SessionDesc.guidInstance, ask.PlayerName);
    }

    const std::optional<bool> joined = JoinedRoom(manager, result);

    if (!joined.has_value())
    {
        return MCEnd::None;
    }

    if (*joined)
    {
        return MCEnd::Joined;
    }

    // The host refused this game at the door, saying why, or the room can't be joined.
    if (const std::string refusal = manager.RefusalReason(); !refusal.empty())
    {
        Refuse(DoorText(refusal, ask.Shown));
        return _End;
    }

    switch (manager.LastRoomRefusal)
    {
        case MCRoomRefusal::Full:
            Refuse(std::format(FullFormat, ask.Shown));
            break;
        case MCRoomRefusal::Started:
            Refuse(std::format(StartedFormat, ask.Shown));
            break;
        default:
            Refuse(std::format(UnreachableFormat, ask.Shown), true);
            break;
    }

    return _End;
}

auto MCGameJoin::TendInternet() -> MCEnd
{
    const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();

    if (multiPlayer == nullptr || multiPlayer->SessionManager->Internet == nullptr)
    {
        RefuseFor(std::nullopt);
        return _End;
    }

    MCSessionManager& manager = *multiPlayer->SessionManager;
    const MCInternetGame::Stage stage = manager.Internet->Update();

    if (stage == MCInternetGame::Stage::Failed)
    {
        RefuseFor(manager.Internet->Refusal(), manager.Internet->KeptOut());
        return _End;
    }

    // The room's join under way goes on as the link holds.
    if (stage != MCInternetGame::Stage::Ready && !_Joining)
    {
        return MCEnd::None;
    }

    const MCAsk& ask = *_Ask;

    if (ask.Hosting)
    {
        if (multiPlayer->CreateSession(ask.GameName, ask.PlayerName, ask.MaxPlayers) != 0)
        {
            Refuse(std::string(NotHostedText), true);
            return _End;
        }

        return MCEnd::Joined;
    }

    // A guest's link is open: its host's room is looked for over it, then joined.
    return FindAndJoin(manager, std::format(UnreachableFormat, ask.Shown), true);
}

auto MCGameJoin::TendMco() -> MCEnd
{
    const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();

    if (multiPlayer == nullptr)
    {
        Refuse(std::string(MCMcoRooms::NoMatchText));
        return _End;
    }

    // The bridge carries the session query to the match's host and its answer back.
    return FindAndJoin(*multiPlayer->SessionManager, std::string(MCMcoRooms::NoMatchText), false);
}

auto MCGameJoin::FindAndJoin(MCSessionManager& manager, const std::string& unreachable, bool canRetry) -> MCEnd
{
    const MCAsk& ask = *_Ask;
    int32_t result = MCSessionManager::JoinUnderWay;

    if (_Joining)
    {
        result = manager.TendJoin();
    }
    else
    {
        const Clock::time_point now = Clock::now();

        if (now < _NextSearch)
        {
            return MCEnd::None;
        }

        _NextSearch = now + JoinEvery;

        if (++_Searches > JoinTries)
        {
            Refuse(unreachable, canRetry);
            return _End;
        }

        const std::optional<std::vector<std::shared_ptr<MCFidpSession>>> rooms = manager.GetSessions(false);

        if (!rooms.has_value() || rooms->empty())
        {
            return MCEnd::None;
        }

        const MCFidpSession& room = *rooms->front();

        if (room.SessionDesc.dwCurrentPlayers >= room.SessionDesc.dwMaxPlayers)
        {
            Refuse(std::format(FullFormat, ask.Shown));
            return _End;
        }

        result = manager.BeginJoin(room.SessionDesc.guidInstance, ask.PlayerName);
    }

    const std::optional<bool> joined = JoinedRoom(manager, result);

    if (!joined.has_value())
    {
        return MCEnd::None;
    }

    if (*joined)
    {
        return MCEnd::Joined;
    }

    // The host refused this game at the door, saying why, or the room can't be joined.
    const std::string refusal = manager.RefusalReason();
    Refuse(!refusal.empty() ? DoorText(refusal, ask.Shown) : unreachable, refusal.empty() && canRetry);
    return _End;
}

std::optional<bool> MCGameJoin::JoinedRoom(MCSessionManager& manager, int32_t result)
{
    _Joining = result == MCSessionManager::JoinUnderWay;

    if (_Joining)
    {
        return std::nullopt;
    }

    if (result != 0)
    {
        return false;
    }

    NumLanPlayers = static_cast<int32_t>(manager.GetPlayers(nullptr).size());
    return true;
}

void MCGameJoin::CallOffRoomJoin()
{
    if (!std::exchange(_Joining, false))
    {
        return;
    }

    if (const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame(); multiPlayer != nullptr)
    {
        multiPlayer->SessionManager->CallOffJoin();
    }
}

void MCGameJoin::CallOff()
{
    if (!Pending())
    {
        return;
    }

    SDL_Log("Games: %s %s called off", _Ask->Hosting ? "hosting" : "joining", _Ask->Shown.c_str());
    _End = MCEnd::CalledOff;
    // The room's join under way too (MCO's match's, and this network's, have no internet game to end it with).
    CallOffRoomJoin();

    if (const std::shared_ptr<MCMultiPlayer> multiPlayer = ManagedGame();
        multiPlayer != nullptr && _Ask->Where == MCGamesWhere::Internet)
    {
        multiPlayer->SessionManager->EndInternet();
    }
}
