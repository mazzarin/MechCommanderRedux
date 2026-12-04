#include "stdafx.h"
#include "MCTest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "gui/MCUpdateDisplay.h"
#include "iface/MCMechIcon.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCMenuScreens.h"
#include "main/MCGameContext.h"
#include "main/MCGameSession.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCResultsMenu.h"
#include "mission/MCResultsReads.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCObjectSystem.h"
#include "platform/MCDisplay.h"
#include "platform/MCInput.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"

#include <RmlUi/Core/Box.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>

// Port-only (SPEC-menus.md's stage 9, step 1): the results remade over the battlefield (mission/MCResultsMenu): a
// campaign mission won and lost, a match's, each counted as 1998's and laid out at the frames' windows and every
// INTERFACE SIZE, from the keys and the mouse, each way out through the flow; and no 1998 results screen made.

namespace
{
    using MCScreenFlow::MCScreenId;

    /// <summary>A test frame's length: the game's pace.</summary>
    constexpr float FrameSeconds = 1.0f / 15.0f;
    /// <summary>The most frames a change of screen, or a mission's start or end, may take (20 seconds).</summary>
    constexpr int32_t MostFrames = 300;
    /// <summary>Frames a change takes to show (the menus' layout, then the presenter's frame).</summary>
    constexpr int32_t SettleFrames = 3;
    /// <summary>The mouse's ticks a test frame counts (the count's steps are 20, a resource point step one).</summary>
    constexpr uint32_t TicksPerFrame = 5;
    /// <summary>The most frames the count may take (1998's took 55 for mission 1 won).</summary>
    constexpr int32_t MostCountFrames = 3000;

    /// <summary>Results: won, lost (single player's: above 3 a win).</summary>
    constexpr uint32_t Won = 5;
    constexpr uint32_t Lost = 2;
    /// <summary>A body location's damage state once it's destroyed, and an object's status when disabled.</summary>
    constexpr int LocationGone = 2;
    constexpr int ObjectDisabled = 1;

    /// <summary>The results' places (ui/results.rml).</summary>
    constexpr const char* PanelId = "results";
    constexpr const char* MoveOnId = "move-on";
    constexpr const char* RematchId = "rematch";
    constexpr const char* RetryId = "retry";
    constexpr const char* FiguresId = "figures";
    constexpr const char* SalvageId = "salvage";
    /// <summary>How far the panel's middle may be from the window's (a pixel's rounding).</summary>
    constexpr float MiddleSlack = 1.0f;

    struct MCWindowSize
    {
        int32_t Width;
        int32_t Height;
    };

    /// <summary>A remade screen's recorded frames' windows (SPEC-menus.md, "Testing"): 4:3, 16:9 and 5:4.</summary>
    constexpr std::array<MCWindowSize, 3> FrameWindows = {{{640, 480}, {1280, 720}, {1280, 1024}}};
    /// <summary>The window the INTERFACE SIZEs are each checked in (the players' commonest).</summary>
    constexpr MCWindowSize InterfaceWindow{1920, 1080};
    /// <summary>How near the results' unit must be to the battle's (a float's rounding).</summary>
    constexpr float UnitSlack = 0.01f;

