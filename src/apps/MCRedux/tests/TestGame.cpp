#include "stdafx.h"
#include "MCTest.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlFlow.h"
#include "fakes/MCManualClock.h"
#include "camera/MCCamera.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSmackerWindow.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "gui/MCUpdateDisplay.h"
#include "lib/MCFastFileSet.h"
#include "logistics/MCSoloMissions.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMainMenuModel.h"
#include "logistics/MCMenuDialog.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCPurMechList.h"
#include "logistics/MCPurVehicleList.h"
#include "logistics/MCRoomScreen.h"
#include "logistics/MCUnitLimits.h"
#include "ai/MCTacticalOrder.h"
#include "appear/MCAppearanceTypeList.h"
#include "lib/MCPacketFile.h"
#include "main/MCGamePaths.h"
#include "object/MCBattleMech.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCShapeFile.h"
#include "sprite/MCSpriteTree.h"
#include "main/MCFanCampaign.h"
#include "main/MCPrefs.h"
#include "main/MCSystemConfig.h"
#include "main/MCLogMech.h"
#include "main/MCLogMechList.h"
#include "main/MCLogistics.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "object/MCMover.h"
#include "object/MCMoverGameSystem.h"
#include "object/MCMechWarrior.h"
#include "platform/MCDisplay.h"
#include "mission/MCStagedBattle.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"

namespace
{
    /// <summary>
    /// A failed SDL_assert prints what failed and ends the process (exit 42), so the test fails. SDL's own handler
    /// would open a prompt that nobody answers in a headless run, and its abort shows the Debug CRT's abort() box.
    /// </summary>
    SDL_AssertState SDLCALL FailOnAssert(const SDL_AssertData* data, void*)
    {
        std::cout << std::format("  {}({}): assertion failed in {}: {}\n", data->filename, data->linenum,
                                 data->function, data->condition)
                  << std::flush;
        std::_Exit(42);
    }

    /// <summary>Installs <see cref="FailOnAssert"/> before any test runs.</summary>
    const bool AssertHandlerInstalled = []
    {
        SDL_SetAssertionHandler(FailOnAssert, nullptr);
        return true;
    }();
}

namespace MCTestGame
{
    std::function<void()> OnPresent;
    MCBootOptions BootOptions;

    void BootInLargeWindow(int uiResolution, int interfaceSize)
    {
        BootOptions.WindowWidth = LargeWindowWidth;
        BootOptions.WindowHeight = LargeWindowHeight;
        BootOptions.FixedZoomHeight = 0.0f;
        BootOptions.Started = [uiResolution, interfaceSize]
        {
            GUiResolution = uiResolution;
            GInterfaceSize = interfaceSize;
        };
    }

    namespace
    {
        /// <summary>The folder of the user folder's data folder that PinnedSaves makes the save folder.</summary>
        constexpr std::string_view PinnedSaveFolder = "mc_tests_saves";

        /// <summary>The extension of a campaign's saves.</summary>
        constexpr std::string_view SaveExtension = ".sav";

        /// <summary>The pinned save folder on disk.</summary>
        std::filesystem::path PinnedSaveFolderPath()
        {
            return UserFolder() / "data" / PinnedSaveFolder;
        }

        /// <summary>Makes <paramref name="folder"/> the save folder (SavePath, which LOAD GAME and SAVE GAME list).</summary>
        void SetSaveFolder(const std::string& folder)
        {
            SavePath = folder;
        }
    }

    namespace
    {
        /// <summary>The main menu up: the flow's top (MCMenuScreens::Top), the remade main menu shown in its place.</summary>
        bool MainMenuUp()
        {
            return MCMenuScreens::Top() == MCMenuScreens::Main() && MCMainMenuScreens::Shown(MCMainPanel::Main);
        }
    }

    std::filesystem::path UserFolder()
    {
        return std::filesystem::temp_directory_path() / "mc_tests_user";
    }

    void CopyRoomPacket(std::string_view from, std::string_view to, const std::function<std::string(std::string)>& edit)
    {
        MCPacketFile room;
        REQUIRE_EQ(room.Open(from), 0);
        std::vector<std::vector<uint8_t>> packets;

        for (int32_t packet = 0; packet < room.GetNumPackets(); ++packet)
        {
            REQUIRE_EQ(room.SeekPacket(packet), 0);
            std::vector<uint8_t>& bytes = packets.emplace_back(static_cast<size_t>(room.GetPacketSize()));
            REQUIRE_EQ(room.ReadPacket(packet, bytes), static_cast<int32_t>(bytes.size()));
        }

        room.Close();
        REQUIRE(!packets.empty());
        const std::string text = edit(std::string(packets.front().begin(), packets.front().end()));
        packets.front().assign(text.begin(), text.end());
        MCPacketFile made;
        REQUIRE_EQ(made.Create(to), 0);
        made.Reserve(static_cast<int32_t>(packets.size()));

        for (size_t packet = 0; packet < packets.size(); ++packet)
        {
            made.WritePacket(static_cast<int32_t>(packet), packets[packet], MCPacketStorage::Raw);
        }

        REQUIRE_EQ(made.Finish(), 0);
    }

