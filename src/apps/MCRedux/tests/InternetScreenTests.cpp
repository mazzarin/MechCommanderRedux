#include "stdafx.h"
#include "MCTest.h"
#include "MCInternetSpots.h"
#include "MCMenusPictures.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "MCFakeUpdaterBackend.h"
#include "fakes/MCFakeGamesService.h"
#include "fakes/MCLoopbackTransport.h"
#include "fakes/MCServiceScript.h"
#include "fakes/MCUnansweredNet.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCChatView.h"
#include "logistics/MCGamesScreen.h"
#include "logistics/MCIdleCheck.h"
#include "logistics/MCInternetMenu.h"
#include "logistics/MCLogChat.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRegistrySettings.h"
#include "logistics/MCUpdateModel.h"
#include "logistics/MCUpdateScreen.h"
#include "gui/MCGuiStartup.h"
#include "network/MCLobbyUpdate.h"
#include "network/MCRejoinNote.h"
#include "network/MCRoomEnd.h"
#include "main/MCGameContext.h"
#include "main/MCLogistics.h"
#include "network/MCInternetGame.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCNetSwitch.h"
#include "platform/MCUiSoftware.h"
#include "platform/MCUtf8Path.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlLayer.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>

#include <thread>

// The multiplayer menu's internet games (SPEC-menus.md's stage 3: logistics/MCGamesScreen over network/MCGamesList) in
// the test game, through a scripted games service (tests/fakes/MCServiceScript.h) and a stand-in for its games
// (tests/fakes/MCFakeGamesService.h): MULTIPLAYER ACCESS's two buttons and its count (the 1998 screen's), and INTERNET's
// list, picks, CODE box and HOST GAME's window, played from the mouse and the keys; the list's states; a game hosted into
// its room, a join's wait called off, and the joins' refusals said over the list. --shots saves each step's screen.

using namespace MCScreenInput;
using MCTestGuest::DialogText;
using MCTestGuest::ElementOf;
using MCTestGuest::HostFrom;
using MCTestGuest::InRoom;
using MCTestGuest::OnAccess;
using MCTestGuest::OnInternet;
using MCTestGuest::OnLan;
using MCTestGuest::PressDialogCancel;
using MCTestGuest::PressDialogOk;
using MCTestGuest::RealClickOn;
using MCTestGuest::RealType;
using MCTestGuest::RowsOf;
using MCTestGuest::Settle;
using MCTestGuest::SettleUntil;
using MCTestGuest::Step;
using namespace MCInternetSpots;
using namespace MCMenusPictures;
using Json = nlohmann::json;
using Rows = std::vector<std::string>;

namespace
{
    constexpr std::string_view Service = MCFakeGames::ServiceUrl;
    constexpr std::string_view CountUrl = "https://games.test/count";

    /// <summary>The rows of <see cref="MCInternetSpots::EveryKindOfGame"/> as INTERNET shows them.</summary>
    const Rows EveryKindOfRow = {
        "Bob's game | 2/6 | Europe | Open",
        "Full house | 4/4 | N. America | Full",
        "Night raid | 2/4 | Asia | In battle for 12 min",
        "Next version | 1/6 | Oceania | Needs version 0.7.0",
    };

    /// <summary>INTERNET's screen (made by its first opening).</summary>
    MCGamesScreen& Internet()
    {
        const MCGuiHandle<MCGamesScreen> screen = MCTestGuest::Games(MCGamesWhere::Internet);
        REQUIRE(screen);
        return *screen;
    }

    /// <summary>Whether INTERNET's counts' line says <paramref name="counts"/>.</summary>
    std::function<bool()> CountsAre(std::string counts)
    {
        return [counts = std::move(counts)] { return Internet().Seen().Counts == counts; };
    }

    /// <summary>INTERNET opened from MULTIPLAYER ACCESS, its list answered with no games, the player's name set.</summary>
    MCGamesScreen& OpenInternetScreen(MCServiceScript::ListScript& list)
    {
        MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
        Settle();
        MCTestGuest::PressInternet();
        REQUIRE(SettleUntil([] { return OnInternet(); }));
        list.Send(Listing(Json::array(), 1, 0));
        REQUIRE(SettleUntil(CountsAre("1 online, 0 in games")));
        MCGamesScreen& screen = Internet();
        screen.SetPlayerName("Commander");
        return screen;
    }

    /// <summary>No games, 3 players online, and the week's hours busiest on Saturday evening (the service's time).</summary>
    Json EmptyListingBusySaturday()
    {
        constexpr size_t SaturdayEvening = 6 * 24 + 20;
        constexpr double Busy = 30.0;
        constexpr double Quiet = 1.0;
        Json hours = Json::array();

        for (size_t hour = 0; hour < MCWeekHours; hour++)
        {
            hours.push_back(hour == SaturdayEvening ? Busy : Quiet);
        }

        Json empty = Listing(Json::array(), 3, 0);
        empty["busiest"] = hours;
        return empty;
    }

    /// <summary>The remade dialog's title, when it shows.</summary>
    std::string DialogHeading()
    {
        return MCRmlDialogs::Shown() ? MCRmlDialogs::Dialog()->Said().Heading : std::string();
    }

    /// <summary>The update the restart tests find, and the build it brings.</summary>
    constexpr std::string_view NewVersion = "0.6.1 (830)";
    constexpr uint64_t NewBuild = 830;

    /// <summary>An update found, downloaded and ready to install.</summary>
    void UpdateReady()
    {
        MCUpdater::Found(std::string(NewVersion), "Rooms come back after an update.");
        MCUpdater::Answer(MCUpdater::MCAnswer::Install);
        MCUpdater::Ready();
        Settle();
    }

    /// <summary>The rejoin note a host of "Commander's game" (Commander, 4 players, public) leaves as it restarts.</summary>
    std::string HostNote(std::string_view gameName)
    {
        return MCRejoinNote::InternetRoomCommandLine({.Hosting = true,
                                                      .Code = std::string(MCFakeGames::GameCode),
                                                      .Token = std::string(MCFakeGames::GameToken),
                                                      .Public = true,
                                                      .PlayerName = "Commander",
                                                      .SessionName = std::string(gameName),
                                                      .MaxPlayers = 4});
    }

    /// <summary>Boots the game as its new version does after a restart: the note's words, as the app takes them.</summary>
    bool StartFromNote(std::string_view note)
    {
        const std::filesystem::path user = MCTestGame::UserFolder();
        std::filesystem::create_directories(user);
        REQUIRE(MCRejoinNote::Write(
            user, {.CommandLine = std::string(note), .Build = NewBuild, .Time = MCRejoinNote::Now()}));
        const std::optional<std::string> line = MCRejoinNote::TakeAtStart(user, NewBuild, MCRejoinNote::Now());
        REQUIRE(line.has_value());
        return MCTestGame::StartLobby(*line);
    }

    /// <summary>The player moves the mouse: input, which the idle check sees.</summary>
    void Nudge()
    {
        constexpr int32_t SpotX = 100;
        constexpr int32_t SpotY = 100;
        SendMouse(MCGuiEventType::MouseMove, SpotX, SpotY, false);
        Settle();
    }

    /// <summary>The window the private game's shots are drawn at, as a player's 16:9 one.</summary>
    constexpr MCWindowSize ShotWindow{1280, 720};

    /// <summary>What the menus show now, drawn on the software path; --shots saves it as <paramref name="name"/>.</summary>
    void DrawnShot(std::string_view name)
    {
        // The hash isn't checked: these frames are for the eye. The game's next frames lay the menus out at its window
        // again, where the clicks after go.
        static_cast<void>(MenusDrawnAt(ShotWindow, name));
        Settle();
    }

    /// <summary>How long a link on the loopback gets to open: one that can't (relays only, and none) fails soon.</summary>
    constexpr auto LoopbackOpen = std::chrono::milliseconds(1500);
    /// <summary>A link's open long enough for a test to call its join off first.</summary>
    constexpr auto SlowOpen = std::chrono::milliseconds(20000);
    constexpr auto HostStep = std::chrono::milliseconds(5);

    /// <summary>
    /// The internet games' links on the loopback, the service never carrying one (the stand-in has no relays); one that
    /// can't open fails after <paramref name="open"/>.
    /// </summary>
    void LinksOnLoopback(std::chrono::milliseconds open = LoopbackOpen)
    {
        MCInternetSetup setup = MCInternetGame::SetupNow();
        setup.BindAddress = "127.0.0.1";
        setup.Deadlines = {.Open = open, .Service = std::nullopt};
        MCInternetGame::Setup(std::move(setup));
    }

    /// <summary>The game's port on its host (MCDirectPlay's), where a host's game listens.</summary>
    constexpr uint16_t GamePort = 28800;

    /// <summary>
    /// Bob's game, on another machine (its own network, here in the process), hosted on the stand-in service, private:
    /// none of its links relayed. It listens on the game's port, as its DirectPlay does (a host answers links then).
    /// </summary>
    struct MCBobsGame
    {
        MCNetSwitch Net{std::make_unique<MCLoopbackTransport>()};
        std::unique_ptr<MCInternetGame> Game = MCInternetGame::Host(Net, false);

        MCBobsGame()
        {
            REQUIRE(Game != nullptr);
            REQUIRE(Net.ListenTcp(GamePort) != MCSocket::InvalidHandle);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);

            while (Game->Update() != MCInternetGame::Stage::Ready && std::chrono::steady_clock::now() < deadline)
            {
                std::this_thread::sleep_for(HostStep);
            }

            REQUIRE(Game->Update() == MCInternetGame::Stage::Ready);
        }
    };

    /// <summary>
    /// JOIN GAME, run on until the join fails with <paramref name="failure"/> (its RETRY's dialog, called off): whether
    /// this game's internet game was public (its links relayed) every frame it was there, and there at all.
    /// </summary>
    bool JoinsRelayedOnly(MCGamesScreen& screen, std::string_view failure)
    {
        screen.PressJoin();
        MCSessionManager& manager = *MultiPlayer()->SessionManager;
        bool there = false;
        bool relayed = true;
        REQUIRE(SettleUntil(
            [&]
            {
                if (manager.Internet != nullptr)
                {
                    there = true;
                    relayed = relayed && manager.Internet->Public();
                }

                return DialogText() == failure;
            }));
        PressDialogCancel();
        return there && relayed;
    }
}