    void RunFrames(int32_t frames)
    {
        for (int32_t frame = 0; frame < frames; ++frame)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }
    }

    /// <summary>Runs frames until no change of screen runs and none waits (at most <see cref="MostFrames"/>).</summary>
    void RunWhileChanging()
    {
        for (int32_t frame = 0; frame < MostFrames && MCScreenChange::Running(); frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }

        MCTestGame::RunFrame(FrameSeconds);

        for (int32_t frame = 0; frame < MostFrames && MCScreenChange::Running(); frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }
    }

    std::vector<MCScreenId> StackNow()
    {
        const std::span<const MCScreenId> stack = MCScreenFlow::Stack();
        return {stack.begin(), stack.end()};
    }

    /// <summary>The window made <paramref name="width"/> x <paramref name="height"/> pixels (in points on a dense screen).</summary>
    bool SetWindowPixels(int width, int height)
    {
        SDL_Window& window = MCInput::Display()->Window();
        const float density = std::max(SDL_GetWindowPixelDensity(&window), 1.0f);
        SDL_SetWindowSize(&window, static_cast<int>(std::lround(static_cast<float>(width) / density)),
                          static_cast<int>(std::lround(static_cast<float>(height) / density)));
        SDL_SyncWindow(&window);
        int pixelWidth = 0;
        int pixelHeight = 0;
        SDL_GetWindowSizeInPixels(&window, &pixelWidth, &pixelHeight);
        return pixelWidth == width && pixelHeight == height;
    }

    MCRmlMenus& Menus()
    {
        const MCOptionalRef<MCRmlMenus> menus = MCRmlMenus::Running();
        REQUIRE(menus.has_value());
        return menus->get();
    }

    /// <summary>
    /// What is wrong with <paramref name="layer"/>'s shown documents at the window: boxes outside it or spilling, and
    /// texts under the floor or without their contrast at the layer's unit; empty: nothing.
    /// </summary>
    std::string Problems(const MCRmlLayer& layer)
    {
        return MCRmlChecks::BoxProblems(layer.Context()) + MCRmlChecks::Illegible(layer.Context(), layer.Unit()) +
               MCRmlChecks::RhythmProblems(layer.Context(), layer.Unit());
    }

    /// <summary>A mouse event at window pixel (<paramref name="x"/>, <paramref name="y"/>) as SDL sends it, then a frame.</summary>
    void SendMouse(SDL_EventType type, float x, float y)
    {
        SDL_Window& window = MCInput::Display()->Window();
        const float density = std::max(SDL_GetWindowPixelDensity(&window), 1.0f);
        SDL_Event event{};
        event.type = type;

        if (type == SDL_EVENT_MOUSE_MOTION)
        {
            event.motion.windowID = SDL_GetWindowID(&window);
            event.motion.x = x / density;
            event.motion.y = y / density;
        }
        else
        {
            event.button.windowID = SDL_GetWindowID(&window);
            event.button.button = SDL_BUTTON_LEFT;
            event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            event.button.clicks = 1;
            event.button.x = x / density;
            event.button.y = y / density;
        }

        MCInput::HandleEvent(event);
        MCTestGame::RunFrame(FrameSeconds);
    }

    /// <summary>A player's click in the middle of the results' element <paramref name="id"/>.</summary>
    void ClickOn(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* element = MCRemadeTest::Find(screen, id);
        REQUIRE(element != nullptr);
        REQUIRE(element->IsVisible(true));
        const Rml::Vector2f middle =
            element->GetAbsoluteOffset(Rml::BoxArea::Border) + element->GetBox().GetSize(Rml::BoxArea::Border) / 2.0f;
        SendMouse(SDL_EVENT_MOUSE_MOTION, middle.x, middle.y);
        SendMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, middle.x, middle.y);
        SendMouse(SDL_EVENT_MOUSE_BUTTON_UP, middle.x, middle.y);
    }

    std::shared_ptr<MCResultsScreen> TheResults()
    {
        return MCRemadeTest::OnTop<MCResultsScreen>(MCRemadeTest::MCLayer::Mission);
    }

    /// <summary>The mission's end as the game decides it, its count's clock the test's (the mouse timer stopped).</summary>
    void EndMission(uint32_t result, bool quit)
    {
        MouseTimerKill();
        ScenarioResult = result;
        Mission()->EndScenarioRequested = quit ? -1 : 0;

        for (int32_t frame = 0; frame < MostFrames && Mission()->State != MCMissionState::Results; frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }

        REQUIRE(Mission()->State == MCMissionState::Results);
        REQUIRE(Mission()->ResultsUp());
    }

    /// <summary>The count run to its end, the test's ticks a frame; the frames it took.</summary>
    int32_t CountToTheEnd()
    {
        int32_t frame = 0;

        for (; frame < MostCountFrames && !Mission()->ResultsFinished(); ++frame)
        {
            MouseTicks += TicksPerFrame;
            MCTestGame::RunFrame(FrameSeconds);
        }

        RunFrames(SettleFrames);
        return frame;
    }

    /// <summary>
    /// The results laid out with nothing spilling or cut and every text over the floor at the frames' windows (with
    /// <c>--shots</c> each saved as <paramref name="name"/>).
    /// </summary>
    void CheckLaidOut(std::string_view name)
    {
        for (const MCWindowSize& window : FrameWindows)
        {
            REQUIRE(SetWindowPixels(window.Width, window.Height));
            RunFrames(SettleFrames);
            const std::string where = std::format("{}x{}: ", window.Width, window.Height);
            CHECK_EQ(where + Problems(Menus().Mission()), where);
            MCScreenInput::SaveWindowShot(std::format("{}_{}x{}", name, window.Width, window.Height));
        }
    }

    /// <summary>
    /// A campaign mission won in the players' commonest window at INTERFACE SIZE <paramref name="size"/> (the battle's,
    /// which the results keep): the results drawn at the battle's unit (a line of its screen), that many times fewer
    /// lines than UI RESOLUTION's, nothing spilling or cut and every text over the floor (with <c>--shots</c> saved).
    /// </summary>
    void CheckAtInterfaceSize(int size)
    {
        if (!MCTestGame::Available())
        {
            return;
        }

        const MCTestGame::SaveGameCleanup saves;
        MCTestGame::BootInLargeWindow(InterfaceWindow.Height, size);
        MCTestGame::BootOptions.WindowWidth = InterfaceWindow.Width;
        MCTestGame::BootOptions.WindowHeight = InterfaceWindow.Height;
        REQUIRE(MCTestGame::ReachFirstResults(Won));
        REQUIRE(TheResults() != nullptr);
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
        RunFrames(SettleFrames);
        REQUIRE(Mission()->ResultsFinished());

        const int lines = MCInput::Display()->Height();
        CHECK_EQ(lines, static_cast<int>(std::lround(static_cast<double>(InterfaceWindow.Height) *
                                                     OriginalInterfaceSize / static_cast<double>(size))));
        CHECK(std::fabs(Menus().Mission().Unit() -
                        static_cast<float>(InterfaceWindow.Height) / static_cast<float>(lines)) < UnitSlack);
        const std::string where = std::format("interface size {}: ", size);
        CHECK_EQ(where + Problems(Menus().Mission()), where);
        MCScreenInput::SaveWindowShot(std::format("results_interface_{}", size));
    }

    /// <summary>
    /// Where the battle's five numbers' strip is, and each number in it ("x,y wxh", the strip's first): what the count
    /// must leave as it was while it shows them.
    /// </summary>
    std::string FigurePlaces(const MCResultsScreen& results)
    {
        Rml::Element* strip = MCRemadeTest::Find(results, FiguresId);
        REQUIRE(strip != nullptr);
        const auto place = [](Rml::Element& element)
        {
            const Rml::Vector2f at = element.GetAbsoluteOffset(Rml::BoxArea::Border);
            const Rml::Vector2f size = element.GetBox().GetSize(Rml::BoxArea::Border);
            return std::format("{},{} {}x{}; ", at.x, at.y, size.x, size.y);
        };

        std::string places = place(*strip);

        for (int i = 0; i < strip->GetNumChildren(); ++i)
        {
            Rml::Element& figure = *strip->GetChild(i);

            for (int j = 0; j < figure.GetNumChildren(); ++j)
            {
                places += place(*figure.GetChild(j));
            }
        }

        return places;
    }

    /// <summary>The results' panel in the middle of the window over the battlefield (SPEC-menus.md, "Over the battlefield").</summary>
    void CheckCentred(const MCResultsScreen& results)
    {
        Rml::Element* panel = MCRemadeTest::Find(results, PanelId);
        REQUIRE(panel != nullptr);
        const float left = panel->GetAbsoluteOffset(Rml::BoxArea::Border).x;
        const float width = panel->GetBox().GetSize(Rml::BoxArea::Border).x;
        const float window = static_cast<float>(Menus().Width());
        CHECK(std::fabs(left + width / 2.0f - window / 2.0f) <= MiddleSlack);
    }

    /// <summary>The player's first pilot's 'Mech in the mission, as the results list it.</summary>
    std::shared_ptr<MCBattleMech> FirstMech()
    {
        for (uint32_t number = 1; number <= Scenario()->NumWarriors(); number++)
        {
            const std::shared_ptr<MCMechWarrior> warrior = Scenario()->Warrior(number);
            const std::shared_ptr<MCGameObject> vehicle =
                warrior != nullptr && warrior->OnHomeTeam() != 0 ? LockObject(warrior->Vehicle) : nullptr;

            if (vehicle != nullptr && vehicle->ObjectClass == MCObjectClass::BattleMech)
            {
                return std::static_pointer_cast<MCBattleMech>(vehicle);
            }
        }

        return nullptr;
    }

    /// <summary>
    /// The commander of the mission's first enemy unit under a commander a match's player could be, that unit woken (a
    /// match's results count only units in the battle); -1 for none. (A test keeps no unit: one outliving the mission
    /// would be destroyed after the game.)
    /// </summary>
    int32_t WakeFirstEnemy()
    {
        for (uint32_t number = 1; number <= Scenario()->NumWarriors(); number++)
        {
            const std::shared_ptr<MCMechWarrior> warrior = Scenario()->Warrior(number);
            const auto mover = warrior != nullptr && warrior->OnHomeTeam() == 0
                                   ? std::dynamic_pointer_cast<MCMover>(LockObject(warrior->Vehicle))
                                   : nullptr;

            if (mover != nullptr && MCForces::IsPlayerCommander(mover->GetCommanderId()))
            {
                mover->SetAwake(1);
                return mover->GetCommanderId();
            }
        }

        return -1;
    }

    /// <summary>A player named <paramref name="name"/> in the session, ordering commander <paramref name="commander"/>.</summary>
    void AddPlayer(MCSessionManager& session, uint32_t id, const char* name, int32_t commander)
    {
        const auto player = std::make_shared<MCFidpPlayer>(id, DPNAME{name, name}, 0);
        player->PlayerNumber = commander;
        session.Players.push_back(player);
    }

    /// <summary>The campaign's briefing for mission <paramref name="mission"/>, the main menu under it.</summary>
    void CheckOnBriefing(int32_t mission)
    {
        REQUIRE(Mission()->State == MCMissionState::Logistics);
        CHECK(Scenario() == nullptr);
        CHECK(!Mission()->ResultsUp());
        CHECK(!Menus().Mission().Showing());
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        REQUIRE(logistics != nullptr);
        CHECK_EQ(logistics->CurrentMission, mission);
        CHECK(MCCampaignMenu::Shown());
        const std::vector<MCScreenId> landed = {MCMenuScreens::Main(), MCMenuScreens::Campaign()};
        CHECK(StackNow() == landed);
        CHECK_EQ(MCScreenFlow::Unrouted(), 0u);
    }
}

