#include "stdafx.h"
#include "MCTest.h"
#include "RemadeScreens.h"
#include "ScreenInput.h"
#include "TestGame.h"
#include "gui/MCGuiGlobals.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "iface/MCKeyBindings.h"
#include "iface/MCTacticalInterface.h"
#include "iface/MCTouchpadNotice.h"
#include "lib/MCFitIniFile.h"
#include "logistics/MCMainMenuScreen.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCPauseScreen.h"
#include "logistics/MCPrefsScreen.h"
#include "logistics/MCQuestionWindow.h"
#include "ui/MCRmlFlow.h"
#include "logistics/MCSettingsModel.h"
#include "main/MCPrefs.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "main/MCSystemConfig.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCInput.h"
#include "platform/MCPresenter.h"
#include "sound/MCHdAudio.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlDialog.h"
#include "ui/MCRmlLayer.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlScreen.h"
#include "update/MCUpdateDisk.h"

#include <RmlUi/Core/Box.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <condition_variable>

// Port-only (SPEC-menus.md's stage 6): Preferences remade, opened from the main menu through the screens' flow and from
// the pause in a mission; its sections at the players' windows, from the keys and the mouse; CONTROLS' boxes; the
// pause over the battlefield and its ways out.

namespace
{
    using MCScreenFlow::MCScreenId;
    using MCSettingsModel::MCSection;

    /// <summary>A test frame's length: the game's pace.</summary>
    constexpr float FrameSeconds = 1.0f / 15.0f;
    /// <summary>The most frames a change of screen, or a mission's start or end, may take (20 seconds).</summary>
    constexpr int32_t MostFrames = 300;
    /// <summary>Frames a change takes to show (the menus' layout, then the presenter's frame).</summary>
    constexpr int32_t SettleFrames = 3;
    /// <summary>A held key's repeats in a test: a second's worth at Windows' default rate.</summary>
    constexpr int32_t HeldKeyRepeats = 30;

    /// <summary>The look's classes (ui/look.rcss, ui/prefs.rcss).</summary>
    constexpr const char* HeldClass = "held";
    constexpr const char* HiddenClass = "hidden";
    constexpr const char* OffClass = "off";

    /// <summary>The words a held row's line gives in a mission (logistics/MCSettingsModel).</summary>
    constexpr std::string_view NotInMission = "Not in a mission.";
    constexpr std::string_view BetweenMissions = "Between missions.";

    /// <summary>A mission's result at most this is lost (above it, won: MCTestGame::ReachFirstResults).</summary>
    constexpr uint32_t MostLostResult = 3;
    /// <summary>The result a player who leaves a match gets (1998's "EXIT MULTIPLAYER?" box's).</summary>
    constexpr uint32_t LeftMatchResult = 3;

    /// <summary>The scan code (set 1) of the left Alt key, bound alone.</summary>
    constexpr int16_t LeftAltScanCode = 0x38;

    struct MCWindowSize
    {
        int32_t Width;
        int32_t Height;
    };

    /// <summary>The windows the players' reports name (MenuUiTests.cpp's, 90 days to 19 Nov).</summary>
    constexpr std::array<MCWindowSize, 16> PlayersWindows = {{
        {640, 480},
        {1280, 960},
        {1366, 768},
        {1440, 900},
        {1600, 900},
        {1920, 1080},
        {1920, 1200},
        {2560, 1440},
        {2560, 1920},
        {3440, 1440},
        {3456, 2168},
        {3600, 2024},
        {3600, 2260},
        {3840, 1600},
        {3840, 2160},
        {3840, 2410},
    }};

    /// <summary>A remade screen's recorded frames' windows (SPEC-menus.md, "Testing"): 4:3, 16:9 and 5:4.</summary>
    constexpr std::array<MCWindowSize, 3> FrameWindows = {{{640, 480}, {1280, 720}, {1280, 1024}}};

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

        // A change queued behind the last starts the frame after it.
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

    Rml::Element& Find(const MCRmlScreen& screen, const std::string& id)
    {
        Rml::Element* element = MCRemadeTest::Find(screen, id);

        if (element == nullptr)
        {
            FAIL("the screen has no #" + id);
        }

        return *element;
    }

    /// <summary>The words <paramref name="stepper"/> shows between its arrows.</summary>
    std::string StepWords(Rml::Element& stepper)
    {
        Rml::ElementList parts;
        stepper.GetElementsByClassName(parts, "step-value");
        return parts.size() == 1 ? parts.front()->GetInnerRML() : std::string();
    }

