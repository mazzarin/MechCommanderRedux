#include "stdafx.h"
#include "MCTest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "camera/MCCamera.h"
#include "fakes/MCMemoryFileSource.h"
#include "camera/MCViewWindow.h"
#include "engine/MCByteFlag.h"
#include "gui/MCGuiGlobals.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCPauseScreen.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCMissionGlobals.h"
#include "main/MCPreviewMap.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "mission/MCScenarioPart.h"
#include "network/MCMapPacket.h"
#include "network/MCMatchFeatures.h"
#include "object/MCBrainParameters.h"
#include "object/MCForces.h"
#include "object/MCGameObject.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCPotentialContact.h"
#include "object/MCTeam.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "platform/MCPresenter.h"
#include "platform/MCUtf8Path.h"
#include "terrain/MCTerrain.h"

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What the map maker sees", step 7): --preview-map, the map
// editor's Preview (main/MCPreviewMap.h).

namespace
{
    /// <summary>A computer unit the tests' missions carry: its side (the mission's TeamID), its commander, where it stands.</summary>
    struct MCTestUnit
    {
        int32_t TeamId = 0;
        int32_t CommanderId = 0;
        float X = 0.0f;
        float Y = 0.0f;
    };

    /// <summary>A unit on each side, the Inner Sphere's, the Clans' and the third side's, each on a drop zone of the Arena's mission.</summary>
    constexpr std::array<MCTestUnit, 3> TestUnits = {{
        {.TeamId = MCForces::InnerSphereId, .CommanderId = 0, .X = -1250.0f, .Y = -1250.0f},
        {.TeamId = MCForces::ClanId, .CommanderId = 1, .X = 1625.0f, .Y = 925.0f},
        {.TeamId = MCForces::RenegadesId, .CommanderId = 2, .X = 500.0f, .Y = 1600.0f},
    }};
    /// <summary>The units' mech (an Uller), pilot and brain, as the original's first mission has them.</summary>
    constexpr uint32_t UllerObject = 15;
    constexpr std::string_view UllerProfile = "PM200400";
    constexpr std::string_view PilotProfile = "PMW00031";
    constexpr std::string_view PilotBrain = "pbrain";
    /// <summary>The computer units' ControlType: the AI's.</summary>
    constexpr uint32_t ComputerControl = 2;
    /// <summary>
    /// The unit with orders (the third side's, its pilot's number), as the map editor saves a unit's: the editor's patrol
    /// brain, and its section of the map's orders file, named after the map as the editor names it: the engage radius
    /// and run in cells 2 and 9, a path from where it stands to a point <see cref="PatrolReach"/> east.
    /// </summary>
    constexpr int32_t OrderedUnit = 3;
    constexpr std::string_view OrdersBrain = "DredPatrol01";
    constexpr std::string_view OrdersFile = "ZZPREVUParams";
    constexpr int32_t EngageRadiusCell = 2;
    constexpr float PatrolEngageRadius = 300.0f;
    constexpr int32_t RunCell = 9;
    constexpr int32_t PatrolRun = 1;
    constexpr float PatrolReach = 400.0f;
    /// <summary>The orders file a preview of the map's mission names (MCPreviewMap::Arm's, after the mission).</summary>
    constexpr std::string_view PreviewOrdersFile = "ZZPREVUPreviewParams";

