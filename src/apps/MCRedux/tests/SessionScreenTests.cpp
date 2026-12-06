#include "stdafx.h"
#include "MCPort.h"
#include "MCTest.h"
#include "ScreenInput.h"
#include "MCScratchFolder.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "logistics/MCFanMaps.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCChooseMapWindow.h"
#include "MCMenusPictures.h"
#include "gui/MCScreenFlow.h"
#include "gui/MCScreenChange.h"
#include "logistics/MCGamesScreen.h"
#include "TestGame.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiStartup.h"
#include "gui/MCGuiSystem.h"
#include "lib/MCFile.h"
#include "lib/MCFirstUse.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCMatchOptionRows.h"
#include "logistics/MCMatchOptionsWindow.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCQuestionWindow.h"
#include "logistics/MCRoomScreen.h"
#include "logistics/MCUpdateScreen.h"
#include "main/MCWeaponBans.h"
#include "logistics/MCChatView.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCMenuDialog.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCGameStrings.h"
#include "main/MCLogistics.h"
#include "network/MCGameDataHash.h"
#include "network/MCMPGameConfiguration.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "network/MCMcoSeats.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRemove.h"
#include "network/MCRoomEnd.h"
#include "platform/MCDirectPlay.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "sprite/MCSceneLights.h"
#include "sprite/MCWeather.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlSystem.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/ElementScroll.h>
#include <RmlUi/Core/ElementText.h>
#include <RmlUi/Core/ElementUtilities.h>
#include <RmlUi/Core/StringUtilities.h>

#include <functional>

using namespace MCScreenInput;
using MCTestGuest::Guest;
using MCTestGuest::Host;
using MCTestGuest::Settle;
using MCTestGuest::SettleUntil;

namespace
{
    /// <summary>1998's NA maps (each one's description says NoArtilleryLine), each with its plain map.</summary>
    struct MCNoArtilleryMap
    {
        std::string_view Plain;
        std::string_view NoArtillery;
    };

    constexpr auto NoArtilleryMaps = std::to_array<MCNoArtilleryMap>({{"BRCHLINE", "BRCLINNA"},
                                                                      {"CPTRBASE", "CPTBASNA"},
                                                                      {"FORT", "FORTNA"},
                                                                      {"INDYSTRK", "INDSTKNA"},
                                                                      {"MANYBASE", "MNYBSENA"},
                                                                      {"POWRSURG", "PWRSRGNA"},
                                                                      {"SWAMPRAT", "SWAMPNA"},
                                                                      {"THREE", "THREENA"}});

    /// <summary>Whether <paramref name="maps"/> has room packet <paramref name="file"/>, whatever its capitals.</summary>
    bool HasMap(const std::vector<MCMatchMap>& maps, std::string_view file)
    {
        return std::ranges::any_of(maps,
                                   [file](const MCMatchMap& map) { return MCPort::StrICmp(map.File, file) == 0; });
    }

    /// <summary>The loopback address the game hosts on (not the default port, so a running game is left alone).</summary>
    constexpr std::string_view HostAddress = "127.0.0.1:28877";
    /// <summary>SDL's ticks in a second, as the menus' clock reads them (MCRmlSystem::GetElapsedTime).</summary>
    constexpr double NanosecondsPerSecond = 1e9;
    /// <summary>The MATCH OPTIONS test's, so it can run beside the frames test (--jobs).</summary>
    constexpr std::string_view OptionsHostAddress = "127.0.0.1:28879";
    /// <summary>The game data check's test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view DataHostAddress = "127.0.0.1:28881";
    /// <summary>The newcomers' test's (seated in place, or shown the room with everyone).</summary>
    constexpr std::string_view NewcomersHostAddress = "127.0.0.1:29015";
    /// <summary>The room's chat test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view ChatHostAddress = "127.0.0.1:28884";

    /// <summary>Types <paramref name="text"/> into the text object that has the focus.</summary>
    void Type(std::string_view text)
    {
        for (const char c : text)
        {
            SendKey(static_cast<uint8_t>(c));
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }
}

/// <summary>
/// SPEC-menus.md's "Testing" for stage 4's screens: the room (the host's alone with a guest on no team, then the teams
/// picked, points and tech bases set and a chat; with a map), CHOOSE MAP's window (from the keys too; a LOCKED map's
/// description scrolling, its banners the menus' own) and MATCH OPTIONS' (FORCES, PLAY and WEAPONS), the host's (a
/// guest's are a real guest's: the guest's room test), each drawn on the software path at 640x480, 1280x720 and
/// 1280x1024 (--shots saves them), and laid out and read at every window the players' reports name. CHOOSE MAP lists the game's room packets by name, each with its file, points and time limit,
/// and CHOOSE loads the one picked into the room as 1998's LOAD MAP did.
/// </summary>
TEST_CASE_ISOLATED(
    "game: the room, CHOOSE MAP and MATCH OPTIONS draw their frames, and lay out and read at every players' window")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCMenusPictures::CheckMenusFrames;
    REQUIRE(MCTestGame::StartLogistics());

    // The LAN games from MULTIPLAYER, hosting on the loopback.
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(HostAddress);
    // The chat box has the keys' focus from the room's first frame, its caret blinking by the menus' clock: held still
    // until the room's frames with it are checked, so they're the same however long the checks before them take (its
    // blink put "room teams" either side of a change at a second and a half).
    REQUIRE(MCRmlMenus::Running().has_value());
    MCRmlMenus& menus = MCRmlMenus::Running()->get();
    const double stillAt = static_cast<double>(SDL_GetTicksNS()) / NanosecondsPerSecond;
    menus.SetClock([stillAt] { return stillAt; });
    MCTestGuest::HostOnLan("Bob", "Steel Rain", 6);
    Settle();
    REQUIRE(manager.CurrentSession() != nullptr);
    REQUIRE(manager.DirectPlay != nullptr);
    Guest guest("Ann");
    REQUIRE(guest.Join(*manager.DirectPlay, HostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guest.Id()); }));
    Settle();
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest.Id()));
    const uint32_t hostId = manager.MyPlayer()->Id;
    guest.SendRules(hostId, MCMatchRule::Supported);
    Settle();
    REQUIRE(RoomScreenShown());
    MCRoomScreen& room = *RoomScreen();
    CheckMenusFrames("room host", {0xeb478729, 0x32d13c98, 0xb45d50c8});

    // The teams picked, points and tech bases set, a line each way in the chat.
    room.PressJoin(hostId, MCRoomModel::Team1);
    room.PressJoin(guest.Id(), MCRoomModel::Team2);
    room.TypePoints(MCRoomModel::Team1, "300,000");
    room.TypePoints(MCRoomModel::Team2, "300000");
    room.PickTechBase(MCRoomModel::Team2, MCRoomModel::Clan);
    room.Say("Evening all. Map in a minute.", false);
    // A guest's line as MCLogChat::ProcessChatString writes it: the name in the guest's colour, the text to all.
    const char annColour = static_cast<char>('0' + GlobalLog()->PlayerColors[1]);
    GlobalLog()->Chat->AddLine(std::format("%fc{}Ann: %fc6Clan for me, if nobody minds.", annColour));
    Settle();
    const MCRoomScreen::MCSeen teams = room.Seen();
    CHECK(teams.Team1.front() == "Bob (host)");
    CHECK(teams.Team2.front() == "Ann");
    CHECK_EQ(teams.Points1, std::string("300,000"));
    CHECK_EQ(teams.Tech2, std::string("Clan"));
    CheckMenusFrames("room teams", {0x9f014950, 0xcbfcb09f, 0xf2de2fc1});
    menus.SetClock({});

    // CHOOSE MAP: the room packets by name, the first picked; from the keys, the next.
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    MCChooseMapWindow& choose = *ChooseMapWindow();
    REQUIRE(!choose.Maps().empty());

    // Not 1998's NA maps (MATCH OPTIONS' ARTILLERY OFF and PROBES OFF stand in): each one's plain map listed, the NA
    // one not; URBANA, no NA map, listed.
    for (const MCNoArtilleryMap& map : NoArtilleryMaps)
    {
        const MCTest::Scope scope{std::string(map.NoArtillery)};
        CHECK(HasMap(choose.Maps(), map.Plain));
        CHECK(!HasMap(choose.Maps(), map.NoArtillery));
    }

    CHECK(std::ranges::none_of(choose.Maps(), &MCMatchMap::NoArtillery));
    CHECK(HasMap(choose.Maps(), "URBANA"));
    // A 1998 map its packet names by its file's abbreviation, by the app's name (ui/missions.json), its own kept: the
    // room sends that.
    const auto island = std::ranges::find(choose.Maps(), std::string("CAPTISLD"), &MCMatchMap::File);
    REQUIRE(island != choose.Maps().end());
    CHECK_EQ(island->Name, std::string("Capture Island"));
    CHECK_EQ(island->Written, std::string("CaptIsld"));
    const auto lockedName = std::ranges::find(choose.Maps(), std::string("CPTRLOCK"), &MCMatchMap::File);
    REQUIRE(lockedName != choose.Maps().end());
    CHECK_EQ(lockedName->Name, std::string("Capture Base (Locked)"));
    CHECK_EQ(lockedName->Written, std::string("Capture Base LOCKED"));
    CHECK(std::ranges::is_sorted(choose.Maps(), {},
                                 [](const MCMatchMap& map)
                                 {
                                     std::string name = map.Name;
                                     std::ranges::transform(name, name.begin(), [](unsigned char c)
                                                            { return static_cast<char>(std::tolower(c)); });
                                     return name;
                                 }));
    CHECK_EQ(choose.Picked(), 0);
    CheckMenusFrames("room choose map", {0x9ac317f0, 0xf8e2695e, 0x2be0086b});
    // The keys' focus is on the picked map: Down picks the next.
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    Settle();
    CHECK_EQ(choose.Picked(), 1);
    CheckMenusFrames("room choose map keys", {0x177b8dde, 0xe143f09d, 0xd37c5afb});

    // Capture Base (Locked): its description longer than its place, scrolling with its rail and fade, its banners the
    // menus' own.
    const auto locked = std::ranges::find(choose.Maps(), std::string("CPTRLOCK"), &MCMatchMap::File);
    REQUIRE(locked != choose.Maps().end());
    choose.Pick(static_cast<int>(locked - choose.Maps().begin()));
    Settle();
    CheckMenusFrames("room choose map locked", {0xf587cd74, 0x9aaaeab5, 0x25421309});

    // Capture Base: its points and no time limit, CHOOSE loads it (the guest has the same file).
    const auto capture = std::ranges::find(choose.Maps(), std::string("CPTRBASE"), &MCMatchMap::File);
    REQUIRE(capture != choose.Maps().end());
    CHECK_EQ(capture->Name, std::string("Capture Base"));
    CHECK_EQ(MCChooseMapWindow::FactsOf(*capture), std::string("300,000 RP a team. No time limit."));
    choose.Pick(static_cast<int>(capture - choose.Maps().begin()));
    Settle();
    CheckMenusFrames("room choose map picked", {0x80f85d8f, 0x0bf1d0b7, 0x64caacea});
    guest.AnswerFiles(MCMissionDataHash(GamePath(SavePath, "CPTRBASE", ".mpk")));
    choose.PressChoose();
    REQUIRE(SettleUntil([&] { return guest.MissionsLoaded() == 1; }));
    Settle();
    CHECK(!ChooseMapWindowShown());
    CHECK_EQ(room.Seen().Map, std::string("Capture Base"));
    CHECK(!room.Seen().MapText.empty());
    CheckMenusFrames("room map", {0x03ddf159, 0x8798e46b, 0x60b4c31d});

    // CHANGE opens it again, the room's map picked; ENTER on it (the keys' focus there) chooses it again, as its row's
    // ENTER does in every list.
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    CHECK_EQ(choose.Maps()[static_cast<size_t>(choose.Picked())].File, std::string("CPTRBASE"));
    Settle();
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([&] { return guest.MissionsLoaded() == 2; }));
    Settle();
    CHECK(!ChooseMapWindowShown());
    CHECK_EQ(room.Seen().Map, std::string("Capture Base"));

    // Escape cancels, the room's map kept.
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    CHECK(!ChooseMapWindowShown());
    CHECK_EQ(room.Seen().Map, std::string("Capture Base"));

    // MATCH OPTIONS, the host's: FORCES, PLAY, WEAPONS.
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    MCMatchOptionsWindow& options = *MatchOptionsWindow();
    CheckMenusFrames("match options forces", {0xf98c1bd3, 0x3840873d, 0xe891cd0d});
    options.ShowTab(MCMatchOptionsWindow::MCTab::Play);
    Settle();
    CheckMenusFrames("match options play", {0x56e93e71, 0x9da15dbf, 0xce70b312});
    // Q and E move the tabs, as the briefing's do.
    MCScreenInput::RealKey(SDL_SCANCODE_E);
    Settle();
    CHECK(options.Tab() == MCMatchOptionsWindow::MCTab::Weapons);
    CheckMenusFrames("match options weapons", {0x541cb23b, 0x4380af47, 0xd4daf45f});
    options.PressDone();
    Settle();
}

namespace
{
    /// <summary>The NA map test's host's port, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view NoArtilleryHostPort = "28974";
}

/// <summary>
/// 1998's NA maps are known by their description's line (NoArtilleryLine): the eight, no others. CHOOSE MAP leaves them
/// out (the frames test), but a host on another build may still pick one: a LAN guest's room loads it as before, its
/// name, points and description (the line too), and its game would play it.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN guest loads an NA map its host names, though CHOOSE MAP leaves them out")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());

    // The NA maps by their descriptions, as the game reads every room packet.
    std::vector<std::string> marked;

    for (const MCMatchMap& map : MCMatchMaps())
    {
        if (map.NoArtillery)
        {
            std::string file = map.File;
            std::ranges::transform(file, file.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
            marked.push_back(std::move(file));
        }
    }

    std::vector<std::string> named;
    std::ranges::transform(NoArtilleryMaps, std::back_inserter(named),
                           [](const MCNoArtilleryMap& map) { return std::string(map.NoArtillery); });
    std::ranges::sort(marked);
    std::ranges::sort(named);
    CHECK(marked == named);

    // ANN joins BOB's room, whose game (another build's) loads Capture Base's NA map.
    MCTestGuest::OpenLan();
    Host bob;
    REQUIRE(bob.Open(NoArtilleryHostPort, "BOB", "BOB'S GAME"));
    MCTestGuest::JoinFromLan(NoArtilleryHostPort, "ANN");
    const uint32_t ann = MultiPlayer()->SessionManager->MyPlayerID;
    constexpr std::string_view Mission = "CPTBASNA";
    const std::string path = GamePath(SavePath, Mission, ".mpk");
    REQUIRE(path.size() < Host::MaxMissionName);
    bob.SendLoadMission(ann, path);
    MCRoomModel& room = GlobalLog()->Room;
    REQUIRE(SettleUntil([&room] { return !room.LoadedMission.empty(); }));
    Settle();
    CHECK(MCTestGuest::InSession());
    CHECK(MCTestGuest::OnScreen(MCMenuScreens::Room()));
    CHECK_EQ(room.LoadedMission, std::string(Mission));
    CHECK_EQ(room.MissionName, std::string("Capture Base"));
    CHECK_EQ(room.MapFile, std::string("mp0701"));
    CHECK_EQ(room.Team1Points, 300'000);
    CHECK_EQ(room.Team2Points, 300'000);
    CHECK(std::ranges::any_of(room.Description,
                              [](const std::string& line) { return line.find(NoArtilleryLine) != std::string::npos; }));
    bob.Close();
}

namespace
{
    /// <summary>The guest's room test's host's port, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view GuestRoomHostPort = "28978";
    /// <summary>MCLogChat::ProcessChatString's colour for a line to all (its default, 1998's white).</summary>
    constexpr int32_t ChatToAll = -1;

    /// <summary>
    /// The test's host <paramref name="host"/> names room packet <paramref name="mission"/> to player
    /// <paramref name="to"/>, as its CHOOSE MAP does once every player has the file; once the game has read it.
    /// </summary>
    void HostLoads(Host& host, uint32_t to, std::string_view mission)
    {
        const MCTest::Scope scope{std::string(mission)};
        const std::string path = GamePath(SavePath, mission, ".mpk");
        REQUIRE(path.size() < Host::MaxMissionName);
        host.SendLoadMission(to, path);
        REQUIRE(SettleUntil([mission] { return GlobalLog()->Room.LoadedMission == mission; }));
        Settle();
    }

    /// <summary>Whether the remade room shows and what it shows passes <paramref name="test"/>.</summary>
    bool RoomShowsThat(const std::function<bool(const MCRoomScreen::MCSeen&)>& test)
    {
        return RoomScreenShown() && test(RoomScreen()->Seen());
    }

    /// <summary>What the remade room shows now.</summary>
    MCRoomScreen::MCSeen RoomSeen()
    {
        REQUIRE(RoomScreenShown());
        return RoomScreen()->Seen();
    }

    /// <summary>MCO's players waiting in a room, as the tests' MCO says them (MCMcoSeats::SetWaitingForTests).</summary>
    const MCMcoSeats::MCWaiting ClannerReady{.Name = "Clanner", .Ready = true};
    const MCMcoSeats::MCWaiting KerenskyNotReady{.Name = "Kerensky", .Ready = false};
    const MCMcoSeats::MCWaiting KerenskyReady{.Name = "Kerensky", .Ready = true};

    /// <summary>The tests' MCO let go as the test ends, however it ends (MCMcoSeats' own is the game's again).</summary>
    struct MCTestsMcoGoes
    {
        MCTestsMcoGoes() = default;
        MCTestsMcoGoes(const MCTestsMcoGoes&) = delete;
        MCTestsMcoGoes& operator=(const MCTestsMcoGoes&) = delete;
        ~MCTestsMcoGoes() { MCMcoSeats::SetWaitingForTests(std::nullopt); }
    };
}

/// <summary>
/// A LAN guest's room shows the map its host loads as the host's room shows a guest (SPEC-menus.md's room: its picture,
/// name, time limit and description, the mission's points), never "No map yet", and its foot what the guest waits for:
/// the host to choose a map and the teams, what is left of them, then to begin planning. The host's first load, a
/// change of map, and the room shown again (as a host shows it for a player joining or rejoining, and to a rematch's
/// guests back), its map named again; drawn at the frames' windows (the room's frames' guest's), and laid out and read
/// at the players'. A launcher's and MCO's rooms are a guest's room the same way (the same model and screen, the
/// host's same messages). MCO's players waiting in an internet game's room show as WAITING cards, the foot saying they
/// wait. Fails with a room keyed on the host's mission file, which a guest never has.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN guest's room shows the map its host loads, and what it waits for")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCMenusPictures::CheckMenusFrames;
    REQUIRE(MCTestGame::StartLogistics());

    // Ann joins Bob's room: no map, nobody on a team.
    MCTestGuest::OpenLan();
    Host bob;
    REQUIRE(bob.Open(GuestRoomHostPort, "Bob", "Steel Rain"));
    MCTestGuest::JoinFromLan(GuestRoomHostPort, "Ann");
    const uint32_t ann = MultiPlayer()->SessionManager->MyPlayerID;
    bob.SendNumbers(ann, {bob.Id(), ann});
    REQUIRE(SettleUntil([&bob] { return MultiPlayer()->SessionManager->ServerID == bob.Id(); }));
    Settle();
    MCRoomScreen::MCSeen seen = RoomSeen();
    CHECK(!seen.Hosting);
    CHECK_EQ(seen.Map, std::string());
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to choose a map and the teams."));

    // Bob loads Capture Base: its picture, name and description, and its points; no time limit. The teams to come.
    HostLoads(bob, ann, "CPTRBASE");
    seen = RoomSeen();
    CHECK_EQ(seen.Map, std::string("Capture Base"));
    CHECK_EQ(seen.MapPicture, std::format("{}mp0701", MCRmlArt::TerrainScheme));
    CHECK_EQ(seen.MapTime, std::string());
    CHECK(!seen.MapText.empty());
    CHECK_EQ(seen.Points1, std::string("300,000"));
    CHECK_EQ(seen.Points2, std::string("300,000"));
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to choose the teams."));
    CheckMenusFrames("room guest map", {0x328d2292, 0xd3ca2255, 0x0e771f48});

    // Bob on team 1, Ann on team 2 with the Clan's mechs, a line each way: the room waits for Bob to begin planning.
    bob.SendJoinTeam(ann, bob.Id(), MCRoomModel::Team1, 0);
    bob.SendJoinTeam(ann, ann, MCRoomModel::Team2, 0);
    bob.SendTechBase(ann, MCRoomModel::Team2, MCRoomModel::Clan);
    REQUIRE(SettleUntil(
        []
        {
            return RoomShowsThat([](const MCRoomScreen::MCSeen& now)
                                 { return now.Tech2 == "Clan" && now.Pool.empty(); });
        }));
    GlobalLog()->Chat->ProcessChatString(bob.Id(), "Evening all. Map in a minute.", ChatToAll);
    RoomScreen()->Say("Clan for me, if nobody minds.", false);
    Settle();
    seen = RoomSeen();
    CHECK(seen.Team1.front() == "Bob (host)");
    CHECK(seen.Team2.front() == "Ann");
    CHECK_EQ(seen.Map, std::string("Capture Base"));
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to begin planning."));
    CheckMenusFrames("room guest", {0x18acc5a8, 0x5cd675fd, 0x4ec21b8c});

    // A guest's MATCH OPTIONS: VIEW, the values, the host setting them.
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    MCMatchOptionsWindow& options = *MatchOptionsWindow();
    options.ShowTab(MCMatchOptionsWindow::MCTab::Weapons);
    Settle();
    CheckMenusFrames("match options guest", {0xabb5fee1, 0x648dd687, 0xf7e0859d});
    options.PressDone();
    Settle();

    // A change of map: Three Is a Magic Number (its packet's "3 is a Magic Number"), its picture, points and time
    // limit; the teams kept.
    HostLoads(bob, ann, "THREE");
    seen = RoomSeen();
    CHECK_EQ(seen.Map, std::string("Three Is a Magic Number"));
    CHECK_EQ(seen.MapPicture, std::format("{}mp0722", MCRmlArt::TerrainScheme));
    CHECK_EQ(seen.MapTime, std::string("Time limit 15:00."));
    CHECK(!seen.MapText.empty());
    CHECK_EQ(seen.Points1, std::string("600,000"));
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to begin planning."));
    CheckMenusFrames("room guest change map", {0xe767355d, 0x1c584429, 0x356deb1d});

    // A 1998 map its packet names by its file's abbreviation (DValley): the room shows the app's name; the room keeps
    // the packet's own, which it sends (the service lists it, other builds read it).
    HostLoads(bob, ann, "DVALLEY");
    CHECK_EQ(RoomSeen().Map, std::string("Death Valley"));
    CHECK_EQ(GlobalLog()->Room.MissionName, std::string("DValley"));

    // The room shown again: afresh, no map and nobody placed, in place (no fade out and back in: the user's, 27 Nov,
    // "it faded out and back in again at the same lobby"). The teams first this time, then the map named again.
    bob.SendRoomAgain(ann);
    bool changed = false;
    REQUIRE(SettleUntil(
        [&changed]
        {
            changed |= MCScreenChange::Running() || MCScreenFlow::Waiting();
            return GlobalLog()->Room.LoadedMission.empty();
        }));
    Settle();
    CHECK(!changed);
    seen = RoomSeen();
    CHECK_EQ(seen.Map, std::string());
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to choose a map and the teams."));
    bob.SendJoinTeam(ann, bob.Id(), MCRoomModel::Team1, 0);
    bob.SendJoinTeam(ann, ann, MCRoomModel::Team2, 0);
    REQUIRE(
        SettleUntil([] { return RoomShowsThat([](const MCRoomScreen::MCSeen& now) { return now.Pool.empty(); }); }));
    CHECK_EQ(RoomSeen().Status, std::string("Waiting for Bob to choose a map."));
    HostLoads(bob, ann, "THREE");
    seen = RoomSeen();
    CHECK_EQ(seen.Map, std::string("Three Is a Magic Number"));
    CHECK(!seen.MapText.empty());
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to begin planning."));

    // Port-only (Redux HD; SPEC-mco-hosting.md): MCO's players waiting in an internet game's room (the tests' MCO, as
    // its host says them) show to a guest too, after the players on no team, and the foot says they wait in the line
    // of what the room waits for (READY or not: whom LET IN waits for is the host's line); no LET IN.
    const MCTestsMcoGoes mcoGoes;
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady, KerenskyNotReady});
    Settle();
    seen = RoomSeen();
    CHECK(seen.Pool.empty());
    CHECK_EQ(seen.Waiting, (std::vector<std::string>{"Clanner | Waiting", "Kerensky | Waiting, not ready"}));
    CHECK_EQ(seen.Status, std::string("Clanner and Kerensky are waiting in MechCommander Online."));
    CHECK_EQ(seen.Start, std::string());
    MCMcoSeats::SetWaitingForTests(std::vector<MCMcoSeats::MCWaiting>{});
    Settle();
    seen = RoomSeen();
    CHECK(seen.Waiting.empty());
    CHECK_EQ(seen.Status, std::string("Waiting for Bob to begin planning."));
    bob.Close();
}

namespace
{
    /// <summary>The time limit test's host's address, and its guest's host's port, so it can run beside the others.</summary>
    constexpr std::string_view TimeLimitHostAddress = "127.0.0.1:29001";
    constexpr std::string_view TimeLimitGuestHostPort = "29003";
    /// <summary>Three Is a Magic Number, and its room packet's time limit (MissionTime 900).</summary>
    constexpr std::string_view TimedMission = "THREE";
    constexpr std::string_view TimedLimit = "15:00";
    /// <summary>Capture Base, whose room packet has no MissionTime.</summary>
    constexpr std::string_view UntimedMission = "CPTRBASE";

    /// <summary>
    /// Loads Three Is a Magic Number, then Capture Base, with <paramref name="load"/>: the room's time limit the first's,
    /// then none, as the model keeps it (the 1998 session screen draws it) and as the remade room shows it.
    /// </summary>
    void CheckTimeLimitGoes(const std::function<void(std::string_view)>& load)
    {
        load(TimedMission);
        CHECK_EQ(GlobalLog()->Room.MissionTime, std::string(TimedLimit));
        CHECK_EQ(RoomSeen().MapTime, std::format("Time limit {}.", TimedLimit));
        load(UntimedMission);
        CHECK_EQ(RoomSeen().Map, std::string("Capture Base"));
        CHECK_EQ(GlobalLog()->Room.MissionTime, std::string());
        CHECK_EQ(RoomSeen().MapTime, std::string());
    }
}

/// <summary>
/// OB-195: a map whose room packet has no time limit shows none after a map with one (Three Is a Magic Number's 15:00, then
/// Capture Base), in the host's room and in a LAN guest's. Fails with the room keeping the last map's time limit.
/// </summary>
TEST_CASE_ISOLATED("game: a map with no time limit shows none after one with a limit, for the host and a LAN guest")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());

    // Bob hosts alone (the file check done at once) and loads them.
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(TimeLimitHostAddress);
    MCTestGuest::HostOnLan("Bob", "Time limits", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    {
        const MCTest::Scope scope{"host"};
        CheckTimeLimitGoes(
            [](std::string_view mission)
            {
                const MCTest::Scope missionScope{mission};
                GlobalLog()->Room.LoadMission(mission);
                REQUIRE(SettleUntil([] { return !GlobalLog()->Message->IsShowing(); }));
                Settle();
            });
    }

    // Bob leaves, and as Ann joins Dan's room, whose host loads them.
    MCTestGuest::PressInRoom("leave");
    REQUIRE(SettleUntil(MCTestGuest::OnLan));
    Host dan;
    REQUIRE(dan.Open(TimeLimitGuestHostPort, "Dan", "Steel Rain"));
    MCTestGuest::JoinFromLan(TimeLimitGuestHostPort, "Ann");
    const uint32_t ann = MultiPlayer()->SessionManager->MyPlayerID;
    dan.SendNumbers(ann, {dan.Id(), ann});
    REQUIRE(SettleUntil([&dan] { return MultiPlayer()->SessionManager->ServerID == dan.Id(); }));
    Settle();
    {
        const MCTest::Scope scope{"guest"};
        CheckTimeLimitGoes([&dan, ann](std::string_view mission) { HostLoads(dan, ann, mission); });
    }

    dan.Close();
}

namespace
{
    /// <summary>The description survey's address, its own so it can run beside the others (--jobs).</summary>
    constexpr std::string_view SurveyHostAddress = "127.0.0.1:29005";
    /// <summary>The descriptions' scrollers: CHOOSE MAP's picked map's, the room's (choose_map.rml's, room.rml's).</summary>
    constexpr const char* PickWordsId = "pick-words";
    constexpr const char* MapWordsId = "map-words";
    /// <summary>How far a scrolled text may be from its foot and still be at it (RmlUi's layout is floats).</summary>
    constexpr float ScrollSlack = 0.5f;

    /// <summary>How a description's text shows its length: whether it's longer than its room, its rail and its fade.</summary>
    struct MCLengthShown
    {
        bool Longer = false;
        bool Rail = false;
        bool Fade = false;
        /// <summary>The keys reach it (the kit's .long).</summary>
        bool Reached = false;
    };

    /// <summary>How <paramref name="screen"/>'s description's text <paramref name="id"/> shows its length now.</summary>
    MCLengthShown LengthShown(const MCRmlScreen& screen, const char* id)
    {
        Rml::Element* words = MCTestGuest::ElementOf(screen, id);
        REQUIRE(words != nullptr);
        Rml::Element* fade = words->GetNextSibling();
        return MCLengthShown{
            .Longer = words->GetScrollHeight() > words->GetClientHeight() + ScrollSlack,
            .Rail = words->GetElementScroll()->GetScrollbarSize(Rml::ElementScroll::VERTICAL) > 0.0f,
            .Fade = fade != nullptr && fade->IsClassSet("fade") && fade->IsVisible(),
            .Reached = words->IsClassSet("long"),
        };
    }

    /// <summary>
    /// What's wrong with how <paramref name="screen"/>'s description's text <paramref name="id"/>, at its top, shows its
    /// length: one longer than its room has its rail, its fade and the keys' reach, one that fits none of them.
    /// </summary>
    std::string LengthProblems(const MCRmlScreen& screen, const char* id)
    {
        const MCLengthShown shown = LengthShown(screen, id);

        if (shown.Rail == shown.Longer && shown.Fade == shown.Longer && shown.Reached == shown.Longer)
        {
            return {};
        }

        return std::format("{} {}: rail {}, fade {}, keys {}; ", id, shown.Longer ? "longer than its room" : "fits",
                           shown.Rail, shown.Fade, shown.Reached);
    }

    /// <summary>
    /// What the layout and legibility checks find in the menus shown now, <paramref name="what"/>, at every window the
    /// players' reports name and the frames' windows, and how <paramref name="screen"/>'s description's text
    /// <paramref name="id"/> shows its length there (LengthProblems): a line each, headed by both (nothing: none).
    /// </summary>
    std::string ProblemsAtEveryWindow(std::string_view what, const MCRmlScreen& screen, const char* id)
    {
        using MCMenusPictures::MCWindowSize;
        std::vector<MCWindowSize> windows(MCMenusPictures::PlayersWindows.begin(),
                                          MCMenusPictures::PlayersWindows.end());

        for (const MCWindowSize& frame : MCMenusPictures::FrameWindows)
        {
            if (std::ranges::none_of(windows, [&frame](const MCWindowSize& window)
                                     { return window.Width == frame.Width && window.Height == frame.Height; }))
            {
                windows.push_back(frame);
            }
        }

        std::string problems;

        for (const MCWindowSize& window : windows)
        {
            MCMenusPictures::MenusAt(window);
            Rml::Context& context = MCMenusPictures::GameMenus().Menus().Context();
            const std::string found =
                MCRmlChecks::BoxProblems(context) +
                MCRmlChecks::Illegible(context, MCRmlMenus::MenusUnit(window.Width, window.Height)) +
                MCRmlChecks::RhythmProblems(context, MCRmlMenus::MenusUnit(window.Width, window.Height)) +
                LengthProblems(screen, id);

            if (!found.empty())
            {
                problems += std::format("{} at {}x{}: {}\n", what, window.Width, window.Height, found);
            }
        }

        return problems;
    }