/// <summary>
/// A campaign mission won: the remade results come up over the battlefield, MISSION SUCCESSFUL under the mission's name,
/// and count as 1998's did (the RP, the five numbers, the objectives, the pilots, then the salvage), laid out at the
/// frames' windows and every INTERFACE SIZE; ENTER (NEXT MISSION) fades out to the next mission's briefing, the main
/// menu under it. No 1998 results screen is made.
/// </summary>
TEST_CASE_ISOLATED(
    "game: a campaign mission won: the remade results count up, and NEXT MISSION goes to the next briefing")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::SaveGameCleanup saves;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());

    for (int32_t i = 0; i < Scenario()->Objectives.Count(); i++)
    {
        Scenario()->Objectives[i].Status = MCScenarioObjective::Succeeded;
    }

    // The 'Mech hurt: its left arm gone, a third of its right arm's armour left.
    {
        const std::shared_ptr<MCBattleMech> mech = FirstMech();
        REQUIRE(mech != nullptr);
        mech->Armor[MechLeftArm].CurArmor = 0.0f;
        mech->BodyAt(MechLeftArm).DamageState = LocationGone;
        mech->Armor[MechRightArm].CurArmor = static_cast<float>(mech->Armor[MechRightArm].MaxArmor) / 3.0f;
    }

    EndMission(Won, false);
    std::shared_ptr<MCResultsScreen> results = TheResults();
    REQUIRE(results != nullptr);
    CHECK(results->Eyebrow().starts_with("Operation 1 · Mission 1 · "));
    CHECK_EQ(results->Title(), std::string(MCResultsMenu::WonTitle));
    CHECK_EQ(results->MoveOnWord(), std::string(MCResultsMenu::NextMissionWord));
    CHECK(!results->RematchShown());
    CHECK(!results->RetryShown());
    CHECK(!MCRemadeTest::Visible(*results, RetryId));
    CHECK_EQ(MCRemadeTest::Words(*results, MoveOnId), std::string(MCResultsMenu::NextMissionWord));

    // At first nothing counted; the count shows a step at a time.
    CHECK(!results->Finished());
    CHECK(std::ranges::all_of(results->Pilots(), [](const MCResultsScreen::MCPilotCard& row) { return !row.Shown; }));
    CHECK(
        std::ranges::none_of(results->Figures(), [](const MCResultsScreen::MCFigure& figure) { return figure.Shown; }));
    const std::string figuresAtFirst = FigurePlaces(*results);
    const int32_t frames = CountToTheEnd();
    CHECK(results->Finished());
    CHECK(frames > 1);
    // The numbers showed in places held for them: the strip kept its size and nothing in it moved (in WIP 5 it grew a
    // line as the first showed, moving all under it).
    CHECK_EQ(FigurePlaces(*results), figuresAtFirst);
    // Every objective succeeded: their RP earned, each listed done.
    CHECK_EQ(results->Earned(), MCGroupedPoints(results->Results().ResourcePointsEarned));
    CHECK(results->Results().ResourcePointsEarned > 0);
    REQUIRE(!results->Objectives().empty());
    CHECK(std::ranges::all_of(results->Objectives(), [](const MCResultsScreen::MCObjectiveRow& row)
                              { return row.Shown && row.State == "done"; }));
    REQUIRE(!results->Pilots().empty());
    CHECK(std::ranges::all_of(results->Pilots(), [](const MCResultsScreen::MCPilotCard& row)
                              { return row.Shown && !row.Name.empty() && row.Skills.size() == 4; }));
    // The 'Mech as the battle left it (a tester's "I can't see mech status"): its diagram's locations in their damage's
    // colours, its condition, not lost.
    {
        const MCResultsScreen::MCPilotCard& card = results->Pilots().front();
        const std::string source = card.Outline.substr(0, card.Outline.find(' '));
        const std::string states = source.substr(source.rfind('/') + 1);
        REQUIRE_EQ(states.size(), MCMechIcon::MaxParts);
        CHECK_EQ(states[MechLeftArm], '3');
        CHECK_EQ(states[MechRightArm], '1');
        CHECK_EQ(states[MechCenterTorso], '-');
        CHECK(card.Condition > 0);
        CHECK(card.Condition < 100);
        CHECK(!card.Shade.empty());
        CHECK(!card.Lost);
        CHECK(card.Health > 0);
    }

    CHECK(std::ranges::all_of(results->Figures(), [](const MCResultsScreen::MCFigure& figure)
                              { return figure.Shown && !figure.Number.empty(); }));
    CheckCentred(*results);
    CheckLaidOut("results_won");

    // ENTER: NEXT MISSION, the next briefing.
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    CheckOnBriefing(1);
}

