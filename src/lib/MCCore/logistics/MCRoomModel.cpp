#include "stdafx.h"
#include "logistics/MCRoomModel.h"
#include "logistics/MCCoopRoom.h"
#include "logistics/MCFanMaps.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCMissionNames.h"

#include "gui/MCGuiEvent.h"
#include "gui/MCGuiObject.h"
#include "gui/MCGuiSystem.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "lib/MCReleaseData.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMenuDialog.h"
#include "logistics/MCMenuScreens.h"
#include "main/MCGamePaths.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "mission/MCMission.h"
#include "network/MCInternetGame.h"
#include "network/MCLobbyUpdate.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "network/MCMcoRooms.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCMcoSeats.h"
#include "network/MCRoomEnd.h"
#include "sound/MCSoundSystem.h"

/// <summary>The GUI object the room's tick's timer goes to (the 1998 session screen's timer, as it was).</summary>
class MCRoomTicker final : public MCGuiObject
{
public:
    void HandleEvent(MCGuiEvent& event) override
    {
        if (event.Type != MCGuiEventType::Timer)
        {
            MCGuiObject::HandleEvent(event);
            return;
        }

        if (const std::shared_ptr<MCLogistics> logistics = GlobalLog(); logistics != nullptr)
        {
            logistics->Room.Tick();
        }
    }
};

namespace
{
    /// <summary>The room's tick's timer (the 1998 screen's), and how often it ticks.</summary>
    constexpr int16_t TickTimer = 0;
    constexpr int32_t TickMs = 500;
    /// <summary>How long (the game clock) a room pings after it opens, so the latencies are known.</summary>
    constexpr uint32_t PingMs = 3000;
    /// <summary>
    /// Port-only (the personal build): how long (the game clock) the host waits for a player who joined to ping (its
    /// game up) before it shows that player the room anyway, its pings lost on the way.
    /// </summary>
    constexpr uint32_t ShowAnywayMs = 5000;
    /// <summary>
    /// Port-only (Redux HD): how long (the game clock) the host waits, once a newcomer's game has pinged, for its word that
    /// it seats in place (MCMPMessageType::SeatsInPlace, sent before its first ping) before everyone is shown the room
    /// again, as a game without the word is.
    /// </summary>
    constexpr uint32_t SeatsInPlaceGraceMs = 1000;
    /// <summary>
    /// Port-only (Redux HD): how long (the game clock) the host waits for a newcomer asked alone for the mission's file
    /// (GiveNewcomerTheRoom) to answer before everyone is shown the room again, as for a player whose game didn't ping.
    /// </summary>
    constexpr uint32_t NewcomerFilesMs = ShowAnywayMs;
    /// <summary>The characters the 1998 room's points' box holds (its 8-byte buffer, the last a NUL).</summary>
    constexpr size_t PointsBoxChars = 7;
    /// <summary>The description box's fonts: the mission's, and the check-in's wait.</summary>
    constexpr int32_t DescriptionFont = 0;
    constexpr int32_t CheckInFont = 2;
    /// <summary>The players' lights' states: on no team (or checked in), on a team, checking in.</summary>
    constexpr int32_t LightIdle = 0;
    constexpr int32_t LightOnTeam = 1;
    constexpr int32_t LightCheckingIn = 2;
    /// <summary>Betty's "launch" as the match starts.</summary>
    constexpr uint32_t StartSample = 0x19;
    /// <summary>How long the file check's wait stays once every player has the file (the original's second).</summary>
    constexpr int32_t FilesCheckedCloseMs = 1000;

    /// <summary>Port: names the players whose game data differ from the host's (as good as without the mission).</summary>
    constexpr std::string_view DiffersText = "These players' game data differs from yours: {}";
    /// <summary>
    /// Port-only (Redux HD): names the files this game's copy of the release's data lacks (lib/MCReleaseData.h): the
    /// game folder's were changed, so its data may be what differs.
    /// </summary>
    constexpr std::string_view LackingText = "Your copy of {} isn't the release's.";
    constexpr std::string_view LackingSeparator = ", ";
    /// <summary>
    /// Port: names the players whose builds can't check their game data, who play. Port-only (hotfix 0.8.1; your pick,
    /// 2 Dec): by their game, each kind's two lines, its players as a sentence names them, then "is" or "are" (one or
    /// more), then what they play, then what it means. Base Redux (MCO's: upstream's, whose game says no rules) plays
    /// the match without its options; an older Redux HD (one whose rules lack the data's hash) without those newer than
    /// its game, and its gameplay files unchecked: a mission or mech file of its own starts the match rather than
    /// stopping it (Prashant's note, your pick, 3 Dec: say what it means).
    /// </summary>
    constexpr std::string_view UncheckedFormat = "{} {} {}\n{}";
    constexpr std::string_view OnePlaying = "is";
    constexpr std::string_view ManyPlaying = "are";
    constexpr std::string_view ReduxPlayed = "playing Redux, not Redux HD.";
    constexpr std::string_view ReduxMeans = "Match options are off until they upgrade.";
    constexpr std::string_view OlderPlayed = "playing an older Redux HD.";
    constexpr std::string_view OlderMeans =
        "Newer match options are off, and a difference in their game data won't be caught.";

    /// <summary>
    /// Port-only (Redux HD): why the start waits for the map (MCRoomModel::MapHeldLine): players whose games lack what it
    /// needs, by name and what players see of it ("Tell Ann to upgrade for this map's turrets."); this game's own lacking
    /// what it needs (a later build's map).
    /// </summary>
    constexpr std::string_view UpgradeForMapFormat = "Tell {} to upgrade for this map's {}.";
    constexpr std::string_view UpdateForMapLine = "Update your game to play this map.";

    /// <summary>
    /// Port-only (hotfix 0.8.1): whether player <paramref name="playerId"/>'s game is Redux HD: it said the rules it
    /// plays by (every Redux HD release does, from 0.5.0; base Redux never does).
    /// </summary>
    bool PlaysReduxHd(uint32_t playerId)
    {
        const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
        return game != nullptr && game->PlayerRules.contains(playerId);
    }

    MCRoomModel& Room()
    {
        return GlobalLog()->Room;
    }

    /// <summary>Whether logistics' screen is the room (the 1998 session screen, in the remade room's place too).</summary>
    bool RoomCurrent()
    {
        return MCMenuScreens::Top() == MCMenuScreens::Room();
    }

    /// <summary>The slot of <paramref name="playerId"/> on <paramref name="team"/>, or -1.</summary>
    int32_t FindSlot(std::span<const uint32_t> team, uint32_t playerId)
    {
        const auto found = std::ranges::find(team, playerId);
        return found == team.end() ? -1 : static_cast<int32_t>(found - team.begin());
    }

    /// <summary>The number in a resource point box's text, as the original's <c>atol</c> read it.</summary>
    int32_t ReadPoints(const std::string& text)
    {
        return std::atol(text.c_str());
    }

    /// <summary>
    /// Sends the guaranteed <paramref name="message"/> to every player, or (port-only, Redux HD) to player
    /// <paramref name="to"/> alone.
    /// </summary>
    void SendToRoom(std::span<uint8_t> message, std::optional<uint32_t> to)
    {
        MCSessionManager& manager = *MultiPlayer()->SessionManager;

        if (to.has_value())
        {
            manager.SendMessageToPlayerGuaranteed(*to, message, true);
            return;
        }

        manager.SendMessageToGroup(0, message);
    }

    /// <summary>
    /// Sends a guaranteed message carrying a file name (<paramref name="type"/> load mission or start) to every
    /// player, or to player <paramref name="to"/> alone.
    /// </summary>
    void SendFileName(uint16_t type, std::string_view fileName, std::optional<uint32_t> to = std::nullopt)
    {
        // The header, then the name and its NUL.
        constexpr size_t headerSize = sizeof(MCMPFileNameMessage);
        MCMPFileNameMessage header{};
        header.Tagger.Clear();
        header.Header = type;
        std::vector<uint8_t> buffer(headerSize + fileName.size() + 1, 0);
        std::memcpy(buffer.data(), &header, headerSize);
        std::ranges::copy(fileName, buffer.begin() + headerSize);
        SendToRoom(buffer, to);
    }

    /// <summary>Sends a two-long guaranteed message to every player, or to player <paramref name="to"/> alone.</summary>
    void SendTwoLongs(uint16_t type, int32_t value1, int32_t value2, std::optional<uint32_t> to = std::nullopt)
    {
        MCMPTwoLongMessage message{};
        message.Header = type;
        message.Value1 = value1;
        message.Value2 = value2;
        SendToRoom(LinkupBytes(message), to);
    }

    /// <summary>The file name part of <paramref name="path"/> without folder or extension (<c>_splitpath</c>'s fname).</summary>
    std::string SplitFileName(std::string_view path)
    {
        const size_t slash = path.find_last_of("\\/:");
        std::string_view name = slash == std::string_view::npos ? path : path.substr(slash + 1);
        const size_t dot = name.rfind('.');
        return std::string(dot == std::string_view::npos ? name : name.substr(0, dot));
    }

    /// <summary>Shows <paramref name="text"/> in the message dialog with one button running <paramref name="onOk"/>.</summary>
    void ShowDialog(std::string_view text, std::function<void()> onOk, std::string_view upArt, std::string_view downArt,
                    std::function<void(int32_t)> onResult)
    {
        MCMenuDialog& dialog = *GlobalLog()->Message;
        dialog.SetText(text);
        dialog.SetTwoButton(false);
        dialog.Ok.Exec = std::move(onOk);
        dialog.Ok.SetPictures(upArt, downArt);
        dialog.Ok.Disabled = false;
        dialog.Callback = std::move(onResult);
        dialog.Activate();
    }

    /// <summary>The dialog's Cancel: drops the loaded mission.</summary>
    void MPCancel()
    {
        GlobalLog()->Message->Callback = nullptr;
        Room().CancelMission();
    }

    /// <summary>After a multiplayer save: returns to the room and tells the others which file to load.</summary>
    void MPLoadWorked(int32_t)
    {
        // The 1998 room's mission pick (its load screen) put back, the room shown again through the flow.
        Room().LeftMissionPick();
        Room().TellLoad();
    }