    /// <summary>A mouse event at window pixel (<paramref name="x"/>, <paramref name="y"/>) as SDL sends it, then a frame.</summary>
    void SendMouse(SDL_EventType type, float x, float y, uint8_t button = SDL_BUTTON_LEFT)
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
            event.button.button = button;
            event.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            event.button.clicks = 1;
            event.button.x = x / density;
            event.button.y = y / density;
        }

        MCInput::HandleEvent(event);
        MCTestGame::RunFrame(FrameSeconds);
    }

    /// <summary>A player's click (<paramref name="button"/>) in the middle of <paramref name="element"/>.</summary>
    void ClickOn(Rml::Element& element, uint8_t button = SDL_BUTTON_LEFT)
    {
        if (!element.IsVisible(true))
        {
            FAIL("#" + element.GetId() + " isn't shown to click");
        }

        const Rml::Vector2f middle =
            element.GetAbsoluteOffset(Rml::BoxArea::Border) + element.GetBox().GetSize(Rml::BoxArea::Border) / 2.0f;
        SendMouse(SDL_EVENT_MOUSE_MOTION, middle.x, middle.y);
        SendMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, middle.x, middle.y, button);
        SendMouse(SDL_EVENT_MOUSE_BUTTON_UP, middle.x, middle.y, button);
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

    /// <summary><paramref name="words"/> in lower case (a section's name in a picture's name).</summary>
    std::string Lower(std::string_view words)
    {
        std::string lower(words);
        std::ranges::transform(lower, lower.begin(),
                               [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
        return lower;
    }

    /// <summary>Preferences opened from the main menu through the flow (its button's way); the screen.</summary>
    std::shared_ptr<MCPrefsScreen> OpenPreferences()
    {
        MCScreenFlow::Open(MCMenuScreens::Preferences());
        RunWhileChanging();
        const std::vector<MCScreenId> stack = {MCMenuScreens::Main(), MCMenuScreens::Preferences()};
        CHECK(StackNow() == stack);
        std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OnTop<MCPrefsScreen>();
        REQUIRE(prefs != nullptr);
        CHECK(prefs->Place() == MCPrefsScreen::MCPlace::Menus);
        CHECK(!MCMainMenuScreens::Shown(MCMainPanel::Main));
        return prefs;
    }

    /// <summary>Escape pressed and let go, as the player does it.</summary>
    void PressEscape()
    {
        MCScreenInput::RealKey(SDL_SCANCODE_ESCAPE);
    }

    /// <summary>Back on the main menu, nothing over it, the main menu alone on the stack.</summary>
    void CheckOnMainMenu()
    {
        RunWhileChanging();
        CHECK(StackNow() == std::vector{MCMenuScreens::Main()});
        CHECK(MCMenuScreens::Top() == MCMenuScreens::Main());
        CHECK(MCMainMenuScreens::MainOnTop());
    }

    /// <summary>A campaign's first mission up and past its start, so Escape reaches the battle's own keys.</summary>
    void StartBattle()
    {
        GRenderer = static_cast<int>(MCRendererKind::Software);
        REQUIRE(MCTestGame::StartLogistics());
        REQUIRE(MCTestGame::StartCampaignMission());

        for (int32_t frame = 0; frame < MostFrames && Turn <= Scenario()->StartUpTurns; frame++)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }

        REQUIRE(Turn > Scenario()->StartUpTurns);
    }

    std::shared_ptr<MCPauseScreen> ThePause()
    {
        return MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission);
    }
}

/// <summary>
/// The main menu's PREFERENCES opens the remade Preferences through the screens' flow (the old main menu under it):
/// each section laid out with nothing spilling or cut, and every text over the floor and its contrast, at every window
/// the players' reports name; Escape goes back to the main menu. With <c>--shots</c> each section is saved at the
/// recorded frames' windows.
/// </summary>
TEST_CASE_ISOLATED("game: Preferences opens through the flow and reads in every section at the players' windows")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
    const MCRmlLayer& layer = Menus().Menus();

    for (const MCWindowSize& window : PlayersWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        const bool recorded =
            std::ranges::any_of(FrameWindows, [&window](const MCWindowSize& frame)
                                { return frame.Width == window.Width && frame.Height == window.Height; });

        for (const MCSection section : MCSettingsModel::Sections)
        {
            prefs->ShowSection(section);
            RunFrames(SettleFrames);
            const std::string where =
                std::format("{}x{}, {}: ", window.Width, window.Height, MCSettingsModel::SectionName(section));
            CHECK_EQ(where + Problems(layer), where);

            if (recorded)
            {
                MCScreenInput::SaveWindowShot(std::format(
                    "prefs_{}_{}x{}", Lower(MCSettingsModel::SectionName(section)), window.Width, window.Height));
            }
        }
    }

    for (const MCWindowSize& window : FrameWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        RunFrames(SettleFrames);
        CHECK_EQ(Problems(layer), "");
    }

    PressEscape();
    CheckOnMainMenu();
}

/// <summary>
/// From the keys: Q and E change section (round from the last to the first), Down moves the focus to the next row, Right
/// changes the row's setting at once; Escape puts back what Preferences opened with. ACCEPT (clicked) keeps a change.
/// </summary>
TEST_CASE_ISOLATED("game: Preferences from the keys: sections, rows, Escape puts back, ACCEPT keeps")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    const int scrollSpeed = GScrollSpeed;
    {
        const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
        CHECK(prefs->Section() == MCSection::Game);
        MCScreenInput::RealKey(SDL_SCANCODE_E);
        CHECK(prefs->Section() == MCSection::Display);
        MCScreenInput::RealKey(SDL_SCANCODE_Q);
        MCScreenInput::RealKey(SDL_SCANCODE_Q);
        CHECK(prefs->Section() == MCSettingsModel::Sections.back());
        MCScreenInput::RealKey(SDL_SCANCODE_E);
        MCScreenInput::RealKey(SDL_SCANCODE_E);
        CHECK(prefs->Section() == MCSection::Display);

        // The scroll speed's stepper, the section's last row: Up goes to the row above (the arrows stay in the rows),
        // Tab to the buttons at the foot, and Right on it changes the speed as it moves.
        Rml::Element& speed = Find(*prefs, "scroll-speed");
        speed.Focus();
        MCScreenInput::RealKey(SDL_SCANCODE_UP);
        CHECK(Menus().Menus().Context().GetFocusElement() == &Find(*prefs, "renderer"));
        speed.Focus();
        MCScreenInput::RealKey(SDL_SCANCODE_TAB);
        CHECK(Menus().Menus().Context().GetFocusElement() == &Find(*prefs, "cancel"));
        const std::string speedWords = StepWords(speed);
        CHECK(!speedWords.empty());
        speed.Focus();
        MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
        CHECK(GScrollSpeed != scrollSpeed);
        CHECK(!StepWords(speed).empty());
        CHECK(StepWords(speed) != speedWords);
        PressEscape();
        CheckOnMainMenu();
        CHECK_EQ(GScrollSpeed, scrollSpeed);
    }

    const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
    prefs->ShowSection(MCSection::Display);
    RunFrames(SettleFrames);
    Find(*prefs, "scroll-speed").Focus();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    const int changed = GScrollSpeed;
    CHECK(changed != scrollSpeed);
    ClickOn(Find(*prefs, "accept"));
    CheckOnMainMenu();
    CHECK_EQ(GScrollSpeed, changed);
}

