#include "stdafx.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "MCTestGuest.h"
#include "MCTestArchive.h"
#include "RemadeScreens.h"
#include "lib/MCPacketFile.h"
#include "ai/MCTacticalOrder.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "fakes/MCMemoryFileSource.h"
#include "gui/MCGuiSmackerWindow.h"
#include "gui/MCScreenChange.h"
#include "lib/MCFile.h"
#include "lib/MCFirstUse.h"
#include "lib/MCFitIniFile.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCCampaignsMenu.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCBriefingText.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCLogisticsTabs.h"
#include "logistics/MCMechBay.h"
#include "logistics/MCMissionNames.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCSavesMenu.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCPurPilotList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCRegistrySettings.h"
#include "main/MCArtModes.h"
#include "main/MCFanCampaign.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCGameStrings.h"
#include "main/MCLogMechList.h"
#include "main/MCLogWarrior.h"
#include "main/MCLogWarriorList.h"
#include "main/MCLogistics.h"
#include "main/MCLogisticsShared.h"
#include "main/MCMissionGlobals.h"
#include "main/MCSystemConfig.h"
#include "logistics/MCUnitLimits.h"
#include "main/MCPrefs.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "network/MCGameDataHash.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCMover.h"
#include "object/MCTeam.h"
#include "object/MCObjectType.h"
#include "network/MCRoomEnd.h"
#include "platform/MCFileSystem.h"
#include "sound/MCSoundSystem.h"
#include "gui/MCGuiGlobals.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCHoldLists.h"
#include "sprite/MCMechActor.h"
#include "sprite/MCSpriteTree.h"
#include "sprite/MCSceneLights.h"
#include "platform/MCRenderer.h"
#include "platform/MCInput.h"
#include "platform/MCDisplay.h"

#include <nlohmann/json.hpp>

// The menus, the briefing screen and the mission/logistics bridge (P3-log-3): the registry version, the starting
// fit's components, a pilot's profile, the temp folder's clean-up, the menus' screens and states, the drop slots'
// tonnage limit and the operation movie's start delay.

using namespace MCScreenInput;

TEST_CASE("logistics: the stored version matches the build on its first 13 characters and a dot")
{
    constexpr std::string_view build = "MCX v1.8 1234";
    REQUIRE_EQ(build.size(), size_t{13});
    CHECK(RegistryVersionMatches("MCX v1.8 1234.", build));
    // What follows the dot doesn't matter; the build string past 13 characters neither.
    CHECK(RegistryVersionMatches("MCX v1.8 1234.5", build));
    CHECK(RegistryVersionMatches("MCX v1.8 1234.", "MCX v1.8 1234 extra"));
    // No dot, another character there, another build.
    CHECK(!RegistryVersionMatches("MCX v1.8 1234", build));
    CHECK(!RegistryVersionMatches("MCX v1.8 1234-", build));
    CHECK(!RegistryVersionMatches("MCX v1.8 1235.", build));
    CHECK(!RegistryVersionMatches("", build));
    // A build string shorter than 13 characters never matches: the stored one has the dot where the build ended.
    CHECK(!RegistryVersionMatches("MCX v1.8 1.", "MCX v1.8 1"));
    CHECK(!RegistryVersionMatches("MCX v1.8 1", "MCX v1.8 1"));
}

TEST_CASE("logistics: a starting fit counts 50 components, each once, each with its comment")
{
    CHECK_EQ(FitComponents.size(), size_t{50});
    std::set<uint8_t> ids;

    for (const MCFitComponent& component : FitComponents)
    {
        MCTest::Scope scope(std::string(component.Comment));
        CHECK(component.Comment.starts_with("// "));
        CHECK(ids.insert(component.Id).second);
    }

    // The first and the last of the file format's blocks.
    CHECK_EQ(FitComponents.front().Id, uint8_t{0x90});
    CHECK_EQ(FitComponents.back().Id, uint8_t{0xa1});
}

namespace
{
    /// <summary>A test context whose files are in memory (writes land in its scratch folder).</summary>
    struct MemoryFiles
    {
        MemoryFiles() : Files(Scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>())) {}

        MCTestContextScope Scope;
        MCMemoryFileSource& Files;
    };

    /// <summary>Entry <paramref name="name"/> of block <paramref name="block"/> of <paramref name="file"/>.</summary>
    template <MCFitValue T> T Entry(MCFitIniFile& file, std::string_view block, std::string_view name)
    {
        REQUIRE_EQ(file.SeekBlock(block), 0);
        const MCFitResult<T> value = file.Read<T>(name);
        REQUIRE(value.has_value());
        return *value;
    }
}

TEST_CASE("logistics: a pilot's profile from logistics holds its traits, skills and wounds")
{
    MemoryFiles memory;
    std::string name = "Jane Doe";
    std::string callsign = "Ghost";
    std::string picture = "pilot05.tga";
    std::string video = "video5";
    std::string audio = "audio5";
    std::string brain = "pbrain";
    MCLogWarrior warrior;
    warrior.Name = name;
    warrior.Callsign = callsign;
    warrior.Picture = picture;
    warrior.PilotVideo = video;
    warrior.PilotAudio = audio;
    warrior.Brain = brain;
    warrior.PaintScheme = 3;
    warrior.NameIndex = 7;
    warrior.DescIndex = 9;
    warrior.Assigned = true;
    warrior.Personality = {0x0a, 0x14, 0x1e, 0x28};
    warrior.Skills = {0x32, 0x33, 0x34, 0x35};
    warrior.OriginalSkills = {0x28, 0x29, 0x2a, 0x2b};
    warrior.StartingSkills = {0x2d, 0x2e, 0x2f, 0x30};
    warrior.SkillPoints[2] = 1.5f;
    warrior.Wounds = 2.0f;
    // A longer name was there: the profile's name replaces it.
    warrior.FileName = "oldprofile1";

    REQUIRE_EQ(MCMissionLogisticsBridge::LogisticsWarriorProfileWriter("tpak3", warrior), 0);
    CHECK_EQ(warrior.FileName, std::string("tpak3"));

    MCFitIniFile file;
    REQUIRE_EQ(file.Open(GamePath(SaveTempPath, "tpak3", ".fit")), 0);
    CHECK_EQ(Entry<std::string>(file, "General", "Name"), name);
    CHECK_EQ(Entry<std::string>(file, "General", "Callsign"), callsign);
    CHECK_EQ(Entry<std::string>(file, "General", "Picture"), picture);
    CHECK_EQ(Entry<std::string>(file, "General", "Brain"), brain);
    CHECK_EQ(Entry<int32_t>(file, "General", "paintScheme"), 3);
    CHECK_EQ(Entry<int32_t>(file, "General", "NameIndex"), 7);
    CHECK_EQ(Entry<int32_t>(file, "General", "DescIndex"), 9);
    CHECK(Entry<bool>(file, "General", "Assigned"));
    CHECK(!Entry<bool>(file, "General", "NotMineYet"));
    CHECK_EQ(Entry<char>(file, "PersonalityTraits", "Professionalism"), char{0x0a});
    CHECK_EQ(Entry<char>(file, "PersonalityTraits", "Courage"), char{0x28});
    CHECK_EQ(Entry<char>(file, "Skills", "Piloting"), char{0x32});
    CHECK_EQ(Entry<char>(file, "Skills", "Gunnery"), char{0x35});
    CHECK_EQ(Entry<char>(file, "OriginalSkills", "Jumping"), char{0x29});
    // "LatestSkills" are the skills the pilot started the mission with.
    CHECK_EQ(Entry<char>(file, "LatestSkills", "Sensors"), char{0x2f});
    CHECK_EQ(Entry<float>(file, "SkillPoints", "Sensors"), 1.5f);
    CHECK_EQ(Entry<char>(file, "Status", "Wounds"), char{2});
}

TEST_CASE("logistics: the temp folder's FIT files are deleted, nothing else")
{
    MemoryFiles memory;
    const std::string folder = SaveTempPath;
    memory.Files.AddUserFile(folder + "tpak0.fit", std::vector<uint8_t>{'a'});
    memory.Files.AddUserFile(folder + "bridge.fit", std::vector<uint8_t>{'b'});
    memory.Files.AddUserFile(folder + "keep.pak", std::vector<uint8_t>{'c'});
    memory.Files.AddUserFile("data\\save\\other.fit", std::vector<uint8_t>{'d'});
    DestroyAllFitFiles(folder);
    CHECK(!MCFileSystem::Exists(folder + "tpak0.fit"));
    CHECK(!MCFileSystem::Exists(folder + "bridge.fit"));
    CHECK(MCFileSystem::Exists(folder + "keep.pak"));
    CHECK(MCFileSystem::Exists("data\\save\\other.fit"));
}

namespace
{
    /// <summary>Runs the logistics screens for two seconds: a screen change or a dialog settles.</summary>
    void Settle()
    {
        for (int32_t frame = 0; frame < 30; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }
    }
}

namespace
{
    /// <summary>A unit's part type: a mech's.</summary>
    constexpr int32_t MechPartType = 1;

    /// <summary>The remade campaign screen on BRIEFING.</summary>
    MCCampaignScreen& ShowDeploy()
    {
        return MCRemadeTest::CampaignScreen(MCCampaignScreen::MCTab::Briefing);
    }

    /// <summary>BRIEFING's left drag of drop slot <paramref name="slot"/>'s card back onto READY AREA.</summary>
    void CarryOut(MCCampaignScreen& screen, size_t slot)
    {
        screen.PickUpSlot(slot, false);
        REQUIRE(screen.Carried() != nullptr);
        screen.HoldOver(std::nullopt);
        screen.PutDown();
        MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    }

    /// <summary>
    /// On BRIEFING, READY AREA's first unit (a mech) carried into the first drop slot, the drop's limit made its tons more.
    /// </summary>
    std::shared_ptr<MCLogMech> DeployFirstReady(MCCampaignScreen& screen)
    {
        const std::vector<std::shared_ptr<MCLogPart>> ready = MCDeploy::ReadyUnits();
        REQUIRE(!ready.empty());
        REQUIRE_EQ(ready.front()->PartType, MechPartType);
        const std::shared_ptr<MCLogMech> mech = std::static_pointer_cast<MCLogMech>(ready.front());
        MaxDeployTonnage = CurDeployTonnage + static_cast<int32_t>(mech->CurTonnage);
        MCRemadeTest::CarryInto(screen, *mech, 0);
        REQUIRE(MCDeploy::SlotUnit(0) == mech);
        return mech;
    }

    /// <summary>BRIEFING's BEGIN MISSION, then frames until the scenario is up; whether it is.</summary>
    bool BeginMission(MCCampaignScreen& screen)
    {
        constexpr int32_t mostFrames = 300;
        REQUIRE(MCRemadeTest::Press(screen, "begin"));
        const auto playing = [] { return Scenario() != nullptr && Mission()->State == MCMissionState::Scenario; };

        for (int32_t frame = 0; frame < mostFrames && !playing(); frame++)
        {
            MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
        }

        return playing();
    }
}

namespace
{
    /// <summary>
    /// Writes the HD pack's archive of <paramref name="folder"/> in <paramref name="pack"/>: a numbered frame of each of
    /// <paramref name="frameBytes"/>' sizes, its bytes its number.
    /// </summary>
    /// <returns>The bytes it stores, all of which the hold keeps.</returns>
    size_t WriteFramesArchive(const std::filesystem::path& pack, const std::filesystem::path& folder,
                              std::span<const size_t> frameBytes)
    {
        std::vector<MCTestArchive::ArchiveEntry> entries;
        size_t stored = 0;

        for (size_t frame = 0; frame < frameBytes.size(); frame++)
        {
            entries.push_back(
                MCTestArchive::Raw(std::format("{}.hdf", frame),
                                   std::vector<uint8_t>(frameBytes[frame], static_cast<uint8_t>(frame + 1))));
            stored += frameBytes[frame];
        }

        const std::filesystem::path file = std::filesystem::path(pack / folder).concat(".hda");
        std::filesystem::create_directories(file.parent_path());
        MCTestArchive::WriteBytes(file, MCTestArchive::BuildArchive(entries));
        return stored;
    }
}

