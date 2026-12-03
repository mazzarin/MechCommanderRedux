#include "stdafx.h"
#include "MCTest.h"
#include "MCInternetSpots.h"
#include "MCMenusPictures.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "fakes/MCFakeMcoRelay.h"
#include "fakes/MCFakeMcoService.h"
#include "fakes/MCServiceScript.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCChatView.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCGamesScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRegistrySettings.h"
#include "logistics/MCRoomScreen.h"
#include "main/MCGameContext.h"
#include "mission/MCMission.h"
#include "mission/MCResultsMenu.h"
#include "network/MCMcoBridge.h"
#include "network/MCMcoKeys.h"
#include "network/MCMcoRooms.h"
#include "network/MCMcoSeats.h"
#include "network/MCMcoSwitch.h"
#include "network/MCMultiPlayer.h"
#include "network/MCRoomEnd.h"
#include "platform/MCFileSystem.h"
#include "sprite/MCSceneLights.h"
#include "sprite/MCWeather.h"
#include "ui/MCRmlDialog.h"

#include <filesystem>
#include <format>
#include <functional>
#include <span>
#include <vector>

// Port-only (Redux HD; SPEC-mco-rooms.md): MechCommander Online's rooms in INTERNET's list like any other game, its
// player a guest under INTERNET's name with no sign-in: the rooms beside the service's games, JOIN GAME on an open room
// and a locked one (its password's window), the room's players and whom it waits for, its chat, LEAVE, the room closing
// under the player or its host removing them, and a match joined through the stand-in relay (tests/fakes/MCFakeMcoRelay.h) into the session screen and
// back to the room. Against a stand-in MCO (tests/fakes/MCFakeMcoService.h). --shots saves each step's screen.

using MCTestGuest::DialogText;
using MCTestGuest::HostFrom;
using MCTestGuest::InRoom;
using MCTestGuest::OnInternet;
using MCTestGuest::PressDialogOk;
using MCTestGuest::Settle;
using MCTestGuest::SettleUntil;
using Json = nlohmann::json;
using Rows = std::vector<std::string>;

namespace
{
    constexpr std::string_view Service = MCFakeGames::ServiceUrl;
    constexpr auto PollLeast = std::chrono::milliseconds(20);
    constexpr auto PollMost = std::chrono::milliseconds(30);
    /// <summary>Past MCGamesList::McoListWait by this, the wait is surely over.</summary>
    constexpr auto PastWait = MCGamesList::McoListWait + std::chrono::milliseconds(500);

    const std::string SolarisId(MCMcoApi::ClientIdDigits, '1');
    const std::string BunkerId(MCMcoApi::ClientIdDigits, '2');
    const std::string RaidId(MCMcoApi::ClientIdDigits, '3');
    constexpr std::string_view BunkerPassword = "rook";

    /// <summary>The window the shots are drawn at, as a player's 16:9 one.</summary>
    constexpr MCMenusPictures::MCWindowSize ShotWindow{1280, 720};

    /// <summary>What the menus show now, drawn on the software path; --shots saves it as <paramref name="name"/>.</summary>
    void Shot(std::string_view name)
    {
        // The hash isn't checked: these frames are for the eye.
        static_cast<void>(MCMenusPictures::MenusDrawnAt(ShotWindow, name));
    }

    /// <summary>MCO in the test's game for the scope's time (its thread stopped as it ends).</summary>
    struct MCMcoScope
    {
        explicit MCMcoScope(MCMcoSetup setup) { MCMcoRooms::Setup(std::move(setup)); }
        ~MCMcoScope() { MCMcoRooms::Release(); }
        MCMcoScope(const MCMcoScope&) = delete;
        MCMcoScope& operator=(const MCMcoScope&) = delete;
    };

    /// <summary>
    /// MCO's switch as a game that has heard nothing, however the test ends (the user folder is the next test's).
    /// </summary>
    struct MCSwitchRestore
    {
        MCSwitchRestore() = default;
        MCSwitchRestore(const MCSwitchRestore&) = delete;
        MCSwitchRestore& operator=(const MCSwitchRestore&) = delete;
        ~MCSwitchRestore()
        {
            MCMcoSwitch::Heard({.Rooms = true, .Hosts = false});
            // Its write done, so the next test's folder has it.
            MCMcoSwitch::ReadAgainForTests();
        }
    };

    /// <summary>
    /// MCO's lobby as these tests have it: BOB's Solaris Night (BOB READY, CLANNER not), ANN's Bunker (locked), and
    /// CAT's Night raid, in battle.
    /// </summary>
    void ThreeRooms(MCFakeMcoService::MCService& mco)
    {
        mco.AddRoom(MCFakeMcoService::OthersRoom(SolarisId, "Solaris Night"));
        mco.AddPlayer(SolarisId, "BOB", true, true);
        mco.AddPlayer(SolarisId, "CLANNER", false);
        MCFakeMcoService::MCService::MCRoom bunker = MCFakeMcoService::OthersRoom(BunkerId, "Bunker");
        bunker.MaxPlayers = 4;
        bunker.Password = std::string(BunkerPassword);
        mco.AddRoom(std::move(bunker));
        mco.AddPlayer(BunkerId, "ANN", true, true);
        mco.AddRoom(MCFakeMcoService::OthersRoom(RaidId, "Night raid"));
        mco.AddPlayer(RaidId, "CAT", true, true);
        mco.AddPlayer(RaidId, "DAN", true);
        mco.AddPlayer(RaidId, "EVE", true);
        mco.StartMatch(RaidId);
    }

    /// <summary>Whether <see cref="MCStandIns"/> have MCO's relay, for the matches a host's LET IN starts.</summary>
    enum class MCRelayed : uint8_t
    {
        No,
        Yes,
    };

    /// <summary>
    /// INTERNET's stand-ins for the scope's time: the service's scripted list, its games' stand-in (for a game hosted),
    /// and MCO's lobby with <see cref="ThreeRooms"/>, its player MCO's guest; MCO's relay when asked for.
    /// </summary>
    struct MCStandIns
    {
        MCServiceScript::ListScript List;
        MCFakeGames::MCFakeGamesService Games;
        MCInternetSpots::MCServicesScope Scope{List, Games};
        MCFakeMcoService::MCService Mco;
        std::optional<MCFakeMcoRelay::MCRelay> Relay;
        std::optional<MCMcoScope> McoScope;

        explicit MCStandIns(MCRelayed relayed = MCRelayed::No)
        {
            ThreeRooms(Mco);
            std::function<MCMcoBridge::MCDial(const MCMcoApi::MCMatch&)> dial;

            if (relayed == MCRelayed::Yes)
            {
                Relay.emplace();
                REQUIRE(Relay->Port() != 0);
                dial = [this](const MCMcoApi::MCMatch&) { return Relay->Dial(); };
            }

            McoScope.emplace(MCFakeMcoService::Setup(Mco, std::make_shared<MCFakeMcoService::MCMemoryKeys>(),
                                                     std::move(dial), MCFakeMcoService::Content, PollLeast, PollMost));
        }