    /// <summary>Tells every player to start the loaded mission.</summary>
    void StartMissionNow()
    {
        std::string missionName = SplitFileName(Room().MissionFile);
        // Port-only (the personal build): the room takes players until here (the original locked it at the ready room's
        // GO).
        MultiPlayer()->SessionManager->LockSession();
        // Port-only (Redux HD): the room starts from where its points are typed: a change the tick hasn't sent yet goes
        // first, so every game starts with the host's points.
        Room().SendChangedPoints();
        SendFileName(GuaranteedHeader(MCMPMessageType::Start), missionName);
        Room().StopTick();
        MultiPlayer()->SessionManager->SendLatencyInfo();
        SoundSystem()->PlayBettySample(StartSample);
        // Port-only (the personal build): a guest still away updating leaves its team first (network/MCLobbyUpdate.h).
        MCLobbyUpdate::MatchStarts();
        Room().PublishMatchState();

        if (!GlobalLog()->LoadMatchMission(missionName))
        {
            LeaveUnloadedMatch();
        }
    }

    /// <summary>
    /// The start: starts the loaded mission. Port-only (the personal build): while a guest is away updating, it asks
    /// first, and OK starts without it if the match can still start (network/MCLobbyUpdate.h).
    /// </summary>
    void StartMission()
    {
        // Port-only (the personal build): a player who joined since the start lit is shown the room first.
        Room().CheckGoodToGo();

        if (!Room().CanStart)
        {
            return;
        }

        const std::string question = MCLobbyUpdate::StartQuestion();

        if (question.empty())
        {
            StartMissionNow();
            return;
        }

        AskMenuQuestion(
            *GlobalLog()->Question, question,
            []
            {
                // Still the room, and the match still able to start (players may have left while it asked).
                if (!RoomCurrent())
                {
                    return;
                }

                Room().CheckGoodToGo();

                if (Room().CanStart)
                {
                    StartMissionNow();
                }
            },
            nullptr, "bg_cancl.tga", true);
    }

    /// <summary>The session's manager, in a multiplayer game.</summary>
    MCOptionalRef<MCSessionManager> Manager()
    {
        const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

        if (game == nullptr || game->SessionManager == nullptr)
        {
            return std::nullopt;
        }

        return *game->SessionManager;
    }

    /// <summary>The slot of <paramref name="playerId"/> on <paramref name="team"/>, if it's there.</summary>
    std::optional<int8_t> SlotOf(std::span<const uint32_t> team, uint32_t playerId)
    {
        const auto found = std::ranges::find(team, playerId);
        return found == team.end() ? std::nullopt : std::optional(static_cast<int8_t>(found - team.begin()));
    }

    /// <summary>Whether <paramref name="team"/> is one of the two teams.</summary>
    bool IsTeam(int8_t team)
    {
        return team == MCRoomModel::Team1 || team == MCRoomModel::Team2;
    }

    /// <summary>A mission's name as loaded from <paramref name="fileName"/> (a name, or a game path to its packet): the
    /// file's name without its folders or extension.</summary>
    std::string MissionStem(std::string_view fileName)
    {
        const size_t folderEnd = fileName.find_last_of("/\\");
        const std::string_view name = folderEnd == std::string_view::npos ? fileName : fileName.substr(folderEnd + 1);
        return std::string(name.substr(0, name.rfind('.')));
    }
}

auto MCRoomModel::Players() const -> std::vector<MCPlayer>
{
    const MCOptionalRef<MCSessionManager> manager = Manager();

    if (!manager.has_value() || !Made())
    {
        return {};
    }

    // The players with a name on the room (the 1998 screen's name slots, by id), the session's names and numbers.
    std::vector<MCPlayer> players;

    for (const MCSeat& seat : Seats)
    {
        if (seat.Id == NoPlayer)
        {
            continue;
        }

        const std::shared_ptr<MCFidpPlayer> session = manager->get().GetPlayer(seat.Id);

        if (session == nullptr)
        {
            continue;
        }

        MCPlayer player{.Id = session->Id,
                        .Name = session->Name,
                        .Number = session->PlayerNumber,
                        .Host = session->Id == manager->get().ServerID,
                        .Me = session->Id == manager->get().MyPlayerID};

        if (const std::optional<int8_t> slot = SlotOf(Team1Players, player.Id); slot.has_value())
        {
            player.Team = Team1;
            player.Slot = *slot;
        }
        else if (const std::optional<int8_t> slot2 = SlotOf(Team2Players, player.Id); slot2.has_value())
        {
            player.Team = Team2;
            player.Slot = *slot2;
        }

        players.push_back(std::move(player));
    }

    return players;
}

auto MCRoomModel::Hosting() const -> bool
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
    return game != nullptr && game->IsHost != 0;
}

auto MCRoomModel::HostName() const -> std::string
{
    const MCOptionalRef<MCSessionManager> manager = Manager();

    if (!manager.has_value())
    {
        return {};
    }

    const std::shared_ptr<MCFidpPlayer> host = manager->get().GetPlayer(manager->get().ServerID);
    return host != nullptr ? host->Name : std::string();
}

auto MCRoomModel::Name() const -> std::string
{
    const MCOptionalRef<MCSessionManager> manager = Manager();
    const std::shared_ptr<MCFidpSession> session = manager.has_value() ? manager->get().CurrentSession() : nullptr;
    return session != nullptr ? session->Name : std::string();
}

auto MCRoomModel::Most() const -> int32_t
{
    const MCOptionalRef<MCSessionManager> manager = Manager();
    const std::shared_ptr<MCFidpSession> session = manager.has_value() ? manager->get().CurrentSession() : nullptr;
    return session != nullptr ? static_cast<int32_t>(session->SessionDesc.dwMaxPlayers)
                              : static_cast<int32_t>(MaxPlayers);
}

auto MCRoomModel::Where() const -> MCWhere
{
    if (LaunchedFromLobby)
    {
        return MCWhere::Launcher;
    }

    // MCO's match is an internet game, listed in MCO's lobby as INTERNET lists it, though its link is the bridge's.
    if (MCMcoRooms::InMatch())
    {
        return MCWhere::Internet;
    }

    const MCOptionalRef<MCSessionManager> manager = Manager();
    return manager.has_value() && manager->get().Internet != nullptr ? MCWhere::Internet : MCWhere::Lan;
}

auto MCRoomModel::Public() const -> bool
{
    if (MCMcoRooms::InMatch())
    {
        return true;
    }

    const MCOptionalRef<MCSessionManager> manager = Manager();
    return manager.has_value() && manager->get().Internet != nullptr && manager->get().Internet->Public();
}

auto MCRoomModel::Code() const -> std::string
{
    const MCOptionalRef<MCSessionManager> manager = Manager();
    return manager.has_value() && manager->get().Internet != nullptr ? manager->get().Internet->Code() : std::string();
}

auto MCRoomModel::Points(int8_t team) const -> int32_t
{
    return team == Team1 ? Team1Points : team == Team2 ? Team2Points : 0;
}

auto MCRoomModel::TechBase(int8_t team) const -> int8_t
{
    return team == Team1 ? Team1TechBase : team == Team2 ? Team2TechBase : InnerSphere;
}

auto MCRoomModel::HasMission() const -> bool
{
    return Hosting() ? !MissionFile.empty() : !LoadedMission.empty();
}

auto MCRoomModel::Assign(uint32_t playerId, int8_t team, int8_t slot) -> void
{
    if (Made() && CanChangeTeams())
    {
        AssignPlayer(playerId, IsTeam(team) ? team : NoTeam, IsTeam(team) ? slot : 0, false);
    }
}

auto MCRoomModel::JoinTeam(uint32_t playerId, int8_t team) -> void
{
    if (!IsTeam(team))
    {
        Assign(playerId, NoTeam, 0);
        return;
    }

    const std::array<uint32_t, TeamSlots>& players = team == Team1 ? Team1Players : Team2Players;

    // Already on it: it stays where it is.
    if (SlotOf(players, playerId).has_value())
    {
        return;
    }

    if (const std::optional<int8_t> open = SlotOf(players, NoPlayer); open.has_value())
    {
        Assign(playerId, team, *open);
    }
}

auto MCRoomModel::SetTechBase(int8_t team, int8_t techBase) -> void
{
    if (Made() && CanChangeForces() && IsTeam(team) && (techBase == InnerSphere || techBase == Clan))
    {
        PickTechBase(team, techBase);
    }
}

auto MCRoomModel::SetPoints(int8_t team, int32_t points) -> void
{
    if (!Made() || !CanChangeForces())
    {
        return;
    }

    if (team == Team1)
    {
        SetTeam1RP(std::max(points, 0));
    }
    else if (team == Team2)
    {
        SetTeam2RP(std::max(points, 0));
    }
}

auto MCRoomModel::ChooseMission(std::string_view mission) -> void
{
    if (Made() && CanChangeTeams())
    {
        LoadMission(mission);
    }
}

auto MCRoomModel::ChooseCoopMission(std::string_view mission) -> bool
{
    if (!Made() || !CanChangeTeams() || !MCCoopRoom::Write(mission))
    {
        return false;
    }

    LoadMission(MCCoopRoom::PacketName(mission));
    return true;
}

auto MCRoomModel::BeginPlanning() -> void
{
    if (Made() && Hosting() && CanStart && !LetsIn() && !Admitting())
    {
        Begin();
    }
}

auto MCRoomModel::Waiting() const -> std::vector<MCMcoSeats::MCWaiting>
{
    return Made() ? MCMcoSeats::Waiting() : std::vector<MCMcoSeats::MCWaiting>();
}

auto MCRoomModel::LetsIn() const -> bool
{
    return Hosting() && !Waiting().empty();
}

auto MCRoomModel::CanLetIn() const -> bool
{
    return LetsIn() && std::ranges::all_of(Waiting(), &MCMcoSeats::MCWaiting::Ready);
}

auto MCRoomModel::Admitting() const -> bool
{
    return Made() && Hosting() && MCMcoSeats::Admitting();
}

auto MCRoomModel::LetIn() -> void
{
    if (CanLetIn())
    {
        _LetInPressed = true;
        MCMcoSeats::LetIn();
    }
}

auto MCRoomModel::LetInFailed() const -> bool
{
    return _LetInPressed && LetsIn() && MCMcoSeats::LetInFailed();
}

auto MCRoomModel::Tend() -> void
{
    if (const std::shared_ptr<MCMultiPlayer> game = MultiPlayer(); game != nullptr)
    {
        game->UpdateMatchOptions();
    }

    // Port-only (Redux HD): the start checked again when whom the map waits for changes (a player's features come, a
    // player leaves).
    if (Made() && MapHeldLine() != MapHeld)
    {
        CheckGoodToGo();
    }

    // MCO's refusal stays until LET IN asks again: its failure is said only while anyone still waits. Port-only
    // (Redux HD): kept while those let in are on their way, so a failure then is said as their cards come back.
    if (_LetInPressed && Waiting().empty() && !Admitting())
    {
        _LetInPressed = false;
    }
}