TEST_CASE_ISOLATED("game: MULTIPLAYER offers INTERNET, with how many are online, and LAN, and INTERNET lists the "
                   "service's public games")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":37})", asked), Service, Version);
    REQUIRE(MCTestGame::StartLogistics());
    // A name entered before, for HOST GAME and JOIN GAME (the worker's user folder may hold an earlier test's none).
    SaveUserName("Commander");

    // MULTIPLAYER (the main menu's panel): INTERNET and LAN, the count under INTERNET once the service answers.
    MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
    REQUIRE(SettleUntil(
        [] { return OnAccess() && MCTestGuest::Panel(MCMainPanel::Multiplayer).OnlineLine() == "37 players online"; }));
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK(asked == CountUrl);
    SaveShownShot("internet 0 access");

    // LAN opens the LAN games, and their BACK (a click) comes back.
    MCTestGuest::PressLan();
    REQUIRE(SettleUntil([] { return OnLan(); }));
    RealClickOn(*ElementOf(*MCTestGuest::Games(MCGamesWhere::Lan), "back"));
    REQUIRE(SettleUntil(OnAccess));

    // INTERNET opens the service's list: looking for games until it answers, JOIN GAME off.
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    REQUIRE(list.Opened.size() == 1);
    MCGamesScreen& screen = Internet();
    CHECK_EQ(screen.Seen().Empty, "Looking for games...");
    CHECK(!screen.Seen().CanJoin);
    CHECK(screen.Seen().CanHost);
    CHECK(screen.Seen().Counts.empty());

    // Its games in the service's order, open ones first: one with room, a full one; then one in battle; and one on a
    // newer version.
    list.Send(EveryKindOfGame(37, 12));
    REQUIRE(SettleUntil(CountsAre("37 online, 12 in games")));
    CHECK(screen.Seen().Rows == EveryKindOfRow);
    CHECK(screen.Seen().Empty.empty());
    Settle();
    CHECK_EQ(RowsOf(screen).size(), EveryKindOfRow.size());
    SaveShownShot("internet 1 list");

    // A click on a game's row picks it: its players (the host first) and where it is; JOIN GAME takes it.
    RealClickOn(*RowsOf(screen).at(1));
    CHECK_EQ(screen.Seen().Picked, 1);
    RealClickOn(*RowsOf(screen).at(0));
    CHECK_EQ(screen.Seen().Picked, 0);
    CHECK_EQ(screen.Seen().PickName, "Bob's game");
    CHECK((screen.Seen().PickPlayers == Rows{"Bob", "Ann"}));
    CHECK((screen.Seen().PickLines == Rows{"Public, hosted in Europe"}));
    CHECK(screen.Seen().CanJoin);
    SaveShownShot("internet 2 picked");

    // One that can't be joined says why: full, in battle (its mission); a newer version's JOIN GAME offers the update.
    screen.PickKey("PXYL");
    Settle();
    CHECK(!screen.Seen().CanJoin);
    screen.PickKey("Q4RT");
    Settle();
    CHECK(!screen.Seen().CanJoin);
    CHECK((screen.Seen().PickLines == Rows{"Public, hosted in Asia", "In battle for 12 min, on Lost Outpost"}));
    screen.PickKey("W8ZE");
    Settle();
    CHECK(screen.Seen().CanJoin);
    CHECK((screen.Seen().PickLines == Rows{"Public, hosted in Oceania", "Needs version 0.7.0"}));

    // A game in battle on a 1998 map its packet names by its file's abbreviation, as its host sends it ("CaptIsld"):
    // the menus' name for it (Lost Outpost, which this game hasn't, as sent).
    // Port-only (the WIP 14 review): named from the maps' shared catalogue, looked at off the game's thread as INTERNET
    // showed, the pick reading no map's packet.
    const MCMatchMapCatalogue& catalogue = MCMatchMapCatalogue::Game();
    REQUIRE(SettleUntil([&catalogue] { return catalogue.Current(); }));
    const uint64_t packets = catalogue.PacketsRead();
    nlohmann::json onIsland = EveryKindOfGame(37, 12);
    onIsland["games"][2]["mission"] = "CaptIsld";
    list.Send(onIsland);
    screen.PickKey("Q4RT");
    REQUIRE(SettleUntil(
        [&screen]
        {
            return screen.Seen().PickLines == Rows{"Public, hosted in Asia", "In battle for 12 min, on Capture Island"};
        }));
    CHECK_EQ(catalogue.PacketsRead(), packets);

    // A code typed (either case): JOIN GAME takes it, whatever is picked; JOIN GAME off without it.
    screen.PickKey("PXYL");
    Settle();
    CHECK(!screen.Seen().CanJoin);
    RealClickOn(*ElementOf(screen, "code"));
    RealType("k7qf");
    Settle();
    CHECK(screen.Seen().CanJoin);
    screen.SetCode("");
    Settle();
    CHECK(!screen.Seen().CanJoin);

    // Port-only (the WIP 15 review): a code half typed wins over a game picked that JOIN GAME would join: JOIN GAME off,
    // and Enter in CODE joins nothing (the picked game's join said "Joining Bob's game..." over the list).
    screen.PickKey("K7QF");
    Settle();
    REQUIRE(screen.Seen().CanJoin);
    RealClickOn(*ElementOf(screen, "code"));
    RealType("m3v");
    Settle();
    CHECK(!screen.Seen().CanJoin);
    RealKey(SDL_SCANCODE_RETURN);
    Settle();
    CHECK(DialogText().empty());
    CHECK(OnInternet());
    screen.SetCode("");
    Settle();
    CHECK(screen.Seen().CanJoin);

    // HOST GAME (a click): its window over the list, the game named for the player, PUBLIC; PRIVATE kept for the next.
    RealClickOn(*ElementOf(screen, "host"));
    REQUIRE(screen.HostWindow());
    MCHostWindow& host = *screen.HostWindow();
    CHECK(host.Shown());
    CHECK(host.Choices().Public);
    CHECK_EQ(host.Choices().GameName, std::format("{}'s game", screen.PlayerName()));
    SaveShownShot("internet 3 host");
    MCHostWindow::MCHost choices = host.Choices();
    choices.Public = false;
    host.SetChoices(choices);
    Settle();
    CHECK(!host.Choices().Public);
    SaveShownShot("internet 4 host private");

    // Its CANCEL (a click): the list again; HOST GAME again keeps PRIVATE.
    RealClickOn(*ElementOf(host, "cancel"));
    CHECK(!host.Shown());
    CHECK(OnInternet());
    screen.PressHost();
    Settle();
    CHECK(host.Shown());
    CHECK(!host.Choices().Public);
    host.Back();
    Settle();

    // BACK (a click): MULTIPLAYER ACCESS, the list's socket closed.
    RealClickOn(*ElementOf(screen, "back"));
    REQUIRE(SettleUntil(OnAccess));
    CHECK(list.ClosedByGame);

    // No open games: it says so, alone (the week's busiest hours heard, not shown).
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    REQUIRE(list.Opened.size() == 2);
    list.Send(EmptyListingBusySaturday());
    REQUIRE(SettleUntil(CountsAre("3 online, 0 in games")));
    CHECK_EQ(screen.Seen().Empty, "No open games.");
    CHECK(!screen.Seen().CanJoin);
    SaveShownShot("internet 5 empty");
}

/// <summary>
/// INTERNET never starts with the computer's account name, the original's default, so the account name never goes
/// online: with no name entered before, its box is empty and has the focus, and HOST GAME and JOIN GAME wait for a name
/// (spaces aren't one); a name entered before is the one it starts with.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET starts with the name entered before, never the computer's account name, and waits "
                   "for one to host or join")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    // No name entered before (the worker's user folder may hold an earlier test's).
    SaveUserName("");
    const auto openInternet = [&list]() -> MCGamesScreen&
    {
        MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
        Settle();
        MCTestGuest::PressInternet();
        REQUIRE(SettleUntil([] { return OnInternet(); }));
        list.Send(Listing(Json::array(), 1, 0));
        REQUIRE(SettleUntil(CountsAre("1 online, 0 in games")));
        return Internet();
    };

    MCGamesScreen& screen = openInternet();
    CHECK(screen.PlayerName().empty());
    CHECK(!screen.Seen().CanHost);
    const Rml::Element* focused = screen.Layer().Context().GetFocusElement();
    REQUIRE(focused != nullptr);
    CHECK_EQ(focused->GetId(), std::string("name"));
    // The empty box asks for the name, in dim, until one is typed.
    CHECK_EQ(focused->GetAttribute<Rml::String>("placeholder", ""), std::string("Type your name"));
    CHECK(focused->IsPseudoClassSet("placeholder-shown"));
    SaveWindowShot("internet no name");

    // A code typed: JOIN GAME still waits for the name; spaces aren't one.
    screen.SetCode(std::string(MCFakeGames::GameCode));
    screen.SetPlayerName("   ");
    Settle();
    CHECK(!screen.Seen().CanHost);
    CHECK(!screen.Seen().CanJoin);
    screen.SetPlayerName("Commander");
    Settle();
    CHECK(screen.Seen().CanHost);
    CHECK(screen.Seen().CanJoin);
    CHECK(!focused->IsPseudoClassSet("placeholder-shown"));

    // A name entered before: INTERNET starts with it.
    SaveUserName("Falcon");
    CHECK_EQ(openInternet().PlayerName(), std::string("Falcon"));
}