    namespace
    {
        /// <summary>Where the value of FIT text <paramref name="text"/>'s <c>st</c> key <paramref name="key"/> lies, between its quotes.</summary>
        std::pair<size_t, size_t> FitValueAt(std::string_view text, std::string_view key)
        {
            const size_t line = text.find(std::format("st {}", key));
            REQUIRE(line != std::string_view::npos);
            const size_t open = text.find('"', line);
            const size_t close = open != std::string_view::npos ? text.find('"', open + 1) : std::string_view::npos;
            REQUIRE(close != std::string_view::npos);
            return {open + 1, close - open - 1};
        }
    }

    std::string FitText(std::string_view text, std::string_view key)
    {
        const auto [at, length] = FitValueAt(text, key);
        return std::string(text.substr(at, length));
    }

    std::string WithFitText(std::string text, std::string_view key, std::string_view value)
    {
        const auto [at, length] = FitValueAt(text, key);
        text.replace(at, length, value);
        return text;
    }

    PinnedSaves::PinnedSaves(std::span<const std::string_view> names) : _Kept(SavePath)
    {
        const std::filesystem::path folder = PinnedSaveFolderPath();
        std::filesystem::remove_all(folder);
        std::filesystem::create_directories(folder);
        const std::string pinned = std::format("data\\{}\\", PinnedSaveFolder);

        // The save folder also holds what the game ships there (campaign starts, solo missions, multiplayer maps):
        // copies of all of it but the saves.
        for (const std::string& file : MCFileSystem::FindFiles(GamePath(_Kept, "*")))
        {
            if (MCPort::StrICmp(std::filesystem::path(file).extension().string(), SaveExtension) != 0)
            {
                MCTest::Scope scope(std::format("pinning the saves: copying {}", file));
                REQUIRE(MCFileSystem::CopyFile(_Kept + file, pinned + file));
            }
        }

        for (const std::string_view name : names)
        {
            std::ofstream(folder / std::format("{}{}", name, SaveExtension));
        }

        SetSaveFolder(pinned);
    }

    PinnedSaves::~PinnedSaves()
    {
        SetSaveFolder(_Kept);
        std::error_code error;
        std::filesystem::remove_all(PinnedSaveFolderPath(), error);

        if (error)
        {
            std::cout << "  can't remove the pinned saves' folder: " << error.message() << "\n";
        }
    }

    SaveGameCleanup::SaveGameCleanup() : _Folder(UserFolder() / "data" / "savegame")
    {
        for (const std::filesystem::path& file : Files())
        {
            _Before.insert(file);
        }
    }

    SaveGameCleanup::~SaveGameCleanup()
    {
        for (const std::filesystem::path& file : Files())
        {
            std::error_code error;

            if (!_Before.contains(file) && !std::filesystem::remove(file, error) && error)
            {
                std::cout << "  can't remove the save " << file.string() << ": " << error.message() << "\n";
            }
        }
    }

    std::vector<std::filesystem::path> SaveGameCleanup::Files() const
    {
        std::vector<std::filesystem::path> files;
        // No save folder yet (before the game first saves) is no files.
        std::error_code error;

        for (const auto& entry : std::filesystem::directory_iterator(_Folder, error))
        {
            if (entry.is_regular_file())
            {
                files.push_back(entry.path());
            }
        }

        return files;
    }