auto MCRoomModel::Seat(size_t seat, uint32_t playerId) -> void
{
    MCSeat& seated = Seats.at(seat);
    seated.Id = playerId;
    const MCOptionalRef<MCSessionManager> manager = Manager();

    if (const std::shared_ptr<MCFidpPlayer> player =
            manager.has_value() && playerId != NoPlayer ? manager->get().GetPlayer(playerId) : nullptr;
        player != nullptr)
    {
        seated.Name = player->Name;
    }
}

auto MCRoomModel::SeatOf(uint32_t playerId) -> MCOptionalRef<MCSeat>
{
    const auto found = std::ranges::find(Seats, playerId, &MCSeat::Id);
    return found != Seats.end() && playerId != NoPlayer ? MCOptionalRef<MCSeat>(*found) : std::nullopt;
}

auto MCRoomModel::ShowsName(uint32_t playerId) const -> bool
{
    return playerId != NoPlayer &&
           std::ranges::any_of(Seats, [playerId](const MCSeat& seat) { return seat.Shown && seat.Id == playerId; });
}

auto MCRoomModel::ShowSeat(size_t seat, bool shown) -> void
{
    Seats.at(seat).Shown = shown;
    ToView([seat, shown](MCRoomView& view) { view.ShowName(seat, shown); });
}

auto MCRoomModel::AskingFiles() const -> bool
{
    return std::ranges::any_of(Seats, [](const MCSeat& seat) { return seat.Files == MCFileStatus::Waiting; });
}

MCRoomModel::MCRoomModel() = default;

MCRoomModel::~MCRoomModel() = default;

template <typename F> void MCRoomModel::ToView(F&& tell) const
{
    if (const std::shared_ptr<MCRoomView> view = _View.lock(); view != nullptr)
    {
        std::forward<F>(tell)(*view);
    }
}

auto MCRoomModel::SetView(std::weak_ptr<MCRoomView> view) -> void
{
    _View = std::move(view);
}

auto MCRoomModel::SetMade(bool made) -> void
{
    _Made = made;
}

auto MCRoomModel::Made() const -> bool
{
    return _Made;
}

auto MCRoomModel::LeftMissionPick() const -> void
{
    ToView([](MCRoomView& view) { view.LeftMissionPick(); });
}

auto MCRoomModel::SeatIndexOf(uint32_t playerId) const -> std::optional<size_t>
{
    const auto found = std::ranges::find(Seats, playerId, &MCSeat::Id);
    return found == Seats.end() ? std::nullopt : std::optional(static_cast<size_t>(found - Seats.begin()));
}

auto MCRoomModel::SortedPlayerIds(std::span<const uint32_t> ids) -> std::array<uint32_t, MaxPlayers>
{
    std::array<uint32_t, MaxPlayers> sorted;
    sorted.fill(NoPlayer);
    std::ranges::copy(ids.first(std::min(ids.size(), MaxPlayers)), sorted.begin());
    // Empty slots are the largest id, so they end up last.
    std::ranges::sort(sorted);
    return sorted;
}

auto MCRoomModel::Activate(bool refresh) -> void
{
    const bool isHost = MultiPlayer()->IsHost != 0;
    // Port-only (the personal build): a host opens its room alone and waits for players (the original's ready room
    // waited, and its GO took two); back from a match, or a guest, the room still takes two.
    const size_t fewest = isHost && !refresh ? 1 : 2;

    if (MultiPlayer()->SessionManager->GetPlayers(nullptr).size() < fewest)
    {
        Cancel();
        return;
    }

    PingUntil = MCPort::Milliseconds() + PingMs;
    Pinging = true;
    CanStart = false;
    // Port-only (Redux HD): a room opened afresh says no LET IN's failure of before; port-only (hotfix 0.8.1): and tells
    // the host again whose game data it can't check.
    _LetInPressed = false;

    if (!refresh)
    {
        ToldUnchecked.clear();
    }

    // The view's tabs and buttons a new room's (SPEC-menus.md's stage 2: EXIT goes back one screen, as Escape does), and
    // its names hidden, each at its row.
    ToView([](MCRoomView& view) { view.Opening(); });

    for (MCSeat& seat : Seats)
    {
        seat.Shown = false;
    }

    CancelMission();
    Team2RP = 0;
    Team1RP = 0;
    Team1Players.fill(NoPlayer);
    Team2Players.fill(NoPlayer);
    NumUnassigned = 0;
    NumPlayers = 0;

    if (isHost && !refresh)
    {
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::SwitchScreen), 1, 0);
    }

    // Port-only: the room opens on the chat. Every build says what it plays by, and the host's match options go to the
    // guests (its last ones, kept for the session; at first its command line's) as far as every build plays them.
    MultiPlayer()->SendPlayerRules();

    if (isHost)
    {
        MultiPlayer()->SendMatchOptions();
    }

    Team1TechBase = InnerSphere;
    Team2TechBase = Clan;
    ToView([](MCRoomView& view) { view.ShowTechBases(); });

    // The players' ids in ascending order (the empty slots last).
    std::vector<uint32_t> sessionIds;
    const auto& players = MultiPlayer()->SessionManager->GetPlayers(nullptr);
    NumPlayers = static_cast<int32_t>(players.size());

    // Port-only (Redux HD): a host's room opened alone (hosting) has heard no guest's word yet.
    if (isHost && !refresh && players.size() == 1)
    {
        SeatingGuests.clear();
    }

    // Port-only (Redux HD): the slots kept for guests back from an update, only while the host shows its room again.
    if (!isHost || refresh || players.size() == 1)
    {
        BackInSlots = NoneBackInSlots();
    }

    for (const auto& player : players)
    {
        sessionIds.push_back(player->Id);
    }

    const std::array<uint32_t, MaxPlayers> ids = SortedPlayerIds(sessionIds);

    if (GlobalLog()->PlayerLights == nullptr)
    {
        GlobalLog()->MakePlayerLights();
    }

    MCMPPlayerLights& lights = *GlobalLog()->PlayerLights;
    lights.SetNumPlayers(NumPlayers);
    size_t index = 0;
    // Port-only (the personal build): the host's guests whose games are up as they are shown the room (WatchRoom).
    ShownReady.clear();

    for (const auto& player : players)
    {
        if (player->HeardPing)
        {
            ShownReady.insert(player->Id);
        }
    }

    do
    {
        Seat(index, ids[index]);
        ShowSeat(index, true);
        AssignPlayer(ids[index], NoTeam, 0, true);
        lights.SetPlayerID(static_cast<int32_t>(index), ids[index]);
        lights.SetPlayerStatus(ids[index], refresh ? LightCheckingIn : LightIdle);
        ++index;
    } while (index < MaxPlayers && ids[index] != NoPlayer);

    // Port-only (Redux HD): no host's move waits for a seat in a room opened afresh.
    HeldMoves.clear();

    // Port-only (Redux HD): the seats past the players emptied. The 1998 room kept their last players' ids, hidden, so
    // a room hosted again after a fuller one asked them for its map's file ("Checking for game file" until CANCEL), and
    // had no free seat for a newcomer seated in place.
    for (; index < MaxPlayers; ++index)
    {
        Seat(index, NoPlayer);
    }

    // Port-only (Redux HD): a guest tells its host it seats a player who joins after it (WatchRoom), before its first
    // ping says its room is up.
    if (!isHost)
    {
        MCFIGuaranteedMessageHeader seatsInPlace{};
        seatsInPlace.Header = GuaranteedHeader(MCMPMessageType::SeatsInPlace);
        MultiPlayer()->SessionManager->SendMessageToServerGuaranteed(LinkupBytes(seatsInPlace));
    }

    if (!isHost || refresh)
    {
        ControlsOff();

        if (refresh)
        {
            // Back from a mission: wait for everyone to check in again.
            const std::array<std::string, 1> waiting = {LoadGameString(0xb8, 0xfe)};
            ToView([&waiting](MCRoomView& view) { view.ShowMissionText(CheckInFont, waiting); });
            CheckingIn = true;
            MCFIGuaranteedMessageHeader checkIn{};
            checkIn.Header = GuaranteedHeader(MCMPMessageType::SessionCheckIn);
            MultiPlayer()->SessionManager->SendMessageToGroup(0, LinkupBytes(checkIn));
            MultiPlayer()->PlayerSessionCheckIn[MultiPlayer()->SessionManager->MyPlayer()->PlayerNumber] = -1;
            SomeoneCheckedIn();
        }
    }
    else
    {
        ControlsOn();
    }

    MissionName.clear();
    MapName.clear();
    MissionTime.clear();
    // The chat, the ticker and the lights on the room's view.
    ToView([](MCRoomView& view) { view.Opened(); });

    // Port-only (the personal build): unique, as the room shown again opens the room again.
    if (_Ticker == nullptr)
    {
        _Ticker = MCGuiRef<MCRoomTicker>::Make();
    }

    GuiSystem().AddUniqueTimer(_Ticker.Pin(), TickTimer, TickMs, 0, 0, false);
    MultiPlayer()->ChatCallback = LogisticsChatCallback;
}

auto MCRoomModel::Tick() -> void
{
    if (MultiPlayer() == nullptr)
    {
        StopTick();
        return;
    }

    // Ping for the first three seconds so the latencies are known.
    if (Pinging)
    {
        if (MCPort::Milliseconds() < PingUntil)
        {
            if (MultiPlayer()->SessionManager->IsHost == 0)
            {
                MultiPlayer()->SessionManager->SendPing();
            }
        }
        else
        {
            Pinging = false;
        }
    }

    SendChangedPoints();
    WatchRoom();
}

auto MCRoomModel::SendChangedPoints() -> void
{
    // Tell the others when the host changed a team's points: what it typed in the 1998 room's boxes, as they hold it.
    ToView([](MCRoomView& view) { view.TakeTypedPoints(); });
    Team1Points = ReadPoints(PointsText[0]);
    Team2Points = ReadPoints(PointsText[1]);

    if (Team1RP != Team1Points)
    {
        Team1RP = Team1Points;

        if (MultiPlayer()->IsHost != 0)
        {
            SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team1RP, 1);
        }
    }

    if (Team2RP != Team2Points)
    {
        Team2RP = Team2Points;

        if (MultiPlayer()->IsHost != 0)
        {
            SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team2RP, 2);
        }
    }
}

auto MCRoomModel::StopTick() const -> void
{
    if (_Ticker != nullptr)
    {
        GuiSystem().RemoveTimer(*_Ticker, TickTimer);
    }
}