    /// <summary>The name CHOOSE MAP's window shows for the map picked (its document's), none: empty.</summary>
    std::string PickedName(const MCChooseMapWindow& choose)
    {
        const MCOptionalRef<Rml::ElementDocument> document = choose.Document();
        Rml::Element* pick = document.has_value() ? document->get().GetElementById("map-pick") : nullptr;
        Rml::ElementList titles;

        if (pick != nullptr)
        {
            pick->GetElementsByClassName(titles, "map-title");
        }

        return titles.empty() ? std::string() : Rml::StringUtilities::DecodeRml(titles.front()->GetInnerRML());
    }

    /// <summary>
    /// A room packet's description as the room shows it: its paragraphs as one between 1998's banners
    /// (MCRoomScreen::ShowMatch).
    /// </summary>
    std::vector<MCDescriptionLine> RoomText(const MCMatchMap& map)
    {
        return MCDescriptionLines(MCDescriptionRows(map.Description, true));
    }
}

/// <summary>
/// Every room map's description and name, the room packet's own words, lie inside their boxes (no line past a side)
/// and read, at every window the players' reports name and the frames' windows: in CHOOSE MAP with the map picked, and
/// in the room once chosen, the host's and a guest's (MCRmlChecks::BoxProblems, MCRmlChecks::Illegible); a description
/// longer than its room scrolls in it, with its rail and fade, one that fits has neither (LengthProblems). King of the
/// Hill's ran a line 0.6 pixels past its box in the room at 1366x768 (RmlUi's wrap rounds a line's room up to a whole
/// pixel), BLOODGRW's name (one word) past its own at most windows, and 18 maps' descriptions past their room (CPTRLOCK's
/// three lines over MATCH OPTIONS at 1920x1200).
/// </summary>
TEST_CASE_ISOLATED("game: every room map's description lies inside its box in CHOOSE MAP and the room, host and guest")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    // The host alone in the room: no one to ask for the map's file, each one chosen is loaded at once.
    MultiPlayer()->SessionManager->ConnectTcp(SurveyHostAddress);
    MCTestGuest::HostOnLan("Bob", "Steel Rain", 6);
    Settle();
    REQUIRE(RoomScreenShown());
    const MCRoomScreen& room = *RoomScreen();
    std::string problems;
    int32_t surveyed = 0;

    for (bool first = true; const MCMatchMap& map : MCMatchMaps())
    {
        // CHOOSE MAP leaves out 1998's NA maps (a host on another build may still name one: the NA map test), and what
        // isn't listed: a fan map its file hides, a co-op room's packet (a campaign mission's, written by a co-op test).
        if (map.NoArtillery || !map.Listed)
        {
            continue;
        }

        MCTest::Scope scope(map.File);
        MCTestGuest::PressInRoom(first ? "choose-map" : "change-map");
        first = false;
        REQUIRE(ChooseMapWindowShown());
        MCChooseMapWindow& choose = *ChooseMapWindow();
        const auto listed = std::ranges::find(choose.Maps(), map.File, &MCMatchMap::File);
        REQUIRE(listed != choose.Maps().end());
        choose.Pick(static_cast<int>(listed - choose.Maps().begin()));
        REQUIRE(SettleUntil([&] { return PickedName(choose) == map.Name; }));
        problems += ProblemsAtEveryWindow(std::format("{} in CHOOSE MAP", map.File), choose, PickWordsId);

        // Chosen: the room shows it, the host's, then a guest's. Nobody else to ask for the file: no "Checking for game
        // file on all machines...".
        choose.PressChoose();
        CHECK(MCTestGuest::DialogText().empty());
        REQUIRE(SettleUntil([&] { return !ChooseMapWindowShown() && room.Seen().Map == map.Name; }));
        Settle();
        CHECK(room.Seen().MapText == RoomText(map));
        problems += ProblemsAtEveryWindow(std::format("{} in the host's room", map.File), room, MapWordsId);
        MultiPlayer()->IsHost = false;
        Settle();
        problems += ProblemsAtEveryWindow(std::format("{} in a guest's room", map.File), room, MapWordsId);
        MultiPlayer()->IsHost = true;
        Settle();
        surveyed++;
    }

    CHECK(surveyed > 0);
    CHECK_EQ(problems, "");
}

namespace
{
    /// <summary>CHOOSE MAP's pictures test's address, its own so it can run beside the others (--jobs).</summary>
    constexpr std::string_view PreviewsHostAddress = "127.0.0.1:29051";
    /// <summary>A room packet the test adds to the user folder, a copy of Capture Base's.</summary>
    constexpr std::string_view AddedMap = "ZZADDED";
}

/// <summary>
/// Port-only (the WIP 13 review): CHOOSE MAP keeps the picture of the map picked, and (the WIP 15 review) the one picked
/// just before it, alone. Each map looked at in turn lets go of the one before the last, CANCEL of the last two too,
/// never the room's own map's; once the room shows another map chosen, the one it showed before is let go of as the
/// window next opens. RmlUi kept every map's looked at (7.5 MiB each with the HD pack, on the CPU and the GPU) until an
/// HD toggle or the game quit. And it reads the maps' files once, again only when they change (a map added, then taken
/// away): each opening read all 37.
/// </summary>
TEST_CASE_ISOLATED("game: CHOOSE MAP keeps the picked map's picture and the last one's alone, and reads the maps once "
                   "until they change")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    // The host alone in the room: each map chosen is loaded at once.
    MultiPlayer()->SessionManager->ConnectTcp(PreviewsHostAddress);
    MCTestGuest::HostOnLan("Bob", "Pictures", 6);
    Settle();
    REQUIRE(RoomScreenShown());
    const MCRoomScreen& room = *RoomScreen();
    REQUIRE(MCRmlMenus::Running().has_value());
    const MCRmlMenus& menus = MCRmlMenus::Running()->get();

    // The first map's picture, then each other map's in its place.
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    MCChooseMapWindow& choose = *ChooseMapWindow();
    REQUIRE(choose.Maps().size() > 2);
    Settle();
    const size_t one = menus.TexturesKept();

    for (size_t at = 1; at < choose.Maps().size(); at++)
    {
        const MCTest::Scope scope{choose.Maps()[at].File};
        choose.Pick(static_cast<int>(at));
        Settle();
        REQUIRE(choose.PictureIn());
        CHECK_EQ(menus.TexturesKept(), one + 1);
    }

    // CANCEL: the last two let go of.
    choose.PressCancel();
    Settle();
    CHECK(!ChooseMapWindowShown());
    CHECK_EQ(menus.TexturesKept(), one - 1);

    // Capture Base chosen: the room shows its picture (the room's and its dialog's own pictures read too).
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    const auto capture = std::ranges::find(choose.Maps(), std::string("CPTRBASE"), &MCMatchMap::File);
    REQUIRE(capture != choose.Maps().end());
    choose.Pick(static_cast<int>(capture - choose.Maps().begin()));
    Settle();
    choose.PressChoose();
    REQUIRE(SettleUntil([&] { return !ChooseMapWindowShown() && room.Seen().Map == capture->Name; }));
    Settle();
    const size_t chosen = menus.TexturesKept();

    // Another chosen: Capture Base's kept until the room shows the other, then let go of as the window opens next.
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    const auto other =
        std::ranges::find_if(choose.Maps(), [&](const MCMatchMap& map) { return map.MapFile != capture->MapFile; });
    REQUIRE(other != choose.Maps().end());
    const std::string otherName = other->Name;
    choose.Pick(static_cast<int>(other - choose.Maps().begin()));
    Settle();
    choose.PressChoose();
    REQUIRE(SettleUntil([&] { return !ChooseMapWindowShown() && room.Seen().Map == otherName; }));
    Settle();
    CHECK_EQ(menus.TexturesKept(), chosen + 1);
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    Settle();
    CHECK_EQ(menus.TexturesKept(), chosen);

    // The maps read once in all those openings (each opening looks at their files again off the game's thread, the
    // shared catalogue's); a map added, then taken away: listed again each time as the window shows, the new packet
    // alone read.
    const MCMatchMapCatalogue& catalogue = MCMatchMapCatalogue::Game();
    CHECK_EQ(catalogue.Revision(), 1u);
    const uint64_t packets = catalogue.PacketsRead();
    const size_t listed = choose.Maps().size();
    CHECK_EQ(packets, catalogue.Maps().size());
    choose.PressCancel();
    Settle();
    const std::string added = GamePath(SavePath, AddedMap, MCMatchMapExtension);
    REQUIRE(MCFileSystem::CopyFile(GamePath(SavePath, "CPTRBASE", MCMatchMapExtension), added));
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    REQUIRE(SettleUntil([&] { return HasMap(choose.Maps(), AddedMap); }));
    CHECK_EQ(catalogue.Revision(), 2u);
    CHECK_EQ(catalogue.PacketsRead(), packets + 1);
    CHECK_EQ(choose.Maps().size(), listed + 1);
    choose.PressCancel();
    Settle();
    REQUIRE(MCFileSystem::RemoveFile(added));
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    REQUIRE(SettleUntil([&] { return choose.Maps().size() == listed; }));
    CHECK_EQ(catalogue.Revision(), 3u);
    CHECK_EQ(catalogue.PacketsRead(), packets + 1);
    CHECK(!HasMap(choose.Maps(), AddedMap));
    choose.PressCancel();
    Settle();
}

namespace
{
    /// <summary>The neighbours' pictures test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view NeighboursHostAddress = "127.0.0.1:29241";
    /// <summary>How far down the list the neighbours' test's far pick is, past every picture read ahead.</summary>
    constexpr int FarPick = 3;
}

/// <summary>
/// Port-only (the WIP 14 review): CHOOSE MAP reads the pictures of the maps beside the one picked ahead, on the menus'
/// readers, so the keys' next pick (Down, Up) draws its map's picture without reading or decoding it on the game's
/// thread in that frame. Port-only (the WIP 15 review): the pick just left is kept, not read again as the new pick's
/// neighbour; a pick far off (a click) reads its picture on the readers too, shown once it's in.
/// </summary>
TEST_CASE_ISOLATED("game: CHOOSE MAP reads the neighbouring maps' pictures ahead, so the keys' next pick reads none")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(NeighboursHostAddress);
    MCTestGuest::HostOnLan("Bob", "Neighbours", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    MCChooseMapWindow& choose = *ChooseMapWindow();
    REQUIRE(choose.Maps().size() > 2);
    REQUIRE(SettleUntil([&] { return !MCScreenChange::Running() && choose.NeighboursIn(); }));

    // Down, then Up past where it began: each map's picture made ahead before its pick.
    for (const SDL_Scancode key : {SDL_SCANCODE_DOWN, SDL_SCANCODE_DOWN, SDL_SCANCODE_UP})
    {
        const int before = choose.Picked();
        MCFirstUses::PlayStarted();
        MCScreenInput::RealKey(key);
        Settle();
        std::vector<MCFirstUse> uses = MCFirstUses::Take();
        MCFirstUses::PlayEnded();
        REQUIRE(choose.Picked() != before);
        const MCTest::Scope scope{choose.Maps()[static_cast<size_t>(choose.Picked())].File};
        std::string pictures;

        for (const MCFirstUse& use : uses)
        {
            if (use.What.find(MCRmlArt::TerrainScheme) != std::string::npos)
            {
                pictures += std::format("{} {}; ", MCFirstUses::KindName(use.Kind), use.What);
            }
        }

        CHECK_EQ(pictures, std::string());
        // The neighbour it came from drawn and kept: only the other read.
        CHECK_EQ(choose.NeighboursRead(), size_t{1});
        REQUIRE(SettleUntil([&] { return choose.NeighboursIn(); }));
    }

    // A map three on, never read: its picture read on the readers, the one shown kept until it's in.
    const int far = choose.Picked() + FarPick;
    REQUIRE(static_cast<size_t>(far) < choose.Maps().size());
    MCFirstUses::PlayStarted();
    choose.Pick(far);
    REQUIRE(SettleUntil([&] { return choose.PictureIn(); }));
    Settle();
    const std::vector<MCFirstUse> uses = MCFirstUses::Take();
    MCFirstUses::PlayEnded();
    std::string pictures;

    for (const MCFirstUse& use : uses)
    {
        if (use.What.find(MCRmlArt::TerrainScheme) != std::string::npos)
        {
            pictures += std::format("{} {}; ", MCFirstUses::KindName(use.Kind), use.What);
        }
    }

    CHECK_EQ(pictures, std::string());
    choose.PressCancel();
    Settle();
}

/// <summary>
/// SPEC-menus.md's room: 1998's asterisk banners in a map's description show as the menus' own. A row of words between
/// asterisks (the LOCKED maps' "LOCKED MISSION", the NA maps' "NO FUNCTIONING ARTILLERY CRATES") is its words, a label
/// between two thin rules; a row of asterisks alone a thin rule; any other banner's row (asterisks at an end) one line,
/// cut at the box's edge; any other row words. A banner ends the paragraph before it, with or without an empty line.
/// </summary>
/// <summary>
/// A game on the service's list names its map by the room packet's own name, as its host sends it: it shows by the
/// name the menus give this game's packets of that name, when they agree on one; else as sent.
/// </summary>
TEST_CASE("session screen: a listed game's map shows by the menus' name for this game's packets of that name")
{
    const std::vector<MCMatchMap> maps = {
        MCMatchMap{.File = "CAPTISLD", .Name = "Capture Island", .Written = "CaptIsld"},
        MCMatchMap{.File = "CPTRBASE", .Name = "Capture Base", .Written = "Capture Base"},
        MCMatchMap{.File = "CPTBASNA", .Name = "Capture Base", .Written = "Capture Base"},
        MCMatchMap{.File = "POWRSURG", .Name = "Power Surge", .Written = "Power Surge"},
        MCMatchMap{.File = "POWRSRG2", .Name = "Power Surge (30 min)", .Written = "Power Surge"}};
    CHECK_EQ(MCShownMapName("CaptIsld", maps), std::string("Capture Island"));
    // Two packets of one name that show by one name: that; two that show apart: as sent.
    CHECK_EQ(MCShownMapName("Capture Base", maps), std::string("Capture Base"));
    CHECK_EQ(MCShownMapName("Power Surge", maps), std::string("Power Surge"));
    // A map this game hasn't, and a name in another case (a packet's name is matched as written): as sent.
    CHECK_EQ(MCShownMapName("Lost Outpost", maps), std::string("Lost Outpost"));
    CHECK_EQ(MCShownMapName("captisld", maps), std::string("captisld"));
}

/// <summary>
/// Port-only (Redux HD): a description's first line that only repeats the map's name, as the menus show it or as
/// written (letters and digits alone, case aside), is dropped: the menus show the name above it (1998's Swamp Rat,
/// Three Is a Magic Number, Blood Makes the Grass Grow). A line with more than the name (Caldera Deathmatch, ARENA
/// COMBAT) stays, and so does the name further down.
/// </summary>
TEST_CASE("session screen: a description's first line that only repeats its map's name is dropped")
{
    using Lines = std::vector<std::string>;
    const auto dropped = [](Lines lines, std::string_view shown, std::string_view written)
    {
        MCDropNameLine(lines, shown, written);
        return lines;
    };

    const Lines swamp = {"", "Destroy all enemy forces.", "Gumbo, anyone?"};
    CHECK(dropped({"", "Swamp Rat ", "Destroy all enemy forces.", "Gumbo, anyone?"}, "Swamp Rat", "Swamp Rat") ==
          swamp);
    const Lines three = {"You must capture and hold at least two of the"};
    CHECK(dropped({"Three is a Magic Number", "You must capture and hold at least two of the"},
                  "Three Is a Magic Number", "3 is a Magic Number") == three);
    const Lines blood = {"Destroy all enemy forces."};
    CHECK(dropped({"Blood Makes The Grass Grow", "Destroy all enemy forces."}, "BloodMakesTheGrassGrow",
                  "BloodMakesTheGrassGrow") == blood);
    const Lines caldera = {"Caldera Deathmatch", "It's a battle to the death"};
    CHECK(dropped(caldera, "Caldera", "caldera") == caldera);
    const Lines arena = {"ARENA COMBAT", "This is a fight to the death in an enclosed arena."};
    CHECK(dropped(arena, "Arena", "Arena") == arena);
    const Lines later = {"Destroy all enemy forces.", "Swamp Rat"};
    CHECK(dropped(later, "Swamp Rat", "Swamp Rat") == later);
    CHECK(dropped({}, "Swamp Rat", "Swamp Rat").empty());
}

TEST_CASE("session screen: a map's description shows 1998's asterisk banners as labels and rules")
{
    using enum MCDescriptionKind;
    const auto row = [](MCDescriptionKind kind, std::string_view text)
    { return MCDescriptionRow{.Kind = kind, .Text = std::string(text)}; };

    // The LOCKED maps' banner, whole (CPTRLOCK, KINGLOCK, MANYLOCK, POWRLOCK), and the NA maps' line.
    CHECK(MCDescriptionRowOf("***************** LOCKED MISSION *********************") == row(Label, "LOCKED MISSION"));
    CHECK(MCDescriptionRowOf(" The host cannot change tech base or resource points.") ==
          row(Text, " The host cannot change tech base or resource points."));
    CHECK(MCDescriptionRowOf("******************************************************") == row(Rule, ""));
    CHECK(MCDescriptionRowOf("**NO FUNCTIONING ARTILLERY CRATES**") == row(Label, "NO FUNCTIONING ARTILLERY CRATES"));

    // Blanks round the row and among the marks; a single mark.
    CHECK(MCDescriptionRowOf("  * * LOCKED * *  ") == row(Label, "LOCKED"));
    CHECK(MCDescriptionRowOf("\t* * *") == row(Rule, ""));
    CHECK(MCDescriptionRowOf("*") == row(Rule, ""));

    // Any other banner's row: one line, its words as they are (cut at the box's edge).
    CHECK(MCDescriptionRowOf("**NOTE** Read this first.") == row(Cut, "**NOTE** Read this first."));
    CHECK(MCDescriptionRowOf("Read this *now*") == row(Cut, "Read this *now*"));
    CHECK(MCDescriptionRowOf(" ** A ** B ** ") == row(Cut, "** A ** B **"));

    // Words: marks inside a row, none, or a blank row.
    CHECK(MCDescriptionRowOf("Destroy all *enemy* forces.") == row(Text, "Destroy all *enemy* forces."));
    CHECK(MCDescriptionRowOf("JUMP VARIANTS HIGHLY RECOMMENDED") == row(Text, "JUMP VARIANTS HIGHLY RECOMMENDED"));
    CHECK(MCDescriptionRowOf("   ") == row(Text, "   "));

    // A description's paragraphs and banners (KINGLOCK's), each paragraph its own (CHOOSE MAP's) or those between two
    // banners one (the room's).
    const std::vector<std::string> locked = {"This combat environment is perfectly suited to test",
                                             "our bravery.",
                                             "",
                                             "The objective is to capture the HQ at the top of the",
                                             "hill and hold it until the enemy is dead or the",
                                             "mission clock expires.",
                                             "",
                                             "***************** LOCKED MISSION *********************",
                                             " The host cannot change tech base or resource points.",
                                             "******************************************************",
                                             ""};
    const std::string first = "This combat environment is perfectly suited to test our bravery.";
    const std::string second = "The objective is to capture the HQ at the top of the hill and hold it until the enemy "
                               "is dead or the mission clock expires.";
    const std::string host = " The host cannot change tech base or resource points.";
    using MCRows = std::vector<MCDescriptionRow>;
    const MCRows apart = {row(Text, first), row(Text, second), row(Label, "LOCKED MISSION"), row(Text, host),
                          row(Rule, "")};
    const MCRows joined = {row(Text, first + " " + second), row(Label, "LOCKED MISSION"), row(Text, host),
                           row(Rule, "")};
    CHECK(MCDescriptionRows(locked, false) == apart);
    CHECK(MCDescriptionRows(locked, true) == joined);

    // A banner straight after a paragraph's last line ends it (FORTNA's).
    const std::vector<std::string> fortress = {"the base defenses to our side. However, the enemy had ",
                                               "some codes as well...", "**NO FUNCTIONING ARTILLERY CRATES**"};
    const MCRows fortressRows = {
        row(Text, "the base defenses to our side. However, the enemy had  some codes as well..."),
        row(Label, "NO FUNCTIONING ARTILLERY CRATES")};
    CHECK(MCDescriptionRows(fortress, true) == fortressRows);

    // As the documents bind them: the kinds by name.
    const std::vector<MCDescriptionLine> bound = {{.Text = "a", .Kind = "text"},
                                                  {.Text = "b", .Kind = "label"},
                                                  {.Text = "", .Kind = "rule"},
                                                  {.Text = "*c", .Kind = "cut"}};
    const MCRows kinds = {row(Text, "a"), row(Label, "b"), row(Rule, ""), row(Cut, "*c")};
    CHECK(MCDescriptionLines(kinds) == bound);
}

namespace
{
    /// <summary>The long description test's address, its own so it can run beside the others (--jobs).</summary>
    constexpr std::string_view LongHostAddress = "127.0.0.1:29007";
    /// <summary>
    /// A map whose description is longer than its room in CHOOSE MAP and the room, at every window, with banners
    /// (Capture Base (Locked)); one that fits at every window (Arena).
    /// </summary>
    constexpr std::string_view LongMap = "CPTRLOCK";
    constexpr std::string_view ShortMap = "ARENA";
    /// <summary>The narrowest of the frames' windows, where the descriptions take the most lines.</summary>
    constexpr MCMenusPictures::MCWindowSize NarrowWindow = MCMenusPictures::FrameWindows[0];
    /// <summary>More pages than the long description has.</summary>
    constexpr int32_t MostPages = 8;

    /// <summary>The scroller with the keys' focus: its id; empty with none.</summary>
    std::string FocusId()
    {
        const Rml::Element* focus = MCMenusPictures::GameMenus().Menus().Context().GetFocusElement();
        return focus != nullptr ? focus->GetId() : std::string();
    }
}

/// <summary>
/// SPEC-menus.md's room and CHOOSE MAP: a map's description longer than its place scrolls in it, its last line fading
/// and a rail at its right, as the briefing's orders do; one that fits shows neither. The keys reach a long one (the
/// arrow from CHOOSE MAP's picked map onto it), Down and Up scroll it a line, Page Down a page, its fade gone at its
/// foot, where Down moves the focus on; a new map's description shows from its top.
/// </summary>
TEST_CASE_ISOLATED("game: a map's description longer than its place scrolls with a rail and a fade, by the keys too")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(LongHostAddress);
    MCTestGuest::HostOnLan("Bob", "Steel Rain", 6);
    Settle();
    REQUIRE(RoomScreenShown());
    const MCRoomScreen& room = *RoomScreen();
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    MCChooseMapWindow& choose = *ChooseMapWindow();
    const auto indexOf = [&choose](std::string_view file)
    {
        const auto found = std::ranges::find(choose.Maps(), file, &MCMatchMap::File);
        REQUIRE(found != choose.Maps().end());
        return static_cast<int>(found - choose.Maps().begin());
    };

    // The short map: no rail, no fade, and the keys pass it by.
    choose.Pick(indexOf(ShortMap));
    Settle();
    MCMenusPictures::MenusAt(NarrowWindow);
    MCLengthShown shown = LengthShown(choose, PickWordsId);
    CHECK(!shown.Longer);
    CHECK(!shown.Rail);
    CHECK(!shown.Fade);
    CHECK(!shown.Reached);

    // The long one, its banners as the menus' own: the rail and the fade.
    choose.Pick(indexOf(LongMap));
    Settle();
    const auto kinds = choose.PickLines() | std::views::transform(&MCDescriptionLine::Kind);
    CHECK(std::ranges::count(kinds, "label") == 1);
    CHECK(std::ranges::count(kinds, "rule") == 1);
    MCMenusPictures::MenusAt(NarrowWindow);
    shown = LengthShown(choose, PickWordsId);
    CHECK(shown.Longer);
    CHECK(shown.Rail);
    CHECK(shown.Fade);
    CHECK(shown.Reached);

    // From the keys: the picked map's row, then Right onto its description (Left back).
    Rml::Element& words = *MCTestGuest::ElementOf(choose, PickWordsId);
    Rml::ElementList rows;
    MCTestGuest::ElementOf(choose, "list")->GetElementsByClassName(rows, "list-row");
    std::erase_if(rows, [](Rml::Element* listed) { return !listed->IsVisible(); });
    REQUIRE(rows.size() == choose.Maps().size());
    Rml::Element* picked = rows[static_cast<size_t>(choose.Picked())];
    picked->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    Settle();
    REQUIRE_EQ(FocusId(), std::string(PickWordsId));
    MCScreenInput::RealKey(SDL_SCANCODE_LEFT);
    Settle();
    CHECK(MCMenusPictures::GameMenus().Menus().Context().GetFocusElement() == picked);
    CHECK_EQ(choose.Picked(), indexOf(LongMap));
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    Settle();
    REQUIRE_EQ(FocusId(), std::string(PickWordsId));
    const float line = words.GetComputedValues().line_height().value;
    CHECK(words.GetScrollTop() == 0.0f);
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    Settle();
    CHECK(std::abs(words.GetScrollTop() - line) <= ScrollSlack);
    MCScreenInput::RealKey(SDL_SCANCODE_UP);
    Settle();
    CHECK(words.GetScrollTop() == 0.0f);
    CHECK_EQ(FocusId(), std::string(PickWordsId));
    // Page Down a page (the window's height less a line), or to its foot.
    const float page = std::max(words.GetClientHeight() - line, line);
    const float most = words.GetScrollHeight() - words.GetClientHeight();
    MCScreenInput::RealKey(SDL_SCANCODE_PAGEDOWN);
    Settle();
    CHECK(std::abs(words.GetScrollTop() - std::min(page, most)) <= ScrollSlack);

    // At its foot, the fade gone; Down there moves the focus on.
    const auto atFoot = [&words]
    { return words.GetScrollTop() + words.GetClientHeight() >= words.GetScrollHeight() - ScrollSlack; };

    for (int32_t pressed = 0; pressed < MostPages && !atFoot(); ++pressed)
    {
        MCScreenInput::RealKey(SDL_SCANCODE_PAGEDOWN);
        Settle();
    }

    CHECK(atFoot());
    CHECK(!LengthShown(choose, PickWordsId).Fade);
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    Settle();
    CHECK(FocusId() != PickWordsId);

    // Another map's description from its top.
    choose.Pick(indexOf(ShortMap));
    Settle();
    choose.Pick(indexOf(LongMap));
    Settle();
    CHECK(words.GetScrollTop() == 0.0f);

    // Chosen: the room's, the same.
    choose.PressChoose();
    REQUIRE(SettleUntil([&] { return !ChooseMapWindowShown() && !room.Seen().Map.empty(); }));
    Settle();
    MCMenusPictures::MenusAt(NarrowWindow);
    shown = LengthShown(room, MapWordsId);
    CHECK(shown.Longer);
    CHECK(shown.Rail);
    CHECK(shown.Fade);
    CHECK(shown.Reached);
    MCTestGuest::PressInRoom("change-map");
    REQUIRE(ChooseMapWindowShown());
    choose.Pick(indexOf(ShortMap));
    choose.PressChoose();
    REQUIRE(SettleUntil([&] { return !ChooseMapWindowShown() && room.Seen().Map == "Arena"; }));
    Settle();
    MCMenusPictures::MenusAt(NarrowWindow);
    shown = LengthShown(room, MapWordsId);
    CHECK(!shown.Longer);
    CHECK(!shown.Rail);
    CHECK(!shown.Fade);
    CHECK(!shown.Reached);
}

namespace
{
    /// <summary>The MATCH OPTIONS list's rows (logistics/MCMatchOptionRows.cpp): its headings and its options.</summary>
    constexpr int32_t WeatherRow = 1;
    constexpr int32_t TimeRow = 2;
    constexpr int32_t BrakingRow = 3;
    constexpr int32_t ArtilleryRow = 4;
    constexpr int32_t ProbesRow = 5;
    constexpr int32_t SensorsRow = 6;
    constexpr int32_t MinesRow = 7;
    constexpr int32_t PilotRow = 8;
    /// <summary>The WEAPONS heading, its families' rows after it (WeaponFamilies' order).</summary>
    constexpr int32_t WeaponsRow = 9;
    constexpr int32_t FirstWeaponRow = 10;
    constexpr int32_t WeaponRows = static_cast<int32_t>(WeaponFamilies.size());
    constexpr std::array RuleRows = {WeatherRow, TimeRow,  BrakingRow, ArtilleryRow, ProbesRow,
                                     SensorsRow, MinesRow, PilotRow,   WeaponsRow};

    /// <summary>Every row held when a player's game has no rule of the match's: the rules' rows and the weapons'.</summary>
    std::vector<int32_t> HeldRows()
    {
        std::vector<int32_t> rows(RuleRows.begin(), RuleRows.end());

        for (int32_t row = FirstWeaponRow; row < FirstWeaponRow + WeaponRows; row++)
        {
            rows.push_back(row);
        }

        return rows;
    }

    /// <summary>Emoji in UTF-8, as MCO's players and the Mac's emoji picker send them (by Unicode's names).</summary>
    constexpr std::string_view ChatThumbsUp = "\xf0\x9f\x91\x8d";                    // U+1F44D thumbs up
    constexpr std::string_view ChatSkinTone = "\xf0\x9f\x8f\xbd";                    // U+1F3FD medium skin tone
    constexpr std::string_view ChatSmile = "\xf0\x9f\x99\x82";                       // U+1F642 slightly smiling face
    constexpr std::string_view ChatHeart = "\xe2\x9d\xa4";                           // U+2764 red heart
    constexpr std::string_view ChatAsEmoji = "\xef\xb8\x8f";                         // U+FE0F variation selector-16
    constexpr std::string_view ChatTearsOfJoy = "\xf0\x9f\x98\x82";                  // U+1F602 face with tears of joy
    constexpr std::string_view ChatDinosaur = "\xf0\x9f\xa6\x96";                    // U+1F996 T-Rex
    constexpr std::string_view ChatJoiner = "\xe2\x80\x8d";                          // U+200D zero width joiner
    constexpr std::string_view ChatMan = "\xf0\x9f\x91\xa8";                         // U+1F468 man
    constexpr std::string_view ChatWoman = "\xf0\x9f\x91\xa9";                       // U+1F469 woman
    constexpr std::string_view ChatGirl = "\xf0\x9f\x91\xa7";                        // U+1F467 girl
    constexpr std::string_view ChatFranceFlag = "\xf0\x9f\x87\xab\xf0\x9f\x87\xb7";  // regional indicators F, R
    constexpr std::string_view ChatGermanyFlag = "\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa"; // regional indicators D, E
    /// <summary>U+1F3F4 waving black flag, then the tags g, b, e, n, g and their end: England's flag.</summary>
    constexpr std::string_view ChatEnglandFlag = "\xf0\x9f\x8f\xb4\xf3\xa0\x81\xa7\xf3\xa0\x81\xa2\xf3\xa0\x81\xa5\xf3"
                                                 "\xa0\x81\xae\xf3\xa0\x81\xa7\xf3\xa0\x81\xbf";
    constexpr std::string_view ChatTradeMark = "\xe2\x84\xa2"; // U+2122 trade mark sign, text without U+FE0F
    constexpr std::string_view ChatKeycap = "\xe2\x83\xa3";    // U+20E3 combining enclosing keycap
    constexpr std::string_view ChatEuro = "\xe2\x82\xac";      // U+20AC euro sign: no emoji, nor the chat's
    /// <summary>A word of the length test's, and how many of them fill the line after a "(laughing)".</summary>
    constexpr std::string_view ChatWord = " words";
    constexpr size_t ChatWordsThatFit = 40;
    constexpr size_t ChatLongRun = 300;
}