    RepairShapes::RepairShapes()
    {
        MCShapeFile file;
        std::vector<MCHdArt::LineArtFrame> lineArt;
        const auto read = [&file](MCRegisteredBlock& shapes)
        {
            MCRegisteredBlock block(file.GetLength(), MCDataKind::Shapes);
            REQUIRE_EQ(file.Read(block.Bytes()), static_cast<int32_t>(block.Bytes().size()));
            file.Close();
            shapes = std::move(block);
        };

        // A diagram's runs of frames, a location a frame from each first, and its sold-out outline.
        const auto tie = [&lineArt](const MCRegisteredBlock& shapes, std::initializer_list<int32_t> diagram,
                                    int32_t locations, int32_t soldOut, std::optional<size_t> mech)
        {
            const MCAddressKey table = MCAddressKey::OfData(shapes.Bytes());
            const auto add = [&](int32_t frame)
            {
                lineArt.push_back({table, frame,
                                   mech.has_value() ? MCLogistics::RepairShapesDrawn(*mech, frame)
                                                    : std::vector<MCSharpLines::MCDrawnLoop>{}});
            };

            for (const int32_t first : diagram)
            {
                for (int32_t location = 0; location < locations; ++location)
                {
                    add(first + location);
                }
            }

            add(soldOut);
        };

        for (size_t mech = 0; mech < Mechs.size(); ++mech)
        {
            const std::string name = std::format("{}mechrep{:02}.shp", ArtPath, mech);
            const MCTest::Scope scope(name);
            REQUIRE_EQ(file.Open(name), 0);
            read(Mechs[mech]);
            tie(Mechs[mech], {MCLogistics::MechArmorShapes, MCLogistics::MechInternalShapes},
                MCLogistics::MechDiagramLocations, MCLogistics::MechSoldOutShape, mech);
        }

        for (size_t vehicle = 0; vehicle < Vehicles.size(); ++vehicle)
        {
            if (file.Open(std::format("{}vr1{:02}.shp", ArtPath, vehicle)) == 0)
            {
                read(Vehicles[vehicle]);
                tie(Vehicles[vehicle], {MCLogistics::VehicleArmorShapes}, MCLogistics::VehicleDiagramLocations,
                    MCLogistics::VehicleSoldOutShape, std::nullopt);
            }
        }

        MCHdArt::SetLineArtFrames(lineArt, MCHdArt::LineArtSet::Logistics);
    }

    RepairShapes::~RepairShapes()
    {
        // Before the shapes' memory goes.
        MCHdArt::SetLineArtFrames({}, MCHdArt::LineArtSet::Logistics);
    }

    std::filesystem::path PrefsPath()
    {
        // The game's saves asked before (SavePrefs writes off the game's thread) on the disk first.
        FinishPrefsWrites();
        return MCTest::SettingsFolder() / PrefsFile;
    }

    KeepPrefs::KeepPrefs() : _Path(PrefsPath())
    {
        std::ifstream file(_Path, std::ios::binary);
        _Existed = file.is_open();
        _Contents.assign(std::istreambuf_iterator<char>(file), {});
    }

    KeepPrefs::~KeepPrefs()
    {
        // A save still being written would land over what's put back.
        FinishPrefsWrites();

        if (_Existed)
        {
            if (!(std::ofstream(_Path, std::ios::binary | std::ios::trunc) << _Contents))
            {
                std::cout << "  can't put back the prefs " << _Path.string() << "\n";
            }

            return;
        }

        if (std::error_code error; !std::filesystem::remove(_Path, error) && error)
        {
            std::cout << "  can't remove the prefs " << _Path.string() << ": " << error.message() << "\n";
        }
    }

    namespace
    {
        /// <summary>
        /// The log file named by option <paramref name="option"/>, opened for appending with a <c>== &lt;test&gt;</c>
        /// line first (each isolated test runs in a process of its own and adds its section), or a closed stream
        /// without the option.
        /// </summary>
        std::ofstream OpenLog(std::string_view option)
        {
            const std::optional<std::string_view> name = MCTest::Option(option);

            if (!name)
            {
                return {};
            }

            std::ofstream log(MCFileSystem::FromUtf8(*name), std::ios::app);

            if (log.is_open())
            {
                log << "== " << MCTest::CurrentTestName() << "\n";
            }

            return log;
        }

        /// <summary>Every present: the --present-log line, the --present-shot screenshot, then <see cref="OnPresent"/>.</summary>
        void Presented()
        {
            static std::ofstream presentLog = OpenLog("present-log");
            static const std::string shotsWanted = []
            {
                const std::optional<std::string_view> shotList = MCTest::Option("present-shot");
                return shotList ? std::format(",{},", *shotList) : std::string();
            }();
            static int32_t presentIndex = 0;

            if (presentLog.is_open())
            {
                presentLog << std::format("{} 0x{:08x}\n", presentIndex, MCScreenInput::ScreenHash()) << std::flush;
            }

            const std::optional<std::string_view> shots = MCTest::Option("shots");

            if (shots && shotsWanted.contains(std::format(",{},", presentIndex)))
            {
                static_cast<void>(MCInput::Display()->SaveScreenshot(MCFileSystem::FromUtf8(*shots) /
                                                                     std::format("present{}.bmp", presentIndex)));
            }

            presentIndex++;

            if (OnPresent)
            {
                OnPresent();
            }
        }

        /// <summary>Folds <paramref name="value"/>'s bytes into the FNV-1a hash <paramref name="hash"/>.</summary>
        template <typename T> void Fold(uint32_t& hash, const T& value)
        {
            const auto bytes = std::bit_cast<std::array<uint8_t, sizeof(T)>>(value);

            for (const uint8_t byte : bytes)
            {
                hash = (hash ^ byte) * 0x01000193;
            }
        }