    /// <summary>The map the made maps start from, and the map the test makes (a name of up to eight letters, as the editor's).</summary>
    constexpr std::string_view SourceMap = "ARENA";
    constexpr std::string_view PreviewMapName = "ZZPREVU";
    /// <summary>What the made map needs, and its third side's name.</summary>
    constexpr std::string_view PreviewNeeds = "ComputerUnits Renegades";
    constexpr std::string_view ThirdSideName = "Pirates";
    /// <summary>A mission no game has, which an old copy of a map names.</summary>
    constexpr std::string_view MissingMission = "zzgone";
    /// <summary>SavePath and WarriorPath as SYSTEM.CFG sets them, read only at the boot: the made maps are written before it.</summary>
    constexpr std::string_view SaveFolder = "data\\savegame\\";
    constexpr std::string_view WarriorFolder = "data\\missions\\warriors\\";
    /// <summary>The FastFile the source map's mission is in.</summary>
    constexpr std::string_view MissionArchive = "mission.fst";
    /// <summary>A frame's time, and the most frames the game gets to quit in.</summary>
    constexpr float FrameSeconds = 1.0f / 15.0f;
    constexpr int32_t MostQuitFrames = 30;
    /// <summary>How near the map's middle the camera stays (world units).</summary>
    constexpr float PlacedWithin = 1.0f;

    /// <summary>
    /// The warriors' and parts' blocks of <see cref="TestUnits"/>, as the map editor writes them after a match mission's
    /// [Campaign] block (in no group: each its own); with <paramref name="orders"/>, the unit <see cref="OrderedUnit"/>
    /// on patrol, its orders in <see cref="OrdersFile"/> (<see cref="OrdersText"/>).
    /// </summary>
    std::string UnitBlocks(bool orders = false)
    {
        std::string text = std::format("[Warriors]\r\nul NumWarriors = {}\r\n", TestUnits.size());

        if (orders)
        {
            text += std::format("st BrainParameterFile = \"{}\"\r\n", OrdersFile);
        }

        for (size_t unit = 1; unit <= TestUnits.size(); unit++)
        {
            const bool ordered = orders && std::cmp_equal(unit, OrderedUnit);
            text += std::format("[Warrior{}]\r\nst Profile = \"{}\"\r\nst Brain = \"{}\"\r\n", unit, PilotProfile,
                                ordered ? OrdersBrain : PilotBrain);
        }

        text += std::format("[Parts]\r\nul NumParts = {}\r\n", TestUnits.size());

        for (size_t number = 1; number <= TestUnits.size(); number++)
        {
            const MCTestUnit& unit = TestUnits[number - 1];
            text += std::format("[Part{0}]\r\nul ObjectNumber = {1}\r\nul ControlType = {2}\r\nb PlayerPart = False\r\n"
                                "ul ControlDataType = 1\r\nc MyIcon = 0\r\nc TeamID = {3}\r\nc CommanderID = {4}\r\n"
                                "st ObjectProfile = \"{5}\"\r\nul Pilot = {0}\r\nf PositionX = {6}\r\n"
                                "f PositionY = {7}\r\nf PositionZ = -1.0\r\nf Rotation = 90\r\nul Gesture = 2\r\n"
                                "f Velocity = 0.0\r\nl Active = 1\r\nl Exists = 1\r\n",
                                number, UllerObject, ComputerControl, unit.TeamId, unit.CommanderId, UllerProfile,
                                unit.X, unit.Y);
        }

        return text;
    }

    /// <summary>The orders of unit <see cref="OrderedUnit"/> (<see cref="UnitBlocks"/>): a patrol east from where it stands.</summary>
    MCBrainParameters PatrolOrders()
    {
        constexpr int32_t Points = 2;
        const MCTestUnit& unit = TestUnits[static_cast<size_t>(OrderedUnit - 1)];
        return {
            .Cells = {{.Cell = EngageRadiusCell, .Value = PatrolEngageRadius}, {.Cell = RunCell, .Value = PatrolRun}},
            .Statics = {{.Name = "Path1", .Value = std::vector<float>{unit.X, unit.Y, unit.X + PatrolReach, unit.Y}},
                        {.Name = "NumPoints", .Value = Points},
                        {.Name = "StartTime", .Value = 0}}};
    }

    /// <summary>The map's orders file, <see cref="OrdersFile"/>, as the map editor saves it (its pilot's number the map's).</summary>
    std::string OrdersText()
    {
        return std::format("FITini\r\n{}FITend\r\n", MCBrainParametersText(PatrolOrders(), OrderedUnit));
    }