/// <summary>
/// LAN starts as INTERNET does, never with the computer's account name: the original's default there, which HOST GAME
/// then kept as the name entered, so INTERNET took it online. With no name entered before, its box is empty, asks for
/// one and has the focus, and HOST GAME and JOIN GAME wait for a name; a name entered before is the one it starts with.
/// </summary>
TEST_CASE_ISOLATED(
    "game: LAN starts with the name entered before, never the computer's account name, and waits for one "
    "to host or join")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    // No name entered before (the worker's user folder may hold an earlier test's).
    SaveUserName("");
    const auto openLan = []() -> MCGamesScreen&
    {
        MCTestGuest::OpenLan();
        const MCGuiHandle<MCGamesScreen> screen = MCTestGuest::Games(MCGamesWhere::Lan);
        REQUIRE(screen);
        return *screen;
    };

    MCGamesScreen& screen = openLan();
    CHECK(screen.PlayerName().empty());
    CHECK(!screen.Seen().CanHost);
    const Rml::Element* focused = screen.Layer().Context().GetFocusElement();
    REQUIRE(focused != nullptr);
    CHECK_EQ(focused->GetId(), std::string("name"));
    CHECK_EQ(focused->GetAttribute<Rml::String>("placeholder", ""), std::string("Type your name"));
    CHECK(focused->IsPseudoClassSet("placeholder-shown"));
    SaveWindowShot("lan no name");

    screen.SetPlayerName("   ");
    Settle();
    CHECK(!screen.Seen().CanHost);
    screen.SetPlayerName("Commander");
    Settle();
    CHECK(screen.Seen().CanHost);

    // A name entered before: LAN starts with it.
    SaveUserName("Falcon");
    CHECK_EQ(openLan().PlayerName(), std::string("Falcon"));
}

/// <summary>
/// A launcher's start plays under the launcher's name (<c>-player</c>), else the one entered before, else "Player":
/// never the computer's account name, the original's default there.
/// </summary>
TEST_CASE_ISOLATED("game: a launcher's start plays under its name, else the one entered before, else Player, never the "
                   "computer's account name")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    const MCLobbyLaunchArgs before = LobbyLaunchArgs;
    LobbyLaunchArgs.PlayerName.clear();
    SaveUserName("");
    CHECK_EQ(LaunchPlayerName(), std::string("Player"));
    SaveUserName("   ");
    CHECK_EQ(LaunchPlayerName(), std::string("Player"));
    SaveUserName("Falcon");
    CHECK_EQ(LaunchPlayerName(), std::string("Falcon"));
    LobbyLaunchArgs.PlayerName = "Hawk";
    CHECK_EQ(LaunchPlayerName(), std::string("Hawk"));
    LobbyLaunchArgs = before;
}

/// <summary>
/// INTERNET from the keys alone: the arrows through the games (each picked as it's reached), Enter on one joins it (its
/// wait over the list, CANCEL on Escape), Tab to the player's name and the code, Enter on HOST GAME opens its window, and
/// Escape closes it, then goes back to MULTIPLAYER ACCESS.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET plays from the keys")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    LinksOnLoopback(SlowOpen);
    REQUIRE(MCTestGame::StartLogistics());
    // A player who entered a name before (the worker's user folder may hold none, or an earlier test's).
    SaveUserName("Commander");
    MCGamesScreen& screen = OpenInternetScreen(list);
    list.Send(EveryKindOfGame(37, 12));
    REQUIRE(SettleUntil(CountsAre("37 online, 12 in games")));
    Rml::Context& context = screen.Layer().Context();

    // The first key shows the focus on the first game; Down picks the next.
    RealKey(SDL_SCANCODE_DOWN);
    Settle();
    const std::vector<Rml::Element*> rows = RowsOf(screen);
    REQUIRE(rows.size() == EveryKindOfRow.size());
    const auto focused = [&context] { return context.GetFocusElement(); };
    CHECK(std::ranges::find(rows, focused()) != rows.end());
    const int32_t first = screen.Seen().Picked;
    REQUIRE(first >= 0);
    RealKey(SDL_SCANCODE_DOWN);
    Settle();
    CHECK_EQ(screen.Seen().Picked, first + 1);
    RealKey(SDL_SCANCODE_UP);
    Settle();
    CHECK_EQ(screen.Seen().Picked, first);
    SaveShownShot("internet keys 0 picked");

    // Enter on Bob's game: joining, the list still live under the wait, which Escape calls off.
    while (screen.Seen().Picked > 0)
    {
        RealKey(SDL_SCANCODE_UP);
    }

    Settle();
    REQUIRE_EQ(screen.Seen().PickName, "Bob's game");
    MCBobsGame bob;
    RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([] { return DialogText() == "Joining Bob's game..."; }));
    CHECK(MCScreenChange::Running());
    list.Send(EveryKindOfGame(38, 12));
    REQUIRE(SettleUntil(CountsAre("38 online, 12 in games")));
    CHECK_EQ(DialogText(), "Joining Bob's game...");
    SaveShownShot("internet keys 1 joining");
    RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    CHECK(DialogText().empty());
    CHECK(OnInternet());
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);

    // Tab to HOST GAME; Enter opens its window, with the focus in it; Escape closes it.
    for (int32_t tabs = 0; tabs < 8 && focused() != ElementOf(screen, "host"); ++tabs)
    {
        RealKey(SDL_SCANCODE_TAB);
    }

    REQUIRE(focused() == ElementOf(screen, "host"));
    RealKey(SDL_SCANCODE_RETURN);
    Settle();
    REQUIRE(screen.HostWindow());
    CHECK(screen.HostWindow()->Shown());
    SaveShownShot("internet keys 2 host");
    RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    CHECK(!screen.HostWindow()->Shown());
    CHECK(OnInternet());

    // Escape: back to MULTIPLAYER ACCESS.
    RealKey(SDL_SCANCODE_ESCAPE);
    REQUIRE(SettleUntil(OnAccess));
}

namespace
{
    /// <summary>Where LAN's search asks in the frames' test: an address of this machine's no game uses.</summary>
    constexpr std::string_view NoLanGameAddress = "127.0.0.1:28983";
}

/// <summary>
/// SPEC-menus.md's "Testing" for stage 3's screens: INTERNET (no connection, its games with one picked, from the keys,
/// HOST GAME's window, a newer game's JOIN GAME, a message, no games), LAN (no games, HOST GAME's window), each drawn on the
/// software path at 640x480, 1280x720 and 1280x1024 (the vendored FreeType's letters on whole pixels: the same on every
/// machine; --shots saves them), and at every window the players' reports name, every element inside the window, no two
/// siblings overlapping, no text spilling from its box, every text legible.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET and LAN draw their frames, and lay out and read at every players' window")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestUpdater::MCFakeUpdater updater;
    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    // A player who entered a name before, so the box doesn't open with the focus (the worker's user folder may hold
    // none, or an earlier test's).
    SaveUserName("Commander");
    MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
    Settle();
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    MCGamesScreen& screen = Internet();
    screen.SetPlayerName("Commander");

    // No internet (before the list answers), then RETRY: the games, one picked.
    list.Drop("The Internet connection appears to be offline.");
    REQUIRE(SettleUntil([&] { return screen.Seen().Empty == "No internet connection."; }));
    CheckMenusFrames("internet offline", {0x4eb52af5, 0x8694b039, 0x2e48181b});
    screen.PressRetry();
    REQUIRE(SettleUntil([&] { return list.Opened.size() == 2; }));
    list.Send(EveryKindOfGame(37, 12));
    REQUIRE(SettleUntil(CountsAre("37 online, 12 in games")));
    screen.PickKey("K7QF");
    Settle();
    CheckMenusFrames("internet", {0x29d09f6c, 0xd219b0f8, 0x5ce76ce0});

    // From the keys: the focus's ring on the game picked.
    RealKey(SDL_SCANCODE_DOWN);
    RealKey(SDL_SCANCODE_UP);
    Settle();
    CheckMenusFrames("internet keys", {0x833fbc4c, 0xcd6a6a88, 0x883eeb50});

    screen.PressHost();
    Settle();
    REQUIRE(screen.HostWindow());
    CheckMenusFrames("internet host", {0x3abba834, 0xabbda481, 0x14f2a61c});
    screen.HostWindow()->Hide();
    Settle();

    screen.PickKey("W8ZE");
    Settle();
    screen.PressJoin();
    Settle();
    REQUIRE_EQ(DialogHeading(), "Needs version 0.7.0");
    CheckMenusFrames("internet join update", {0x2b51bea9, 0x05bf3d1e, 0x68bef571});
    PressDialogCancel();

    MCRmlDialogs::Message("No game has the code M3VD.");
    Settle();
    CheckMenusFrames("internet message", {0xed4f78a1, 0x65c637fa, 0xe0d3bca7});
    PressDialogOk();

    // No games: "No open games." alone, the week's busiest hours heard but not drawn.
    list.Send(EmptyListingBusySaturday());
    REQUIRE(SettleUntil(CountsAre("3 online, 0 in games")));
    CheckMenusFrames("internet empty", {0xfc137aeb, 0x0aaf809f, 0x44f1d3e8});
    CHECK_EQ(MenusProblems(), "");

    // LAN: no games on this network, then its HOST GAME's window.
    screen.Back();
    REQUIRE(SettleUntil(OnAccess));
    MCTestGuest::PressLan();
    REQUIRE(SettleUntil([] { return OnLan(); }));
    // Its search asks only where no game is (another test's game on this machine stays out of its list).
    MultiPlayer()->SessionManager->ConnectTcp(NoLanGameAddress);
    MCGamesScreen& lan = *MCTestGuest::Games(MCGamesWhere::Lan);
    lan.SetPlayerName("Commander");
    REQUIRE(SettleUntil([&] { return lan.Seen().Empty == "No games on this network."; }));
    CheckMenusFrames("lan", {0xf8e1cbed, 0x81d789d6, 0xfe4fce05});
    lan.PressHost();
    Settle();
    REQUIRE(lan.HostWindow());
    CheckMenusFrames("lan host", {0x2f707058, 0x79043d66, 0x7df8ec06});
}