        MCStandIns(const MCStandIns&) = delete;
        MCStandIns& operator=(const MCStandIns&) = delete;
    };

    /// <summary>INTERNET's screen (made by its first opening).</summary>
    MCGamesScreen& Internet()
    {
        const MCGuiHandle<MCGamesScreen> screen = MCTestGuest::Games(MCGamesWhere::Internet);
        REQUIRE(screen);
        return *screen;
    }

    /// <summary>The service's list with its one game, Bob's.</summary>
    Json BobsListing()
    {
        return MCInternetSpots::Listing(
            {MCServiceScript::ListedGame("K7QF", "Bob's game", {"Bob", "Ann"}, 6, nullptr, MCInternetSpots::Version)},
            3, 0);
    }

    /// <summary>INTERNET opened from MULTIPLAYER, the service's list not yet come.</summary>
    MCGamesScreen& OpenInternet()
    {
        MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
        Settle();
        MCTestGuest::PressInternet();
        REQUIRE(SettleUntil([] { return OnInternet(); }));
        return Internet();
    }

    /// <summary>INTERNET opened from MULTIPLAYER, the service's one game listed and MCO's three rooms with it.</summary>
    MCGamesScreen& OpenWithRooms(MCServiceScript::ListScript& list, size_t rows)
    {
        MCGamesScreen& screen = OpenInternet();
        list.Send(BobsListing());
        REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == rows; }));
        return screen;
    }

    /// <summary>BOB's game, on another computer: it hosts the match's session on its port, its MCO helper's bridge on
    /// the relay, ready for BOB's START.</summary>
    struct MCBobsGame
    {
        MCTestGuest::Host Game;
        std::unique_ptr<MCMcoBridge::MCHost> Bridge;

        explicit MCBobsGame(MCFakeMcoRelay::MCRelay& relay)
        {
            const uint16_t port = MCMcoBridge::FreeGamePort();
            REQUIRE(port != 0);
            REQUIRE(Game.Open(std::to_string(port), "BOB", "MCO 0123456789ab", 0, 3));
            auto bridge = MCMcoBridge::MCHost::Start(relay.Dial(), "host-ticket", port, {});
            REQUIRE(bridge.has_value());
            Bridge = std::move(*bridge);
        }

        ~MCBobsGame() { Bridge->Stop(); }
        MCBobsGame(const MCBobsGame&) = delete;
        MCBobsGame& operator=(const MCBobsGame&) = delete;
    };

    /// <summary>MCO with the relay's dial, in the test's game.</summary>
    MCMcoSetup RelaySetup(MCFakeMcoService::MCService& mco, MCFakeMcoRelay::MCRelay& relay)
    {
        return MCFakeMcoService::Setup(
            mco, std::make_shared<MCFakeMcoService::MCMemoryKeys>(), [&relay](const MCMcoApi::MCMatch&)
            { return relay.Dial(); }, MCFakeMcoService::Content, PollLeast, PollMost);
    }

    bool Has(const Rows& rows, std::string_view row)
    {
        return std::ranges::find(rows, row) != rows.end();
    }

    /// <summary>
    /// The row of the game named <paramref name="name"/>, picked as a player picks it: a click, the focus with the pick
    /// (a window closed over INTERNET gives the focus back to its row, which picks again).
    /// </summary>
    void PickNamed(MCGamesScreen& screen, std::string_view name)
    {
        Settle();
        const std::span<const MCListedGame> games = screen.List().Games();
        const auto found = std::ranges::find(games, name, &MCListedGame::Name);
        REQUIRE(found != games.end());
        const std::vector<Rml::Element*> rows = MCTestGuest::RowsOf(screen);
        const auto row = static_cast<size_t>(found - games.begin());
        REQUIRE(row < rows.size());
        MCTestGuest::RealClickOn(*rows[row]);
        Settle();
        REQUIRE_EQ(screen.Seen().PickName, std::string(name));
    }
}

TEST_CASE_ISOLATED("game: INTERNET lists MechCommander Online's rooms with the service's games, its player a guest "
                   "under INTERNET's name, and joins one: its players and whom it waits for, then LEAVE")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":3})", asked), Service,
                                      MCInternetSpots::Version);
    MCFakeMcoService::MCService mco;
    ThreeRooms(mco);
    const auto keys = std::make_shared<MCFakeMcoService::MCMemoryKeys>();
    const MCMcoScope mcoScope(MCFakeMcoService::Setup(mco, keys, {}, MCFakeMcoService::Content, PollLeast, PollMost));
    REQUIRE(MCTestGame::StartLogistics());
    // A player who entered a name before (the worker's user folder may hold none, or an earlier test's).
    SaveUserName("Commander");

    // One list: the service's game and MCO's rooms, open ones first, a locked one so, the one in battle last. No
    // sign-in: the player is MCO's guest under INTERNET's name, kept for the next start.
    MCGamesScreen& screen = OpenWithRooms(list, 4);
    CHECK((screen.Seen().Rows == Rows{"Bob's game | 2/6 | Europe | Open", "Solaris Night | 2/6 |  | Open",
                                      "Bunker | 1/4 |  | Locked", "Night raid | 3/6 |  | In battle"}));
    REQUIRE(keys->Now().has_value());
    CHECK(keys->Now()->AccountToken.empty());
    CHECK_EQ(keys->Now()->Username, screen.PlayerName());
    CHECK_EQ(mco.LastFields("register_peer")["username"], screen.PlayerName());
    CHECK(DialogText().empty());
    Shot("mco internet 1 list");

    // A room picked: its host, and how many play.
    PickNamed(screen, "Solaris Night");
    CHECK_EQ(screen.Seen().PickName, "Solaris Night");
    CHECK((screen.Seen().PickPlayers == Rows{"BOB"}));
    CHECK((screen.Seen().PickLines == Rows{"Public"}));
    CHECK(screen.Seen().CanJoin);
    PickNamed(screen, "Bunker");
    CHECK((screen.Seen().PickLines == Rows{"Needs a password"}));
    Shot("mco internet 2 locked picked");
    PickNamed(screen, "Night raid");
    CHECK(!screen.Seen().CanJoin);

    // JOIN GAME on the open room, under the name typed: the list becomes its players, READY or not (the player READY
    // throughout, as MCO's launcher is), the line says whom it waits for, and LEAVE takes the buttons' place.
    screen.SetPlayerName("Hawkeye");
    PickNamed(screen, "Solaris Night");
    screen.PressJoin();
    REQUIRE(SettleUntil([&] { return screen.Seen().InRoom && screen.Seen().RoomPlayers.size() == 3; }));
    CHECK_EQ(screen.Seen().RoomName, "Solaris Night");
    CHECK_EQ(screen.Seen().RoomLine, "Waiting for BOB to start.");
    CHECK((screen.Seen().RoomPlayers == Rows{"BOB | HOST | Ready", "CLANNER | Not ready", "Hawkeye | Ready"}));
    CHECK_EQ(mco.LastFields("register_peer")["username"], "Hawkeye");
    CHECK_EQ(keys->Now()->Username, "Hawkeye");
    CHECK(DialogText().empty());
    CHECK(OnInternet());

    // The room's chat under whom it waits for: MCO's own lines and the players', the keys in its box from the start.
    mco.Say(SolarisId, "BOB", "gl hf");
    REQUIRE(SettleUntil([&] { return Has(screen.Seen().RoomChat, "BOB: gl hf"); }));
    CHECK((screen.Seen().RoomChat == Rows{"Hawkeye joined the room.", "BOB: gl hf"}));
    Rml::Element* say = MCTestGuest::ElementOf(screen, "room-say");
    REQUIRE(say != nullptr);
    REQUIRE(say->GetContext() != nullptr);
    CHECK(say->GetContext()->GetFocusElement() == say);
    Rows hints;

    for (const MCRmlKeyHint& hint : screen.Keys)
    {
        hints.push_back(std::format("{} {}", hint.Key, hint.Does));
    }

    CHECK((hints == Rows{"ENTER Say", "ESC Leave"}));

    // Typed and Enter: said in MCO's room, the box emptied, the keys still in it.
    MCTestGuest::RealClickOn(*say);
    MCTestGuest::RealType("On my way");
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([&] { return Has(screen.Seen().RoomChat, "Hawkeye: On my way"); }));
    CHECK(SettleUntil(
        [&]
        {
            const std::vector<Json> lines = mco.MessagesIn(SolarisId);
            return !lines.empty() && lines.back().value("message", std::string()) == "On my way";
        }));
    CHECK_EQ(say->GetAttribute<Rml::String>("value", "unread"), std::string());
    CHECK(say->GetContext()->GetFocusElement() == say);
    Shot("mco internet 3 room");

    // LEAVE: the list again, out of MCO's room. Port-only (the WIP 15 review): a line typed and not sent stays in that
    // room: its box (hidden out of a room) empty for the next.
    MCTestGuest::RealType("Wait for me");
    Settle();
    REQUIRE_EQ(say->GetAttribute<Rml::String>("value", ""), std::string("Wait for me"));
    screen.PressLeave();
    REQUIRE(SettleUntil([&] { return !screen.Seen().InRoom; }));
    CHECK_EQ(say->GetAttribute<Rml::String>("value", "unread"), std::string());
    CHECK(!MCMcoRooms::Now().Seen().Room.has_value());
    CHECK_EQ(screen.Seen().Rows.size(), size_t{4});
    CHECK(OnInternet());
}