        /// <summary>Folds a vector's three floats into <paramref name="hash"/>.</summary>
        void FoldVector(uint32_t& hash, const MCVector3D& vector)
        {
            Fold(hash, vector.X);
            Fold(hash, vector.Y);
            Fold(hash, vector.Z);
        }
    }

    uint32_t StateHash()
    {
        uint32_t hash = 0x811c9dc5;
        Fold(hash, Turn);
        Fold(hash, ScenarioTime);
        Fold(hash, MCPort::RandState());

        if (Scenario() == nullptr)
        {
            return hash;
        }

        for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; partId++)
        {
            std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId);

            if (mover == nullptr)
            {
                continue;
            }

            Fold(hash, partId);
            FoldVector(hash, mover->Position);
            FoldVector(hash, mover->Frame.I);
            FoldVector(hash, mover->Frame.J);
            FoldVector(hash, mover->Frame.K);
            Fold(hash, mover->Status);

            for (int32_t i = 0; i < mover->NumBodyLocations(); i++)
            {
                Fold(hash, mover->Body[i].CurInternalStructure);
                Fold(hash, mover->Body[i].DamageState);
            }

            for (int32_t i = 0; i < mover->NumArmorLocations(); i++)
            {
                Fold(hash, mover->Armor[i].CurArmor);
            }