/// <summary>
/// INTERNET's list when it can't list: the service not reached ("No internet connection.", Offline, RETRY), closed
/// before it listed ("The games list isn't answering.", RETRY), and turned away for good ("Update to play online." with
/// UPDATE; "This copy is blocked from online games."). RETRY tries again; HOST GAME is off while it can't list.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET says why it can't list games, and RETRY tries again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":1})", asked), Service, Version);
    REQUIRE(MCTestGame::StartLogistics());
    // A player who entered a name before (the worker's user folder may hold none, or an earlier test's).
    SaveUserName("Commander");
    MCMainMenuScreens::ShowNow(MCMainPanel::Multiplayer);
    Settle();
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    MCGamesScreen& screen = Internet();

    // No internet: the Mac's socket's words for it.
    list.Drop("The Internet connection appears to be offline.");
    REQUIRE(SettleUntil([&] { return screen.Seen().Empty == "No internet connection."; }));
    CHECK_EQ(screen.Seen().Counts, "Offline");
    CHECK(screen.Seen().Retry);
    CHECK(!screen.Seen().CanHost);
    SaveShownShot("internet offline");

    // RETRY: the list opened again, and listing.
    screen.PressRetry();
    REQUIRE(SettleUntil([&] { return list.Opened.size() == 2; }));
    list.Send(Listing(Json::array(), 2, 0));
    REQUIRE(SettleUntil(CountsAre("2 online, 0 in games")));
    CHECK(!screen.Seen().Retry);
    CHECK(screen.Seen().CanHost);

    // Its socket closed before it listed again: not answering, RETRY (Enter).
    screen.Back();
    REQUIRE(SettleUntil(OnAccess));
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    list.Drop("closed (1006)");
    REQUIRE(SettleUntil([&] { return screen.Seen().Empty == "The games list isn't answering."; }));
    CHECK(screen.Seen().Retry);
    const size_t opened = list.Opened.size();
    RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([&] { return list.Opened.size() == opened + 1; }));

    // Turned away for an update: UPDATE, no RETRY.
    list.Send(Json{{"t", "update"}});
    REQUIRE(SettleUntil([&] { return screen.Seen().Empty == "Update to play online."; }));
    CHECK(screen.Seen().Update);
    CHECK(!screen.Seen().Retry);
    SaveShownShot("internet update");

    // Blocked.
    screen.Back();
    REQUIRE(SettleUntil(OnAccess));
    MCTestGuest::PressInternet();
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    list.Send(Json{{"t", "banned"}});
    REQUIRE(SettleUntil([&] { return screen.Seen().Empty == "This copy is blocked from online games."; }));
    CHECK(!screen.Seen().Retry);
    CHECK(!screen.Seen().Update);
}

/// <summary>
/// INTERNET's list longer than its view: scrolled to the bottom, a game picked there by a click on its row, and the
/// list's updates, keep it where it's scrolled and the pick; a shorter list without the picked game picks nothing.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET's list stays where it's scrolled through a pick and the list's updates")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":1})", asked), Service, Version);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);

    // Open games, each its own code ("GAM" and a letter of the codes' own).
    constexpr std::string_view CodeLetters = "23456789ABCDEFGHJKLMNPQRSTUVWXYZ";
    const auto codeOf = [&](int32_t game) { return std::format("GAM{}", CodeLetters[static_cast<size_t>(game)]); };
    const auto listing = [&](int32_t count, int online)
    {
        Json listed = Json::array();

        for (int32_t game = 0; game < count; game++)
        {
            listed.push_back(
                MCServiceScript::ListedGame(codeOf(game), std::format("Game {}", game), {"Bob"}, 6, nullptr, Version));
        }

        return Listing(std::move(listed), online, 0);
    };

    const auto countsAre = [](int online) { return CountsAre(std::format("{} online, 0 in games", online)); };

    // More games than the list shows at once.
    constexpr int32_t ManyGames = 30;
    list.Send(listing(ManyGames, ManyGames));
    REQUIRE(SettleUntil(countsAre(ManyGames)));
    Rml::Element& scroller = *ElementOf(screen, "list");
    REQUIRE(scroller.GetScrollHeight() > scroller.GetClientHeight());

    // Scrolled to the bottom: the last game, a click on its row, picks it, and the list stays put.
    const float bottom = scroller.GetScrollHeight() - scroller.GetClientHeight();
    scroller.SetScrollTop(bottom);
    Settle();
    REQUIRE(scroller.GetScrollTop() == bottom);
    const int32_t last = ManyGames - 1;
    RealClickOn(*RowsOf(screen).at(static_cast<size_t>(last)));
    CHECK_EQ(screen.Seen().Picked, last);
    CHECK_EQ(screen.Seen().PickName, std::format("Game {}", last));
    CHECK(scroller.GetScrollTop() == bottom);
    SaveShownShot("internet scroll 0 picked at the bottom");

    // The list's updates keep it there, and the pick.
    list.Send(listing(ManyGames, ManyGames + 1));
    REQUIRE(SettleUntil(countsAre(ManyGames + 1)));
    CHECK(scroller.GetScrollTop() == bottom);
    CHECK_EQ(screen.Seen().Picked, last);

    // A shorter list: the picked game gone with it, nothing picked.
    constexpr int32_t FewGames = 3;
    list.Send(listing(FewGames, FewGames));
    REQUIRE(SettleUntil(countsAre(FewGames)));
    CHECK_EQ(screen.Seen().Rows.size(), static_cast<size_t>(FewGames));
    CHECK_EQ(screen.Seen().Picked, -1);
    CHECK(screen.Seen().PickName.empty());
    CHECK(scroller.GetScrollTop() == 0.0f);
}

/// <summary>
/// A game picked from the keys moves up the list as a game above it closes: the focus goes with it (RmlUi keeps the
/// rows by position), so Enter joins the game the details show, not the one that came to its row.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET's focus follows the picked game as the list moves it, and Enter joins that game")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    // A player who entered a name before, so the focus doesn't open in its box.
    SaveUserName("Commander");
    MCGamesScreen& screen = OpenInternetScreen(list);
    const auto listing = [](const std::vector<std::string_view>& codes)
    {
        Json listed = Json::array();

        for (const std::string_view code : codes)
        {
            listed.push_back(
                MCServiceScript::ListedGame(code, std::format("Game {}", code), {"Bob"}, 6, nullptr, Version));
        }

        return Listing(std::move(listed), static_cast<int>(codes.size()), 0);
    };

    list.Send(listing({"GAMA", "GAMB", "GAMC", "GAMD"}));
    REQUIRE(SettleUntil(CountsAre("4 online, 0 in games")));
    Rml::Context& context = screen.Layer().Context();

    // Down to the second game.
    constexpr int32_t MostKeys = 4;

    for (int32_t keys = 0; keys < MostKeys && screen.Seen().PickName != "Game GAMB"; ++keys)
    {
        RealKey(SDL_SCANCODE_DOWN);
        Settle();
    }

    REQUIRE_EQ(screen.Seen().PickName, "Game GAMB");
    REQUIRE(context.GetFocusElement() == RowsOf(screen).at(1));

    // The first game closes: the pick and its focus move up a row together.
    list.Send(listing({"GAMB", "GAMC", "GAMD"}));
    REQUIRE(SettleUntil(CountsAre("3 online, 0 in games")));
    Settle();
    CHECK_EQ(screen.Seen().Picked, 0);
    CHECK_EQ(screen.Seen().PickName, "Game GAMB");
    CHECK(context.GetFocusElement() == RowsOf(screen).at(0));

    // Enter joins it (the stand-in service has no such game, and says it closed).
    RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([] { return DialogText() == "Game GAMB has closed."; }));
    CHECK(service.Paths.back().starts_with("/join/GAMB"));
    PressDialogOk();
    CHECK(OnInternet());

    // Port-only (the WIP 15 review): down to the last game, and a game comes above it: the row the pick moves to is laid
    // out only after the next frame's input, so Enter in that very frame, on the row the pick left (the game that came
    // moved into it), still joins the picked game.
    for (int32_t keys = 0; keys < MostKeys && screen.Seen().PickName != "Game GAMD"; ++keys)
    {
        RealKey(SDL_SCANCODE_DOWN);
        Settle();
    }

    REQUIRE_EQ(screen.Seen().PickName, "Game GAMD");
    REQUIRE(context.GetFocusElement() == RowsOf(screen).back());
    list.Send(listing({"GAMA", "GAMB", "GAMC", "GAMD"}));
    REQUIRE(SettleUntil(CountsAre("4 online, 0 in games")));
    RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([] { return DialogText().ends_with("has closed."); }));
    CHECK_EQ(DialogText(), "Game GAMD has closed.");
    CHECK(service.Paths.back().starts_with("/join/GAMD"));
    PressDialogOk();
    CHECK(OnInternet());
}