TEST_CASE_ISOLATED("game: a locked MechCommander Online room asks for its password, a wrong one is refused, and the "
                   "room closing under the player says so over the list")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":3})", asked), Service,
                                      MCInternetSpots::Version);
    MCFakeMcoService::MCService mco;
    ThreeRooms(mco);
    const MCMcoScope mcoScope(MCFakeMcoService::Setup(mco, std::make_shared<MCFakeMcoService::MCMemoryKeys>(), {},
                                                      MCFakeMcoService::Content, PollLeast, PollMost));
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenWithRooms(list, 4);

    // JOIN GAME on the locked room: its window, the room named over PASSWORD.
    PickNamed(screen, "Bunker");
    screen.PressJoin();
    Settle();
    REQUIRE(screen.PasswordWindow());
    CHECK(screen.PasswordWindow()->Document().has_value());
    Shot("mco internet 4 password");

    // A wrong password: MCO's refusal said over the list, the player not in the room.
    screen.PasswordWindow()->SetTyped("knight");
    screen.PasswordWindow()->PressJoin();
    REQUIRE(SettleUntil([] { return DialogText() == "Wrong room password."; }));
    CHECK(!screen.Seen().InRoom);
    Shot("mco internet 5 wrong password");
    PressDialogOk();

    // The right one, typed and Enter (the window's JOIN GAME, as its hint says): in the room.
    screen.PressJoin();
    Settle();
    REQUIRE(screen.PasswordWindow());
    Rml::Element* box = MCTestGuest::ElementOf(*screen.PasswordWindow().Lock(), "password");
    REQUIRE(box != nullptr);
    MCTestGuest::RealClickOn(*box);
    MCTestGuest::RealType(BunkerPassword);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([&] { return screen.Seen().InRoom; }));
    CHECK_EQ(screen.Seen().RoomLine, "Waiting for ANN to start.");

    // Its host leaves: the room closes, said over the list, which is back.
    mco.HostLeaves(BunkerId);
    REQUIRE(SettleUntil([] { return DialogText() == "ANN left. The room has closed."; }));
    CHECK(!screen.Seen().InRoom);
    Shot("mco internet 6 room closed");
    PressDialogOk();
    REQUIRE(SettleUntil([&] { return DialogText().empty(); }));
    CHECK(OnInternet());
}