    /// <summary>A file a test makes in the user folder, gone with it (made or not).</summary>
    struct MCMadeFile
    {
        std::string Path;

        ~MCMadeFile() { MCFileSystem::RemoveFile(Path); }
    };

    /// <summary>
    /// <paramref name="make"/>, run before the game boots: the user folder the boot sets set already (where the maps are
    /// made), the game folder's mission archive open in a context of the test's own (the boot opens every FastFile
    /// itself, so none may be open then).
    /// </summary>
    void BeforeBoot(const std::function<void()>& make)
    {
        MCFileSystem::SetUserRoot(MCTestGame::UserFolder());
        MCTestContextScope scope;
        MCFastFileSet& fastFiles = scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());

        if (const std::expected<void, std::string> opened = fastFiles.Open(MissionArchive); !opened.has_value())
        {
            FAIL(std::format("can't open {}: {}", MissionArchive, opened.error()));
        }

        make();
    }

    /// <summary>The game folder's copy of <paramref name="gamePath"/>, whatever the user folder holds.</summary>
    std::string GameFolderCopy(std::string_view gamePath)
    {
        return std::format("{}/{}", MCFileSystem::ToUtf8(MCFileSystem::GameRoot()), gamePath);
    }

    /// <summary>The bytes of the game's file <paramref name="path"/>, as text.</summary>
    std::string ReadText(std::string_view path)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(path), 0);
        std::string text(file.GetLength(), '\0');
        REQUIRE_EQ(file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size())),
                   static_cast<int32_t>(text.size()));
        return text;
    }

    /// <summary>
    /// The map the preview test makes in the user folder from the Arena's, as the map editor would save one: its room
    /// packet naming its own mission and needing the map's units and its third side; its mission the Arena's, its third
    /// side named in its [Teams] block, a unit on each side after its [Campaign] block, the third side's on patrol (its
    /// orders in the map's orders file). Gone when the test ends.
    /// </summary>
    class MCPreviewTestMap
    {
    public:
        MCPreviewTestMap()
            : _Room{GamePath(SaveFolder, PreviewMapName, MCMatchMapExtension)}
            , _Mission{GamePath(MissionPath, PreviewMapName, ".fit")}
            , _Orders{GamePath(WarriorFolder, OrdersFile, ".fit")}
        {
            BeforeBoot(
                [this]
                {
                    std::string mission;
                    MCTestGame::CopyRoomPacket(
                        GameFolderCopy(GamePath(SaveFolder, SourceMap, MCMatchMapExtension)), _Room.Path,
                        [&mission](std::string text)
                        {
                            mission = MCTestGame::FitText(text, MCMissionNameKey);
                            text = MCTestGame::WithFitText(std::move(text), MCMissionNameKey, PreviewMapName);
                            return MCRoomPacketWithKeys(text, MCMapPacketKeys{.Needs = std::string(PreviewNeeds)});
                        });

                    std::string fit = ReadText(GamePath(MissionPath, mission, ".fit"));
                    const size_t teams = fit.find("[Teams]");
                    REQUIRE(teams != std::string::npos);
                    const size_t afterTeams = fit.find('\n', teams);
                    REQUIRE(afterTeams != std::string::npos);
                    fit.insert(afterTeams + 1, std::format("st {} = \"{}\"\r\n", MCThirdSideKey, ThirdSideName));
                    const size_t end = fit.rfind("FITend");
                    REQUIRE(end != std::string::npos);
                    fit.insert(end, UnitBlocks(true));
                    WriteText(_Mission.Path, fit);
                    WriteText(_Orders.Path, OrdersText());
                });
        }

        MCPreviewTestMap(const MCPreviewTestMap&) = delete;
        MCPreviewTestMap& operator=(const MCPreviewTestMap&) = delete;

    private:
        /// <summary>Writes <paramref name="text"/> as the game's file <paramref name="path"/>.</summary>
        static void WriteText(const std::string& path, std::string_view text)
        {
            MCFile written;
            REQUIRE_EQ(written.Create(path), 0);
            REQUIRE_EQ(written.Write(std::span(reinterpret_cast<const uint8_t*>(text.data()), text.size())),
                       static_cast<int32_t>(text.size()));
        }

        MCMadeFile _Room;
        MCMadeFile _Mission;
        MCMadeFile _Orders;
    };

    /// <summary>Runs frames until the game has asked to quit (or a few seconds passed); whether it has.</summary>
    bool RunUntilQuit()
    {
        for (int32_t frame = 0; frame < MostQuitFrames && !MCInput::QuitRequested(); frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }

        return MCInput::QuitRequested();
    }
}