namespace
{
    /// <summary>The most a test waits for the settings' writer (a write held, then let go, or a dialog to show).</summary>
    constexpr auto MostPrefsWait = std::chrono::seconds(10);

    /// <summary>What the settings' writes seen by <see cref="MCHeldPrefsDisk"/> share with the test.</summary>
    struct MCPrefsWrites
    {
        std::mutex Lock;
        std::condition_variable Changed;
        int32_t Started = 0;
        std::thread::id Thread;
        bool Go = false;
        bool Fail = false;
    };

    /// <summary>
    /// The settings' disk (SetPrefsDisk): the game's own, but each write held until let go, then made (or failed, when
    /// the test says so), counted with the thread it ran on.
    /// </summary>
    class MCHeldPrefsDisk final : public MCUpdateDisk
    {
    public:
        explicit MCHeldPrefsDisk(std::shared_ptr<MCPrefsWrites> writes) : _Writes(std::move(writes)) {}

        MCStat Stat(const std::filesystem::path& path) override { return _Disk->Stat(path); }
        std::expected<bool, std::string> IsLink(const std::filesystem::path& path) override
        {
            return _Disk->IsLink(path);
        }

        std::expected<MCSha256::MCDigest, std::string> Hash(const std::filesystem::path& path) override
        {
            return _Disk->Hash(path);
        }

        std::expected<std::string, std::string> ReadText(const std::filesystem::path& path) override
        {
            return _Disk->ReadText(path);
        }

        std::expected<std::vector<std::string>, std::string> Files(const std::filesystem::path& folder) override
        {
            return _Disk->Files(folder);
        }

        bool MakeFolders(const std::filesystem::path& path) override { return _Disk->MakeFolders(path); }
        bool Rename(const std::filesystem::path& from, const std::filesystem::path& to) override
        {
            return _Disk->Rename(from, to);
        }

        bool Move(const std::filesystem::path& from, const std::filesystem::path& to) override
        {
            return _Disk->Move(from, to);
        }

        bool Remove(const std::filesystem::path& path) override { return _Disk->Remove(path); }
        bool RemoveIfEmpty(const std::filesystem::path& path) override { return _Disk->RemoveIfEmpty(path); }

        bool WriteFlushed(const std::filesystem::path& path, std::string_view bytes) override
        {
            std::unique_lock held(_Writes->Lock);
            _Writes->Started++;
            _Writes->Thread = std::this_thread::get_id();
            _Writes->Changed.notify_all();
            _Writes->Changed.wait(held, [this] { return _Writes->Go; });
            return !_Writes->Fail && _Disk->WriteFlushed(path, bytes);
        }

        bool FlushFile(const std::filesystem::path& path) override { return _Disk->FlushFile(path); }
        bool FlushFolder(const std::filesystem::path& path) override { return _Disk->FlushFolder(path); }
        std::expected<uint64_t, std::string> FreeBytes(const std::filesystem::path& path) override
        {
            return _Disk->FreeBytes(path);
        }

    private:
        std::shared_ptr<MCPrefsWrites> _Writes;
        std::unique_ptr<MCUpdateDisk> _Disk = MakeDisk();
    };

    /// <summary>
    /// While it lives, the settings are written to a <see cref="MCHeldPrefsDisk"/>; let go as it goes, so a test that
    /// ends early leaves no write waiting.
    /// </summary>
    class MCHeldPrefsWrites
    {
    public:
        MCHeldPrefsWrites()
        {
            SetPrefsDisk([writes = _Writes] { return std::make_unique<MCHeldPrefsDisk>(writes); });
        }

        MCHeldPrefsWrites(const MCHeldPrefsWrites&) = delete;
        MCHeldPrefsWrites& operator=(const MCHeldPrefsWrites&) = delete;

        ~MCHeldPrefsWrites()
        {
            LetGo();
            SetPrefsDisk({});
        }

        /// <summary>Waits (at most MostPrefsWait) for the first write to start; the thread it runs on.</summary>
        std::optional<std::thread::id> Started()
        {
            std::unique_lock held(_Writes->Lock);

            if (!_Writes->Changed.wait_for(held, MostPrefsWait, [this] { return _Writes->Started > 0; }))
            {
                return std::nullopt;
            }

            return _Writes->Thread;
        }

        /// <summary>The writes started so far.</summary>
        int32_t Writes()
        {
            const std::scoped_lock held(_Writes->Lock);
            return _Writes->Started;
        }

        /// <summary>The writes from now on fail, as on a full or failing disk.</summary>
        void Fail()
        {
            const std::scoped_lock held(_Writes->Lock);
            _Writes->Fail = true;
        }

        void LetGo()
        {
            {
                const std::scoped_lock held(_Writes->Lock);
                _Writes->Go = true;
            }

            _Writes->Changed.notify_all();
        }

    private:
        std::shared_ptr<MCPrefsWrites> _Writes = std::make_shared<MCPrefsWrites>();
    };

    /// <summary>PREFS' scroll speed as written (the game's own when it's left out).</summary>
    int ScrollSpeedInPrefs()
    {
        FinishPrefsWrites();
        MCFitIniFile prefs;
        REQUIRE_EQ(prefs.Open(MCFileSystem::SettingsToWrite(PrefsFile)), 0);
        REQUIRE_EQ(prefs.SeekBlock(PrefsBlock), 0);
        return prefs.Read<int32_t>("ScrollSpeed").value_or(int32_t{AutoScrollSpeed});
    }
}