/// <summary>
/// Port-only (Redux HD): an emoji in the chat (MCO's players', the Mac's emoji picker's), which the 1998 chat box never
/// had, is said as short text, one for each emoji however many code points draw it, apart from the words beside it;
/// text the box takes stays as it was. The swap counts against the chat's length, whole or not at all, and a full
/// line is cut at its last whole word.
/// </summary>
TEST_CASE("session screen: the chat says each emoji as short text, one each however it's drawn, within the line")
{
    const auto bytes = [](auto... parts) { return MCChatView::AsChatBytes((std::string(parts) + ...)); };

    // Text the chat takes as it was, trailing space and all; the rest (the euro sign) left out as before.
    CHECK_EQ(bytes("Ready when you are "), std::string("Ready when you are "));
    CHECK_EQ(bytes("5 ", ChatEuro), std::string("5 "));

    // The common ones as their text, apart from a word, punctuation after one kept close.
    CHECK_EQ(bytes("nice", ChatThumbsUp), std::string("nice (thumbs up)"));
    CHECK_EQ(bytes(ChatSmile, "!"), std::string(":)!"));
    CHECK_EQ(bytes(ChatHeart, ChatAsEmoji, "you"), std::string("<3 you"));

    // A line of emoji only, never blank; one not in the table "(emoji)".
    CHECK_EQ(bytes(ChatTearsOfJoy, ChatTearsOfJoy), std::string("(laughing) (laughing)"));
    CHECK_EQ(bytes(ChatDinosaur), std::string("(emoji)"));

    // One emoji, one swap: a skin tone, a joined family, two flags, England's tagged one, a symbol asked to be drawn as
    // an emoji; a keycap's digit stays the digit.
    CHECK_EQ(bytes(ChatThumbsUp, ChatSkinTone), std::string("(thumbs up)"));
    CHECK_EQ(bytes(ChatMan, ChatJoiner, ChatWoman, ChatJoiner, ChatGirl, " gg"), std::string("(emoji) gg"));
    CHECK_EQ(bytes(ChatFranceFlag, ChatGermanyFlag), std::string("(emoji) (emoji)"));
    CHECK_EQ(bytes(ChatEnglandFlag), std::string("(emoji)"));
    CHECK_EQ(bytes(ChatTradeMark, ChatAsEmoji), std::string("(emoji)"));
    CHECK_EQ(bytes("1", ChatAsEmoji, ChatKeycap), std::string("1"));

    // The length: a swap that would pass it left out whole, one that fills it kept; a word it cuts taken out whole; a
    // run with no space (a link) cut where the line fills.
    const auto most = static_cast<size_t>(MCLogChat::MaxLength);
    const std::string thumbs = " (thumbs up)";
    const std::string nearlyFull(most - thumbs.size() + 1, 'x');
    CHECK_EQ(bytes(nearlyFull, " ", ChatThumbsUp), nearlyFull);
    const std::string room(most - thumbs.size(), 'x');
    CHECK_EQ(bytes(room, " ", ChatThumbsUp), room + thumbs);

    std::string words;

    for (size_t word = 0; word <= ChatWordsThatFit; word++)
    {
        words += ChatWord;
    }

    std::string wordsThatFit = "(laughing)";

    for (size_t word = 0; word < ChatWordsThatFit; word++)
    {
        wordsThatFit += ChatWord;
    }

    REQUIRE(wordsThatFit.size() + ChatWord.size() > most);
    CHECK_EQ(bytes(ChatTearsOfJoy, words), wordsThatFit);
    const std::string see = "see ";
    CHECK_EQ(bytes(see, std::string(ChatLongRun, 'z')), see + std::string(most - see.size(), 'z'));
}

/// <summary>
/// The remade room's boxes take what the 1998 room's did. The chat sends what the 1998 chat box could
/// (MCLogChatInput): its characters one byte each, the accented 0xbf-0xfd as those bytes, '%' (the chat formatter's
/// code) and the rest left out, and shows that line back with its accents, as it does the chat's names and its own
/// lines. Enter in the box says what's typed (the box marked data-line: Enter is RmlUi's, not the next control's). The points take seven digits at most, as the 1998 RP box (whose tick would send more cut to seven).
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat and points take what the 1998 room's boxes did")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(ChatHostAddress);
    MCTestGuest::HostOnLan("Bob", "Chat game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();

    // "Olé" in UTF-8, a '%' and the euro sign, which the 1998 box hadn't.
    room.Say("Ol\xc3\xa9, 100% sure \xe2\x82\xac!", false);
    Settle();
    REQUIRE(GlobalLog()->Chat != nullptr);
    REQUIRE(!GlobalLog()->Chat->Lines.empty());
    CHECK(GlobalLog()->Chat->Lines.back().Text.ends_with("Ol\xe9, 100 sure !"));
    const std::vector<std::string> chat = room.Seen().Chat;
    CHECK(std::ranges::find(chat, std::string("Bob: Ol\xc3\xa9, 100 sure !")) != chat.end());

    // A name with the chat's accented bytes (an MCO player's "René") and a game's line with one: shown in UTF-8 too.
    GlobalLog()->Chat->AddLine(std::format("%fc{}", GlobalLog()->PlayerColors[0]) + "Ren\xe9: %fc6hi");
    GlobalLog()->Chat->AddLine("Ren\xe9 joined.");
    Settle();
    const std::vector<std::string> accented = room.Seen().Chat;
    CHECK(std::ranges::find(accented, std::string("Ren\xc3\xa9: hi")) != accented.end());
    CHECK(std::ranges::find(accented, std::string("Ren\xc3\xa9 joined.")) != accented.end());

    // Typed into the chat's box and Enter, as a player says a line: said, the box emptied, the keys still in it.
    Rml::Element* say = MCTestGuest::ElementOf(room, "say");
    REQUIRE(say != nullptr);
    MCTestGuest::RealClickOn(*say);
    MCTestGuest::RealType("Ready when you are");
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    const std::vector<std::string> typed = room.Seen().Chat;
    CHECK(std::ranges::find(typed, std::string("Bob: Ready when you are")) != typed.end());
    CHECK_EQ(say->GetAttribute<Rml::String>("value", "unread"), std::string());
    REQUIRE(say->GetContext() != nullptr);
    CHECK(say->GetContext()->GetFocusElement() == say);

    // Port-only (Redux HD): a thumbs up with a skin tone from the Mac's emoji picker, said as short text.
    MCTestGuest::RealType(std::format("gg {}{}", ChatThumbsUp, ChatSkinTone));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    const std::vector<std::string> picked = room.Seen().Chat;
    CHECK(std::ranges::find(picked, std::string("Bob: gg (thumbs up)")) != picked.end());

    room.TypePoints(MCRoomModel::Team1, "9,999,999");
    Settle();
    CHECK_EQ(room.Seen().Points1, std::string("9,999,999"));
    room.TypePoints(MCRoomModel::Team1, "12,345,678");
    Settle();
    CHECK_EQ(GlobalLog()->Room.Team1Points, 9'999'999);
    CHECK_EQ(room.Seen().Points1, std::string("9,999,999"));
}

namespace
{
    /// <summary>The accented name's test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view NamedHostAddress = "127.0.0.1:29236";
    /// <summary>"José Ł" in UTF-8: an accent the 1998 chat's bytes have, and a letter they haven't.</summary>
    constexpr std::string_view AccentedName = "Jos\xc3\xa9 \xc5\x81";
    /// <summary>"Ané" in UTF-8: a guest's name with an accent the 1998 chat's bytes have.</summary>
    constexpr std::string_view AccentedGuest = "An\xc3\xa9";
}

/// <summary>
/// Port-only (Redux HD): the name boxes take any letter, so the chat shows its sayer's name as the team cards do,
/// whatever its letters, never its UTF-8 read as the 1998 chat's bytes ("JosÃ©"); the line's text still the chat's.
/// Port-only (the WIP 15 review): the game's own notices that name a player hold the name as the chat's bytes too.
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat shows an accented name as the team cards do")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(NamedHostAddress);
    MCTestGuest::HostOnLan(AccentedName, "Chat game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();

    room.Say("Ol\xc3\xa9", false);
    Settle();
    const std::vector<std::string> chat = room.Seen().Chat;
    CHECK(std::ranges::find(chat, std::format("{}: Ol\xc3\xa9", AccentedName)) != chat.end());
    // The line's bytes are the 1998 chat's: the name in them as those bytes hold it (the Ł they haven't left out).
    REQUIRE(!GlobalLog()->Chat->Lines.empty());
    CHECK(GlobalLog()->Chat->Lines.back().Text.contains("Jos\xe9 : "));

    // A guest with an accent in their name leaves: the host's notice names them as they are ("AnÃ©" before).
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(manager.DirectPlay != nullptr);
    Guest ane(std::string(AccentedGuest), MCMatchRule::Supported);
    REQUIRE(ane.Join(*manager.DirectPlay, NamedHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ane.Id()); }));
    Settle();
    ane.Leave();
    const std::string left = std::format("{} has left the game.", AccentedGuest);
    CHECK(SettleUntil([&room, &left] { return std::ranges::contains(room.Seen().Chat, left); }));
}

namespace
{
    /// <summary>The room's builds test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view BuiltHostAddress = "127.0.0.1:29157";
    /// <summary>The map the room's builds test loads.</summary>
    constexpr std::string_view BuiltMission = "CPTRBASE";
}

/// <summary>
/// Port-only (Redux HD): the room builds its teams' places, its map's description and its match options again only
/// when what each shows changes (a player joins, a map is loaded, the match's options change), not every frame (each
/// frame they cost 10-30 us); what shows is unchanged. MATCH OPTIONS' window reads its rows again on the same key.
/// </summary>
TEST_CASE_ISOLATED("game: the room builds its teams, map description and options again only when they change")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(BuiltHostAddress);
    MCTestGuest::HostOnLan("Bob", "Quiet game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomScreen& room = *RoomScreen();
    Settle();

    // Nothing changes: nothing is built again over two seconds of frames.
    const auto quiet = [&room]
    {
        const MCRoomScreen::MCBuilt before = room.Built();
        Settle();
        return room.Built() == before;
    };

    CHECK(quiet());

    // Ann joins: the teams' places again, her card among them.
    Guest ann("Ann", MCMatchRule::Supported);
    MCRoomScreen::MCBuilt built = room.Built();
    REQUIRE(ann.Join(*manager.DirectPlay, BuiltHostAddress));
    ann.SendRules(manager.MyPlayerID, MCMatchRule::Supported);
    REQUIRE(SettleUntil([&] { return std::ranges::contains(room.Seen().Pool, std::string("Ann")); }));
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, ann.Id()));
    Settle();
    CHECK(room.Built().Teams > built.Teams);
    CHECK(quiet());

    // A map: its description, shown.
    built = room.Built();
    ann.AnswerFiles(MCMissionDataHash(GamePath(SavePath, BuiltMission, ".mpk")));
    GlobalLog()->Room.LoadMission(BuiltMission);
    REQUIRE(SettleUntil([&] { return ann.MissionsLoaded() == 1; }));
    Settle();
    CHECK_EQ(room.Seen().Map, std::string("Capture Base"));
    CHECK(!room.Seen().MapText.empty());
    CHECK(room.Built().MapText > built.MapText);
    CHECK(quiet());

    // The match's weather: the options again, showing it.
    built = room.Built();
    MultiPlayer()->MatchOptions.Weather = MCWeatherKind::Rain;
    REQUIRE(SettleUntil([&] { return std::ranges::contains(room.Seen().Options, std::string("Weather | Rain")); }));
    CHECK(room.Built().Options > built.Options);
    CHECK(quiet());

    // MATCH OPTIONS reads its rows again only when what they're read from changes, as the room does.
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    MCMatchOptionsWindow& options = *MatchOptionsWindow();
    Settle();
    const uint64_t refreshes = options.Refreshes();
    Settle();
    CHECK_EQ(options.Refreshes(), refreshes);
    MultiPlayer()->MatchOptions.Weather = MCWeatherKind::Snow;
    REQUIRE(SettleUntil([&] { return options.Refreshes() > refreshes; }));
    CHECK_EQ(options.Seen(WeatherRow).Value, std::string("Snow"));
    const uint64_t snowed = options.Refreshes();
    Settle();
    CHECK_EQ(options.Refreshes(), snowed);
    options.PressDone();
    Settle();
    ann.Leave();
    Settle();
}

namespace
{
    /// <summary>The chat's notices test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view NoticesHostAddress = "127.0.0.1:29159";
}

/// <summary>
/// Port-only (Redux HD): the game's notices sent as a player's chat line ("Ann has left the game.") are marked so in
/// the message itself (MCChatKind, after the text's NUL), not known by their text: a player who types one is shown
/// saying it, a marked notice shows as the game's (grey, no sender) whatever it says, and an unmarked line (an earlier
/// build's, 1998's) is read by its text as before.
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat shows a game's notice by its mark, and a player's typed one as theirs")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(NoticesHostAddress);
    MCTestGuest::HostOnLan("Bob", "Notices game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomScreen& room = *RoomScreen();
    Guest ann("Ann", MCMatchRule::Supported);
    REQUIRE(ann.Join(*manager.DirectPlay, NoticesHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ann.Id()); }));
    Settle();
    const auto said = [&room](std::string_view line)
    { return std::ranges::contains(room.Seen().Chat, std::string(line)); };

    // Ann types the departure sentence: hers, with her name.
    ann.SendChat(manager.MyPlayerID, "Cal has left the game.", MCChatKind::Said);
    REQUIRE(SettleUntil([&] { return said("Ann: Cal has left the game."); }));
    CHECK(!said("Cal has left the game."));

    // Her game's notice: the game's, whatever it says.
    ann.SendChat(manager.MyPlayerID, "Ann is ready.", MCChatKind::Notice);
    REQUIRE(SettleUntil([&] { return said("Ann is ready."); }));
    CHECK(!said("Ann: Ann is ready."));

    // An earlier build's line, unmarked: the departure sentence the game's, by its text; another line hers.
    ann.SendChat(manager.MyPlayerID, "Dan has left the game.", std::nullopt);
    ann.SendChat(manager.MyPlayerID, "Ann is ready too.", std::nullopt);
    REQUIRE(SettleUntil([&] { return said("Ann: Ann is ready too."); }));
    CHECK(said("Dan has left the game."));
    CHECK(!said("Ann: Dan has left the game."));

    // The host typing one is shown saying it too, in its own room.
    room.Say("Eve has left the game.", false);
    Settle();
    CHECK(said("Bob: Eve has left the game."));
    ann.Leave();
    Settle();
}

namespace
{
    /// <summary>The MCO waiting test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view WaitingHostAddress = "127.0.0.1:29011";
    /// <summary>The map the MCO waiting test's room loads, the host's and its guest's.</summary>
    constexpr std::string_view WaitingMission = "CPTRBASE";
}

/// <summary>
/// SPEC-mco-hosting.md's "In the room", the host's: MCO's players waiting in its internet game's room (the tests' MCO)
/// show as cards after the players on no team, marked WAITING or WAITING, NOT READY, counted among the room's players.
/// They're never placed (no TEAM 1 or TEAM 2, no drag) and the start doesn't wait for them to be. While anyone waits the
/// foot says so, and the host's button reads LET IN in BEGIN PLANNING's place: off while one isn't READY (the line
/// says whom it waits for), pressed from the keys as BEGIN PLANNING is. A LET IN that fails is said, naming them, until
/// LET IN again, or until no one waits (BEGIN PLANNING back as it was). Drawn at the frames' windows (--shots saves
/// them), and laid out and read at the players'.
/// </summary>
TEST_CASE_ISOLATED("game: a room shows MCO's waiting players, and its host lets them in with LET IN")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCMenusPictures::CheckMenusFrames;
    REQUIRE(MCTestGame::StartLogistics());
    const MCTestsMcoGoes mcoGoes;

    // Bob hosts Steel Rain, Ann joins: each on a team, Capture Base loaded, BEGIN PLANNING on.
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(WaitingHostAddress);
    MCTestGuest::HostOnLan("Bob", "Steel Rain", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    Guest guest("Ann");
    REQUIRE(guest.Join(*manager.DirectPlay, WaitingHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guest.Id()); }));
    Settle();
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest.Id()));
    const uint32_t hostId = manager.MyPlayer()->Id;
    guest.SendRules(hostId, MCMatchRule::Supported);
    guest.AnswerFiles(MCMissionDataHash(GamePath(SavePath, WaitingMission, ".mpk")));
    Settle();
    REQUIRE(RoomScreenShown());
    MCRoomScreen& room = *RoomScreen();
    MCRoomModel& model = GlobalLog()->Room;
    room.PressJoin(hostId, MCRoomModel::Team1);
    room.PressJoin(guest.Id(), MCRoomModel::Team2);
    model.ChooseMission(WaitingMission);
    REQUIRE(SettleUntil([&] { return guest.MissionsLoaded() == 1 && MCTestGuest::DialogText().empty(); }));
    REQUIRE(SettleUntil([&] { return room.Seen().CanBegin; }));
    MCRoomScreen::MCSeen seen = room.Seen();
    CHECK_EQ(seen.Start, std::string("Begin planning"));
    CHECK(seen.Waiting.empty());
    CHECK_EQ(seen.Status, std::string());
    CHECK(seen.Facts.ends_with("2 of 6 players"));

    // Clanner waits on MCO, READY: a card on no team, never placed; the foot says so, LET IN on in BEGIN PLANNING's
    // place. The start doesn't wait for Clanner to be placed.
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady});
    Settle();
    seen = room.Seen();
    CHECK(seen.Pool.empty());
    CHECK_EQ(seen.Waiting, std::vector<std::string>{"Clanner | Waiting"});
    CHECK(seen.Facts.ends_with("3 of 6 players"));
    CHECK_EQ(seen.Status, std::string("Clanner is waiting in MechCommander Online."));
    CHECK_EQ(seen.Start, std::string("Let in"));
    CHECK(seen.CanLetIn);
    CHECK(!seen.CanBegin);
    CHECK(model.CanStart);
    const MCOptionalRef<Rml::ElementDocument> document = room.Document();
    REQUIRE(document.has_value());
    Rml::Element* card = document->get().QuerySelector(".person.waiting");
    REQUIRE(card != nullptr);
    CHECK(card->IsVisible(true));
    CHECK(!card->IsClassSet("drags"));
    Rml::ElementList buttons;
    card->QuerySelectorAll(buttons, ".button");
    CHECK(buttons.empty());
    // Nobody on no team to drag: the list's note doesn't ask for it.
    Rml::Element* note = document->get().QuerySelector("#pool .pool-head .note");
    REQUIRE(note != nullptr);
    CHECK(!note->IsVisible(true));

    // Kerensky waits too, not READY: LET IN off, the line saying whom it waits for, its press nothing.
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady, KerenskyNotReady});
    Settle();
    seen = room.Seen();
    CHECK_EQ(seen.Waiting, (std::vector<std::string>{"Clanner | Waiting", "Kerensky | Waiting, not ready"}));
    CHECK_EQ(seen.Status, std::string("Waiting for Kerensky to get ready."));
    CHECK_EQ(seen.Start, std::string("Let in"));
    CHECK(!seen.CanLetIn);
    CheckMenusFrames("room let in off", {0x8a96e11a, 0x442fdb06, 0xe7d14caa});
    MCTestGuest::PressInRoom("begin");
    room.PressLetIn();
    Settle();
    CHECK_EQ(MCMcoSeats::LetInsForTests(), 0);

    // Kerensky READY: LET IN on, the line naming them both; Enter on it lets them in, as it presses BEGIN PLANNING.
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady, KerenskyReady});
    Settle();
    seen = room.Seen();
    CHECK_EQ(seen.Status, std::string("Clanner and Kerensky are waiting in MechCommander Online."));
    CHECK(seen.CanLetIn);
    CheckMenusFrames("room let in", {0x237313a0, 0x0d138b8f, 0x7dedd1d8});
    Rml::Element* button = MCTestGuest::ElementOf(room, "begin");
    REQUIRE(button != nullptr);
    button->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    CHECK_EQ(MCMcoSeats::LetInsForTests(), 1);

    // A LET IN that fails is said, naming them, until LET IN again.
    MCMcoSeats::FailLetInForTests(true);
    MCTestGuest::PressInRoom("begin");
    CHECK_EQ(MCMcoSeats::LetInsForTests(), 2);
    seen = room.Seen();
    CHECK_EQ(seen.Status, std::string("Couldn't let Clanner and Kerensky in. Try again."));
    CHECK(seen.CanLetIn);
    CheckMenusFrames("room let in failed", {0x6a07f232, 0x4a718076, 0x7f9c5c55});
    MCMcoSeats::FailLetInForTests(false);
    MCTestGuest::PressInRoom("begin");
    CHECK_EQ(MCMcoSeats::LetInsForTests(), 3);
    CHECK_EQ(room.Seen().Status, std::string("Clanner and Kerensky are waiting in MechCommander Online."));

    // ...or until no one waits: BEGIN PLANNING back, on, and nothing said; someone waiting again isn't told it failed.
    MCMcoSeats::FailLetInForTests(true);
    MCTestGuest::PressInRoom("begin");
    CHECK_EQ(room.Seen().Status, std::string("Couldn't let Clanner and Kerensky in. Try again."));
    MCMcoSeats::SetWaitingForTests(std::vector<MCMcoSeats::MCWaiting>{});
    Settle();
    seen = room.Seen();
    CHECK(seen.Waiting.empty());
    CHECK_EQ(seen.Status, std::string());
    CHECK_EQ(seen.Start, std::string("Begin planning"));
    CHECK(seen.CanBegin);
    CHECK(seen.Facts.ends_with("2 of 6 players"));
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady});
    Settle();
    CHECK_EQ(room.Seen().Status, std::string("Clanner is waiting in MechCommander Online."));
}

namespace
{
    /// <summary>The REMOVE test's host's address, beside the MCO waiting test's (--jobs).</summary>
    constexpr std::string_view RemoveHostAddress = "127.0.0.1:29013";

    /// <summary>REMOVE's question over the room: its heading; empty while none shows.</summary>
    std::string RemoveQuestion()
    {
        const std::shared_ptr<MCQuestionWindow> question = MCRemadeTest::OnTop<MCQuestionWindow>();
        return question != nullptr ? MCRemadeTest::Words(*question, "heading") : std::string();
    }

    /// <summary>REMOVE's question answered with its REMOVE.</summary>
    void PressRemoveAnswer()
    {
        const std::shared_ptr<MCQuestionWindow> question = MCRemadeTest::OnTop<MCQuestionWindow>();
        REQUIRE(question != nullptr);
        REQUIRE(MCRemadeTest::Press(*question, "yes"));
        Settle();
    }
}

/// <summary>
/// SPEC-mco-hosting.md's "REMOVE", in the host's room: a right-click on another player's card, or Enter with the keys
/// on it, asks "Remove Ann from the game? They can't come back for 10 minutes." first; Escape keeps them, REMOVE takes
/// them out (MCRemove). A left click asks nothing (it's the drag's). MCO's waiting player's card the same; the host's own
/// card has no REMOVE. While the keys are on a card the hint line says ENTER removes. Drawn at the frames' windows
/// (--shots saves them).
/// </summary>
TEST_CASE_ISOLATED("game: the host's REMOVE on a room's card asks first, by a right-click or Enter, then takes the "
                   "player out")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using MCMenusPictures::CheckMenusFrames;
    REQUIRE(MCTestGame::StartLogistics());
    const MCTestsMcoGoes mcoGoes;
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(RemoveHostAddress);
    MCTestGuest::HostOnLan("Bob", "Steel Rain", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    Guest ann("Ann");
    REQUIRE(ann.Join(*manager.DirectPlay, RemoveHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ann.Id()); }));
    MCMcoSeats::SetWaitingForTests(std::vector{ClannerReady});
    Settle();
    REQUIRE(RoomScreenShown());
    MCRoomScreen& room = *RoomScreen();
    const MCOptionalRef<Rml::ElementDocument> document = room.Document();
    REQUIRE(document.has_value());
    // The room's cards are made again as it changes: each found as it's used.
    const auto cardOf = [&document](const std::string& attribute, const std::string& value) -> Rml::Element*
    {
        Rml::ElementList cards;
        document->get().QuerySelectorAll(cards, ".person.removable");
        const auto found = std::ranges::find_if(cards, [&](const Rml::Element* card)
                                                { return card->GetAttribute<Rml::String>(attribute, "") == value; });
        return found != cards.end() ? *found : nullptr;
    };

    const std::string annId = std::to_string(ann.Id());

    // The host's own card has none; Ann's says what its right button does.
    Rml::Element* mine = document->get().QuerySelector(".person.me");
    REQUIRE(mine != nullptr);
    CHECK(!mine->IsClassSet("removable"));
    REQUIRE(cardOf("data-remove", annId) != nullptr);
    CHECK_EQ(cardOf("data-remove", annId)->GetAttribute<Rml::String>("data-hint-right", ""), std::string("Remove"));

    // A left click asks nothing; a right-click asks, and Escape keeps Ann.
    MCTestGuest::RealClickOn(*cardOf("data-remove", annId));
    Settle();
    CHECK_EQ(RemoveQuestion(), std::string());
    MCTestGuest::RealClickOn(*cardOf("data-remove", annId), SDL_BUTTON_RIGHT);
    Settle();
    CHECK_EQ(RemoveQuestion(), std::string("Remove Ann from the game? They can't come back for 10 minutes."));
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    CHECK_EQ(RemoveQuestion(), std::string());
    CHECK(MCTestGuest::RoomShows(ann.Id()));
    CHECK(ann.RoomEnds().empty());

    // The keys on Ann's card (from the chat's box, as a Tab brings them; the click left them there without the ring):
    // its ring, TEAM 1 and TEAM 2 shown, the hint line's ENTER removes, and Enter asks; REMOVE takes Ann out.
    Rml::Element* say = MCTestGuest::ElementOf(room, "say");
    REQUIRE(say != nullptr);
    say->Focus(true);
    Settle();
    cardOf("data-remove", annId)->Focus(true);
    Settle();
    CHECK(cardOf("data-remove", annId)->IsPseudoClassSet("focus-visible"));
    REQUIRE(!room.Keys.empty());
    CHECK_EQ(room.Keys.front().Does, std::string("Remove"));
    CheckMenusFrames("room remove card", {0x5439e5f7, 0x1361dda6, 0x550ef1fb});
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    REQUIRE_EQ(RemoveQuestion(), std::string("Remove Ann from the game? They can't come back for 10 minutes."));
    CheckMenusFrames("room remove", {0x4aa273a8, 0x74159385, 0x96238f14});
    PressRemoveAnswer();
    REQUIRE(SettleUntil([&] { return ann.Lost(); }));
    Settle();
    CHECK((ann.RoomEnds() == std::vector<int32_t>{std::to_underlying(MCRoomEnd::MCHow::Removed)}));
    CHECK(!MCTestGuest::RoomShows(ann.Id()));
    CHECK(cardOf("data-remove", annId) == nullptr);

    // MCO's waiting Clanner: asked the same way; REMOVE takes Clanner out of MCO's room.
    REQUIRE(cardOf("data-remove-name", "Clanner") != nullptr);
    cardOf("data-remove-name", "Clanner")->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    REQUIRE_EQ(RemoveQuestion(), std::string("Remove Clanner from the game? They can't come back for 10 minutes."));
    PressRemoveAnswer();
    CHECK(room.Seen().Waiting.empty());
    CHECK_EQ(RemoveQuestion(), std::string());
    CHECK_EQ(room.Keys.front().Does, std::string("Say"));

    // Port-only (Redux HD; review #18): two waiting players MCO names alike: REMOVE on the second card takes out that
    // seat alone.
    const MCMcoSeats::MCWaiting firstPlayer{.Name = "Player", .Ready = true, .ClientId = "seat-1"};
    const MCMcoSeats::MCWaiting secondPlayer{.Name = "Player", .Ready = true, .ClientId = "seat-2"};
    MCMcoSeats::SetWaitingForTests(std::vector{firstPlayer, secondPlayer});
    Settle();
    REQUIRE(cardOf("data-remove-seat", "seat-2") != nullptr);
    cardOf("data-remove-seat", "seat-2")->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    REQUIRE_EQ(RemoveQuestion(), std::string("Remove Player from the game? They can't come back for 10 minutes."));
    PressRemoveAnswer();
    CHECK((MCMcoSeats::Waiting() == std::vector{firstPlayer}));
    MCRemove::SetClockForTests({});
}

/// <summary>
/// Port: why an option is held names every player whose game doesn't have it, then (for a line too narrow for them
/// all) fewer and the rest counted, down to none named.
/// </summary>
TEST_CASE("session screen: a held match option tells whose game doesn't have it to upgrade")
{
    CHECK(MatchTellToUpgrade({}).empty());
    const std::array<std::string, 1> one = {"BOB"};
    CHECK(MatchTellToUpgrade(one) == "TELL BOB TO UPGRADE.");
    const std::array<std::string, 2> two = {"BOB", "ANN"};
    CHECK(MatchTellToUpgrade(two) == "TELL BOB AND ANN TO UPGRADE.");
    const std::array<std::string, 3> three = {"BOB", "ANN", "SALLY"};
    CHECK(MatchTellToUpgrade(three) == "TELL BOB, ANN AND SALLY TO UPGRADE.");
}