/// <summary>
/// A preview's mission reads as a match's start file with no players: the mission up to its [Campaign] block; where the
/// map needs its units, each under its side's computer commander, the computer's to run, from part and pilot 1 on; the
/// start file's counts, the mission's [Campaign] block and the end. Without them, no part.
/// </summary>
TEST_CASE("map preview: the mission reads as a match's start file with no players, the map's units from part 1 on")
{
    constexpr std::string_view Path = "data\\missions\\zzprevu.fit";
    MCTestContextScope scope;
    const std::string mission = "FITini\r\n[Teams]\r\nb AlliedTeam = False\r\n[Campaign]\r\nl MaxTonnage = 990\r\n" +
                                UnitBlocks() + "FITend\r\n";
    const MCPreviewMap::MCPreviewMission preview = MCPreviewMap::MissionText(
        Path, mission, MCMatchFeature::ComputerUnits | MCMatchFeature::Renegades, PreviewOrdersFile);
    const std::string& text = preview.Text;
    // No unit has orders: no orders file.
    CHECK(preview.Orders.empty());
    CHECK(!text.contains("BrainParameterFile"));

    // The mission's own [Campaign] block (the map's picture's) after the units, without them.
    CHECK(text.starts_with("FITini\n[Teams]\nb AlliedTeam = False\n"));
    CHECK(text.find("[Campaign]") > text.find("[Parts]"));
    CHECK(text.ends_with("[Campaign]\nl MaxTonnage = 990\n\nFITend\n\n"));
    MCFitIniFile start;
    REQUIRE_EQ(start.OpenImage(Path, std::vector<uint8_t>(text.begin(), text.end())), 0);
    REQUIRE_EQ(start.SeekBlock("Parts"), 0);
    CHECK_EQ(start.Read<uint32_t>("NumParts").value_or(0), static_cast<uint32_t>(TestUnits.size()));
    REQUIRE_EQ(start.SeekBlock("Warriors"), 0);
    CHECK_EQ(start.Read<uint32_t>("NumWarriors").value_or(0), static_cast<uint32_t>(TestUnits.size()));

    for (int32_t number = 1; number <= static_cast<int32_t>(TestUnits.size()); number++)
    {
        const MCTestUnit& unit = TestUnits[static_cast<size_t>(number - 1)];
        const MCPart part = ReadScenarioPart(start, number);
        CHECK_EQ(part.CommanderId, MCForces::ComputerCommander(unit.TeamId));
        CHECK_EQ(part.TeamId, unit.TeamId);
        CHECK_EQ(part.ControlType, ComputerControl);
        CHECK_EQ(part.Pilot, static_cast<uint32_t>(number));
        REQUIRE_EQ(start.SeekBlock(std::format("Warrior{}", number)), 0);
        CHECK_EQ(start.Read<std::string>("Brain").value_or(""), std::string(PilotBrain));
    }

    const MCPreviewMap::MCPreviewMission plain = MCPreviewMap::MissionText(Path, mission, 0, PreviewOrdersFile);
    CHECK(!plain.Text.contains("[Part1]"));
    CHECK(plain.Text.contains("[Parts]\nul NumParts = 0\n"));
    CHECK(plain.Orders.empty());
}