/// <summary>
/// Port-only (Redux HD, the WIP 15 review's #6): ACCEPT closes Preferences without waiting on the disk: the settings are
/// written on a thread of their own, one save at a time, a save asked while one is written replaced by the next (the
/// latest is what lands); the game's quit waits for the last (FinishPrefsWrites). One that fails says so over the
/// screen ACCEPT shows. Release 9 wrote and flushed prefs.cfg in ACCEPT's frame (a few ms; far more on a slow disk).
/// </summary>
TEST_CASE_ISOLATED("game: ACCEPT's settings are written off the game's thread, the latest save landing, and a save "
                   "that fails says so")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    std::optional<MCHeldPrefsWrites> held(std::in_place);

    // ACCEPT with the scroll speed changed: the main menu again with the write held, on another thread.
    {
        const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
        prefs->ShowSection(MCSection::Display);
        RunFrames(SettleFrames);
        Find(*prefs, "scroll-speed").Focus();
        MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
        ClickOn(Find(*prefs, "accept"));
    }

    CheckOnMainMenu();
    const std::optional<std::thread::id> writer = held->Started();
    REQUIRE(writer.has_value());
    CHECK(*writer != std::this_thread::get_id());

    // Two more saves while it's held: the second replaces the first, which is never written; the latest lands.
    const int SecondSpeed = ScrollSpeeds[ScrollSpeeds.size() - 2];
    const int LatestSpeed = ScrollSpeeds.back();
    GScrollSpeed = SecondSpeed;
    const uint64_t second = SavePrefs();
    GScrollSpeed = LatestSpeed;
    const uint64_t latest = SavePrefs();
    CHECK(!PrefsWritten(latest).has_value());
    held->LetGo();
    FinishPrefsWrites();
    CHECK_EQ(held->Writes(), 2);
    CHECK(PrefsWritten(second) == std::optional<bool>(true));
    CHECK(PrefsWritten(latest) == std::optional<bool>(true));
    CHECK_EQ(ScrollSpeedInPrefs(), LatestSpeed);

    // A disk that takes no write: ACCEPT closes as ever, then says the settings couldn't be saved, over the main menu.
    held->Fail();
    {
        const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
        ClickOn(Find(*prefs, "accept"));
    }

    // The main menu again, the dialog over it once ACCEPT's change has ended.
    RunWhileChanging();
    CHECK(StackNow() == std::vector{MCMenuScreens::Main()});
    const auto start = std::chrono::steady_clock::now();

    while (!MCRmlDialogs::Shown() && std::chrono::steady_clock::now() - start < MostPrefsWait)
    {
        RunFrames(1);
    }

    REQUIRE(MCRmlDialogs::Shown());
    CHECK_EQ(MCRmlDialogs::Dialog()->Said().Text, std::string(MCSettingsModel::NotSavedText));
    CHECK_EQ(ScrollSpeedInPrefs(), LatestSpeed);
    MCRmlDialogs::Dialog()->PressMain();
    RunFrames(SettleFrames);
    CHECK(!MCRmlDialogs::Shown());
    CheckOnMainMenu();
    held.reset();
}

/// <summary>
/// CONTROLS: a click on a key's box waits for a key (PRESS A KEY) and takes the next one, whatever it is; a modifier let
/// go alone binds alone; Escape stops the wait without leaving Preferences; a right-click clears a box; LAPTOP sets
/// 1998's laptop keys; CANCEL leaves the player's keys as they were.
/// </summary>
TEST_CASE_ISOLATED("game: CONTROLS' boxes take the next key, a modifier alone, and a right-click clears one")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    const MCKeyBindings::MCKeyTable before = MCKeyBindings::Player();
    const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
    prefs->ShowSection(MCSection::Controls);
    RunFrames(SettleFrames);

    const auto row = std::ranges::find_if(MCKeyBindings::ControlRows(),
                                          [](const MCKeyBindings::MCControlRow& found) { return !found.IsHeading(); });
    REQUIRE(row != MCKeyBindings::ControlRows().end());
    const auto command = static_cast<size_t>(row->Command);
    const std::string boxId = std::format("key-{}", command);

    ClickOn(Find(*prefs, boxId));
    CHECK(prefs->Binding());
    MCScreenInput::RealKey(SDL_SCANCODE_K);
    CHECK(!prefs->Binding());
    CHECK_EQ(MCKeyBindings::KeyName(prefs->EditedKeys()[command]), "K");

    ClickOn(Find(*prefs, boxId));
    REQUIRE(prefs->Binding());
    MCScreenInput::RealKeyEvent(SDL_SCANCODE_LALT, true, SDL_KMOD_LALT);
    MCScreenInput::RealKeyEvent(SDL_SCANCODE_LALT, false, SDL_KMOD_NONE);
    CHECK(!prefs->Binding());
    CHECK_EQ(prefs->EditedKeys()[command], MCKeyBindings::FromKeyEvent(LeftAltScanCode, false, false, false));

    // Escape while a box waits is the wait's: Preferences stays.
    ClickOn(Find(*prefs, boxId));
    REQUIRE(prefs->Binding());
    const uint32_t kept = prefs->EditedKeys()[command];
    PressEscape();
    CHECK(!prefs->Binding());
    CHECK_EQ(prefs->EditedKeys()[command], kept);
    CHECK(MCRemadeTest::OnTop<MCPrefsScreen>() == prefs);
    CHECK(MCScreenFlow::Shown() == MCMenuScreens::Preferences());

    ClickOn(Find(*prefs, boxId), SDL_BUTTON_RIGHT);
    CHECK_EQ(prefs->EditedKeys()[command], MCKeyBindings::NoKey);

    ClickOn(Find(*prefs, "laptop"));
    CHECK(prefs->EditedKeys() == MCKeyBindings::Laptop());

    ClickOn(Find(*prefs, "cancel"));
    CheckOnMainMenu();
    CHECK(MCKeyBindings::Player() == before);
}