/// <summary>
/// Port: MATCH OPTIONS (SPEC-menus.md's stage 4: a window over the remade room, the room's CHANGE) shows the match's
/// options on FORCES, PLAY and WEAPONS, the 1998 tab's rows and no others. The match plays the host's choices as far as
/// every player's build plays them: while the guest's says nothing (as the original's) every option is held at the
/// mission's own (or off), saying whose game hasn't it; a build of the braking's round frees braking; one of the first
/// match options the weather, not the time of day (its sight is a rule of its own); one that plays them all, every
/// option. The host's changes are the match's and go to the guest at once, as do the options when the room opens; a
/// guest reads the values, the host setting them; DONE goes back to the room.
/// </summary>
TEST_CASE_ISOLATED("game: the room's MATCH OPTIONS sets the match's options and sends them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(OptionsHostAddress);
    // MULTIPLAYER opens the LAN games (the personal build).
    MCTestGuest::HostOnLan("Commander", "Options game", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    MCMultiPlayer& game = *MultiPlayer();

    // The guest who joins is shown the room (its game says nothing: an older build's), and the host chooses options its
    // game hasn't (chosen first, they would turn it away).
    Guest guest;
    REQUIRE(guest.Join(*manager.DirectPlay, OptionsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guest.Id()); }));
    game.MatchOptions = MCMatchOptions{
        .Weather = MCWeatherKind::Rain, .TimeOfDay = MCTimeOfDay::Night, .Rules = MCMatchRule::MechBraking};
    Settle();
    REQUIRE(RoomScreenShown());
    CHECK(!MatchOptionsWindowShown());
    SaveShot("match options 0 the room", ScreenHash());

    // Opened, the guest's build saying nothing: the mission's own and no rules went to it.
    const auto sentIs = [&guest](int8_t weather, int8_t time, uint32_t rules)
    {
        const std::optional<MCMPMatchOptionsMessage> sent = guest.MatchOptions();
        REQUIRE(sent.has_value());
        CHECK_EQ(sent->Weather, weather);
        CHECK_EQ(sent->TimeOfDay, time);
        CHECK_EQ(sent->Rules, rules);
    };

    constexpr int8_t MissionOwn = MCMPMatchOptionsMessage::MissionOwn;
    sentIs(MissionOwn, MissionOwn, 0);

    // The room's CHANGE opens the window at FORCES.
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    MCMatchOptionsWindow& window = *MatchOptionsWindow();
    CHECK(window.Tab() == MCMatchOptionsWindow::MCTab::Forces);
    CHECK(MCMatchOptionsWindow::RowsOf(MCMatchOptionsWindow::MCTab::Forces) == std::vector{PilotRow});
    const std::vector<int32_t> playRows = {WeatherRow, TimeRow,    BrakingRow, ArtilleryRow,
                                           ProbesRow,  SensorsRow, MinesRow};
    CHECK(MCMatchOptionsWindow::RowsOf(MCMatchOptionsWindow::MCTab::Play) == playRows);
    CHECK_EQ(MCMatchOptionsWindow::RowsOf(MCMatchOptionsWindow::MCTab::Weapons).size(),
             static_cast<size_t>(WeaponRows));
    const auto value = [&window](int32_t row) { return window.Seen(row).Value; };
    CHECK_EQ(value(WeatherRow), std::string("Mission's"));
    CHECK_EQ(value(TimeRow), std::string("Mission's"));
    CHECK_EQ(value(BrakingRow), std::string("Off"));

    for (const int32_t row : {ArtilleryRow, ProbesRow, SensorsRow, MinesRow})
    {
        CHECK_EQ(value(row), std::string("On"));
    }

    CHECK_EQ(value(PilotRow), std::string("Elite"));
    CHECK_EQ(window.Seen(PilotRow).Name, std::string("Most skilled pilot"));
    CHECK_EQ(window.Seen(FirstWeaponRow + 1).Name, std::string("SRMs"));
    constexpr std::string_view NotInGuests = "Tell Guest to upgrade.";
    const auto held = [&window](int32_t row) { return window.Seen(row).Held ? window.Seen(row).Line : std::string(); };

    for (const int32_t row : HeldRows())
    {
        if (row != WeaponsRow)
        {
            MCTest::Scope scope(std::to_string(row));
            CHECK_EQ(held(row), std::string(NotInGuests));
            CHECK(!window.Seen(row).Set);
        }
    }

    CHECK_EQ(value(FirstWeaponRow), std::string("On"));

    // A held option's step changes nothing.
    window.Step(WeatherRow, 1);
    Settle();
    CHECK_EQ(value(WeatherRow), std::string("Mission's"));
    CHECK(game.MatchOptions.Weather == MCWeatherKind::Rain);
    SaveShot("match options 1 held", ScreenHash());

    // A build of the braking's round: braking, not the weather or time of day.
    const uint32_t hostId = manager.MyPlayer()->Id;
    guest.SendRules(hostId, MCMatchRule::MechBraking);
    Settle();
    CHECK(held(BrakingRow).empty());
    CHECK(window.Seen(BrakingRow).Set);
    CHECK_EQ(value(BrakingRow), std::string("On"));
    CHECK_EQ(held(WeatherRow), std::string(NotInGuests));
    CHECK_EQ(held(TimeRow), std::string(NotInGuests));
    sentIs(MissionOwn, MissionOwn, MCMatchRule::MechBraking);

    // A build of the first match options: neither the weather (it hasn't its play) nor the time of day (its sight).
    guest.SendRules(hostId, MCMatchRule::MechBraking | MCMatchRule::MatchWeather | MCMatchRule::MatchTimeOfDay);
    Settle();
    CHECK_EQ(held(WeatherRow), std::string(NotInGuests));
    CHECK_EQ(held(TimeRow), std::string(NotInGuests));
    sentIs(MissionOwn, MissionOwn, MCMatchRule::MechBraking);

    // A build of the time of day's sight (night's first version, without the lights): the time of day at that
    // version, not the weather.
    constexpr uint32_t sightRules = MCMatchRule::MechBraking | MCMatchRule::MatchWeather | MCMatchRule::TimeOfDayRules;
    guest.SendRules(hostId, sightRules);
    Settle();
    CHECK_EQ(held(WeatherRow), std::string(NotInGuests));
    CHECK(held(TimeRow).empty());
    CHECK_EQ(value(TimeRow), std::string("Night"));
    sentIs(MissionOwn, static_cast<int8_t>(MCTimeOfDay::Night), MCMatchRule::MechBraking | MCMatchRule::TimeOfDayRules);

    // A build of night's second version (the lights too): night at that version.
    guest.SendRules(hostId, sightRules | MCMatchRule::NightLights);
    Settle();
    CHECK_EQ(held(WeatherRow), std::string(NotInGuests));
    CHECK(held(TimeRow).empty());
    CHECK_EQ(value(TimeRow), std::string("Night"));
    sentIs(MissionOwn, static_cast<int8_t>(MCTimeOfDay::Night),
           MCMatchRule::MechBraking | MCMatchRule::TimeOfDayRules | MCMatchRule::NightLights);

    // A build of the match's first rules (3 Nov, 524): neither the most skilled pilot nor the weapons.
    guest.SendRules(hostId, MCMatchRule::Supported & ~(MCMatchRule::PilotRanks | MCMatchRule::WeaponBans));
    Settle();
    CHECK(held(MinesRow).empty());
    CHECK_EQ(held(PilotRow), std::string(NotInGuests));
    CHECK_EQ(held(FirstWeaponRow), std::string(NotInGuests));
    CHECK_EQ(held(FirstWeaponRow + WeaponRows - 1), std::string(NotInGuests));
    window.Step(FirstWeaponRow, 1);
    CHECK_EQ(value(FirstWeaponRow), std::string("On"));
    window.ShowTab(MCMatchOptionsWindow::MCTab::Weapons);
    Settle();
    SaveShot("match options 1 weapons held", ScreenHash());

    // A build that plays them all: the host's choices, the time of day's sight, the weather's play and the night's
    // lights with them.
    guest.SendRules(hostId, MCMatchRule::Supported);
    Settle();

    for (const int32_t row : HeldRows())
    {
        CHECK(held(row).empty());
    }

    CHECK_EQ(value(WeatherRow), std::string("Rain"));
    CHECK_EQ(value(TimeRow), std::string("Night"));
    // A family's row says what it covers once it's no longer held.
    CHECK_EQ(window.Seen(FirstWeaponRow + 1).Line, std::string("Streak racks too."));
    sentIs(static_cast<int8_t>(MCWeatherKind::Rain), static_cast<int8_t>(MCTimeOfDay::Night),
           MCMatchRule::MechBraking | MCMatchRule::BrakingV2 | MCMatchRule::TimeOfDayRules | MCMatchRule::WeatherPlay |
               MCMatchRule::NightLights);
    // The guest heard every player's rules from the host (its own, and the host's).
    const std::optional<MCMPPlayersRulesMessage> players = guest.PlayersRules();
    REQUIRE(players.has_value());
    CHECK_EQ(players->Count, 2);

    // RAIN, DOWNPOUR; NIGHT, MISSION'S; braking off; artillery off: as the host's controls move them.
    window.ShowTab(MCMatchOptionsWindow::MCTab::Play);
    Settle();
    window.Step(WeatherRow, 1);
    window.Step(TimeRow, 1);
    window.Step(BrakingRow, 1);
    window.Step(ArtilleryRow, 1);
    Settle();
    CHECK_EQ(value(ArtilleryRow), std::string("Off"));
    CHECK_EQ(value(ProbesRow), std::string("On"));
    CHECK_EQ(value(SensorsRow), std::string("On"));
    CHECK_EQ(value(WeatherRow), std::string("Downpour"));
    CHECK_EQ(value(TimeRow), std::string("Mission's"));
    CHECK_EQ(value(BrakingRow), std::string("Off"));
    CHECK(game.MatchOptions.Weather == MCWeatherKind::Downpour);
    CHECK(!game.MatchOptions.TimeOfDay.has_value());
    CHECK_EQ(game.WantedRules() & MCMatchRule::MechBraking, 0u);
    sentIs(static_cast<int8_t>(MCWeatherKind::Downpour), MissionOwn,
           MCMatchRule::WeatherPlay | MCMatchRule::NoArtillery | MCMatchRule::NightLights);
    SaveShot("match options 2 play", ScreenHash());

    // A click on a switch's choice is the same change: ARTILLERY back on.
    {
        Rml::Element* artillery = window.Document()->get().GetElementById(std::format("opt-{}", ArtilleryRow));
        REQUIRE(artillery != nullptr);
        REQUIRE(artillery->GetNumChildren() == 2);
        MCTestGuest::RealClickOn(*artillery->GetChild(1));
        Settle();
        CHECK_EQ(value(ArtilleryRow), std::string("On"));
        CHECK_EQ(game.WantedRules() & MCMatchRule::NoArtillery, 0u);
        window.Step(ArtilleryRow, 1);
        Settle();
        CHECK_EQ(value(ArtilleryRow), std::string("Off"));
    }

    // VETERAN, then REGULAR; the first weapon family off.
    window.Step(PilotRow, 1);
    CHECK_EQ(value(PilotRow), std::string("Veteran"));
    window.Step(PilotRow, 1);
    CHECK_EQ(value(PilotRow), std::string("Regular"));
    window.Step(FirstWeaponRow, 1);
    CHECK_EQ(value(FirstWeaponRow), std::string("Off"));
    CHECK_EQ(value(FirstWeaponRow + 1), std::string("On"));
    Settle();
    sentIs(static_cast<int8_t>(MCWeatherKind::Downpour), MissionOwn,
           MCMatchRule::WeatherPlay | MCMatchRule::NoArtillery | MCMatchRule::NightLights |
               MCPilotRankRules(MCPilotRank::Regular) | WeaponFamilies.front().Rule);
    window.ShowTab(MCMatchOptionsWindow::MCTab::Weapons);
    Settle();
    SaveShot("match options 3 weapons", ScreenHash());

    // The room's options show what the match plays.
    window.PressDone();
    Settle();
    CHECK(!MatchOptionsWindowShown());
    CHECK(RoomScreenShown());
    const std::vector<std::string> shown = RoomScreen()->Seen().Options;
    CHECK(std::ranges::contains(shown, std::string("Weather | Downpour")));
    CHECK(std::ranges::contains(shown, std::string("Most skilled pilot | Regular")));
    CHECK(std::ranges::contains(shown, std::string("Weapons | 10 of 11")));

    // A guest's window: the values, and who sets them; its steps change nothing.
    game.IsHost = false;
    Settle();
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    window.ShowTab(MCMatchOptionsWindow::MCTab::Play);
    Settle();
    CHECK(!window.Seen(WeatherRow).Set);
    window.Step(WeatherRow, 1);
    Settle();
    CHECK_EQ(value(WeatherRow), std::string("Downpour"));
    Rml::Element* note = window.Document()->get().GetElementById("note");
    REQUIRE(note != nullptr);
    CHECK_EQ(note->GetInnerRML(), Rml::String("The host sets these."));
    SaveShot("match options 4 guest", ScreenHash());

    // Escape goes back to the room.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    CHECK(!MatchOptionsWindowShown());
    CHECK(RoomScreenShown());
    game.IsHost = true;
    Settle();
}

namespace
{
    /// <summary>
    /// The hash a game's file report gives <paramref name="missionFile"/> when its user folder holds a gamesys.fit of
    /// its own (the install's and a line more), worked out in a context of its own over the game's archives.
    /// </summary>
    /// <summary>
    /// Puts a gamesys.fit of the player's own (the game's and a line more) in user folder <paramref name="userFolder"/>;
    /// its path.
    /// </summary>
    std::filesystem::path WriteOwnGameSystem(const std::filesystem::path& userFolder)
    {
        const std::string gameSystem = GamePath(MissionPath, "gamesys", ".fit");
        MCFile original;
        REQUIRE_EQ(original.Open(gameSystem), 0);
        std::vector<uint8_t> contents(original.GetLength());
        original.Read(contents);
        std::filesystem::create_directories(userFolder / "data" / "missions");
        const std::filesystem::path path = userFolder / "data" / "missions" / "gamesys.fit";
        std::ofstream own(path, std::ios::binary);
        own.write(reinterpret_cast<const char*>(contents.data()), static_cast<std::streamsize>(contents.size()));
        own << "\r\n// the player's own\r\n";
        return path;
    }

    uint32_t HashWithOwnGameSystem(std::string_view missionFile)
    {
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "mc_tests_own_gamesys";
        WriteOwnGameSystem(folder);
        const std::filesystem::path gameRoot = MCFileSystem::GameRoot();
        uint32_t hash = 0;
        {
            MCTestContextScope scope;
            MCFileSource& files = scope.Context().SetFiles(std::make_unique<MCDiskFileSource>());
            files.SetGameRoot(gameRoot);
            files.SetUserRoot(folder);
            hash = MCMissionDataHash(missionFile);
        }

        std::error_code error;
        std::filesystem::remove_all(folder, error);
        return hash;
    }

    /// <summary>The original's "checksum" of <paramref name="missionFile"/> (an older build's report): its first four bytes.</summary>
    uint32_t FirstFourBytes(std::string_view missionFile)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(missionFile), 0);
        uint32_t value = 0;
        file.Read(std::span(reinterpret_cast<uint8_t*>(&value), sizeof(value)));
        return value;
    }

    /// <summary>Clicks the dialog's OK (the remade dialog's, over the remade room).</summary>
    void ClickOk()
    {
        REQUIRE(MCRmlDialogs::Shown());
        MCRmlDialogs::Dialog()->PressMain();
    }
}

/// <summary>
/// Port: the host checks every player's mission and gameplay data against its own (network/MCGameDataHash.h; a build
/// with MCMatchRule::DataHashV2 sends the hash in its file report). A guest with the same data gets the mission as
/// before; one whose data differ (here its own gamesys.fit) is named and the mission is called off, as for a player
/// without the file; one whose build sends no hash (an older one: the original's first four bytes) is named, and plays.
/// Hotfix 0.8.1 (the first tester's report): such a player is named once in a room, not at every pick, as playing an
/// older Redux HD.
/// </summary>
TEST_CASE_ISOLATED("game: the session screen names a guest whose game data differ, and one whose game can't check them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(DataHostAddress);
    // MULTIPLAYER opens the LAN games (the personal build).
    MCTestGuest::HostOnLan("Commander", "Data game", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);

    Guest guest;
    REQUIRE(guest.Join(*manager.DirectPlay, DataHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guest.Id()); }));
    Settle();
    // The guest's game joins the group the inquiries go to as the host's setup arrives; the test's guest doesn't.
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest.Id()));

    MCMenuDialog& dialog = *GlobalLog()->Message;
    const uint32_t hostId = manager.MyPlayer()->Id;
    constexpr std::string_view Mission = "ARENA";
    const std::string missionFile = GamePath(SavePath, Mission, ".mpk");
    const uint32_t same = MCMissionDataHash(missionFile);
    const uint32_t ownGameSystem = HashWithOwnGameSystem(missionFile);
    REQUIRE(same != 0);
    REQUIRE(ownGameSystem != 0);
    REQUIRE(ownGameSystem != same);

    // The same data: the check closes itself and the guest is told to load the mission.
    guest.SendRules(hostId, MCMatchRule::Supported);
    guest.AnswerFiles(same);
    Settle();
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return guest.MissionsLoaded() == 1; }));
    CHECK(!dialog.IsShowing());

    // Its own gamesys.fit: named, as good as without the mission, which is called off.
    guest.AnswerFiles(ownGameSystem);
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return dialog.Text != LoadGameString(0xac, 0xfe); }));
    CHECK(dialog.IsShowing());
    CHECK_EQ(dialog.Text, std::string("These players' game data differs from yours: Guest"));
    SaveShot("data check 0 differs", ScreenHash());
    ClickOk();
    Settle();
    CHECK(!dialog.IsShowing());
    CHECK_EQ(guest.MissionsLoaded(), 1);

    // An older build (no hash, the original's first four bytes): named, and the mission loads on the host's OK.
    guest.SendRules(hostId, MCMatchRule::Supported & ~MCMatchRule::DataHashV2);
    guest.AnswerFiles(FirstFourBytes(missionFile));
    Settle();
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return dialog.Text != LoadGameString(0xac, 0xfe); }));
    CHECK(dialog.IsShowing());
    CHECK_EQ(dialog.Text, std::string("Guest is playing an older Redux HD.\nNewer match options are off, and a "
                                      "difference in their game data won't be caught."));
    SaveShot("data check 1 unchecked", ScreenHash());
    SaveWindowShot("unchecked 1 named");
    CHECK_EQ(guest.MissionsLoaded(), 1);
    ClickOk();
    CHECK(SettleUntil([&] { return guest.MissionsLoaded() == 2; }));
    CHECK(!dialog.IsShowing());

    // The map picked again: the guest was named in this room, so the mission loads without asking.
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return guest.MissionsLoaded() == 3; }));
    CHECK(!dialog.IsShowing());
    CHECK(!MCRmlDialogs::Shown());
    SaveWindowShot("unchecked 2 picked again");

    // Without the file, as before: the original's text.
    guest.SendRules(hostId, MCMatchRule::Supported);
    guest.AnswerFiles(0);
    Settle();
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return dialog.Text != LoadGameString(0xac, 0xfe); }));
    CHECK_EQ(dialog.Text, LoadGameString(0xab, 0xfe) + "Guest");
    ClickOk();
    Settle();
    CHECK_EQ(guest.MissionsLoaded(), 3);
}

/// <summary>
/// Port-only (Redux HD): the host's map check is worked out over the frames after the pick, its inquiry held until then
/// (the first of a run read every file in the pick's frame), from the parts kept while their files are the same: the
/// map picked again after the host's own data changed is asked about with the new data's hash, where the map's name
/// kept the old one.
/// </summary>
TEST_CASE_ISOLATED("game: the host's map check is worked out over frames, and a pick again sees its data changed")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Address = "127.0.0.1:29287";
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(Address);
    MCTestGuest::HostOnLan("Commander", "Data game", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);

    Guest guest;
    REQUIRE(guest.Join(*manager.DirectPlay, Address));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guest.Id()); }));
    Settle();
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest.Id()));

    constexpr std::string_view Mission = "ARENA";
    const std::string missionFile = GamePath(SavePath, Mission, ".mpk");
    const uint32_t same = MCMissionDataHash(missionFile);
    const uint32_t ownGameSystem = HashWithOwnGameSystem(missionFile);
    REQUIRE(ownGameSystem != same);
    guest.SendRules(manager.MyPlayer()->Id, MCMatchRule::Supported);
    guest.AnswerFiles(same);
    Settle();

    // The run's first check (nothing kept): held over more than a frame, then asked with the data's hash.
    MCGameContext::Current().KeptDataHashes().reset();
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(MultiPlayer()->HeldInquiry.has_value());
    MCTestGuest::Step();
    CHECK(MultiPlayer()->HeldInquiry.has_value());
    CHECK(SettleUntil([&] { return guest.MissionsLoaded() == 1; }));
    CHECK_EQ(MultiPlayer()->AskedFileHash, same);

    // The host's own gamesys.fit put in since: the same map asked about again with its data's new hash.
    const std::filesystem::path own = WriteOwnGameSystem(MCFileSystem::UserRoot());
    guest.AnswerFiles(ownGameSystem);
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return guest.MissionsLoaded() == 2; }));
    CHECK_EQ(MultiPlayer()->AskedFileHash, ownGameSystem);

    std::error_code error;
    std::filesystem::remove(own, error);
}

/// <summary>
/// Port-only (Redux HD): a newcomer whose game seats in place (MCMPMessageType::SeatsInPlace), in a room whose every
/// guest's does, is given the room as it stands alone: the placed players' teams, the tech bases, the mission (its file
/// asked of it alone, START waiting for its answer) and the points; nobody's room opens again. A newcomer without the
/// word, an earlier build's, is shown the room again with everyone, as the 1998 game's messages allow.
/// </summary>
TEST_CASE_ISOLATED("game: a newcomer whose game seats in place is given the room alone, nobody's room opening again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(NewcomersHostAddress);
    MCTestGuest::HostOnLan("Commander", "Newcomers' game", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomModel& room = GlobalLog()->Room;
    const uint32_t hostId = manager.MyPlayer()->Id;

    // Each guest's game opens its room, says it seats in place, then pings (its room up).
    const auto joinSeating = [&](Guest& guest)
    {
        for (const MCMPMessageType type :
             {MCMPMessageType::SwitchScreen, MCMPMessageType::JoinTeam, MCMPMessageType::LoadMission})
        {
            guest.Watch(type);
        }

        REQUIRE(MCTestGuest::JoinSeatingInPlace(guest, NewcomersHostAddress));
    };

    Guest ann("Ann");
    joinSeating(ann);
    CHECK(ann.Watched(MCMPMessageType::SwitchScreen).empty());
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, ann.Id()));

    // Ann on team 1 with the Clan's mechs, a mission loaded: her file asked, as every load asks.
    ann.AnswerFiles(MCMissionDataHash(GamePath(SavePath, "ARENA", ".mpk")));
    room.Assign(hostId, MCRoomModel::Team2, 0);
    room.Assign(ann.Id(), MCRoomModel::Team1, 0);
    room.SetTeamTechBase(MCRoomModel::Team1, MCRoomModel::Clan);
    room.LoadMission("ARENA");
    REQUIRE(SettleUntil([&] { return ann.MissionsLoaded() == 1 && room.CanStart; }));
    const size_t annsTeams = ann.Watched(MCMPMessageType::JoinTeam).size();

    // Cal joins: given the room alone, the two placed players' teams, his file asked and the mission loaded alone, no
    // dialog over the host's room. Ann's room doesn't open again, nor does she load the mission again. START waits for
    // Cal's place on a team.
    Guest cal("Cal");
    cal.AnswerFiles(MCMissionDataHash(GamePath(SavePath, "ARENA", ".mpk")));
    joinSeating(cal);
    REQUIRE(SettleUntil([&] { return cal.MissionsLoaded() == 1; }));
    CHECK_EQ(cal.Watched(MCMPMessageType::JoinTeam).size(), size_t{2});
    CHECK(cal.Watched(MCMPMessageType::SwitchScreen).empty());
    CHECK(ann.Watched(MCMPMessageType::SwitchScreen).empty());
    CHECK_EQ(ann.MissionsLoaded(), 1);
    CHECK_EQ(ann.Watched(MCMPMessageType::JoinTeam).size(), annsTeams);
    CHECK(!GlobalLog()->Message->IsShowing());
    CHECK(!room.CanStart);
    room.Assign(cal.Id(), MCRoomModel::Team2, 1);
    CHECK(SettleUntil([&] { return room.CanStart; }));

    // Dan's game never says it seats in place (an earlier build): once it pings, everyone is shown the room again.
    Guest dan("Dan");
    dan.Watch(MCMPMessageType::SwitchScreen);
    REQUIRE(dan.Join(*manager.DirectPlay, NewcomersHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(dan.Id()); }));
    // Each guest's own delivery: Dan's can land a frame after Ann's under load.
    CHECK(SettleUntil([&] { return !ann.Watched(MCMPMessageType::SwitchScreen).empty(); }));
    CHECK(SettleUntil([&] { return !dan.Watched(MCMPMessageType::SwitchScreen).empty(); }));

    dan.Leave();
    cal.Leave();
    ann.Leave();
    Settle();
}

namespace
{
    /// <summary>The room hosted again's test's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view AgainHostAddress = "127.0.0.1:29151";
}

/// <summary>
/// Port-only (Redux HD): a host who leaves a full room and hosts another keeps none of the first room's players in its
/// seats. Its map's file check, with the host alone in it, is done at once (no "Checking for game file" waiting for
/// players who aren't there), and a newcomer whose game seats in place is given the room alone (the first room's six
/// had every seat).
/// </summary>
TEST_CASE_ISOLATED("game: a room hosted again after a full one keeps none of its players: its map is checked at once, "
                   "a newcomer seated in place")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(AgainHostAddress);
    MCTestGuest::HostOnLan("Commander", "Full game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomModel& room = GlobalLog()->Room;

    // Five guests fill the room's six seats (each shown the room with everyone: they don't seat in place).
    std::vector<std::unique_ptr<Guest>> guests;

    for (size_t guest = 1; guest < MCRoomModel::MaxPlayers; guest++)
    {
        guests.push_back(std::make_unique<Guest>(std::format("Guest {}", guest)));
        REQUIRE(guests.back()->Join(*manager.DirectPlay, AgainHostAddress));
    }

    REQUIRE(SettleUntil(
        [&]
        {
            return std::ranges::all_of(guests, [](const std::unique_ptr<Guest>& guest)
                                       { return MCTestGuest::RoomShows(guest->Id()); });
        }));
    Settle();
    REQUIRE(std::ranges::none_of(room.Seats,
                                 [](const MCRoomModel::MCSeat& seat) { return seat.Id == MCRoomModel::NoPlayer; }));

    // The host leaves, and the guests with it; then hosts again, alone in the room.
    MCTestGuest::PressInRoom("leave");

    for (const std::unique_ptr<Guest>& guest : guests)
    {
        guest->Leave();
    }

    REQUIRE(SettleUntil(MCTestGuest::OnLan));
    MCTestGuest::HostFromLan(AgainHostAddress, "Commander", "Again game",
                             static_cast<int32_t>(MCRoomModel::MaxPlayers));
    REQUIRE(SettleUntil(MCTestGuest::InRoom));
    Settle();
    CHECK_EQ(std::ranges::count_if(room.Seats,
                                   [](const MCRoomModel::MCSeat& seat) { return seat.Id != MCRoomModel::NoPlayer; }),
             1);

    // A map: nobody else to ask, so no wait.
    room.LoadMission("ARENA");
    Settle();
    CHECK(!room.AskingFiles());
    CHECK(!GlobalLog()->Message->IsShowing());
    CHECK(MCTestGuest::DialogText().empty());

    // Cal's game seats in place: given the room alone, his file asked of him and the mission loaded, nobody's room
    // opening again.
    Guest cal("Cal");
    cal.Watch(MCMPMessageType::SwitchScreen);
    cal.AnswerFiles(MCMissionDataHash(GamePath(SavePath, "ARENA", ".mpk")));
    CHECK(MCTestGuest::JoinSeatingInPlace(cal, AgainHostAddress));
    CHECK(SettleUntil([&] { return cal.MissionsLoaded() == 1; }));
    CHECK(cal.Watched(MCMPMessageType::SwitchScreen).empty());
    cal.Leave();
    Settle();
}

namespace
{
    /// <summary>The leaving player's hole test's address.</summary>
    constexpr std::string_view HoleHostAddress = "127.0.0.1:29153";
}

/// <summary>
/// Port-only (Redux HD): a player's leaving leaves a hole in the room's seats; the players on no team are counted over
/// every seat, so START stays off while the last seat's player is on no team (its game would start with no drop slots
/// of its own), and lights once that player is placed.
/// </summary>
TEST_CASE_ISOLATED("game: after a player leaves the room, START waits for every player left to be on a team")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(HoleHostAddress);
    MCTestGuest::HostOnLan("Commander", "Hole game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomModel& room = GlobalLog()->Room;
    const uint32_t hostId = manager.MyPlayer()->Id;
    const uint32_t sameData = MCMissionDataHash(GamePath(SavePath, "ARENA", ".mpk"));
    constexpr size_t Guests = 3;
    std::vector<std::unique_ptr<Guest>> guests;

    for (size_t guest = 0; guest < Guests; guest++)
    {
        guests.push_back(std::make_unique<Guest>(std::format("Guest {}", guest), MCMatchRule::Supported));
        REQUIRE(guests.back()->Join(*manager.DirectPlay, HoleHostAddress));
        REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(guests.back()->Id()); }));
        guests.back()->AnswerFiles(sameData);
    }

    Settle();

    for (const std::unique_ptr<Guest>& guest : guests)
    {
        REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest->Id()));
    }

    // The host on team 1 and the map; the guests in seats 1-3 on no team.
    room.Assign(hostId, MCRoomModel::Team1, 0);
    room.LoadMission("ARENA");
    REQUIRE(SettleUntil([&] { return !room.AskingFiles() && !GlobalLog()->Message->IsShowing(); }));
    const auto inSeat = [&](size_t seat) -> Guest&
    {
        const auto found =
            std::ranges::find(guests, room.Seats.at(seat).Id, [](const auto& guest) { return guest->Id(); });
        REQUIRE(found != guests.end());
        return **found;
    };

    Guest& second = inSeat(2);
    Guest& last = inSeat(3);

    // Seat 1's player leaves: a hole. Seat 2's goes on team 2; seat 3's is still on no team, so START stays off.
    inSeat(1).Leave();
    REQUIRE(SettleUntil([&] { return room.Seats[1].Id == MCRoomModel::NoPlayer; }));
    room.Assign(second.Id(), MCRoomModel::Team2, 0);
    Settle();
    CHECK_EQ(room.NumUnassigned, 1);
    CHECK(!room.CanStart);

    // Placed too: START lights.
    room.Assign(last.Id(), MCRoomModel::Team2, 1);
    CHECK(SettleUntil([&] { return room.CanStart; }));
    CHECK_EQ(room.NumUnassigned, 0);

    second.Leave();
    last.Leave();
    Settle();
}

namespace
{
    /// <summary>The file checks' test's address.</summary>
    constexpr std::string_view ChecksHostAddress = "127.0.0.1:29155";
}

/// <summary>
/// Port-only (Redux HD): the host's checks of the map's file as players join in place. A player who joins during the
/// room's check is given the room once it's done, and the players who were asked are each told to load the map (none
/// were). A map changed while a newcomer's answer is on its way: that answer, about the map before, goes unheeded, and
/// the new map's check closes and is loaded by everyone. A newcomer who never answers: after a while everyone is shown
/// the room again, whose check waits for him, said; his leaving ends it.
/// </summary>
TEST_CASE_ISOLATED(
    "game: the host's file checks go on as players join in place, the map changes and a newcomer is silent")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(ChecksHostAddress);
    MCTestGuest::HostOnLan("Commander", "Checks game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    MCRoomModel& room = GlobalLog()->Room;
    MCMenuDialog& dialog = *GlobalLog()->Message;
    const uint32_t arena = MCMissionDataHash(GamePath(SavePath, "ARENA", ".mpk"));
    const uint32_t base = MCMissionDataHash(GamePath(SavePath, "CPTRBASE", ".mpk"));
    REQUIRE(arena != 0);
    REQUIRE(base != 0);
    // As a game does once the host's setup arrives: in the group the room's inquiries go to.
    const auto inGroup = [&](Guest& guest)
    { REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest.Id())); };

    Guest ann("Ann");
    ann.Watch(MCMPMessageType::SwitchScreen);
    ann.AnswerFiles(arena);
    REQUIRE(MCTestGuest::JoinSeatingInPlace(ann, ChecksHostAddress));
    inGroup(ann);

    // Ann slow to answer ARENA's check; Cal joins meanwhile (his game seats in place), then her answer comes.
    ann.HoldFileAnswers();
    room.LoadMission("ARENA");
    REQUIRE(SettleUntil([&] { return dialog.IsShowing(); }));
    Guest cal("Cal");
    cal.AnswerFiles(arena);
    REQUIRE(MCTestGuest::JoinSeatingInPlace(cal, ChecksHostAddress, false));
    ann.ReleaseFileAnswers();

    // Ann is told to load it (alone: Cal wasn't asked), and Cal is given the room, its map loaded.
    CHECK(SettleUntil([&] { return ann.MissionsLoaded() == 1 && cal.MissionsLoaded() == 1; }));
    CHECK(MCTestGuest::RoomShows(cal.Id()));
    CHECK(!dialog.IsShowing());
    inGroup(cal);

    // Dan joins, slow to answer ARENA's check of him alone; CAPTURE BASE is chosen meanwhile. His answer about ARENA
    // goes unheeded, the new map's check closes once he answers it, and everyone loads it.
    Guest dan("Dan");
    dan.HoldFileAnswers();
    REQUIRE(MCTestGuest::JoinSeatingInPlace(dan, ChecksHostAddress));
    inGroup(dan);
    REQUIRE(room.AskingFiles());
    ann.AnswerFiles(base);
    cal.AnswerFiles(base);
    dan.AnswerFiles(base);
    room.LoadMission("CPTRBASE");
    REQUIRE(SettleUntil([&] { return dialog.IsShowing(); }));
    Settle();
    dan.ReleaseFileAnswers();
    // The loads go to everyone as the dialog closes: each guest's comes on its own.
    CHECK(SettleUntil(
        [&]
        {
            return dan.MissionsLoaded() == 1 && ann.MissionsLoaded() == 2 && cal.MissionsLoaded() == 2 &&
                   !dialog.IsShowing();
        }));
    CHECK(MCTestGuest::DialogText().empty());
    CHECK(!room.AskingFiles());
    CHECK(ann.Watched(MCMPMessageType::SwitchScreen).empty());

    // Eve never answers: in a while everyone is shown the room again, the check of everyone waiting for her, said.
    Guest eve("Eve");
    eve.HoldFileAnswers();
    REQUIRE(MCTestGuest::JoinSeatingInPlace(eve, ChecksHostAddress));
    inGroup(eve);
    CHECK(SettleUntil([&] { return !ann.Watched(MCMPMessageType::SwitchScreen).empty() && dialog.IsShowing(); }));
    CHECK_EQ(dialog.Text, LoadGameString(0xac, 0xfe));

    // She leaves: the check goes on without her, done.
    eve.Leave();
    CHECK(SettleUntil([&] { return !dialog.IsShowing() && !room.AskingFiles(); }));

    dan.Leave();
    cal.Leave();
    ann.Leave();
    Settle();
}