TEST_CASE_ISOLATED("game: the host's START in a MechCommander Online room takes the game through the relay into the "
                   "match's session screen, its chat carrying on from the room's, and its host's game leaving comes "
                   "back to the room")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":3})", asked), Service,
                                      MCInternetSpots::Version);
    MCFakeMcoService::MCService mco;
    ThreeRooms(mco);
    MCFakeMcoRelay::MCRelay relay;
    REQUIRE(relay.Port() != 0);
    const MCMcoScope mcoScope(RelaySetup(mco, relay));
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenWithRooms(list, 4);
    screen.SetPlayerName("Hawkeye");
    PickNamed(screen, "Solaris Night");
    screen.PressJoin();
    REQUIRE(SettleUntil([&] { return screen.Seen().InRoom; }));
    mco.Say(SolarisId, "BOB", "gl hf");
    REQUIRE(SettleUntil([&] { return Has(screen.Seen().RoomChat, "BOB: gl hf"); }));
    MCBobsGame bobs(relay);

    // BOB's START: the game connects through the relay and opens the match's session screen, in the match as BOB's
    // room's players see it (its polls say its game is running).
    mco.StartMatch(SolarisId);
    REQUIRE(SettleUntil([] { return InRoom(); }));

    // The room's chat goes on in the match's (the session screen's and the briefing's), as INTERNET showed it: MCO's
    // own line the game's, BOB's line his, named (hotfix 0.8.1).
    Rows carried;

    for (const MCChatView::MCLine& line : MCChatView::Read(*GlobalLog()->Chat))
    {
        carried.push_back(line.Game ? line.Text : std::format("{} said {}", line.Name, line.Text));
    }

    CHECK((carried == Rows{"Hawkeye joined the room.", "BOB said gl hf"}));
    REQUIRE(MultiPlayer() != nullptr);
    CHECK(MultiPlayer()->SessionManager->CurrentSession() != nullptr);
    CHECK_EQ(MCMcoRooms::Now().Seen().Match, MCMcoMatchStage::Playing);
    CHECK(SettleUntil(
        [&] { return mco.LastFieldsFrom("room_poll", screen.PlayerName())["redux_process_running"] == "1"; }));
    CHECK_EQ(bobs.Game.Joined().size(), size_t{1});
    CHECK_EQ(RoomPlace(), "Internet");

    // Port-only (hotfix 0.8.1; the tester's note): a line to all in the match's chat is said in MCO's room too, from
    // the game's own seat, where a base Redux host on its READY ROOM (no chat) reads it; a team's line isn't.
    const auto inMco = [&](std::string_view text)
    {
        return std::ranges::any_of(
            mco.MessagesIn(SolarisId), [&](const Json& line)
            { return line.value("username", "") == screen.PlayerName() && line.value("message", "") == text; });
    };

    MCChatView::Say("to my team", true);
    MCChatView::Say("on my way", false);
    CHECK(SettleUntil([&] { return inMco("on my way"); }));
    CHECK(!inMco("to my team"));
    CHECK_EQ(std::ranges::count_if(MCChatView::Read(*GlobalLog()->Chat),
                                   [](const MCChatView::MCLine& line) { return line.Text == "on my way"; }),
             1);
    Shot("mco internet 7 match");

    // BOB's game leaving: back to INTERNET, in BOB's room, the match closed played.
    bobs.Game.Close();
    REQUIRE(SettleUntil([&] { return OnInternet() && screen.Seen().InRoom; }));
    CHECK(SettleUntil([&] { return MCMcoRooms::Now().Seen().Match == MCMcoMatchStage::None; }));
    CHECK_EQ(screen.Seen().RoomName, "Solaris Night");
    Shot("mco internet 8 back in room");
}

TEST_CASE_ISOLATED("game: a player removed from a MechCommander Online room is told who removed them over INTERNET's "
                   "list, in the room or in its match, in one dialog")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":3})", asked), Service,
                                      MCInternetSpots::Version);
    MCFakeMcoService::MCService mco;
    ThreeRooms(mco);
    MCFakeMcoRelay::MCRelay relay;
    REQUIRE(relay.Port() != 0);
    const MCMcoScope mcoScope(RelaySetup(mco, relay));
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenWithRooms(list, 4);
    screen.SetPlayerName("Hawkeye");

    // In the room: BOB removes the player, said over the list, which is back.
    PickNamed(screen, "Solaris Night");
    screen.PressJoin();
    REQUIRE(SettleUntil([&] { return screen.Seen().InRoom; }));
    mco.Kick(SolarisId, "Hawkeye", "BOB");
    REQUIRE(SettleUntil([] { return DialogText() == "BOB removed you from the room."; }));
    CHECK(!screen.Seen().InRoom);
    Shot("mco internet 9 removed");
    PressDialogOk();
    REQUIRE(SettleUntil([&] { return DialogText().empty(); }));
    CHECK(OnInternet());
    CHECK_EQ(screen.Seen().Rows.size(), size_t{4});

    // Back in, and in BOB's match: removed there, the match ends and INTERNET's list is back, with that one line.
    screen.PressJoin();
    REQUIRE(SettleUntil([&] { return screen.Seen().InRoom; }));
    MCBobsGame bobs(relay);
    mco.StartMatch(SolarisId);
    REQUIRE(SettleUntil([] { return InRoom(); }));
    REQUIRE(SettleUntil([] { return MCMcoRooms::Now().Seen().Match == MCMcoMatchStage::Playing; }));
    mco.Kick(SolarisId, "Hawkeye", "BOB");
    REQUIRE(SettleUntil([] { return OnInternet() && !DialogText().empty(); }));
    CHECK_EQ(DialogText(), "BOB removed you from the room.");
    CHECK(!screen.Seen().InRoom);
    CHECK(MultiPlayer() == nullptr || MultiPlayer()->SessionManager->CurrentSession() == nullptr);
    PressDialogOk();
    REQUIRE(SettleUntil([&] { return DialogText().empty(); }));
    // No second dialog (the match's own ending) after it.
    Settle();
    CHECK(DialogText().empty());
    CHECK(OnInternet());
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch": its hosts part is the host's MCO room's (off until the list says), its rooms part
/// INTERNET's, kept in the user folder for the next start.
/// </summary>
TEST_CASE("mco internet: the switch's hosts part turns hosting on MCO on or off, and its rooms part is kept for the "
          "next start")
{
    const MCSwitchRestore restore;
    MCMcoSwitch::Heard({.Rooms = false, .Hosts = true});
    CHECK(!MCMcoSwitch::RoomsOn());
    CHECK(MCMcoSeats::HostsOn());
    MCMcoSwitch::ReadAgainForTests();
    CHECK(!MCMcoSwitch::RoomsOn());

    MCMcoSwitch::Heard({.Rooms = true, .Hosts = false});
    CHECK(MCMcoSwitch::RoomsOn());
    CHECK(!MCMcoSeats::HostsOn());
    MCMcoSwitch::ReadAgainForTests();
    CHECK(MCMcoSwitch::RoomsOn());
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch": its rooms part is kept in a file of its own, so the device's seed in mco.cfg is
/// never written over by it (MCO would see a new device each start), nor the switch by the seed (a switch turned off
/// would come back on); an earlier build's switch found in mco.cfg is moved to the switch's file.
/// </summary>
TEST_CASE_ISOLATED("game: MCO's switch and the device's seed are kept in two files, neither written over by the other")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // The test's settings folder plays the user folder, which keeps both files in a plain start.
    const MCSwitchRestore restore;
    const std::filesystem::path user = MCTest::SettingsFolder();
    REQUIRE(!user.empty());
    const auto seed = MCMcoDeviceSeed(user);
    REQUIRE(seed.has_value());
    CHECK_EQ(MCMcoDeviceSeed(user), seed);

    // The switch turned off and kept: the seed stays, and the switch reads off at the next start.
    MCMcoSwitch::Heard({.Rooms = false, .Hosts = false});
    // Port-only (Redux HD): written on a thread of its own; done by the next start's read.
    MCMcoSwitch::ReadAgainForTests();
    REQUIRE(std::filesystem::exists(user / MCMcoSwitchFile));
    CHECK_EQ(MCMcoDeviceSeed(user), seed);
    MCMcoSwitch::ReadAgainForTests();
    CHECK(!MCMcoSwitch::RoomsOn());

    // An earlier build's switch in the seed's place: moved to the switch's file, still off, and a new seed made.
    std::filesystem::rename(user / MCMcoSwitchFile, user / MCMcoSeedFile);
    const auto made = MCMcoDeviceSeed(user);
    REQUIRE(made.has_value());
    CHECK(made != seed);
    CHECK_EQ(MCMcoDeviceSeed(user), made);
    MCMcoSwitch::ReadAgainForTests();
    CHECK(!MCMcoSwitch::RoomsOn());
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch", in INTERNET: MCO's rooms show while its rooms part is on (on until the service has
/// said), hidden and out of MCO's lobby while it's off, the last said kept for the next start; INTERNET's games are hosted
/// on MCO only once the service has said its hosts part is on.
/// </summary>
TEST_CASE_ISOLATED(
    "game: INTERNET shows MechCommander Online's rooms only while the service's switch says so, and hosts "
    "there only once it has said")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());

    // A list that says nothing of the switch: MCO's rooms show, and nothing is hosted there.
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    CHECK(!MCMcoSeats::HostsOn());
    const auto withSwitch = [](bool rooms, bool hosts)
    {
        Json listing = BobsListing();
        listing["mco"] = {{"rooms", rooms}, {"hosts", hosts}};
        return listing;
    };

    // MCO's rooms off: the service's game alone; hosting on MCO on. Kept for the next start.
    standIns.List.Send(withSwitch(false, true));
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 1; }));
    CHECK((screen.Seen().Rows == Rows{"Bob's game | 2/6 | Europe | Open"}));
    CHECK(MCMcoSeats::HostsOn());
    MCMcoSwitch::ReadAgainForTests();
    CHECK(!MCMcoSwitch::RoomsOn());

    // On again: MCO's rooms back; hosting there off.
    standIns.List.Send(withSwitch(true, false));
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 4; }));
    CHECK(!MCMcoSeats::HostsOn());
}