/// <summary>
/// HD AUDIO's ORCHESTRAL without the pack's orchestral music plays the stereo music, as ON does: the switch shows ON,
/// and the player's ORCHESTRAL stays theirs (a screen opened and cancelled, or ON picked again, leaves it) until they
/// pick another.
/// </summary>
TEST_CASE_ISOLATED("game: ORCHESTRAL without orchestral music shows as ON and stays the player's through CANCEL")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    RunWhileChanging();
    REQUIRE(!MCHdAudio::HasOrchestral());
    const MCOptionalRef<const MCSettingsModel::MCSetting> audio = MCSettingsModel::Find("hd-audio");
    REQUIRE(audio.has_value());
    GHdAudio = HdAudioOrchestral;
    CHECK_EQ(audio->get().Get(), int{HdAudioOn});

    const std::shared_ptr<MCPrefsScreen> prefs = OpenPreferences();
    CHECK_EQ(GHdAudio, int{HdAudioOrchestral});
    audio->get().Set(HdAudioOn);
    CHECK_EQ(GHdAudio, int{HdAudioOrchestral});
    ClickOn(Find(*prefs, "cancel"));
    CheckOnMainMenu();
    CHECK_EQ(GHdAudio, int{HdAudioOrchestral});

    audio->get().Set(HdAudioOff);
    CHECK_EQ(GHdAudio, int{HdAudioOff});
}

/// <summary>
/// Escape in a single player mission opens the pause over the battlefield (its interface size; nothing spilling, every
/// text readable at the recorded windows), the mission waiting behind it; Escape and RESUME go back to the battle. ALL
/// PREFERENCES opens Preferences over the battlefield with the rows a mission can't take held, saying why, and Escape
/// comes back to the pause. ABORT MISSION ends the mission as 1998's Enter while paused did: its results a loss, then
/// the same mission's briefing, the main menu under it.
/// </summary>
TEST_CASE_ISOLATED("game: Escape in a mission opens the pause; RESUME, ALL PREFERENCES and ABORT MISSION")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    StartBattle();

    PressEscape();
    REQUIRE(MCPauseScreen::Shows());
    std::shared_ptr<MCPauseScreen> pause = ThePause();
    REQUIRE(pause != nullptr);
    CHECK(GamePaused);
    CHECK_EQ(Find(*pause, "name").GetInnerRML(), "Paused");
    CHECK_EQ(Find(*pause, "leave").GetInnerRML(), "Abort mission");
    CHECK(!StepWords(Find(*pause, "scroll-speed")).empty());

    // SCREEN BRIGHTNESS between a stepper's arrows, clicked: a level each way, the first dim at the lowest, the last at
    // the highest (WIP 5's slider had none).
    Rml::Element& brightness = Find(*pause, "brightness");
    REQUIRE(brightness.GetParentNode() != nullptr);
    Rml::ElementList arrows;
    brightness.GetParentNode()->GetElementsByClassName(arrows, "arrow");
    REQUIRE_EQ(arrows.size(), size_t{2});
    const auto level = [&brightness] { return brightness.GetAttribute<int>("value", -1); };
    const int least = brightness.GetAttribute<int>("min", -1);
    const int most = brightness.GetAttribute<int>("max", -1);
    REQUIRE(least < most);
    const int startLevel = level();

    for (int click = least; click < most && level() > least; ++click)
    {
        ClickOn(*arrows.front());
    }

    CHECK(arrows.front()->IsClassSet(OffClass));
    CHECK(!arrows.back()->IsClassSet(OffClass));
    Rml::Element& number = Find(*pause, "level-brightness");
    const std::string lowest = number.GetInnerRML();
    ClickOn(*arrows.back());
    CHECK_EQ(level(), least + 1);
    CHECK_EQ(GuiSystem().GammaLevel, least + 1);
    CHECK(number.GetInnerRML() != lowest);
    CHECK(!arrows.front()->IsClassSet(OffClass));

    for (int click = least; click < most && level() < most; ++click)
    {
        ClickOn(*arrows.back());
    }

    CHECK(arrows.back()->IsClassSet(OffClass));
    ClickOn(*arrows.back());
    CHECK_EQ(level(), most);
    ClickOn(*arrows.front());
    CHECK_EQ(level(), most - 1);

    for (int click = least; click < most && level() != startLevel; ++click)
    {
        ClickOn(*(level() > startLevel ? arrows.front() : arrows.back()));
    }

    CHECK_EQ(level(), startLevel);

    const int32_t turn = Turn;
    RunFrames(SettleFrames);
    CHECK_EQ(Turn, turn);

    for (const MCWindowSize& window : FrameWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        RunFrames(SettleFrames);
        CHECK_EQ(std::format("{}x{}: {}", window.Width, window.Height, Problems(Menus().Mission())),
                 std::format("{}x{}: ", window.Width, window.Height));
        MCScreenInput::SaveWindowShot(std::format("pause_{}x{}", window.Width, window.Height));
    }

    PressEscape();
    CHECK(!MCPauseScreen::Shows());
    CHECK(!GamePaused);
    RunFrames(SettleFrames);
    CHECK(Turn > turn);

    PressEscape();
    pause = ThePause();
    REQUIRE(pause != nullptr);
    ClickOn(Find(*pause, "resume"));
    CHECK(!MCPauseScreen::Shows());
    CHECK(!GamePaused);

    // ALL PREFERENCES: over the battlefield, the pause hidden, the held rows saying why.
    PressEscape();
    pause = ThePause();
    REQUIRE(pause != nullptr);
    ClickOn(Find(*pause, "all"));
    const std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OnTop<MCPrefsScreen>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(prefs != nullptr);
    CHECK(prefs->Place() == MCPrefsScreen::MCPlace::Mission);
    CHECK(!pause->Shown());
    CHECK(GamePaused);

    prefs->ShowSection(MCSection::Display);
    RunFrames(SettleFrames);
    CHECK(Find(*prefs, "row-renderer").IsClassSet(HeldClass));
    CHECK_EQ(Find(*prefs, "line-renderer").GetInnerRML(), NotInMission);
    prefs->ShowSection(MCSection::Game);
    RunFrames(SettleFrames);
    CHECK(Find(*prefs, "row-difficulty").IsClassSet(HeldClass));
    CHECK_EQ(Find(*prefs, "line-difficulty").GetInnerRML(), BetweenMissions);

    for (const MCWindowSize& window : FrameWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));

        for (const MCSection section : {MCSection::Game, MCSection::Display})
        {
            prefs->ShowSection(section);
            RunFrames(SettleFrames);
            const std::string where =
                std::format("{}x{}, {}: ", window.Width, window.Height, MCSettingsModel::SectionName(section));
            CHECK_EQ(where + Problems(Menus().Mission()), where);
            MCScreenInput::SaveWindowShot(std::format(
                "prefs_mission_{}_{}x{}", Lower(MCSettingsModel::SectionName(section)), window.Width, window.Height));
        }
    }

    PressEscape();
    CHECK(MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission) == pause);
    CHECK(pause->Shown());
    CHECK(GamePaused);

    // ABORT MISSION: the results as a loss, then the mission's briefing again (REPLAY), the main menu under it.
    ClickOn(Find(*pause, "leave"));
    CHECK(!MCPauseScreen::Shows());
    CHECK(!GamePaused);

    for (int32_t frame = 0; frame < MostFrames && Mission()->State != MCMissionState::Results; frame++)
    {
        MCTestGame::RunFrame(FrameSeconds);
    }

    REQUIRE(Mission()->State == MCMissionState::Results);
    CHECK(ScenarioResult <= MostLostResult);
    RunWhileChanging();
    Mission()->LeaveResults();
    RunWhileChanging();
    REQUIRE(GlobalLog() != nullptr);
    CHECK(MCMenuScreens::CampaignOn(MCMenuScreens::MCCampaignPage::Briefing));
    CHECK_EQ(GlobalLog()->CurrentMission, 0);
    const std::vector<MCScreenId> landed = {MCMenuScreens::Main(), MCMenuScreens::Campaign()};
    CHECK(StackNow() == landed);
    CHECK_EQ(MCScreenFlow::Unrouted(), 0u);
    CHECK(!Menus().Mission().Showing());
}