/// <summary>
/// Hosting and joining from INTERNET, through a stand-in for the games service: a game hosted goes into its room (the
/// session screen), the service told the room and the players its code; the room's EXIT comes back to the games; a code
/// no game has is refused over the list, and nothing is left open.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET hosts a game into its room, its EXIT comes back, and a wrong code is refused")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // The list's socket scripted, the games' sockets to the stand-in service.
    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);

    // HOST GAME, then its window's HOST GAME: the room, the host alone in it, and the game's code in the chat.
    const std::string gameName = HostFrom(screen);
    CHECK_EQ(gameName, "Commander's game");
    REQUIRE(MultiPlayer() != nullptr);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(manager.Internet != nullptr);
    CHECK(manager.HostedInternetCode() == std::optional<std::string>(MCFakeGames::GameCode));
    CHECK(DialogText().empty());
    CHECK(!OnInternet());
    const std::string codeLine = std::format("Friends can join with code {}.", MCFakeGames::GameCode);
    CHECK(std::ranges::any_of(GlobalLog()->Chat->Lines,
                              [&](const MCLogChat::HistoryLine& line) { return line.Text.contains(codeLine); }));
    // As the room's chat shows it: the code in its capitals.
    CHECK(std::ranges::contains(MCChatView::Read(*GlobalLog()->Chat), codeLine, &MCChatView::MCLine::Text));

    // The service has the room as the list will show it: public (the window's default), its name, its players.
    REQUIRE(SettleUntil([&] { return service.Room().has_value(); }));
    const Json room = *service.Room();
    CHECK(room.at("public") == true);
    CHECK(room.at("name") == gameName);
    CHECK(room.at("max") == 4);
    CHECK(room.at("players") == Json::array({"Commander"}));
    CHECK(room.at("battle") == false);
    CHECK(room.at("mission") == "");

    // The host's network lists enough public games: the room's chat says this one isn't listed; it stays public.
    service.TellHost(R"({"t":"unlisted"})");
    const auto unlisted = [](const MCLogChat::HistoryLine& line) { return line.Text.contains("ISN'T LISTED"); };
    REQUIRE(SettleUntil([&] { return std::ranges::any_of(GlobalLog()->Chat->Lines, unlisted); }));
    CHECK(std::ranges::any_of(GlobalLog()->Chat->Lines,
                              [](const MCLogChat::HistoryLine& line)
                              {
                                  return line.Text.contains(
                                      "YOUR NETWORK ALREADY HAS 3 PUBLIC GAMES, SO THIS ONE ISN'T "
                                      "LISTED. PLAYERS CAN JOIN WITH ITS CODE.");
                              }));
    Settle();
    CHECK_EQ(std::ranges::count_if(GlobalLog()->Chat->Lines, unlisted), 1);
    CHECK(service.Room()->at("public") == true);

    // A mission picked: the list shows it.
    // (The host is alone, so the file check is done at once, its message closing itself.)
    GlobalLog()->Room.LoadMission("ARENA");
    REQUIRE(SettleUntil([] { return DialogText().empty(); }));
    REQUIRE(!GlobalLog()->Room.MissionName.empty());
    REQUIRE(SettleUntil([&] { return service.Room()->at("mission") != ""; }));
    CHECK(service.Room()->at("mission") ==
          MCServiceName(GlobalLog()->Room.MissionName, MCServiceMissionMost, std::string_view()));
    SaveShot("internet 6 room", ScreenHash());

    // The room's EXIT: the internet games again, the game and its socket gone, the player's name kept.
    MCTestGuest::PressInRoom("leave");
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    CHECK(!RoomScreenShown());
    REQUIRE(MultiPlayer() != nullptr);
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    CHECK(MultiPlayer()->SessionManager->CurrentSession() == nullptr);
    CHECK_EQ(service.OpenLines(), 0u);
    CHECK_EQ(screen.PlayerName(), "Commander");

    // A code no game has: JOIN GAME tries it, and the service's answer is said over the list.
    constexpr std::string_view NoSuchCode = "M3VD";
    screen.SetCode(std::string(NoSuchCode));
    Settle();
    REQUIRE(screen.Seen().CanJoin);
    RealClickOn(*ElementOf(screen, "join"));
    REQUIRE(SettleUntil([] { return DialogText() == "No game has the code M3VD."; }));
    CHECK(service.Paths.back().starts_with(std::format("/join/{}", NoSuchCode)));
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    CHECK_EQ(service.OpenLines(), 0u);
    CHECK(OnInternet());
    SaveShownShot("internet 7 no game");
    PressDialogOk();
    CHECK(DialogText().empty());
    CHECK(OnInternet());

    // Enter in the CODE box tries it as JOIN GAME does (SPEC-menus.md), not on to HOST GAME.
    const std::string codeJoin = std::format("/join/{}", NoSuchCode);
    const auto codeJoins = [&service, &codeJoin]
    {
        return std::ranges::count_if(service.Paths,
                                     [&codeJoin](const std::string& path) { return path.starts_with(codeJoin); });
    };

    const auto joinsBefore = codeJoins();
    RealClickOn(*ElementOf(screen, "code"));
    RealKey(SDL_SCANCODE_RETURN);
    REQUIRE(SettleUntil([] { return DialogText() == "No game has the code M3VD."; }));
    CHECK(codeJoins() > joinsBefore);
    PressDialogOk();
    CHECK(DialogText().empty());

    // The player's network holds too many relays in live games: the join is refused, and the list says why.
    service.RefuseJoinsWith = "crowded";
    screen.PressJoin();
    REQUIRE(SettleUntil([] { return DialogText() == "Too many players on your network are in games."; }));
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    PressDialogOk();
    CHECK(DialogText().empty());

    // Port-only (SPEC-mco-hosting.md's "REMOVE"): the game's host removed this copy a while ago: when to try again.
    service.RefuseJoinsWith = "removed";
    service.RefusalSeconds = 421;
    screen.PressJoin();
    constexpr std::string_view KeptOut = "You were removed from the game M3VD. Try again in 8 minutes.";
    CHECK(SettleUntil([&] { return DialogText() == KeptOut; }));
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    PressDialogOk();
    CHECK(DialogText().empty());
}

/// <summary>
/// A player away from an internet game: INTERNET lets its list go (not counted online) until the next input; the room
/// asks "STILL THERE?" after 10 minutes without input, any input answers it, and a minute without one has the player
/// leave the room, as its EXIT does (the host's game ends), and says why over the games.
/// </summary>
TEST_CASE_ISOLATED("game: a player away from an internet game is asked STILL THERE?, and leaves without an answer")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    auto now = std::chrono::steady_clock::now();
    MCIdleCheck::SetClock([&now] { return now; });
    MCGamesScreen& screen = OpenInternetScreen(list);

    // Away on the games: the list's socket goes, and comes back with the player.
    now += MCIdleCheck::AwayTime;
    REQUIRE(SettleUntil([&] { return list.ClosedByGame; }));
    CHECK_EQ(screen.Seen().Empty, "Looking for games...");
    Nudge();
    REQUIRE(SettleUntil([&] { return list.Opened.size() == 2; }));
    list.Send(Listing(Json::array(), 1, 0));
    REQUIRE(SettleUntil(CountsAre("1 online, 0 in games")));

    // In the room: asked after 10 minutes, and an answer keeps the player in.
    HostFrom(screen);
    now += MCIdleCheck::AwayTime - std::chrono::seconds(1);
    Settle();
    CHECK(DialogText().empty());
    now += std::chrono::seconds(1);
    REQUIRE(SettleUntil([] { return DialogText() == "Are you still there?"; }));
    CHECK(MCIdleCheck::Asking());
    SaveShot("internet 8 still there", ScreenHash());
    now += MCIdleCheck::AnswerTime - std::chrono::seconds(1);
    Nudge();
    REQUIRE(SettleUntil([] { return DialogText().empty(); }));
    CHECK(!MCIdleCheck::Asking());
    now += MCIdleCheck::AnswerTime;
    Settle();
    CHECK(InRoom());

    // Asked again, and no answer: the player leaves, the game ends on the service, and the games say why; the room,
    // shown while it's left, never asks once more.
    now += MCIdleCheck::AwayTime;
    REQUIRE(SettleUntil([] { return DialogText() == "Are you still there?"; }));
    now += MCIdleCheck::AnswerTime;
    bool askedAgain = false;
    bool left = false;
    REQUIRE(SettleUntil(
        [&]
        {
            askedAgain |= left && MCIdleCheck::Asking();
            left = left || !MCIdleCheck::Asking();
            return OnInternet();
        }));
    CHECK(!askedAgain);
    REQUIRE(SettleUntil([] { return !DialogText().empty(); }));
    CHECK_EQ(DialogText(), "You were away too long and were taken out of the game.");
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    CHECK_EQ(service.OpenLines(), 0u);
    MCIdleCheck::SetClock({});
}

namespace
{
    /// <summary>What a rematch's guest says while it waits for its host's room (MCLobbyUpdate::WaitForRoom's text).</summary>
    constexpr std::string_view RematchWaitText = "Rejoining BOB's game for a rematch...";
    /// <summary>Past a rejoin's next try at an internet room (the game's tries go 2 s apart).</summary>
    constexpr auto PastNextTry = std::chrono::seconds(3);

    /// <summary>The joins the stand-in service has had (each try's socket at /join/).</summary>
    std::ptrdiff_t JoinsTried(const MCFakeGames::MCFakeGamesService& service)
    {
        return std::ranges::count_if(service.Paths, [](const std::string& path) { return path.starts_with("/join/"); });
    }

    /// <summary>The rejoin's try <paramref name="tries"/> refused and its internet game ended, the game settled after it.</summary>
    bool RefusedTry(const MCFakeGames::MCFakeGamesService& service, std::ptrdiff_t tries)
    {
        const bool refused = SettleUntil(
            [&] { return JoinsTried(service) == tries && MultiPlayer()->SessionManager->Internet == nullptr; });
        Settle();
        return refused;
    }

    /// <summary>This guest's wait for BOB's room again, for a rematch, at the stand-in service's code.</summary>
    void WaitForBobsRoom()
    {
        MCLobbyUpdate::WaitForRoom({.Address = std::string(MCFakeGames::GameCode),
                                    .Internet = true,
                                    .PlayerName = "Commander",
                                    .Text = std::string(RematchWaitText)});
    }
}

/// <summary>
/// Port-only (Redux HD): a guest joining its host's internet room again for a REMATCH reads the service's refusals as JOIN
/// does (MCRoomRefusalOf), but the room still in battle while its host can be handing it over
/// (MCLobbyUpdate::RematchHandoff: its host closing the battle, then back in its place) is tried again: a guest quicker
/// than its host was turned away as "its match has started". Past the handoff, the match has started without this guest,
/// which says so then, before its half minute is out.
/// </summary>
TEST_CASE_ISOLATED("game: an internet guest joining its host's room for a rematch tries again while its host hands the "
                   "room over, then stops when its match has started")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    OpenInternetScreen(list);
    REQUIRE(MultiPlayer() != nullptr);
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    const std::chrono::steady_clock::time_point began = now;
    MCLobbyUpdate::SetClock([&now] { return now; });

    // In battle, as the host's last match still is: the wait goes on, and tries again.
    service.RefuseJoinsWith = "battle";
    WaitForBobsRoom();
    REQUIRE(RefusedTry(service, 1));
    CHECK_EQ(DialogText(), std::string(RematchWaitText));
    now += PastNextTry;
    REQUIRE(RefusedTry(service, 2));
    CHECK_EQ(DialogText(), std::string(RematchWaitText));

    // Still in battle past the handoff: its match has started.
    now += MCLobbyUpdate::RematchHandoff;
    REQUIRE(SettleUntil([] { return DialogText() == "Couldn't join the room again: its match has started."; }));
    CHECK(now - began < MCLobbyUpdate::RejoinWait);
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    CHECK_EQ(service.OpenLines(), 0u);
    CHECK(OnInternet());
    MCLobbyUpdate::SetClock({});
}

/// <summary>
/// Port-only (Redux HD): a rejoin whose wait runs out says what the service last said: a room full all along "is full",
/// where every wait said the room had closed.
/// </summary>
TEST_CASE_ISOLATED("game: an internet guest's rejoin whose room stays full says so as its wait runs out")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    OpenInternetScreen(list);
    REQUIRE(MultiPlayer() != nullptr);
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    MCLobbyUpdate::SetClock([&now] { return now; });

    service.RefuseJoinsWith = "full";
    WaitForBobsRoom();
    REQUIRE(RefusedTry(service, 1));
    CHECK_EQ(DialogText(), std::string(RematchWaitText));
    now += MCLobbyUpdate::RejoinWait;
    REQUIRE(SettleUntil([] { return DialogText() == "Couldn't join the room again: it is full."; }));
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    CHECK(OnInternet());
    MCLobbyUpdate::SetClock({});
}