/// <summary>
/// SPEC-mco-hosting.md's "On MCO": a game on both shows once, MCO's room of it left out as the service's list passes on
/// its id and name (a private game's too, unlisted); the same id under another name shows, so a game naming another's
/// room hides nothing.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET leaves out MechCommander Online's room of a game on the service, by its id and name "
                   "together")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);

    // Solaris Night's id and name: a game of the service's (private, so not listed); Bunker's id under another name.
    Json listing = BobsListing();
    listing["mcoRooms"] = Json::array(
        {Json{{"id", SolarisId}, {"name", "Solaris Night"}}, Json{{"id", BunkerId}, {"name", "Not the bunker"}}});
    standIns.List.Send(listing);
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 3; }));
    CHECK((screen.Seen().Rows ==
           Rows{"Bob's game | 2/6 | Europe | Open", "Bunker | 1/4 |  | Locked", "Night raid | 3/6 |  | In battle"}));

    // That game gone from the service: MCO's room shows again.
    standIns.List.Send(BobsListing());
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 4; }));
}

/// <summary>
/// SPEC-mco-hosting.md's "On MCO": the internet game's own MCO room is the room screen's. INTERNET never shows it, not
/// while it's hosted nor as it's let go after the host's LEAVE (the live test of 27 Nov showed it there a few seconds).
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET never shows the internet game's own MechCommander Online room, nor as it's let go")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr uint16_t GamePort = 28881;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);

    MCMcoRooms::Now().HostBoth({.Name = "Steel Rain", .MaxPlayers = 6, .Password = "K7QF", .GamePort = GamePort});
    REQUIRE(SettleUntil(
        []
        {
            const MCMcoSeen seen = MCMcoRooms::Now().Seen();
            return seen.Room.has_value() && seen.Room->Both;
        }));
    Settle();
    CHECK(!screen.Seen().InRoom);
    CHECK(DialogText().empty());

    MCMcoRooms::Now().LeaveBoth();
    REQUIRE(SettleUntil([] { return !MCMcoRooms::Now().Seen().Room.has_value(); }));
    Settle();
    CHECK(!screen.Seen().InRoom);
    CHECK(DialogText().empty());
}

/// <summary>
/// SPEC-mco-hosting.md's "On MCO": MCO's rooms wait for the service's list (its games' own MCO rooms are in it), at most
/// MCGamesList::McoListWait: none while it waits, then MCO's rooms alone; the list come, MCO's copy of its game goes.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET's MechCommander Online rooms wait for the service's list, 3 seconds at most, and "
                   "its games' copies go as it comes")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    // Taken before INTERNET opens: the list starts its wait later.
    const std::chrono::steady_clock::time_point opened = std::chrono::steady_clock::now();
    MCGamesScreen& screen = OpenInternet();

    // The list not come: nothing yet, MCO not even asked (unless the machine took the whole wait to get here).
    Settle();
    const bool waiting = std::chrono::steady_clock::now() - opened < MCGamesList::McoListWait;
    CHECK((screen.Seen().Rows.empty() || !waiting));
    CHECK((standIns.Mco.Asked("register_peer") == 0 || !waiting));

    // The wait over: MCO's rooms alone.
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 3; }));
    CHECK(std::chrono::steady_clock::now() - opened >= MCGamesList::McoListWait);
    CHECK((screen.Seen().Rows ==
           Rows{"Solaris Night | 2/6 |  | Open", "Bunker | 1/4 |  | Locked", "Night raid | 3/6 |  | In battle"}));
    Shot("mco internet 10 past the wait");

    // The list comes: its game, and Solaris Night gone as its game's copy.
    Json listing = BobsListing();
    listing["mcoRooms"] = Json::array({Json{{"id", SolarisId}, {"name", "Solaris Night"}}});
    standIns.List.Send(listing);
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.front() == "Bob's game | 2/6 | Europe | Open"; }));
    CHECK((screen.Seen().Rows ==
           Rows{"Bob's game | 2/6 | Europe | Open", "Bunker | 1/4 |  | Locked", "Night raid | 3/6 |  | In battle"}));
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch": its rooms part heard off before (kept in the user folder) keeps MCO's rooms hidden
/// past the wait; the list's switch on shows them.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET keeps MechCommander Online's rooms hidden past the wait while the switch last heard "
                   "is off")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSwitch::Heard({.Rooms = false, .Hosts = false});
    MCMcoSwitch::ReadAgainForTests();
    MCGamesScreen& screen = OpenInternet();
    const std::chrono::steady_clock::time_point opened = std::chrono::steady_clock::now();

    // Past the wait, no list: nothing, and MCO never asked.
    REQUIRE(SettleUntil([&] { return std::chrono::steady_clock::now() - opened >= PastWait; }));
    CHECK(screen.Seen().Rows.empty());
    CHECK_EQ(standIns.Mco.Asked("register_peer"), size_t{0});

    // The list says MCO's rooms are on: shown with its game.
    Json listing = BobsListing();
    listing["mco"] = {{"rooms", true}, {"hosts", false}};
    standIns.List.Send(listing);
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 4; }));
}