namespace
{
    /// <summary>The seating guest's test's host's port.</summary>
    constexpr std::string_view SeatingGuestHostPort = "29017";
}

/// <summary>
/// Port-only (Redux HD): a guest's game tells its host, as its room opens, that it seats a player who joins after it
/// (MCMPMessageType::SeatsInPlace), and does (MCRoomModel::WatchRoom): the newcomer shows in its room on no team with no
/// word from the host, nor its room opened again; the host's team for the newcomer is taken, and the newcomer's leaving
/// empties its seat.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN guest seats a player who joins after it, its own room not opened again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    Host bob;
    REQUIRE(bob.Open(SeatingGuestHostPort, "Bob", "Open Seats"));
    MCTestGuest::JoinFromLan(SeatingGuestHostPort, "Ann");
    const uint32_t ann = MultiPlayer()->SessionManager->MyPlayerID;
    bob.SendNumbers(ann, {bob.Id(), ann});
    REQUIRE(SettleUntil([&bob] { return MultiPlayer()->SessionManager->ServerID == bob.Id(); }));
    CHECK(SettleUntil([&] { return bob.SeatingGuests().contains(ann); }));

    const auto inPool = [](const std::string& name)
    {
        return RoomShowsThat([&name](const MCRoomScreen::MCSeen& now)
                             { return std::ranges::find(now.Pool, name) != now.Pool.end(); });
    };

    // Cal joins Bob's room: Ann's game seats him itself, on no team, once Bob numbers him.
    Guest cal("Cal");
    REQUIRE(
        cal.Join(*MultiPlayer()->SessionManager->DirectPlay, std::format("127.0.0.1:{}", SeatingGuestHostPort), false));
    bob.SendNumbers(ann, {bob.Id(), ann, cal.Id()});
    REQUIRE(SettleUntil([&] { return inPool("Cal"); }));

    // Bob puts Cal on team 1: Ann's room shows him there.
    bob.SendJoinTeam(ann, cal.Id(), MCRoomModel::Team1, 0);
    CHECK(SettleUntil(
        []
        {
            return RoomShowsThat([](const MCRoomScreen::MCSeen& now)
                                 { return !now.Team1.empty() && now.Team1[0] == "Cal"; });
        }));

    // Cal leaves: his seat empties.
    cal.Leave();
    CHECK(SettleUntil(
        []
        {
            return RoomShowsThat(
                [](const MCRoomScreen::MCSeen& now)
                {
                    return std::ranges::find(now.Team1, std::string("Cal")) == now.Team1.end() &&
                           std::ranges::find(now.Pool, std::string("Cal")) == now.Pool.end();
                });
        }));

    // Dan joins, and Bob puts him on team 2 as soon as Ann's game knows him, before her room's tick has seated him:
    // her room seats him on the move, on team 2.
    const auto onTeam2 = [](const std::string& name, size_t slot)
    {
        return RoomShowsThat([&name, slot](const MCRoomScreen::MCSeen& now)
                             { return now.Team2.size() > slot && now.Team2[slot] == name; });
    };

    const std::string address = std::format("127.0.0.1:{}", SeatingGuestHostPort);
    Guest dan("Dan");
    REQUIRE(dan.Join(*MultiPlayer()->SessionManager->DirectPlay, address, false));
    REQUIRE(SettleUntil([&] { return MultiPlayer()->SessionManager->GetPlayer(dan.Id()) != nullptr; }));
    bob.SendJoinTeam(ann, dan.Id(), MCRoomModel::Team2, 0);
    CHECK(SettleUntil([&] { return onTeam2("Dan", 0); }));

    // Eve's move goes as she joins, before Ann's game knows her: kept until Ann's room seats her, then made.
    Guest eve("Eve");
    REQUIRE(eve.Join(*MultiPlayer()->SessionManager->DirectPlay, address, false));
    bob.SendJoinTeam(ann, eve.Id(), MCRoomModel::Team2, 1);
    CHECK(SettleUntil([&] { return onTeam2("Eve", 1); }));
    CHECK(GlobalLog()->Room.HeldMoves.empty());

    dan.Leave();
    eve.Leave();
    bob.Close();
    Settle();
}

namespace
{
    /// <summary>The menus' test's loopback address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view MenuHostAddress = "127.0.0.1:28893";
    /// <summary>The room's test's.</summary>
    constexpr std::string_view RoomHostAddress = "127.0.0.1:28923";
    /// <summary>The room's joiners' test's.</summary>
    constexpr std::string_view JoinHostAddress = "127.0.0.1:28925";
    /// <summary>The room's messages' test's (28929 is LobbyUpdateTests' refused guest's).</summary>
    constexpr std::string_view MessagesHostAddress = "127.0.0.1:29009";

}

/// <summary>
/// The menus' way into a LAN game (the personal build): MULTIPLAYER opens the LAN games over TCP/IP with no question
/// (the original's connection screen and its "IPX or TCP?" are gone); their CANCEL goes back to the main menu. Hosting
/// goes straight into the room (the session screen, no ready room), the host alone in it, and its EXIT leaves the game
/// for the games again.
/// </summary>
TEST_CASE_ISOLATED("game: MULTIPLAYER opens the LAN games, and CANCEL goes back a step")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    CHECK(MCTestGuest::OnLan());
    CHECK(MCTestGuest::DialogText().empty());
    CHECK(MultiPlayer()->SessionManager->CurrentConnection == MCNetProtocol::TcpIp);

    // The games' CANCEL: MULTIPLAYER again; its BACK: the main menu, the multiplayer object gone.
    MCGamesScreen& lanScreen = *MCTestGuest::Games(MCGamesWhere::Lan);
    lanScreen.Back();
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnAccess));
    CHECK(MultiPlayer() != nullptr);
    MCTestGuest::ClickOn(MCMainPanel::Multiplayer, "back");
    REQUIRE(MCTestGuest::SettleUntil(MCTestGuest::OnMainMenu));
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK(MultiPlayer() == nullptr);

    // Hosting from the games: the room, the host alone in it, whose EXIT leaves the game and lists the games again.
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(MenuHostAddress);
    MCTestGuest::HostOnLan("Commander", "Menu game", 2);
    Settle();
    REQUIRE(manager.CurrentSession() != nullptr);
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    CHECK(RoomScreenShown());
    CHECK(MCTestGuest::RoomShows(manager.MyPlayer()->Id));
    CHECK(!GlobalLog()->Room.CanStart);
    CHECK(GlobalLog()->Room.HostControls);
    SaveShot("menus 0 host alone", ScreenHash());
    // A mission loaded with nobody else in the room: its file check is done at once (nobody to answer).
    GlobalLog()->Room.LoadMission("ARENA");
    REQUIRE(SettleUntil([] { return !GlobalLog()->Message->IsShowing(); }));
    CHECK(GlobalLog()->Room.HostControls);
    MCTestGuest::PressInRoom("leave");
    CHECK(MCTestGuest::OnLan());
    CHECK(!RoomScreenShown());
    CHECK(manager.CurrentSession() == nullptr);
    CHECK(manager.CurrentConnection == MCNetProtocol::TcpIp);
    CHECK_EQ(lanScreen.PlayerName(), "Commander");
}

/// <summary>
/// The room (the personal build): a LAN game's host waits in the session screen; a player who joins is shown the room
/// once its game is up (it pinged) with the host's picks as they stand: the teams, the tech bases, the points and the
/// mission, every player asked for its file again; one who leaves is taken off every screen and out of the host's word
/// on the players' rules, and the room goes on; START closes the room.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN room takes players until START, the host's picks kept as they join and leave")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(RoomHostAddress);
    // MULTIPLAYER opens the LAN games (the personal build).
    MCTestGuest::HostOnLan("Commander", "Room game", 6);
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    MCMenuDialog& dialog = *GlobalLog()->Message;
    const uint32_t hostId = manager.MyPlayer()->Id;
    constexpr std::string_view Mission = "ARENA";
    const uint32_t sameData = MCMissionDataHash(GamePath(SavePath, Mission, ".mpk"));
    REQUIRE(sameData != 0);
    const auto openToPlayers = [&manager]
    { return (manager.CurrentSession()->SessionDesc.dwFlags & DPSESSION_NEWPLAYERSDISABLED) == 0; };
    CHECK(openToPlayers());

    // ANN joins and is shown the room; the host picks the teams, Inner Sphere for team 2, the mission and the points.
    // (Their joins say their rules, as this build's do, so the host knows them before it asks for the mission's file.)
    Guest ann("ANN", MCMatchRule::Supported);
    REQUIRE(ann.Join(*manager.DirectPlay, RoomHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ann.Id()) && ann.SessionScreens() == 1; }));
    // The guest's game joins the group the inquiries go to as the host's setup arrives; the test's guest doesn't.
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, ann.Id()));
    ann.AnswerFiles(sameData);
    GlobalLog()->Room.AssignPlayer(hostId, 1, 0, false);
    GlobalLog()->Room.AssignPlayer(ann.Id(), 2, 0, false);
    GlobalLog()->Room.SetTeamTechBase(2, 1);
    GlobalLog()->Room.LoadMission(Mission);
    REQUIRE(SettleUntil([&] { return ann.MissionsLoaded() == 1 && !dialog.IsShowing(); }));
    GlobalLog()->Room.SetTeam1RP(12000);
    GlobalLog()->Room.SetTeam2RP(9000);
    Settle();
    CHECK(GlobalLog()->Room.CanStart);

    // CAL joins: not shown while its game is on its way (and START waits for it), then shown the room as it stands.
    Guest cal("CAL", MCMatchRule::Supported);
    REQUIRE(cal.Join(*manager.DirectPlay, RoomHostAddress, false));
    Settle();
    CHECK(!MCTestGuest::RoomShows(cal.Id()));
    CHECK(!GlobalLog()->Room.CanStart);
    CHECK_EQ(ann.SessionScreens(), 1);
    REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, cal.Id()));
    cal.AnswerFiles(sameData);
    cal.Ping();
    REQUIRE(SettleUntil(
        [&]
        {
            const std::shared_ptr<MCFidpPlayer> player = manager.GetPlayer(cal.Id());
            return player != nullptr && player->HeardPing;
        }));
    const uint32_t pinged = MCPort::Milliseconds();
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(cal.Id()) && cal.SessionScreens() == 1; }));
    // Shown as its game is up: on the host's next look (twice a second), not its wait for a game that never says so.
    CHECK(MCPort::Milliseconds() - pinged < 1000);
    // The room and the mission go to ANN again as well: on its own link, so not always by the time CAL has its (under
    // a loaded machine ANN's came a frame later: the suite's 12 jobs failed here one run in a few).
    REQUIRE(SettleUntil([&] { return cal.MissionsLoaded() == 1 && ann.MissionsLoaded() == 2 && !dialog.IsShowing(); }));
    CHECK_EQ(ann.SessionScreens(), 2);
    CHECK_EQ(ann.MissionsLoaded(), 2);
    CHECK(GlobalLog()->Room.Team1Players[0] == hostId);
    CHECK(GlobalLog()->Room.Team2Players[0] == ann.Id());
    CHECK_EQ(GlobalLog()->Room.Team1TechBase, 1);
    CHECK_EQ(GlobalLog()->Room.Team2TechBase, 1);
    CHECK_EQ(GlobalLog()->Room.PointsText[0], "12000");
    CHECK_EQ(GlobalLog()->Room.PointsText[1], "9000");
    CHECK(!GlobalLog()->Room.MissionFile.empty());
    SaveShot("room 0 a player joined", ScreenHash());

    // CAL unpicked holds START; on team 2 it lights.
    CHECK(!GlobalLog()->Room.CanStart);
    GlobalLog()->Room.AssignPlayer(cal.Id(), 2, 1, false);
    CHECK(GlobalLog()->Room.CanStart);

    // ANN leaves: taken off the screen, the room goes on with CAL on team 2 (no "has left the game").
    ann.Leave();
    REQUIRE(SettleUntil([&] { return !MCTestGuest::RoomShows(ann.Id()); }));
    Settle();
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Room());
    CHECK(!dialog.IsShowing());
    CHECK(GlobalLog()->Room.Team2Players[0] == MCRoomModel::NoPlayer);
    CHECK(GlobalLog()->Room.Team2Players[1] == cal.Id());
    CHECK(GlobalLog()->Room.CanStart);
    CHECK(openToPlayers());
    SaveShot("room 1 a player left", ScreenHash());

    // DAN joins, and leaves before it answers for the mission's file (the test's guest is never asked: it isn't in the
    // group the inquiries go to): the answers go on without it, and the others get the mission.
    Guest dan("DAN", MCMatchRule::Supported);
    REQUIRE(dan.Join(*manager.DirectPlay, RoomHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(dan.Id()) && dialog.IsShowing(); }));
    // The host's word on every player's rules names the players in the room, not ANN, who left.
    REQUIRE(SettleUntil([&] { return dan.PlayersRules().has_value(); }));
    const MCMPPlayersRulesMessage said = *dan.PlayersRules();
    const auto named = [&said](uint32_t id)
    {
        return std::ranges::any_of(std::span(said.Players).first(said.Count),
                                   [id](const MCMPPlayersRulesMessage::Said& player) { return player.PlayerId == id; });
    };

    CHECK_EQ(said.Count, 3);
    CHECK(named(hostId));
    CHECK(named(cal.Id()));
    CHECK(named(dan.Id()));
    CHECK(!named(ann.Id()));
    Settle();
    CHECK(dialog.IsShowing());
    const int32_t calMissions = cal.MissionsLoaded();
    dan.Leave();
    REQUIRE(SettleUntil([&] { return !dialog.IsShowing() && cal.MissionsLoaded() == calMissions + 1; }));
    CHECK(!MCTestGuest::RoomShows(dan.Id()));
    CHECK(!GlobalLog()->Room.MissionFile.empty());
    CHECK(GlobalLog()->Room.Team2Players[1] == cal.Id());
    CHECK(GlobalLog()->Room.CanStart);

    // START closes the room.
    MCTestGuest::PressInRoom("begin");
    CHECK(MCMenuScreens::Top() != MCMenuScreens::Room());
    CHECK(manager.SessionLocked());
    CHECK(!openToPlayers());
}

/// <summary>
/// The room's messages (the personal build): what a LAN room's host sends its guests goes out in the same order and
/// bytes as the 1998 session screen sent them before the room's logic left it (SPEC-menus.md's stage 9, step 2), as
/// older builds and MCX.EXE read every byte: a join and the room shown, the host's picks (the teams, a tech base, the
/// mission, the points) and its options, a second guest shown the room and the first shown it again, a joiner refused
/// at the door (nobody told), a guest leaving, and START.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN room's host sends its guests the same messages in the same order as the room goes")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(MessagesHostAddress);
    // The session's ids where no message's other bytes look like one (as CheckRecorded reads them).
    MCDirectPlay::SetIdsHighWordForTests(MCTestGuest::RecordedIdsHighWord);
    MCTestGuest::HostOnLan("Commander", "Messages' game", 6);
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    const MCMenuDialog& dialog = *GlobalLog()->Message;
    const uint32_t hostId = manager.MyPlayer()->Id;
    constexpr std::string_view Mission = "ARENA";
    const uint32_t sameData = MCMissionDataHash(GamePath(SavePath, Mission, ".mpk"));
    REQUIRE(sameData != 0);
    constexpr size_t WeatherRow = 1;
    const auto received = [](Guest& guest, MCMPMessageType type)
    { return std::ranges::count(MCTestGuest::RecordedTypes(guest.Recorded()), static_cast<uint16_t>(type)); };

    // ANN joins and is shown the room; the host picks the teams, Inner Sphere for team 2, the mission and the points.
    Guest ann("ANN", MCMatchRule::Supported);
    ann.RecordAll();
    REQUIRE(ann.Join(*manager.DirectPlay, MessagesHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ann.Id()) && ann.SessionScreens() == 1; }));
    REQUIRE(manager.AddPlayerToGroup(game.AllPlayerGroupID, ann.Id()));
    ann.AnswerFiles(sameData);
    GlobalLog()->Room.AssignPlayer(hostId, 1, 0, false);
    GlobalLog()->Room.AssignPlayer(ann.Id(), 2, 0, false);
    GlobalLog()->Room.SetTeamTechBase(2, 1);
    GlobalLog()->Room.LoadMission(Mission);
    REQUIRE(SettleUntil([&] { return ann.MissionsLoaded() == 1 && !dialog.IsShowing(); }));
    GlobalLog()->Room.SetTeam1RP(12000);
    GlobalLog()->Room.SetTeam2RP(9000);
    REQUIRE(SettleUntil([&] { return received(ann, MCMPMessageType::RPUpdate) > 0; }));
    Settle();

    // The host's options: rain.
    MatchOptionRows()[WeatherRow].Changed(static_cast<int32_t>(MCWeatherKind::Rain));
    REQUIRE(SettleUntil(
        [&]
        {
            const std::optional<MCMPMatchOptionsMessage> sent = ann.MatchOptions();
            return sent.has_value() && sent->Weather == static_cast<int8_t>(MCWeatherKind::Rain);
        }));
    Settle();

    // CAL joins, its game on its way; once it's up, it's shown the room as it stands, and ANN is shown it again. CAL
    // goes on team 2.
    Guest cal("CAL", MCMatchRule::Supported);
    cal.RecordAll();
    REQUIRE(cal.Join(*manager.DirectPlay, MessagesHostAddress, false));
    Settle();
    REQUIRE(manager.AddPlayerToGroup(game.AllPlayerGroupID, cal.Id()));
    cal.AnswerFiles(sameData);
    cal.Ping();
    REQUIRE(SettleUntil([&] { return cal.MissionsLoaded() == 1 && ann.MissionsLoaded() == 2 && !dialog.IsShowing(); }));
    GlobalLog()->Room.AssignPlayer(cal.Id(), 2, 1, false);
    Settle();

    // An older build's join, which says nothing of its rules, is refused at the door for the rain: nobody is told.
    Guest old("OLD");
    CHECK(!old.Join(*manager.DirectPlay, MessagesHostAddress));
    Settle();

    // CAL leaves, and START.
    cal.Leave();
    REQUIRE(SettleUntil([&] { return !MCTestGuest::RoomShows(cal.Id()); }));
    Settle();
    MCTestGuest::PressInRoom("begin");
    Settle();
    Settle();

    const std::array ids = {MCTestGuest::MCNamedId{hostId, "HOST"}, MCTestGuest::MCNamedId{ann.Id(), "ANN"},
                            MCTestGuest::MCNamedId{cal.Id(), "CAL"}};
    // As the 1998 session screen sent them (recorded from it before the move; the same in every run), but for the
    // departure notice's mark after its NUL (Port-only, MCChatKind: without it, Ann's digest was 0x51131235166865e5),
    // and the mission's file asked (37) once the host's own hash of it is worked out (port-only, Redux HD: over the
    // frames after the pick, so after the tech bases sent in the pick's frame; 1998 asked in that frame). Port-only
    // (Redux HD): each game's match features after the rules (MCMatchFeature: the join card's 4th word, the players'
    // rules' (50) and the match options' (49) tails; before them, Ann's 0xe78ded3dcd9a0507 and Cal's 0x0edd1cbaad69d026;
    // with the host's features 0x3, before ComputerUnits and ManyUnits, Ann's 0x06a6ac1ad2a0dc99 and Cal's
    // 0xad81db96b88e025b; with 0xf, before Renegades, Ann's 0x383ad91e29d10c23 and Cal's 0xb1b1e0f2bf4f5a00; with 0x1f,
    // before MoreUnits, AlliedSide, WeatherPlay and NightLights, Ann's 0xfc656ca82f742c99 and Cal's 0xfc55fce774e5e5b9;
    // with 0x3f, MoreUnits alone, Ann's 0x50c6c0cdc3dfb169 and Cal's 0xbb281b5b344af237; with 0x5f, AlliedSide alone,
    // Ann's 0xdbc6192c80e88e11 and Cal's 0xf384604213ee9c6d; with 0x19f, WeatherPlay and NightLights alone, Ann's
    // 0x62c3e1ab3e59e6c3 and Cal's 0x5c1a5de9fff5dbd4; with 0x1ff, before Coop, Ann's 0xfe31f01cc5f0b9e1 and Cal's
    // 0xc4859c960eda00cf).
    constexpr std::array<uint16_t, 47> AnnTypes = {2,  3,  3,  3,  50, 16, 42, 49, 44, 44, 7,  7,  41, 7,   41, 43,
                                                   43, 37, 39, 43, 43, 43, 43, 49, 3,  50, 7,  42, 49, 41,  41, 44,
                                                   44, 43, 43, 37, 39, 43, 43, 7,  41, 33, 33, 5,  13, 260, 40};
    constexpr uint64_t AnnDigest = 0x042a8998fa1a5da1ull;
    constexpr std::array<uint16_t, 21> CalTypes = {2,  3,  3,  3,  50, 16, 7,  42, 49, 41, 41,
                                                   44, 44, 43, 43, 37, 39, 43, 43, 7,  41};
    constexpr uint64_t CalDigest = 0x859753926ff3d6c1ull;
    MCTestGuest::CheckRecorded(ann, ids, hostId, ann.Instance(), AnnTypes, AnnDigest);
    MCTestGuest::CheckRecorded(cal, ids, hostId, ann.Instance(), CalTypes, CalDigest);
}

namespace
{
    /// <summary>The points-before-START test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view PointsHostAddress = "127.0.0.1:29238";
}

/// <summary>
/// Port-only (Redux HD): the room starts from where its points are typed: the host's last change, made within the
/// room's tick (half a second) of BEGIN PLANNING, reaches its guests before START, so every game starts with it (the
/// tick stops at START, and the change never went).
/// </summary>
TEST_CASE_ISOLATED("game: START sends the host's last points change first, though the room's tick hasn't")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(PointsHostAddress);
    MCTestGuest::HostOnLan("Commander", "Points game", 6);
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    const MCMenuDialog& dialog = *GlobalLog()->Message;
    constexpr std::string_view Mission = "ARENA";
    const uint32_t sameData = MCMissionDataHash(GamePath(SavePath, Mission, ".mpk"));
    REQUIRE(sameData != 0);

    // ANN on team 2, the host on team 1, the mission loaded on both.
    Guest ann("ANN", MCMatchRule::Supported);
    REQUIRE(ann.Join(*manager.DirectPlay, PointsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(ann.Id()) && ann.SessionScreens() == 1; }));
    REQUIRE(manager.AddPlayerToGroup(game.AllPlayerGroupID, ann.Id()));
    ann.AnswerFiles(sameData);
    GlobalLog()->Room.AssignPlayer(manager.MyPlayer()->Id, 1, 0, false);
    GlobalLog()->Room.AssignPlayer(ann.Id(), 2, 0, false);
    GlobalLog()->Room.LoadMission(Mission);
    REQUIRE(SettleUntil([&] { return ann.MissionsLoaded() == 1 && !dialog.IsShowing(); }));
    Settle();

    // Team 1's points changed, and BEGIN PLANNING at once, before the room's next tick.
    constexpr int32_t LastPoints = 123'000;
    constexpr int32_t TeamOne = 1;
    const auto start = static_cast<uint16_t>(MCMPMessageType::Start);
    ann.RecordAll();
    GlobalLog()->Room.SetTeam1RP(LastPoints);
    MCTestGuest::PressInRoom("begin");
    REQUIRE(SettleUntil([&] { return std::ranges::contains(MCTestGuest::RecordedTypes(ann.Recorded()), start); }));

    const std::vector<std::vector<uint8_t>> recorded = ann.Recorded();
    const auto started =
        std::ranges::find_if(recorded, [&](const std::vector<uint8_t>& message)
                             { return ReadLinkupMessage<MCFIMessageHeader>(message).Type() == start; });
    const bool pointsFirst = std::any_of(recorded.begin(), started,
                                         [](const std::vector<uint8_t>& message)
                                         {
                                             if (ReadLinkupMessage<MCFIMessageHeader>(message).Type() !=
                                                     static_cast<uint16_t>(MCMPMessageType::RPUpdate) ||
                                                 message.size() < sizeof(MCMPTwoLongMessage))
                                             {
                                                 return false;
                                             }

                                             const MCMPTwoLongMessage points =
                                                 ReadLinkupMessage<MCMPTwoLongMessage>(message);
                                             return points.Value1 == LastPoints && points.Value2 == TeamOne;
                                         });
    CHECK(pointsFirst);
}

/// <summary>
/// The room's joiners (the personal build), checked at the door: this build's join says its rules, so the host knows
/// them before the player is made. Before the host chooses anything a game joins whatever it lacks, the option it lacks
/// held for it ("TELL ... TO UPGRADE."); an older build's join (release 1's, upstream's) says nothing, and its rules
/// come once it is in, if ever. The room plays the host's choice at the latest version every game in it plays (night
/// at version 1 with release 1's game in the room), and a joiner that can't play that value at that version is refused
/// before it is in the room, its game told which and the host's chat saying so, the room never showing it or telling
/// anyone it left: a game whose night is a version behind, for night (not dusk, the same at every version); an older
/// build's join for every option chosen (it can't say what it has). A game that keeps an earlier version's play joins
/// a room at it. An option the room doesn't play (held for a player in it) refuses no one.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN room refuses at the door a joiner whose game can't play a value the host chose")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(JoinHostAddress);
    // MULTIPLAYER opens the LAN games (the personal build).
    MCTestGuest::HostOnLan("Commander", "Joiners' game", 6);
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    MCLogChat& chat = *GlobalLog()->Chat;
    const uint32_t hostId = manager.MyPlayer()->Id;
    constexpr uint32_t WithoutArtillery = MCMatchRule::Supported & ~MCMatchRule::NoArtillery;
    // A game whose night is a version behind this build's: its sight, without the lights.
    constexpr uint32_t NightBehind = MCMatchRule::Supported & ~MCMatchRule::NightLights;
    // The chat's last line, its spaces and the breaks its history wraps it at left out.
    const auto squeezed = [](std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return c <= ' '; });
        return text;
    };

    const auto lastLine = [&chat, &squeezed]
    { return squeezed(chat.Lines.empty() ? std::string() : chat.Lines.back().Text); };
    const auto players = [&manager] { return manager.GetPlayers(nullptr).size(); };
    // What a guest was last sent: the time of day it plays, and whether with the night's lights.
    const auto sentTime = [](Guest& guest, MCTimeOfDay time, bool lights)
    {
        const std::optional<MCMPMatchOptionsMessage> sent = guest.MatchOptions();
        return sent.has_value() && sent->TimeOfDay == static_cast<int8_t>(time) &&
               ((sent->Rules & MCMatchRule::NightLights) != 0) == lights;
    };

    const auto choose = [&game](MCMatchOptions options)
    {
        game.MatchOptions = options;
        game.SendMatchOptions();
    };

    // ANN joins before the host has chosen anything, its game without ARTILLERY: let in, its rules known from its join
    // (its game never sends them here). EVE's is release 1's, whose join says nothing: let in, and its rules known
    // once its game says them in the room. ARTILLERY is held for ANN; TIME OF DAY isn't (release 1 plays night's first
    // version).
    Guest ann("ANN", WithoutArtillery);
    REQUIRE(ann.Join(*manager.DirectPlay, JoinHostAddress));
    REQUIRE(SettleUntil([&] { return manager.GetPlayer(ann.Id()) != nullptr; }));
    CHECK(game.PlayersWithout(MCMatchRule::NoArtillery) == std::vector{ann.Id()});
    CHECK(game.PlayersWithout(WithoutArtillery).empty());
    Guest eve("EVE");
    REQUIRE(eve.Join(*manager.DirectPlay, JoinHostAddress));
    // Both shown the room with their games up: a slow machine hears EVE's ping a frame after ANN's, and showing the room
    // again for it after the click below would put the screen back on its chat tab.
    REQUIRE(
        SettleUntil([&] { return MCTestGuest::RoomShowsReady(ann.Id()) && MCTestGuest::RoomShowsReady(eve.Id()); }));
    CHECK(game.PlayersWithout(MCMatchRule::WeatherRules) == std::vector{eve.Id()});
    eve.SendRules(hostId, MCTestGuest::ReleaseOneRules);
    REQUIRE(SettleUntil([&] { return game.PlayersWithout(MCMatchRule::WeatherRules).empty(); }));
    CHECK(game.PlayersWithout(MCMatchRule::NightLights) == std::vector{eve.Id()});
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    const MCMatchOptionsWindow& window = *MatchOptionsWindow();
    CHECK(!window.Seen(TimeRow).Held);
    CHECK(!window.Seen(WeatherRow).Held);
    CHECK(window.Seen(ArtilleryRow).Held);
    CHECK_EQ(window.Seen(ArtilleryRow).Line, std::string("Tell ANN to upgrade."));
    MatchOptionsWindow()->PressDone();
    Settle();

    // The host chooses night: played at version 1 (no lights). FAY's game, this build's, keeps version 1's play: let in.
    choose(MCMatchOptions{.TimeOfDay = MCTimeOfDay::Night});
    REQUIRE(SettleUntil([&] { return sentTime(eve, MCTimeOfDay::Night, false); }));
    Guest fay("FAY", MCMatchRule::Supported);
    REQUIRE(fay.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK(fay.Refusal().empty());
    REQUIRE(SettleUntil([&] { return sentTime(fay, MCTimeOfDay::Night, false); }));

    // EVE and FAY leave: the room plays night at version 2. The host chooses snow too, and ARTILLERY OFF, held for ANN.
    eve.Leave();
    fay.Leave();
    REQUIRE(SettleUntil([&] { return !MCTestGuest::RoomShows(eve.Id()) && !MCTestGuest::RoomShows(fay.Id()); }));
    choose(MCMatchOptions{
        .Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Night, .Rules = MCMatchRule::NoArtillery});
    const auto annPlays = [&]
    {
        const std::optional<MCMPMatchOptionsMessage> sent = ann.MatchOptions();
        return sentTime(ann, MCTimeOfDay::Night, true) && sent->Weather == static_cast<int8_t>(MCWeatherKind::Snow) &&
               (sent->Rules & MCMatchRule::NoArtillery) == 0;
    };

    REQUIRE(SettleUntil(annPlays));
    const int32_t annScreens = ann.SessionScreens();
    const size_t linesBefore = chat.Lines.size();
    const size_t inRoom = players();

    // BOB's night is a version behind: refused at the door, told why, never in the room; the room plays what it did
    // and shows itself to no one again.
    Guest bob("BOB", NightBehind);
    CHECK(!bob.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK_EQ(bob.Refusal(), std::string("TIME OF DAY"));
    Settle();
    CHECK_EQ(players(), inRoom);
    CHECK_EQ(lastLine(), squeezed("BOB can't join: this match's TIME OF DAY needs a newer Redux HD."));
    CHECK_EQ(chat.Lines.size(), linesBefore + 1);
    CHECK_EQ(ann.SessionScreens(), annScreens);
    CHECK(annPlays());

    // CAL's is an older build's, whose join says nothing: it counts as having neither option.
    Guest cal("CAL");
    CHECK(!cal.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK_EQ(cal.Refusal(), std::string("WEATHER AND TIME OF DAY"));
    Settle();
    CHECK_EQ(players(), inRoom);
    CHECK_EQ(lastLine(), squeezed("CAL can't join: this match's WEATHER and TIME OF DAY need Redux HD."));
    SaveWindowShot("door 1 refused");

    // At dusk, the same at every version, GUS's game (its night a version behind, as BOB's) is let in; the host's
    // night then plays at version 1.
    choose(MCMatchOptions{
        .Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Dusk, .Rules = MCMatchRule::NoArtillery});
    REQUIRE(SettleUntil([&] { return sentTime(ann, MCTimeOfDay::Dusk, true); }));
    Guest gus("GUS", NightBehind);
    REQUIRE(gus.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK(gus.Refusal().empty());
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(gus.Id()) && sentTime(gus, MCTimeOfDay::Dusk, false); }));
    choose(MCMatchOptions{
        .Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Night, .Rules = MCMatchRule::NoArtillery});
    REQUIRE(SettleUntil([&] { return sentTime(ann, MCTimeOfDay::Night, false); }));

    // DAN's game lacks ARTILLERY too, which the room doesn't play (it is held for ANN): let in and shown the room, its
    // options with it, the picks kept.
    GlobalLog()->Room.AssignPlayer(ann.Id(), 2, 0, false);
    Guest dan("DAN", WithoutArtillery);
    REQUIRE(dan.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK(dan.Refusal().empty());
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(dan.Id()) && sentTime(dan, MCTimeOfDay::Night, false); }));
    CHECK(GlobalLog()->Room.Team2Players[0] == ann.Id());
    CHECK_EQ(window.Seen(ArtilleryRow).Line, std::string("Tell ANN and DAN to upgrade."));

    // Port-only (hotfix 0.8.1; you: "Then the room has a chance to change and re invite"): the host sets every row back,
    // and CAL's game, refused before, comes in.
    choose(MCMatchOptions{});
    Settle();
    Guest calAgain("CAL");
    REQUIRE(calAgain.Join(*manager.DirectPlay, JoinHostAddress));
    CHECK(calAgain.Refusal().empty());
    CHECK(SettleUntil([&] { return MCTestGuest::RoomShows(calAgain.Id()); }));
}