/// <summary>
/// Port-only (SPEC-memory.md's "From the briefing"): a mech put in the lance on BRIEFING, in an empty slot or dropped on
/// another's, has its HD art read from then on, behind the screen, and held for the mission
/// (MCHdArt::HoldMechAhead); taken out before those reads are made, they're still made, and it stays held.
/// </summary>
TEST_CASE_ISOLATED("game: a mech put in the lance at the briefing is held from then, and stays held when taken out")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCScratchFolder pack("mc_briefing_tests", "lance-hold");
    MCTestGame::BootOptions.Started = [folder = pack.Path()]
    {
        GHdArt = 1;
        MCHdArt::ReaderSettings settings = MCHdArt::GetReaderSettings();
        settings.Hold = true;
        MCHdArt::SetReaderSettings(settings);
        MCHdArt::SetPackFolder(folder);
    };

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    MCCampaignScreen& screen = ShowDeploy();
    const std::string mission = Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario));
    REQUIRE(MCHdArt::HoldsFor(mission));

    // Two mechs from READY AREA, standing in for mechs of chassis the mission doesn't list (one bought at the store):
    // mission 1's own force is in the mission's list, read from the briefing's start.
    const std::vector<std::shared_ptr<MCLogPart>> ready = MCDeploy::ReadyUnits();
    REQUIRE(!ready.empty());
    REQUIRE_EQ(ready.front()->PartType, MechPartType);
    const std::shared_ptr<MCLogMech> first = std::static_pointer_cast<MCLogMech>(ready.front());
    const auto other = std::ranges::find_if(ready, [&first](const auto& unit)
                                            { return unit->PartType == MechPartType && unit != first; });
    REQUIRE(other != ready.end());
    const std::shared_ptr<MCLogMech> second = std::static_pointer_cast<MCLogMech>(*other);

    // Two chassis with a folder each of their own (in neither the mission's list nor the other's), and in the pack an
    // archive for each of those folders: every mech chassis in the object file, its folders worked out as a picked
    // mech's are (MechTreeFolders).
    std::map<uint32_t, std::vector<std::filesystem::path>> chassisFolders;
    MCPacketFile objects;
    REQUIRE_EQ(objects.Open(GamePath(ObjectPath, ObjectPakName)), 0);

    for (int32_t number = 1; number < objects.GetNumPackets(); ++number)
    {
        if (std::vector<std::filesystem::path> folders = MechTreeFolders(static_cast<uint32_t>(number));
            !folders.empty())
        {
            chassisFolders.emplace(static_cast<uint32_t>(number), std::move(folders));
        }
    }

    const std::vector<std::filesystem::path> missionFolders = MCHdArt::BriefingFolders(mission);
    const auto ownFolder = [&](uint32_t chassis, uint32_t otherChassis)
    {
        const std::vector<std::filesystem::path>& folders = chassisFolders.at(chassis);
        const std::vector<std::filesystem::path>& others = chassisFolders.at(otherChassis);
        const auto found = std::ranges::find_if(
            folders, [&](const std::filesystem::path& folder)
            { return !std::ranges::contains(missionFolders, folder) && !std::ranges::contains(others, folder); });
        return found != folders.end() ? *found : std::filesystem::path();
    };

    std::filesystem::path firstFolder;
    std::filesystem::path secondFolder;

    for (const uint32_t a : std::views::keys(chassisFolders))
    {
        for (const uint32_t b : std::views::keys(chassisFolders))
        {
            if (firstFolder.empty() && a != b && !ownFolder(a, b).empty() && !ownFolder(b, a).empty())
            {
                first->Chassis = a;
                first->HdFolders = chassisFolders.at(a);
                second->Chassis = b;
                second->HdFolders = chassisFolders.at(b);
                firstFolder = ownFolder(a, b);
                secondFolder = ownFolder(b, a);
            }
        }
    }

    REQUIRE(!firstFolder.empty());
    constexpr std::array<size_t, 3> FirstFrameBytes{3000, 5000, 7000};
    constexpr std::array<size_t, 2> SecondFrameBytes{4000, 6000};
    const size_t stored = WriteFramesArchive(pack.Path(), firstFolder, FirstFrameBytes) +
                          WriteFramesArchive(pack.Path(), secondFolder, SecondFrameBytes);
    MCHdArt::WaitForHold();
    const size_t before = MCHdArt::HeldBytes();

    // With the readers paused (nothing read meanwhile): the first in an empty slot, the second dropped on it (the first
    // out), then the second taken out.
    MCHdArt::HoldReads(true);
    MaxDeployTonnage = CurDeployTonnage + static_cast<int32_t>(first->CurTonnage + second->CurTonnage);
    MCRemadeTest::CarryInto(screen, *first, 0);
    REQUIRE(first->Deployed != 0);
    MCRemadeTest::CarryInto(screen, *second, 0);
    REQUIRE(second->Deployed != 0);
    REQUIRE(first->Deployed == 0);
    CarryOut(screen, 0);
    REQUIRE(second->Deployed == 0);
    CHECK_EQ(MCHdArt::HeldBytes(), before);

    // Let go: the reads both placings asked for are made, and what they read stays held.
    MCHdArt::HoldReads(false);
    MCHdArt::WaitForHold();
    CHECK_EQ(MCHdArt::HeldBytes(), before + stored);
    Settle();
    CHECK_EQ(MCHdArt::HeldBytes(), before + stored);
    CHECK(MCHdArt::HoldsFor(mission));
}

/// <summary>
/// Port-only (SPEC-memory.md's manifest: the players' part, worked out as each mech is picked): a mech's HD folders
/// worked out from its chassis with no mission loaded (MechTreeFolders, as a mech joining the force has them) are
/// those its mission's load draws it from, for every mech in the campaign's first mission, player's and enemy's; and
/// every stock mission names the sprite file the work-out reads (MechSpriteFile).
/// </summary>
TEST_CASE_ISOLATED("game: a picked mech's HD folders are worked out as its mission's load draws it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // Booted first: the missions' files lie in the game's archives.
    REQUIRE(MCTestGame::StartLogistics());
    REQUIRE(MCTestGame::StartCampaignMission());

    for (const MCHoldLists::Mission& listed : MCHoldLists::Missions)
    {
        MCTest::Scope scope{std::string(listed.Name)};
        MCFitIniFile file;
        REQUIRE_EQ(file.Open(GamePath(MissionPath, listed.Name, ".fit")), 0);
        REQUIRE_EQ(file.SeekBlock("SpriteSystem"), 0);
        CHECK(MCIEquals(file.Read<std::string>("SpriteFileName").value_or(""), MechSpriteFile));
    }

    const std::shared_ptr<MCSpriteManager> sprites = SpriteManager();
    REQUIRE(sprites != nullptr);
    size_t mechs = 0;

    for (const MCPart& part : Scenario()->Parts)
    {
        const auto object = std::dynamic_pointer_cast<MCGameObject>(part.Object.lock());

        if (object == nullptr || object->ObjectClass != MCObjectClass::BattleMech)
        {
            continue;
        }

        const auto actor = std::static_pointer_cast<MCMechActor>(object->GetAppearance());
        const auto tree = std::static_pointer_cast<MCSpriteTree>(actor->GetAppearanceType());
        REQUIRE(tree != nullptr);
        const uint32_t chassis = static_cast<uint32_t>(object->GetObjectType()->ObjTypeNum);
        MCTest::Scope scope{std::format("chassis {}", chassis)};
        std::vector<std::filesystem::path> drawn = tree->HdFolders(sprites->Uses90PixelParts());

        for (std::filesystem::path& folder : drawn)
        {
            folder /= "0";
        }

        CHECK(MechTreeFolders(chassis) == drawn);
        ++mechs;
    }

    CHECK(mechs > 1);
}

namespace
{
    /// <summary>The most frames a mission ended at once takes to bring its results up.</summary>
    constexpr int32_t MostFramesToResults = 300;

    /// <summary>
    /// The campaign's first mission started (MCTestGame::StartCampaignMission), ended as <paramref name="result"/> (as a
    /// quick-start mission's when <paramref name="solo"/>), and its results closed: the way back done.
    /// </summary>
    void PlayToResultsAndBack(uint32_t result, bool solo);

    /// <summary>
    /// The mission playing ended as <paramref name="result"/> (as a quick-start mission's when <paramref name="solo"/>),
    /// and its results closed: the way back done.
    /// </summary>
    void EndToResultsAndBack(uint32_t result, bool solo)
    {
        Solo = solo;
        ScenarioResult = result;
        Mission()->EndScenarioRequested = -1;

        for (int32_t frame = 0; frame < MostFramesToResults && Mission()->State != MCMissionState::Results; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }

        REQUIRE(Mission()->State == MCMissionState::Results);
        Mission()->CloseResultsScreen();
        Settle();
    }

    void PlayToResultsAndBack(uint32_t result, bool solo)
    {
        REQUIRE(MCTestGame::StartCampaignMission());
        EndToResultsAndBack(result, solo);
    }
}

/// <summary>
/// Port-only (SPEC-memory.md's "Between missions"): a mission's held art is kept past its end only where a mission plays
/// next. A campaign mission's win holds the next one from its results' close, a loss keeps its own; a won quick-start
/// mission, back to SOLO MISSIONS, lets go of it, as a match does unless its rematch follows.
/// </summary>
TEST_CASE_ISOLATED("game: the hold is kept past a mission's end only where a mission plays next")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCScratchFolder pack("mc_briefing_tests", "between-missions");
    MCTestGame::BootOptions.Started = [folder = pack.Path()]
    {
        GHdArt = 1;
        MCHdArt::ReaderSettings settings = MCHdArt::GetReaderSettings();
        settings.Hold = true;
        MCHdArt::SetReaderSettings(settings);
        MCHdArt::SetPackFolder(folder);
    };

    REQUIRE(MCTestGame::StartLogistics());
    constexpr uint32_t Lost = 0;
    constexpr uint32_t Won = 4;

    // The campaign's win: its next mission held from the results' close, its own let go of.
    PlayToResultsAndBack(Won, false);
    const std::vector<std::string>& missions = Mission()->Scenarios;
    REQUIRE(missions.size() > 1);
    CHECK(MCHdArt::HoldsFor(missions[1]));
    CHECK(!MCHdArt::HoldsFor(missions[0]));

    // What the way back keeps, by where it goes: a loss replays the mission; a quick-start win goes to SOLO
    // MISSIONS; a match keeps it for its rematch alone.
    const auto keeps = [](uint32_t result, bool solo)
    {
        const uint32_t wasResult = ScenarioResult;
        const bool wasSolo = Solo;
        ScenarioResult = result;
        Solo = solo;
        const bool kept = Mission()->KeepsHoldPastEnd();
        ScenarioResult = wasResult;
        Solo = wasSolo;
        return kept;
    };

    CHECK(keeps(Lost, false));
    CHECK(keeps(Won, false));
    CHECK(!keeps(Won, true));
    MCGameContext::Current().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
    CHECK(!MCRoomEnd::RematchAfterMatch());
    CHECK(!keeps(Won, false));
    MCGameContext::Current().SetMultiPlayer(nullptr);

    // A quick-start mission won: SOLO MISSIONS (stage 2's landing; remade in the main menu's panel, stage 7), and
    // nothing held.
    PlayToResultsAndBack(Won, true);
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK(MCMainMenuScreens::Shown(MCMainPanel::Solo));
    CHECK(!MCHdArt::HoldsFor(missions[0]));
    CHECK(!MCHdArt::HoldsFor(missions[1]));
    CHECK_EQ(MCHdArt::HeldBytes(), 0u);
}

/// <summary>
/// Port-only (SPEC-menus.md's stage 2: the menus' data outlives a mission): the mission keeps the logistics' art while it
/// plays, and the way back takes it instead of loading it again; art loaded from other files (the game's files switched
/// meanwhile) is loaded again.
/// </summary>
TEST_CASE_ISOLATED("game: the way back from a mission takes the menus' art kept across it")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    constexpr uint32_t Won = 4;
    const std::span<const uint8_t> shapes = GlobalLog()->MechIconShapes[0].Bytes();
    REQUIRE(!shapes.empty());

    REQUIRE(MCTestGame::StartCampaignMission());
    REQUIRE(Mission()->KeptLogisticsArt != nullptr);
    CHECK(Mission()->KeptLogisticsArt->Files.MechIconShapes[0].Bytes().data() == shapes.data());
    EndToResultsAndBack(Won, false);
    CHECK(Mission()->KeptLogisticsArt == nullptr);
    CHECK(GlobalLog()->MechIconShapes[0].Bytes().data() == shapes.data());

    // Kept from other files: loaded again (the old shapes, still held here, aren't the new ones).
    REQUIRE(MCTestGame::StartCampaignMission());
    const std::shared_ptr<MCLogisticsArt> kept = Mission()->KeptLogisticsArt;
    REQUIRE(kept != nullptr);
    kept->Key.Switches++;
    const std::span<const uint8_t> keptShapes = kept->Files.MechIconShapes[0].Bytes();
    EndToResultsAndBack(Won, false);
    REQUIRE(!GlobalLog()->MechIconShapes[0].Bytes().empty());
    CHECK(GlobalLog()->MechIconShapes[0].Bytes().data() != keptShapes.data());
}

/// <summary>
/// A unit in a drop slot taken out of the force on another screen, then sold, is gone when the briefing screen shows
/// again: its slot shows empty (release 8 kept the slot's block of the unit that no longer was, and drew it).
/// </summary>
TEST_CASE_ISOLATED("game: a deployed unit sold on another screen leaves its drop slot empty")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    MCCampaignScreen& screen = ShowDeploy();
    std::weak_ptr<MCLogMech> sold = DeployFirstReady(screen);
    REQUIRE(!sold.expired());

    // On the 'MECH BAY the mech dragged out of the force (off its drop slot) into the INVENTORY; on PURCHASING sold
    // from there, dragged onto the store (gone).
    MCLogisticsTabs& tabs = screen.Logistics();
    screen.ChooseTab(MCCampaignScreen::MCTab::MechBay);
    MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    const auto cardOf =
        [&tabs, &sold](MCLogisticsTabs::MCPlace place, const std::vector<MCCampaignScreen::MCCard>& cards)
    {
        size_t card = 0;

        while (card < cards.size() && tabs.UnitAt(place, card) != sold.lock())
        {
            card++;
        }

        REQUIRE(card < cards.size());
        return card;
    };

    tabs.Drop(MCLogisticsTabs::MCPlace::Force, cardOf(MCLogisticsTabs::MCPlace::Force, tabs.ForceCards()),
              MCLogisticsTabs::MCPlace::Stored);
    MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    CHECK(MCDeploy::SlotUnit(0) == nullptr);
    screen.ChooseTab(MCCampaignScreen::MCTab::Purchasing);
    MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    tabs.Drop(MCLogisticsTabs::MCPlace::Stored, cardOf(MCLogisticsTabs::MCPlace::Stored, tabs.StoredCards()),
              MCLogisticsTabs::MCPlace::Store);
    REQUIRE(tabs.DealOpen());
    tabs.DealConfirm();
    MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    // Owned no more: in neither the force nor the INVENTORY.
    const auto owned = [&sold](const MCLogMechList& list) { return std::ranges::contains(list.Mechs, sold.lock()); };
    REQUIRE(!owned(*GlobalLog()->ForceMechList));
    REQUIRE(!owned(*GlobalLog()->MechList));

    // Back to BRIEFING: shown with the slot empty.
    screen.ChooseTab(MCCampaignScreen::MCTab::Briefing);
    MCTestGame::RunFrame(MCRemadeTest::FrameSeconds);
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK(MCDeploy::SlotUnit(0) == nullptr);
    REQUIRE(!screen.Groups().empty());
    CHECK_EQ(screen.Groups()[0].Cards[0].Kind, std::to_underlying(MCCampaignScreen::MCCardKind::Empty));
}