/// <summary>
/// SPEC-mco-hosting.md's "The switch": INTERNET asks MCO nothing (no lobby registration, no guest's profile made) until
/// the service's list has said its switch, so a switch turned off is never crossed, even by a new install that has
/// heard none: the list saying MCO's rooms are off, MCO is never asked.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET asks MechCommander Online nothing before the service's list says its switch, and "
                   "nothing at all when it says off")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr auto WithinWait = std::chrono::milliseconds(1000);
    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCMcoSwitch::RoomsOn());
    MCGamesScreen& screen = OpenInternet();
    const std::chrono::steady_clock::time_point opened = std::chrono::steady_clock::now();

    // A moment into the wait, no list: MCO not asked.
    REQUIRE(SettleUntil([&] { return std::chrono::steady_clock::now() - opened >= WithinWait; }));
    CHECK_EQ(standIns.Mco.Asked("register_peer"), size_t{0});

    // The list says MCO's rooms are off: past the wait, still never asked, the service's game alone.
    Json listing = BobsListing();
    listing["mco"] = {{"rooms", false}, {"hosts", false}};
    standIns.List.Send(listing);
    REQUIRE(SettleUntil([&] { return std::chrono::steady_clock::now() - opened >= PastWait; }));
    CHECK((screen.Seen().Rows == Rows{"Bob's game | 2/6 | Europe | Open"}));
    CHECK_EQ(standIns.Mco.Asked("register_peer"), size_t{0});

    // On: MCO's lobby, and its rooms with the game.
    listing["mco"] = {{"rooms", true}, {"hosts", false}};
    standIns.List.Send(listing);
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 4; }));
    CHECK(standIns.Mco.Asked("register_peer") > 0);
}

namespace
{
    /// <summary>Emoji in UTF-8, as an MCO player's launcher sends them (by Unicode's names).</summary>
    constexpr std::string_view McoThumbsUp = "\xf0\x9f\x91\x8d";   // U+1F44D thumbs up
    constexpr std::string_view McoSkinTone = "\xf0\x9f\x8f\xbd";   // U+1F3FD medium skin tone
    constexpr std::string_view McoTearsOfJoy = "\xf0\x9f\x98\x82"; // U+1F602 face with tears of joy

    /// <summary>How many of the room's chat lines hold <paramref name="text"/>.</summary>
    size_t ChatLinesWith(std::string_view text)
    {
        return static_cast<size_t>(std::ranges::count_if(
            GlobalLog()->Chat->Lines, [&](const MCLogChat::HistoryLine& line) { return line.Text.contains(text); }));
    }

    /// <summary>
    /// The internet game's own MCO room once the host's seat is in it: the one beside the lobby's three. Empty when it
    /// doesn't come.
    /// </summary>
    std::string OwnMcoRoom(const MCFakeMcoService::MCService& mco)
    {
        std::string roomId;
        const bool hosted = SettleUntil(
            [&]
            {
                for (const std::string& id : mco.RoomIds())
                {
                    roomId = id != SolarisId && id != BunkerId && id != RaidId ? id : roomId;
                }

                const MCMcoSeen seen = MCMcoRooms::Now().Seen();
                return !roomId.empty() && seen.Room.has_value() && seen.Room->RoomId == roomId;
            });
        return hosted ? roomId : std::string();
    }

    /// <summary>MCO's own line in a room's chat: <paramref name="event"/> (its room_event) of <paramref name="player"/>.</summary>
    Json McoEvent(std::string_view event, std::string_view player)
    {
        return {{"sender_client_id", ""},
                {"username", "System"},
                {"message", ""},
                {"room_event", event},
                {"event_player", player}};
    }
}

/// <summary>
/// SPEC-mco-hosting.md's "The chat": a game hosted from INTERNET on both brings MCO's room lines into its room only from
/// MCO's waiting players, with MCO's own about them ("KERENSKY joined.", "KERENSKY left."), their emoji as short
/// text; its own line is said in MCO's room from its seat there, and never comes back.
/// </summary>
TEST_CASE_ISOLATED("game: an internet game hosted on MechCommander Online too has its room's chat both ways, no line "
                   "twice")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    // A name typed first, as in the other INTERNET tests: a fresh user folder's box is empty, MCO's seat then "Player".
    screen.SetPlayerName("Hawkeye");
    const std::string player = screen.PlayerName();
    HostFrom(screen);

    // Its MCO room: the one beside the lobby's three, the host's seat in it.
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());

    // KERENSKY (not the lobby's CLANNER: the stand-in names a line's sayer by name) waits in it and says something: both
    // in the room, once.
    standIns.Mco.AddPlayer(roomId, "KERENSKY", false);
    standIns.Mco.AddLine(roomId, McoEvent("joined", "KERENSKY"));
    standIns.Mco.Say(roomId, "KERENSKY", "anyone up for a match");
    REQUIRE(SettleUntil([] { return ChatLinesWith("KERENSKY: anyone up for a match") == 1; }));
    CHECK_EQ(ChatLinesWith("KERENSKY joined."), size_t{1});
    Shot("mco internet 11 waiting player's lines");

    // Port-only (Redux HD): KERENSKY's emoji as short text, its skin tone no extra mark; a line of one emoji not blank.
    standIns.Mco.Say(roomId, "KERENSKY", std::format("nice {}{}", McoThumbsUp, McoSkinTone));
    standIns.Mco.Say(roomId, "KERENSKY", std::string(McoTearsOfJoy));
    REQUIRE(SettleUntil([] { return ChatLinesWith("KERENSKY: (laughing)") == 1; }));
    CHECK_EQ(ChatLinesWith("KERENSKY: nice (thumbs up)"), size_t{1});

    // The host's line: in MCO's room from its seat, and MCO's copy never back in the room.
    MCChatView::Say("gl hf", false);
    REQUIRE(SettleUntil(
        [&]
        {
            const std::optional<MCMcoRoomSeen> room = MCMcoRooms::Now().Seen().Room;
            return room.has_value() && std::ranges::any_of(room->Chat, [](const MCMcoChatLine& line)
                                                           { return line.Id != 0 && line.Text == "gl hf"; });
        }));
    const std::vector<Json> said = standIns.Mco.MessagesIn(roomId);
    CHECK(
        std::ranges::any_of(said, [&](const Json& line)
                            { return line.value("username", "") == player && line.value("message", "") == "gl hf"; }));
    Settle();
    CHECK_EQ(ChatLinesWith("gl hf"), size_t{1});
    CHECK_EQ(ChatLinesWith("KERENSKY: anyone up for a match"), size_t{1});

    // KERENSKY taken out of MCO's room: gone, said once.
    standIns.Mco.Kick(roomId, "KERENSKY", player);
    REQUIRE(SettleUntil([] { return ChatLinesWith("KERENSKY left.") == 1; }));
    Settle();
    CHECK_EQ(ChatLinesWith("KERENSKY left."), size_t{1});
    CHECK_EQ(ChatLinesWith("KERENSKY joined."), size_t{1});
}