            if (std::shared_ptr<MCMechWarrior> pilot = mover->GetPilot(); pilot != nullptr)
            {
                Fold(hash, pilot->Status);
                Fold(hash, pilot->OrderState);
                Fold(hash, pilot->CurTacOrder.Id);
                Fold(hash, pilot->CurTacOrder.Code);
            }
        }

        for (int32_t i = 0; i < Scenario()->Objectives.Count(); i++)
        {
            Fold(hash, Scenario()->Objectives[i].Status);
        }

        return hash;
    }

    bool Available()
    {
        static const bool available = []
        {
            // --game <folder>, else the current folder when it holds the game (as the game looks for SYSTEM.CFG).
            const std::optional<std::string_view> option = MCTest::Option("game");
            const std::filesystem::path root =
                option ? MCFileSystem::FromUtf8(*option) : std::filesystem::current_path();

            if (!std::filesystem::is_regular_file(root / "SYSTEM.CFG"))
            {
                std::cout << "  (skipped: pass --game <the MechCommander Gold install>)\n";
                return false;
            }

            MCFileSystem::SetGameRoot(root);
            return true;
        }();
        return available;
    }

    void OpenFastFiles()
    {
        static bool opened = false;

        if (opened)
        {
            return;
        }

        opened = true;
        MCFastFileSet& fastFiles = MCGameContext::Current().FastFiles();

        for (const std::string_view name : {"art.fst", "mission.fst", "misc.fst", "terrain.fst", "shapes.fst"})
        {
            static_cast<void>(fastFiles.Open(name));
        }
    }

    namespace
    {
        /// <summary>What the process booted: 0 nothing yet, -1 logistics, -2 a map's preview, else a mission segment.</summary>
        int32_t booted = 0;
        constexpr int32_t BootedPreview = -2;

        /// <summary>Set by StartLogistics: the boot's clock moves on with the presents.</summary>
        bool clockFollowsPresents = false;

        /// <summary>RunGame up to MCGuiSystem::Run, with <paramref name="commandLine"/>, in a hidden window.</summary>
        bool Boot(std::string commandLine);

        /// <summary>
        /// The boot's clock, a manual one the boot installs in the context current then (a test that installs a clock of
        /// its own over it fails with std::bad_cast).
        /// </summary>
        MCManualClock& BootClock()
        {
            return dynamic_cast<MCManualClock&>(MCGameContext::Current().Clock());
        }
    }

    std::shared_ptr<MCMover> OrderMissionOneAttack()
    {
        constexpr int32_t UllerPart = 896;
        constexpr int32_t FirstPlayerPart = 0x200;
        constexpr int32_t PlayerMechs = 3;
        std::shared_ptr<MCMover> uller = GetMoverFromPartId(UllerPart);

        for (int32_t partId = FirstPlayerPart; uller != nullptr && partId < FirstPlayerPart + PlayerMechs; partId++)
        {
            if (const std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId); mover != nullptr)
            {
                MCTacticalOrder order;
                order.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 0);
                order.Target = uller;
                order.AttackParams.Type = 1;
                order.AttackParams.Method = 0;
                order.AttackParams.Range = -1;
                order.AttackParams.Pursue = -1;
                mover->HandleTacticalOrder(order, 1, 0);
            }
        }

        return uller;
    }

    void ParkCursor()
    {
        constexpr float MiddleX = 320.5f;
        constexpr float MiddleY = 240.5f;

        if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
        {
            SDL_Event motion{};
            motion.type = SDL_EVENT_MOUSE_MOTION;
            motion.motion.windowID = SDL_GetWindowID(&display->Window());
            display->LogicalToWindow(MiddleX, MiddleY, motion.motion.x, motion.motion.y);
            MCInput::HandleEvent(motion);
        }
    }

    bool StartMission(int32_t segment)
    {
        if (booted != 0)
        {
            return booted == segment && Scenario() != nullptr;
        }

        booted = segment;

        if (!Boot("-mission " + std::to_string(segment)))
        {
            return false;
        }

        ParkCursor();

        // The scenario loads and then counts down its start-up; run until units are moving.
        for (int32_t frame = 0; frame < 3000; frame++)
        {
            RunFrame(1.0f / 15.0f);

            if (Scenario() != nullptr && Mission()->State == MCMissionState::Scenario && Turn > 30)
            {
                return true;
            }
        }

        std::cout << "  the scenario never started (mission state " << std::to_underlying(Mission()->State) << ")\n";
        return false;
    }

    bool StartPreview(std::string_view map)
    {
        constexpr int32_t MostFrames = 3000;
        constexpr float FrameSeconds = 1.0f / 15.0f;

        if (booted != 0)
        {
            return false;
        }

        booted = BootedPreview;

        if (!Boot(std::format("--preview-map {}", map)))
        {
            return false;
        }

        ParkCursor();

        // The scenario loads and counts down its start-up; the preview pauses it then.
        for (int32_t frame = 0; frame < MostFrames; frame++)
        {
            RunFrame(FrameSeconds);

            if (Scenario() != nullptr && Mission()->State == MCMissionState::Scenario && GamePaused)
            {
                return true;
            }
        }

        std::cout << "  the preview never paused (mission state " << std::to_underlying(Mission()->State) << ")\n";
        return false;
    }

    size_t PrintGuardedReads(std::string_view label)
    {
        const std::optional<std::vector<MCHdArt::GuardedRead>> reads = MCHdArt::GuardedReads();
        size_t total = 0;

        for (const MCHdArt::GuardedRead& read : reads.value_or(std::vector<MCHdArt::GuardedRead>{}))
        {
            total += read.Count;
            std::cout << std::format("  {}: {} x {}\n", label, read.Count, read.Kind);

            for (const std::string& example : read.Examples)
            {
                std::cout << std::format("    {}\n", example);
            }
        }

        return total;
    }

    bool StartLogistics(const std::function<void()>& afterBoot)
    {
        if (booted != 0)
        {
            return booted == -1 && GlobalLog() != nullptr;
        }

        booted = -1;
        // The screen wipes draw frames until a quarter of a second has passed.
        clockFollowsPresents = true;

        if (!Boot(""))
        {
            return false;
        }

        if (afterBoot)
        {
            afterBoot();
        }

        // The intro movie (if any) and the main menu's entrance.
        for (int32_t frame = 0; frame < 3000; frame++)
        {
            RunFrame(1.0f / 15.0f);

            if (Mission()->State == MCMissionState::Logistics && MainMenuUp() && GuiSystem().SmackerWindow == nullptr &&
                !MCScreenChange::Running())
            {
                return true;
            }
        }

        std::cout << "  logistics never came up (mission state " << std::to_underlying(Mission()->State) << ")\n";
        return false;
    }

    bool StartLobby(std::string_view commandLine)
    {
        if (booted != 0)
        {
            return false;
        }

        booted = -1;
        clockFollowsPresents = true;

        if (!Boot(std::string(commandLine)))
        {
            return false;
        }

        for (int32_t frame = 0; frame < 3000; frame++)
        {
            RunFrame(1.0f / 15.0f);

            // The room (the flow's top, the remade room shown) once the lobby's join is done, or a dialog saying it
            // failed (the dialog's model said, or the remade one over the games list: SPEC-menus.md's stage 3).
            if (Mission()->State == MCMissionState::Logistics && GlobalLog() != nullptr &&
                ((MCMenuScreens::Top() == MCMenuScreens::Room() && RoomScreenShown()) ||
                 GlobalLog()->Message->IsShowing() || MCRmlDialogs::Shown()) &&
                GuiSystem().SmackerWindow == nullptr && !MCScreenChange::Running())
            {
                return true;
            }
        }

        std::cout << "  the lobby's logistics never came up (mission state " << std::to_underlying(Mission()->State)
                  << ")\n";
        return false;
    }

    bool StartCampaignMission()
    {
        // Two seconds settle a screen change's wipe.
        const auto settle = []
        {
            for (int32_t frame = 0; frame < 30; frame++)
            {
                RunFrame(1.0f / 15.0f);
            }
        };

        settle();
        // The remade CAMPAIGNS' NEW CAMPAIGN on the original campaign.
        MCMainMenuModel::NewCampaign(MCSaves::MCCampaign::Original);
        settle();
        {
            // Pinned only for the set-up: starting the scenario takes logistics down.
            const std::shared_ptr<MCLogistics> logistics = GlobalLog();
            REQUIRE_EQ(logistics->CurrentMission, 0);
            REQUIRE_EQ(Mission()->CurrentScenario, 0);
            std::shared_ptr<MCLogMech> mech;
            REQUIRE_EQ(logistics->ForceMechList->GetMechInfo(0, mech), 0);
            logistics->DeploySlots[0][0].Unit = 0;
            mech->Deployed = true;
        }

        // The remade briefing's BEGIN MISSION (MCDeploy::Begin's request): the loading screen's change hides the
        // campaign's screens before logistics goes. The mouse over the briefing, as a player's is (taken by the remade
        // screen, the move still moves the game's cursor).
        REQUIRE(MCCampaignMenu::Shown());
        ParkCursor();
        Mission()->RequestScenario(Mission()->Scenarios[0]);
        return CampaignScenarioStarts();
    }

    bool CampaignScenarioStarts()
    {
        // 200 seconds: a fan campaign's mission loads its own map and art.
        constexpr int32_t MostFrames = 3000;

        for (int32_t frame = 0; frame < MostFrames; frame++)
        {
            RunFrame(1.0f / 15.0f);

            if (Mission()->State == MCMissionState::Scenario && Scenario() != nullptr && !Scenario()->StartingUp)
            {
                return true;
            }
        }

        std::cout << "  the campaign's scenario never started (mission state " << std::to_underlying(Mission()->State)
                  << ")\n";
        return false;
    }

    bool ReachFirstResults(uint32_t result)
    {
        // Twenty seconds: the scenario's end and the results' fade in.
        constexpr int32_t MostFrames = 300;

        if (!StartLogistics())
        {
            return false;
        }

        REQUIRE(StartCampaignMission());
        ScenarioResult = result;
        Mission()->EndScenarioRequested = -1;

        for (int32_t frame = 0; frame < MostFrames && Mission()->State != MCMissionState::Results; frame++)
        {
            RunFrame(1.0f / 15.0f);
        }

        REQUIRE(Mission()->State == MCMissionState::Results);
        REQUIRE(Mission()->ResultsUp());
        return true;
    }

    namespace
    {
        bool Boot(std::string commandLine)
        {
            // The menus stopped as the run ends, while RmlUi's own statics are all there, as the game stops them before
            // it exits (left to the statics' end, one test's crashed as RmlUi's style sheets went).
            MCTest::AtEnd(
                []
                {
                    // SOLO MISSIONS' look off the game's thread ended first, as the game's end does.
                    MCSoloMissions::Game().Settle();
                    MCRmlFlow::Stop();
                });

            // The game writes its saves and settings under the user folder; keep them out of the real one.
            const std::filesystem::path userRoot = UserFolder();
            std::filesystem::create_directories(userRoot);
            MCFileSystem::SetUserRoot(userRoot);

            // Port-only (SOLO MISSIONS' wins, logistics/MCSoloMissions): the user folder outlives a test, so each start
            // drops the wins an earlier one kept (its frames would show them).
            const std::filesystem::path wins = userRoot / MCFileSystem::FromUtf8(MCSoloMissions::WinsFile);
            std::error_code winsError;
            std::filesystem::remove(wins, winsError);

            if (winsError)
            {
                std::cout << "  the solo missions' wins kept in " << MCFileSystem::ToUtf8(wins)
                          << " can't be removed: " << winsError.message() << "\n";
                return false;
            }

            // Port-only (Redux HD's fan campaigns): --campaign <id> plays the package the game folder's Campaigns\<id>
            // holds, as the game's start does, its writes in the user folder's Campaigns\<id>.
            if (const std::optional<std::string_view> campaign = MCTest::Option("campaign"); campaign.has_value())
            {
                const auto played = MCFanCampaign::Find(MCFileSystem::GameRoot(), userRoot, *campaign);

                if (!played)
                {
                    std::cout << "  --campaign: " << played.error() << "\n";
                    return false;
                }

                MCFanCampaign::Play(std::move(*played));
            }

            // The sound system still runs (as in play), into SDL's silent driver.
            SDL_SetHint(SDL_HINT_AUDIO_DRIVER, "dummy");

            if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS))
            {
                std::cout << "  SDL_Init failed: " << SDL_GetError() << "\n";
                return false;
            }

            // RunGame, up to MCGuiSystem::Run. SystemInit reads the paths from SYSTEM.CFG; the FastFiles it opens are
            // every *.fst, so none may be open yet.
            GHiddenWindow = 1;
            GNoSound = !BootOptions.Sound;
            // Deterministic runs: game time only moves with RunFrame, and the dice start the same way (RunGame seeds
            // them from the time of day). --seed <n> picks other dice. With the default, mission 1's Uller has its
            // pilot knocked out (4 wounds) in the fight the mission tests stage.
            MCManualClock& clock = MCGameContext::Current().SetClock(std::make_unique<MCManualClock>());

            if (clockFollowsPresents)
            {
                clock.AdvanceOnPresent();
            }

            const std::optional<std::string_view> seed = MCTest::Option("seed");
            MCPort::SeedRand(seed ? static_cast<uint32_t>(std::stoul(std::string(*seed))) : 10u);
            // The world view shows 480 lines (one world pixel per screen pixel in the 640x480 window) at any zoom
            // request, so what is on screen, and so updated, is the same every run.
            MCFixedZoomHeight = BootOptions.FixedZoomHeight;
            MCRmlArt::SetReadsAtOnce(BootOptions.PicturesAtOnce);
            PaletteName = "palette.gif";
            MCGameContext::Current().SetGuiSystem(std::make_unique<MCGuiSystem>());

            if (GuiSystem().Start(commandLine, 640, 480) != 0)
            {
                std::cout << "  aSystem::start failed\n";
                return false;
            }

            // The original's pace and interface size, not AUTO's size for whatever window a test opens (a test, or
            // BootOptions.Started, sets another).
            GScrollSpeed = AutoScrollSpeed;
            GInterfaceSize = OriginalInterfaceSize;

            if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
            {
                display->OnPresent = Presented;

                if (BootOptions.Started)
                {
                    BootOptions.Started();
                }

                // Another window size: the screen follows it, as it does for a player's window in the menus.
                if (BootOptions.WindowWidth > 0 && BootOptions.WindowHeight > 0)
                {
                    SDL_SetWindowSize(&display->Window(), BootOptions.WindowWidth, BootOptions.WindowHeight);
                    SDL_SyncWindow(&display->Window());
                    MCFollowWindowSize();
                }
            }

            for (int32_t i = 0; i < ScreenWindow()->NumberOfChildren(); i++)
            {
                ScreenWindow()->Child(i)->Draw();
            }

            return true;
        }
    }

    bool FinishChanges()
    {
        // Ten seconds at 15 frames a second: a change's fades take 0.3 s, its work a few frames.
        constexpr int32_t MostFrames = 150;

        for (int32_t frame = 0; frame < MostFrames; frame++)
        {
            if (!MCScreenChange::Running() && !MCScreenFlow::Waiting())
            {
                return true;
            }

            RunFrame(1.0f / 15.0f);
        }

        std::cout << std::format("  the change of screen {} never ended\n", MCScreenChange::Name());
        return false;
    }

    void RunFrame(float seconds)
    {
        BootClock().Advance(static_cast<uint64_t>(static_cast<double>(seconds) * 1e9));
        FrameLength = seconds;
        FrameRate = 1.0f / seconds;
        MCInput::PumpMessages();

        if (GuiSystem().SmackerWindow == nullptr)
        {
            GuiSystem().RunFrameCallbacks(true);
        }

        int32_t staticNoise = 0;
        int32_t noiseChance = 0;

        if (Scenario() != nullptr)
        {
            staticNoise = Scenario()->StartingUp;
            noiseChance = Scenario()->StartUpCountdown;
        }

        // Port-only: as the game's frame loop, the frame may be shown after UpdateDisplay returns (MCFramesAhead).
        if (const MCFramesAhead ahead; true)
        {
            UpdateDisplay(0, staticNoise, noiseChance, 0, 0);
        }

        // --frames <file>: each frame's movers, to find where two runs part.
        static std::ofstream frameLog = []
        {
            const std::optional<std::string_view> name = MCTest::Option("frames");
            return name ? std::ofstream(MCFileSystem::FromUtf8(*name)) : std::ofstream();
        }();

        if (frameLog.is_open())
        {
            static int32_t frame = 0;
            frameLog << std::format("frame {} turn {} time {:.3f} clock {}", frame++, Turn,
                                    static_cast<double>(ScenarioTime), MCPort::Milliseconds());

            for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId && Scenario() != nullptr; partId++)
            {
                if (std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId); mover != nullptr)
                {
                    const MCVector3D position = mover->GetPosition();
                    frameLog << std::format(" {}:{:.2f},{:.2f}", partId, static_cast<double>(position.X),
                                            static_cast<double>(position.Y));
                }
            }

            frameLog << "\n" << std::flush;
        }

        // --state-log <file>: each frame's state hash, to find where two builds part (tools/ci/baseline.py).
        static std::ofstream stateLog = OpenLog("state-log");

        if (stateLog.is_open() && Scenario() != nullptr)
        {
            static int32_t stateFrame = 0;
            stateLog << std::format("{} 0x{:08x}\n", stateFrame++, StateHash()) << std::flush;
        }
    }
}