/// <summary>
/// A key changed in CONTROLS over the battlefield (Escape, ALL PREFERENCES, CONTROLS, ACCEPT) works as the battle
/// resumes: the battle's own copy of the keys, taken as the mission starts, is taken again as Preferences keeps them.
/// </summary>
TEST_CASE_ISOLATED("game: a key changed from the pause works as the battle resumes")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    StartBattle();
    PressEscape();
    const std::shared_ptr<MCPauseScreen> pause = ThePause();
    REQUIRE(pause != nullptr);
    ClickOn(Find(*pause, "all"));
    const std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OnTop<MCPrefsScreen>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(prefs != nullptr);
    prefs->ShowSection(MCSection::Controls);
    RunFrames(SettleFrames);

    const auto row = std::ranges::find_if(MCKeyBindings::ControlRows(),
                                          [](const MCKeyBindings::MCControlRow& found) { return !found.IsHeading(); });
    REQUIRE(row != MCKeyBindings::ControlRows().end());
    const auto command = static_cast<size_t>(row->Command);
    ClickOn(Find(*prefs, std::format("key-{}", command)));
    REQUIRE(prefs->Binding());
    MCScreenInput::RealKey(SDL_SCANCODE_K);
    const uint32_t changed = prefs->EditedKeys()[command];
    CHECK_EQ(MCKeyBindings::KeyName(changed), "K");
    const std::shared_ptr<MCTacticalInterface> tactical = TacticalInterface();
    REQUIRE(tactical != nullptr);
    REQUIRE(tactical->Key(row->Command) != changed);

    ClickOn(Find(*prefs, "accept"));
    RunFrames(SettleFrames);
    REQUIRE(ThePause() == pause);
    ClickOn(Find(*pause, "resume"));
    CHECK(!MCPauseScreen::Shows());
    CHECK(!GamePaused);
    CHECK_EQ(tactical->Key(row->Command), changed);
}