auto MCRoomModel::StopBoxTimers() -> void
{
    ToView([](MCRoomView& view) { view.StopBoxTimers(); });
}

auto MCRoomModel::ShowRoomAgain() -> void
{
    // The host's picks as they stand; the room then starts afresh, for everyone.
    const std::array<uint32_t, TeamSlots> team1 = Team1Players;
    const std::array<uint32_t, TeamSlots> team2 = Team2Players;
    const std::array<int8_t, 2> techBases = {Team1TechBase, Team2TechBase};
    const std::array<int32_t, 2> points = {Team1Points, Team2Points};
    // The host's own mission, or (Port-only, Redux HD) a room's taken over, whose host loaded it (TakeOverRoom).
    const std::string mission = LoadedMission;
    SDL_Log("Session screen: showing the room to %zu players again%s",
            MultiPlayer()->SessionManager->GetPlayers(nullptr).size(),
            mission.empty() ? "" : ", its mission asked of everyone again");
    // Port-only (the WIP 16 review): a guest away updating keeps its seat and its slot, as a rematch's player does:
    // the room opened afresh seats only those in the session, and its return (PlayerBack) found no seat to move.
    std::vector<MCSeat> away;
    std::ranges::copy_if(Seats, std::back_inserter(away),
                         [](const MCSeat& seat) { return seat.Id != NoPlayer && MCLobbyUpdate::Away(seat.Id); });
    Activate(false);

    // The mission first (every player asked for its file again, the newcomer too): its load sets its own points and,
    // when it locks them, its tech bases.
    if (!mission.empty())
    {
        LoadMission(mission);
    }

    for (const MCSeat& kept : away)
    {
        if (SeatNewcomer(kept.Id))
        {
            SeatOf(kept.Id)->get().Name = kept.Name;
        }
    }

    // Each player still here back in its slot, told to everyone.
    const auto placeAgain = [this](int8_t team, const std::array<uint32_t, TeamSlots>& players)
    {
        for (size_t slot = 0; slot < TeamSlots; ++slot)
        {
            if (players[slot] != NoPlayer && SeatIndexOf(players[slot]).has_value())
            {
                AssignPlayer(players[slot], team, static_cast<int8_t>(slot), false);
            }
        }
    };

    placeAgain(Team1, team1);
    placeAgain(Team2, team2);
    // Port-only (Redux HD): a rematch's player back in its slot (network/MCRoomEnd.h), and a guest back from its update.
    MCRoomEnd::PlaceReturning(*this);
    PlaceBackInSlots();
    SetTeamsAgain(techBases, points);
}

auto MCRoomModel::SetTeamsAgain(const std::array<int8_t, 2>& techBases, const std::array<int32_t, 2>& points) -> void
{
    if (Locked)
    {
        return;
    }

    for (int8_t team = Team1; team <= Team2; ++team)
    {
        const int8_t techBase = techBases[static_cast<size_t>(team - 1)];
        SetTeamTechBase(team, techBase);
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::TechbaseChange), team, techBase);
    }

    // The tick sends them (each team's last sent is 0 now); the mission's load sends them again after its own.
    SetTeam1RP(points[0]);
    SetTeam2RP(points[1]);
}

auto MCRoomModel::Picks() const -> MCRoomPicks
{
    MCRoomPicks picks;
    picks.Mission = MissionFile.empty() ? std::string() : LoadedMission;
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    const auto names =
        [&manager](const std::array<uint32_t, TeamSlots>& players, std::array<std::string, TeamSlots>& into)
    {
        for (size_t slot = 0; slot < TeamSlots; ++slot)
        {
            const std::shared_ptr<MCFidpPlayer> player =
                players[slot] != NoPlayer ? manager.GetPlayer(players[slot]) : nullptr;
            into[slot] = player != nullptr ? player->Name : std::string();
        }
    };

    names(Team1Players, picks.Team1);
    names(Team2Players, picks.Team2);
    picks.TechBases = {Team1TechBase, Team2TechBase};
    picks.Points = {Team1Points, Team2Points};
    return picks;
}

auto MCRoomModel::TakePicks(const MCRoomPicks& picks) -> void
{
    if (!picks.Mission.empty())
    {
        LoadMission(picks.Mission);
    }

    PlaceByName(picks);
    SetTeamsAgain(picks.TechBases, picks.Points);
}

auto MCRoomModel::PlaceByName(const MCRoomPicks& picks) -> void
{
    MCSessionManager& manager = *MultiPlayer()->SessionManager;

    for (int8_t team = Team1; team <= Team2; ++team)
    {
        const std::array<std::string, TeamSlots>& names = team == Team1 ? picks.Team1 : picks.Team2;

        for (size_t slot = 0; slot < TeamSlots; ++slot)
        {
            const std::array<uint32_t, TeamSlots>& players = team == Team1 ? Team1Players : Team2Players;

            if (names[slot].empty() || players[slot] != NoPlayer)
            {
                continue;
            }

            // The player of that name in the room, on no team yet.
            const auto& inRoom = manager.GetPlayers(nullptr);
            const auto named = std::ranges::find_if(inRoom,
                                                    [&](const std::shared_ptr<MCFidpPlayer>& player)
                                                    {
                                                        return player != nullptr && player->Name == names[slot] &&
                                                               SeatIndexOf(player->Id).has_value() &&
                                                               FindSlot(Team1Players, player->Id) < 0 &&
                                                               FindSlot(Team2Players, player->Id) < 0;
                                                    });

            if (named != inRoom.end())
            {
                SDL_Log("Session screen: %s back in team %d's slot %zu", names[slot].c_str(), team, slot);
                AssignPlayer((*named)->Id, team, static_cast<int8_t>(slot), false);
            }
        }
    }
}

auto MCRoomModel::AllShown() const -> bool
{
    // A player leaving has lost its number (it is still listed while its leave is told).
    return std::ranges::all_of(
        MultiPlayer()->SessionManager->GetPlayers(nullptr), [this](const auto& player)
        { return player == nullptr || !player->HasPlayerNumber || SeatIndexOf(player->Id).has_value(); });
}

auto MCRoomModel::ShownWithGameUp(uint32_t playerId) const -> bool
{
    return ShownReady.contains(playerId);
}

auto MCRoomModel::WatchRoom() -> void
{
    MCMultiPlayer& game = *MultiPlayer();

    if (!RoomCurrent())
    {
        return;
    }

    MCSessionManager& manager = *game.SessionManager;
    const auto& players = manager.GetPlayers(nullptr);

    // Port-only (Redux HD): a guest seats a player who joined after it, as its host does (MCMPMessageType::SeatsInPlace);
    // the host's picks for it come as they're made. Its host shows the room again instead where that's its way.
    if (game.IsHost == 0)
    {
        if (GuestSeatsNewcomers())
        {
            for (const auto& player : players)
            {
                if (player != nullptr && player->HasPlayerNumber && !SeatIndexOf(player->Id).has_value())
                {
                    SeatNewcomer(player->Id);
                }
            }
        }

        return;
    }

    // Port-only (Redux HD): a room rolled over to this game (TakeOverRoom), its options taken already: shown again.
    if (std::exchange(TakingOver, false))
    {
        SDL_Log("Session screen: this game hosts the room now (its host has gone), %zu players in it", players.size());
        ShowRoomAgain();
        return;
    }

    // Port: a configured match (MPGameConfiguration) goes on as soon as every player it named has joined, straight to
    // the mech bay: no map screen or settings wait. A problem leaves the host here, with START.
    if (GameConfiguration.Active)
    {
        MPPollConfiguredMatch();

        if (players.size() >= GameConfiguration.Roster.size() &&
            std::ranges::all_of(GameConfiguration.Roster,
                                [&players](const MPGamePlayer& wanted)
                                {
                                    return std::ranges::any_of(players, [&wanted](const auto& player)
                                                               { return player->Name == wanted.Name; });
                                }))
        {
            MPBeginConfiguredMatch();
        }

        if (!RoomCurrent())
        {
            return;
        }
    }

    // Who joined, and whether each game is up. A player gone is forgotten.
    const uint32_t now = MCPort::Milliseconds();
    const auto gone = [&manager](const auto& seen) { return manager.GetPlayer(seen.first) == nullptr; };
    std::erase_if(SeenSince, gone);
    std::erase_if(PingedSince, gone);
    bool showAgain = false;
    // Port-only (Redux HD): whether every guest seated seats a newcomer itself, so a newcomer whose game does too is
    // given the room alone.
    const bool guestsSeat = std::ranges::all_of(players,
                                                [&](const auto& player)
                                                {
                                                    return player == nullptr || player->Id == manager.MyPlayerID ||
                                                           !SeatIndexOf(player->Id).has_value() ||
                                                           SeatingGuests.contains(player->Id);
                                                });
    std::vector<uint32_t> newcomers;

    for (const auto& player : players)
    {
        if (player == nullptr || player->Id == manager.MyPlayerID || !player->HasPlayerNumber)
        {
            continue;
        }

        const uint32_t since = SeenSince.try_emplace(player->Id, now).first->second;

        if (!SeatIndexOf(player->Id).has_value())
        {
            if (guestsSeat && SeatingGuests.contains(player->Id))
            {
                newcomers.push_back(player->Id);
                continue;
            }

            // Its game up without the word yet (it comes before the first ping): a moment for it, where it matters.
            const uint32_t pinged = player->HeardPing ? PingedSince.try_emplace(player->Id, now).first->second : now;
            const bool wordDue = guestsSeat && now - pinged < SeatsInPlaceGraceMs;
            showAgain = showAgain || (player->HeardPing && !wordDue) || now - since >= ShowAnywayMs;
        }
        else if (player->HeardPing && !ShownReady.contains(player->Id))
        {
            // Shown the room before its game was up: shown it again now that it is.
            showAgain = true;
        }
    }

    // START waits for a player who joined until it is shown.
    if (!AllShown())
    {
        CheckGoodToGo();
    }

    // Nothing under way in the room: a match, the wait for check-ins after one, a configured match's or a mission's
    // wait for the players' files, a dialog.
    const bool busy = game.InLogistics || game.InMission || MPConfiguredMatchWaiting() ||
                      GlobalLog()->Message->IsShowing() || GlobalLog()->Question->IsShowing();

    // Port-only (Redux HD): a newcomer asked alone for the mission's file that hasn't answered in a while (its game
    // never will): everyone is shown the room again, whose check of everyone says whom it waits for, with its CANCEL.
    // Nothing else in the room went on meanwhile: no newcomer seated, START off.
    if (!busy && !Inquiry.Newcomers.empty() && now - Inquiry.AskedAt >= NewcomerFilesMs && AskingFiles())
    {
        SDL_Log(
            "Session screen: %zu newcomers asked for the mission's file haven't answered in %u ms; showing everyone "
            "the room again",
            Inquiry.Newcomers.size(), NewcomerFilesMs);
        ShowRoomAgain();
        return;
    }

    if ((!showAgain && newcomers.empty()) || busy || AskingFiles())
    {
        return;
    }

    if (showAgain)
    {
        ShowRoomAgain();
        return;
    }

    for (const uint32_t newcomer : newcomers)
    {
        // A newcomer who couldn't be seated in place was shown the room with everyone, the others too.
        if (!GiveNewcomerTheRoom(newcomer))
        {
            return;
        }
    }
}