/// <summary>
/// Port-only (Redux HD): a guest's new version, started from the rejoin note, refused as removed says how long it's kept
/// out yet, as the service said (8 minutes of 10 here): the seconds were lost with the internet game's end, and it said
/// 10.
/// </summary>
TEST_CASE_ISOLATED("game: a guest's new version, started from the rejoin note and kept out, says how long is left")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    constexpr uint32_t SecondsLeft = 421;
    service.RefuseJoinsWith = "removed";
    service.RefusalSeconds = SecondsLeft;
    const MCServicesScope scope(list, service);
    REQUIRE(StartFromNote(MCRejoinNote::InternetRoomCommandLine(
        {.Code = std::string(MCFakeGames::GameCode), .PlayerName = "Commander"})));
    REQUIRE(SettleUntil([] { return !DialogText().empty(); }));
    CHECK_EQ(DialogText(), std::string("You were removed from the room. Try again in 8 minutes."));
    CHECK(OnInternet());
}

TEST_CASE_ISOLATED("game: an internet room's host restarts into an update, keeping its game's place on the service")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestUpdater::MCFakeUpdater updater;
    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    const std::string gameName = HostFrom(screen);
    REQUIRE(SettleUntil([&] { return service.Room().has_value(); }));

    // The update ready: UPDATE, opened by the room's line, offers RESTART, which brings the room back.
    UpdateReady();
    CHECK(MCLobbyUpdate::InRoom());
    MCTestGuest::PressInRoom("update");
    REQUIRE(SettleUntil([] { return MCUpdateScreen::Shows() && !MCScreenChange::Running(); }));
    const std::shared_ptr<MCUpdateScreen> update = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(update != nullptr);
    Settle();
    CHECK(MCRemadeTest::Visible(*update, "act"));
    CHECK_EQ(MCRemadeTest::Words(*update, "act"), "Restart");
    CHECK_EQ(MCRemadeTest::Words(*update, "status"),
             MCRmlDialogs::AsSentence("DOWNLOADED. RESTART TO INSTALL IT; YOUR ROOM WILL REOPEN."));

    // RESTART: the note to come back by, the update installing, the game's place kept.
    REQUIRE(MCRemadeTest::Press(*update, "act"));
    REQUIRE(SettleUntil([&] { return updater.Log->Answers.size() == 2; }));
    CHECK(updater.Log->Answers.back() == MCUpdater::MCAnswer::Install);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(manager.Internet != nullptr);
    CHECK(manager.Internet->KeepsPlace());
    const std::optional<std::string> note =
        MCRejoinNote::TakeAtStart(MCTestGame::UserFolder(), NewBuild, MCRejoinNote::Now());
    REQUIRE(note.has_value());
    CHECK_EQ(*note, HostNote(gameName));

    // The game quits: its socket goes as a drop, and the service keeps the game for it.
    manager.EndInternet();
    CHECK(service.HostPlaceKept());
    CHECK_EQ(service.OpenLines(), 0u);
}

/// <summary>
/// A host's new version, started from the rejoin note: it comes back to its game's place on the service (the same code,
/// none hosted afresh), straight into the room, and is the menus' again: the room's EXIT goes back to the INTERNET
/// screen rather than ending the game.
/// </summary>
TEST_CASE_ISOLATED("game: a host's new version comes back to its internet game's place, and is the menus' again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    service.KeepHostPlace();
    const MCServicesScope scope(list, service);
    constexpr std::string_view GameName = "Commander's game";
    REQUIRE(StartFromNote(HostNote(GameName)));
    REQUIRE(SettleUntil([] { return MCMenuScreens::Top() == MCMenuScreens::Room(); }));
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    CHECK(manager.HostedInternetCode() == std::optional<std::string>(MCFakeGames::GameCode));
    CHECK(!service.HostPlaceKept());
    CHECK(std::ranges::none_of(service.Paths, [](const std::string& path) { return path.starts_with("/host?"); }));
    REQUIRE(SettleUntil([&] { return service.Room().has_value(); }));
    CHECK(service.Room()->at("name").get<std::string>() == GameName);
    CHECK(service.Room()->at("public") == true);
    CHECK(!LaunchedFromLobby);
    CHECK(!LobbyLaunchArgs.Active);
    SaveShot("internet 10 back", ScreenHash());

    MCTestGuest::PressInRoom("leave");
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    CHECK(manager.Internet == nullptr);
    CHECK_EQ(service.OpenLines(), 0u);
}

/// <summary>A host's new version whose game's place has gone says so over the INTERNET screen, and the game goes on.</summary>
TEST_CASE_ISOLATED("game: a host's new version whose internet game's place has gone says so over the INTERNET screen")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(StartFromNote(HostNote("Commander's game")));
    REQUIRE(SettleUntil([] { return DialogText() == "Couldn't reopen your room."; }));
    CHECK(OnInternet());
    CHECK(!LaunchedFromLobby);
    SaveShownShot("internet 11 place gone");
    PressDialogOk();
    CHECK(DialogText().empty());
    CHECK(OnInternet());
}

/// <summary>
/// A game on a newer version, picked: "Needs version 0.7.0", and JOIN GAME says so ("You have 0.6.0.") with UPDATE, which
/// opens UPDATE (the 1998 page over the main menu until stage 6); once this game has the update that brings it, the page
/// says the new version joins the game, and RESTART leaves the rejoin note that has it join. CANCEL keeps the list.
/// </summary>
TEST_CASE_ISOLATED("game: a newer game picked offers the update with JOIN GAME, and the new version joins it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestUpdater::MCFakeUpdater updater;
    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":2})", asked), Service, Version);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    // An array of one game said as one: braces round a single json make that json itself with MSVC (a copy of the
    // game, so no list), an array of it with Clang.
    list.Send(Listing(
        Json::array({MCServiceScript::ListedGame("W8ZE", "Next version", {"Eve"}, 6, nullptr, NewerVersion, "OC")}), 2,
        1));
    REQUIRE(SettleUntil(CountsAre("2 online, 1 in games")));

    // Picked: it needs a newer version, which JOIN GAME says, offering UPDATE; CANCEL stays on the list.
    screen.PickKey("W8ZE");
    Settle();
    CHECK(screen.Seen().CanJoin);
    CHECK((screen.Seen().PickPlayers == Rows{"Eve"}));
    CHECK((screen.Seen().PickLines == Rows{"Public, hosted in Oceania", "Needs version 0.7.0"}));
    screen.PressJoin();
    Settle();
    CHECK_EQ(DialogHeading(), "Needs version 0.7.0");
    CHECK_EQ(DialogText(), "You have 0.6.0.");
    SaveShownShot("internet 12 newer picked");
    PressDialogCancel();
    CHECK(OnInternet());
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);

    // The update that brings it found; JOIN GAME's UPDATE: the page says the new version joins the game.
    MCUpdater::Found(std::string(NewerVersion), "Rooms come back after an update.");
    Settle();
    screen.PressJoin();
    Settle();
    REQUIRE_EQ(DialogHeading(), "Needs version 0.7.0");
    PressDialogOk();
    // Port-only (SPEC-menus.md's stage 6): the remade UPDATE over INTERNET, through the screens' flow.
    REQUIRE(SettleUntil([] { return MCUpdateScreen::Shows() && !MCScreenChange::Running(); }));
    CHECK(!OnInternet());
    const std::shared_ptr<MCUpdateScreen> update = MCRemadeTest::OnTop<MCUpdateScreen>();
    REQUIRE(update != nullptr);
    MCUpdater::Answer(MCUpdater::MCAnswer::Install);
    MCUpdater::Ready();
    Settle();
    CHECK_EQ(MCRemadeTest::Words(*update, "status"),
             std::string("Downloaded. Restart to install it and join Next version."));
    REQUIRE(MCRemadeTest::Visible(*update, "act"));
    CHECK_EQ(MCRemadeTest::Words(*update, "act"), std::string("Restart"));
    SaveShownShot("internet 13 update to join");

    // RESTART: the update installs, and the new version joins the game, the menus' again once in.
    REQUIRE(MCRemadeTest::Press(*update, "act"));
    REQUIRE(SettleUntil([&] { return updater.Log->Answers.size() == 2; }));
    CHECK(updater.Log->Answers.back() == MCUpdater::MCAnswer::Install);
    constexpr uint64_t NextBuild = 900;
    const std::optional<std::string> note =
        MCRejoinNote::TakeAtStart(MCTestGame::UserFolder(), NextBuild, MCRejoinNote::Now());
    REQUIRE(note.has_value());
    // Picked from the service's list: public, so the new version's links take relays only.
    CHECK_EQ(*note, std::string("-join W8ZE -internet -public -player Commander -menus"));
}

/// <summary>
/// INTERNET's UPDATE (its list turned away for an update) opens UPDATE, whose way back returns to INTERNET.
/// </summary>
TEST_CASE_ISOLATED("game: INTERNET's UPDATE comes back to INTERNET")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestUpdater::MCFakeUpdater updater;
    MCServiceScript::ListScript list;
    std::string asked;
    MCServiceScript::SetupScope scope(MCServiceScript::ListOpener(list),
                                      MCServiceScript::Answering(R"({"online":2})", asked), Service, Version);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    screen.PressUpdate();
    REQUIRE(SettleUntil([] { return MCUpdateScreen::Shows() && !MCScreenChange::Running(); }));
    CHECK(MCScreenFlow::Shown() == MCMenuScreens::Update());
    // DONE: the way back.
    CHECK(MCScreenFlow::Back());
    REQUIRE(SettleUntil([] { return OnInternet(); }));
    CHECK(!MCUpdateScreen::Shows());
}