/// <summary>
/// A match's pause (MCPauseScreen for multiplayer, made as Escape in a match makes it): MENU, the battle playing on
/// behind it; LEAVE MATCH asks "Exit multiplayer?" first, CANCEL (Escape) keeps the pause, EXIT leaves the match as
/// 1998's box did (the mission ends with the leaver's result).
/// </summary>
TEST_CASE_ISOLATED("game: a match's pause: the battle goes on, and LEAVE MATCH asks first")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    StartBattle();
    const MCGuiHandle<MCPauseScreen> pause = MCRmlFlow::Menus().Mission().CreateChild<MCPauseScreen>(
        [](MCPauseScreen& made) { made.Back = [&made] { made.Resume(); }; }, true);
    REQUIRE(pause->Open().has_value());
    const std::shared_ptr<MCPauseScreen> shown = pause.Lock();
    REQUIRE(shown != nullptr);
    RunFrames(SettleFrames);
    CHECK_EQ(Find(*shown, "name").GetInnerRML(), "Menu");
    CHECK_EQ(Find(*shown, "leave").GetInnerRML(), "Leave match");
    CHECK(!GamePaused);
    const int32_t turn = Turn;
    RunFrames(SettleFrames);
    CHECK(Turn > turn);

    for (const MCWindowSize& window : FrameWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        RunFrames(SettleFrames);
        CHECK_EQ(std::format("{}x{}: {}", window.Width, window.Height, Problems(Menus().Mission())),
                 std::format("{}x{}: ", window.Width, window.Height));
        MCScreenInput::SaveWindowShot(std::format("pause_mp_{}x{}", window.Width, window.Height));
    }

    ClickOn(Find(*shown, "leave"));
    std::shared_ptr<MCQuestionWindow> question = MCRemadeTest::OnTop<MCQuestionWindow>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(question != nullptr);
    CHECK_EQ(Find(*question, "heading").GetInnerRML(), "Exit multiplayer?");
    CHECK_EQ(Find(*question, "yes").GetInnerRML(), "Exit");
    CHECK(Find(*question, "eyebrow").IsClassSet(HiddenClass));
    PressEscape();
    CHECK(MCRemadeTest::OnTop<MCPauseScreen>(MCRemadeTest::MCLayer::Mission) == shown);
    CHECK_EQ(Mission()->EndScenarioRequested, 0);

    ClickOn(Find(*shown, "leave"));
    question = MCRemadeTest::OnTop<MCQuestionWindow>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(question != nullptr);
    ClickOn(Find(*question, "yes"));
    // The pause and its question gone (the match's remade results may come up on the layer as it ends).
    CHECK(!shown->Shown());
    CHECK(MCRemadeTest::OnTop<MCQuestionWindow>(MCRemadeTest::MCLayer::Mission) == nullptr);
    CHECK_EQ(Mission()->EndScenarioRequested, -1);
    CHECK_EQ(ScenarioResult, LeftMatchResult);
}

/// <summary>
/// A match that ends while something is open over its pause: Preferences' changes, not yet accepted, are put back and
/// never kept (the pause's own quick change is), and LEAVE MATCH's question goes with the pause, so nothing holds the
/// keys over the results.
/// </summary>
TEST_CASE_ISOLATED("game: a match that ends under its pause keeps the pause's change, not Preferences', and leaves "
                   "no window")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    StartBattle();
    MCRmlMenus& menus = MCRmlFlow::Menus();
    const auto openMatchPause = [&menus]
    {
        const MCGuiHandle<MCPauseScreen> made = menus.Mission().CreateChild<MCPauseScreen>(
            [](MCPauseScreen& pause) { pause.Back = [&pause] { pause.Resume(); }; }, true);
        REQUIRE(made->Open().has_value());
        RunFrames(SettleFrames);
        return made.Lock();
    };

    // The pause's scroll speed changed (kept as it closes), then Preferences' changed again, not accepted.
    std::shared_ptr<MCPauseScreen> pause = openMatchPause();
    REQUIRE(pause != nullptr);
    Find(*pause, "scroll-speed").Focus();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    const int quick = GScrollSpeed;
    ClickOn(Find(*pause, "all"));
    const std::shared_ptr<MCPrefsScreen> prefs = MCRemadeTest::OnTop<MCPrefsScreen>(MCRemadeTest::MCLayer::Mission);
    REQUIRE(prefs != nullptr);
    prefs->ShowSection(MCSection::Display);
    RunFrames(SettleFrames);
    Find(*prefs, "scroll-speed").Focus();
    MCScreenInput::RealKey(SDL_SCANCODE_RIGHT);
    CHECK(GScrollSpeed != quick);

    // The match ends: MissionEnding resumes the pause it opened (this test opens a match's pause itself).
    pause->Resume();
    RunFrames(SettleFrames);
    CHECK(!Menus().Mission().Showing());
    CHECK_EQ(GScrollSpeed, quick);
    {
        MCFitIniFile kept;
        REQUIRE_EQ(kept.Open(MCFileSystem::ToUtf8(MCTestGame::PrefsPath())), 0);
        ReadPreferences(kept);
    }

    CHECK_EQ(GScrollSpeed, quick);

    // LEAVE MATCH's question up as the match ends: it goes with the pause.
    pause = openMatchPause();
    REQUIRE(pause != nullptr);
    ClickOn(Find(*pause, "leave"));
    REQUIRE(MCRemadeTest::OnTop<MCQuestionWindow>(MCRemadeTest::MCLayer::Mission) != nullptr);
    pause->Resume();
    RunFrames(SettleFrames);
    CHECK(!Menus().Mission().Showing());
}

namespace
{
    using TouchpadClock = MCTouchpadNotice::Clock;

    /// <summary>What the touchpad's driver leaves for a click it dropped with a key held: its press's and release's packets.</summary>
    void DroppedClick(TouchpadClock::time_point at = TouchpadClock::now())
    {
        constexpr auto PressToRelease = std::chrono::milliseconds(110);
        MCTouchpadNotice::EmptyPacket(at);
        MCTouchpadNotice::EmptyPacket(at + PressToRelease);
    }

    /// <summary>PREFS' "TouchpadNoticeSeen" as written.</summary>
    bool NoticeSeenInPrefs()
    {
        FinishPrefsWrites();
        MCFitIniFile prefs;
        REQUIRE_EQ(prefs.Open(MCFileSystem::SettingsToWrite(PrefsFile)), 0);
        REQUIRE_EQ(prefs.SeekBlock("MechCommander"), 0);
        return prefs.Read<bool>("TouchpadNoticeSeen").value_or(MCPrefsDefaults::TouchpadNoticeSeen);
    }
}