auto MCRoomModel::GuestSeatsNewcomers() const -> bool
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
    return game != nullptr && game->IsHost == 0 && !Locked && !CheckingIn && !game->InLogistics && !game->InMission;
}

auto MCRoomModel::SeatNewcomer(uint32_t playerId) -> bool
{
    const auto free = std::ranges::find(Seats, NoPlayer, &MCSeat::Id);

    if (playerId == NoPlayer || SeatIndexOf(playerId).has_value() || free == Seats.end() ||
        GlobalLog()->PlayerLights == nullptr)
    {
        return false;
    }

    // As the room's opening seats each player (Activate): its seat, shown, on no team, and its light.
    const auto seat = static_cast<size_t>(free - Seats.begin());
    MCMPPlayerLights& lights = *GlobalLog()->PlayerLights;
    NumPlayers++;
    lights.SetNumPlayers(NumPlayers);
    Seat(seat, playerId);
    ShowSeat(seat, true);
    AssignPlayer(playerId, NoTeam, 0, true);
    lights.SetPlayerID(static_cast<int32_t>(seat), playerId);
    lights.SetPlayerStatus(playerId, LightIdle);

    // Port-only (Redux HD): on a guest, the host's move of it that came before it could be seated.
    if (const auto held = HeldMoves.find(playerId); held != HeldMoves.end())
    {
        const auto [team, slot] = held->second;
        HeldMoves.erase(held);
        AssignPlayer(playerId, team, slot, false);
    }

    return true;
}

auto MCRoomModel::GuestSeatsInPlace(uint32_t playerId) -> void
{
    if (SeatingGuests.insert(playerId).second)
    {
        const MCOptionalRef<MCSessionManager> manager = Manager();
        const std::shared_ptr<MCFidpPlayer> guest = manager.has_value() ? manager->get().GetPlayer(playerId) : nullptr;
        SDL_Log("MultiPlayer: %s seats a player who joins after it",
                guest != nullptr ? guest->Name.c_str() : std::format("player {}", playerId).c_str());
    }
}

auto MCRoomModel::SendPointsTo(uint32_t playerId) const -> void
{
    SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team1Points, 1, playerId);
    SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team2Points, 2, playerId);
}

auto MCRoomModel::TellLoad() const -> void
{
    if (AllShown())
    {
        SendFileName(GuaranteedHeader(MCMPMessageType::LoadMission), MissionFile);
        // Port-only (the personal build): then the points as the host has them: a guest's load sets the mission's own,
        // and the host may have changed them since (or set them again as it showed the room again).
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team1Points, 1);
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::RPUpdate), Team2Points, 2);
        return;
    }

    // Port-only (Redux HD): a player who joined meanwhile wasn't asked for the file, so isn't told to load it: each
    // player seated is, alone, and the newcomer is given the room, or everyone shown it again, in its turn
    // (WatchRoom). The personal build told nobody, and the guests' rooms went on showing the map before.
    const uint32_t me = MultiPlayer()->SessionManager->MyPlayerID;

    for (const MCSeat& seat : Seats)
    {
        if (seat.Id != NoPlayer && seat.Id != me)
        {
            SendFileName(GuaranteedHeader(MCMPMessageType::LoadMission), MissionFile, seat.Id);
            SendPointsTo(seat.Id);
        }
    }
}

auto MCRoomModel::GiveNewcomerTheRoom(uint32_t playerId) -> bool
{
    // No seat for it (none free, or the room's lights not made): everyone is shown the room again, which seats every
    // player, rather than a try on every tick.
    if (!SeatNewcomer(playerId))
    {
        SDL_Log("Session screen: player %u couldn't be seated in place; showing everyone the room again", playerId);
        ShowRoomAgain();
        return false;
    }

    const MCOptionalRef<MCSeat> seat = SeatOf(playerId);
    SDL_Log("Session screen: %s seated in place, given the room as it stands",
            seat.has_value() ? seat->get().Name.c_str() : "a newcomer");
    ShownReady.insert(playerId);

    // A rematch's player back in its slot, told to everyone (network/MCRoomEnd.h), as the room shown again places it; so
    // is a guest back from its update.
    MCRoomEnd::PlaceReturning(*this);
    PlaceBackInSlots();

    // Each placed player's team and slot (the newcomer's own told to everyone already).
    for (const int8_t team : {Team1, Team2})
    {
        const std::array<uint32_t, TeamSlots>& placed = team == Team1 ? Team1Players : Team2Players;

        for (size_t slot = 0; slot < TeamSlots; ++slot)
        {
            if (placed[slot] == NoPlayer || placed[slot] == playerId)
            {
                continue;
            }

            MCMPJoinTeamMessage joined{};
            joined.Header = GuaranteedHeader(MCMPMessageType::JoinTeam);
            joined.PlayerID = placed[slot];
            joined.Team = team;
            joined.Slot = static_cast<int8_t>(slot);
            SendToRoom(LinkupBytes(joined), playerId);
        }

        SendTwoLongs(GuaranteedHeader(MCMPMessageType::TechbaseChange), team,
                     team == Team1 ? Team1TechBase : Team2TechBase, playerId);
    }

    // The mission's file asked of the newcomer alone, START waiting for its answer (then it's told to load it alone,
    // FilesAnswered); without a mission, the points.
    if (!MissionFile.empty() && seat.has_value())
    {
        seat->get().Files = MCFileStatus::Waiting;
        Inquiry.Mission = MissionFile;
        Inquiry.Newcomers.insert(playerId);
        Inquiry.AskedAt = MCPort::Milliseconds();
        MultiPlayer()->SendFileInquiry(MissionFile, playerId);
    }
    else
    {
        SendPointsTo(playerId);
    }

    // Every player's rules and the match's options, as at any opening (every build takes them again).
    MultiPlayer()->SendPlayerRules();
    MultiPlayer()->SendMatchOptions();
    CheckGoodToGo();
    return true;
}

auto MCRoomModel::LayOutUnassigned(uint32_t skipId) -> void
{
    NumUnassigned = 0;

    // Port-only (Redux HD): over every seat, the empty ones skipped. The 1998 room counted a player placed on a team over
    // as many seats as there were players, which a player's leaving (port-only: the room goes on) left a hole in: the
    // last seat's player went uncounted, and START lit with that player on no team.
    for (size_t index = 0; index < Seats.size(); ++index)
    {
        const uint32_t id = Seats[index].Id;

        if (id == NoPlayer || id == skipId)
        {
            continue;
        }

        if (FindSlot(Team1Players, id) >= 0 || FindSlot(Team2Players, id) >= 0)
        {
            continue;
        }

        ToView([index, row = NumUnassigned](MCRoomView& view) { view.NameToRow(index, row); });
        NumUnassigned++;
    }
}

auto MCRoomModel::AssignPlayer(uint32_t playerId, int8_t team, int8_t slot, bool remote) -> void
{
    // Port-only (Redux HD): a guest seats a newcomer itself, on its room's tick (WatchRoom), which the host's move of it
    // can beat: the move seats it now, or waits for its seat while the session hasn't numbered it yet. Dropped, the
    // newcomer stayed on no team in this guest's room, and in its match.
    if (!remote && playerId != NoPlayer && !SeatIndexOf(playerId).has_value() && GuestSeatsNewcomers())
    {
        const MCOptionalRef<MCSessionManager> manager = Manager();
        const std::shared_ptr<MCFidpPlayer> player = manager.has_value() ? manager->get().GetPlayer(playerId) : nullptr;

        if (player == nullptr || !player->HasPlayerNumber)
        {
            if (HeldMoves.size() < MaxPlayers || HeldMoves.contains(playerId))
            {
                HeldMoves.insert_or_assign(playerId, std::pair{team, slot});
            }

            return;
        }

        SeatNewcomer(playerId);
    }

    const std::optional<size_t> seat = SeatIndexOf(playerId);
    const bool onTeam = team == Team1 || team == Team2;

    // Issue #25: the host's join-team message names the player and slot; a player the room doesn't list, or a slot
    // past the team's, is ignored (the original moved a null name and wrote past the team).
    if ((onTeam && (slot < 0 || static_cast<size_t>(slot) >= TeamSlots)) ||
        (!seat.has_value() && (onTeam || (team == NoTeam && !remote))))
    {
        return;
    }

    if (team == NoTeam)
    {
        if (remote)
        {
            // Filling the room: the player starts unassigned.
            NumUnassigned++;
            CheckGoodToGo();
            return;
        }

        int32_t index = FindSlot(Team1Players, playerId);
        uint32_t groupID = MultiPlayer()->InnerSphereGroupID;
        std::span<uint32_t> players = Team1Players;

        if (index < 0)
        {
            index = FindSlot(Team2Players, playerId);
            groupID = MultiPlayer()->ClanGroupID;
            players = Team2Players;
        }

        if (index >= 0)
        {
            ToView([&seat, row = NumUnassigned](MCRoomView& view) { view.NameToRow(*seat, row); });
            players[static_cast<size_t>(index)] = NoPlayer;
            MultiPlayer()->SessionManager->RemovePlayerFromGroup(groupID, playerId);
            NumUnassigned++;
        }
        else
        {
            LayOutUnassigned(NoPlayer);
        }

        GlobalLog()->PlayerLights->SetPlayerStatus(playerId, LightIdle);
    }
    else if (onTeam)
    {
        std::array<uint32_t, TeamSlots>& teamPlayers = team == Team1 ? Team1Players : Team2Players;
        const auto slotIndex = static_cast<size_t>(slot);

        if (teamPlayers[slotIndex] != NoPlayer)
        {
            AssignPlayer(teamPlayers[slotIndex], NoTeam, 0, false);
        }

        if (const int32_t index = FindSlot(Team1Players, playerId); index >= 0)
        {
            Team1Players[static_cast<size_t>(index)] = NoPlayer;
            MultiPlayer()->SessionManager->RemovePlayerFromGroup(MultiPlayer()->InnerSphereGroupID, playerId);
        }
        else if (const int32_t team2Index = FindSlot(Team2Players, playerId); team2Index >= 0)
        {
            Team2Players[static_cast<size_t>(team2Index)] = NoPlayer;
            MultiPlayer()->SessionManager->RemovePlayerFromGroup(MultiPlayer()->ClanGroupID, playerId);
        }
        else
        {
            LayOutUnassigned(playerId);
        }

        teamPlayers[slotIndex] = playerId;
        const uint32_t groupID = team == Team1 ? MultiPlayer()->InnerSphereGroupID : MultiPlayer()->ClanGroupID;
        MultiPlayer()->SessionManager->AddPlayerToGroup(groupID, playerId);

        if (MultiPlayer()->SessionManager->MyPlayer()->Id == playerId)
        {
            MultiPlayer()->HomeTeam = team == Team1 ? 0 : 1;
            MultiPlayer()->HomeTeamGroupID = groupID;
            MultiPlayer()->EnemyTeamGroupID =
                team == Team1 ? MultiPlayer()->ClanGroupID : MultiPlayer()->InnerSphereGroupID;
        }

        ToView([&seat, team, slot](MCRoomView& view) { view.NameToTeam(*seat, team, slot); });
        GlobalLog()->PlayerLights->SetPlayerStatus(playerId, LightOnTeam);

        if (remote)
        {
            CheckGoodToGo();
            return;
        }
    }
    else if (remote)
    {
        CheckGoodToGo();
        return;
    }

    if (MultiPlayer()->IsHost != 0)
    {
        MCMPJoinTeamMessage message{};
        message.Header = GuaranteedHeader(MCMPMessageType::JoinTeam);
        message.PlayerID = playerId;
        message.Team = team;
        message.Slot = slot;
        MultiPlayer()->SessionManager->SendMessageToGroup(0, LinkupBytes(message));
    }

    CheckGoodToGo();
}