/// <summary>
/// A campaign mission lost (ABORT MISSION's way: the player quit it): MISSION FAILED, no RP, REPLAY MISSION; Escape
/// shows the rest of the count at once; a click on REPLAY MISSION fades out to the same mission's briefing.
/// </summary>
TEST_CASE_ISOLATED(
    "game: a campaign mission lost: Escape skips the count, and REPLAY MISSION goes to its briefing again")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::SaveGameCleanup saves;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());
    // Its 'Mech disabled: crossed out on its pilot's card.
    {
        const std::shared_ptr<MCBattleMech> mech = FirstMech();
        REQUIRE(mech != nullptr);
        mech->Status = ObjectDisabled;
    }

    EndMission(Lost, true);
    std::shared_ptr<MCResultsScreen> results = TheResults();
    REQUIRE(results != nullptr);
    CHECK_EQ(results->Title(), std::string(MCResultsMenu::LostTitle));
    CHECK_EQ(results->MoveOnWord(), std::string(MCResultsMenu::ReplayMissionWord));
    CHECK(results->RetryShown());
    CHECK_EQ(MCRemadeTest::Words(*results, RetryId), std::string(MCResultsMenu::RetryWord));
    CHECK(results->Earned().empty());
    CHECK(!results->Finished());

    // Escape: everything at once, the count's time not moved on.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunFrames(SettleFrames);
    CHECK(results->Finished());
    CHECK(Mission()->State == MCMissionState::Results);
    CHECK(std::ranges::all_of(results->Pilots(), [](const MCResultsScreen::MCPilotCard& row) { return row.Shown; }));
    REQUIRE(!results->Pilots().empty());
    CHECK(results->Pilots().front().Lost);
    CHECK_EQ(results->Pilots().front().Condition, 0);
    CheckLaidOut("results_lost");

    // Escape once counted does nothing: the results' ways on are their buttons.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunFrames(SettleFrames);
    CHECK(Mission()->State == MCMissionState::Results);
    CHECK(TheResults() == results);

    ClickOn(*results, MoveOnId);
    RunWhileChanging();
    CheckOnBriefing(0);
}