/// <summary>
/// An art mode the debug console showed is the run's only: with the player's own HD LIGHTING at NIGHT, the mode
/// "original" turns it off; PREFS saved while it shows (as the in-mission INTERFACE SIZE keys save it) keeps NIGHT and
/// the mode stays shown; opening the preferences puts NIGHT back, and accepting them saves NIGHT, not the mode's.
/// </summary>
TEST_CASE_ISOLATED("game: an art mode the debug console showed ends at the preferences, which save the player's own")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    const std::filesystem::path prefsPath = MCTestGame::PrefsPath();
    const auto savedLighting = [&]
    {
        FinishPrefsWrites();
        MCFitIniFile prefs;
        REQUIRE_EQ(prefs.Open(MCFileSystem::ToUtf8(prefsPath)), 0);
        REQUIRE_EQ(prefs.SeekBlock("MechCommander"), 0);
        return prefs.Read<int32_t>("HDLighting");
    };

    std::filesystem::remove(prefsPath);
    GHdLighting = HdLightingNight;
    const std::optional<MCArtMode> original = ArtModeNamed("original");
    REQUIRE(original.has_value());
    REQUIRE(ShowArtMode(*original).has_value());
    CHECK_EQ(GHdLighting, static_cast<int>(HdLightingOff));

    SavePrefs();
    CHECK_EQ(savedLighting(), MCFitResult<int32_t>(HdLightingNight));
    CHECK_EQ(GHdLighting, static_cast<int>(HdLightingOff));

    // The main menu's PREFERENCES, then ACCEPT.
    std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OpenPreferences(MCSettingsModel::MCSection::Hd);
    REQUIRE(prefs != nullptr);
    CHECK_EQ(GHdLighting, static_cast<int>(HdLightingNight));
    REQUIRE(MCRemadeTest::LeavePreferences(*prefs, "accept"));
    CHECK_EQ(savedLighting(), MCFitResult<int32_t>(HdLightingNight));

    // No mode shown now: the preferences change nothing.
    prefs = MCRemadeTest::OpenPreferences(MCSettingsModel::MCSection::Hd);
    REQUIRE(prefs != nullptr);
    CHECK_EQ(GHdLighting, static_cast<int>(HdLightingNight));
    REQUIRE(MCRemadeTest::LeavePreferences(*prefs, "cancel"));
    GHdLighting = HdLightingOff;
    std::filesystem::remove(prefsPath);
}

/// <summary>
/// A setting changed on Preferences' HD section reaches the mission launched next: HD LIGHTING stepped from OFF to NIGHT
/// there and accepted is written to PREFS, and the new campaign's first mission, begun from the remade briefing, shows
/// at night, its world much darker than with HD LIGHTING off.
/// </summary>
TEST_CASE_ISOLATED("game: HD LIGHTING set to NIGHT on the HD OPTIONS page darkens the mission launched next")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    REQUIRE(MCRenderer::GpuDrawing() == MCGpuDrawing::On);
    const std::filesystem::path prefsPath = MCTestGame::PrefsPath();
    std::filesystem::remove(prefsPath);
    REQUIRE_EQ(GHdLighting, static_cast<int>(HdLightingOff));

    // The preferences, HD, three steps of HD LIGHTING's switch (ON, DUSK, NIGHT), ACCEPT.
    const std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OpenPreferences(MCSettingsModel::MCSection::Hd);
    REQUIRE(prefs != nullptr);
    constexpr int32_t stepsToNight = 3;
    REQUIRE(MCRemadeTest::KeyOn(*prefs, "hd-lighting", SDL_SCANCODE_RIGHT, stepsToNight));
    CHECK_EQ(MCRemadeTest::ChosenWords(*prefs, "hd-lighting"), "Night");
    REQUIRE(MCRemadeTest::LeavePreferences(*prefs, "accept"));
    CHECK_EQ(GHdLighting, static_cast<int>(HdLightingNight));
    FinishPrefsWrites();

    {
        MCFitIniFile prefs;
        REQUIRE_EQ(prefs.Open(MCFileSystem::ToUtf8(prefsPath)), 0);
        REQUIRE_EQ(prefs.SeekBlock("MechCommander"), 0);
        CHECK_EQ(prefs.Read<int32_t>("HDLighting"), MCFitResult<int32_t>(HdLightingNight));
    }

    // The new campaign's first mission begun from the remade briefing (its BEGIN MISSION's request).
    REQUIRE(MCTestGame::StartCampaignMission());
    CHECK(MCSceneLights::TimeOfDay() == MCTimeOfDay::Night);

    // Until units move, as MCTestGame::StartMission waits.
    constexpr int32_t startedTurn = 30;
    constexpr int32_t mostStartFrames = 3000;

    for (int32_t frame = 0; frame < mostStartFrames && Turn <= startedTurn; frame++)
    {
        MCTestGame::RunFrame(1.0f / 15.0f);
    }

    REQUIRE(Turn > startedTurn);

    // Paused, the world (clear of the interface: the panels at the left, the mech bar at the bottom) at night, then
    // with HD LIGHTING off.
    GamePaused = true;
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    const int32_t width = display->Width();
    const int32_t height = display->Height();
    const auto worldLuma = [&]
    {
        constexpr int32_t settleFrames = 2;

        for (int32_t frame = 0; frame < settleFrames; frame++)
        {
            MCTestGame::RunFrame(1.0f / 15.0f);
        }

        const std::expected<std::vector<SDL_Color>, std::string> frame = display->ReadFrame();
        REQUIRE(frame.has_value());
        REQUIRE_EQ(frame->size(), static_cast<size_t>(width) * height);
        double sum = 0.0;
        size_t count = 0;

        for (int32_t y = height / 4; y < height - height / 8; y++)
        {
            for (int32_t x = width / 3; x < width; x++)
            {
                const SDL_Color color = (*frame)[static_cast<size_t>(y) * width + x];
                sum += 0.299 * color.r + 0.587 * color.g + 0.114 * color.b;
                count++;
            }
        }

        return sum / static_cast<double>(std::max<size_t>(count, 1));
    };

    const double night = worldLuma();
    MCScreenInput::SaveShownShot("hd options night mission");
    GHdLighting = HdLightingOff;
    const double off = worldLuma();
    MCScreenInput::SaveShownShot("hd options night mission lighting off");
    std::cout << std::format("  world luma: night {:.1f}, HD lighting off {:.1f}\n", night, off);
    // Night's world light is a third of the day's (MCSceneLights' night look).
    constexpr double atMostOfOff = 0.6;
    CHECK(night < off * atMostOfOff);

    GamePaused = false;
    std::filesystem::remove(prefsPath);
}

namespace
{
    /// <summary>What a campaign save holds that a load brings back: the units, pilots, spare parts and points.</summary>
    struct CampaignState
    {
        std::vector<std::string> Mechs;
        std::vector<std::string> ForceMechs;
        std::vector<int32_t> ForcePilots;
        std::vector<std::string> Pilots;
        std::vector<std::string> AssignedPilots;
        std::vector<std::string> Vehicles;
        std::vector<std::pair<int32_t, int32_t>> Components;
        int32_t Points = 0;
        int32_t Mission = 0;

        bool operator==(const CampaignState&) const = default;
    };

    /// <summary>The current campaign's <see cref="CampaignState"/>.</summary>
    CampaignState TakeState(const MCLogistics& logistics)
    {
        CampaignState state;

        for (const std::shared_ptr<MCLogMech>& mech : logistics.MechList->Mechs)
        {
            state.Mechs.push_back(mech->FileName);
        }

        for (const std::shared_ptr<MCLogMech>& mech : logistics.ForceMechList->Mechs)
        {
            state.ForceMechs.push_back(mech->FileName);
            state.ForcePilots.push_back(mech->PilotIndex);
        }

        for (const std::shared_ptr<MCLogWarrior>& warrior : logistics.WarriorList->Warriors)
        {
            state.Pilots.push_back(warrior->Callsign);
        }

        for (const std::shared_ptr<MCLogWarrior>& warrior : logistics.AssignedWarriorList->Warriors)
        {
            state.AssignedPilots.push_back(warrior->Callsign);
        }

        for (const MCLogVehicleList& list : {std::cref(*logistics.VehicleList), std::cref(*logistics.ForceVehicleList)})
        {
            for (const std::shared_ptr<MCLogVehicle>& vehicle : list.Vehicles)
            {
                state.Vehicles.push_back(vehicle->FileName);
            }
        }

        for (const std::shared_ptr<MCLogInventoryItem>& item : logistics.ComponentInventory->Items)
        {
            state.Components.emplace_back(item->MasterID, item->Count);
        }

        state.Points = ResourcePoints;
        state.Mission = logistics.CurrentMission;
        return state;
    }
}

TEST_CASE_ISOLATED("game: a saved campaign loads back with its units, pilots, spare parts and points")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    REQUIRE(!logistics->ForceMechList->Mechs.empty());
    REQUIRE(!logistics->ComponentInventory->Items.empty());
    // A spare part and some points of the player's own, so the save holds more than the campaign's start.
    logistics->ComponentInventory->Items.front()->Count += 3;
    ResourcePoints += 1234;
    const CampaignState saved = TakeState(*logistics);
    REQUIRE_EQ(logistics->SaveCampaign("p3roundtrip"), 0);

    // Spent and sold since: the load puts it all back (a reload of the force: no time passes, nobody heals).
    ResourcePoints = 1;
    logistics->MechList->Clear();
    REQUIRE_EQ(logistics->LoadCampaign("p3roundtrip", ".sav", false, true), 0);
    const CampaignState loaded = TakeState(*logistics);
    CHECK(loaded.Mechs == saved.Mechs);
    CHECK(loaded.ForceMechs == saved.ForceMechs);
    CHECK(loaded.ForcePilots == saved.ForcePilots);
    CHECK(loaded.Pilots == saved.Pilots);
    CHECK(loaded.AssignedPilots == saved.AssignedPilots);
    CHECK(loaded.Vehicles == saved.Vehicles);
    CHECK(loaded.Components == saved.Components);
    CHECK_EQ(loaded.Points, saved.Points);
    CHECK_EQ(loaded.Mission, saved.Mission);
    MCFileSystem::RemoveFile(GamePath(SavePath, "p3roundtrip", ".sav"));
    MCFileSystem::RemoveFile(GamePath(SavePath, "p3roundtrip", ".pur"));
}

TEST_CASE_ISOLATED("game: a save naming a mission the campaign doesn't have is refused")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // Its saves in a folder of its own, gone with it whatever its result: a refused one left behind would be the
    // next test's to read.
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    const int32_t goodMission = logistics->CurrentMission;
    const auto scenarios = static_cast<int32_t>(Mission()->Scenarios.size());

    // One past the last scenario is the campaign's end and loads; further on, or below 0, picks no scenario.
    for (const int32_t mission : {scenarios + 1, scenarios + 1000, -1, std::numeric_limits<int32_t>::min()})
    {
        MCTest::Scope entry(std::format("mission {}", mission));
        logistics->CurrentMission = mission;
        REQUIRE_EQ(logistics->SaveCampaign("p3badmission"), 0);
        CHECK(logistics->LoadCampaign("p3badmission", ".sav", false, true) != 0);
    }

    logistics->CurrentMission = goodMission;
    REQUIRE_EQ(logistics->SaveCampaign("p3badmission"), 0);
    CHECK_EQ(logistics->LoadCampaign("p3badmission", ".sav", false, true), 0);
    CHECK_EQ(logistics->CurrentMission, goodMission);
}

namespace
{
    /// <summary>Replaces the one <paramref name="from"/> in <paramref name="text"/> with <paramref name="to"/>.</summary>
    void ReplaceOnce(std::string& text, std::string_view from, std::string_view to)
    {
        const size_t at = text.find(from);
        REQUIRE(at != std::string::npos);
        REQUIRE(text.find(from, at + 1) == std::string::npos);
        text.replace(at, from.size(), to);
    }

    /// <summary>A save's packets as stored, each with its storage.</summary>
    struct SavePackets
    {
        std::vector<std::vector<uint8_t>> Packets;
        std::vector<MCPacketStorage> Storages;
    };

    /// <summary>Save <paramref name="name"/>'s packets.</summary>
    SavePackets ReadSave(std::string_view name)
    {
        SavePackets save;
        MCPacketFile in;
        REQUIRE_EQ(in.Open(GamePath(SavePath, name, ".sav")), 0);

        for (int32_t packet = 0; packet < in.GetNumPackets(); ++packet)
        {
            REQUIRE_EQ(in.SeekPacket(packet), 0);
            std::vector<uint8_t> bytes(static_cast<size_t>(in.GetPacketSize()));
            REQUIRE_EQ(in.ReadPacket(packet, bytes), static_cast<int32_t>(bytes.size()));
            save.Packets.push_back(std::move(bytes));
            save.Storages.push_back(in.GetStorageType());
        }

        REQUIRE(!save.Packets.empty());
        return save;
    }

    /// <summary>
    /// Writes save <paramref name="name"/> as <paramref name="save"/>, its settings (its first packet, a FIT file's
    /// text) changed by <paramref name="change"/>.
    /// </summary>
    void WriteSave(std::string_view name, SavePackets save, const std::function<void(std::string&)>& change)
    {
        std::string settings(save.Packets.front().begin(), save.Packets.front().end());
        change(settings);
        save.Packets.front().assign(settings.begin(), settings.end());
        MCPacketFile out;
        REQUIRE_EQ(out.Create(GamePath(SavePath, name, ".sav")), 0);
        out.Reserve(static_cast<int32_t>(save.Packets.size()));

        for (size_t packet = 0; packet < save.Packets.size(); ++packet)
        {
            out.WritePacket(static_cast<int32_t>(packet), save.Packets[packet], save.Storages[packet]);
        }
    }

    /// <summary>The most copies a save's unit entry may ask for (MCLogisticsCampaign.cpp's MostCopies).</summary>
    constexpr int32_t MostCopies = 1000;

    /// <summary>
    /// A new campaign's save settings with the force's first mech made a spare one (the spares' blocks come first:
    /// Mech0).
    /// </summary>
    void MakeSpareMech(std::string& settings)
    {
        ReplaceOnce(settings, "ul NumMechs=0", "ul NumMechs=1");
        ReplaceOnce(settings, "ul NumAssMechs=3", "ul NumAssMechs=2");
    }