auto MCRoomModel::RemovePlayer(uint32_t playerId) -> void
{
    const std::optional<size_t> seat = playerId != NoPlayer ? SeatIndexOf(playerId) : std::nullopt;

    if (!seat.has_value())
    {
        return;
    }

    // Each game takes it off its own room (its own place-keeping times it out), so nothing is sent.
    if (const int32_t slot = FindSlot(Team1Players, playerId); slot >= 0)
    {
        Team1Players[static_cast<size_t>(slot)] = NoPlayer;
        MultiPlayer()->SessionManager->RemovePlayerFromGroup(MultiPlayer()->InnerSphereGroupID, playerId);
    }
    else if (const int32_t team2Slot = FindSlot(Team2Players, playerId); team2Slot >= 0)
    {
        Team2Players[static_cast<size_t>(team2Slot)] = NoPlayer;
        MultiPlayer()->SessionManager->RemovePlayerFromGroup(MultiPlayer()->ClanGroupID, playerId);
    }

    ShowSeat(*seat, false);
    Seat(*seat, NoPlayer);
    NumPlayers = std::max(NumPlayers - 1, 0);
    LayOutUnassigned(NoPlayer);
    ShownReady.erase(playerId);
    SeenSince.erase(playerId);
    PingedSince.erase(playerId);
    Inquiry.Newcomers.erase(playerId);
    SeatingGuests.erase(playerId);
    CheckGoodToGo();

    // The mission's file asked of it: the answers go on without it (it may have been the last one waited for).
    if (const MCFileStatus asked = std::exchange(Seats.at(*seat).Files, MCFileStatus::NotAsked);
        asked == MCFileStatus::Waiting)
    {
        FilesAnswered();
    }
}

auto MCRoomModel::PlayerBack(uint32_t keptId, uint32_t backId) -> void
{
    const std::optional<size_t> seat = keptId != NoPlayer ? SeatIndexOf(keptId) : std::nullopt;

    if (!seat.has_value())
    {
        return;
    }

    const std::string name = Seats.at(*seat).Name;

    for (const int8_t team : {Team1, Team2})
    {
        if (const int32_t slot = FindSlot(team == Team1 ? Team1Players : Team2Players, keptId); slot >= 0)
        {
            BackInSlots.at(static_cast<size_t>(team - Team1)).at(static_cast<size_t>(slot)) = backId;
            SDL_Log("Session screen: %s is back as player %u; team %d's slot %d kept for it", name.c_str(), backId,
                    team, slot);
        }
    }

    RemovePlayer(keptId);
}

auto MCRoomModel::PlaceBackInSlots() -> void
{
    for (const int8_t team : {Team1, Team2})
    {
        const std::array<uint32_t, TeamSlots>& players = team == Team1 ? Team1Players : Team2Players;
        std::array<uint32_t, TeamSlots>& kept = BackInSlots.at(static_cast<size_t>(team - Team1));

        for (size_t slot = 0; slot < TeamSlots; ++slot)
        {
            const uint32_t back = std::exchange(kept[slot], NoPlayer);

            // A slot filled meanwhile is kept no more; one whose player isn't seated yet waits for it.
            if (back == NoPlayer || players[slot] != NoPlayer)
            {
                continue;
            }

            if (!SeatIndexOf(back).has_value() || FindSlot(Team1Players, back) >= 0 ||
                FindSlot(Team2Players, back) >= 0)
            {
                kept[slot] = back;
                continue;
            }

            SDL_Log("Session screen: player %u back in team %d's slot %zu", back, team, slot);
            AssignPlayer(back, team, static_cast<int8_t>(slot), false);
        }
    }
}

auto MCRoomModel::TakeOverRoom() -> void
{
    // Port-only (Redux HD): the host's choices were what the room played, as far as every game in it plays them; this
    // game's own (its command line's) are no longer the room's, and what the room played is this host's own now, the
    // rows another map leaves out starting at it (the room's map gave its starting values already, its host's taking
    // them, and loads again below). Taken at once: the next frame's tend sends the match options of a game that hosts
    // (MCMultiPlayer::UpdateMatchOptions), which would send this game's own as the room's before the look below.
    if (const std::shared_ptr<MCMultiPlayer> game = MultiPlayer(); game != nullptr)
    {
        game->MatchOptions = game->Played;
        game->OwnOptions = game->Played;
        game->MapOptionsFrom = game->RoomMap.Packet;
    }

    // Shown again on the room's next look (WatchRoom), once the host's leave is through.
    TakingOver = true;
}

auto MCRoomModel::SetPointsOf(int8_t team, int32_t resourcePoints) -> void
{
    (team == Team1 ? Team1Points : Team2Points) = resourcePoints;
    // As the 1998 room's box took the number: cut to its seven characters.
    PointsText[static_cast<size_t>(team - 1)] = std::format("{}", resourcePoints).substr(0, PointsBoxChars);
    ToView([team](MCRoomView& view) { view.ShowPoints(team); });
}

auto MCRoomModel::SetTeam1RP(int32_t resourcePoints) -> void
{
    SetPointsOf(Team1, resourcePoints);
}

auto MCRoomModel::SetTeam2RP(int32_t resourcePoints) -> void
{
    SetPointsOf(Team2, resourcePoints);
}

auto MCRoomModel::TakePoints(int32_t resourcePoints, int32_t team) -> void
{
    if (team == Team1)
    {
        SetTeam1RP(resourcePoints);
    }

    if (team == Team2)
    {
        SetTeam2RP(resourcePoints);
    }

    ToView([](MCRoomView& view) { view.DrawNow(); });
}

auto MCRoomModel::SetMap(std::string_view fileName) -> void
{
    // The view's picture of it (none: the map's box cleared, as the original wiped it in the background picture).
    MapFile = fileName;
    ToView([](MCRoomView& view) { view.ShowMap(); });
}

auto MCRoomModel::SetMissionName(std::string_view name) -> void
{
    MissionName = name;
}

auto MCRoomModel::SetMapName(std::string_view name) -> void
{
    MapName = name;
}

auto MCRoomModel::SomeoneCheckedIn() -> void
{
    bool allIn = true;

    for (size_t index = 0; index < Seats.size(); ++index)
    {
        const uint32_t id = Seats[index].Id;

        if (id == NoPlayer)
        {
            continue;
        }

        // Original behaviour: the check-in flags are read by name slot, not by player number.
        if (MultiPlayer()->PlayerSessionCheckIn[index] == 0)
        {
            allIn = false;
        }
        else
        {
            GlobalLog()->PlayerLights->SetPlayerStatus(id, LightIdle);
        }
    }

    if (allIn)
    {
        ToView([](MCRoomView& view) { view.ShowMissionText(DescriptionFont, {}); });
        CheckingIn = false;

        if (MultiPlayer()->IsHost != 0)
        {
            ControlsOn();
        }
    }
}

auto MCRoomModel::FileReport(uint32_t playerId, MCFileCheck check, std::string_view file) -> void
{
    using Status = MCFileStatus;

    // Nothing to do unless an inquiry is out.
    if (std::ranges::all_of(Seats, [](const MCSeat& seat) { return seat.Files == Status::NotAsked; }))
    {
        return;
    }

    // Port-only (Redux HD): an answer about another map, asked before this one (the map changed while it was on its
    // way), answers nothing now: judged against this map's data, it read as differing.
    if (!file.empty() && file != Inquiry.Mission)
    {
        SDL_Log("Session screen: player %u's answer about %.*s goes unheeded: the room asks about %s now", playerId,
                static_cast<int>(file.size()), file.data(), Inquiry.Mission.c_str());
        return;
    }

    if (const MCOptionalRef<MCSeat> reporter = SeatOf(playerId); reporter.has_value())
    {
        constexpr auto statusOf = [](MCFileCheck said)
        {
            switch (said)
            {
                case MCFileCheck::Same:
                    return Status::Present;
                case MCFileCheck::Differs:
                    return Status::Differs;
                case MCFileCheck::Unchecked:
                    return Status::Unchecked;
                case MCFileCheck::Missing:
                    break;
            }

            return Status::Missing;
        };

        reporter->get().Files = statusOf(check);
    }

    FilesAnswered();
}