/// <summary>
/// A long salvage (the user's, 26 Nov: "the salvage bar overflows": mission 6's six 'Mechs and five parts ran past the
/// panel's foot, over the HUD strip): every 'Mech on mission 1's map salvaged and thirty parts, more rows than the room
/// under the objectives holds at any window. At the frames' windows, 16:9 and 21:9 the list scrolls inside that room,
/// its foot over the panel's, nothing spilling or cut, its rows as wide as the objectives over them (its rail in the gap
/// beside it: the user's, 26 Nov, "why is salvage scroll a little narrower"); Up from NEXT MISSION takes the keys' focus to it, Down scrolls it
/// to its last row, shown whole, and Up at its top goes back to NEXT MISSION.
/// </summary>
TEST_CASE_ISOLATED("game: a long salvage scrolls inside the results' panel, every row reached from the keys")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr size_t Parts = 30;
    constexpr int32_t MostKeys = 200;
    constexpr float Slack = 0.5f;
    constexpr std::array<MCWindowSize, 5> Windows = {
        {{640, 480}, {1280, 720}, {1280, 1024}, {1920, 1080}, {3440, 1440}}};
    const MCTestGame::SaveGameCleanup saves;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());
    const std::shared_ptr<MCTacticalMap> map = TacticalMap();
    REQUIRE(map != nullptr);

    for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; partId++)
    {
        if (const std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId);
            mover != nullptr && mover->ObjectClass == MCObjectClass::BattleMech)
        {
            map->AddSalvage(mover);
        }
    }

    const std::vector<std::shared_ptr<MCGameObject>> mechs = MCResultsReads::Salvage();
    REQUIRE(!mechs.empty());
    size_t parts = 0;

    for (int32_t id = 1; id < NumMasterComponents() && parts < Parts; id++)
    {
        if (!MasterComponentList[id].Name.empty())
        {
            mechs.front()->AddSalvage(static_cast<uint8_t>(id), 1);
            parts++;
        }
    }

    REQUIRE_EQ(parts, Parts);

    for (int32_t i = 0; i < Scenario()->Objectives.Count(); i++)
    {
        Scenario()->Objectives[i].Status = MCScenarioObjective::Succeeded;
    }

    EndMission(Won, false);
    std::shared_ptr<MCResultsScreen> results = TheResults();
    REQUIRE(results != nullptr);
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    RunFrames(SettleFrames);
    REQUIRE(results->Finished());
    REQUIRE_EQ(results->Salvage().size(), mechs.size() + Parts);

    Rml::Element* list = MCRemadeTest::Find(*results, SalvageId);
    Rml::Element* moveOn = MCRemadeTest::Find(*results, MoveOnId);
    REQUIRE(list != nullptr);
    REQUIRE(moveOn != nullptr);
    REQUIRE(list->GetParentNode() != nullptr);
    Rml::Element* panel = MCRemadeTest::Find(*results, PanelId);
    REQUIRE(panel != nullptr);
    REQUIRE(panel->GetNumChildren() > 0);
    Rml::Element& box = *list->GetParentNode();
    Rml::Element& frame = *panel->GetChild(0);
    const auto top = [](Rml::Element& element) { return element.GetAbsoluteOffset(Rml::BoxArea::Border).y; };
    const auto bottom = [&top](Rml::Element& element)
    { return top(element) + element.GetBox().GetSize(Rml::BoxArea::Border).y; };

    for (const MCWindowSize& window : Windows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        RunFrames(SettleFrames);
        const std::string where = std::format("{}x{}: ", window.Width, window.Height);
        CHECK_EQ(where + Problems(Menus().Mission()), where);
        // Inside the panel, and longer than its room: it scrolls.
        CHECK(bottom(box) <= bottom(frame) + Slack);
        CHECK(list->GetScrollHeight() > list->GetClientHeight() + Slack);
        CHECK(list->IsClassSet("long"));
        CHECK(list->GetClientWidth() >= box.GetClientWidth() - Slack);
        MCScreenInput::SaveWindowShot(std::format("results_salvage_{}x{}", window.Width, window.Height));
    }

    // From the keys: Down from NEXT MISSION to the list and through it to its last row, then Up through it and back.
    Rml::Context& context = Menus().Mission().Context();
    moveOn->Focus(true);
    MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    RunFrames(1);
    REQUIRE(context.GetFocusElement() == list);
    const auto atEnd = [list]
    { return list->GetScrollTop() + list->GetClientHeight() >= list->GetScrollHeight() - Slack; };

    for (int32_t key = 0; key < MostKeys && !atEnd(); key++)
    {
        MCScreenInput::RealKey(SDL_SCANCODE_DOWN);
    }

    RunFrames(1);
    CHECK(atEnd());
    CHECK(context.GetFocusElement() == list);
    Rml::ElementList rows;
    list->QuerySelectorAll(rows, ".salvage-row");
    // (RmlUi keeps the rows' pattern among them, never shown.)
    std::erase_if(rows, [](Rml::Element* row) { return !row->IsVisible(true); });
    REQUIRE_EQ(rows.size(), mechs.size() + Parts);
    CHECK(bottom(*rows.back()) <= top(*list) + list->GetClientHeight() + Slack);

    for (int32_t key = 0; key < MostKeys && context.GetFocusElement() == list; key++)
    {
        MCScreenInput::RealKey(SDL_SCANCODE_UP);
    }

    RunFrames(1);
    CHECK(context.GetFocusElement() == moveOn);
}