/// <summary>
/// Port-only (Redux HD): an internet host's REMATCH (network/MCRoomEnd.h): its game keeps its place on the service
/// through the match's session's end and comes back to it (the same code, no game hosted afresh), and its room is
/// hosted again, a new session with the same name and the match's mission, listed out of battle (the match's start
/// stayed on it, so the service turned its guests away: the 21 Nov playtest).
/// </summary>
TEST_CASE_ISOLATED("game: an internet host's REMATCH hosts its room again on the same code")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    const MCServicesScope scope(list, service);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    const std::string gameName = HostFrom(screen);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(SettleUntil([&] { return service.Room().has_value(); }));
    GlobalLog()->Room.LoadMission("ARENA");
    REQUIRE(SettleUntil([] { return DialogText().empty(); }));
    // The match's session, kept: the rematch's room is another (a host's session has no instance of its own here).
    const std::shared_ptr<MCFidpSession> firstRoom = manager.CurrentSession();
    const auto hosted = [&service]
    {
        return std::ranges::count_if(service.Paths, [](const std::string& path) { return path.starts_with("/host?"); });
    };

    REQUIRE_EQ(hosted(), 1);

    // The match starts (its lock and its hook: START needs a player on each team), its room in battle on the service's
    // list, and the host's REMATCH at its results.
    REQUIRE(manager.LockSession());
    MCRoomEnd::MatchStarts();
    REQUIRE(SettleUntil([&] { return service.Room()->at("battle") == true; }));
    MCRoomEnd::Rematch();
    REQUIRE(SettleUntil(
        [&]
        {
            return MCMenuScreens::Top() == MCMenuScreens::Room() && manager.CurrentSession() != nullptr &&
                   manager.CurrentSession() != firstRoom;
        }));
    Settle();
    CHECK(manager.HostedInternetCode() == std::optional<std::string>(MCFakeGames::GameCode));
    CHECK_EQ(hosted(), 1);
    CHECK(std::ranges::any_of(service.Paths, [](const std::string& path)
                              { return path.starts_with(std::format("/game/{}?", MCFakeGames::GameCode)); }));
    CHECK(!service.HostPlaceKept());
    CHECK_EQ(manager.CurrentSession()->Name, gameName);
    // The room back on the list out of battle, as its guests can join it (the service turns joins to one in battle away).
    CHECK(service.Room()->at("battle") == false);
    CHECK(!GlobalLog()->Room.MissionFile.empty());
    CHECK(DialogText().empty());
    SaveShot("internet 14 rematch", ScreenHash());
}

/// <summary>
/// A game joined from INTERNET's list is public: picked, or its code typed while the list shows it, its links take
/// relays only though the service says its host made it private (Bob's here, which isn't), so its host never learns this
/// player's address; the stand-in has no relays, so such a link can't open on the loopback ("Couldn't connect to Bob's
/// game.", RETRY). A code typed for a game the list doesn't show joins as the service says, its links direct.
/// </summary>
TEST_CASE_ISOLATED("game: a game joined from INTERNET's list takes relays only, though its host says it's private")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    service.JoinedPublic = false;
    const MCServicesScope scope(list, service);
    LinksOnLoopback();
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    MCBobsGame bob;
    list.Send(EveryKindOfGame(37, 12));
    REQUIRE(SettleUntil(CountsAre("37 online, 12 in games")));
    constexpr std::string_view NotReached = "Couldn't connect to Bob's game.";

    // Picked from the list.
    screen.PickKey("K7QF");
    Settle();
    REQUIRE(screen.Seen().CanJoin);
    CHECK(JoinsRelayedOnly(screen, NotReached));

    // Its code typed while the list shows it.
    screen.SetCode("k7qf");
    Settle();
    REQUIRE(screen.Seen().CanJoin);
    CHECK(JoinsRelayedOnly(screen, NotReached));
    CHECK(!service.GuestSignals().empty());
    CHECK(!service.GuestOfferedOwnAddress());

    // The list no longer shows it: the typed code joins as the service says (private), its link direct and open.
    list.Send(Listing(Json::array(), 1, 0));
    REQUIRE(SettleUntil(CountsAre("1 online, 0 in games")));
    REQUIRE(screen.Seen().CanJoin);
    screen.PressJoin();
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(SettleUntil(
        [&]
        {
            bob.Game->Update();
            return manager.Internet != nullptr && manager.Internet->Update() == MCInternetGame::Stage::Ready;
        }));
    CHECK(!manager.Internet->Public());
    CHECK(service.GuestOfferedOwnAddress());

    // The join called off (its CANCEL) lets the link go.
    CHECK_EQ(DialogText(), "Joining the game K7QF...");
    PressDialogCancel();
    CHECK(manager.Internet == nullptr);
    CHECK(OnInternet());
}

/// <summary>
/// Port-only (Redux HD; SPEC-in-game-lobby.md): a private game in INTERNET's list, without its code: "Locked", picked
/// "Private, hosted in Europe"; JOIN GAME asks for its code in a window (JOIN GAME off until a code's four characters),
/// a wrong code is said as the CODE box says it, and the right one, typed in either case, joins by it, its link direct.
/// From the keys too: Enter on the row asks, Enter in the box joins.
/// </summary>
TEST_CASE_ISOLATED(
    "game: a private game in INTERNET's list is locked, and its JOIN GAME asks for its code and joins by it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    service.JoinedPublic = false;
    const MCServicesScope scope(list, service);
    LinksOnLoopback(SlowOpen);
    REQUIRE(MCTestGame::StartLogistics());
    MCGamesScreen& screen = OpenInternetScreen(list);
    MCBobsGame bob;
    constexpr std::string_view Key = "0123456789abcdef";
    const std::string picked = std::format("private:{}", Key);
    list.Send(
        Listing(Json::array({MCServiceScript::ListedGame("PXYL", "Steel rain", {"Ann"}, 6, nullptr, Version),
                             MCServiceScript::PrivateGame(Key, "Friends only", {"Bob", "Cat"}, 4, nullptr, Version)}),
                5, 3));
    REQUIRE(SettleUntil(CountsAre("5 online, 3 in games")));
    CHECK((screen.Seen().Rows == Rows{"Steel rain | 1/6 | Europe | Open", "Friends only | 2/4 | Europe | Locked"}));

    // Picked: its line says it's private, and JOIN GAME is on.
    screen.PickKey(picked);
    Settle();
    CHECK_EQ(screen.Seen().PickName, "Friends only");
    CHECK((screen.Seen().PickLines == Rows{"Private, hosted in Europe"}));
    CHECK((screen.Seen().PickPlayers == Rows{"Bob", "Cat"}));
    REQUIRE(screen.Seen().CanJoin);
    DrawnShot("internet private 0 listed");

    // JOIN GAME: the code's window, its JOIN GAME off until a code's length is in.
    RealClickOn(*ElementOf(screen, "join"));
    Settle();
    REQUIRE(screen.CodeWindow());
    MCPasswordWindow& window = *screen.CodeWindow();
    CHECK(window.Shown());
    CHECK(window.Asks() == MCPasswordWindow::MCAsks::Code);
    CHECK(!window.CanJoin());
    window.PressJoin();
    Settle();
    CHECK(window.Shown());
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    DrawnShot("internet private 1 code asked");
    window.SetTyped("k7");
    CHECK(!window.CanJoin());

    // A wrong code: said as the CODE box says it, over the list.
    window.SetTyped("m3vd");
    REQUIRE(window.CanJoin());
    DrawnShot("internet private 2 code typed");
    window.PressJoin();
    REQUIRE(SettleUntil([] { return DialogText() == "No game has the code M3VD."; }));
    CHECK(!window.Shown());
    CHECK(service.Paths.back().starts_with("/join/M3VD"));
    CHECK(MultiPlayer()->SessionManager->Internet == nullptr);
    DrawnShot("internet private 3 wrong code");
    PressDialogOk();
    CHECK(DialogText().empty());
    CHECK(OnInternet());

    // From the keys: Enter on its row asks again, the box empty and the focus in it; the right code typed in small
    // letters, then Enter, joins by it, the link direct (a private game's).
    Rml::Context& context = screen.Layer().Context();
    std::vector<Rml::Element*> rows = RowsOf(screen);
    REQUIRE(rows.size() == 2);
    rows[1]->Focus();
    RealKey(SDL_SCANCODE_RETURN);
    Settle();
    REQUIRE(window.Shown());
    CHECK(!window.CanJoin());
    REQUIRE(window.Document().has_value());
    CHECK(context.GetFocusElement() == window.Document()->get().GetElementById("code"));
    RealType("k7qf");
    Settle();
    CHECK(window.CanJoin());
    RealKey(SDL_SCANCODE_RETURN);
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    REQUIRE(SettleUntil(
        [&]
        {
            bob.Game->Update();
            return manager.Internet != nullptr && manager.Internet->Update() == MCInternetGame::Stage::Ready;
        }));
    CHECK(!window.Shown());
    CHECK(service.Paths.back().starts_with(std::format("/join/{}?", MCFakeGames::GameCode)));
    CHECK(!manager.Internet->Public());
    CHECK(service.GuestOfferedOwnAddress());
    CHECK_EQ(DialogText(), "Joining Friends only...");
    PressDialogCancel();
    CHECK(manager.Internet == nullptr);
    CHECK(OnInternet());

    // In battle or full, JOIN GAME is off and asks nothing.
    list.Send(Listing(Json::array({MCServiceScript::PrivateGame(Key, "Friends only", {"Bob", "Cat"}, 4, 600, Version)}),
                      5, 3));
    REQUIRE(
        SettleUntil([&] { return screen.Seen().Rows == Rows{"Friends only | 2/4 | Europe | In battle for 10 min"}; }));
    screen.PickKey(picked);
    Settle();
    CHECK(!screen.Seen().CanJoin);
    screen.PressJoin();
    Settle();
    CHECK(!window.Shown());

    // Full on a newer version: JOIN GAME off as well, as its press asks nothing (no code, no update).
    list.Send(Listing(Json::array({MCServiceScript::PrivateGame(Key, "Friends only", {"Bob", "Cat", "Dan", "Eve"}, 4,
                                                                nullptr, NewerVersion)}),
                      5, 4));
    REQUIRE(SettleUntil([&] { return screen.Seen().Rows.size() == 1 && screen.Seen().Rows[0].contains("| 4/4 |"); }));
    screen.PickKey(picked);
    Settle();
    REQUIRE_EQ(screen.Seen().PickName, "Friends only");
    CHECK(!screen.Seen().CanJoin);
    screen.PressJoin();
    Settle();
    CHECK(!window.Shown());
    CHECK(DialogText().empty());
}