namespace
{
    /// <summary>The map needs test's port, its map (made for it) and the ordinary map it copies.</summary>
    constexpr std::string_view NeedsHostAddress = "127.0.0.1:29043";
    constexpr std::string_view NeedsMission = "ZZNEEDS";
    constexpr std::string_view PlainMission = "CPTRBASE";

    /// <summary>The room packet's block of its match facts, which its needs and settings join.</summary>
    constexpr std::string_view MultiplayerBlock = "[Multiplayer]";

    /// <summary><paramref name="text"/> with <paramref name="inserted"/> right after its <paramref name="after"/>.</summary>
    void InsertAfter(std::string& text, std::string_view after, std::string_view inserted)
    {
        const size_t at = text.find(after);
        REQUIRE(at != std::string::npos);
        text.insert(at + after.size(), inserted);
    }

    /// <summary>
    /// Room packet <paramref name="file"/> written for a test as a copy of <paramref name="from"/>, its facts (packet 0)
    /// as <paramref name="edit"/> makes them, or its [Multiplayer] block saying <c>Needs = </c><paramref name="needs"/>;
    /// taken away as the test ends.
    /// </summary>
    class MCNeedsMap
    {
    public:
        MCNeedsMap(std::string_view from, std::string_view file, std::string_view needs)
            : MCNeedsMap(
                  from, file, [needs](std::string& facts)
                  { InsertAfter(facts, MultiplayerBlock, std::format("\r\nst {} = \"{}\"", MCMatchNeedsKey, needs)); })
        {
        }

        MCNeedsMap(std::string_view from, std::string_view file, const std::function<void(std::string&)>& edit)
            : _Path(GamePath(SavePath, file, MCMatchMapExtension))
        {
            MCPacketFile in;
            REQUIRE_EQ(in.Open(GamePath(SavePath, from, MCMatchMapExtension)), 0);
            std::vector<std::vector<uint8_t>> packets;

            for (int32_t packet = 0; packet < in.GetNumPackets(); ++packet)
            {
                REQUIRE_EQ(in.SeekPacket(packet), 0);
                std::vector<uint8_t> bytes(static_cast<size_t>(in.GetPacketSize()));
                REQUIRE_EQ(in.Read(bytes), static_cast<int32_t>(bytes.size()));
                packets.push_back(std::move(bytes));
            }

            in.Close();
            REQUIRE(!packets.empty());
            std::string facts(packets.front().begin(), packets.front().end());
            edit(facts);
            packets.front().assign(facts.begin(), facts.end());
            MCPacketFile out;
            REQUIRE_EQ(out.Create(_Path), 0);
            out.Reserve(static_cast<int32_t>(packets.size()));

            for (size_t packet = 0; packet < packets.size(); ++packet)
            {
                out.WritePacket(static_cast<int32_t>(packet), packets[packet], MCPacketStorage::Raw);
            }

            REQUIRE_EQ(out.Finish(), 0);
        }

        ~MCNeedsMap()
        {
            if (!MCFileSystem::RemoveFile(_Path))
            {
                SDL_Log("map needs test: %s not taken away", _Path.c_str());
            }
        }

        MCNeedsMap(const MCNeedsMap&) = delete;
        MCNeedsMap& operator=(const MCNeedsMap&) = delete;

    private:
        std::string _Path;
    };
}

/// <summary>
/// Port-only (Redux HD): a room whose map needs Redux HD's new match features (its room packet's Needs) lets in only
/// games that have them, and holds its start while anyone in it lacks one. CHOOSE MAP reads the needs; a map needing
/// what this build doesn't know isn't listed. EVE's game, an older build's (its join says nothing), is in the room
/// before the host switches to such a map: the room holds its start, naming her, and the host's word to the room plays
/// none of the map's features; FAY's game, this build's, is let in; CAL's, an earlier Redux HD (its card says rules
/// but no features), is refused at the door, told the match's TURRETS, and the host's chat says so. EVE's game says
/// it has them (its new version's rules message): the start waits for no one, and the room plays the map's features.
/// Back on an ordinary map, CAL's game joins as before.
/// </summary>
TEST_CASE_ISOLATED("game: a room on a map that needs Redux HD's features lets in and starts only games that have them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr uint32_t both = MCMatchFeature::ManyTurrets | MCMatchFeature::RogueTurrets;
    REQUIRE(MCTestGame::StartLogistics());
    const MCNeedsMap needsMap(PlainMission, NeedsMission, "ManyTurrets RogueTurrets");
    const MCNeedsMap laterMap(PlainMission, "ZZLATER", "ManyTurrets TimeTravel");
    const std::optional<MCMatchMap> read = MCReadMatchMap(NeedsMission);
    REQUIRE(read.has_value());
    CHECK_EQ(read->Needs.Features, both);
    CHECK(read->Listed);
    const std::optional<MCMatchMap> later = MCReadMatchMap("ZZLATER");
    REQUIRE(later.has_value());
    CHECK(!later->Needs.Playable());
    CHECK(!later->Listed);
    REQUIRE(MCMatchMaps().size() > 1);
    CHECK(
        std::ranges::none_of(MCMatchMaps(), [](const MCMatchMap& map) { return map.File == "ZZLATER" && map.Listed; }));

    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(NeedsHostAddress);
    MCTestGuest::HostOnLan("Commander", "Needs game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    MCRoomModel& room = GlobalLog()->Room;
    MCLogChat& chat = *GlobalLog()->Chat;
    const uint32_t hostId = manager.MyPlayer()->Id;
    const auto squeezed = [](std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return c <= ' '; });
        return text;
    };

    const auto lastLine = [&chat, &squeezed]
    { return squeezed(chat.Lines.empty() ? std::string() : chat.Lines.back().Text); };
    const auto sentFeatures = [](Guest& guest) -> std::optional<uint32_t>
    {
        const std::optional<MCMPMatchOptionsMessage> sent = guest.MatchOptions();
        return sent.has_value() ? std::optional(guest.MatchFeatures()) : std::nullopt;
    };

    // EVE's game is an older build's: in the room before the map.
    Guest eve("EVE");
    REQUIRE(eve.Join(*manager.DirectPlay, NeedsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShowsReady(eve.Id()); }));
    CHECK(game.PlayersLacking(both) == std::vector{eve.Id()});

    // The host switches to the map: the start waits for EVE, named; the room plays none of its features.
    room.LoadMission(NeedsMission);
    CHECK_EQ(game.RoomNeeds.Features, both);
    REQUIRE(SettleUntil([&] { return !room.MapHeld.empty(); }));
    CHECK_EQ(room.MapHeld, std::string("Tell EVE to upgrade for this map's turrets."));
    CHECK(!room.CanStart);
    CHECK_EQ(game.PlayedOptions().Features, 0u);

    // FAY's game, this build's, is let in; CAL's, an earlier Redux HD's, is refused at the door for the map.
    Guest fay("FAY", MCMatchRule::Supported);
    fay.SayItHas(MCMatchFeature::Supported);
    REQUIRE(fay.Join(*manager.DirectPlay, NeedsHostAddress));
    CHECK(fay.Refusal().empty());
    REQUIRE(SettleUntil(
        [&]
        {
            const auto said = game.PlayerFeatures.find(fay.Id());
            return said != game.PlayerFeatures.end() && said->second == MCMatchFeature::Supported;
        }));
    const size_t players = manager.GetPlayers(nullptr).size();
    Guest cal("CAL", MCMatchRule::Supported);
    CHECK(!cal.Join(*manager.DirectPlay, NeedsHostAddress));
    CHECK_EQ(cal.Refusal(), std::string("TURRETS"));
    Settle();
    CHECK_EQ(manager.GetPlayers(nullptr).size(), players);
    CHECK_EQ(lastLine(), squeezed("CAL can't join: this match's TURRETS need a newer Redux HD."));
    CHECK_EQ(MCRefusedText(cal.Refusal()),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S TURRETS. UPDATE YOUR GAME TO JOIN."));

    // EVE's game says it has them (as its new version's would): nothing holds the map, and the room plays it.
    eve.SendRules(hostId, MCMatchRule::Supported, MCMatchFeature::Supported);
    REQUIRE(SettleUntil([&] { return room.MapHeld.empty(); }));
    CHECK(game.PlayersLacking(both).empty());
    REQUIRE(SettleUntil([&] { return sentFeatures(fay) == std::optional(both); }));
    CHECK_EQ(game.Played.Features, both);

    // An ordinary map: no needs, and CAL's game joins as before.
    room.LoadMission(PlainMission);
    CHECK(game.RoomNeeds == MCMatchNeeds{});
    REQUIRE(SettleUntil([&] { return sentFeatures(fay) == std::optional(0u); }));
    Guest gus("GUS", MCMatchRule::Supported);
    CHECK(gus.Join(*manager.DirectPlay, NeedsHostAddress));
    CHECK(gus.Refusal().empty());

    // A map this build doesn't know all of: the host's own game lacks it, said whoever is in the room.
    room.LoadMission("ZZLATER");
    REQUIRE(SettleUntil([&] { return !room.MapHeld.empty(); }));
    CHECK_EQ(room.MapHeld, std::string("Update your game to play this map."));
    room.CancelMission();
    CHECK(game.RoomNeeds == MCMatchNeeds{});
    REQUIRE(SettleUntil([&] { return room.MapHeld.empty(); }));

    gus.Leave();
    fay.Leave();
    eve.Leave();
    Settle();
}

namespace
{
    /// <summary>The co-op door test's port and its room packet (a copy of an ordinary map's, needing co-op).</summary>
    constexpr std::string_view CoopHostAddress = "127.0.0.1:29053";
    constexpr std::string_view CoopDoorMission = "ZZCOOP";
}

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "The room and the door"): a co-op room lets in only games with
/// co-op and the units' features it relies on. FAY's game, this build's, comes in; DAN's, a Redux HD with every match
/// feature but co-op, and EVE's, MCX.EXE's or an older build's (its join says nothing), are refused at the door, each
/// told the match's CO-OP, and the host's chat says so.
/// </summary>
TEST_CASE_ISOLATED("game: a co-op room lets in only games with co-op, telling an older build and MCX.EXE why")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    const MCNeedsMap coopMap(PlainMission, CoopDoorMission, MCNeedsWords(MCCoopNeeds));
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(CoopHostAddress);
    MCTestGuest::HostOnLan("Commander", "Co-op game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    MCRoomModel& room = GlobalLog()->Room;
    MCLogChat& chat = *GlobalLog()->Chat;
    room.LoadMission(CoopDoorMission);
    CHECK_EQ(game.RoomNeeds.Features, MCCoopNeeds);
    const auto squeezed = [](std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return c <= ' '; });
        return text;
    };

    const auto lastLine = [&chat, &squeezed]
    { return squeezed(chat.Lines.empty() ? std::string() : chat.Lines.back().Text); };

    Guest fay("FAY", MCMatchRule::Supported);
    fay.SayItHas(MCMatchFeature::Supported);
    REQUIRE(fay.Join(*manager.DirectPlay, CoopHostAddress));
    CHECK(fay.Refusal().empty());
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShowsReady(fay.Id()); }));
    const size_t players = manager.GetPlayers(nullptr).size();

    Guest dan("DAN", MCMatchRule::Supported);
    dan.SayItHas(MCMatchFeature::Supported & ~MCMatchFeature::Coop);
    CHECK(!dan.Join(*manager.DirectPlay, CoopHostAddress));
    CHECK_EQ(dan.Refusal(), std::string("CO-OP"));
    Settle();
    CHECK_EQ(lastLine(), squeezed("DAN can't join: this match's CO-OP needs a newer Redux HD."));

    Guest eve("EVE");
    CHECK(!eve.Join(*manager.DirectPlay, CoopHostAddress));
    CHECK_EQ(eve.Refusal(), std::string("CO-OP"));
    Settle();
    CHECK_EQ(lastLine(), squeezed("EVE can't join: this match's CO-OP needs Redux HD."));
    CHECK_EQ(manager.GetPlayers(nullptr).size(), players);
    CHECK_EQ(MCRefusedText(eve.Refusal()),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S CO-OP. UPDATE YOUR GAME TO JOIN."));

    fay.Leave();
    Settle();
}

namespace
{
    /// <summary>
    /// The map settings tests' ports, their map (made for them, at night in the rain, 20 minutes, sensors off and
    /// veteran pilots at most) and its mission, and the stock map and mission they copy.
    /// </summary>
    constexpr std::string_view SettingsHostAddress = "127.0.0.1:29045";
    constexpr std::string_view LauncherHostAddress = "127.0.0.1:29047";
    constexpr std::string_view NightMap = "ZZNIGHT";
    constexpr std::string_view NightMission = "zznight";
    constexpr std::string_view NightMapFrom = "ARENA";
    constexpr std::string_view NightMissionFrom = "mp0703";
    constexpr uint32_t NightSeconds = 1200;
    constexpr uint32_t NightNeeds = MCMatchFeature::WeatherPlay | MCMatchFeature::NightLights;
    /// <summary>The night map's starting values, as the editor writes them.</summary>
    const MCMapPacketKeys NightKeys{.Options = {{"Sensors", "off"}, {"Pilot", "veteran"}}};
    constexpr uint32_t NightRows = MCMatchRule::NoSensors | MCMatchRule::PilotRanks;
    constexpr uint32_t NightValues = MCMatchRule::NoSensors | MCMatchRule::NoElitePilots;
    /// <summary>The window the night map's MATCH OPTIONS are drawn at for the eye (--shots).</summary>
    constexpr MCMenusPictures::MCWindowSize NightShotWindow{.Width = 1920, .Height = 1080};

    /// <summary>
    /// The night map's mission, a copy of 1998's Arena's at night in the rain with a 20-minute limit, over the game's
    /// files (MCFileSystem::PutImage) while it lives; and its room packet, a copy of Arena's naming it, with its
    /// starting values.
    /// </summary>
    class MCNightMap
    {
    public:
        MCNightMap()
            : _Packet(NightMapFrom, NightMap,
                      [](std::string& facts)
                      {
                          const size_t name = facts.find(MCMissionNameKey);
                          REQUIRE(name != std::string::npos);
                          const size_t open = facts.find('"', name);
                          const size_t close = facts.find('"', open + 1);
                          REQUIRE(close != std::string::npos);
                          facts.replace(open + 1, close - open - 1, NightMission);
                          const size_t end = facts.rfind("FITend");
                          facts.insert(end != std::string::npos ? end : facts.size(), MCMapOptionsText(NightKeys));
                      })
        {
            MCFile file;
            REQUIRE_EQ(file.Open(GamePath(MissionPath, NightMissionFrom, ".fit")), 0);
            std::string text(file.FileSize(), '\0');
            REQUIRE_EQ(file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size())),
                       static_cast<int32_t>(text.size()));
            InsertAfter(text, "FITini\r\n", "[Environment]\r\nst TimeOfDay = \"Night\"\r\nst Weather = \"Rain\"\r\n");
            InsertAfter(text, "[Objectives]\r\n", std::format("l TimeLeft = {}\r\n", NightSeconds));
            MCFileSystem::PutImage(GamePath(MissionPath, NightMission, ".fit"), [text = std::move(text)]
                                   { return std::optional(std::vector<uint8_t>(text.begin(), text.end())); });
        }

        ~MCNightMap() { MCFileSystem::ClearPutImages(); }

        MCNightMap(const MCNightMap&) = delete;
        MCNightMap& operator=(const MCNightMap&) = delete;

    private:
        MCNeedsMap _Packet;
    };
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md, "The mission's settings"): a room on a map with settings of its own. CHOOSE MAP
/// and the room show its mission's time limit; the room needs what its mission's rain and night need. MATCH OPTIONS
/// open at the map's starting values (SENSORS off, VETERAN), the rows it leaves out at the host's own (MINES off), and
/// MISSION'S names the mission's own ("Mission's: rain", "Mission's: night"), laid out at every players' window, the
/// longest name too. The host's change stays when the room loads the map again; another map leaves its rows at the
/// host's own, and the night map sets its own again. At the door: a game without the night lights is refused, told the
/// match's NIGHT; an older build is refused for them too. An older build in the room before the map holds its start
/// until its game says the rules; the room then plays the map's weather and night; an earlier Redux HD (its card says
/// the rules, no feature) comes in. A guest reads the map's own settings as it loads it, its options untouched; taking
/// the room over keeps what the room played, the map's values not taken again.
/// </summary>
TEST_CASE_ISOLATED("game: a room on a map with settings of its own starts MATCH OPTIONS at them and names its own")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    const MCNightMap nightMap;
    const std::optional<MCMatchMap> listed = MCReadMatchMap(NightMap);
    REQUIRE(listed.has_value());
    CHECK(listed->Seconds == std::optional(NightSeconds));
    CHECK_EQ(listed->Needs.Features, NightNeeds);
    CHECK(listed->Listed);

    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(SettingsHostAddress);
    MCTestGuest::HostOnLan("Commander", "Night game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
    MCRoomModel& room = GlobalLog()->Room;

    // The host's own: mines off. The map: its mission's own, its needs, its limit and its starting values.
    game.OwnOptions = game.MatchOptions = MCMatchOptions{.Rules = MCMatchRule::NoMines};
    room.LoadMission(NightMap);
    CHECK(game.RoomMap.Own == std::optional(MCMissionSettings{.Weather = MCWeatherKind::Rain,
                                                              .TimeOfDay = MCTimeOfDay::Night,
                                                              .Seconds = NightSeconds}));
    CHECK((game.RoomMap.Options == MCMapOptions{.Set = NightRows, .Rules = NightValues}));
    CHECK_EQ(room.MissionTime, std::string("20:00"));
    CHECK_EQ(game.RoomNeeds.Features, NightNeeds);
    CHECK(game.MatchOptions == MCMatchOptions{.Rules = MCMatchRule::NoMines | NightValues});
    Settle();
    CHECK(room.MapHeld.empty());

    // MATCH OPTIONS at the map's values, MISSION'S naming its own: as players see it, and laid out and legible at
    // every players' window, the longest of MISSION'S names too.
    MCTestGuest::PressInRoom("view-options");
    REQUIRE(MatchOptionsWindowShown());
    MCMatchOptionsWindow& window = *MatchOptionsWindow();
    const auto value = [&window](int32_t row) { return window.Seen(row).Value; };
    window.ShowTab(MCMatchOptionsWindow::MCTab::Play);
    Settle();
    CHECK_EQ(value(WeatherRow), std::string("Mission's: rain"));
    CHECK_EQ(value(TimeRow), std::string("Mission's: night"));
    CHECK_EQ(value(SensorsRow), std::string("Off"));
    CHECK_EQ(value(MinesRow), std::string("Off"));
    CHECK_EQ(value(ArtilleryRow), std::string("On"));
    MCMenusPictures::MenusDrawnAt(NightShotWindow, "map settings night play");
    CHECK_EQ(MCMenusPictures::MenusProblems(), "");
    window.ShowTab(MCMatchOptionsWindow::MCTab::Forces);
    Settle();
    CHECK_EQ(value(PilotRow), std::string("Veteran"));
    MCMenusPictures::MenusDrawnAt(NightShotWindow, "map settings night forces");
    window.ShowTab(MCMatchOptionsWindow::MCTab::Play);
    game.RoomMap.Own->Weather = MCWeatherKind::LightSnow;
    Settle();
    CHECK_EQ(value(WeatherRow), std::string("Mission's: light snow"));
    CHECK_EQ(MCMenusPictures::MenusProblems(), "");
    game.RoomMap.Own->Weather = MCWeatherKind::Rain;
    Settle();

    // The host turns SENSORS on: the room shows it, and loading the map again keeps it.
    window.Step(SensorsRow, 1);
    Settle();
    CHECK_EQ(value(SensorsRow), std::string("On"));
    window.PressDone();
    Settle();
    const std::vector<std::string> shown = RoomScreen()->Seen().Options;
    CHECK(std::ranges::contains(shown, std::string("Weather | Mission's: rain")));
    CHECK(std::ranges::contains(shown, std::string("Most skilled pilot | Veteran")));
    room.LoadMission(NightMap);
    CHECK(game.MatchOptions == MCMatchOptions{.Rules = MCMatchRule::NoMines | MCMatchRule::NoElitePilots});

    // Another map starts no row: the host's own (sensors as it set them, elite pilots), its mission's own named.
    room.LoadMission(PlainMission);
    CHECK(game.MatchOptions == MCMatchOptions{.Rules = MCMatchRule::NoMines});
    CHECK(game.RoomNeeds == MCMatchNeeds{});
    REQUIRE(game.RoomMap.Own.has_value());
    CHECK(game.RoomMap.Own->TimeOfDay == MCTimeOfDay::Day);
    room.LoadMission(NightMap);
    CHECK(game.MatchOptions == MCMatchOptions{.Rules = MCMatchRule::NoMines | NightValues});

    // The map called off: no needs, no mission's own; picked again, the options as they were.
    room.CancelMission();
    CHECK(game.RoomNeeds == MCMatchNeeds{});
    CHECK(!game.RoomMap.Own.has_value());
    room.LoadMission(NightMap);
    CHECK(game.MatchOptions == MCMatchOptions{.Rules = MCMatchRule::NoMines | NightValues});
    CHECK_EQ(game.RoomNeeds.Features, NightNeeds);

    // At the door: a game without the night lights is refused for the map's NIGHT.
    MCLogChat& chat = *GlobalLog()->Chat;
    Guest cal("CAL", MCMatchRule::Supported & ~MCMatchRule::NightLights);
    CHECK(!cal.Join(*manager.DirectPlay, SettingsHostAddress));
    CHECK_EQ(cal.Refusal(), std::string("NIGHT"));
    Settle();
    const auto squeezed = [](std::string text)
    {
        std::erase_if(text, [](unsigned char c) { return c <= ' '; });
        return text;
    };

    REQUIRE(!chat.Lines.empty());
    CHECK_EQ(squeezed(chat.Lines.back().Text), squeezed("CAL can't join: this match's NIGHT needs a newer Redux HD."));
    CHECK_EQ(MCRefusedText(cal.Refusal()),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S NIGHT. UPDATE YOUR GAME TO JOIN."));
    // An older build's (no card): the host's rows it hasn't, and the map's weather and night.
    Guest dan("DAN");
    CHECK(!dan.Join(*manager.DirectPlay, SettingsHostAddress));
    CHECK(dan.Refusal().ends_with("MINES, MOST SKILLED PILOT, WEATHER AND NIGHT"));

    // EVE's game, an older build's, comes in with no map and the host's rows at the original's: the night map holds the
    // start until her game says the rules (an earlier Redux HD's, no feature named).
    room.CancelMission();
    game.OwnOptions = game.MatchOptions = MCMatchOptions{};
    Guest eve("EVE");
    REQUIRE(eve.Join(*manager.DirectPlay, SettingsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShowsReady(eve.Id()); }));
    room.LoadMission(PlainMission);
    room.LoadMission(NightMap);
    REQUIRE(SettleUntil([&] { return !room.MapHeld.empty(); }));
    CHECK_EQ(room.MapHeld, std::string("Tell EVE to upgrade for this map's weather and night."));
    CHECK(!room.CanStart);
    eve.SendRules(manager.MyPlayer()->Id, MCMatchRule::Supported);
    REQUIRE(SettleUntil([&] { return room.MapHeld.empty(); }));

    // The room plays the map's weather and night (their rules and features) and its values.
    REQUIRE(SettleUntil([&] { return game.Played.Features == NightNeeds; }));
    REQUIRE(game.Played.Rules.has_value());
    constexpr uint32_t nightPlayed = NightValues | MCMatchRule::WeatherPlay | MCMatchRule::NightLights;
    CHECK_EQ(*game.Played.Rules & (nightPlayed | MCMatchRule::NoMines), nightPlayed);

    // An earlier Redux HD (its card says the rules, no feature) comes in.
    Guest gus("GUS", MCMatchRule::Supported);
    REQUIRE(gus.Join(*manager.DirectPlay, SettingsHostAddress));
    CHECK(gus.Refusal().empty());
    Settle();
    const MCMatchOptions played = game.Played;

    // As a guest's game: it reads the map's own settings as it loads it (the host's path), its own options untouched.
    game.IsHost = false;
    game.MatchOptions = game.OwnOptions = MCMatchOptions{};
    game.MapOptionsFrom.clear();
    game.RoomMap = {};
    room.LoadMission(GamePath(SavePath, NightMap, MCMatchMapExtension));
    CHECK(game.RoomMap.Own.has_value() && game.RoomMap.Own->Weather == MCWeatherKind::Rain);
    CHECK_EQ(game.RoomNeeds.Features, NightNeeds);
    CHECK(game.MatchOptions == MCMatchOptions{});

    // The room rolled over to it: what the room played is its own, the map's values not taken again as it reloads.
    game.IsHost = true;
    room.TakeOverRoom();
    CHECK(game.MatchOptions == played);
    Settle();
    CHECK(game.MatchOptions == played);
    CHECK(game.OwnOptions == played);
    CHECK(MCIEquals(game.MapOptionsFrom, NightMap));
    CHECK(game.RoomMap.Own.has_value());

    eve.Leave();
    gus.Leave();
    Settle();
}

/// <summary>
/// Port-only (Redux HD): a launcher's match on a map with settings of its own (-matchmap): the room's needs are its
/// mission's, and the match's options its starting values, a flag given winning (-matchsensors on over the map's
/// SENSORS off), the map's veteran pilots kept, the flags' other rows (-matchprobes off) as given.
/// </summary>
TEST_CASE_ISOLATED("game: a launcher's match on a map with settings of its own plays them, a flag given winning")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    const MCNightMap nightMap;
    // Without -host the command line's match is a normal game's: the options and the flags given stay, set again
    // below as the host's.
    ParseCommandLine(
        std::format("-matchmap {} -slot Commander 1 0 -slot ANN 2 0 -matchsensors on -matchprobes off", NightMap));
    CHECK_EQ(GameConfiguration.OptionsGiven, MCMatchRule::NoSensors | MCMatchRule::NoProbes);
    GameConfiguration.Active = true;
    GameConfiguration.Mission = NightMap;
    GameConfiguration.Roster = {{.Name = "Commander", .Team = 1, .Slot = 0}, {.Name = "ANN", .Team = 2, .Slot = 0}};
    std::string why;
    REQUIRE(GameConfiguration.Validate(why));

    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    MCSessionManager& manager = *game.SessionManager;
    manager.ConnectTcp(LauncherHostAddress);
    MCTestGuest::HostOnLan("Commander", "Launcher game", static_cast<int32_t>(MCRoomModel::MaxPlayers));
    Settle();

    // ANN's game (this build's) joins: the match begins with the map's needs, and its options.
    Guest ann("ANN", MCMatchRule::Supported);
    ann.SayItHas(MCMatchFeature::Supported);
    REQUIRE(ann.Join(*manager.DirectPlay, LauncherHostAddress));
    REQUIRE(SettleUntil([&] { return game.RoomNeeds.Features == NightNeeds; }));
    REQUIRE(game.MatchOptions.Rules.has_value());
    const uint32_t rules = *game.MatchOptions.Rules;
    CHECK_EQ(rules & MCMatchRule::NoSensors, 0u);
    CHECK_EQ(rules & MCMatchRule::NoProbes, MCMatchRule::NoProbes);
    CHECK(MCMostSkilledPilot(rules) == MCPilotRank::Veteran);
    CHECK_EQ(MCWantedRules(game.MatchOptions.Rules, true) & MCMatchRule::MechBraking, MCMatchRule::MechBraking);
    CHECK(MPConfiguredMatchWaiting());

    ann.Leave();
    Settle();
}

namespace
{
    /// <summary>The rollover room test's port, and its host's role and the folder its two games signal through.</summary>
    constexpr std::string_view RolloverHostAddress = "127.0.0.1:28967";
    constexpr std::string_view RolloverRoleOption = "rollover-role";
    constexpr std::string_view RolloverFolderOption = "rollover-folder";
    /// <summary>The files the two games signal by: the host has picked; the guest has seen the picks.</summary>
    constexpr std::string_view PickedSignal = "picked";
    constexpr std::string_view SeenSignal = "seen";
    /// <summary>The mission the room's host picks.</summary>
    constexpr std::string_view RolloverMission = "ARENA";
    /// <summary>How long a game waits for the other process (it boots the game first).</summary>
    constexpr std::chrono::seconds PeerWait{90};

    /// <summary>Runs frames until <paramref name="done"/>, for <see cref="PeerWait"/> at most; whether it did.</summary>
    bool SettleLong(const std::function<bool()>& done)
    {
        const auto deadline = std::chrono::steady_clock::now() + PeerWait;

        while (!done())
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                return false;
            }

            MCTestGuest::Step();
        }

        return true;
    }

    /// <summary>Whether the room's chat has a line holding <paramref name="text"/>.</summary>
    bool ChatSays(std::string_view text)
    {
        return std::ranges::any_of(GlobalLog()->Chat->Lines, [&](const MCLogChat::HistoryLine& line)
                                   { return line.Text.find(text) != std::string::npos; });
    }

    /// <summary>
    /// The rollover room test's host, BOB, in a process of its own: hosts a LAN room, waits for ANN's game and the
    /// test's CAT, picks the teams (BOB on team 1, ANN and CAT on team 2), the mission and the points, says so, and once
    /// ANN's game has seen it all, leaves the room with EXIT.
    /// </summary>
    void HostTheRollingRoom(const std::filesystem::path& folder)
    {
        REQUIRE(MCTestGame::StartLogistics());
        MCTestGuest::OpenLan();
        MCSessionManager& manager = *MultiPlayer()->SessionManager;
        manager.ConnectTcp(RolloverHostAddress);
        // The session's ids where no message's other bytes look like one (as the test's CheckRecorded reads them).
        MCDirectPlay::SetIdsHighWordForTests(MCTestGuest::RecordedIdsHighWord);
        // The LAN games (MULTIPLAYER's LAN).
        MCTestGuest::HostOnLan("BOB", "Rolling room", 6);
        Settle();
        REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Room());
        REQUIRE(SettleLong(
            [&]
            {
                const auto ann = MCTestGuest::PlayerNamed("ANN");
                const auto cat = MCTestGuest::PlayerNamed("CAT");
                return ann != nullptr && cat != nullptr && MCTestGuest::RoomShows(ann->Id) &&
                       MCTestGuest::RoomShows(cat->Id);
            }));
        const uint32_t ann = MCTestGuest::PlayerNamed("ANN")->Id;
        const uint32_t cat = MCTestGuest::PlayerNamed("CAT")->Id;
        // The test's CAT doesn't join the group the inquiries go to as ANN's game does (as the host's setup reaches it:
        // the mission waits for that, or ANN would never be asked).
        REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, cat));
        REQUIRE(SettleLong(
            [&]
            {
                const std::shared_ptr<MCFidpGroup> everyone = manager.GetGroup(MultiPlayer()->AllPlayerGroupID);
                return everyone != nullptr && std::ranges::contains(everyone->Players, ann);
            }));
        GlobalLog()->Room.AssignPlayer(manager.MyPlayerID, 1, 0, false);
        GlobalLog()->Room.AssignPlayer(ann, 2, 0, false);
        GlobalLog()->Room.AssignPlayer(cat, 2, 1, false);
        GlobalLog()->Room.SetTeamTechBase(2, 1);
        GlobalLog()->Room.LoadMission(RolloverMission);
        REQUIRE(
            SettleLong([&] { return !GlobalLog()->Message->IsShowing() && !GlobalLog()->Room.MissionFile.empty(); }));
        GlobalLog()->Room.SetTeam1RP(12000);
        GlobalLog()->Room.SetTeam2RP(9000);
        Settle();
        std::ofstream(folder / PickedSignal).put('1');
        REQUIRE(SettleLong([&] { return std::filesystem::exists(folder / SeenSignal); }));
        MCRoomEnd::Leave();
        Settle();
    }
}