/// <summary>
/// A match's results, as a LAN guest's game ends its match: MISSION SUCCESSFUL or FAILED for the player's side, the
/// match's time, its numbers at once, the player's side's pilots in 1998's twelve boxes as they stand (a match changes
/// no pilot: no gains, no promotion), C the enemy's and round again; DONE alone (no REMATCH: a guest's); ENTER leaves
/// the match's mission.
/// </summary>
TEST_CASE_ISOLATED("game: a match's results show each side's pilots' cards, and DONE leaves the match")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::SaveGameCleanup saves;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());
    // The campaign mission under way made a LAN match's, as a guest's game plays it.
    auto game = std::make_shared<MCMultiPlayer>();
    MCGameContext::Current().SetMultiPlayer(game);
    REQUIRE_EQ(game->Start(), 0);
    game->SessionManager->CurrentConnection = MCNetProtocol::TcpIp;
    game->InMission = true;
    // The two players, BOB the player's commander, ANN the enemy's.
    REQUIRE(HomeCommander() != nullptr);
    const int32_t home = HomeCommander()->GetId();
    const int32_t enemy = WakeFirstEnemy();
    REQUIRE(enemy >= 0);
    REQUIRE(enemy != home);
    AddPlayer(*game->SessionManager, 1, "BOB", home);
    AddPlayer(*game->SessionManager, 2, "ANN", enemy);
    EndMission(Won, false);

    std::shared_ptr<MCResultsScreen> results = TheResults();
    REQUIRE(results != nullptr);
    CHECK(results->Finished());
    CHECK_EQ(results->MoveOnWord(), std::string(MCResultsMenu::DoneWord));
    CHECK(!results->RematchShown());
    CHECK(!MCRemadeTest::Visible(*results, RematchId));
    CHECK(!results->RetryShown());
    CHECK(!MCRemadeTest::Visible(*results, RetryId));
    CHECK_EQ(results->MatchTime().size(), 5u);
    CHECK(results->Objectives().empty());
    // The pilots by side, as 1998's FRIENDLY UNIT STATISTICS and ENEMY UNIT STATISTICS: the player's first.
    REQUIRE_EQ(results->Pages().size(), 2u);
    CHECK(!results->Pages()[0].Name.empty());
    CHECK(results->Pages()[0].Name != results->Pages()[1].Name);
    const auto shows = [&results](size_t page)
    {
        REQUIRE_EQ(results->PageShown(), page);
        CHECK(!results->Pilots().empty());
        // Each card's name is its MechWarrior's callsign (a match's movers carry their commander's name).
        CHECK(std::ranges::all_of(results->Pilots(),
                                  [](const MCResultsScreen::MCPilotCard& card)
                                  {
                                      return card.Shown && !card.Name.empty() && !card.Promoted &&
                                             std::ranges::all_of(
                                                 card.Skills, [](const MCResultsScreen::MCSkill& skill)
                                                 { return skill.Gain.empty() && skill.Gained == 0.0f; });
                                  }));
    };

    shows(0);
    CHECK(std::ranges::all_of(results->Figures(), [](const MCResultsScreen::MCFigure& figure)
                              { return figure.Shown && !figure.Number.empty(); }));
    CheckLaidOut("results_match");

    // C the enemy's side, C again the player's (round: RmlUi's pattern after the names is no choice), Z the enemy's.
    for (const size_t page : {1u, 0u})
    {
        MCScreenInput::RealKey(SDL_SCANCODE_C);
        RunFrames(1);
        shows(page);
    }

    MCScreenInput::RealKey(SDL_SCANCODE_Z);
    RunFrames(SettleFrames);
    shows(1);
    MCScreenInput::SaveWindowShot("results_match_enemy");

    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    RunWhileChanging();
    CHECK(Mission()->State == MCMissionState::Logistics);
    CHECK(Scenario() == nullptr);
    CHECK(!Mission()->ResultsUp());
    CHECK(!Menus().Mission().Showing());
}