    /// <summary>Save settings whose spare mech's entry (Mech0) asks for <paramref name="count"/> copies.</summary>
    void AskCopies(std::string& settings, int32_t count)
    {
        const size_t block = settings.find("[Mech0]");
        REQUIRE(block != std::string::npos);
        const size_t lineEnd = settings.find('\n', block);
        REQUIRE(lineEnd != std::string::npos);
        const std::string_view newline = settings[lineEnd - 1] == '\r' ? "\r\n" : "\n";
        settings.insert(lineEnd + 1, std::format("l NumAvailable={}{}", count, newline));
    }
}

/// <summary>
/// Port fix: a save asking for more copies of a spare unit than a campaign could hold (NumAvailable past 1000; one
/// asking 2^31 hung the load making them) is refused, where the same save asking for none past it loads them. A new
/// campaign's save, its first mech made a spare one.
/// </summary>
TEST_CASE_ISOLATED("game: a save asking for more copies of a spare mech than a campaign could hold is refused")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Save = "p3copies";
    // Its save in a folder of its own, gone with it whatever its result.
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    NewCampaign();
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    REQUIRE_EQ(logistics->SaveCampaign(Save), 0);

    // The force's first mech saved as a spare one, kept to start each try from.
    WriteSave(Save, ReadSave(Save), MakeSpareMech);
    const SavePackets spare = ReadSave(Save);
    REQUIRE_EQ(logistics->LoadCampaign(Save, ".sav", false, true), 0);
    CHECK_EQ(logistics->MechList->GetMechCount(), 1);

    // The spare mech's entry asking for that many copies.
    const auto askFor = [&](int32_t count)
    { WriteSave(Save, spare, [count](std::string& settings) { AskCopies(settings, count); }); };

    askFor(MostCopies);
    CHECK_EQ(logistics->LoadCampaign(Save, ".sav", false, true), 0);
    CHECK_EQ(logistics->MechList->GetMechCount(), MostCopies);
    askFor(MostCopies + 1);
    CHECK(logistics->LoadCampaign(Save, ".sav", false, true) != 0);
    CHECK_EQ(logistics->MechList->GetMechCount(), 0);
}

namespace
{
    /// <summary>
    /// Loads save <paramref name="name"/> as a player does: the main menu's LOAD GAME (stage 5's), the save picked,
    /// LOAD pressed.
    /// </summary>
    void LoadFromScreen(std::string_view name)
    {
        REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
        Settle();
        REQUIRE(MCSavesMenu::Screen().has_value());
        MCSavesScreen& screen = MCSavesMenu::Screen()->get();
        const auto save = std::ranges::find(screen.Saves(), name);
        REQUIRE(save != screen.Saves().end());
        screen.Pick(static_cast<int>(save - screen.Saves().begin()));
        screen.PressMain();
        Settle();
    }
}

/// <summary>
/// Port-only (Redux HD): a save its load would refuse once begun is refused before the campaign playing is let go
/// (MCLogistics::RefusalAhead; the load empties the campaign's lists as it begins): one naming a mission past the
/// campaign's end, its end (which picks no scenario) or none, one whose spare mech asks for more copies than a campaign
/// could hold, and one with a component entry gone. The load screen says the save couldn't be loaded, and RETURN TO
/// GAME goes back to the campaign as it was.
///
/// A load refused once begun has emptied the lists, so it leaves no campaign: the main menu's RETURN TO GAME and SAVE
/// GAME wait for the next load. A player's crashes on 0.6.3 came back through RETURN TO GAME: in the mech lab, a mech
/// dragged to the inventory or a portrait clicked read a pilot gone from the emptied list, and on a new start the store,
/// and the mission start's save, read the shop's lists that no campaign had made (here they're there, empty, from the
/// start).
/// </summary>
TEST_CASE_ISOLATED(
    "game: a save its load would refuse is refused with the campaign kept; one refused in its load leaves none")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    // Its saves in a folder of its own, gone with it whatever its result: the refused one left behind (as a failed run
    // left it, 24 Nov) was every later test's in its worker to read as the game started.
    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    REQUIRE(logistics->PurMechList != nullptr);
    REQUIRE(logistics->PurVehicleList != nullptr);
    REQUIRE(logistics->PurPilotList != nullptr);
    CHECK(logistics->PurMechList->Mechs.empty());
    CHECK(logistics->PurVehicleList->Vehicles.empty());
    CHECK(logistics->PurPilotList->Pilots.empty());
    const auto scenarios = static_cast<int32_t>(Mission()->Scenarios.size());

    // A campaign, with a good save of it and the refused ones made from that.
    NewCampaign();
    Settle();
    const int32_t goodMission = logistics->CurrentMission;
    REQUIRE(goodMission >= 0);
    REQUIRE_EQ(logistics->SaveCampaign("p3good"), 0);
    const SavePackets good = ReadSave("p3good");
    const size_t mechs = logistics->ForceMechList->Mechs.size();
    const size_t pilots = logistics->AssignedWarriorList->Warriors.size();
    REQUIRE(mechs > 0);
    const std::string mission = std::format("l MissionNumber={}\r\n", goodMission);
    const auto naming = [&mission](std::string_view becomes)
    {
        return [&mission, becomes = std::string(becomes)](std::string& settings)
        { ReplaceOnce(settings, mission, becomes); };
    };

    const std::array<std::pair<std::string_view, std::function<void(std::string&)>>, 5> refused = {{
        {"p3past", naming(std::format("l MissionNumber={}\r\n", scenarios + 1))},
        {"p3end", naming(std::format("l MissionNumber={}\r\n", scenarios))},
        {"p3none", naming("")},
        {"p3copies",
         [](std::string& settings)
         {
             MakeSpareMech(settings);
             AskCopies(settings, MostCopies + 1);
         }},
        {"p3component", [](std::string& settings) { ReplaceOnce(settings, "[Componant0]", "[Xomponant]"); }},
    }};

    for (const auto& [name, change] : refused)
    {
        MCTest::Scope entry(name);
        REQUIRE_EQ(logistics->SaveCampaign(name), 0);
        WriteSave(name, good, change);

        // The main menu, and the save refused: the load screen stays up, saying so, the campaign as it was.
        logistics->SetUpMainScreen();
        Settle();
        REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
        LoadFromScreen(name);
        REQUIRE(MCSavesMenu::Screen().has_value());
        MCSavesScreen& loadGame = MCSavesMenu::Screen()->get();
        CHECK(loadGame.Shown());
        REQUIRE(loadGame.Dialog());
        CHECK(loadGame.Dialog()->Shown());
        CHECK_EQ(loadGame.Dialog()->Saying().Question, std::string(MCSavesMenu::RefusedText));
        CHECK_EQ(logistics->CurrentMission, goodMission);
        CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
        CHECK_EQ(logistics->AssignedWarriorList->Warriors.size(), pilots);
        CHECK(!logistics->PurMechList->Mechs.empty());

        // OK, then Escape: the main menu's RETURN TO GAME and SAVE GAME, and RETURN TO GAME back to the campaign.
        MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
        Settle();
        CHECK(!loadGame.Dialog()->Shown());
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
        Settle();
        REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
        CHECK(MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "return"));
        CHECK(MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "save"));
        ReturnToGame();
        Settle();
        CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
        CHECK_EQ(logistics->CurrentMission, goodMission);
        CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
    }

    // A load refused once begun (the game's own, as a mission's start reads it): no campaign behind the main menu, where
    // neither shows, and RETURN TO GAME's way goes nowhere.
    logistics->SetUpMainScreen();
    Settle();
    REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
    CHECK(logistics->LoadCampaign("p3past", ".sav", false, true) != 0);
    CHECK_EQ(logistics->CurrentMission, -1);
    MCTestGuest::Panel(MCMainPanel::Main).Refresh();
    Settle();
    CHECK(!MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "return"));
    CHECK(!MCRemadeTest::Visible(MCTestGuest::Panel(MCMainPanel::Main), "save"));
    ReturnToGame();
    Settle();
    CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());

    // The next load fills the lists again and opens the campaign.
    LoadFromScreen("p3good");
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    REQUIRE(MCSavesMenu::Screen().has_value());
    CHECK(!MCSavesMenu::Screen()->get().Shown());
    CHECK_EQ(logistics->CurrentMission, goodMission);
    CHECK(!logistics->ForceMechList->Mechs.empty());
    CHECK(!logistics->AssignedWarriorList->Warriors.empty());
    CHECK(!logistics->PurMechList->Mechs.empty());
    logistics->SetUpMainScreen();
    Settle();
}

namespace
{
    /// <summary>The save whose campaign file is broken under it.</summary>
    constexpr std::string_view UnreadCampaignSave = "p3master";
    /// <summary>The campaign file's block every load reads (MCMission::ReadMissionLists), and the name that hides it.</summary>
    constexpr std::string_view MoviesBlock = "[Movies]";
    constexpr std::string_view HiddenMoviesBlock = "[Xovies]";

    /// <summary>The files the test put (MCFileSystem::PutImage) taken away, however the test ends.</summary>
    class PutFiles
    {
    public:
        PutFiles() = default;
        PutFiles(const PutFiles&) = delete;
        PutFiles& operator=(const PutFiles&) = delete;

        ~PutFiles() { MCFileSystem::ClearPutImages(); }
    };

    /// <summary>The game file <paramref name="gamePath"/>'s text.</summary>
    std::string GameFileText(const std::string& gamePath)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(gamePath), 0);
        std::string text(file.FileSize(), '\0');
        REQUIRE_EQ(file.Read(std::span(reinterpret_cast<uint8_t*>(text.data()), text.size())),
                   static_cast<int32_t>(text.size()));
        return text;
    }
}

/// <summary>
/// Port-only (the WIP 15 review): a save whose campaign file doesn't read (a fan campaign's without a Movies block, here
/// the game's own with it hidden) is refused with the campaign playing kept. RefusalAhead read only the Scenarios block,
/// and the load went on past ReloadCampaign's failure, playing the last campaign's scenarios with the save's force; the
/// game's own load (a mission's start) now stops there, leaving no campaign, as any load refused once begun.
/// </summary>
TEST_CASE_ISOLATED("game: a save whose campaign file doesn't read is refused with the campaign kept")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    REQUIRE(MCTestGame::StartLogistics([&pinned] { pinned.emplace(); }));
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    NewCampaign();
    Settle();
    const int32_t goodMission = logistics->CurrentMission;
    REQUIRE(goodMission >= 0);
    REQUIRE_EQ(logistics->SaveCampaign(UnreadCampaignSave), 0);
    const size_t mechs = logistics->ForceMechList->Mechs.size();
    REQUIRE(mechs > 0);

    {
        // The campaign's file read as itself with its Movies block hidden.
        const PutFiles put;
        const std::string master = GamePath(MissionPath, MissionName, ".fit");
        std::string text = GameFileText(master);
        ReplaceOnce(text, MoviesBlock, HiddenMoviesBlock);
        MCFileSystem::PutImage(master, [text = std::move(text)]
                               { return std::optional(std::vector<uint8_t>(text.begin(), text.end())); });

        // LOAD refuses it, saying so, the campaign as it was.
        logistics->SetUpMainScreen();
        Settle();
        REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());
        LoadFromScreen(UnreadCampaignSave);
        REQUIRE(MCSavesMenu::Screen().has_value());
        MCSavesScreen& loadGame = MCSavesMenu::Screen()->get();
        CHECK(loadGame.Shown());
        REQUIRE(loadGame.Dialog());
        CHECK(loadGame.Dialog()->Shown());
        CHECK_EQ(loadGame.Dialog()->Saying().Question, std::string(MCSavesMenu::RefusedText));
        CHECK_EQ(logistics->CurrentMission, goodMission);
        CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
        MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
        Settle();
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
        Settle();
        REQUIRE(MCMenuScreens::Top() == MCMenuScreens::Main());

        // The game's own load stops at the campaign file.
        CHECK(logistics->LoadCampaign(UnreadCampaignSave, ".sav", false, true) != 0);
        CHECK_EQ(logistics->CurrentMission, -1);
    }

    // With the file whole, the save loads.
    LoadFromScreen(UnreadCampaignSave);
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(logistics->CurrentMission, goodMission);
    CHECK_EQ(logistics->ForceMechList->Mechs.size(), mechs);
    logistics->SetUpMainScreen();
    Settle();
}

namespace
{
    /// <summary>The good save beside the damaged ones, and how long before them it was written.</summary>
    constexpr std::string_view GoodSave = "Kaio, good";
    constexpr int64_t GoodSaveHoursAgo = 2;
    constexpr int64_t SecondsPerHour = 60 * 60;
    /// <summary>A foreign file's length and the pattern of its bytes (no packet file's header).</summary>
    constexpr size_t ForeignBytes = 256;
    constexpr uint32_t ForeignStep = 37;
    constexpr uint32_t ForeignStart = 11;
    /// <summary>How much of its settings a short save has lost.</summary>
    constexpr size_t ShortBy = 40;
    /// <summary>A mission number no campaign has, and a campaign (the [Planet] Setting) the game hasn't.</summary>
    constexpr int32_t NoSuchMission = 9999;
    constexpr int32_t NoSuchCampaign = 5;

    /// <summary>
    /// The settings (a save's first packet) of campaign <paramref name="setting"/>'s mission <paramref name="mission"/>
    /// (without its General block for none).
    /// </summary>
    std::string SettingsOf(int32_t setting, std::optional<int32_t> mission)
    {
        const std::string general =
            mission.has_value() ? std::format("[General]\r\nl MissionNumber={}\r\n", *mission) : std::string();
        return std::format(
            "FITini\r\n[Planet]\r\nl Setting={}\r\n{}[ResourcePoints]\r\nul numPoints=1000\r\nFITend\r\n", setting,
            general);
    }

    /// <summary>Writes <paramref name="bytes"/> as save <paramref name="name"/>'s whole file.</summary>
    void WriteSaveFile(std::string_view name, std::span<const uint8_t> bytes)
    {
        MCFile file;
        REQUIRE_EQ(file.Create(GamePath(SavePath, name, ".sav")), 0);
        REQUIRE_EQ(file.Write(bytes), static_cast<int32_t>(bytes.size()));
    }