/// <summary>
/// A unit's orders in the map's orders file reach the preview's: its [Warriors] block names a file of its own, which
/// holds them under the unit's pilot's number in it, as a match's start file has them.
/// </summary>
TEST_CASE("map preview: a unit's orders go in an orders file of the preview's own, which its mission names")
{
    constexpr std::string_view Path = "data\\missions\\zzprevu.fit";
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    files.AddFile(GamePath(WarriorPath, OrdersFile, ".fit"), OrdersText());
    const std::string mission = "FITini\r\n[Teams]\r\nb AlliedTeam = False\r\n[Campaign]\r\nl MaxTonnage = 990\r\n" +
                                UnitBlocks(true) + "FITend\r\n";
    const MCPreviewMap::MCPreviewMission preview = MCPreviewMap::MissionText(
        Path, mission, MCMatchFeature::ComputerUnits | MCMatchFeature::Renegades, PreviewOrdersFile);

    MCFitIniFile start;
    REQUIRE_EQ(start.OpenImage(Path, std::vector<uint8_t>(preview.Text.begin(), preview.Text.end())), 0);
    REQUIRE_EQ(start.SeekBlock("Warriors"), 0);
    CHECK_EQ(start.Read<std::string>("BrainParameterFile").value_or(""), std::string(PreviewOrdersFile));
    REQUIRE_EQ(start.SeekBlock(std::format("Warrior{}", OrderedUnit)), 0);
    CHECK_EQ(start.Read<std::string>("Brain").value_or(""), std::string(OrdersBrain));

    // The orders under the unit's pilot's number in the preview, which is its part's.
    const MCPart part = ReadScenarioPart(start, OrderedUnit);
    CHECK_EQ(preview.Orders, std::format("FITini\n{}FITend\n", MCBrainParametersText(PatrolOrders(), part.Pilot)));
    MCFitIniFile orders;
    REQUIRE_EQ(orders.OpenImage("zzorders.fit", std::vector<uint8_t>(preview.Orders.begin(), preview.Orders.end())), 0);
    CHECK(MCReadBrainParameters(orders, static_cast<int32_t>(part.Pilot)).Parameters ==
          std::optional<MCBrainParameters>(PatrolOrders()));
}