/// <summary>
/// Port-only (Redux HD): a LAN room whose host leaves (its EXIT) rolls over to the earliest joined guest's game
/// (SPEC-host-rollover.md). The host, BOB, is another process (this test in its host's role); this game is ANN, and the
/// test's CAT joined after it. ANN's game hosts the room as it stood: BOB gone from it, ANN and CAT where BOB put them,
/// the points and the mission, the chat saying BOB left and that ANN is the server now; CAT's game is shown the room
/// again from ANN's, its player the same. ANN's controls are the host's: CAT moved to team 1 lights START, which plays,
/// closing the room through the session's new hub.
/// </summary>
TEST_CASE_ISOLATED(
    "game: a LAN room whose host leaves rolls over to the earliest guest, whose game hosts it as it stood")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    if (const auto folder = MCTest::Option(RolloverFolderOption);
        folder.has_value() && MCTest::Option(RolloverRoleOption) == "host")
    {
        HostTheRollingRoom(std::filesystem::path(*folder));
        return;
    }

    MCScratchFolder folder("mc_tests_rollover", "room");

    /// <summary>The host's process, told to go on (it waits for ANN's game to have seen its picks) as the test ends.</summary>
    struct HostProcess
    {
        explicit HostProcess(const std::filesystem::path& folder)
            : Folder(folder)
            , Game("BOB", {{std::string(RolloverRoleOption), "host"},
                           {std::string(RolloverFolderOption), MCFileSystem::ToUtf8(folder)}})
        {
        }

        ~HostProcess() { Seen(); }

        HostProcess(const HostProcess&) = delete;
        HostProcess& operator=(const HostProcess&) = delete;

        void Seen() const { std::ofstream(Folder / SeenSignal).put('1'); }

        std::filesystem::path Folder;
        MCTestGuest::PeerProcess Game;
    } bob(folder.Path());

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(RolloverHostAddress);
    std::shared_ptr<MCFidpSession> found;
    REQUIRE(SettleLong(
        [&]
        {
            const auto sessions = manager.GetSessions();
            found = sessions.has_value() && !sessions->empty() ? sessions->front() : nullptr;
            return found != nullptr;
        }));
    const _GUID instance = found->SessionDesc.guidInstance;
    REQUIRE_EQ(manager.JoinSession(instance, "ANN"), 0);
    GlobalLog()->SetUpSessionScreen();
    const uint32_t ann = manager.MyPlayerID;
    Guest cat("CAT", MCMatchRule::Supported);
    cat.RecordAll(ann);
    MCDirectPlay noHostHere;
    REQUIRE(cat.Join(noHostHere, RolloverHostAddress));
    cat.AnswerFiles(MCMissionDataHash(GamePath(SavePath, RolloverMission, ".mpk")));
    REQUIRE(SettleLong([&] { return std::filesystem::exists(folder.Path() / PickedSignal); }));

    // The host's picks come from its process, as the signal did: its wait.
    REQUIRE(SettleLong(
        [&]
        {
            return GlobalLog()->Room.Team2Players[0] == ann && GlobalLog()->Room.Team2Players[1] == cat.Id() &&
                   GlobalLog()->Room.PointsText[0] == "12000" && !GlobalLog()->Room.MissionName.empty();
        }));
    const std::string missionName = GlobalLog()->Room.MissionName;
    const std::shared_ptr<MCFidpPlayer> host = MCTestGuest::PlayerNamed("BOB");
    REQUIRE(host != nullptr);
    const uint32_t bobId = host->Id;
    CHECK(GlobalLog()->Room.Team1Players[0] == bobId);
    CHECK(!MultiPlayer()->IsHost);
    const int32_t catScreens = cat.SessionScreens();
    bob.Seen();

    // BOB's EXIT: the room is ANN's game's now, as it stood.
    REQUIRE(SettleLong([&] { return MultiPlayer()->IsHost && !MCTestGuest::RoomShows(bobId); }));
    REQUIRE(SettleUntil([&] { return cat.SessionScreens() > catScreens && !GlobalLog()->Message->IsShowing(); }));
    Settle();
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Room());
    CHECK_EQ(manager.ServerID, ann);
    CHECK(manager.GetPlayer(bobId) == nullptr);
    CHECK(MCSameGuid(manager.CurrentSession()->SessionDesc.guidInstance, instance));
    CHECK(MCTestGuest::RoomShows(cat.Id()));
    CHECK(GlobalLog()->Room.Team1Players[0] == MCRoomModel::NoPlayer);
    CHECK(GlobalLog()->Room.Team2Players[0] == ann);
    CHECK(GlobalLog()->Room.Team2Players[1] == cat.Id());
    CHECK_EQ(GlobalLog()->Room.Team2TechBase, 1);
    CHECK_EQ(GlobalLog()->Room.PointsText[0], "12000");
    CHECK_EQ(GlobalLog()->Room.PointsText[1], "9000");
    CHECK(!GlobalLog()->Room.MissionFile.empty());
    CHECK_EQ(GlobalLog()->Room.MissionName, missionName);
    CHECK(ChatSays("BOB has left the game."));
    CHECK(ChatSays("is now the server."));

    // ANN's controls are the host's: CAT to team 1, and START plays, closing the room at the session's new hub.
    GlobalLog()->Room.AssignPlayer(cat.Id(), 1, 0, false);
    Settle();
    REQUIRE(GlobalLog()->Room.CanStart);
    MCTestGuest::PressInRoom("begin");
    CHECK(MCMenuScreens::Top() != MCMenuScreens::Room());
    CHECK(manager.SessionLocked());
    CHECK_EQ(manager.DirectPlay->SetSessionDesc(manager.CurrentSession()->SessionDesc, 0), uint32_t{DP_OK});
    CHECK(bob.Game.Passed());

    // The room's messages (SPEC-menus.md's stage 9, step 2): what CAT's game was sent from ANN's, its chat and then its
    // taking the room over, in the same order and bytes as the 1998 session screen sent them (recorded from it before
    // the room's logic left it). Port-only (Redux HD): each chat line marked after its NUL, here the game's notices
    // (MCChatKind's "c7 4e"); the mission's file asked (37) once the host's own hash of it is worked out, after the
    // tech bases sent in the pick's frame. Port-only (Redux HD): the match options' (49) features after the rules (before
    // them, 0x8796541d0b17ddb4, and shown twice 0x5825698a105ce69b).
    Settle();
    const std::array ids = {MCTestGuest::MCNamedId{bobId, "BOB"}, MCTestGuest::MCNamedId{ann, "ANN"},
                            MCTestGuest::MCNamedId{cat.Id(), "CAT"}};
    constexpr std::array<uint16_t, 16> CatTypes = {13, 13, 42, 49, 41, 41, 44, 44, 43, 43, 37, 39, 43, 43, 41, 40};
    constexpr uint64_t CatDigest = 0x490a2674ca104ac4ull;
    // Or the room shown to CAT twice, the second the first's twelve messages again: when CAT's first ping to ANN's game
    // as the host comes after that game's first room tick as the host, the takeover's show finds CAT not yet heard, and
    // WatchRoom shows the room again once it is (its guest "shown the room before its game was up"). Which comes first
    // is the network's: 2 runs of 6 on one build (24 Nov), both recording this.
    // (Its digest worked out from the once-shown record's lines, the twelve repeated: LinesDigest's FNV-1a.)
    constexpr std::array<uint16_t, 28> CatTypesShownTwice = {13, 13, 42, 49, 41, 41, 44, 44, 43, 43, 37, 39, 43, 43,
                                                             42, 49, 41, 41, 44, 44, 43, 43, 37, 39, 43, 43, 41, 40};
    constexpr uint64_t CatDigestShownTwice = 0x9e5fea193f2a1c6bull;

    if (cat.Recorded().size() == CatTypesShownTwice.size())
    {
        MCTestGuest::CheckRecorded(cat, ids, ann, cat.Instance(), CatTypesShownTwice, CatDigestShownTwice);
    }
    else
    {
        MCTestGuest::CheckRecorded(cat, ids, ann, cat.Instance(), CatTypes, CatDigest);
    }
}

namespace
{
    /// <summary>The room's seats' test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view SeatsHostAddress = "127.0.0.1:28931";
    /// <summary>The game's frame while a card is carried, as the room's tests step it.</summary>
    constexpr float CarryFrame = 1.0f / 15.0f;
    /// <summary>The pointer's moves from a card to where it's put.</summary>
    constexpr int32_t CarrySteps = 4;
    constexpr std::string_view LongName = "Commander";
    constexpr std::string_view ShortName = "Al";
    constexpr std::string_view LastName = "Bartholomew";
    /// <summary>An open place, as the room's Seen() reads it.</summary>
    constexpr std::string_view OpenPlaceName = "Open";

    Rml::Vector2f MiddleOf(Rml::Element& element)
    {
        return element.GetAbsoluteOffset(Rml::BoxArea::Border) + element.GetBox().GetSize(Rml::BoxArea::Border) / 2.0f;
    }

    /// <summary>The shown card of the player <paramref name="name"/>, on a team or on none.</summary>
    Rml::Element& CardNamed(Rml::ElementDocument& document, std::string_view name)
    {
        Rml::ElementList cards;
        document.QuerySelectorAll(cards, ".person");

        for (Rml::Element* card : cards)
        {
            Rml::ElementList names;
            card->GetElementsByClassName(names, "name");

            if (card->IsVisible(true) && !names.empty() && names.front()->GetInnerRML() == name)
            {
                return *card;
            }
        }

        FAIL(std::format("no card shows {}", name));
        return document;
    }

    /// <summary>Team <paramref name="team"/>'s place <paramref name="slot"/>: its OPEN well, or the card in it.</summary>
    Rml::Element& PlaceOf(Rml::ElementDocument& document, int8_t team, int8_t slot)
    {
        Rml::ElementList teams;
        document.QuerySelectorAll(teams, ".team");
        REQUIRE(teams.size() == static_cast<size_t>(MCRoomModel::Team2 - MCRoomModel::Team1 + 1));
        // A place is its well then its card, one of them shown.
        Rml::ElementList places;
        teams[static_cast<size_t>(team - MCRoomModel::Team1)]->QuerySelectorAll(places, ".slot, .person");
        REQUIRE(places.size() == static_cast<size_t>(MCRoomModel::TeamSlots) * 2);
        Rml::Element& well = *places[static_cast<size_t>(slot) * 2];
        return well.IsVisible(true) ? well : *places[static_cast<size_t>(slot) * 2 + 1];
    }

    /// <summary>How far a box may lie past another and still be clear of it (RmlUi's layout is floats).</summary>
    constexpr float BoxSlack = 0.5f;

    /// <summary>
    /// What's wrong with a card's parts (its name, HOST, its buttons): each as wide as its words, and each clear of the
    /// one before it. (The box checks pass a part with no width: its words spill unseen by them.) Empty: nothing.
    /// </summary>
    std::string PartsProblems(Rml::Element& card)
    {
        std::string wrong;
        float before = card.GetAbsoluteOffset(Rml::BoxArea::Content).x;

        for (int i = 0; i < card.GetNumChildren(); ++i)
        {
            Rml::Element& part = *card.GetChild(i);

            if (!part.IsVisible())
            {
                continue;
            }

            const float left = part.GetAbsoluteOffset(Rml::BoxArea::Border).x;
            const float width = part.GetBox().GetSize(Rml::BoxArea::Content).x;
            float words = 0.0f;

            // Its words' width in its own letters (a part's words are one line: the card's are white-space: nowrap).
            for (int j = 0; j < part.GetNumChildren(); ++j)
            {
                if (const auto* text = dynamic_cast<Rml::ElementText*>(part.GetChild(j)); text != nullptr)
                {
                    words += static_cast<float>(Rml::ElementUtilities::GetStringWidth(&part, text->GetText()));
                }
            }

            if (width + BoxSlack < words)
            {
                wrong += std::format("'{}' is wider than its {}; ", part.GetInnerRML(), part.GetClassNames());
            }

            if (left + BoxSlack < before)
            {
                wrong +=
                    std::format("'{}' ({}) lies over what's before it; ", part.GetInnerRML(), part.GetClassNames());
            }

            before = left + part.GetBox().GetSize(Rml::BoxArea::Border).x;
        }

        return wrong;
    }

    /// <summary>
    /// What the layout checks find in the menus as they stand, at the game's window (none laid out again), and in the
    /// room's shown cards' parts.
    /// </summary>
    std::string ProblemsNow(Rml::ElementDocument& room)
    {
        std::string problems = MCRmlChecks::BoxProblems(MCMenusPictures::GameMenus().Menus().Context());
        Rml::ElementList cards;
        room.QuerySelectorAll(cards, ".person");

        for (Rml::Element* card : cards)
        {
            if (card->IsVisible(true))
            {
                problems += PartsProblems(*card);
            }
        }

        return problems;
    }

    /// <summary>
    /// What the layout checks find in <paramref name="card"/> as a drag carries it: RmlUi's copy under the pointer
    /// (Context::CreateDragClone, out of the tests' reach) made the same way, the card cloned into a document of the
    /// room's style sheets alone and no size (the context's cursor proxy, which borrows the room's sheets, has no parent
    /// to take a size from), placed where the card lies, :drag on.
    /// </summary>
    std::string CarriedProblems(Rml::Element& card)
    {
        Rml::Context& context = MCMenusPictures::GameMenus().Menus().Context();
        Rml::ElementDocument* room = card.GetOwnerDocument();
        REQUIRE(room != nullptr);
        Rml::ElementDocument* carried = context.LoadDocumentFromMemory(
            R"(<rml><head><link type="text/rcss" href="look.rcss"/><link type="text/rcss" href="room.rcss"/></head>)"
            "<body></body></rml>",
            room->GetSourceURL());
        REQUIRE(carried != nullptr);
        carried->SetProperty(Rml::PropertyId::Width, Rml::Property(0.0f, Rml::Unit::PX));
        carried->SetProperty(Rml::PropertyId::Height, Rml::Property(0.0f, Rml::Unit::PX));
        const Rml::Vector2f at = card.GetAbsoluteOffset(Rml::BoxArea::Border);
        Rml::Element& copy = *carried->AppendChild(card.Clone());
        copy.SetProperty(Rml::PropertyId::Position, Rml::Property(Rml::Style::Position::Absolute));
        copy.SetProperty(Rml::PropertyId::Left, Rml::Property(at.x, Rml::Unit::PX));
        copy.SetProperty(Rml::PropertyId::Top, Rml::Property(at.y, Rml::Unit::PX));
        copy.SetProperty(Rml::PropertyId::MarginLeft, Rml::Property(0.0f, Rml::Unit::PX));
        copy.SetProperty(Rml::PropertyId::MarginTop, Rml::Property(0.0f, Rml::Unit::PX));
        copy.SetPseudoClass("drag", true);
        carried->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
        context.Update();
        std::string problems = MCRmlChecks::BoxProblems(context) + PartsProblems(copy);
        carried->Close();
        context.Update();
        return problems;
    }

    /// <summary>
    /// <paramref name="card"/> carried by the mouse to <paramref name="place"/> and put there, as the host drags it:
    /// what the layout checks find while it's carried, and once it's put down.
    /// </summary>
    void Carry(Rml::Element& card, Rml::Element& place)
    {
        // The card may go once it's put down (the players on no team one fewer).
        Rml::ElementDocument* room = card.GetOwnerDocument();
        REQUIRE(room != nullptr);
        const Rml::Vector2f start = MiddleOf(card);
        const Rml::Vector2f end = MiddleOf(place);
        MCScreenInput::PixelMove(start.x, start.y, CarryFrame);
        MCScreenInput::PixelButton(SDL_BUTTON_LEFT, true, start.x, start.y, CarryFrame);

        for (int32_t step = 1; step <= CarrySteps; step++)
        {
            const Rml::Vector2f at = start + (end - start) * (static_cast<float>(step) / CarrySteps);
            MCScreenInput::PixelMove(at.x, at.y, CarryFrame);
        }

        CHECK_EQ(CarriedProblems(card), "");
        MCScreenInput::PixelButton(SDL_BUTTON_LEFT, false, end.x, end.y, CarryFrame);
        Settle();
        CHECK_EQ(ProblemsNow(*room), "");
    }
}

/// <summary>
/// The room's cards lay out their name and HOST apart while the host carries one (RmlUi's copy under the pointer took
/// no width of its own, and drew HOST over the name) and once it's put down: the host's and a guest's, from the players
/// on no team to a team and between teams, until none is left on no team, with names long and short, at the frames'
/// windows (4:3, 16:9, 5:4) as the game's window, laid out as the room goes (not afresh).
/// </summary>
TEST_CASE_ISOLATED("game: the room's cards keep their name and HOST apart while carried and once placed")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(SeatsHostAddress);
    MCTestGuest::HostOnLan(LongName, "Seats", 6);
    Settle();
    Guest al{std::string(ShortName)};
    REQUIRE(al.Join(*manager.DirectPlay, SeatsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(al.Id()); }));
    Guest bart{std::string(LastName)};
    REQUIRE(bart.Join(*manager.DirectPlay, SeatsHostAddress));
    REQUIRE(SettleUntil([&] { return MCTestGuest::RoomShows(bart.Id()); }));
    Settle();
    REQUIRE(RoomScreenShown());
    MCRoomScreen& room = *RoomScreen();
    Rml::ElementDocument& document = room.Document()->get();
    MCDisplay& display = *MCInput::Display();
    const uint32_t hostId = manager.MyPlayer()->Id;

    for (const MCMenusPictures::MCWindowSize window : MCMenusPictures::FrameWindows)
    {
        const MCTest::Scope scope{std::format("{}x{}", window.Width, window.Height)};
        REQUIRE(MCMenusPictures::SetWindowPixels(display, window.Width, window.Height));
        Settle();
        REQUIRE_EQ(room.Seen().Pool.size(), size_t{3});
        CHECK_EQ(ProblemsNow(document), "");

        // A guest onto team 1, the host from the players on no team onto team 2, then between the teams; the last
        // player onto team 2, leaving none on no team.
        Carry(CardNamed(document, ShortName), PlaceOf(document, MCRoomModel::Team1, 0));
        Carry(CardNamed(document, LongName), PlaceOf(document, MCRoomModel::Team2, 0));
        CHECK_EQ(room.Seen().Team2.front(), std::format("{} (host)", LongName));
        Carry(CardNamed(document, LongName), PlaceOf(document, MCRoomModel::Team1, 1));
        Carry(CardNamed(document, LastName), PlaceOf(document, MCRoomModel::Team2, 0));
        const MCRoomScreen::MCSeen placed = room.Seen();
        const std::vector<std::string> team1 = {std::string(ShortName), std::format("{} (host)", LongName),
                                                std::string(OpenPlaceName)};
        CHECK(placed.Team1 == team1);
        CHECK_EQ(placed.Team2.front(), std::string(LastName));
        CHECK(placed.Pool.empty());

        // All on no team again for the next window.
        for (const uint32_t id : {hostId, al.Id(), bart.Id()})
        {
            room.Drop(id, MCRoomModel::NoTeam, 0);
        }

        Settle();
    }
}

namespace
{
    /// <summary>The room's team chat test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view TeamChatHostAddress = "127.0.0.1:28933";
    /// <summary>
    /// 1998's chat text to a team (MCLogChatInput's colour 4: blue.fnt, its ink palette 0xe3), the look's cyan, as
    /// 0xRRGGBB.
    /// </summary>
    constexpr uint32_t TeamLineInk = 0x7cd4ec;
    /// <summary>1998's chat text to all (colour 6: white.fnt, its ink 0x1f), the look's white.</summary>
    constexpr uint32_t AllLineInk = 0xfcfcfc;
    /// <summary>The 1998 chat's text colour codes (MCLogChatInput): to the team, and to all.</summary>
    constexpr int32_t TeamTextCode = 4;
    constexpr int32_t AllTextCode = 6;

    /// <summary>The game's menus' kit, keeping the sounds it plays from now on.</summary>
    MCRmlKit& KitKeepingSounds()
    {
        const MCOptionalRef<MCRmlMenus> menus = MCRmlFlow::Menus();
        REQUIRE(menus.has_value());
        MCRmlKit& kit = menus->get().Kit();
        kit.KeepPlayed(true);
        return kit;
    }

    /// <summary>The sounds <paramref name="kit"/> played since <paramref name="heard"/> of them, which it moves past.</summary>
    std::vector<uint32_t> SoundsSince(const MCRmlKit& kit, size_t& heard)
    {
        const std::vector<uint32_t>& played = kit.Played();
        std::vector<uint32_t> since(played.begin() + static_cast<std::ptrdiff_t>(std::min(heard, played.size())),
                                    played.end());
        heard = played.size();
        return since;
    }

    /// <summary>The colour <paramref name="element"/>'s letters are drawn in, as 0xRRGGBB.</summary>
    uint32_t InkOf(Rml::Element& element)
    {
        constexpr int RedShift = 16;
        constexpr int GreenShift = 8;
        const Rml::Colourb ink = element.GetComputedValues().color();
        return static_cast<uint32_t>(ink.red) << RedShift | static_cast<uint32_t>(ink.green) << GreenShift |
               static_cast<uint32_t>(ink.blue);
    }
}

/// <summary>
/// A line to the team reads apart from a line to all, as 1998's did (MCLogChatInput, MCLogChat::ProcessChatString):
/// the sayer's name in their colour on both, the team's text in 1998's team colour (blue.fnt's, the look's cyan) and
/// all's white, the colour alone marking the team's (the user's, 1 Dec: "the color indicates enough"); the player's own
/// lines and a guest's alike.
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat shows a line to the team in 1998's team colour, apart from a line to all")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(TeamChatHostAddress);
    MCTestGuest::HostOnLan("Bob", "Team chat", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();
    const std::shared_ptr<MCFidpPlayer> host = MultiPlayer()->SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    room.PressJoin(host->Id, MCRoomModel::Team1);
    Settle();

    // The host's own, to the team then to all; a guest's (as the chat holds a received line), to the team then to all.
    room.Say("Flank left.", true);
    room.Say("Good luck.", false);
    constexpr int32_t AnnNumber = 1;
    const int32_t annColour = GlobalLog()->PlayerColors[static_cast<size_t>(AnnNumber)];
    GlobalLog()->Chat->AddLine(std::format("%fc{}Ann: %fc{}On it.", annColour, TeamTextCode));
    GlobalLog()->Chat->AddLine(std::format("%fc{}Ann: %fc{}You too.", annColour, AllTextCode));
    Settle();

    // The lines shown: RmlUi keeps the list's hidden template after them.
    Rml::ElementList lines;
    room.Document()->get().QuerySelectorAll(lines, "#talk .chat-line");
    std::erase_if(lines, [](const Rml::Element* line) { return !line->IsVisible(); });
    constexpr size_t Said = 4;
    REQUIRE(lines.size() >= Said);
    const std::span<Rml::Element*> last(lines.end() - static_cast<std::ptrdiff_t>(Said), lines.end());
    const std::array<bool, Said> toTeam = {true, false, true, false};

    for (size_t at = 0; at < Said; ++at)
    {
        Rml::Element& line = *last[at];
        const MCTest::Scope scope{line.GetInnerRML()};
        Rml::ElementList names;
        line.GetElementsByClassName(names, "name");
        REQUIRE(names.size() == 1);
        CHECK_EQ(line.IsClassSet("team"), toTeam[at]);
        CHECK_EQ(InkOf(line), toTeam[at] ? TeamLineInk : AllLineInk);
        CHECK(!line.GetInnerRML().contains("Team"));
        // The name in the sayer's colour either way: the host's first, then Ann's.
        constexpr size_t HostLines = 2;
        CHECK(names.front()->IsClassSet(MCChatView::ColourOf(at < HostLines ? host->PlayerNumber : AnnNumber)));
        CHECK(InkOf(*names.front()) != TeamLineInk);
    }
}

namespace
{
    /// <summary>The locked map test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view LockedHostAddress = "127.0.0.1:28949";
    /// <summary>A disabled form control's attribute (RmlUi's: no focus, no typing).</summary>
    constexpr const char* DisabledAttribute = "disabled";
}

/// <summary>
/// A locked map (1998's [Lock]: CPTRLOCK, team 1 Inner Sphere with 360,000 RP against team 2 Clan with 300,000) holds
/// the host's points boxes as it holds the tech base switches: each shows the map's points, grouped, takes no focus
/// and no typing, and a click on it plays the refusal of something off; its plain map's boxes take the host's typing,
/// a click into one selecting its number (port-only, Redux HD).
/// </summary>
TEST_CASE_ISOLATED("game: a locked map holds the host's points boxes at its own points, as its tech bases")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(LockedHostAddress);
    MCTestGuest::HostOnLan("Bob", "Locked map", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();
    MCRoomModel& model = GlobalLog()->Room;
    const MCRmlKit& kit = KitKeepingSounds();
    size_t heard = kit.Played().size();
    const auto load = [](std::string_view mission)
    {
        GlobalLog()->Room.LoadMission(mission);
        REQUIRE(SettleUntil([] { return !GlobalLog()->Message->IsShowing(); }));
        Settle();
    };

    Rml::Element* points1 = MCTestGuest::ElementOf(room, "points1");
    Rml::Element* points2 = MCTestGuest::ElementOf(room, "points2");
    REQUIRE(points1 != nullptr);
    REQUIRE(points2 != nullptr);
    Rml::Context* context = points1->GetContext();
    REQUIRE(context != nullptr);

    // The locked map: both boxes held at its points, as the tech base switches are.
    load("CPTRLOCK");
    REQUIRE(model.Locked);
    constexpr std::array<std::string_view, 2> LockedPoints = {"360,000", "300,000"};
    const std::array<Rml::Element*, 2> boxes = {points1, points2};
    const std::array<const char*, 2> techIds = {"tech1", "tech2"};

    for (size_t at = 0; at < boxes.size(); ++at)
    {
        const MCTest::Scope scope{boxes[at]->GetId()};
        CHECK(boxes[at]->IsClassSet("off"));
        CHECK(boxes[at]->HasAttribute(DisabledAttribute));
        CHECK_EQ(boxes[at]->GetAttribute<Rml::String>("value", ""), std::string(LockedPoints[at]));
        Rml::Element* tech = MCTestGuest::ElementOf(room, techIds[at]);
        REQUIRE(tech != nullptr);
        CHECK(tech->IsClassSet("off"));
    }

    CHECK_EQ(room.Seen().Points1, std::string(LockedPoints[0]));
    CHECK_EQ(room.Seen().Points2, std::string(LockedPoints[1]));

    // Clicked and typed in: refused, the keys not in it, the points as they were.
    MCTestGuest::RealClickOn(*points1);
    CHECK(context->GetFocusElement() != points1);
    CHECK(SoundsSince(kit, heard) == std::vector<uint32_t>{MCRmlKit::OffClickSound});
    MCTestGuest::RealType("5");
    Settle();
    CHECK_EQ(model.Team1Points, 360'000);
    CHECK_EQ(points1->GetAttribute<Rml::String>("value", ""), std::string(LockedPoints[0]));
    CHECK_EQ(room.Seen().Points1, std::string(LockedPoints[0]));

    // Its plain map: the boxes free, the host's typing its points.
    load("CPTRBASE");
    REQUIRE(!model.Locked);

    for (Rml::Element* box : boxes)
    {
        const MCTest::Scope scope{box->GetId()};
        CHECK(!box->IsClassSet("off"));
        CHECK(!box->HasAttribute(DisabledAttribute));
        CHECK_EQ(box->GetAttribute<Rml::String>("value", ""), std::string("300,000"));
    }

    MCTestGuest::RealClickOn(*points1);
    CHECK(context->GetFocusElement() == points1);
    CHECK(SoundsSince(kit, heard).empty());
    MCScreenInput::RealKey(SDL_SCANCODE_END);
    MCTestGuest::RealType("1");
    Settle();
    CHECK_EQ(model.Team1Points, 3'000'001);

    // Port-only (Redux HD): the click that gives a box the focus selects its number, so what's typed replaces it.
    MCTestGuest::RealClickOn(*points2);
    CHECK(context->GetFocusElement() == points2);
    MCTestGuest::RealType("450000");
    Settle();
    CHECK_EQ(model.Team2Points, 450'000);
}

namespace
{
    /// <summary>The held TEAM test's, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view HeldTeamHostAddress = "127.0.0.1:28935";
    /// <summary>The chat's switch's choices (room.rml's #to): TEAM, then ALL.</summary>
    constexpr int TeamChoice = 0;
    constexpr int AllChoice = 1;

    /// <summary>The room's last chat line shown (RmlUi keeps the list's hidden template after the lines).</summary>
    Rml::Element* LastChatLine(const MCRoomScreen& room)
    {
        Rml::ElementList lines;
        room.Document()->get().QuerySelectorAll(lines, "#talk .chat-line");
        std::erase_if(lines, [](const Rml::Element* line) { return !line->IsVisible(); });
        return lines.empty() ? nullptr : lines.back();
    }
}

/// <summary>
/// The room's chat with the player on no team: its TEAM, dim, is held as the spec's held controls are (a click on it,
/// or Left onto it, refused with the sound of something off, the switch staying on ALL), and a line goes to all.
/// On a team TEAM is chosen with the button press and a line goes to the team; off it again, the switch back on ALL.
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat refuses TEAM to a player on no team, whose line goes to all")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(HeldTeamHostAddress);
    MCTestGuest::HostOnLan("Bob", "Held team", 6);
    // The room shown and its change of screen over: a player's clicks are held while it fades.
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    MCRoomScreen& room = *RoomScreen();
    const std::shared_ptr<MCFidpPlayer> host = MultiPlayer()->SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    const MCRmlKit& kit = KitKeepingSounds();
    size_t heard = kit.Played().size();
    Rml::Element* to = MCTestGuest::ElementOf(room, "to");
    Rml::Element* say = MCTestGuest::ElementOf(room, "say");
    REQUIRE(to != nullptr);
    REQUIRE(say != nullptr);
    REQUIRE(to->GetNumChildren() == 2);
    Rml::Element& team = *to->GetChild(TeamChoice);
    const auto sayLine = [say](std::string_view line)
    {
        MCTestGuest::RealClickOn(*say);
        MCTestGuest::RealType(line);
        MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
        Settle();
    };

    const auto lastToTeam = [&room](std::string_view line)
    {
        Rml::Element* last = LastChatLine(room);
        REQUIRE(last != nullptr);
        REQUIRE(last->GetInnerRML().find(line) != std::string::npos);
        return last->IsClassSet("team");
    };

    // On no team: TEAM held, the switch on ALL; its click and Left onto it refused.
    CHECK(team.IsClassSet("held"));
    CHECK(team.IsClassSet("off"));
    CHECK_EQ(MCRmlKit::Choice(*to), AllChoice);
    MCTestGuest::RealClickOn(team);
    CHECK_EQ(MCRmlKit::Choice(*to), AllChoice);
    CHECK(SoundsSince(kit, heard) == std::vector<uint32_t>{MCRmlKit::OffClickSound});
    to->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_LEFT);
    CHECK_EQ(MCRmlKit::Choice(*to), AllChoice);
    CHECK(SoundsSince(kit, heard) == std::vector<uint32_t>{MCRmlKit::OffClickSound});
    sayLine("Anyone here?");
    CHECK(!lastToTeam("Anyone here?"));

    // On team 1: TEAM chosen with the button press, the line to the team.
    room.PressJoin(host->Id, MCRoomModel::Team1);
    Settle();
    CHECK(!team.IsClassSet("held"));
    SoundsSince(kit, heard);
    MCTestGuest::RealClickOn(team);
    CHECK_EQ(MCRmlKit::Choice(*to), TeamChoice);
    CHECK(SoundsSince(kit, heard) == std::vector<uint32_t>{MCRmlKit::PressSound});
    sayLine("Flank left.");
    CHECK(lastToTeam("Flank left."));

    // Off the team again: the switch back on ALL, TEAM held, the line to all.
    room.Drop(host->Id, MCRoomModel::NoTeam, 0);
    Settle();
    CHECK(team.IsClassSet("held"));
    CHECK_EQ(MCRmlKit::Choice(*to), AllChoice);
    sayLine("Regroup.");
    CHECK(!lastToTeam("Regroup."));
}