std::vector<std::pair<std::string, int32_t>> MCTestGame::MechTrees()
{
    std::vector<std::pair<std::string, int32_t>> trees;
    MCPacketFile pak;

    if (pak.Open(GamePath(SpritePath, "sprites", ".pak")) != 0)
    {
        return trees;
    }

    for (int32_t packet = 0; packet < pak.GetNumPackets(); ++packet)
    {
        MCFitIniFile fit;

        if (pak.SeekPacket(packet) != 0 || pak.GetPacketSize() == 0 ||
            fit.Open(pak, static_cast<uint32_t>(pak.GetPacketSize())) != 0 || fit.SeekBlock("Parts") != 0 ||
            fit.SeekBlock("Main Info") != 0)
        {
            continue;
        }

        if (const MCFitResult<std::string> treeName = fit.Read<std::string>("Name"); treeName.has_value())
        {
            trees.emplace_back(*treeName, packet);
        }
    }

    return trees;
}

namespace
{
    /// <summary>The mech tree in packet <paramref name="packet"/> of the game's sprite PAK.</summary>
    auto MechTreeAt(int32_t packet) -> std::shared_ptr<MCSpriteTree>
    {
        constexpr uint32_t MechTreeType = 0x01000000u;
        return std::static_pointer_cast<MCSpriteTree>(
            AppearanceTypeList().GetAppearance(MechTreeType | static_cast<uint32_t>(packet)));
    }
} // namespace