/// <summary>
/// SPEC-mco-hosting.md's "When MCO doesn't answer": the internet game's MCO room given up as MCO stops answering takes
/// its waiting players with it: their cards go (LET IN back to BEGIN PLANNING), our list counts no one for them, and a
/// grey line says why, once.
/// </summary>
TEST_CASE_ISOLATED("game: an internet game whose MechCommander Online room is lost as MCO stops answering lets its "
                   "waiting players go, said once in the room")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view UnreachableLine = "MechCommander Online can't be reached.";
    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());

    // KERENSKY waits, READY: the room's LET IN, and our list counts him.
    standIns.Mco.AddPlayer(roomId, "KERENSKY", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    CHECK(GlobalLog()->Room.LetsIn());
    MCServiceRoom listed{.Max = MCTestGuest::HostedPlayers, .Players = {"host"}};
    MCMcoSeats::FillRoom(listed);
    CHECK((listed.Players == std::vector<std::string>{"host", "KERENSKY"}));

    // MCO stops answering: the room is given up, and KERENSKY with it.
    standIns.Mco.Unreachable = true;
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().empty(); }));
    CHECK(MCMcoRooms::Now().Seen().BothUnreachable);
    CHECK(!GlobalLog()->Room.LetsIn());
    listed = {.Max = MCTestGuest::HostedPlayers, .Players = {"host"}};
    MCMcoSeats::FillRoom(listed);
    CHECK((listed.Players == std::vector<std::string>{"host"}));
    CHECK(listed.Mco.empty());
    REQUIRE(SettleUntil([&] { return ChatLinesWith(UnreachableLine) == 1; }));
    Settle();
    CHECK_EQ(ChatLinesWith(UnreachableLine), size_t{1});
    standIns.Mco.Unreachable = false;
}

/// <summary>
/// Port-only (Redux HD; review #16, #17): LET IN holds the places of MCO's players let in, BEGIN PLANNING off, while MCO
/// starts their match; MCO refusing it brings their cards back with LET IN's failure said, and the next LET IN asks again.
/// </summary>
TEST_CASE_ISOLATED("game: LET IN holds the MechCommander Online players' places while their match starts, and its "
                   "failure brings their cards back, said")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view KerenskyFailed = "Couldn't let KERENSKY in. Try again.";
    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());
    standIns.Mco.AddPlayer(roomId, "KERENSKY", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    MCRoomModel& room = GlobalLog()->Room;
    REQUIRE(room.CanLetIn());

    // LET IN, MCO taking its time over the match: KERENSKY's card goes, his place still held and BEGIN PLANNING off.
    standIns.Mco.HoldSessions = true;
    room.LetIn();
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().empty(); }));
    CHECK(room.Admitting());
    MCServiceRoom listed{.Max = MCTestGuest::HostedPlayers, .Players = {"host"}};
    MCMcoSeats::FillRoom(listed);
    CHECK((listed.Players == std::vector<std::string>{"host", "KERENSKY"}));
    Settle();
    REQUIRE(RoomScreen());
    CHECK(!RoomScreen()->Seen().CanBegin);

    // MCO refuses it: KERENSKY waits again, LET IN on, and its failure said.
    standIns.Mco.SessionRefused = true;
    standIns.Mco.HoldSessions = false;
    REQUIRE(SettleUntil([&] { return room.LetInFailed(); }));
    CHECK(!room.Admitting());
    CHECK_EQ(MCMcoSeats::Waiting().size(), size_t{1});
    CHECK(room.CanLetIn());
    REQUIRE(SettleUntil([&] { return RoomScreen()->Seen().Status == KerenskyFailed; }));

    // The next LET IN asks MCO again.
    const size_t asked = standIns.Mco.Asked("create_session");
    room.LetIn();
    REQUIRE(SettleUntil([&] { return standIns.Mco.Asked("create_session") == asked + 1; }));
    REQUIRE(SettleUntil([&] { return room.LetInFailed(); }));
    standIns.Mco.SessionRefused = false;
}