    /// <summary>Writes save <paramref name="name"/> as a packet file whose one packet is <paramref name="settings"/>.</summary>
    void WriteSettingsSave(std::string_view name, std::string_view settings)
    {
        MCPacketFile out;
        REQUIRE_EQ(out.Create(GamePath(SavePath, name, ".sav")), 0);
        out.Reserve(1);
        out.WritePacket(0, std::span(reinterpret_cast<const uint8_t*>(settings.data()), settings.size()),
                        MCPacketStorage::Raw);
    }

    /// <summary>Save <paramref name="name"/>'s whole file.</summary>
    std::vector<uint8_t> SaveFileBytes(std::string_view name)
    {
        MCFile file;
        REQUIRE_EQ(file.Open(GamePath(SavePath, name, ".sav")), 0);
        std::vector<uint8_t> bytes(file.FileSize());
        REQUIRE_EQ(file.Read(bytes), static_cast<int32_t>(bytes.size()));
        return bytes;
    }

    /// <summary>
    /// The damaged saves a player's folder can hold, by name: an empty file, a foreign one, a packet file whose settings
    /// aren't a FIT file, one cut short inside its settings (its points gone), one naming no mission, and ones naming a
    /// campaign the game hasn't and missions their campaign hasn't (below it, and past it).
    /// </summary>
    std::vector<std::string> WriteDamagedSaves()
    {
        std::vector<std::string> names;
        const auto named = [&names](std::string_view name) -> std::string_view { return names.emplace_back(name); };

        WriteSaveFile(named("Damaged, empty"), {});
        std::vector<uint8_t> foreign(ForeignBytes);

        for (size_t index = 0; index < foreign.size(); index++)
        {
            foreign[index] = static_cast<uint8_t>(ForeignStart + ForeignStep * index);
        }

        WriteSaveFile(named("Damaged, foreign"), foreign);
        WriteSettingsSave(named("Damaged, not settings"),
                          std::string_view(reinterpret_cast<const char*>(foreign.data()), foreign.size()));
        WriteSettingsSave("Damaged, short", SettingsOf(0, 0));
        std::vector<uint8_t> whole = SaveFileBytes(named("Damaged, short"));
        REQUIRE(whole.size() > ShortBy);
        whole.resize(whole.size() - ShortBy);
        WriteSaveFile("Damaged, short", whole);
        WriteSettingsSave(named("Damaged, no mission"), SettingsOf(0, std::nullopt));
        WriteSettingsSave(named("Damaged, campaign"), SettingsOf(NoSuchCampaign, 0));
        WriteSettingsSave(named("Damaged, mission below"), SettingsOf(0, -1));
        WriteSettingsSave(named("Damaged, mission past"), SettingsOf(0, NoSuchMission));
        return names;
    }
}

/// <summary>
/// Damaged saves in the save folder (a player's, or one a test left: the refused test's naming the campaign's end, which
/// tripped 1998's load and save screens' asserts in every later test of its worker as each start made them, 24 Nov)
/// don't stop the menus reading the others: each is logged by its name, kept off CONTINUE and CAMPAIGNS, and listed by
/// its name alone, on LOAD GAME (whose LOAD says it couldn't be loaded) and 1998's screens. The good save beside them
/// still shows and plays. They're there before the main menu first shows.
/// </summary>
TEST_CASE_ISOLATED(
    "game: damaged saves are left off CONTINUE and CAMPAIGNS and named on LOAD GAME; the rest still play")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    std::optional<MCTestGame::PinnedSaves> pinned;
    std::vector<std::string> damaged;
    REQUIRE(MCTestGame::StartLogistics(
        [&]
        {
            pinned.emplace();
            damaged = WriteDamagedSaves();
        }));
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    // As the game starts: no CONTINUE (no save can be read).
    CHECK(MCTestGuest::Panel(MCMainPanel::Main).ContinueLine().empty());

    // A good save, older than the damaged ones, and the game's own save of the campaign's end (the refused test's).
    NewCampaign();
    Settle();
    const int32_t goodMission = logistics->CurrentMission;
    REQUIRE_EQ(logistics->SaveCampaign(GoodSave), 0);
    std::filesystem::last_write_time(MCFileSystem::Resolve(GamePath(SavePath, GoodSave, ".sav")),
                                     std::filesystem::file_time_type::clock::now() -
                                         std::chrono::seconds(GoodSaveHoursAgo * SecondsPerHour));
    logistics->CurrentMission = static_cast<int32_t>(Mission()->Scenarios.size());
    REQUIRE_EQ(logistics->SaveCampaign("Damaged, the campaign's end"), 0);
    damaged.emplace_back("Damaged, the campaign's end");
    logistics->CurrentMission = goodMission;

    // The main menu as a start finds it (no campaign loaded): CONTINUE the good save.
    logistics->SetUpMainScreen();
    Settle();
    logistics->CurrentMission = -1;
    MCTestGuest::Panel(MCMainPanel::Main).Refresh();
    Settle();
    MCSaves& saves = MCSaves::Game();
    REQUIRE(saves.Latest().has_value());
    CHECK_EQ(saves.Latest()->get().Name, std::string(GoodSave));
    CHECK_EQ(MCTestGuest::Panel(MCMainPanel::Main).ContinueLine(), "Original campaign · Operation 1, Mission 1");

    for (const std::string& name : damaged)
    {
        MCTest::Scope entry(name);
        const MCOptionalRef<const MCSaves::MCSave> save = saves.Find(name);
        REQUIRE(save.has_value());
        CHECK(!save->get().Read);
    }

    // CAMPAIGNS: the original's CONTINUE the good save; the expansion not started.
    const MCMainMenuModel::MCCampaignList campaigns = MCMainMenuModel::Campaigns();
    REQUIRE_EQ(campaigns.Campaigns.size(), size_t{2});
    CHECK_EQ(campaigns.Campaigns[0].Name, "MechCommander");
    CHECK_EQ(campaigns.Campaigns[0].Played, "Operation 1, Mission 1");
    CHECK_EQ(campaigns.Campaigns[0].Latest, std::string(GoodSave));
    CHECK_EQ(campaigns.Campaigns[1].Name, "Desperate Measures");
    CHECK_EQ(campaigns.Campaigns[1].Played, std::string(MCMainMenuModel::NotStarted));
    CHECK(campaigns.Campaigns[1].Latest.empty());

    // LOAD GAME: every save, the damaged ones by name alone; LOAD on one says it couldn't be loaded.
    REQUIRE(MCScreenFlow::Open(MCMenuScreens::Load()));
    Settle();
    REQUIRE(MCSavesMenu::Screen().has_value());
    MCSavesScreen& loadGame = MCSavesMenu::Screen()->get();
    REQUIRE_EQ(loadGame.Saves().size(), damaged.size() + 1);

    for (size_t row = 0; row < loadGame.Saves().size(); row++)
    {
        MCTest::Scope entry(loadGame.Saves()[row]);
        // A named save is listed by its name too, with its campaign, as every save the game can read.
        const bool good = loadGame.Saves()[row] == GoodSave;
        CHECK_EQ(loadGame.Rows()[row].Mission, loadGame.Saves()[row]);
        CHECK_EQ(loadGame.Rows()[row].Campaign, std::string(good ? "Original" : ""));
    }

    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    Settle();
    LoadFromScreen("Damaged, the campaign's end");
    REQUIRE(loadGame.Dialog());
    CHECK(loadGame.Dialog()->Shown());
    CHECK_EQ(loadGame.Dialog()->Saying().Question, std::string(MCSavesMenu::RefusedText));
    MCScreenInput::RealKey(SDL_SCANCODE_RETURN);
    Settle();
    MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    Settle();

    // The good one plays.
    LoadFromScreen(GoodSave);
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(logistics->CurrentMission, goodMission);
    logistics->SetUpMainScreen();
    Settle();
}

namespace
{
    /// <summary>
    /// A new campaign saved as <paramref name="name"/> with spare mechs making <paramref name="units"/> units (as a
    /// player with MoreUnits buys, or a mission's salvage brings), the inventory sold off since, then loaded from the
    /// load screen as a player does: its briefing comes up.
    /// </summary>
    void LoadCampaignOwning(std::string_view name, int32_t units)
    {
        NewCampaign();
        Settle();
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        MCTestGame::OwnUnits(units);
        REQUIRE_EQ(NumUnits(), units);
        REQUIRE_EQ(logistics->SaveCampaign(name), 0);
        logistics->MechList->Clear();
        LoadFromScreen(name);
        REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    }

    /// <summary>
    /// BRIEFING's BEGIN MISSION, refused with <paramref name="units"/> owned over the limit of <paramref name="most"/>: no
    /// mission, and the message saying how many units to sell first.
    /// </summary>
    void BeginRefused(MCCampaignScreen& screen, int32_t units, int32_t most)
    {
        REQUIRE(MCRemadeTest::Press(screen, "begin"));
        Settle();
        CHECK(Scenario() == nullptr);
        MCRemadeTest::CloseDialog(MCFormatPrintf(LoadGameString(0x373, 0xfe), units, most, units - most));
    }

    /// <summary>Spare mechs sold off (the inventory's first) until the player owns <paramref name="units"/>.</summary>
    void SellDownTo(int32_t units)
    {
        while (NumUnits() > units)
        {
            REQUIRE_EQ(GlobalLog()->MechList->RemoveMech(0), 0);
        }
    }

    /// <summary>Save <paramref name="name"/>'s files deleted.</summary>
    void RemoveSave(std::string_view name)
    {
        MCFileSystem::RemoveFile(GamePath(SavePath, name, ".sav"));
        MCFileSystem::RemoveFile(GamePath(SavePath, name, ".pur"));
    }
}

/// <summary>
/// Port-only (MoreUnits): with MoreUnits a save holding more than the original's 50 units loads whole, the shop has
/// room for more, and BRIEFING's BEGIN MISSION starts the mission; past 200 (a mission's salvage can take it there) BEGIN
/// MISSION asks to sell down to 200 first.
/// </summary>
TEST_CASE_ISOLATED("game: with MoreUnits a save holding more than 50 units is bought into and launched")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Save = "p3moreunits";
    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    GMoreUnits = 1;
    LoadCampaignOwning(Save, 201);
    RemoveSave(Save);
    CHECK_EQ(NumUnits(), 201);
    MCCampaignScreen& screen = ShowDeploy();
    DeployFirstReady(screen);
    BeginRefused(screen, 201, 200);

    // Sold down to 60: room in the shop for 140 more, and the mission starts.
    SellDownTo(60);
    CHECK_EQ(MaxPurchase(-1), 140);
    CHECK(!CheckMaxUnits());
    CHECK(BeginMission(screen));
}

/// <summary>
/// A save holding more units than the original's 50 (60: one made with MoreUnits, loaded without it or by an older
/// build) loads whole, as the original's did a save taken past its limit by salvage: the shop sells nothing more, and
/// BRIEFING's BEGIN MISSION asks to sell down to 50 first, then starts the mission.
/// </summary>
TEST_CASE_ISOLATED("game: without MoreUnits a save holding more than 50 units launches once sold down to 50")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    constexpr std::string_view Save = "p3overlimit";
    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    REQUIRE_EQ(GMoreUnits, 0);
    LoadCampaignOwning(Save, 60);
    RemoveSave(Save);
    CHECK_EQ(NumUnits(), 60);
    CHECK(CheckMaxUnits());
    MCRemadeTest::CloseDialog(LoadGameString(0x374, 0xfe));
    MCCampaignScreen& screen = ShowDeploy();
    DeployFirstReady(screen);
    BeginRefused(screen, 60, 50);
    SellDownTo(50);
    CHECK(BeginMission(screen));
}

TEST_CASE_ISOLATED("game: the mission's start file puts the deployed mech and its pilot at the drop zone")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    NewCampaign();
    Settle();
    std::shared_ptr<MCLogistics> logistics = GlobalLog();
    std::shared_ptr<MCLogMech> mech;
    REQUIRE_EQ(logistics->ForceMechList->GetMechInfo(0, mech), 0);
    REQUIRE(mech->PilotIndex >= 0);
    std::shared_ptr<MCLogWarrior> pilot;
    REQUIRE_EQ(logistics->AssignedWarriorList->GetWarriorInfo(mech->PilotIndex, pilot), 0);
    REQUIRE(logistics->LocalDropSlot[0]);

    // The force's first mech in the first lance's first slot.
    logistics->DeploySlots[0][0].Unit = 0;
    mech->Deployed = true;
    const std::string scenario = Mission()->Scenarios[static_cast<size_t>(Mission()->CurrentScenario)];
    REQUIRE_EQ(logistics->PrepareScenario(scenario, "p3start"), 0);

    MCFitIniFile start;
    REQUIRE_EQ(start.Open(GamePath(SaveTempPath, "p3start", ".fit")), 0);
    REQUIRE_EQ(start.SeekBlock("Parts"), 0);
    const auto numParts = start.Read<uint32_t>("NumParts");
    REQUIRE(numParts.has_value());
    REQUIRE_EQ(start.SeekBlock("Warriors"), 0);
    const auto numWarriors = start.Read<uint32_t>("NumWarriors");
    REQUIRE(numWarriors.has_value());

    // The mech is the last part: player controlled, a mech, from the profile written for the first deployed unit
    // (mech0000; its pilot's is warr0000), at the zone plus the slot's offset.
    const uint32_t part = *numParts;
    REQUIRE_EQ(start.SeekBlock(std::format("Part{}", part)), 0);
    CHECK_EQ(start.Read<uint32_t>("ControlType").value_or(0), 2u);
    CHECK_EQ(start.Read<uint32_t>("ControlDataType").value_or(0), 1u);
    CHECK_EQ(start.Read<uint32_t>("ObjectNumber").value_or(0), mech->Chassis);
    CHECK_EQ(start.Read<std::string>("ObjectProfile").value_or(""), std::string("mech0000"));
    CHECK_EQ(start.Read<float>("PositionX").value_or(0.0f),
             logistics->DeploySlotPlacements[0][0].OffsetX + logistics->DropZonePositions[0].X);
    CHECK_EQ(start.Read<float>("PositionY").value_or(0.0f),
             logistics->DeploySlotPlacements[0][0].OffsetY + logistics->DropZonePositions[0].Y);
    CHECK_EQ(start.Read<int32_t>("Active").value_or(0), 1);
    CHECK_EQ(mech->PartNumber, static_cast<int32_t>(part));

    // Its pilot is the last warrior, with the profile written for it and the pilot's brain.
    CHECK_EQ(start.Read<uint32_t>("Pilot").value_or(0), *numWarriors);
    REQUIRE_EQ(start.SeekBlock(std::format("Warrior{}", *numWarriors)), 0);
    CHECK_EQ(start.Read<std::string>("Profile").value_or(""), std::string("warr0000"));
    CHECK_EQ(start.Read<std::string>("Brain").value_or(""), pilot->Brain);

    // The player's commander has one group: that mech.
    REQUIRE_EQ(start.SeekBlock("Commander0Group:0"), 0);
    const auto mates = start.ReadArray<int32_t>("Mates");
    REQUIRE(mates.has_value());
    REQUIRE_EQ(mates->size(), 12u);
    CHECK_EQ((*mates)[0], static_cast<int32_t>(part));
    CHECK_EQ((*mates)[1], 0);
    CHECK_EQ(start.SeekBlock("Commander0Group:1"), BLOCK_NOT_FOUND);
}