/// <summary>
/// A launcher's match: its results close by themselves after 1998's 90 seconds, ending the game as DONE does (its room
/// doesn't take on after the match: MCMission::EndsAtResults).
/// </summary>
TEST_CASE_ISOLATED("game: a launcher's match's results end the game after 90 seconds")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::SaveGameCleanup saves;
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());
    MCGameContext::Current().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    MultiPlayer()->InMission = true;
    IsMPlayerGame = true;
    double now = 0.0;
    Menus().SetClock([&now] { return now; });
    EndMission(Won, false);
    REQUIRE(TheResults() != nullptr);

    // Up until the time is up.
    now = static_cast<double>(MCMissionEnd::MatchTimeout) / 1000.0 - 1.0;
    RunFrames(SettleFrames);
    CHECK(Mission()->ResultsUp());

    std::optional<int32_t> quit;
    now += 2.0;

    try
    {
        RunFrames(SettleFrames);
    }
    catch (const MCGameQuit& thrown)
    {
        quit = thrown.ExitCode;
    }

    CHECK(quit == std::optional<int32_t>(0));
    CHECK(Scenario() == nullptr);
    Menus().SetClock({});
    IsMPlayerGame = false;
}

/// <summary>The results at each INTERFACE SIZE, over a battle played at it (CheckAtInterfaceSize).</summary>
TEST_CASE_ISOLATED("game: the results at INTERFACE SIZE 100% keep the battle's size, nothing spilling")
{
    CheckAtInterfaceSize(InterfaceSizes[0]);
}

TEST_CASE_ISOLATED("game: the results at INTERFACE SIZE 125% keep the battle's size, nothing spilling")
{
    CheckAtInterfaceSize(InterfaceSizes[1]);
}

TEST_CASE_ISOLATED("game: the results at INTERFACE SIZE 150% keep the battle's size, nothing spilling")
{
    CheckAtInterfaceSize(InterfaceSizes[2]);
}

TEST_CASE_ISOLATED("game: the results at INTERFACE SIZE 175% keep the battle's size, nothing spilling")
{
    CheckAtInterfaceSize(InterfaceSizes[3]);
}

TEST_CASE_ISOLATED("game: the results at INTERFACE SIZE 200% keep the battle's size, nothing spilling")
{
    CheckAtInterfaceSize(InterfaceSizes[4]);
}