/// <summary>
/// A public game's guest restarting into an update leaves the rejoin note with -public, and its new version, started
/// from the note, joins the game again through relays only, though the service now says the game is private.
/// </summary>
TEST_CASE_ISOLATED("game: a public game's guest, started again from the rejoin note, joins it through relays only")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCServiceScript::ListScript list;
    MCFakeGames::MCFakeGamesService service;
    service.JoinedPublic = false;
    const MCServicesScope scope(list, service);
    LinksOnLoopback();
    const MCBobsGame bob;
    const std::string note = MCRejoinNote::InternetRoomCommandLine(
        {.Code = std::string(MCFakeGames::GameCode), .Public = true, .PlayerName = "Commander"});
    CHECK_EQ(note, std::format("-join {} -internet -public -player Commander -menus -rejoin", MCFakeGames::GameCode));
    REQUIRE(StartFromNote(note));
    CHECK(!LobbyLaunchArgs.IsHost);
    CHECK(LobbyLaunchArgs.Public);
    CHECK(std::ranges::any_of(service.Paths, [](const std::string& path)
                              { return path.starts_with(std::format("/join/{}?", MCFakeGames::GameCode)); }));
    CHECK(!service.GuestSignals().empty());
    CHECK(!service.GuestOfferedOwnAddress());
}

namespace
{
    /// <summary>The frames run while a join waits (<see cref="FramesWhile"/>): how many, the longest, and how long in all.</summary>
    struct MCFramesRun
    {
        int32_t Frames = 0;
        std::chrono::steady_clock::duration Longest{};
        std::chrono::steady_clock::duration Took{};
    };

    /// <summary>
    /// <paramref name="press"/> (a player's press, which runs the frame's work it starts), then frames, until
    /// <paramref name="done"/> says so or <paramref name="most"/> has passed; each timed.
    /// </summary>
    MCFramesRun FramesWhile(const std::function<void()>& press, const std::function<bool()>& done,
                            std::chrono::steady_clock::duration most)
    {
        using Clock = std::chrono::steady_clock;
        MCFramesRun run;
        const Clock::time_point start = Clock::now();
        const auto timed = [&run](const std::function<void()>& frame)
        {
            const Clock::time_point began = Clock::now();
            frame();
            run.Longest = std::max(run.Longest, Clock::now() - began);
        };

        timed(press);

        while (!done() && Clock::now() - start < most)
        {
            timed(Step);
            run.Frames++;
        }

        run.Took = Clock::now() - start;
        return run;
    }
}

/// <summary>
/// Port-only (Redux HD): a LAN game's join whose host is slow to answer waits with the game's frames running (the waits
/// for its host's answers, up to 5 s each, held one frame): quiet a moment, then "Joining BOB'S GAME..." with CANCEL,
/// which calls it off; a host that never answers is given up on after the same 5 s, as before ("Couldn't connect to
/// BOB'S GAME."); and the host's answers let go, the room opens.
/// </summary>
TEST_CASE_ISOLATED("game: a LAN join waits for a slow host with the game's frames running, CANCEL calls it off, and "
                   "it joins as the host answers")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using namespace std::chrono_literals;
    constexpr std::string_view Port = "29021";
    constexpr std::string_view Joining = "Joining BOB'S GAME...";
    constexpr std::string_view NotReached = "Couldn't connect to BOB'S GAME.";
    // A frame that waited for the held host's answer took its 5 s (MCDirectPlay's wait); one that doesn't, a moment.
    constexpr auto LongestFrame = 1s;
    constexpr auto ReplyWait = 5s;
    // Longer than the LAN's quiet moment before its wait shows (half a second), and the frames it runs at the least.
    constexpr auto Moment = 1s;
    constexpr int32_t LeastFrames = 20;
    // Long enough for the list's search (every 2 s) to be answered again, the host let go after a hold.
    constexpr auto FreshAnswer = 2500ms;
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCTestGuest::Host bob;
    REQUIRE(bob.Open(Port, "BOB", "BOB'S GAME"));
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(std::format("127.0.0.1:{}", Port));
    MCGamesScreen& lan = *MCTestGuest::Games(MCGamesWhere::Lan);
    lan.SetPlayerName("ANN");
    // Picked once listed, the host answering the list's search again after its hold (the listing lasts 4 s unanswered),
    // then the host held.
    const auto pickHeld = [&](bool afterHold)
    {
        bob.Hold(false);

        if (afterHold)
        {
            FramesWhile([] {}, [] { return false; }, FreshAnswer);
        }

        REQUIRE(SettleUntil([&] { return !lan.Seen().Rows.empty(); }));
        lan.PickRow(0);
        REQUIRE(lan.Seen().CanJoin);
        bob.Hold(true);
    };

    // JOIN GAME, the host silent: the frames go on, its wait shown after a moment; CANCEL calls it off.
    pickHeld(false);
    const MCFramesRun waited = FramesWhile([&] { lan.PressJoin(); }, [] { return false; }, Moment);
    CHECK(waited.Longest < LongestFrame);
    CHECK(waited.Frames >= LeastFrames);
    CHECK(manager.Joining());
    CHECK(!MCTestGuest::InSession());
    CHECK_EQ(DialogText(), Joining);
    PressDialogCancel();
    CHECK(!manager.Joining());
    CHECK(!MCTestGuest::InSession());
    CHECK(DialogText().empty());
    CHECK(OnLan());

    // A host that never answers: given up on after the join's wait, the frames going on throughout.
    pickHeld(true);
    const MCFramesRun refused =
        FramesWhile([&] { lan.PressJoin(); }, [&] { return DialogText() == NotReached; }, ReplyWait + Moment);
    CHECK_EQ(DialogText(), NotReached);
    CHECK(refused.Longest < LongestFrame);
    CHECK(refused.Took >= ReplyWait);
    CHECK(!manager.Joining());
    CHECK(!MCTestGuest::InSession());
    PressDialogCancel();

    // The host's answers let go after a moment: the room opens with this game in it.
    pickHeld(true);
    const MCFramesRun joined = FramesWhile([&] { lan.PressJoin(); }, [] { return false; }, Moment);
    CHECK(joined.Longest < LongestFrame);
    CHECK_EQ(DialogText(), Joining);
    bob.Hold(false);
    REQUIRE(SettleUntil([] { return MCTestGuest::OnScreen(MCMenuScreens::Room()) && MCTestGuest::InSession(); }));
    CHECK(!manager.Joining());
    CHECK(manager.CurrentSession()->Name == "BOB'S GAME");
    REQUIRE(manager.MyPlayer() != nullptr);
    CHECK_EQ(manager.MyPlayer()->Name, "ANN");
    REQUIRE(SettleUntil([&] { return !bob.Joined().empty(); }));
    CHECK((bob.Joined() == std::vector<uint32_t>{manager.MyPlayerID}));
    bob.Close();
}

/// <summary>
/// Port-only (Redux HD): a LAN game's join whose host never answers its connection (a firewall that drops it, the host's
/// search answers still coming) waits with the game's frames running, where the connection's wait (up to 3 s) held one
/// frame: "Joining BOB'S GAME..." with CANCEL, which calls it off, the connection closed; and the connection given up on
/// in its time, as before ("Couldn't connect to BOB'S GAME.").
/// </summary>
TEST_CASE_ISOLATED("game: a LAN join whose host never answers its connection waits with the game's frames running, "
                   "CANCEL calls it off, and it's given up on in a connection's time")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    using namespace std::chrono_literals;
    constexpr uint16_t Port = 29022;
    constexpr std::string_view Joining = "Joining BOB'S GAME...";
    constexpr std::string_view NotReached = "Couldn't connect to BOB'S GAME.";
    // A frame that waited for the connection took its 3 s (MCDirectPlay's); one that doesn't, a moment.
    constexpr auto LongestFrame = 1s;
    constexpr auto ConnectWait = 3s;
    // Longer than the LAN's quiet moment before its wait shows (half a second), and the frames it runs at the least.
    constexpr auto Moment = 1s;
    constexpr int32_t LeastFrames = 20;
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    // The game's network from here (its systems made before, on the game's own context), with the host's connections
    // unanswered; the host goes first, its listener with it.
    MCNetTransport& system = MCGameContext::Current().Net();
    MCTestContextScope scope;
    MCUnansweredNet& net = scope.Context().SetNet(std::make_unique<MCUnansweredNet>(system));
    net.Unanswer(Port);
    MCTestGuest::Host bob;
    REQUIRE(bob.Open(std::to_string(Port), "BOB", "BOB'S GAME"));
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    manager.ConnectTcp(std::format("127.0.0.1:{}", Port));
    MCGamesScreen& lan = *MCTestGuest::Games(MCGamesWhere::Lan);
    lan.SetPlayerName("ANN");
    const auto pick = [&]
    {
        REQUIRE(SettleUntil([&] { return !lan.Seen().Rows.empty(); }));
        lan.PickRow(0);
        REQUIRE(lan.Seen().CanJoin);
    };

    // JOIN GAME: the frames go on, its wait shown after a moment; CANCEL calls it off, the connection closed.
    pick();
    const MCFramesRun waited = FramesWhile([&] { lan.PressJoin(); }, [] { return false; }, Moment);
    CHECK(waited.Longest < LongestFrame);
    CHECK(waited.Frames >= LeastFrames);
    CHECK(manager.Joining());
    CHECK_EQ(net.Waiting(), size_t{1});
    CHECK_EQ(DialogText(), Joining);
    PressDialogCancel();
    CHECK(!manager.Joining());
    CHECK_EQ(net.Waiting(), size_t{0});
    CHECK(!MCTestGuest::InSession());
    CHECK(DialogText().empty());
    CHECK(OnLan());

    // Left to wait: given up on after the connection's time, not the host's answer's (5 s), the frames going on.
    pick();
    const MCFramesRun refused =
        FramesWhile([&] { lan.PressJoin(); }, [&] { return DialogText() == NotReached; }, ConnectWait + Moment);
    CHECK_EQ(DialogText(), NotReached);
    CHECK(refused.Longest < LongestFrame);
    CHECK(refused.Took >= ConnectWait);
    CHECK(refused.Took < ConnectWait + Moment);
    CHECK(!manager.Joining());
    CHECK_EQ(net.Waiting(), size_t{0});
    CHECK(!MCTestGuest::InSession());
    PressDialogCancel();
    bob.Close();
}