auto MCRoomModel::FilesAnswered() -> void
{
    using Status = MCFileStatus;

    // Port: the names of the players whose file is so.
    const auto named = [this](Status status)
    {
        return MCNamedPlayers(
            Seats, [status](const MCSeat& seat) { return seat.Files == status; },
            [](const MCSeat& seat) -> const std::string& { return seat.Name; });
    };

    bool allHave = true;

    for (const MCSeat& seat : Seats)
    {
        if (seat.Files == Status::Waiting)
        {
            return;
        }

        if (seat.Files == Status::Missing || seat.Files == Status::Differs)
        {
            allHave = false;
        }
    }

    if (allHave)
    {
        // Port: a player whose build can't check its game data (an older one) plays, as before; the host is told whose,
        // and its OK goes on to the load. Port-only (hotfix 0.8.1): each player once in the room, not at every map.
        const auto untold = [this](const MCSeat& seat)
        { return seat.Files == Status::Unchecked && !ToldUnchecked.contains(seat.Id); };
        std::string unchecked;

        for (const bool reduxHd : {false, true})
        {
            const auto these = [&untold, reduxHd](const MCSeat& seat)
            { return untold(seat) && PlaysReduxHd(seat.Id) == reduxHd; };
            const auto count = std::ranges::count_if(Seats, these);

            if (count == 0)
            {
                continue;
            }

            const std::string names =
                MCNamedInSentence(Seats, these, [](const MCSeat& seat) -> const std::string& { return seat.Name; });
            unchecked += (unchecked.empty() ? "" : "\n") +
                         std::format(UncheckedFormat, names, count == 1 ? OnePlaying : ManyPlaying,
                                     reduxHd ? OlderPlayed : ReduxPlayed, reduxHd ? OlderMeans : ReduxMeans);
        }

        if (!unchecked.empty())
        {
            for (const MCSeat& seat : Seats)
            {
                if (untold(seat))
                {
                    ToldUnchecked.insert(seat.Id);
                }
            }

            ShowDialog(unchecked, nullptr, "bh_okay.tga", "bg_okay.tga", MPLoadWorked);
            CheckGoodToGo();
            return;
        }

        // Port-only (Redux HD): newcomers asked alone (GiveNewcomerTheRoom) are told alone to load it, the points after;
        // nobody else's room loads it again.
        if (!Inquiry.Newcomers.empty())
        {
            for (const uint32_t newcomer : std::exchange(Inquiry.Newcomers, {}))
            {
                SendFileName(GuaranteedHeader(MCMPMessageType::LoadMission), MissionFile, newcomer);
                SendPointsTo(newcomer);
            }

            for (MCSeat& seat : Seats)
            {
                seat.Files = Status::NotAsked;
            }

            CheckGoodToGo();
            return;
        }

        // Everyone has it: the waiting dialog closes itself (at once when none was said: the host alone).
        MCMenuDialog& dialog = *GlobalLog()->Message;
        dialog.CloseIn(dialog.IsShowing() ? FilesCheckedCloseMs : 0);
        dialog.Ok.Exec = nullptr;
        CheckGoodToGo();
        return;
    }

    // Name the players missing the file (the original's text, the names run together). Port: and, on a line of their
    // own, those whose game data differ from this game's.
    std::string text;
    const std::string differing = named(Status::Differs);

    for (MCSeat& seat : Seats)
    {
        if (seat.Files == Status::Missing)
        {
            text += text.empty() ? LoadGameString(0xab, 0xfe) + seat.Name : seat.Name;
        }

        seat.Files = Status::NotAsked;
    }

    if (!differing.empty())
    {
        text += (text.empty() ? "" : "\n") + std::format(DiffersText, differing);

        if (!MCReleaseData::Whole())
        {
            std::string lacking;

            for (const std::string& file : MCReleaseData::Lacking())
            {
                if (!lacking.empty())
                {
                    lacking += LackingSeparator;
                }

                lacking += file;
            }

            text += "\n" + std::format(LackingText, lacking);
        }
    }

    Inquiry = {};
    ShowDialog(text, MPCancel, "bh_okay.tga", "bg_okay.tga", nullptr);
}