/// <summary>
/// Port-only (Redux HD; review WIP 15's MCO 2): a LET IN whose MCO players all leave MCO's room before their games join is
/// called off then, MCO's match closed and the places let go, and the next MCO player to come waits with LET IN for her
/// (no failure said: no one it let in is left to name). It was left on, MCO's match too: no card and no LET IN until the
/// battle's end or the host's leaving.
/// </summary>
TEST_CASE_ISOLATED("game: a LET IN whose MechCommander Online players all leave MCO's room before joining is called "
                   "off, and the next player waits for LET IN")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns(MCRelayed::Yes);
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());
    standIns.Mco.AddPlayer(roomId, "KERENSKY", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    MCRoomModel& room = GlobalLog()->Room;
    REQUIRE(room.CanLetIn());

    // LET IN: MCO's match on through the relay, KERENSKY's place held while his game comes.
    room.LetIn();
    REQUIRE(SettleUntil([] { return MCMcoRooms::Now().Seen().Match == MCMcoMatchStage::Playing; }));
    REQUIRE(room.Admitting());
    CHECK(MCMcoSeats::Waiting().empty());

    // KERENSKY leaves MCO's room before his game joins: the match is called off then, not ArriveWait later.
    const size_t closed = standIns.Mco.Closed().size();
    standIns.Mco.Leave(roomId, "KERENSKY");
    REQUIRE(SettleUntil([] { return MCMcoRooms::Now().Seen().Match == MCMcoMatchStage::None; }));
    CHECK_EQ(standIns.Mco.Closed().size(), closed + 1);
    CHECK(!room.Admitting());
    CHECK(!MCMcoSeats::LetInFailed());

    // VANESSA comes to the room: she waits, LET IN in BEGIN PLANNING's place for her, with no failure said.
    standIns.Mco.AddPlayer(roomId, "VANESSA", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    CHECK_EQ(MCMcoSeats::Waiting().front().Name, std::string("VANESSA"));
    CHECK(room.CanLetIn());
    CHECK(!room.LetInFailed());
}

/// <summary>
/// Port-only (Redux HD; SPEC-mco-hosting.md's "The rematch"): an internet game's host's REMATCH keeps the game's MCO room
/// through the match's session's end, and the room hosted again in its place on the service takes it over: the same MCO
/// room, neither left nor hosted afresh, and KERENSKY, who waited in it, waits in the rematch's room for LET IN. Left as
/// the match's session ended, it closed with him in it, and the room hosted again was a new one he wasn't in.
/// </summary>
TEST_CASE_ISOLATED("game: an internet host's REMATCH keeps its MechCommander Online room, its waiting player waiting "
                   "in the room hosted again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());
    standIns.Mco.AddPlayer(roomId, "KERENSKY", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    GlobalLog()->Room.LoadMission("ARENA");
    REQUIRE(SettleUntil([] { return DialogText().empty(); }));
    // The match's session, kept: the rematch's room is another. Hosting an MCO room, and leaving one, register again.
    const std::shared_ptr<MCFidpSession> firstRoom = manager.CurrentSession();
    const size_t registered = standIns.Mco.Asked("register_peer");

    // The match starts (its lock and its hook) and ends; the host's REMATCH at its results.
    REQUIRE(manager.LockSession());
    MCRoomEnd::MatchStarts();
    MCRoomEnd::Rematch();
    REQUIRE(SettleUntil(
        [&]
        {
            return InRoom() && manager.CurrentSession() != nullptr && manager.CurrentSession() != firstRoom &&
                   manager.HostedInternetCode().has_value();
        }));
    Settle();

    // The same MCO room, KERENSKY waiting in it for the rematch: LET IN in BEGIN PLANNING's place.
    CHECK(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    CHECK(GlobalLog()->Room.LetsIn());
    const std::optional<MCMcoRoomSeen> room = MCMcoRooms::Now().Seen().Room;
    REQUIRE(room.has_value());
    CHECK_EQ(room->RoomId, roomId);
    CHECK(room->Both);
    CHECK(std::ranges::none_of(standIns.Mco.Closed(), [&](const auto& closed) { return closed.first == roomId; }));
    CHECK_EQ(standIns.Mco.Asked("register_peer"), registered);
    Shot("mco internet 13 rematch keeps the room");
}

/// <summary>
/// Port-only (Redux HD; review WIP 15's MCO 9): an internet host whose only other players are MCO's is offered REMATCH on
/// its match's results, clicked as a player does: the room is hosted again, keeping its MCO room, KERENSKY waiting in it
/// for LET IN. With no Redux HD guest to take a rematch, the results offered none, and the host hosted afresh.
/// </summary>
TEST_CASE_ISOLATED("game: an internet host whose other players are MechCommander Online's is offered REMATCH on its "
                   "results, which keeps its MCO room")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr uint32_t BothSidesLost = 3;
    constexpr int32_t MostFramesToResults = 300;
    constexpr float FrameSeconds = 1.0f / 15.0f;
    const MCSwitchRestore restore;
    const MCTestGame::SaveGameCleanup saves;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());
    standIns.Mco.AddPlayer(roomId, "KERENSKY", true);
    REQUIRE(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    const std::shared_ptr<MCMultiPlayer> host = MultiPlayer();
    REQUIRE(host != nullptr);
    MCSessionManager& manager = *host->SessionManager;
    const std::shared_ptr<MCFidpSession> matchRoom = manager.CurrentSession();

    // The match starts from the room and ends: its remade results, REMATCH offered. The campaign's first mission stands
    // in for it, started as a campaign's (the multiplayer game set aside meanwhile: with one, the campaign's files are
    // read as a match's), then the match's.
    MCRoomEnd::MatchStarts();
    MCGameContext::Current().SetMultiPlayer(nullptr);
    const bool started = MCTestGame::StartCampaignMission();
    MCGameContext::Current().SetMultiPlayer(host);
    REQUIRE(started);
    host->InMission = true;
    IsMPlayerGame = true;
    ScenarioResult = BothSidesLost;
    Mission()->EndScenarioRequested = 0;

    for (int32_t frame = 0; frame < MostFramesToResults && Mission()->State != MCMissionState::Results; frame++)
    {
        MCTestGame::RunFrame(FrameSeconds);
    }

    REQUIRE(Mission()->State == MCMissionState::Results);
    const std::shared_ptr<MCResultsScreen> results =
        MCRemadeTest::OnTop<MCResultsScreen>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(results != nullptr);
    REQUIRE(results->RematchShown());
    Rml::Element* rematch = MCRemadeTest::Find(*results, "rematch");
    REQUIRE(rematch != nullptr);
    MCTestGuest::RealClickOn(*rematch);

    // The room hosted again, its MCO room the same, KERENSKY waiting in it: LET IN in BEGIN PLANNING's place.
    REQUIRE(SettleUntil(
        [&]
        {
            return InRoom() && manager.CurrentSession() != nullptr && manager.CurrentSession() != matchRoom &&
                   manager.HostedInternetCode().has_value();
        }));
    CHECK(SettleUntil([] { return MCMcoSeats::Waiting().size() == 1; }));
    CHECK(GlobalLog()->Room.LetsIn());
    const std::optional<MCMcoRoomSeen> mcoRoom = MCMcoRooms::Now().Seen().Room;
    REQUIRE(mcoRoom.has_value());
    CHECK_EQ(mcoRoom->RoomId, roomId);
    IsMPlayerGame = false;
}

/// <summary>
/// Port-only (hotfix 0.8.1; you: "So B. Then the room has a chance to change and re invite"): a game MCO's relay
/// carried that the host refuses at the door (its game can't play a row the host chose) is told why in the MCO room
/// where its player waits, from the host's seat there: each row by its MATCH OPTIONS name, and the game that plays them,
/// Redux HD for base Redux's (no join card), a newer Redux HD for a Redux HD game's.
/// </summary>
TEST_CASE_ISOLATED("game: a game MechCommander Online's relay carried, refused at the door, is told why in MCO's room")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCSwitchRestore restore;
    MCStandIns standIns;
    REQUIRE(MCTestGame::StartLogistics());
    MCMcoSeats::SetHostsOn(true);
    MCGamesScreen& screen = OpenWithRooms(standIns.List, 4);
    screen.SetPlayerName("Hawkeye");
    const std::string player = screen.PlayerName();
    HostFrom(screen);
    const std::string roomId = OwnMcoRoom(standIns.Mco);
    REQUIRE(!roomId.empty());
    REQUIRE(MultiPlayer() != nullptr);
    MCMultiPlayer& game = *MultiPlayer();
    game.MatchOptions = MCMatchOptions{.Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Night};
    const auto saidInMco = [&](std::string_view text)
    {
        return std::ranges::any_of(
            standIns.Mco.MessagesIn(roomId), [&](const Json& line)
            { return line.value("username", "") == player && line.value("message", "") == text; });
    };

    // Prashant's base Redux: both rows.
    game.SayRefusedInMco("Prashant", {});
    CHECK(SettleUntil(
        [&] { return saidInMco("Prashant can't join: this match's WEATHER and TIME OF DAY need Redux HD."); }));

    // Ann's Redux HD without the weather: the one row, a newer Redux HD.
    game.SayRefusedInMco("Ann", MCJoinCard(MCMatchRule::Supported & ~MCMatchRule::WeatherRules));
    CHECK(SettleUntil([&] { return saidInMco("Ann can't join: this match's WEATHER needs a newer Redux HD."); }));

    // Nothing refused, nothing said.
    const size_t said = standIns.Mco.MessagesIn(roomId).size();
    game.SayRefusedInMco("Cal", MCJoinCard(MCMatchRule::Supported));
    Settle();
    CHECK_EQ(standIns.Mco.MessagesIn(roomId).size(), said);
}