/// <summary>
/// OB-275: a won mission's gifted pilot whom the player has already (on the roster, or given by an earlier gift of the
/// same mission) stays out of its results, and the gifted mech comes back without a pilot. The results match their
/// pilots to the roster by callsign, so the original's second copy overwrote the player's own, and the next briefing's
/// load found a mech whose pilot slot pointed past the list (Prometheus's 64th mission, BURNOUT given again).
/// </summary>
TEST_CASE("logistics: a mission's gifted pilot the player has already isn't given again (OB-275)")
{
    const std::vector<std::string> roster = {"HAWK", "BURNOUT", "ROOSTER"};
    // BURNOUT is the player's; LANCER is new, then given again; ISIS is new.
    const std::vector<std::string> gifts = {"BURNOUT", "LANCER", "LANCER", "ISIS"};
    const std::vector<bool> withRoster = {true, false, true, false};
    const std::vector<bool> withoutRoster = {false, false, true, false};
    CHECK_EQ(MCMissionLogisticsBridge::GiftsHadAlready(roster, gifts), withRoster);
    CHECK(MCMissionLogisticsBridge::GiftsHadAlready(roster, {}).empty());
    CHECK_EQ(MCMissionLogisticsBridge::GiftsHadAlready({}, gifts), withoutRoster);
}

/// <summary>
/// OB-273: a mission's results save takes the campaign's name for the mission, which the next mission's load reads,
/// not its script's: X-Ray Remastered's PARedux runs the expansion's MCXS0404, and its results went where the campaign
/// never looked. Outside the campaign's list (none playing), the script's name, as the original's.
/// </summary>
TEST_CASE("mission: a mission's results save is named as its campaign names the mission (OB-273)")
{
    const std::vector<std::string> scenarios = {"MCXS0403", "PARedux", "471b94a0_547e_11d5_bd33_00a0cc360eca"};
    CHECK_EQ(MCMission::ResultsName(scenarios, 1, "MCXS0404"), "PARedux");
    CHECK_EQ(MCMission::ResultsName(scenarios, 0, "MCXS0403"), "MCXS0403");
    CHECK_EQ(MCMission::ResultsName(scenarios, -1, "MCXS0404"), "MCXS0404");
    CHECK_EQ(MCMission::ResultsName(scenarios, 3, "MCXS0404"), "MCXS0404");
    CHECK_EQ(MCMission::ResultsName({}, 0, "MCXS0404"), "MCXS0404");
}

namespace
{
    /// <summary>The tools' frame, the original's 15 a second.</summary>
    constexpr float ToolFrameSeconds = 1.0f / 15.0f;
    /// <summary>The tools' frames a second.</summary>
    constexpr int32_t ToolFramesPerSecond = 15;
    /// <summary>The seconds a tool plays a mission by default: a minute.</summary>
    constexpr int32_t DefaultPlaySeconds = 60;
    /// <summary>The seconds between a tool's lines while a mission plays.</summary>
    constexpr int32_t ProgressSeconds = 10;
    /// <summary>The result a won mission ends with (above 3 a win).</summary>
    constexpr uint32_t WonResult = 4;
    /// <summary>The bytes of a megabyte, for the tools' lines.</summary>
    constexpr double ToolBytesPerMb = 1024.0 * 1024.0;
    /// <summary>The most frames a mission's load (its screen change and start-up) takes before a tool gives up.</summary>
    constexpr int32_t MostFramesToLoad = 3000;
    /// <summary>The most frames the next briefing takes to come up after a won mission's results close.</summary>
    constexpr int32_t MostFramesToBriefing = 600;
    /// <summary>The frames a tool keeps the results screen up for: two seconds drawn.</summary>
    constexpr int32_t ResultsFrames = 30;

    /// <summary>Option <paramref name="name"/> as a whole number, else <paramref name="fallback"/>.</summary>
    int32_t NumberOption(std::string_view name, int32_t fallback)
    {
        const std::optional<std::string_view> given = MCTest::Option(name);
        int32_t number = fallback;

        if (given.has_value())
        {
            REQUIRE(std::from_chars(given->data(), given->data() + given->size(), number).ec == std::errc());
        }

        return number;
    }

    /// <summary>How many of <paramref name="team"/>'s units are in play (not disabled).</summary>
    int32_t UnitsInPlay(const std::shared_ptr<MCTeam>& team)
    {
        if (team == nullptr)
        {
            return 0;
        }

        int32_t count = 0;

        for (const std::shared_ptr<MCMover>& mover : team->GetRoster())
        {
            count += mover != nullptr && mover->IsDisabled() == 0 ? 1 : 0;
        }

        return count;
    }

    /// <summary>The team the player fights: the clan's for an Inner Sphere player, else the Inner Sphere's.</summary>
    std::shared_ptr<MCTeam> EnemyTeam()
    {
        return HomeTeam() == InnerSphereTeam() ? ClanTeam() : InnerSphereTeam();
    }

    /// <summary>
    /// Each of the player's units in play ordered to attack the enemy's unit in play nearest it and pursue it, as a
    /// player sends a lance into a fight.
    /// </summary>
    void OrderAttackNearest()
    {
        const std::shared_ptr<MCTeam> home = HomeTeam();
        const std::shared_ptr<MCTeam> enemy = EnemyTeam();

        if (home == nullptr || enemy == nullptr)
        {
            return;
        }

        std::vector<std::shared_ptr<MCMover>> targets;

        for (const std::shared_ptr<MCMover>& mover : enemy->GetRoster())
        {
            if (mover != nullptr && mover->IsDisabled() == 0)
            {
                targets.push_back(mover);
            }
        }

        for (const std::shared_ptr<MCMover>& mover : home->GetRoster())
        {
            if (mover == nullptr || mover->IsDisabled() != 0 || targets.empty())
            {
                continue;
            }

            const MCVector3D from = mover->GetPosition();
            const auto distance = [&from](const std::shared_ptr<MCMover>& target)
            {
                const MCVector3D at = target->GetPosition();
                return (at.X - from.X) * (at.X - from.X) + (at.Y - from.Y) * (at.Y - from.Y);
            };

            const auto nearest = std::ranges::min_element(targets, {}, distance);
            MCTacticalOrder order;
            order.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 0);
            order.Target = *nearest;
            order.AttackParams.Type = 1;
            order.AttackParams.Method = 0;
            order.AttackParams.Range = -1;
            order.AttackParams.Pursue = -1;
            mover->HandleTacticalOrder(order, 1, 0);
        }
    }

    /// <summary>A stock as the store shows it: a count, "sold out" at none, "unlimited" below none.</summary>
    std::string StockText(int32_t stock)
    {
        return stock < 0 ? std::string("unlimited") : stock == 0 ? std::string("sold out") : std::to_string(stock);
    }

    /// <summary>
    /// A line naming what the briefing's store sells (a fan campaign's store that sells nothing it means to: a forum
    /// report, 4 Dec, of Prometheus's vehicles): how many 'Mechs are on sale of those listed, and each vehicle's stock.
    /// </summary>
    void PrintStore(std::string_view label)
    {
        const MCLogistics& logistics = *GlobalLog();
        int32_t mechsOnSale = 0;

        for (const std::shared_ptr<MCPurMech>& mech : logistics.PurMechList->Mechs)
        {
            mechsOnSale += std::ranges::any_of(mech->Variants, [](const std::unique_ptr<MCPurMechData>& variant)
                                               { return variant != nullptr && variant->NumAvailable != 0; })
                               ? 1
                               : 0;
        }

        std::string vehicles;

        for (const std::shared_ptr<MCPurVehicle>& vehicle : logistics.PurVehicleList->Vehicles)
        {
            vehicles += std::format("{}{} {}", vehicles.empty() ? "" : ", ", vehicle->Data->Name,
                                    StockText(vehicle->Data->NumAvailable));
        }

        std::cout << std::format("  {}: store: {} of {} 'Mechs on sale; {} vehicles: {}\n", label, mechsOnSale,
                                 logistics.PurMechList->Mechs.size(), logistics.PurVehicleList->Vehicles.size(),
                                 vehicles.empty() ? std::string("none") : vehicles);
    }

    /// <summary>
    /// A line counting the player's MechWarriors, alive and not sold back, naming any callsign held twice (OB-275: a
    /// mission's gift of a pilot the player had), and the 'Mechs that joined the 'Mech bay since <paramref name="bay"/>,
    /// which then holds the bay's 'Mechs.
    /// </summary>
    void PrintRoster(std::string_view label, std::vector<std::string>& bay)
    {
        const MCLogistics& logistics = *GlobalLog();
        std::map<std::string, int32_t> callsigns;
        int32_t pilots = 0;

        auto countList = [&callsigns, &pilots](const MCLogWarriorList& list)
        {
            for (const std::shared_ptr<MCLogWarrior>& warrior : list.Warriors)
            {
                if (!warrior->Sold && 0.0f < warrior->Health)
                {
                    ++callsigns[warrior->Callsign];
                    ++pilots;
                }
            }
        };

        countList(*logistics.WarriorList);
        countList(*logistics.AssignedWarriorList);
        std::string twice;

        for (const auto& [callsign, count] : callsigns)
        {
            if (1 < count)
            {
                twice += std::format("{}{} x{}", twice.empty() ? "" : ", ", callsign, count);
            }
        }

        std::vector<std::string> now;

        for (const std::shared_ptr<MCLogMech>& mech : logistics.MechList->Mechs)
        {
            now.push_back(mech->MechName);
        }

        std::ranges::sort(now);
        std::vector<std::string> joined;
        std::ranges::set_difference(now, bay, std::back_inserter(joined));
        std::string joinedText;

        for (const std::string& name : joined)
        {
            joinedText += std::format("{}{}", joinedText.empty() ? "" : ", ", name);
        }

        std::cout << std::format("  {}: roster: {} MechWarriors, {}; 'Mech bay: {}, joined: {}\n", label, pilots,
                                 twice.empty() ? std::string("none twice") : "twice: " + twice, now.size(),
                                 joinedText.empty() ? std::string("none") : joinedText);
        bay = std::move(now);
    }

    /// <summary>A line naming the scenario playing, its objectives and both sides' units in play.</summary>
    void PrintScenario(std::string_view label)
    {
        const MCObjectiveList& objectives = Scenario()->Objectives;
        std::cout << std::format("  {}: {} objectives, the player's {} units and the enemy's {} in play\n", label,
                                 objectives.Count(), UnitsInPlay(HomeTeam()), UnitsInPlay(EnemyTeam()));

        for (int32_t at = 0; at < objectives.Count(); ++at)
        {
            std::cout << std::format("    objective {}: \"{}\" (type {})\n", at + 1, objectives[at].Name,
                                     objectives.Type(at));
        }
    }

    /// <summary>
    /// The scenario playing played for <paramref name="seconds"/> of game time, the player's units sent at the nearest
    /// enemy every ten seconds, a line each time; it may end itself first (its script's win or loss).
    /// </summary>
    /// <returns>Whether it was still playing at the end.</returns>
    bool PlayFor(int32_t seconds, std::string_view label)
    {
        for (int32_t frame = 0; frame < seconds * ToolFramesPerSecond; ++frame)
        {
            if (Scenario() == nullptr || Mission()->State != MCMissionState::Scenario)
            {
                std::cout << std::format("  {}: the mission ended itself after {} s, {}\n", label,
                                         frame / ToolFramesPerSecond, ScenarioResult >= WonResult ? "won" : "lost");
                return false;
            }

            if (frame % (ProgressSeconds * ToolFramesPerSecond) == 0)
            {
                OrderAttackNearest();
            }

            MCTestGame::RunFrame(ToolFrameSeconds);

            if ((frame + 1) % (ProgressSeconds * ToolFramesPerSecond) == 0 && Scenario() != nullptr)
            {
                std::cout << std::format("  {}: {} s, the player's {} units and the enemy's {} in play\n", label,
                                         (frame + 1) / ToolFramesPerSecond, UnitsInPlay(HomeTeam()),
                                         UnitsInPlay(EnemyTeam()));
            }
        }

        return true;
    }

    /// <summary>The mission playing (or just ended by its script) ended as won, and frames until its results are up.</summary>
    /// <returns>Whether the results came up.</returns>
    bool WinToResults()
    {
        if (Mission()->State == MCMissionState::Scenario)
        {
            ScenarioResult = WonResult;
            Mission()->EndScenarioRequested = -1;
        }

        for (int32_t frame = 0; frame < MostFramesToResults && Mission()->State != MCMissionState::Results; frame++)
        {
            MCTestGame::RunFrame(ToolFrameSeconds);
        }

        if (Mission()->State != MCMissionState::Results)
        {
            return false;
        }

        for (int32_t frame = 0; frame < ResultsFrames; frame++)
        {
            MCTestGame::RunFrame(ToolFrameSeconds);
        }

        return true;
    }

    /// <summary>
    /// The HD pack <c>--campaign-hd &lt;pack&gt;</c> names, on for the boot as a player's is, when given; else the game's
    /// own art.
    /// </summary>
    void BootWithHdOption()
    {
        const std::optional<std::string_view> pack = MCTest::Option("campaign-hd");

        if (!pack.has_value())
        {
            return;
        }

        MCTestGame::BootOptions.Started = [folder = MCFileSystem::FromUtf8(*pack)]
        {
            GHdArt = 1;
            MCHdArt::ReaderSettings settings = MCHdArt::GetReaderSettings();
            settings.Hold = true;
            MCHdArt::SetReaderSettings(settings);
            MCHdArt::SetPackFolder(folder);
        };
    }

    /// <summary>The save holding the walk's campaign as NEW CAMPAIGN starts it: its starting force.</summary>
    constexpr std::string_view WalkStartSave = "campaign-walk-start";

    /// <summary>
    /// CAMPAIGNS opened from the main menu, package <paramref name="package"/>'s campaign in <paramref name="campaign"/>'s
    /// slot picked and its NEW CAMPAIGN pressed, as a player starts one (SPEC-campaigns.md: the data changed in place).
    /// </summary>
    void NewFromCampaigns(std::string_view package, MCSaves::MCCampaign campaign)
    {
        MCCampaignsMenu::Open();
        Settle();
        const MCOptionalRef<MCCampaignsScreen> screen = MCCampaignsMenu::Screen();
        REQUIRE(screen.has_value());
        const std::vector<MCMainMenuModel::MCCampaignEntry>& campaigns = screen->get().Campaigns();
        const auto found = std::ranges::find_if(campaigns, [&](const MCMainMenuModel::MCCampaignEntry& entry)
                                                { return entry.Package == package && entry.Campaign == campaign; });
        REQUIRE(found != campaigns.end());
        screen->get().Pick(static_cast<int>(found - campaigns.begin()));
        std::cout << std::format("  CAMPAIGNS: {} picked ({})\n", found->Name, found->Line());
        screen->get().PressNew();
        Settle();
    }

    /// <summary>
    /// LOAD GAME opened as the main menu opens it (ALL: every campaign's saves), the first save named
    /// <paramref name="name"/> picked and LOAD pressed, as a player loads one: a save of another campaign's changes the
    /// data to it first (SPEC-campaigns.md).
    /// </summary>
    void LoadFromAll(std::string_view name)
    {
        MCSavesMenu::OpenLoad(std::nullopt);
        Settle();
        const MCOptionalRef<MCSavesScreen> screen = MCSavesMenu::Screen();
        REQUIRE(screen.has_value());
        REQUIRE(!screen->get().Campaign().has_value());
        const std::vector<std::string>& names = screen->get().Saves();
        const auto found = std::ranges::find(names, name);
        REQUIRE(found != names.end());
        screen->get().Pick(static_cast<int>(found - names.begin()));
        std::cout << std::format("  LOAD GAME (all {} saves): {} picked, of {}\n", names.size(), name,
                                 screen->get().PickedPackage().value_or("the release's own data"));
        screen->get().PressMain();
        Settle();
    }

    /// <summary>The data's name: the package in play's id, or the release's own.</summary>
    std::string DataInPlay()
    {
        return MCFanCampaign::InPlayId().value_or("the release's own");
    }

    /// <summary>
    /// The campaign at mission <paramref name="mission"/> with its starting force (<see cref="WalkStartSave"/>): saved
    /// there and loaded back (MCSaves' LoadSavedGameAhead and ShowSavedGame, at once), on its briefing.
    /// </summary>
    void JumpWithStartingForce(int32_t mission)
    {
        constexpr std::string_view JumpSave = "campaign-walk";
        REQUIRE(GlobalLog() != nullptr);
        LastLogisticsMissionState = 0;
        REQUIRE_EQ(GlobalLog()->LoadCampaign(WalkStartSave, ".sav", false, true), 0);
        GlobalLog()->CurrentMission = mission;
        REQUIRE_EQ(GlobalLog()->SaveCampaign(JumpSave), 0);
        LastLogisticsMissionState = 0;
        REQUIRE_EQ(GlobalLog()->LoadCampaign(JumpSave, ".sav", false, true), 0);
        GlobalLog()->SetUpBriefingScreen();
        Settle();
        REQUIRE_EQ(GlobalLog()->CurrentMission, mission);
    }
}