auto MCRoomModel::LoadMission(std::string_view fileName) -> void
{
    MCPacketFile packetFile;
    MCFitIniFile iniFile;
    MCFile textFile;
    const std::string path =
        MultiPlayer()->IsHost == 0 ? GamePath(fileName, "", "") : GamePath(SavePath, fileName, ".mpk");

    // Reads st name (as the original's 0xfe-character buffer took it).
    auto readText = [&iniFile](std::string_view name, std::string& text) -> int32_t
    {
        MCFitResult<std::string> value = iniFile.Read<std::string>(name);

        if (!value.has_value())
        {
            return std::to_underlying(value.error());
        }

        if (value->size() >= 0xfe)
        {
            return BUFFER_TOO_SMALL;
        }

        text = std::move(*value);
        return 0;
    };

    std::string text;
    uint32_t value = 0;
    // Port-only (Redux HD): no map, no needs or settings, until this one's are read.
    MultiPlayer()->RoomNeeds = {};
    MultiPlayer()->RoomMap = {};
    // Port-only (Redux HD; the workspace's SPEC-editor.md, "The mission's settings"): what the map says of itself beyond
    // 1998's room (network/MCMapSettings.h), read by every game as it loads the map, a guest's too.
    MCRoomMap map{.Packet = MissionStem(fileName)};
    int32_t result = packetFile.Open(path);
    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't open .MPK file ");

    if (result == 0)
    {
        result = packetFile.SeekPacket(0);
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't find packet 0 in .MPK file ");

    if (result == 0)
    {
        result = iniFile.Open(packetFile, packetFile.GetPacketSize());
        Assert(result == 0, static_cast<uint32_t>(result), " Couldn't open packet 0 in .MPK file ");

        if (result == 0)
        {
            result = iniFile.SeekBlock("Multiplayer");
        }
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't find Multiplayer block in file ");

    if (result == 0)
    {
        result = readText("LongMissionName", text);
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't read mission name in Multiplayer file ");

    if (result == 0)
    {
        SetMissionName(text);
        result = readText("LongMapName", text);
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't read map name in Multiplayer file ");

    if (result == 0)
    {
        SetMapName(text);
        result = readText("MapFileName", text);
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't read map file name in Multiplayer file ");

    if (result == 0)
    {
        SetMap(text);

        // Port-only (SPEC-memory.md's "From the briefing": a match's map at the room's pick): its mission's art held from
        // now, behind the room, as a campaign's from its briefing; START's mech bay keeps it, another map lets go of it.
        // Port-only (Redux HD): its mission's own time of day, weather and time limit read (the data check has made every
        // game's the same): MATCH OPTIONS' MISSION'S names them.
        if (const MCFitResult<std::string> mission = iniFile.Read<std::string>(MCMissionNameKey); mission.has_value())
        {
            StartMissionHold(*mission);
            map.Own = MCReadMissionSettings(*mission);
        }

        // OB-195 (fixed): the original set the room's time limit only from a file that has one, so a map with none
        // (Arena, Capture Base, Many Bases, Swamp Rat and others) went on showing the last map's. Port-only (Redux HD):
        // the limit shown is the one the battle plays, its mission's own (MCScenario::LoadObjectives' TimeLeft); the room
        // packet's MissionTime only where this game can't read the mission. Three fan maps' packets have none where
        // their missions have 20 minutes (GSKothDM, FRONTIER, dejavu), which their scripts end the match at.
        MissionTime.clear();

        if (map.Own.has_value())
        {
            MissionTime = MCTimeLimitText(map.Own->Seconds);
        }
        else if (iniFile.ReadIdULong(MCMissionTimeKey, value) == 0)
        {
            MissionTime = MCTimeLimitText(value);
        }

        // Port-only (Redux HD): what the map needs of every game in the room (MCMatchNeedsOf), on a guest too: the
        // host's door and start check it, and a guest that takes the room over has it. With what its mission's own
        // weather and time of day need (MCNeedsOf: rain or snow, night), which a packet needn't say.
        MultiPlayer()->RoomNeeds = MCMatchNeedsOf(iniFile.Read<std::string>(MCMatchNeedsKey).value_or(""));
        MultiPlayer()->RoomNeeds.Features |= map.Own.has_value() ? MCNeedsOf(*map.Own) : 0;

        if (MultiPlayer()->RoomNeeds != MCMatchNeeds{})
        {
            SDL_Log("Room: %.*s needs features 0x%x%s", static_cast<int>(fileName.size()), fileName.data(),
                    MultiPlayer()->RoomNeeds.Features,
                    MultiPlayer()->RoomNeeds.Playable() ? "" : " and some this game doesn't know");
        }

        result = iniFile.SeekBlock("ResourcePoints");
    }

    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't find ResourcePoints block in MPK file ");

    if (result == 0)
    {
        const bool team1Missing = iniFile.ReadIdULong("Team1Points", value) != 0;

        if (!team1Missing)
        {
            SetTeam1RP(static_cast<int32_t>(value));
        }

        const bool team2Missing = iniFile.ReadIdULong("Team2Points", value) != 0;

        if (!team2Missing)
        {
            SetTeam2RP(static_cast<int32_t>(value));
        }

        if (team1Missing || team2Missing)
        {
            // An older file: one figure for both teams.
            if (iniFile.ReadIdULong("numPoints", value) != 0)
            {
                value = 0;
            }

            if (team1Missing)
            {
                SetTeam1RP(static_cast<int32_t>(value));
            }

            if (team2Missing)
            {
                SetTeam2RP(static_cast<int32_t>(value));
            }
        }

        // Port-only (Redux HD, the fan maps): a fan map whose file's points are a slip (a team with none to buy with)
        // starts with the fan maps' table's; its file stays as its author made it.
        if (const MCOptionalRef<const MCFanMaps::MCFanMap> fan = MCFanMaps::Find(fileName);
            fan.has_value() && fan->get().Points.has_value())
        {
            SetTeam1RP((*fan->get().Points)[0]);
            SetTeam2RP((*fan->get().Points)[1]);
        }
    }

    if (MultiPlayer()->IsHost != 0)
    {
        LockControls(iniFile.SeekBlock("Lock") == 0);
    }

    // Port-only (Redux HD): its starting values for the match options; the host's take them when it is another map than
    // the one they last took (a room shown again, a rematch's, keeps the host's changes), and the tick sends the guests
    // what the match plays of them (MCMultiPlayer::UpdateMatchOptions).
    if (result == 0)
    {
        map.Options = MCReadMapOptions(iniFile, map.Packet);
        MultiPlayer()->RoomMap = std::move(map);
        MultiPlayer()->TakeMapOptions();
    }

    iniFile.Close();

    // Packet 1: the mission description.
    result = packetFile.SeekPacket(1);
    Assert(result == 0, static_cast<uint32_t>(result), " Couldn't find packet 1 in .MPK file ");

    if (result == 0)
    {
        result = textFile.Open(packetFile, packetFile.GetPacketSize());
        Assert(result == 0, static_cast<uint32_t>(result), " Couldn't open packet 1 in .MPK file ");

        if (result == 0)
        {
            Description.clear();

            while (!textFile.Eof())
            {
                Description.push_back(textFile.ReadLine(0xfe));
            }

            // Port-only (Redux HD): a fan map's description with the fan maps' table's fixes, and any map's without a
            // first line that only repeats its name, which the room shows above it.
            MCFanMaps::FixDescription(fileName, Description);
            MCDropNameLine(Description, MCMissionNames::Map(MissionStem(fileName), MissionName), MissionName);

            ToView([this](MCRoomView& view) { view.ShowMissionText(DescriptionFont, Description); });
            Assert(textFile.Eof(), 0, "Error reading MP mission description");

            if (MultiPlayer()->IsHost != 0)
            {
                // Ask everyone whether they have the file, and wait for the answers.
                MissionFile = path;
                LoadedMission = fileName;
                // Port-only (Redux HD): this inquiry, of everyone, retires any before it (a newcomer's alone among
                // them, whose answer would have sent the load to the newcomer alone, the check's wait never closing).
                Inquiry = MCInquiry{.Mission = MissionFile};
                MultiPlayer()->SendFileInquiry(MissionFile.data());
                // The server has it already.
                const uint32_t serverId = MultiPlayer()->SessionManager->ServerID;

                for (MCSeat& seat : Seats)
                {
                    if (seat.Id != NoPlayer)
                    {
                        seat.Files = MCFileStatus::Waiting;
                    }

                    if (seat.Id == serverId)
                    {
                        seat.Files = MCFileStatus::Present;
                    }
                }

                // Port-only (the personal build): with no ready room the host may be alone in the room, and then nobody
                // answers: the check is done at once. Port-only (Redux HD): nothing said then ("Checking for game file
                // on all machines..." with no other machine), the load going on at once as the closed wait's would.
                const bool others = std::ranges::any_of(Seats, [serverId](const MCSeat& seat)
                                                        { return seat.Id != NoPlayer && seat.Id != serverId; });

                if (others)
                {
                    ShowDialog(LoadGameString(0xac, 0xfe), MPCancel, "bh_cancl.tga", "bg_cancl.tga", MPLoadWorked);
                }
                else
                {
                    GlobalLog()->Message->Callback = MPLoadWorked;
                }

                FilesAnswered();
            }
            else
            {
                // Port-only (Redux HD): a guest keeps the mission's name as its host loads it (the path's file name,
                // without the extension), for its game to load it as the room's host should the room roll over to it.
                LoadedMission = MissionStem(fileName);
            }

            return;
        }
    }

    // The file couldn't be read.
    SetMissionName({});
    SetMapName({});
    SetMap({});
    MissionTime.clear();
    SetTeam1RP(0);
    SetTeam2RP(0);
    Description.clear();
    // Port-only (Redux HD): no map's needs (read before the file failed), and MISSION'S names no mission's own.
    MultiPlayer()->RoomNeeds = {};
    MultiPlayer()->RoomMap = {};

    // Port-only (Redux HD): a guest holds no mission it couldn't read (its room shows none; a room rolled over to it
    // loads none), not the one its host named before.
    if (MultiPlayer()->IsHost == 0)
    {
        LoadedMission.clear();
    }

    ToView([](MCRoomView& view) { view.ShowMissionText(DescriptionFont, {}); });
    ShowDialog(MCFormatPrintf(LoadGameString(0xad, 0xfe).c_str(), std::string(fileName).c_str()), MPCancel,
               "bh_okay.tga", "bg_okay.tga", nullptr);
}

auto MCRoomModel::CancelMission() -> void
{
    SetMissionName({});
    SetMapName({});
    SetMap({});
    MissionFile.clear();
    LoadedMission.clear();
    Locked = false;
    MissionTime.clear();
    SetTeam1RP(0);
    SetTeam2RP(0);
    Description.clear();
    ToView([](MCRoomView& view) { view.ShowMissionText(DescriptionFont, {}); });

    for (MCSeat& seat : Seats)
    {
        seat.Files = MCFileStatus::NotAsked;
    }

    // Port-only (Redux HD): no inquiry stays out for a map called off, and it needs and says nothing.
    Inquiry = {};

    if (const std::shared_ptr<MCMultiPlayer> game = MultiPlayer(); game != nullptr)
    {
        game->RoomNeeds = {};
        game->RoomMap = {};
    }
}

auto MCRoomModel::PublishMatchState() -> void
{
    MPMatchState& match = MultiPlayer()->Match;
    match.Team1Players = Team1Players;
    match.Team2Players = Team2Players;
    match.Team1TechBase = Team1TechBase;
    match.Team2TechBase = Team2TechBase;
    // As the mech bay read the typed points before: the boxes' text.
    ToView([](MCRoomView& view) { view.TakeTypedPoints(); });
    match.Team1Points = std::atoi(PointsText[0].c_str());
    match.Team2Points = std::atoi(PointsText[1].c_str());
    // Port-only (Redux HD): the room the match is played from, which its end goes back to (network/MCRoomEnd.h); an
    // internet game's room on MCO shown in game there (network/MCMcoSeats.h).
    MCRoomEnd::MatchStarts();
    MCMcoSeats::MatchStarts();
}

auto MCRoomModel::CheckGoodToGo() -> void
{
    // Port-only (the personal build): a guest away updating (network/MCLobbyUpdate.h) isn't counted: START needs a player
    // there on each team, and a guest away unpicked doesn't hold it.
    const auto there = [](uint32_t id) { return id != NoPlayer && !MCLobbyUpdate::Away(id); };
    const auto filled = [&](const auto& players) { return std::ranges::any_of(players, there); };
    const std::optional<std::vector<uint32_t>> homeTeam = MultiPlayer()->PlayersOnHomeTeam();
    const std::optional<std::vector<uint32_t>> enemyTeam = MultiPlayer()->PlayersOnEnemyTeam();
    // Port-only (Redux HD): every seated player still in the session is on a team, read from the seats themselves (the
    // 1998 room compared its running count of the players on no team, which a player's leaving could leave short: a
    // player on no team started with no drop slots of its own, and its game crashed).
    const MCOptionalRef<MCSessionManager> manager = Manager();
    const bool everyonePlaced =
        std::ranges::all_of(Seats,
                            [&](const MCSeat& seat)
                            {
                                return seat.Id == NoPlayer || !manager.has_value() ||
                                       manager->get().GetPlayer(seat.Id) == nullptr || MCLobbyUpdate::Away(seat.Id) ||
                                       FindSlot(Team1Players, seat.Id) >= 0 || FindSlot(Team2Players, seat.Id) >= 0;
                            });

    // Port-only (Redux HD): and every game in the room has what the map needs (MCMultiPlayer::RoomNeeds).
    MapHeld = MapHeldLine();
    // Port-only (Redux HD; the workspace's SPEC-coop.md): a co-op room's players are one side, Team 1, against the
    // mission's own forces: nobody on Team 2.
    const bool coop = (MultiPlayer()->RoomNeeds.Features & MCMatchFeature::Coop) != 0;
    const bool sides =
        coop ? !filled(Team2Players) : enemyTeam.has_value() && filled(*enemyTeam) && filled(Team2Players);
    const bool goodToGo = everyonePlaced && !MissionFile.empty() && homeTeam.has_value() && filled(*homeTeam) &&
                          sides && filled(Team1Players) && AllShown() && !AskingFiles() && MapHeld.empty();

    // Port-only: while a guest away updating has its place kept, its line is in the update's line's place, and START
    // asks before it starts without it.
    StartWaits = MCLobbyUpdate::StartWaitsText();
    CanStart = goodToGo;
    ToView([](MCRoomView& view) { view.ShowStart(); });
}

auto MCRoomModel::MapHeldLine() const -> std::string
{
    const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

    if (game == nullptr || game->SessionManager == nullptr || !HasMission())
    {
        return {};
    }

    const MCMatchNeeds& needs = game->RoomNeeds;

    if (!needs.Playable())
    {
        return std::string(UpdateForMapLine);
    }

    const std::vector<uint32_t> lacking =
        needs.Features != 0 ? game->PlayersLacking(needs.Features) : std::vector<uint32_t>();

    if (!Hosting() || lacking.empty())
    {
        return {};
    }

    MCSessionManager& manager = *game->SessionManager;
    const std::string names = MCNamedInSentence(
        lacking, [](uint32_t) { return true; },
        [&manager](uint32_t id)
        {
            const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(id);
            return player != nullptr ? player->Name : std::string();
        });
    // What players see of the features they lack, in the line's small letters.
    uint32_t missing = 0;

    for (const uint32_t id : lacking)
    {
        missing |= needs.Features & ~game->FeaturesOf(id);
    }

    std::string shown = MCFeaturesShown(missing);
    std::ranges::transform(shown, shown.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::format(UpgradeForMapFormat, names, shown);
}

auto MCRoomModel::SetTeamTechBase(int8_t team, int8_t techBase) -> void
{
    if (techBase != InnerSphere && techBase != Clan)
    {
        return;
    }

    if (team == Team1)
    {
        Team1TechBase = techBase;
    }
    else if (team == Team2)
    {
        Team2TechBase = techBase;
    }
    else
    {
        return;
    }

    // The chosen toggle on, the other off.
    ToView([](MCRoomView& view) { view.ShowTechBases(); });
}

auto MCRoomModel::PickTechBase(int8_t team, int8_t techBase) -> void
{
    SetTeamTechBase(team, techBase);

    if (MultiPlayer()->IsHost != 0)
    {
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::TechbaseChange), team, techBase);
    }
}

auto MCRoomModel::Begin() -> void
{
    StartMission();
}

auto MCRoomModel::ControlsOn() -> void
{
    HostControls = true;
    ForcesLive = true;
    ToView([](MCRoomView& view) { view.ShowControls(); });
}

auto MCRoomModel::ControlsOff() -> void
{
    HostControls = false;
    ForcesLive = false;
    ToView([](MCRoomView& view) { view.ShowControls(); });
}

auto MCRoomModel::LockControls(bool lock) -> void
{
    ForcesLive = !lock;
    ToView([](MCRoomView& view) { view.ShowControls(); });
    Locked = lock;

    if (lock)
    {
        // A locked mission: fixed points and tech bases (team 1 Inner Sphere, team 2 Clan).
        SetTeamTechBase(Team1, InnerSphere);
        SetTeamTechBase(Team2, Clan);
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::TechbaseChange), Team1, InnerSphere);
        SendTwoLongs(GuaranteedHeader(MCMPMessageType::TechbaseChange), Team2, Clan);
    }
}