/// <summary>
/// The touchpad's empty packets (iface/MCTouchpadNotice.h): a press's and its release's within a second are a click
/// swallowed; one alone, or two a second apart, aren't; the pair taken, the next packet starts anew.
/// </summary>
TEST_CASE("touchpad notice: two empty packets with a key held within a second are a click swallowed")
{
    using namespace std::chrono_literals;
    MCTouchpadNotice::MCSwallowedClicks clicks;
    const TouchpadClock::time_point start = TouchpadClock::now();

    clicks.EmptyPacket(start);
    CHECK(!clicks.Waiting());
    CHECK(!clicks.Take().has_value());

    // Past the second: a press of its own, then its release (the HP's 110 ms).
    const TouchpadClock::time_point press = start + MCTouchpadNotice::PairWithin + 1ms;
    clicks.EmptyPacket(press);
    CHECK(!clicks.Waiting());
    clicks.EmptyPacket(press + 110ms);
    REQUIRE(clicks.Waiting());
    CHECK(clicks.Take() == press + 110ms);
    CHECK(!clicks.Waiting());

    clicks.EmptyPacket(press + 200ms);
    CHECK(!clicks.Waiting());
}

/// <summary>
/// A click the touchpad dropped in a battle shows the notice once, over the battlefield, suggesting palm rejection
/// turned down or a mouse: single player waits under it until OK, PREFS keeps that it was seen, and no dropped click
/// shows it again. A single empty packet shows nothing.
/// </summary>
TEST_CASE_ISOLATED("game: a click the touchpad dropped shows its notice once over the battle, which waits until OK")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    // Never seen (the worker's PREFS may hold an earlier test's).
    TouchpadNoticeSeen = false;
    StartBattle();
    REQUIRE(!GamePaused);

    MCTouchpadNotice::EmptyPacket(TouchpadClock::now());
    RunFrames(SettleFrames);
    CHECK(!MCRmlDialogs::Shown());

    MCTouchpadNotice::EmptyPacket(TouchpadClock::now());
    RunFrames(SettleFrames);
    REQUIRE(MCTouchpadNotice::Shows());
    REQUIRE(MCRmlDialogs::Shown());
    CHECK_EQ(MCRmlDialogs::Dialog(MCRmlFlow::MCOn::Mission)->Said().Text, std::string(MCTouchpadNotice::Text));
    CHECK_EQ(MCRmlDialogs::Dialog(MCRmlFlow::MCOn::Mission)->Said().Eyebrow, std::string(MCTouchpadNotice::Eyebrow));
    CHECK(GamePaused);
    CHECK(TouchpadNoticeSeen);
    CHECK(NoticeSeenInPrefs());
    const int32_t turn = Turn;
    RunFrames(SettleFrames);
    CHECK_EQ(Turn, turn);

    // Space still held from Space + click: its repeats never press OK, which has the focus (RmlUi presses the focused
    // button on Space as on Enter).
    for (int repeat = 0; repeat < HeldKeyRepeats; ++repeat)
    {
        MCScreenInput::SendKeyEvent(SDL_SCANCODE_SPACE, true, SDL_KMOD_NONE, true);
        RunFrames(1);
    }

    MCScreenInput::RealKeyEvent(SDL_SCANCODE_SPACE, false, SDL_KMOD_NONE);
    RunFrames(SettleFrames);
    CHECK(MCRmlDialogs::Shown());
    CHECK(MCTouchpadNotice::Shows());

    // Laid out with nothing spilling or cut at the recorded frames' windows (saved with --shots).
    for (const MCWindowSize& window : FrameWindows)
    {
        REQUIRE(SetWindowPixels(window.Width, window.Height));
        RunFrames(SettleFrames);
        CHECK_EQ(std::format("{}x{}: {}", window.Width, window.Height, Problems(Menus().Mission())),
                 std::format("{}x{}: ", window.Width, window.Height));
        MCScreenInput::SaveWindowShot(std::format("touchpad_notice_{}x{}", window.Width, window.Height));
    }

    MCRmlDialogs::Dialog(MCRmlFlow::MCOn::Mission)->PressMain();
    RunFrames(SettleFrames);
    CHECK(!MCRmlDialogs::Shown());
    CHECK(!MCTouchpadNotice::Shows());
    CHECK(!GamePaused);
    CHECK(Turn > turn);

    DroppedClick();
    RunFrames(SettleFrames);
    CHECK(!MCRmlDialogs::Shown());
    CHECK(!GamePaused);
}

/// <summary>
/// A click dropped while the pause shows waits for it to close, then the notice shows; one dropped longer ago than
/// MCTouchpadNotice::SayWithin is let go.
/// </summary>
TEST_CASE_ISOLATED("game: the touchpad notice waits for the pause, and lets an old dropped click go")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const MCTestGame::KeepPrefs keptPrefs;
    const MCTestGame::SaveGameCleanup saves;
    TouchpadNoticeSeen = false;
    StartBattle();

    // Long ago: let go.
    DroppedClick(TouchpadClock::now() - MCTouchpadNotice::SayWithin - std::chrono::seconds(1));
    RunFrames(SettleFrames);
    CHECK(!MCRmlDialogs::Shown());
    CHECK(!TouchpadNoticeSeen);

    PressEscape();
    REQUIRE(MCPauseScreen::Shows());
    DroppedClick();
    RunFrames(SettleFrames);
    CHECK(!MCTouchpadNotice::Shows());

    ClickOn(Find(*ThePause(), "resume"));
    RunFrames(SettleFrames);
    REQUIRE(MCTouchpadNotice::Shows());
    CHECK_EQ(MCRmlDialogs::Dialog(MCRmlFlow::MCOn::Mission)->Said().Text, std::string(MCTouchpadNotice::Text));
    CHECK(GamePaused);
    MCRmlDialogs::Dialog(MCRmlFlow::MCOn::Mission)->PressMain();
    RunFrames(SettleFrames);
    CHECK(!GamePaused);
}