/// <summary>
/// Tool (Redux HD's fan campaigns' text pass, tools/fan-maps/campaign_files.py): <c>--briefing-parts &lt;list&gt;</c> reads
/// each briefing file the list names (a path a line) as the remade BRIEFING does (MCBriefingText::Read) and prints a line
/// each: its objectives and their time limits, the mission's time limit, the fire support, how many orders' paragraphs
/// and its warnings. A corrected briefing's line is compared with its original's: the words may change, the parts not.
/// </summary>
TEST_CASE("tool: --briefing-parts prints the parts the remade BRIEFING reads from each briefing file listed")
{
    const std::optional<std::string_view> list = MCTest::Option("briefing-parts");

    if (!list.has_value())
    {
        return;
    }

    std::ifstream paths{std::filesystem::path(*list)};
    REQUIRE(paths.good());

    for (std::string path; std::getline(paths, path);)
    {
        if (path.empty())
        {
            continue;
        }

        std::ifstream file{std::filesystem::path(path), std::ios::binary};
        REQUIRE(file.good());
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const MCBriefingText::MCRead read = MCBriefingText::Read(text);
        std::string limits;

        for (const MCBriefingText::MCObjective& objective : read.Objectives)
        {
            limits += std::format("[{}]", objective.TimeLimit);
        }

        const MCBriefingText::MCFireSupport support = read.FireSupport.value_or(MCBriefingText::MCFireSupport{});
        std::cout << std::format(
            "parts\t{}\tobjectives {} {}\ttime [{}]\tsupport {} {} {} {} {}\torders {}\twarnings [{}] {}\n", path,
            read.Objectives.size(), limits, read.TimeLimit, read.FireSupport.has_value(), support.SmallArtillery,
            support.LargeArtillery, support.SensorProbes, support.CameraDrones, read.Orders.size(), read.WarningsHead,
            read.Warnings.size());
    }
}

/// <summary>
/// Tool (Redux HD's fan campaigns' checks, tools/fan-maps/campaign_lint.py): <c>--briefing-json &lt;list&gt;</c> prints a
/// JSON line for each briefing file the list names (a path a line): what the remade BRIEFING shows of it (its title and
/// operation by the menus' names, each objective as the menus word it, the parts MCBriefingText::Read finds) and the
/// lines they're read from, the file's Latin-1 as UTF-8.
/// </summary>
TEST_CASE("tool: --briefing-json prints what the remade BRIEFING shows of each briefing file listed")
{
    const std::optional<std::string_view> list = MCTest::Option("briefing-json");

    if (!list.has_value())
    {
        return;
    }

    const auto utf8 = [](std::string_view latin1)
    {
        std::string out;

        for (const char c : latin1)
        {
            const auto byte = static_cast<unsigned char>(c);

            if (byte < 0x80)
            {
                out += c;
            }
            else
            {
                out += static_cast<char>(0xc0 | (byte >> 6));
                out += static_cast<char>(0x80 | (byte & 0x3f));
            }
        }

        return out;
    };

    const auto utf8All = [&utf8](const std::vector<std::string>& texts)
    {
        nlohmann::json all = nlohmann::json::array();

        for (const std::string& text : texts)
        {
            all.push_back(utf8(text));
        }

        return all;
    };

    std::ifstream paths{std::filesystem::path(*list)};
    REQUIRE(paths.good());

    for (std::string path; std::getline(paths, path);)
    {
        if (path.empty())
        {
            continue;
        }

        std::ifstream file{std::filesystem::path(path), std::ios::binary};
        REQUIRE(file.good());
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        const std::string name = std::filesystem::path(path).filename().string();
        const MCBriefingText::MCRead read = MCBriefingText::Read(text);
        const MCMissionNames::MCWritten written = MCMissionNames::FromBriefing(text);
        nlohmann::json out;
        out["path"] = utf8(path);
        out["title"] = utf8(MCMissionNames::Title(name, text, ""));
        out["operation"] = utf8(MCMissionNames::Operation(written.Operation));
        out["written"] = {{"operation", utf8(written.Operation)}, {"mission", utf8(written.Mission)}};
        out["objectives"] = nlohmann::json::array();

        for (size_t i = 0; i < read.Objectives.size(); ++i)
        {
            const MCBriefingText::MCObjective& objective = read.Objectives[i];
            out["objectives"].push_back(
                {{"text", utf8(objective.Text)},
                 {"shown", utf8(MCMissionNames::Objective(name, static_cast<int32_t>(i + 1), objective.Text))},
                 {"time", objective.TimeLimit}});
        }

        out["time"] = read.TimeLimit;
        out["support"] = nullptr;

        if (read.FireSupport.has_value())
        {
            out["support"] = {{"small", read.FireSupport->SmallArtillery},
                              {"large", read.FireSupport->LargeArtillery},
                              {"probes", read.FireSupport->SensorProbes},
                              {"drones", read.FireSupport->CameraDrones}};
        }

        out["orders"] = utf8All(read.Orders);
        out["warnings_head"] = utf8(read.WarningsHead);
        out["warnings"] = utf8All(read.Warnings);
        out["lines"] = nlohmann::json::array();

        for (const MCBriefingText::MCLine& line : MCBriefingText::Lines(text))
        {
            out["lines"].push_back({{"text", utf8(line.Text)}, {"centred", line.Centred}, {"tabbed", line.Tabbed}});
        }

        std::cout << "json\t" << out.dump() << '\n';
    }
}

namespace
{
    /// <summary>
    /// With <c>--campaign-first-uses &lt;file&gt;</c>, the first uses the game's thread made in mission
    /// <paramref name="mission"/>'s play (lib/MCFirstUse.h; a wait on HD art's readers is a read late) appended to the
    /// file, a line each: the data in play, the mission, the frame, the kind, its milliseconds, its bytes and what;
    /// their count by kind to the output. Without it, none taken.
    /// </summary>
    void ReportFirstUses(std::string_view label, std::string_view mission)
    {
        const std::optional<std::string_view> out = MCTest::Option("campaign-first-uses");

        if (!out.has_value())
        {
            return;
        }

        const std::vector<MCFirstUse> uses = MCFirstUses::Take();
        std::ofstream file(MCFileSystem::FromUtf8(*out), std::ios::app);
        REQUIRE(file.good());
        std::map<std::string_view, size_t> kinds;
        double ms = 0.0;

        for (const MCFirstUse& use : uses)
        {
            file << std::format("{}\t{}\t{}\t{}\t{:.3f}\t{}\t{}\n", DataInPlay(), mission, use.Frame,
                                MCFirstUses::KindName(use.Kind), use.Ms, use.Bytes, use.What);
            ++kinds[MCFirstUses::KindName(use.Kind)];
            ms += use.Ms;
        }

        std::string counts;

        for (const auto& [kind, count] : kinds)
        {
            counts += std::format(", {} {}", count, kind);
        }

        std::cout << std::format("  {}: {} first uses in play ({:.1f} ms){}, {} past the list\n", label, uses.size(),
                                 ms, counts, MCFirstUses::Dropped());
    }
}