std::shared_ptr<MCSpriteTree> MCTestGame::FindMechTree(std::string_view name)
{
    for (const auto& [treeName, packet] : MechTrees())
    {
        if (treeName == name)
        {
            return MechTreeAt(packet);
        }
    }

    return nullptr;
}

std::vector<std::shared_ptr<MCSpriteTree>> MCTestGame::EveryMechTree()
{
    std::vector<std::shared_ptr<MCSpriteTree>> trees;

    for (const auto& [name, packet] : MechTrees())
    {
        trees.push_back(MechTreeAt(packet));
    }

    return trees;
}

void MCTestGame::FaceMech(MCBattleMech& mech, float degrees)
{
    MCStaging::FaceMech(mech, degrees);
}

void MCTestGame::StockStore(int32_t count)
{
    for (const auto& mech : GlobalLog()->PurMechList->Mechs)
    {
        for (const auto& variant : mech->Variants)
        {
            if (variant != nullptr)
            {
                variant->NumAvailable = count;
            }
        }
    }

    for (const std::shared_ptr<MCLogInventoryItem>& item : GlobalLog()->PurchaseComponents->Items)
    {
        item->Count = count;
    }

    for (const auto& vehicle : GlobalLog()->PurVehicleList->Vehicles)
    {
        vehicle->Data->NumAvailable = count;
    }
}