namespace
{
    /// <summary>The unsent line test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view UnsentHostAddress = "127.0.0.1:29239";
}

/// <summary>
/// Port-only (the WIP 14 review): a line typed in the room's chat and not sent stays in that room: left, the next
/// room's box is empty (as its chat is, its switch on ALL), so Enter there can't send it to other players. Port-only
/// (the WIP 15 review): the room shown again (UPDATE opened over it and closed) keeps it.
/// </summary>
TEST_CASE_ISOLATED("game: a line typed in the room's chat and not sent stays behind in that room")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(UnsentHostAddress);
    MCTestGuest::HostOnLan("Bob", "First game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    const auto typed = []
    {
        Rml::Element* say = MCTestGuest::ElementOf(*RoomScreen(), "say");
        REQUIRE(say != nullptr);
        return say->GetAttribute<Rml::String>("value", "");
    };

    Rml::Element* say = MCTestGuest::ElementOf(*RoomScreen(), "say");
    REQUIRE(say != nullptr);
    MCTestGuest::RealClickOn(*say);
    MCTestGuest::RealType("Flank left.");
    Settle();
    REQUIRE_EQ(typed(), std::string("Flank left."));

    // UPDATE over the room, and back: the line still in its box.
    MCUpdateScreen::Open();
    REQUIRE(SettleUntil([] { return MCUpdateScreen::Shows() && !MCScreenChange::Running(); }));
    CHECK(MCScreenFlow::Back());
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    CHECK_EQ(typed(), std::string("Flank left."));

    // Left unsent, and another room hosted: its box empty.
    MCTestGuest::PressInRoom("leave");
    REQUIRE(SettleUntil(MCTestGuest::OnLan));
    MCTestGuest::HostFromLan(UnsentHostAddress, "Bob", "Second game", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    CHECK(typed().empty());
}

namespace
{
    /// <summary>The long word test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view LongWordHostAddress = "127.0.0.1:29240";
}

/// <summary>
/// Port-only (the WIP 14 review): a word longer than the room's chat column (a pasted link) breaks onto the next line,
/// as the map descriptions' do, rather than running off the column, cut.
/// </summary>
TEST_CASE_ISOLATED("game: a word longer than the room's chat column breaks onto the next line")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(LongWordHostAddress);
    MCTestGuest::HostOnLan("Bob", "Long words", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    MCRoomScreen& room = *RoomScreen();
    Rml::Element* say = MCTestGuest::ElementOf(room, "say");
    REQUIRE(say != nullptr);
    const auto sent = [&room, say](std::string_view line)
    {
        MCTestGuest::RealClickOn(*say);
        MCTestGuest::RealType(line);
        MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
        Settle();
        Rml::Element* last = LastChatLine(room);
        REQUIRE(last != nullptr);
        REQUIRE(last->GetInnerRML().find(line) != std::string::npos);
        return last;
    };

    Rml::Element* shortLine = sent("Hi");
    const float oneLine = shortLine->GetBox().GetSize().y;
    const float column = shortLine->GetParentNode()->GetBox().GetSize().x;
    // A pasted link longer than any window's column (within the line's 255 characters).
    constexpr size_t LinkTail = 120;
    Rml::Element* longLine = sent(std::format("https://example.com/maps/{}", std::string(LinkTail, 'x')));
    CHECK(longLine->GetBox().GetSize().y > oneLine);
    CHECK(longLine->GetScrollWidth() <= column + 1.0f);
}

namespace
{
    /// <summary>The fan maps' CHOOSE MAP test's host's address, so it can run beside the others (--jobs).</summary>
    constexpr std::string_view FanMapsHostAddress = "127.0.0.1:29301";
    /// <summary>The room packet the fan maps' tests copy under fan maps' names: Capture Base's (300,000 RP a team).</summary>
    constexpr std::string_view FanMapsCopied = "CPTRBASE";

    /// <summary>A test's scratch fan maps' table read in place of the game's, which is read again as it ends.</summary>
    class MCScratchFanMaps
    {
    public:
        MCScratchFanMaps(const std::filesystem::path& file, std::string_view json)
        {
            std::ofstream(file, std::ios::binary) << json;
            Read = MCFanMaps::Load(file);
        }

        MCScratchFanMaps(const MCScratchFanMaps&) = delete;
        MCScratchFanMaps& operator=(const MCScratchFanMaps&) = delete;
        ~MCScratchFanMaps()
        {
            if (const auto back = MCFanMaps::Load(MCFanMaps::DataFile()); !back)
            {
                SDL_Log("fan maps test: the game's table not read back: %s", back.error().c_str());
            }
        }

        std::expected<void, std::string> Read;
    };

    /// <summary>Room packets copied into the save folder for a test, taken away as it ends.</summary>
    class MCCopiedMaps
    {
    public:
        MCCopiedMaps() = default;
        MCCopiedMaps(const MCCopiedMaps&) = delete;
        MCCopiedMaps& operator=(const MCCopiedMaps&) = delete;
        ~MCCopiedMaps()
        {
            for (const std::string& file : _Files)
            {
                if (!MCFileSystem::RemoveFile(file))
                {
                    SDL_Log("fan maps test: %s not taken away", file.c_str());
                }
            }
        }

        /// <summary>Room packet <paramref name="from"/> copied as <paramref name="file"/>; whether it could be.</summary>
        bool Copy(std::string_view from, std::string_view file)
        {
            std::string path = GamePath(SavePath, file, MCMatchMapExtension);

            if (!MCFileSystem::CopyFile(GamePath(SavePath, from, MCMatchMapExtension), path))
            {
                return false;
            }

            _Files.push_back(std::move(path));
            return true;
        }

    private:
        std::vector<std::string> _Files;
    };
}

/// <summary>
/// Port-only (Redux HD, the fan maps): the fan maps' table (data/savegame/fan_maps.json, MCFanMaps) by a room packet's file,
/// as its name or a game path, case ignored: each map's name, credit line, whether CHOOSE MAP lists it and the points in
/// place of its file's; 1998's maps by its list (every map, when no table could be read); a description's and a
/// briefing's fixes, each a quote of the file's Latin-1 words: a line a cut leaves blank taken out, and a quote of two
/// identical lines fixed in each. A table that isn't the table is read as none.
/// </summary>
TEST_CASE("fan maps: the table names, credits, lists and fixes the fan maps by their room packet's file")
{
    const MCScratchFolder folder("fanmaps", "table");
    MCScratchFanMaps table(folder.Path() / "fan_maps.json", R"json({
        "original": ["ARENA.MPK", "captisld.mpk"],
        "maps": {
            "argepla.mpk": {"name": "Argepla", "by": "Overhauled by RizZen", "points": [600000, 450000],
                "description": [
                    {"quote": "!!!! JUMP CAPABLE MECHS ARE A MUST !!!!", "shown": "Jump-capable 'Mechs are a must."},
                    {"quote": "Integrated mixed tech by RizZ (2019)", "shown": ""},
                    {"quote": "capture one", "shown": "Capture one"},
                    {"quote": "capture one", "shown": "Capture one"},
                    {"quote": "Caf\u00e9", "shown": "Bar"}]},
            "winterna.mpk": {"listed": false}},
        "briefings": {"cArgePla.txt": [{"quote": "mechs", "shown": "'Mechs"}]}})json");
    REQUIRE(table.Read.has_value());

    for (const std::string_view file :
         {"ArgePla", "ARGEPLA.MPK", "data\\savegame\\ArgePla.mpk", "data/savegame/argepla"})
    {
        const MCTest::Scope scope{std::string(file)};
        const MCOptionalRef<const MCFanMaps::MCFanMap> map = MCFanMaps::Find(file);
        REQUIRE(map.has_value());
        CHECK_EQ(map->get().Name, std::string("Argepla"));
        CHECK_EQ(map->get().By, std::string("Overhauled by RizZen"));
        CHECK(map->get().Listed);
        CHECK(map->get().Points == std::optional(std::array<int32_t, 2>{600'000, 450'000}));
        CHECK(!MCFanMaps::Original(file));
    }

    REQUIRE(MCFanMaps::Find("winterna").has_value());
    CHECK(!MCFanMaps::Find("winterna")->get().Listed);
    CHECK(!MCFanMaps::Find("winterna")->get().Points.has_value());
    CHECK(!MCFanMaps::Find("arena").has_value());
    CHECK(MCFanMaps::Original("arena"));
    CHECK(MCFanMaps::Original("data\\savegame\\CAPTISLD.MPK"));
    // A player's own map, not in the table: a fan map, shown as written.
    CHECK(!MCFanMaps::Original("ZZMINE"));
    CHECK(!MCFanMaps::Find("ZZMINE").has_value());

    std::vector<std::string> lines = {"A vast network.",
                                      "",
                                      "!!!! JUMP CAPABLE MECHS ARE A MUST !!!!",
                                      "",
                                      "Integrated mixed tech by RizZ (2019)",
                                      "Team1: capture one",
                                      "Team2: capture one",
                                      "Caf\xe9 open."};
    const std::vector<std::string> fixed = {
        "A vast network.",    "",         "Jump-capable 'Mechs are a must.", "", "Team1: Capture one",
        "Team2: Capture one", "Bar open."};
    MCFanMaps::FixDescription("ArgePla", lines);
    CHECK(lines == fixed);
    // Another map's lines (1998's, or another copy's words) as written.
    std::vector<std::string> arena = {"!!!! JUMP CAPABLE MECHS ARE A MUST !!!!"};
    MCFanMaps::FixDescription("ARENA", arena);
    CHECK(arena == std::vector<std::string>{"!!!! JUMP CAPABLE MECHS ARE A MUST !!!!"});
    CHECK_EQ(MCFanMaps::FixBriefing("CARGEPLA.TXT", "%fc1Bring mechs.%n"), std::string("%fc1Bring 'Mechs.%n"));
    CHECK_EQ(MCFanMaps::FixBriefing("isArgePla.txt", "Bring mechs."), std::string("Bring mechs."));

    // Points that aren't two counts, and a fix beyond Latin-1: not read, so no fan maps (every map 1998's, as written).
    for (const std::string_view bad :
         {R"json({"original": ["ARENA.MPK"], "maps": {"a.mpk": {"points": [1, -2]}}})json",
          R"json({"original": ["ARENA.MPK"], "maps": {"a.mpk": {"points": [1]}}})json",
          R"json({"maps": {"a.mpk": {"description": [{"quote": "\u2019", "shown": "'"}]}}})json", "[1, 2]"})
    {
        const MCTest::Scope scope{std::string(bad)};
        const MCScratchFanMaps wrong(folder.Path() / "wrong.json", bad);
        CHECK(!wrong.Read.has_value());
        CHECK(!MCFanMaps::Find("ArgePla").has_value());
        CHECK(MCFanMaps::Original("ArgePla"));
    }

    // An install without fan maps has no table, which is no error: the same.
    CHECK(MCFanMaps::Load(folder.Path() / "none.json").has_value());
    CHECK(!MCFanMaps::Find("ArgePla").has_value());
    CHECK(MCFanMaps::Original("ArgePla"));
}

/// <summary>
/// Port-only (Redux HD, the fan maps): CHOOSE MAP lists 1998's maps, then the fan maps (a player's own too) under their
/// heading, each by their table: Belt Pirates Planetary's King of the Hill Deathmatch by its name, its credit line
/// under its name as picked, and 600,000 RP a team in place of its file's slip (chosen, the room starts with them); an
/// NA twin the table leaves out isn't listed. The keys go on from 1998's last map to the first fan map.
/// </summary>
TEST_CASE_ISOLATED("game: CHOOSE MAP lists the fan maps after 1998's, named, credited and pointed by their table")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());

    // The table as a release brings it: 1998's maps are the game's own, before the copies.
    std::string originals;

    for (const std::string& file : MCFileSystem::FindFiles(GamePath(SavePath, "*", MCMatchMapExtension)))
    {
        originals += std::format("{}\"{}\"", originals.empty() ? "" : ", ", file);
    }

    const MCScratchFolder folder("fanmaps", "choose");
    const MCScratchFanMaps table(folder.Path() / "fan_maps.json", std::format(R"json({{
        "original": [{}],
        "maps": {{
            "gskothdm.mpk": {{"name": "King of the Hill Deathmatch", "by": "By Belt Pirates Planetary",
                "points": [600000, 600000]}},
            "winterna.mpk": {{"listed": false}}}}}})json",
                                                                              originals));
    REQUIRE(table.Read.has_value());
    MCCopiedMaps copied;

    for (const std::string_view file : {"GSKothDM", "winterna", "ZZMINE"})
    {
        REQUIRE(copied.Copy(FanMapsCopied, file));
    }

    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(FanMapsHostAddress);
    MCTestGuest::HostOnLan("Bob", "Fan maps", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown() && !MCScreenChange::Running(); }));
    MCTestGuest::PressInRoom("choose-map");
    REQUIRE(ChooseMapWindowShown());
    MCChooseMapWindow& choose = *ChooseMapWindow();
    REQUIRE(SettleUntil([] { return !MCScreenChange::Running(); }));

    const std::vector<MCMatchMap>& maps = choose.Maps();
    const int first = choose.OriginalCount();
    REQUIRE(first > 0);
    REQUIRE_EQ(maps.size(), static_cast<size_t>(first) + 2);
    CHECK(std::ranges::none_of(maps | std::views::take(first), &MCMatchMap::Fan));
    CHECK(!HasMap(maps, "winterna"));
    // 1998's Swamp Rat without its first line, its name (shown above it); Caldera's "Caldera Deathmatch" kept.
    const auto startsWith = [](const MCMatchMap& map, std::string_view words)
    {
        return std::ranges::any_of(map.Description,
                                   [words](const std::string& line) { return line.starts_with(words); });
    };

    const auto swamp = std::ranges::find(maps, std::string("SWAMPRAT"), &MCMatchMap::File);
    REQUIRE(swamp != maps.end());
    CHECK(!startsWith(*swamp, "Swamp Rat"));
    CHECK(startsWith(*swamp, "Destroy all enemy forces."));
    const auto caldera = std::ranges::find(maps, std::string("CALDERA"), &MCMatchMap::File);
    REQUIRE(caldera != maps.end());
    CHECK(startsWith(*caldera, "Caldera Deathmatch"));
    // The fan maps by name: the player's own (as written: Capture Base), then King of the Hill Deathmatch.
    const MCMatchMap& koth = maps[static_cast<size_t>(first) + 1];
    CHECK(koth.Fan);
    CHECK_EQ(koth.File, std::string("GSKothDM"));
    CHECK_EQ(koth.Name, std::string("King of the Hill Deathmatch"));
    CHECK_EQ(koth.By, std::string("By Belt Pirates Planetary"));
    CHECK_EQ(koth.Team1Points, 600'000);
    CHECK_EQ(koth.Team2Points, 600'000);
    const MCMatchMap& mine = maps[static_cast<size_t>(first)];
    CHECK(mine.Fan);
    CHECK_EQ(mine.File, std::string("ZZMINE"));
    CHECK_EQ(mine.Name, std::string("Capture Base"));
    CHECK_EQ(mine.By, std::string());
    CHECK_EQ(mine.Team1Points, 300'000);

    // Down from 1998's last map: past the heading to the fan maps' first, then King of the Hill's, its credit shown.
    for (int press = 0; press < first && choose.Picked() < first - 1; ++press)
    {
        MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
        Settle();
    }

    REQUIRE_EQ(choose.Picked(), first - 1);
    CHECK_EQ(choose.PickBy(), std::string());
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    Settle();
    REQUIRE_EQ(choose.Picked(), first);
    CHECK_EQ(choose.PickBy(), std::string());
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    Settle();
    REQUIRE_EQ(choose.Picked(), first + 1);
    CHECK_EQ(choose.PickBy(), std::string("By Belt Pirates Planetary"));

    // Chosen: the room shows it by the table's name, each team starting with the table's points (its own name, which
    // the room sends, as written).
    choose.PressChoose();
    MCRoomModel& room = GlobalLog()->Room;
    REQUIRE(SettleUntil([&room] { return MCPort::StrICmp(room.LoadedMission, "GSKothDM") == 0; }));
    REQUIRE(SettleUntil([] { return RoomScreenShown() && RoomScreen()->Seen().Map == "King of the Hill Deathmatch"; }));
    CHECK_EQ(room.MissionName, std::string("Capture Base"));
    CHECK_EQ(room.Team1Points, 600'000);
    CHECK_EQ(room.Team2Points, 600'000);
}

namespace
{
    /// <summary>The chat history test's and the chat's sayers test's, so they can run beside the others (--jobs).</summary>
    constexpr std::string_view ChatHistoryHostAddress = "127.0.0.1:28953";
    constexpr std::string_view ChatSayersHostAddress = "127.0.0.1:28957";

    /// <summary>The room's chat's lines, in their box (look.rcss's .chat).</summary>
    Rml::Element& ChatLinesOf(const MCRoomScreen& room)
    {
        Rml::Element* lines = room.Document()->get().QuerySelector("#talk .chat-box > .chat-lines");
        REQUIRE(lines != nullptr);
        return *lines;
    }

    /// <summary>The room's chat's lines shown (RmlUi keeps the list's hidden template after them).</summary>
    std::vector<Rml::Element*> ShownChatLines(const MCRoomScreen& room)
    {
        Rml::ElementList lines;
        room.Document()->get().QuerySelectorAll(lines, "#talk .chat-line");
        std::erase_if(lines, [](const Rml::Element* line) { return !line->IsVisible(); });
        return lines;
    }

    float FootOf(Rml::Element& list)
    {
        return std::max(list.GetScrollHeight() - list.GetClientHeight(), 0.0f);
    }

    bool AtFoot(Rml::Element& list)
    {
        return list.GetScrollTop() >= FootOf(list) - ScrollSlack;
    }

    /// <summary>Whether <paramref name="line"/> shows whole inside <paramref name="list"/>'s room.</summary>
    bool ShownWhole(Rml::Element& line, Rml::Element& list)
    {
        const float top = line.GetAbsoluteTop();
        const float bottom = top + line.GetBox().GetSize(Rml::BoxArea::Border).y;
        const float listTop = list.GetAbsoluteTop() + list.GetClientTop();
        return top >= listTop - ScrollSlack && bottom <= listTop + list.GetClientHeight() + ScrollSlack;
    }

    /// <summary>Ann's line to all, as a guest's comes into the chat.</summary>
    void AnnSays(std::string_view text)
    {
        const int32_t annColour = GlobalLog()->PlayerColors[1];
        GlobalLog()->Chat->AddLine(std::format("%fc{}Ann: %fc{}{}", annColour, AllTextCode, text));
    }

    std::string EveningLine(int number)
    {
        return std::format("Line {} of the evening, said to keep the chat busy.", number);
    }
}

/// <summary>
/// Port-only (hotfix 0.8.1; the first tester's report: "the chat doesn't scroll", "copying chat lines and middle-mouse
/// scrolling"): the room's chat keeps a longer history than 1998's pane, shows its newest line, and stays on it as
/// lines come unless the player has scrolled up: the wheel, a finger, the keys (Page Up and Page Down from the line
/// box; Up from it into the lines, a line at a time). A line copies by a right-click, Enter or Ctrl+C on it: its sayer's
/// name and text on the clipboard, the line filled a moment.
/// </summary>
TEST_CASE_ISOLATED("game: the room's chat scrolls back through its history and copies a line")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(ChatHistoryHostAddress);
    MCTestGuest::HostOnLan("Bob", "Chat history", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();
    MCRmlSystem::KeepClipboardHere(true);
    constexpr int Filled = 60;
    int said = 0;

    for (; said < Filled; ++said)
    {
        AnnSays(EveningLine(said + 1));
    }

    room.Say("Map in a minute.", false);
    Settle();

    // Filled: the newest line shown whole at the foot, the older ones above it.
    Rml::Element& lines = ChatLinesOf(room);
    REQUIRE(lines.GetScrollHeight() > lines.GetClientHeight());
    CHECK(AtFoot(lines));
    REQUIRE(!ShownChatLines(room).empty());
    CHECK(ShownWhole(*ShownChatLines(room).back(), lines));
    SaveWindowShot("chat 1 filled");

    // The wheel up over the chat: scrolled up, and held there as lines come.
    const Rml::Vector2f middle = MiddleOf(lines);
    PixelMove(middle.x, middle.y, 1.0f / 15.0f);
    constexpr int32_t Notches = 3;
    RealWheel(Notches);
    Settle();
    CHECK(!AtFoot(lines));
    const float up = lines.GetScrollTop();
    AnnSays(EveningLine(++said));
    Settle();
    CHECK(std::abs(lines.GetScrollTop() - up) <= ScrollSlack);
    CHECK(!AtFoot(lines));
    SaveWindowShot("chat 2 scrolled up");

    // Page Down from the line box, to the foot: the newest line, kept as the next comes. Page Up scrolls up again.
    Rml::Element* say = MCTestGuest::ElementOf(room, "say");
    REQUIRE(say != nullptr);
    MCTestGuest::RealClickOn(*say);
    constexpr int MostPages = 10;

    for (int page = 0; page < MostPages && !AtFoot(lines); ++page)
    {
        RealKey(SDL_SCANCODE_PAGEDOWN);
    }

    CHECK(AtFoot(lines));
    AnnSays(EveningLine(++said));
    Settle();
    CHECK(AtFoot(lines));
    CHECK(ShownWhole(*ShownChatLines(room).back(), lines));
    RealKey(SDL_SCANCODE_PAGEUP);
    CHECK(!AtFoot(lines));
    RealKey(SDL_SCANCODE_PAGEDOWN);
    CHECK(AtFoot(lines));
    CHECK(room.Document()->get().GetContext()->GetFocusElement() == say);

    // Up from the line box: the newest line, then the one before; Enter copies it, its sayer named.
    RealKey(SDL_SCANCODE_UP);
    Rml::Context& context = *room.Document()->get().GetContext();
    CHECK(context.GetFocusElement() == ShownChatLines(room).back());
    RealKey(SDL_SCANCODE_UP);
    Rml::Element* focused = context.GetFocusElement();
    REQUIRE(focused != nullptr);
    REQUIRE(focused->IsClassSet("chat-line"));
    RealKey(SDL_SCANCODE_RETURN);
    CHECK_EQ(MCRmlSystem::ClipboardKeptHere(), "Ann: " + EveningLine(said - 1));
    CHECK(focused->IsClassSet("copied"));
    CHECK(SettleUntil([focused] { return !focused->IsClassSet("copied"); }));

    // Ctrl+C on it: copied the same.
    MCRmlSystem::KeepClipboardHere(true);
    RealChord(SDL_SCANCODE_LCTRL, SDL_KMOD_LCTRL, SDL_SCANCODE_C);
    CHECK_EQ(MCRmlSystem::ClipboardKeptHere(), "Ann: " + EveningLine(said - 1));
    CHECK(SettleUntil([focused] { return !focused->IsClassSet("copied"); }));

    // A right-click on a line: copied, filled for a moment.
    const std::vector<Rml::Element*> shown = ShownChatLines(room);
    constexpr size_t FromFoot = 4;
    REQUIRE(shown.size() > FromFoot);
    Rml::Element& clicked = *shown[shown.size() - FromFoot];
    MCTestGuest::RealClickOn(clicked, SDL_BUTTON_RIGHT);
    CHECK_EQ(MCRmlSystem::ClipboardKeptHere(), clicked.GetAttribute<Rml::String>("data-copy", ""));
    CHECK(MCRmlSystem::ClipboardKeptHere().starts_with("Ann: Line "));
    CHECK(clicked.IsClassSet("copied"));
    SaveWindowShot("chat 3 copied");
    CHECK(SettleUntil([&clicked] { return !clicked.IsClassSet("copied"); }));

    // Down from the line with the keys to the newest, then on to the line box.
    REQUIRE(context.GetFocusElement() == focused);
    RealKey(SDL_SCANCODE_DOWN);
    CHECK(context.GetFocusElement() == ShownChatLines(room).back());
    RealKey(SDL_SCANCODE_DOWN);
    CHECK(context.GetFocusElement() == say);

    // A finger on a touch screen dragged down the chat: scrolled up as far.
    REQUIRE(SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1"));
    REQUIRE_EQ(SDL_GetTouchDeviceType(SDL_MOUSE_TOUCHID), SDL_TOUCH_DEVICE_DIRECT);
    const Rml::Vector2i window = context.GetDimensions();
    const auto finger = [&window](uint32_t type, Rml::Vector2f at)
    {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchID = SDL_MOUSE_TOUCHID;
        event.tfinger.fingerID = 1;
        event.tfinger.windowID = SDL_GetWindowID(&MCInput::Display()->Window());
        event.tfinger.x = at.x / static_cast<float>(window.x);
        event.tfinger.y = at.y / static_cast<float>(window.y);
        MCInput::HandleEvent(event);
        MCTestGuest::Step();
    };

    const float foot = lines.GetScrollTop();
    constexpr float Dragged = 60.0f;
    constexpr int Steps = 4;
    finger(SDL_EVENT_FINGER_DOWN, middle);

    for (int step = 1; step <= Steps; ++step)
    {
        finger(SDL_EVENT_FINGER_MOTION, middle + Rml::Vector2f(0.0f, Dragged * static_cast<float>(step) / Steps));
    }

    finger(SDL_EVENT_FINGER_UP, middle + Rml::Vector2f(0.0f, Dragged));
    Settle();
    CHECK(lines.GetScrollTop() <= foot - Dragged + 1.0f);
    CHECK(SDL_ResetHint(SDL_HINT_MOUSE_TOUCH_EVENTS));

    // The history: the last MostLines, the oldest gone.
    const int more = static_cast<int>(MCLogChat::MostLines);

    for (int line = 0; line < more; ++line)
    {
        AnnSays(EveningLine(++said));
    }

    const MCLogChat& chat = *GlobalLog()->Chat;
    REQUIRE_EQ(chat.Lines.size(), MCLogChat::MostLines);
    CHECK(chat.Lines.back().Text.ends_with(EveningLine(said)));
    CHECK(chat.Lines.front().Text.ends_with(EveningLine(said - more + 1)));
    MCRmlSystem::KeepClipboardHere(false);
}

/// <summary>
/// Port-only (hotfix 0.8.1): who said a chat line. A line of MechCommander Online's room (its waiting players', the
/// host passing them on) is its sayer's, as a player's line: named in the colour of the match's player of that name,
/// or MCO's own white for one only in MCO's room; MCO's own lines (who joined) are the game's, grey. A player the room
/// hasn't numbered yet says a line named in no player's colour (the 1998 code read before the colours).
/// </summary>
TEST_CASE_ISOLATED("game: the chat names MCO's sayers and a sayer the room hasn't numbered")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MultiPlayer()->SessionManager->ConnectTcp(ChatSayersHostAddress);
    MCTestGuest::HostOnLan("Bob", "Chat sayers", 6);
    REQUIRE(SettleUntil([] { return RoomScreenShown(); }));
    MCRoomScreen& room = *RoomScreen();
    const std::shared_ptr<MCFidpPlayer> host = MultiPlayer()->SessionManager->MyPlayer();
    REQUIRE(host != nullptr);
    room.PressJoin(host->Id, MCRoomModel::Team1);
    Settle();
    REQUIRE(host->PlayerNumber >= 0);
    MCLogChat& chat = *GlobalLog()->Chat;
    const auto last = [&chat] { return MCChatView::Read(chat).back(); };

    chat.AddMcoLine(MCChatView::AsChatBytes("Bob: Ready when you are."));
    CHECK_EQ(last(),
             (MCChatView::MCLine{
                 .Name = "Bob", .Colour = MCChatView::ColourOf(host->PlayerNumber), .Text = "Ready when you are."}));
    chat.AddMcoLine(MCChatView::AsChatBytes("Clanner: Room for one more?"));
    CHECK_EQ(last(), (MCChatView::MCLine{.Name = "Clanner", .Colour = "white", .Text = "Room for one more?"}));
    chat.AddMcoLine(MCChatView::AsChatBytes("Clanner joined."));
    CHECK_EQ(last(), (MCChatView::MCLine{.Game = true, .Colour = "grey", .Text = "Clanner joined."}));

    const int32_t number = host->PlayerNumber;
    host->PlayerNumber = -1;
    chat.ProcessChatString(host->Id, "Which team?", AllTextCode);
    host->PlayerNumber = number;
    CHECK_EQ(last(), (MCChatView::MCLine{.Name = "Bob", .Colour = "grey", .Text = "Which team?"}));

    // Shown so: Clanner's name white, not the line grey.
    Settle();
    const std::vector<Rml::Element*> shown = ShownChatLines(room);
    constexpr size_t Clanner = 3;
    REQUIRE(shown.size() >= Clanner);
    Rml::Element& said = *shown[shown.size() - Clanner];
    CHECK(!said.IsClassSet("game"));
    const Rml::Element* name = said.QuerySelector(".name");
    REQUIRE(name != nullptr);
    CHECK(name->IsClassSet("white"));
}

/// <summary>
/// Port-only (hotfix 0.8.1; your pick, 2 Dec): the players whose game data can't be checked named by their game, in the
/// one dialog at the map's pick: those on base Redux (MCO's; their game says no rules), whose match plays without its
/// options, and those on an older Redux HD (its rules without the data's hash), each kind as a sentence names them.
/// </summary>
TEST_CASE_ISOLATED("game: the room names who plays base Redux and who an older Redux HD, once")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Address = "127.0.0.1:28880";
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(Address);
    MCTestGuest::HostOnLan("Commander", "Mixed game", 6);
    Settle();
    REQUIRE(manager.DirectPlay != nullptr);
    const uint32_t hostId = manager.MyPlayer()->Id;
    constexpr std::string_view Mission = "ARENA";
    const std::string missionFile = GamePath(SavePath, Mission, ".mpk");
    Guest ann("Ann");
    Guest bob("Bob");
    Guest cal("Cal");

    for (Guest* guest : {&ann, &bob, &cal})
    {
        REQUIRE(guest->Join(*manager.DirectPlay, Address));
        REQUIRE(SettleUntil([guest] { return MCTestGuest::RoomShows(guest->Id()); }));
        REQUIRE(manager.AddPlayerToGroup(MultiPlayer()->AllPlayerGroupID, guest->Id()));
        guest->AnswerFiles(FirstFourBytes(missionFile));
    }

    // Ann and Bob on base Redux (no rules said); Cal on an older Redux HD.
    cal.SendRules(hostId, MCMatchRule::Supported & ~MCMatchRule::DataHashV2);
    Settle();
    MCMenuDialog& dialog = *GlobalLog()->Message;
    GlobalLog()->Room.LoadMission(Mission);
    CHECK(SettleUntil([&] { return dialog.Text != LoadGameString(0xac, 0xfe); }));
    CHECK(dialog.IsShowing());
    CHECK_EQ(dialog.Text,
             std::string("Ann and Bob are playing Redux, not Redux HD.\n"
                         "Match options are off until they upgrade.\n"
                         "Cal is playing an older Redux HD.\n"
                         "Newer match options are off, and a difference in their game data won't be caught."));
    SaveWindowShot("unchecked 3 two kinds");
    ClickOk();
    CHECK(SettleUntil([&]
                      { return ann.MissionsLoaded() == 1 && bob.MissionsLoaded() == 1 && cal.MissionsLoaded() == 1; }));
    CHECK(!dialog.IsShowing());
}