/// <summary>
/// Tool (Redux HD's fan campaigns, SPEC-campaigns.md): <c>--campaign-walk original|expansion</c> starts that slot's NEW
/// CAMPAIGN from the main menu and plays its missions in turn, as a player does: each briefing's READY AREA units into
/// the drop, BEGIN MISSION, <c>--campaign-seconds</c> of play (a minute by default), the mission ended won, its results
/// closed, the next briefing; to the campaign's end. A line a mission, for the campaign's whole way through logistics,
/// its start file and each mission's force, roster and store. With <c>--campaign-hd &lt;pack&gt;</c>, HD art on. With
/// <c>--campaign-from &lt;n&gt;</c> it starts at mission n with the campaign's starting force (saved at mission n and
/// loaded back, as LOAD GAME loads a save), and with <c>--campaign-to &lt;n&gt;</c> it stops after mission n: one
/// mission alone, or the rest of a walk a mission stopped; with <c>--campaign-save &lt;name&gt;</c> too, the next
/// mission's briefing is saved as SAVE GAME saves it. With <c>--campaign &lt;id&gt;</c> or <c>--campaign-pick
/// &lt;id&gt;</c>, a fan campaign's package plays (main/MCFanCampaign.h), its campaign picked from CAMPAIGNS. A
/// briefing whose force is all lost (the walk's minute of attacks against a mission's whole garrison) gets the
/// campaign's starting force back the same way, and says so. With <c>--shots &lt;folder&gt;</c>, each briefing's
/// picture is saved there. With <c>--campaign-first-uses &lt;file&gt;</c>, each mission's first uses in play
/// (SPEC-first-use.md's guard) are appended there and counted, a mission's first play (SPEC-campaigns.md's "Its
/// read-ahead lists": its package's lists, a fresh user folder) showing whether any read is late. With
/// <c>--campaign-briefing-hold yes</c>, each briefing waits for the hold before BEGIN MISSION, as a player reading it
/// does. Each load's time from BEGIN MISSION to play is printed.
/// </summary>
TEST_CASE_ISOLATED("tool: --campaign-walk plays a campaign's missions in turn from its briefings, each ended won")
{
    const std::optional<std::string_view> slot = MCTest::Option("campaign-walk");

    if (!slot.has_value() || !MCTestGame::Available())
    {
        return;
    }

    REQUIRE((*slot == "original" || *slot == "expansion"));
    const int32_t seconds = NumberOption("campaign-seconds", DefaultPlaySeconds);
    BootWithHdOption();
    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    const MCSaves::MCCampaign campaign =
        *slot == "original" ? MCSaves::MCCampaign::Original : MCSaves::MCCampaign::Expansion;

    // With --campaign-pick <id>, the game starts in its own data and package <id>'s campaign is picked from CAMPAIGNS:
    // its NEW CAMPAIGN changes the data in place. With --campaign <id> the same: the boot's package, held by no
    // campaign, is changed back to the game's own as the main menu shows (MCMainMenuScreen's OnShow), so it's picked as
    // a player starts it.
    const std::optional<std::string_view> pick =
        MCTest::Option("campaign-pick").has_value() ? MCTest::Option("campaign-pick") : MCTest::Option("campaign");

    if (pick.has_value())
    {
        REQUIRE(!MCFanCampaign::InPlay().has_value());
        NewFromCampaigns(*pick, campaign);
        REQUIRE(MCFanCampaign::InPlayId() == std::string(*pick));
        std::cout << std::format("  the data changed in place to {}'s\n", *pick);
    }
    else
    {
        MCMainMenuModel::NewCampaign(campaign);
    }

    Settle();
    const int32_t from = NumberOption("campaign-from", 0);
    const int32_t to = NumberOption("campaign-to", std::numeric_limits<int32_t>::max());
    const std::optional<std::string_view> saveAs = MCTest::Option("campaign-save");
    REQUIRE(GlobalLog() != nullptr);
    REQUIRE_EQ(GlobalLog()->SaveCampaign(WalkStartSave), 0);

    if (from > 0)
    {
        JumpWithStartingForce(from);
    }

    std::vector<std::string> bay;

    for (;;)
    {
        REQUIRE(GlobalLog() != nullptr);
        REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
        const int32_t index = GlobalLog()->CurrentMission;
        const std::string mission = Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario));
        const std::string label = std::format("mission {} ({})", index, mission);

        // With --shots, each briefing's picture as it first shows (the cleanup's review of what the remade BRIEFING
        // reads from each fan briefing).
        if (MCTest::Option("shots").has_value())
        {
            Settle();
            SaveWindowShot(std::format("walk {} {:02} {}", *slot, index, mission));
        }

        PrintStore(label);
        PrintRoster(label, bay);
        size_t deployed = MCRemadeTest::CrewAndDeploy(label);

        if (deployed == 0)
        {
            std::cout << std::format("  {}: no units left to deploy, the campaign's starting force given back\n",
                                     label);
            JumpWithStartingForce(index);
            deployed = MCRemadeTest::CrewAndDeploy(label);
        }

        std::cout << std::format("  {}: briefing up, {} units deployed, {} tons of {}\n", label, deployed,
                                 CurDeployTonnage, MaxDeployTonnage);
        REQUIRE(deployed > 0);

        // With --campaign-briefing-hold yes, BEGIN MISSION waits as a player reading the briefing does: until the hold has
        // read every archive the mission's lists and its lance handed it (SPEC-memory.md's "From the briefing"), then a
        // second of the briefing's frames for the GPU's fill beside it.
        if (MCTest::Option("campaign-briefing-hold").has_value())
        {
            const auto holding = std::chrono::steady_clock::now();
            MCHdArt::WaitForHold();
            const std::chrono::duration<double> read = std::chrono::steady_clock::now() - holding;

            for (int32_t frame = 0; frame < ToolFramesPerSecond; frame++)
            {
                MCTestGame::RunFrame(ToolFrameSeconds);
            }

            std::cout << std::format("  {}: the hold read in {:.2f} s, {:.0f} MB held\n", label, read.count(),
                                     static_cast<double>(MCHdArt::HeldBytes()) / ToolBytesPerMb);
        }

        const auto launched = std::chrono::steady_clock::now();
        REQUIRE(MCRemadeTest::Press(ShowDeploy(), "begin"));

        for (int32_t frame = 0;
             frame < MostFramesToLoad &&
             !(Scenario() != nullptr && Mission()->State == MCMissionState::Scenario && !Scenario()->StartingUp);
             frame++)
        {
            MCTestGame::RunFrame(ToolFrameSeconds);
        }

        REQUIRE(Scenario() != nullptr);
        REQUIRE(Mission()->State == MCMissionState::Scenario);
        const std::chrono::duration<double> load = std::chrono::steady_clock::now() - launched;
        std::cout << std::format("  {}: loaded in {:.2f} s\n", label, load.count());
        PrintScenario(label);
        const bool last = Mission()->CurrentScenario >= static_cast<int32_t>(Mission()->LastScenario);
        const bool played = PlayFor(seconds, label);
        ReportFirstUses(label, mission);
        REQUIRE(WinToResults());
        std::cout << std::format("  {}: {}, won\n", label,
                                 played ? std::format("played {} s", seconds) : std::string("ended by its script"));
        // Won, whatever its script said, so the campaign moves on to the next mission.
        ScenarioResult = WonResult;
        Mission()->CloseResultsScreen();

        if (index >= to && !saveAs.has_value())
        {
            Settle();
            std::cout << std::format("  the walk stopped after mission {}, as asked\n", index);
            break;
        }

        if (last)
        {
            Settle();
            std::cout << std::format("  the campaign's last mission won (mission state {})\n",
                                     std::to_underlying(Mission()->State));
            break;
        }

        for (int32_t frame = 0;
             frame < MostFramesToBriefing &&
             !(GlobalLog() != nullptr && GlobalLog()->CurrentMission == index + 1 &&
               MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing) && !MCScreenChange::Running());
             frame++)
        {
            MCTestGame::RunFrame(ToolFrameSeconds);
        }

        // With --campaign-save, the next briefing saved as SAVE GAME saves it, for a later start to load.
        if (index >= to)
        {
            Settle();
            REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
            REQUIRE(MCSaves::Game().Write(*saveAs) == MCSaves::MCWritten::Saved);
            std::cout << std::format(
                "  the walk stopped after mission {}, as asked; mission {}'s briefing ({}) saved as "
                "{} in {}\n",
                index, GlobalLog()->CurrentMission,
                Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario)), *saveAs,
                MCFileSystem::ToUtf8(MCFileSystem::Resolve(GamePath(SavePath, *saveAs, ".sav"))));
            break;
        }
    }
}

namespace
{
    /// <summary>The 'Mech and MechWarrior a solo mission's force gets when it has none to deploy (Gold's own files).</summary>
    constexpr std::string_view SoloStandInMech = "PM206100";
    constexpr std::string_view SoloStandInPilot = "PMW00074";
    /// <summary>The most frames a change of screen (and one queued behind it) takes before a tool goes on.</summary>
    constexpr int32_t MostChangeFrames = 600;

    /// <summary>Frames until the change of screen running (and one queued behind it) is done.</summary>
    void RunWhileChanging()
    {
        for (int32_t pass = 0; pass < 2; pass++)
        {
            for (int32_t frame = 0; frame < MostChangeFrames && MCScreenChange::Running(); frame++)
            {
                MCTestGame::RunFrame(ToolFrameSeconds);
            }

            MCTestGame::RunFrame(ToolFrameSeconds);
        }
    }
}

/// <summary>
/// Tool (Redux HD's fan campaigns' solo missions, tools/fan-maps/solo_test.py): <c>--solo-walk &lt;name&gt;</c> plays the
/// single mission whose .sol is <c>&lt;name&gt;</c> as a player starts it: SOLO MISSIONS, its row picked, PLAY, its
/// briefing's READY AREA units into the drop (spare 'Mechs crewed in the 'MECH BAY first when none is ready; a force with
/// none at all gets one of Gold's 'Mechs and MechWarriors, and the line says so), BEGIN MISSION,
/// <c>--campaign-seconds</c> of play (a minute by default), the mission ended won and its results closed. With
/// <c>--campaign &lt;id&gt;</c>, from a fan campaign's package (main/MCFanCampaign.h); with <c>--campaign-hd
/// &lt;pack&gt;</c>, HD art on. One that SOLO MISSIONS refuses prints why and fails.
/// </summary>
TEST_CASE_ISOLATED("tool: --solo-walk plays a solo mission from SOLO MISSIONS' PLAY, its force in the drop, ended won")
{
    const std::optional<std::string_view> name = MCTest::Option("solo-walk");

    if (!name.has_value() || !MCTestGame::Available())
    {
        return;
    }

    const int32_t seconds = NumberOption("campaign-seconds", DefaultPlaySeconds);
    BootWithHdOption();
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    const MCMainMenuModel::MCSoloList solos = MCMainMenuModel::SoloMissions();
    const auto found = std::ranges::find_if(solos.Files, [&name](const std::string& file)
                                            { return MCPort::StrICmp(file, *name) == 0; });
    REQUIRE(found != solos.Files.end());
    const auto row = static_cast<size_t>(found - solos.Files.begin());
    const std::string label = std::format("solo {} ({})", *found, solos.Rows[row].Title);
    std::cout << std::format("  {}: listed {} of {}, \"{}\"\n", label, row + 1, solos.Files.size(),
                             solos.Rows[row].Line);

    if (!solos.Refusals[row].empty())
    {
        std::cout << std::format("  {}: SOLO MISSIONS refuses it: {}\n", label, solos.Refusals[row]);
    }

    REQUIRE(solos.Refusals[row].empty());
    MCTestGuest::ClickOn(MCMainPanel::Main, "solo");
    RunWhileChanging();
    MCTestGuest::Panel(MCMainPanel::Solo).Pick(static_cast<int>(row));
    MCTestGuest::ClickOn(MCMainPanel::Solo, "main");
    RunWhileChanging();
    REQUIRE(GlobalLog() != nullptr);
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    REQUIRE(Solo);
    const std::string mission = Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario));
    std::cout << std::format("  {}: briefing of mission {}, {} RP\n", label, mission, ResourcePoints);
    std::vector<std::string> bay;
    PrintStore(label);
    PrintRoster(label, bay);
    size_t deployed = MCRemadeTest::CrewAndDeploy(label);

    if (deployed == 0)
    {
        const std::shared_ptr<MCLogistics> logistics = GlobalLog();
        REQUIRE(logistics->MechList->AddMech(SoloStandInMech, false, false, true) != nullptr);
        REQUIRE(logistics->WarriorList->AddWarrior(SoloStandInPilot, false) >= 0);
        std::cout << std::format("  {}: no units to deploy, {} and {} given as a player would buy them\n", label,
                                 SoloStandInMech, SoloStandInPilot);
        deployed = MCRemadeTest::CrewAndDeploy(label);
    }

    std::cout << std::format("  {}: {} units deployed, {} tons of {}\n", label, deployed, CurDeployTonnage,
                             MaxDeployTonnage);
    REQUIRE(deployed > 0);
    REQUIRE(MCRemadeTest::Press(ShowDeploy(), "begin"));

    for (int32_t frame = 0;
         frame < MostFramesToLoad &&
         !(Scenario() != nullptr && Mission()->State == MCMissionState::Scenario && !Scenario()->StartingUp);
         frame++)
    {
        MCTestGame::RunFrame(ToolFrameSeconds);
    }

    REQUIRE(Scenario() != nullptr);
    REQUIRE(Mission()->State == MCMissionState::Scenario);
    PrintScenario(label);
    const bool played = PlayFor(seconds, label);
    REQUIRE(WinToResults());
    std::cout << std::format("  {}: {}, won\n", label,
                             played ? std::format("played {} s", seconds) : std::string("ended by its script"));
    ScenarioResult = WonResult;
    Mission()->CloseResultsScreen();
    RunWhileChanging();
    CHECK(MCMainMenuScreens::Shown(MCMainPanel::Solo));
    std::cout << std::format("  {}: back to SOLO MISSIONS: {}\n", label,
                             MCMainMenuScreens::Shown(MCMainPanel::Solo) ? "yes" : "no");
}

/// <summary>
/// Tool (Redux HD's fan campaigns, SPEC-campaigns.md): <c>--campaign-load &lt;save&gt;</c> lists the saves as LOAD GAME's
/// ALL does (every campaign's), then picks that one there and presses LOAD, and prints the briefing it opens on and the
/// data in play: a fan campaign's save, made by the walk's <c>--campaign-save</c> in another run, loaded after a start
/// again, the data changed in place to its campaign's. With <c>--campaign-multiplayer yes</c>, the main menu and
/// MULTIPLAYER opened after: the match data's hash there is the one the game started with.
/// </summary>
TEST_CASE_ISOLATED("tool: --campaign-load lists the saves and loads one as LOAD GAME does, on its briefing")
{
    const std::optional<std::string_view> name = MCTest::Option("campaign-load");

    if (!name.has_value() || !MCTestGame::Available())
    {
        return;
    }

    BootWithHdOption();
    REQUIRE(MCTestGame::StartLogistics());
    Settle();
    const std::string started = DataInPlay();
    const uint64_t startHash = MCSharedDataHash();
    std::cout << std::format("  started in {} data, match data hash {:016x}\n", started, startHash);
    MCSaves& saves = MCSaves::Game();
    saves.Refresh();

    for (const MCSaves::MCSave& save : saves.All())
    {
        std::cout << std::format("  listed: {} ({} of {}, opens on operation {} mission {}, {} RP{})\n", save.Name,
                                 MCSaves::CampaignShortName(save.Campaign),
                                 save.Package.value_or("the release's own data"), save.OpensOperation,
                                 save.OpensMission, save.ResourcePoints, save.Removed ? ", removed" : "");
    }

    LoadFromAll(*name);
    REQUIRE(GlobalLog() != nullptr);
    REQUIRE(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    std::cout << std::format(
        "  {} loaded: mission {}'s briefing ({}), {} RP, {} data in play\n", *name, GlobalLog()->CurrentMission,
        Mission()->Scenarios.at(static_cast<size_t>(Mission()->CurrentScenario)), ResourcePoints, DataInPlay());

    if (MCTest::Option("campaign-multiplayer").has_value())
    {
        REQUIRE(MCScreenFlow::Open(MCMenuScreens::Main()));
        Settle();
        std::cout << std::format("  main menu: {} data in play\n", DataInPlay());
        REQUIRE(MCScreenFlow::Open(MCMenuScreens::Multiplayer()));
        Settle();
        const uint64_t multiplayerHash = MCSharedDataHash();
        std::cout << std::format("  MULTIPLAYER: {} data in play, match data hash {:016x} ({} the start's)\n",
                                 DataInPlay(), multiplayerHash, multiplayerHash == startHash ? "the same as" : "NOT");
        CHECK(!MCFanCampaign::InPlay().has_value());
        CHECK_EQ(multiplayerHash, startHash);
    }
}