/// <summary>
/// --preview-map on a map with a unit on each of the three sides: once its start-up is over the game is paused with
/// nothing over the map, the map revealed for good and every unit seen, the third side under its mission's name; the
/// camera on the map's middle zooms while paused; Escape's ABORT MISSION quits the game, with no results.
/// </summary>
TEST_CASE_ISOLATED("game: --preview-map shows a map paused and whole with every side's units, and ABORT quits")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCPreviewTestMap map;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartPreview(PreviewMapName));
    CHECK(GamePaused);
    CHECK(!MCPauseScreen::Shows());
    CHECK_EQ(MCPreviewMap::Mission(), std::string(PreviewMapName));
    const uint32_t needed = MCMatchFeature::ComputerUnits | MCMatchFeature::Renegades;
    CHECK_EQ(MCPreviewMap::Features() & needed, needed);

    // The third side, under the name its mission gives it.
    REQUIRE(RenegadesTeam() != nullptr);
    CHECK_EQ(Forces().ThirdSide.Name, std::string(ThirdSideName));

    // The whole map revealed, for good.
    CHECK(Scenario()->AlwaysRevealed != 0);
    const MCByteFlag& seen = *Terrain()->ISVisibleBits;
    uint32_t unseen = 0;

    for (uint32_t row = 0; row < seen.Rows(); row++)
    {
        for (uint32_t column = 0; column < seen.Columns(); column++)
        {
            unseen += seen.GetFlag(row, column) ? 0 : 1;
        }
    }

    CHECK_EQ(unseen, 0u);

    // Every unit loaded on its side, under its computer commander; every other side's a seen contact of the Inner
    // Sphere's, the side the preview sees by (its own units are no contacts).
    REQUIRE_EQ(Scenario()->NumParts(), static_cast<uint32_t>(TestUnits.size()));
    const std::array<std::shared_ptr<MCTeam>, TestUnits.size()> teams = {InnerSphereTeam(), ClanTeam(),
                                                                         RenegadesTeam()};

    for (size_t number = 1; number <= TestUnits.size(); number++)
    {
        MCTest::Scope scope(std::format("part {}", number));
        const MCPart& part = Scenario()->Parts[number];
        const auto unit = std::dynamic_pointer_cast<MCGameObject>(part.Object.lock());
        REQUIRE(unit != nullptr);
        CHECK_EQ(part.CommanderId, MCForces::ComputerCommander(TestUnits[number - 1].TeamId));
        CHECK(unit->GetTeam() == teams[number - 1]);
        const auto contact = static_cast<MCContactStatus>(InnerSphereTeam()->GetContactType(*unit));
        CHECK((teams[number - 1] == InnerSphereTeam() || contact == MCContactStatus::Visual));
    }

    // The unit on patrol has its orders, from the map's orders file through the preview's own.
    const auto patrol =
        std::dynamic_pointer_cast<MCMover>(Scenario()->Parts[static_cast<size_t>(OrderedUnit)].Object.lock());
    REQUIRE(patrol != nullptr);
    const std::shared_ptr<MCMechWarrior> pilot = patrol->GetPilot();
    REQUIRE(pilot != nullptr);
    CHECK_EQ(pilot->BrainStr, std::string(OrdersBrain));
    CHECK_EQ(pilot->Memory[EngageRadiusCell].Real, PatrolEngageRadius);
    CHECK_EQ(pilot->Memory[RunCell].Integer, PatrolRun);

    // The camera on the map's middle, free; it zooms while paused.
    const std::shared_ptr<MCCamera> eye = Eye();
    REQUIRE(eye != nullptr);
    CHECK(std::fabs(eye->Position.X) < PlacedWithin);
    CHECK(std::fabs(eye->Position.Y) < PlacedWithin);
    const std::shared_ptr<MCViewWindow> view = MCMainView();
    REQUIRE(view != nullptr);
    MCFixedZoomHeight = 0.0f;
    const float closest = view->ZoomTarget;
    MCTacticalInterface::ZoomOut(MCTacticalInterface::ZoomKeyStep, false);
    CHECK(view->ZoomTarget > closest);
    MCTestGame::RunFrame(FrameSeconds);
    CHECK(view->ZoomHeight > closest);
    CHECK(GamePaused);

    // Escape's pause; its ABORT MISSION quits the game, with no results.
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    const std::shared_ptr<MCPauseScreen> pause = MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(pause != nullptr);
    REQUIRE(MCRemadeTest::Press(*pause, "leave"));
    CHECK(RunUntilQuit());
    CHECK(Mission()->State != MCMissionState::Results);
}

/// <summary>
/// The map editor saves a map in the game folder: --preview-map reads that copy, not an older one the user folder holds
/// (here naming a mission no game has); a map with no units of its own previews paused, and Enter quits it.
/// </summary>
TEST_CASE_ISOLATED("game: --preview-map reads the game folder's map over the user folder's old copy; Enter quits")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCMadeFile old{GamePath(SaveFolder, SourceMap, MCMatchMapExtension)};
    std::string mission;
    BeforeBoot(
        [&]
        {
            MCTestGame::CopyRoomPacket(GameFolderCopy(old.Path), old.Path,
                                       [&mission](std::string text)
                                       {
                                           mission = MCTestGame::FitText(text, MCMissionNameKey);
                                           return MCTestGame::WithFitText(std::move(text), MCMissionNameKey,
                                                                          MissingMission);
                                       });
        });

    REQUIRE(MCTestGame::StartPreview(SourceMap));
    CHECK_EQ(MCPreviewMap::Mission(), mission);
    CHECK_EQ(Scenario()->NumParts(), 0u);
    CHECK(GamePaused);
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    CHECK(RunUntilQuit());
    CHECK(Mission()->State != MCMissionState::Results);
}