void MCTestGame::OwnUnits(int32_t units)
{
    const std::shared_ptr<MCLogistics> logistics = GlobalLog();
    REQUIRE(logistics != nullptr);
    REQUIRE(!logistics->PurMechList->Mechs.empty());
    const std::unique_ptr<MCPurMechData>& variant = logistics->PurMechList->Mechs.front()->Variants.front();
    REQUIRE(variant != nullptr);
    const std::string profile = variant->FileName;

    while (NumUnits() < units)
    {
        REQUIRE(logistics->MechList->AddMech(profile, false, true, true) != nullptr);
    }
}

bool MCTestGame::SaveWholeWindow(const std::filesystem::path& path)
{
    MCDisplay& display = *MCInput::Display();
    std::optional<MCWindowFrame> taken;

    if (!display.RecordWindow([&taken](MCWindowFrame&& frame) { taken = std::move(frame); }))
    {
        return false;
    }

    RunFrame(1.0f / 15.0f);
    // A frame run ahead is shown (and read back) once it's drawn.
    display.ShowPresented();
    display.RecordWindow({});

    if (!taken.has_value())
    {
        return false;
    }

    SDL_Surface* surface =
        SDL_CreateSurfaceFrom(taken->Width, taken->Height, SDL_PIXELFORMAT_RGBA32, taken->Pixels.data(),
                              taken->Width * static_cast<int>(sizeof(SDL_Color)));

    if (surface == nullptr)
    {
        return false;
    }

    const bool saved = SDL_SavePNG(surface, MCFileSystem::ToUtf8(path).c_str());
    SDL_DestroySurface(surface);
    return saved;
}
