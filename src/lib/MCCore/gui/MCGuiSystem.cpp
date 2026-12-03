#include "stdafx.h"
#include "gui/MCGuiSystem.h"
#include "color/MCPalette.h"
#include "engine/MCFont.h"
#include "gameos/MCSoundRenderer.h"
#include "gui/MCGuiConsole.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiInput.h"
#include "gui/MCGuiStartup.h"
#include "gui/MCHardwareCursor.h"
#include "gui/MCScreenChange.h"
#include "gui/MCScreenFlow.h"
#include "gui/MCGuiSmackerWindow.h"
#include "gui/MCUpdateDisplay.h"
#include "ui/MCRmlFlow.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCPacketFile.h"
#include "main/MCBenchmark.h"
#include "main/MCGamePaths.h"
#include "logistics/MCMissionLogisticsBridge.h"
#include "main/MCGameContext.h"
#include "main/MCGameSession.h"
#include "main/MCSystemConfig.h"
#include "main/MCTelemetry.h"
#include "main/MCUpdater.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "platform/MCDisplay.h"
#include "platform/MCFileSystem.h"
#include "platform/MCSharpPictures.h"
#include "platform/MCFrameLog.h"
#include "platform/MCInput.h"
#include "platform/MCRenderer.h"
#include "platform/MCSmacker.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCWeather.h"
#include "sprite/MCWeatherPace.h"
#include "vfx/MCVfxFunctions.h"
#include "sprite/MCShapeFile.h"
// Scratch probe (perf-2c targets, SCRATCH): the match played by itself and its frames timed.
#include "ai/MCTacticalOrder.h"
#include "camera/MCCamera.h"
#include "gui/MCGuiGlobals.h"
#include "iface/MCCommandParser.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCLogisticsTabs.h"
#include "main/MCLogPart.h"
#include "network/MCMatchFeatures.h"
#include "object/MCForces.h"
#include "object/MCMover.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include <fstream>
#include <map>

namespace
{
    /// <summary>A font for <see cref="MCGuiSystem::Start"/>; an empty file gives a font without letters.</summary>
    std::shared_ptr<MCGuiFont> LoadFont(std::string_view fileName)
    {
        std::expected<std::unique_ptr<MCGuiFont>, std::string> font = MCGuiFont::Create(fileName);
        return font ? std::shared_ptr<MCGuiFont>(std::move(*font)) : std::make_shared<MCGuiFont>();
    }

    /// <summary>Port-only: the window's screen as the frame log last noted it.</summary>
    std::string FrameLogScreen;

    /// <summary>Port-only: the refresh rate (Hz) of the screen <paramref name="display"/>'s window is on; 0 when not known.</summary>
    double RefreshOf(const MCDisplay& display)
    {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(&display.Window()));
        return mode != nullptr ? mode->refresh_rate : 0.0;
    }

    /// <summary>Port-only: <paramref name="display"/>'s window, its screen and how it's drawn (DisplayDescription).</summary>
    std::string Describe(const MCDisplay& display)
    {
        SDL_Window* window = &display.Window();
        int width = 0;
        int height = 0;
        SDL_GetWindowSizeInPixels(window, &width, &height);
        const bool fullScreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
        return std::format("{}x{} pixels at {:.2f} Hz, {}, vsync {}, {}", width, height, RefreshOf(display),
                           fullScreen ? "full screen" : "in a window", GVSync ? "on" : "off", display.RendererName());
    }

    /// <summary>
    /// Port-only: the refresh rate (Hz) of the screen <paramref name="display"/>'s window is on, for the frame log
    /// (MCFrameLog::NextFrame), and a note when the window, its screen or how it's drawn changed, so a log says what
    /// it ran on and a hitch at a change shows beside it.
    /// </summary>
    double FrameLogRefresh(const MCDisplay& display)
    {
        if (std::string screen = std::format("display: {}", Describe(display)); screen != FrameLogScreen)
        {
            MCFrameLog::Note(screen);
            FrameLogScreen = std::move(screen);
        }

        return RefreshOf(display);
    }

    /// <summary>
    /// Port-only: while the screen isn't holding the frames (MCScreenPacing), holds the frame started at PerfStartTime
    /// to the share of a refresh <paramref name="display"/>'s presenter asks, showing the frame presented ahead first;
    /// nothing while it is, or once the frame has taken that long.
    /// </summary>
    void HoldUnheldFrame(MCDisplay& display)
    {
        const double holdMs = display.Presenter().HoldFrameMs();
        const auto spentMs = []
        {
            return static_cast<double>(MCPort::PerformanceCounter() - PerfStartTime) * 1000.0 /
                   static_cast<double>(CountsPerSecond);
        };

        if (holdMs <= 0.0 || CountsPerSecond <= 0 || spentMs() >= holdMs)
        {
            return;
        }

        MCFrameLog::Scope part("hold");
        display.ShowPresented();

        if (const double leftMs = holdMs - spentMs(); leftMs > 0.0)
        {
            SDL_DelayPrecise(static_cast<uint64_t>(leftMs * 1e6));
        }
    }
}

auto DisplayDescription() -> std::string
{
    const std::shared_ptr<MCDisplay> display = HasGuiSystem() ? GuiSystem().Display() : nullptr;
    return display != nullptr ? Describe(*display) : "no display";
}

auto GuiSystem() -> MCGuiSystem&
{
    // The context's slot keeps the system: the reference outlives this pin.
    const std::shared_ptr<MCGuiSystem> gui = MCGameContext::Current().GuiSystem();
    SDL_assert(gui != nullptr);
    return *gui;
}

auto HasGuiSystem() -> bool
{
    return MCGameContext::Current().GuiSystem() != nullptr;
}

auto GpuFellBack() -> bool
{
    if (!HasGuiSystem() || GRenderer != static_cast<int>(MCRendererKind::Vulkan))
    {
        return false;
    }

    const std::shared_ptr<MCDisplay> display = GuiSystem().Display();
    return display != nullptr && display->RendererKind() != MCRendererKind::Vulkan;
}

auto ScreenWindow() -> std::shared_ptr<MCGuiObject>
{
    return HasGuiSystem() ? GuiSystem().Screen.Pin() : nullptr;
}

auto ScreenPort() -> std::shared_ptr<MCGuiPort>
{
    return HasGuiSystem() ? GuiSystem().ScreenPixels : nullptr;
}

auto LineFont() -> std::shared_ptr<MCFont>
{
    return HasGuiSystem() ? GuiSystem().EngineFont : nullptr;
}

MCGuiSystem::MCGuiSystem()
{
    MouseTrackerCallback->SetExec(CheckMouse);
}

MCGuiSystem::~MCGuiSystem()
{
    Session.reset();
    CloseRetired();
    CloseGuiObject(Console);
    CloseGuiObject(SmackerWindow);
    Screen.reset();
    TimerManager.reset();
    FreeFonts();

    // No text field outlives the GUI.
    MCInput::SetTextInput(false);
}

auto MCGuiSystem::Width() -> int32_t
{
    return ScreenWidth;
}

auto MCGuiSystem::Height() -> int32_t
{
    return ScreenHeight;
}

auto MCGuiSystem::SetScrollRect() -> void
{
    ScrollRect.left = 1;
    ScrollRect.right = Width() - 4;
    ScrollRect.top = 1;
    ScrollRect.bottom = Height() - 4;
}

auto MCGuiSystem::MakeScreen(int32_t width, int32_t height) -> void
{
    ScreenPixels = std::make_shared<MCGuiPort>();
    ScreenPixels->InitScreen(width, height);
    Screen = MCGuiRef<MCGuiObject>::Make();
    Screen->Init(0, 0, ScreenWidth, ScreenHeight, {});
    Screen->SetDepth(-100);
    Screen->ObjectType = 1;
}

auto MCGuiSystem::LoadFonts() -> void
{
    // Row = colour, column = small, medium, large (see Fonts).
    struct FontFile
    {
        std::reference_wrapper<std::shared_ptr<MCGuiFont>> Global;
        int32_t Color;
        int32_t Size;
        std::string_view Name;
    };

    static const std::array<FontFile, 26> files = {{
        {BlackFont, 0, 0, "blkfnt.fnt"},       {RedFont, 1, 0, "red.fnt"},
        {YellowFont, 2, 0, "yellow.fnt"},      {GreenFont, 3, 0, "green.fnt"},
        {BlueFont, 4, 0, "blue.fnt"},          {GreyFont, 5, 0, "gryfnt.fnt"},
        {WhiteFont, 6, 0, "white.fnt"},        {DimFont, 7, 0, "dim.fnt"},
        {YellowDropFont, 8, 0, "yelldrp.fnt"}, {BlueDropFont, 9, 0, "bluedrp.fnt"},
        {MedBlackFont, 0, 1, "blkfnt10.fnt"},  {MedRedFont, 1, 1, "red10.fnt"},
        {MedYellowFont, 2, 1, "yellow10.fnt"}, {MedGreenFont, 3, 1, "green10.fnt"},
        {MedBlueFont, 4, 1, "blue10.fnt"},     {MedGreyFont, 5, 1, "gryfnt10.fnt"},
        {MedWhiteFont, 6, 1, "white10.fnt"},   {MedDimFont, 7, 1, "dim10.fnt"},
        {LgBlackFont, 0, 2, "blkfnt12.fnt"},   {LgRedFont, 1, 2, "red12.fnt"},
        {LgYellowFont, 2, 2, "yellow12.fnt"},  {LgGreenFont, 3, 2, "green12.fnt"},
        {LgBlueFont, 4, 2, "blue12.fnt"},      {LgGreyFont, 5, 2, "gryfnt12.fnt"},
        {LgWhiteFont, 6, 2, "white12.fnt"},    {LgDimFont, 7, 2, "dim12.fnt"},
    }};

    for (const FontFile& file : files)
    {
        _Fonts.push_back(LoadFont(file.Name));
        file.Global.get() = _Fonts.back();
        Fonts[file.Color][file.Size] = _Fonts.back();
    }

    // The drop fonts have no medium size (the small ones serve) and no large one (the original's table held null
    // there, which drew nothing: a font without letters).
    Fonts[8][1] = YellowDropFont;
    Fonts[9][1] = BlueDropFont;
    _Fonts.push_back(std::make_shared<MCGuiFont>());
    Fonts[8][2] = _Fonts.back();
    Fonts[9][2] = _Fonts.back();
    SystemFont = GreyFont;
}

auto MCGuiSystem::MakeFontsAhead() const -> void
{
    if (_Display == nullptr || !_Display->SharpScreen())
    {
        return;
    }

    // Each font once (the drop fonts serve two sizes).
    std::set<const MCGuiFont*> fonts;

    for (const std::array<std::shared_ptr<MCGuiFont>, 3>& sizes : Fonts)
    {
        for (const std::shared_ptr<MCGuiFont>& font : sizes)
        {
            if (font != nullptr && !font->FontData.Empty() && fonts.insert(font.get()).second)
            {
                MCSharpPictures::MakeFont(font->FontData.Bytes());
            }
        }
    }
}

auto MCGuiSystem::ReadMenuSetAhead() const -> void
{
    if (_Display != nullptr && _Display->SharpScreen())
    {
        MCHdArt::ReadMenuSetAhead();
    }
}

auto MCGuiSystem::FreeFonts() -> void
{
    for (std::shared_ptr<MCGuiFont>& global :
         {std::ref(SystemFont),  std::ref(BlackFont),      std::ref(GreyFont),      std::ref(WhiteFont),
          std::ref(RedFont),     std::ref(GreenFont),      std::ref(BlueFont),      std::ref(DimFont),
          std::ref(YellowFont),  std::ref(YellowDropFont), std::ref(BlueDropFont),  std::ref(MedBlackFont),
          std::ref(MedGreyFont), std::ref(MedWhiteFont),   std::ref(MedRedFont),    std::ref(MedGreenFont),
          std::ref(MedBlueFont), std::ref(MedDimFont),     std::ref(MedYellowFont), std::ref(LgBlackFont),
          std::ref(LgGreyFont),  std::ref(LgWhiteFont),    std::ref(LgRedFont),     std::ref(LgGreenFont),
          std::ref(LgBlueFont),  std::ref(LgDimFont),      std::ref(LgYellowFont)})
    {
        global.reset();
    }

    Fonts = {};
    _Fonts.clear();
}

auto MCGuiSystem::LoadCursors() -> void
{
    _CursorShapes = {};
    MCPacketFile cursorFile;

    if (cursorFile.Open(GamePath(SpritePath, "cursors", ".pak")) != 0 &&
        cursorFile.Open(GamePath(CDspritePath, "cursors", ".pak")) != 0)
    {
        Fatal(0, "Cannot find cursors.pak file");
    }

    const int32_t numCursors = cursorFile.GetNumPackets();

    if (numCursors >= static_cast<int32_t>(_CursorShapes.size()))
    {
        Fatal(-1, " Too Many cursor Shapes ");
    }

    for (int32_t i = 0; i < numCursors; i++)
    {
        cursorFile.SeekPacket(i);
        const auto size = static_cast<uint32_t>(cursorFile.GetPacketSize());
        _CursorShapes[static_cast<size_t>(i)] = MCRegisteredBlock(size, MCDataKind::Shapes);

        // An empty packet still fails, as it did when the system heap's malloc(0) returned null.
        if (_CursorShapes[static_cast<size_t>(i)].Empty())
        {
            Fatal(-1, " no RAM for cursors ");
        }

        MCShapeFile::ReadPacket(cursorFile, i, _CursorShapes[static_cast<size_t>(i)].Bytes());
    }

    cursorFile.Close();
    MCHardwareCursorPreload(_CursorShapes);
}

auto MCGuiSystem::Start(std::string_view commandLine, int16_t screenWidth, int16_t screenHeight) -> int
{
    // The window is named after the port, not the string table's title (string 0x283).
#ifdef _DEBUG
    AppName = "MechCommander Redux (Debug)";
#else
    AppName = "MechCommander Redux";
#endif
    WindowTitle = AppName;

    // The original gave up when another copy was running (a window of class "MCX", or the "MCX" file mapping),
    // registered the window class, and checked for a Pentium with CPUID; none of that applies.
    DisplayWidth = screenWidth;
    DisplayHeight = screenHeight;
    SystemInit();
    const int32_t width = static_cast<int16_t>(DisplayWidth);
    const int32_t height = static_cast<int16_t>(DisplayHeight);
    ScreenWidth = width;
    ScreenHeight = height;
    _Callbacks.clear();
    ParseCommandLine(commandLine);

    // The window is the display's, made by OpenDisplay below; the original made it here. Messages reach WindowProc
    // through the platform layer.
    MCInput::SetWindowProc(WindowProc);
    LoadFonts();

    // The engine's line font; without its file it has no letters (the original ignored the failure too).
    std::expected<std::unique_ptr<MCFont>, std::string> lineFont = MCFont::Create("font");
    EngineFont = lineFont ? std::shared_ptr<MCFont>(std::move(*lineFont)) : std::make_shared<MCFont>();

    std::expected<std::unique_ptr<MCPalette>, std::string> palette = MCPalette::Create("palette");

    if (!palette)
    {
        Fatal(0, std::format(" Unable to initialize game palette: {} ", palette.error()));
    }

    MCGameContext::Current().SetPalette(std::move(*palette));
    InitAlphaLookup(GamePalette().Colors());

    ArtFile = std::make_unique<MCPacketFile>();

    if (ArtFile->Open(GamePath(ArtPath, "art", ".pak")) != 0)
    {
        Fatal(0, "Error opening art file");
    }

    // Port-only (the workspace's SPEC-first-use.md): the interface's numbered pictures held (265 KB), so those a screen
    // shows in play (a unit icon's wounded and dead pilot) read nothing.
    ArtFile->HoldAllPackets();

    OpenDisplay();
    // Port-only: the fonts' sharp glyphs made from now, the boot their time.
    MakeFontsAhead();
    LoadCursors();
    // Port-only: the screens' HD pictures read from now, after the cursors' (which the boot waits for).
    ReadMenuSetAhead();
    MCInput::ShowCursor(false);
    CursorShape = -1;
    MouseTimerInit();

    // The screen port is sized as asked; ALockScreen gives it the display's size and pixels.
    MakeScreen(width, height);
    GamePalette().Activate();
    CountsPerSecond = MCPort::PerformanceFrequency();
    UpdateDisplay(false, false, 0, false, 0);
    AUnlockScreen();

    TimerManager = std::make_unique<MCGuiTimerManager>();
    MCGameContext::Current().SetTacticalInterface(std::make_unique<MCTacticalInterface>());
    TacticalInterface()->Init();

    Session = std::make_unique<MCGameSession>();
    SetScrollRect();
    CursorHidden = false;
    SetCurrentCursor(static_cast<MCCursorType>(0));
    SetCursorVisible(false);
    AddCallback(MouseTrackerCallback);
    return 0;
}

auto MCGuiSystem::Stop() -> void
{
    DestroyAllFitFiles(SaveTempPath);
    // The temp folder is this process's own (temp\<pid>\, see SystemInit): it goes with its files.
    MCFileSystem::RemoveDirectory(SaveTempPath);
    RemoveCallback(*MouseTrackerCallback);

    if (Mission() != nullptr)
    {
        // Port fix: a results screen still up ends its scenario as it closes, which ends a launcher's game still in
        // its match (KillTheGame). The original's KillTheGame left the process there; the port's throw would find no
        // catch past RunGame's run (std::terminate). The game is ending already: the rest of the stop goes on.
        // Port-only: with no fade into the logistics it goes back to (CanFade).
        _Stopping = true;

        try
        {
            Mission()->CloseResultsScreen();
        }
        catch (const MCGameQuit& quit)
        {
            SDL_Log("GuiSystem: the results screen's close ended the game (code %d) as it stopped", quit.ExitCode);
        }

        _Stopping = false;
    }

    Session.reset();

    if (MultiPlayer() != nullptr)
    {
        MCGameContext::Current().SetMultiPlayer(nullptr);
    }

    MouseTimerKill();
    MCSoundRenderer::Uninstall();
    MCInput::ShowCursor(true);
    CloseDisplay();
    MCInput::ClipCursor(std::nullopt);
    SetCurrentObject({});
    StartupPakFile.clear();
    MCGameContext::Current().SetTacticalInterface(nullptr);

    // The screen's last windows (the original left a version box or a movie window still open to its assert).
    CloseRetired();
    CloseGuiObject(Console);

    if (SmackerWindow != nullptr)
    {
        CloseMovie();
    }

    Screen.reset();
    ScreenPixels.reset();
    MCGameContext::Current().SetPalette(nullptr);
    ArtFile.reset();
    FreeFonts();
    EngineFont.reset();
    TimerManager.reset();

    // The cursor shapes went with the system heap in the original.
    _CursorShapes = {};
}

auto MCGuiSystem::StartSmackerMovie(std::string_view fileName) -> int32_t
{
    std::unique_ptr<MCSmackTag> movie = SmackOpen(std::string(fileName).c_str(), 0xfe000, -1);

    if (movie == nullptr)
    {
        return static_cast<int32_t>(0xddddd002);
    }

    // A window of the movie's size, centred on the screen.
    const int32_t movieWidth = movie->Player->Width();
    const int32_t movieHeight = movie->Player->Height();
    auto window = ScreenWindow()->TryCreateChild<MCGuiSmackerWindow>(
        [&](MCGuiSmackerWindow& made)
        {
            MCGuiObject& windowObject = made;
            int32_t result = windowObject.Init(static_cast<int32_t>(static_cast<uint32_t>(Width() - movieWidth) >> 1),
                                               static_cast<int32_t>(static_cast<uint32_t>(Height() - movieHeight) >> 1),
                                               movieWidth, movieHeight, "Movie Time");

            if (result != 0)
            {
                return result;
            }

            result = made.StartSmackerMovie(std::move(movie), true);

            if (result != 0)
            {
                return result;
            }

            made.SetDepth(100);
            return 0;
        });

    if (!window)
    {
        return window.error();
    }

    SmackerWindow = *window;
    SmackerWindow->Draw();
    return 0;
}

auto MCGuiSystem::CloseMovie() -> void
{
    if (SmackerWindow != nullptr)
    {
        SmackerWindow->EndSmackerMovie();
        SmackerWindow.reset();
    }
}

namespace
{
    /// <summary>The counts the original took for a frame that took none (1e-4 as a float).</summary>
    constexpr double NoFrameCounts = 9.999999747378752e-05;
}

double MCFrameCounts(int64_t start, int64_t stop)
{
    // OB-062 (fixed): the original split the counters in 32-bit halves, took the low halves' difference as a signed
    // 32-bit number (which carries already) and added the high halves' difference times 2^32 on top, so a frame across
    // a carry into the high half counted 2^32 too many: it read as longer than 0.25 s and was clamped to that, the world
    // moving a quarter second in one frame. On a 24 MHz counter (Apple silicon's) that was once every 179 s; on Windows'
    // 10 MHz, every 7 minutes.
    const auto counts = static_cast<double>(stop - start);
    return counts == 0.0 ? NoFrameCounts : counts;
}

auto MCGuiSystem::RunFrameCallbacks(bool includeAdded) -> void
{
    CloseRetired();

    // The original's array: a callback removed while they run shifts the later ones down (the next one waits a frame),
    // and the slots past the end read null.
    const size_t count = _Callbacks.size();
    // Port-only (SPEC-menus.md's stages 1 and 2): a change of screen's work for the frame, before its logic; a callback
    // it adds runs from the next frame, as one added by a callback.
    MCScreenChange::Tend();
    MCScreenFlow::Tend();
    // Port-only (SPEC-menus.md, the remade screens): the screens shown, their lists kept up and their jobs moved along.
    MCRmlFlow::Tend();
    // Port-only (SPEC-menus.md, "In the room"): a host's goodbye to its room, which goes on after its game has gone (a
    // way back to the main menu drops it): every frame, with a game or none.
    MCSessionManager::PumpGoodbye();

    for (size_t i = 0; i < (includeAdded ? _Callbacks.size() : count); i++)
    {
        if (i < _Callbacks.size())
        {
            MCGuiCallback::Run(_Callbacks[i]);
        }
    }
}

// Scratch probe (perf-2c targets, SCRATCH, never merged): see the workspace's perf-2c-targets/probe_app.py.
double MCProbeThreadCpuMs();
// platform/MCVulkanPresenter.cpp: the game thread's waits for the GPU and the swapchain (present.acquire), in all.
extern double MCProbeGpuWaitMs;
// The same file: the game thread's waits for the render thread (present.wait), in all.
extern double MCProbeRenderWaitMs;
// platform/MCInput.cpp: the mouse moves and the presses the hold kept from the game, in all.
extern int64_t MCProbeHeldMoves;
extern int64_t MCProbeHeldPresses;

namespace MCProbeApp
{
    using Clock = std::chrono::steady_clock;

    struct MCFrameRow
    {
        float Second;
        float WallMs;
        float CpuMs;
        int32_t Shots;
        double StartMs;
        float GpuWaitMs;
        float RenderWaitMs;
    };

    enum class MCStep
    {
        Waiting,
        Settling,
        Fielding,
        Briefing,
        Deploying,
        Beginning,
        Loading,
        Advancing,
        Attacking,
        Stopped,
        Done
    };

    struct MCState
    {
        bool Read = false;
        bool On = false;
        std::string Prefix;
        std::filesystem::path Signals;
        std::chrono::microseconds Pace{0};
        size_t Mechs = 4;
        float AttackAt = 10.0f;
        float StopAt = 60.0f;
        float EndAt = 70.0f;
        double LimitS = 600.0;
        MCStep Step = MCStep::Waiting;
        int32_t Wait = 0;
        Clock::time_point WaitUntil;
        int32_t Tries = 0;
        size_t Bought = 0;
        int32_t Sub = 0;
        bool SaidHosting = false;
        bool Quitting = false;
        std::ofstream Log;
        Clock::time_point Started;
        Clock::time_point FrameStart;
        Clock::time_point LastSignalLook;
        double CpuStart = 0.0;
        double GpuWaitStart = 0.0;
        double RenderWaitStart = 0.0;
        double BriefingS = 0.0;
        bool Recording = false;
        std::vector<MCFrameRow> Frames;
        bool Contact = false;
        float ContactSecond = -1.0f;
        std::map<int32_t, float> TurretReady;
        std::map<std::pair<int32_t, int32_t>, float> UnitReady;
        int32_t Shots = 0;
        int64_t FrameCount = 0;
        int32_t Followed = -1;
        int64_t CameraOffFrames = 0;
        float CameraFarthest = 0.0f;
        int32_t CameraLoggedSecond = -1;
    };

    /// <summary>A camera this far (m) from the unit it follows has been moved off it.</summary>
    constexpr float CameraOff = 30.0f;

    MCState& State()
    {
        static MCState state;
        return state;
    }

    /// <summary>MC_PROBE_HIDDEN: the window hidden, as the tests' (a guest that never takes the host's screen).</summary>
    const bool HiddenRead = []
    {
        if (std::getenv("MC_PROBE_HIDDEN") != nullptr)
        {
            GHiddenWindow = true;
        }

        return true;
    }();

    /// <summary>A step's wait: as long as 24 frames at 240 Hz, whatever the game's pace.</summary>
    constexpr std::chrono::milliseconds StepWait{100};

    double Env(const char* name, double otherwise)
    {
        const char* given = std::getenv(name);
        return given != nullptr ? std::strtod(given, nullptr) : otherwise;
    }

    double SinceStartS()
    {
        return std::chrono::duration<double>(Clock::now() - State().Started).count();
    }

    void Say(const std::string& text)
    {
        MCState& state = State();
        const float second = Scenario() != nullptr ? Scenario()->RunningTime : -1.0f;
        state.Log << std::format("{:8.2f} s (match {:6.2f}, frame {}): {}\n", SinceStartS(), second, state.FrameCount,
                                 text);
        state.Log.flush();
        SDL_Log("probe: %s", text.c_str());
    }

    void Quit(const std::string& why)
    {
        MCState& state = State();

        if (!state.Quitting)
        {
            state.Quitting = true;
            Say("quitting: " + why);
            MCInput::PostQuitMessage(0);
        }
    }

    bool ReadSettings()
    {
        MCState& state = State();

        if (!state.Read)
        {
            state.Read = true;
            const char* prefix = std::getenv("MC_PROBE_APP");
            state.On = prefix != nullptr;

            if (state.On)
            {
                state.Prefix = prefix;
                state.Log.open(MCFileSystem::FromUtf8(state.Prefix + ".log"));
                const char* signals = std::getenv("MC_PROBE_SIGNALS");
                state.Signals = signals != nullptr ? MCFileSystem::FromUtf8(signals) : std::filesystem::path();
                state.Pace = std::chrono::microseconds(static_cast<int64_t>(Env("MC_PROBE_PACE_US", 0.0)));
                state.Mechs = static_cast<size_t>(Env("MC_PROBE_MECHS", 4.0));
                state.EndAt = static_cast<float>(Env("MC_PROBE_END_S", 70.0));
                state.LimitS = Env("MC_PROBE_LIMIT_S", 600.0);
                state.BriefingS = Env("MC_PROBE_BRIEFING_S", 0.0);
                // The player's mouse and keys held off the game, as the benchmark holds them (Escape quits).
                MCInput::HoldInput(true, [] { Quit("Escape"); });
                state.Started = Clock::now();
                state.LastSignalLook = state.Started;
                static_cast<void>(MCProbeThreadCpuMs());
                Say(std::format("on: pace {} us, {} mechs, briefing {:.0f} s, end at {:.0f} s, limit {:.0f} s, signals {}",
                                state.Pace.count(), state.Mechs, state.BriefingS, state.EndAt, state.LimitS,
                                MCFileSystem::ToUtf8(state.Signals)));
            }
        }

        return state.On;
    }

    bool IsComputerUnit(MCMover& mover)
    {
        return !MCForces::IsPlayerCommander(mover.GetCommanderId());
    }

    std::vector<std::shared_ptr<MCMover>> ComputerUnits()
    {
        std::vector<std::shared_ptr<MCMover>> units;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && IsComputerUnit(*mover))
            {
                units.push_back(mover);
            }
        }

        return units;
    }

    std::vector<std::shared_ptr<MCMover>> Side(bool mine)
    {
        std::vector<std::shared_ptr<MCMover>> side;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && !IsComputerUnit(*mover) &&
                (mover->GetCommanderId() == MultiPlayer()->CheckInId) == mine)
            {
                side.push_back(mover);
            }
        }

        return side;
    }

    std::shared_ptr<MCMover> NearestComputerEnemy(MCMover& unit)
    {
        const MCVector3D from = unit.GetPosition();
        std::shared_ptr<MCMover> nearest;

        for (const std::shared_ptr<MCMover>& other : ComputerUnits())
        {
            if (other->GetTeam() != unit.GetTeam() && other->IsDisabled() == 0 &&
                (nearest == nullptr ||
                 (other->GetPosition() - from).Magnitude() < (nearest->GetPosition() - from).Magnitude()))
            {
                nearest = other;
            }
        }

        return nearest;
    }

    std::shared_ptr<MCMover> Enemy()
    {
        const std::vector<std::shared_ptr<MCMover>> mine = Side(true);

        if (mine.empty())
        {
            return nullptr;
        }

        const std::shared_ptr<MCMover> nearest = NearestComputerEnemy(*mine.front());
        const std::vector<std::shared_ptr<MCMover>> theirs = Side(false);
        return nearest != nullptr ? nearest : (theirs.empty() ? nullptr : theirs.front());
    }

    bool OrderMine(const MCTacticalOrder& order)
    {
        MCCommandParser& parser = *TacticalInterface()->CommandParser;
        parser.ClearSubjects();

        for (const std::shared_ptr<MCMover>& mover : Side(true))
        {
            static_cast<void>(parser.AddSubject(mover->PartId));
        }

        return parser.SendTacOrder(order, false);
    }

    void CaptureControlNear(const MCVector3D& near, std::string_view what)
    {
        std::set<int32_t> parts;
        static_cast<void>(ObjectList()->FindIf(
            [&parts](MCBaseObject& object)
            {
                auto* building = dynamic_cast<MCGameObject*>(&object);

                if (building != nullptr &&
                    (building->ObjectClass == MCObjectClass::Building ||
                     building->ObjectClass == MCObjectClass::TreeBuilding) &&
                    building->GetAlignment() == MCRenegadesAlignment && building->IsCaptureable() != 0)
                {
                    parts.insert(building->PartId);
                }

                return false;
            }));
        std::shared_ptr<MCGameObject> nearest;

        for (const int32_t part : parts)
        {
            const auto control = std::dynamic_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(part));

            if (control != nullptr && (nearest == nullptr || (control->GetPosition() - near).Magnitude() <
                                                                 (nearest->GetPosition() - near).Magnitude()))
            {
                nearest = control;
            }
        }

        const std::vector<std::shared_ptr<MCMover>> mine = Side(true);

        if (nearest == nullptr || mine.empty())
        {
            Say(std::format("no control to capture near {} ({} controls)", what, parts.size()));
            return;
        }

        nearest->SetCaptured();
        nearest->SetAlignment(mine.front()->GetAlignment());
        nearest->SetCommanderId(mine.front()->GetCommanderId());
        Say(std::format("captured the Renegades' turret control {} (of {}) for side {}, {:.0f} from {}", nearest->PartId,
                        parts.size(), mine.front()->GetAlignment(), (nearest->GetPosition() - near).Magnitude(), what));
    }

    void CaptureControls()
    {
        const std::vector<std::shared_ptr<MCMover>> theirs = Side(false);

        if (!theirs.empty())
        {
            CaptureControlNear(theirs.front()->GetPosition(), "the other player's first unit");
        }

        std::shared_ptr<MCTurret> deepestTurret;
        std::shared_ptr<MCMover> deepestGuard;
        float deepestShare = 1.0f;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

            if (turret == nullptr || turret->Destroyed || turret->GetAlignment() != MCRenegadesAlignment)
            {
                continue;
            }

            const float reach = turret->TypeAs<MCTurretType>().AttackRadius;

            for (const std::shared_ptr<MCMover>& guard : ComputerUnits())
            {
                if (reach <= 0.0f || guard->GetTeam() != RenegadesTeam() || guard->IsDisabled() != 0)
                {
                    continue;
                }

                const float share =
                    static_cast<float>((guard->GetPosition() - turret->GetPosition()).Magnitude()) / reach;

                if (share < deepestShare)
                {
                    deepestShare = share;
                    deepestTurret = turret;
                    deepestGuard = guard;
                }
            }
        }

        if (deepestTurret != nullptr)
        {
            CaptureControlNear(deepestTurret->GetPosition(),
                               std::format("turret {}, {:.0f} from guard {}", deepestTurret->PartId,
                                           (deepestGuard->GetPosition() - deepestTurret->GetPosition()).Magnitude(),
                                           deepestGuard->PartId));
        }
    }

    /// <summary>The shots fired since the battle's start (the computer units' weapons, the turrets): contact.</summary>
    void Watch(bool count)
    {
        MCState& state = State();

        for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
        {
            for (int32_t weapon = unit->NumOther; weapon < unit->NumOther + unit->NumWeapons; ++weapon)
            {
                const float ready = unit->Inventory[static_cast<size_t>(weapon)].ReadyTime;
                float& seen = state.UnitReady[{unit->PartId, weapon}];
                state.Shots += count && ready != seen ? 1 : 0;
                seen = ready;
            }
        }

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            if (const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i); turret != nullptr)
            {
                float& seen = state.TurretReady[turret->PartId];
                state.Shots += count && turret->ReadyTime != seen ? 1 : 0;
                seen = turret->ReadyTime;
            }
        }

        if (state.Shots > 0 && !state.Contact)
        {
            state.Contact = true;
            state.ContactSecond = Scenario()->RunningTime;
            Say(std::format("contact: {} shots", state.Shots));
        }
    }

    /// <summary>The game's cursor parked in the view's middle, where it scrolls nothing (the benchmark's ParkMouse).</summary>
    void ParkCursor()
    {
        if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
        {
            const SDL_Rect view = display->View();
            MCInput::SetCursorPos(view.x + view.w / 2, view.y + view.h / 2);
            const MCPoint cursor = MCInput::GetCursorPos();
            Say(std::format("the cursor parked at {}, {}", cursor.x, cursor.y));
        }
    }

    /// <summary>The camera against the unit it follows: off it by more than CameraOff, counted and logged.</summary>
    void CheckCamera()
    {
        MCState& state = State();
        const std::shared_ptr<MCCamera> eye = Eye();
        const auto followed = std::dynamic_pointer_cast<MCMover>(
            state.Followed >= 0 ? ObjectList()->FindObjectFromPart(state.Followed) : nullptr);

        if (eye == nullptr || followed == nullptr)
        {
            return;
        }

        const MCVector3D at = followed->GetPosition();
        const float off = std::hypot(eye->Position.X - at.X, eye->Position.Y - at.Y);
        state.CameraFarthest = std::max(state.CameraFarthest, off);

        if (off > CameraOff)
        {
            state.CameraOffFrames++;
            const auto second = static_cast<int32_t>(Scenario()->RunningTime);

            if (second != state.CameraLoggedSecond)
            {
                state.CameraLoggedSecond = second;
                Say(std::format("the camera is {:.0f} m off unit {} (its target {})", off, state.Followed,
                                eye->TargetObject.lock() != nullptr ? "set" : "dropped"));
            }
        }
    }

    void Follow()
    {
        const std::shared_ptr<MCCamera> eye = Eye();

        if (eye == nullptr)
        {
            return;
        }

        // The unit followed, by its part (the camera's own target reads back empty in a match).
        MCState& state = State();
        const auto followed = std::dynamic_pointer_cast<MCMover>(
            state.Followed >= 0 ? ObjectList()->FindObjectFromPart(state.Followed) : nullptr);

        if (followed != nullptr && followed->IsDisabled() == 0)
        {
            return;
        }

        for (const std::shared_ptr<MCMover>& unit : Side(true))
        {
            if (unit->IsDisabled() == 0)
            {
                eye->ChangeTarget(unit, state.Followed < 0);
                state.Followed = unit->PartId;
                Say(std::format("the camera follows unit {}", unit->PartId));
                return;
            }
        }
    }

    bool Over()
    {
        return Mission() != nullptr && Mission()->State == MCMissionState::Results;
    }

    void Finish()
    {
        MCState& state = State();
        state.Recording = false;
        {
            std::ofstream frames(MCFileSystem::FromUtf8(state.Prefix + ".frames"));

            for (const MCFrameRow& row : state.Frames)
            {
                frames << std::format("{:.4f} {:.3f} {:.3f} {} {:.3f} {:.3f} {:.3f}\n", row.Second, row.WallMs,
                                      row.CpuMs, row.Shots, row.StartMs, row.GpuWaitMs, row.RenderWaitMs);
            }
        }

        Say(std::format("done: {} frames recorded, contact at {:.2f} s, {} shots, {} units, {} computer, {} turrets, "
                        "over {}",
                        state.Frames.size(), state.ContactSecond, state.Shots,
                        MultiPlayer() != nullptr ? MultiPlayer()->NumMovers : 0,
                        MultiPlayer() != nullptr ? ComputerUnits().size() : 0,
                        MultiPlayer() != nullptr ? MultiPlayer()->NumTurrets : 0, Over()));

        Say(std::format("untouched? the hold kept {} mouse moves and {} presses from the game; the camera was over {:.0f} m "
                        "off its unit in {} frames, {:.0f} m at most",
                        MCProbeHeldMoves, MCProbeHeldPresses, CameraOff, state.CameraOffFrames, state.CameraFarthest));

        if (!state.Signals.empty() && MultiPlayer() != nullptr && MultiPlayer()->IsServer)
        {
            std::ofstream(state.Signals / "host-ended").put('1');
        }

        Quit("the battle's end");
    }

    void FieldStep(MCCampaignScreen& screen)
    {
        MCState& state = State();
        MCLogisticsTabs& tabs = screen.Logistics();

        switch (state.Sub)
        {
            case 0:
                screen.ChooseTab(MCCampaignScreen::MCTab::Purchasing);
                tabs.ChooseKind(MCLogisticsTabs::MCKind::Mechs);
                break;
            case 1:
            case 3:
                if (tabs.StoreGoods().empty())
                {
                    Quit(std::format("the store is empty at step {}", state.Sub));
                    return;
                }

                tabs.Pick(MCLogisticsTabs::MCPlace::Store, 0);
                tabs.PressDeal();

                if (!tabs.DealOpen())
                {
                    Quit(std::format("no deal at step {}", state.Sub));
                    return;
                }

                tabs.DealConfirm();
                break;
            case 2:
                tabs.ChooseKind(MCLogisticsTabs::MCKind::MechWarriors);
                break;
            case 4:
                screen.ChooseTab(MCCampaignScreen::MCTab::MechBay);
                tabs.ChooseStock(MCLogisticsTabs::MCStock::Mechs);
                break;
            case 5:
                if (tabs.StoredCards().empty())
                {
                    Quit("no stored mech");
                    return;
                }

                tabs.Send(MCLogisticsTabs::MCPlace::Stored, 0);
                break;
            case 6:
                tabs.ChooseStock(MCLogisticsTabs::MCStock::MechWarriors);
                break;
            case 7:
                if (tabs.StockGoods().empty())
                {
                    Quit("no MechWarrior in stock");
                    return;
                }

                tabs.Send(MCLogisticsTabs::MCPlace::Stock, 0);
                state.Bought++;
                Say(std::format("mech {} fielded", state.Bought));
                state.Sub = -1;
                break;
            default:
                break;
        }

        state.Sub++;
    }

    void Drive()
    {
        MCState& state = State();

        if (state.Quitting)
        {
            return;
        }

        if (SinceStartS() > state.LimitS)
        {
            Quit(std::format("the limit, at step {}", static_cast<int>(state.Step)));
            return;
        }

        const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();

        if (!state.SaidHosting && !state.Signals.empty() && game != nullptr && game->IsHost &&
            game->SessionManager != nullptr && !game->SessionManager->GetPlayers(nullptr).empty() &&
            !MCScreenChange::Running())
        {
            state.SaidHosting = true;
            std::ofstream(state.Signals / "hosting").put('1');
            Say("hosting");
        }

        if (!state.Signals.empty() && (game == nullptr || !game->IsServer) &&
            Clock::now() - state.LastSignalLook > std::chrono::seconds(1))
        {
            state.LastSignalLook = Clock::now();
            std::error_code error;

            if (std::filesystem::exists(state.Signals / "host-ended", error))
            {
                if (state.Recording)
                {
                    Finish();
                }

                Quit("the host ended");
                return;
            }
        }

        if (state.Wait > 0)
        {
            state.WaitUntil = Clock::now() + StepWait * state.Wait;
            state.Wait = 0;
        }

        if (Clock::now() < state.WaitUntil)
        {
            return;
        }

        switch (state.Step)
        {
            case MCStep::Waiting:
                if (MCCampaignMenu::Shown() && !MCScreenChange::Running() && !MCScreenFlow::Waiting())
                {
                    Say("the mech bay");
                    state.Step = MCStep::Settling;
                    state.Wait = 4;
                }

                break;
            case MCStep::Settling:
                if (!MCCampaignMenu::Screen().has_value())
                {
                    state.Step = MCStep::Waiting;
                    break;
                }

                state.Step = MCDeploy::CanBegin() ? MCStep::Briefing : MCStep::Fielding;
                Say(MCDeploy::CanBegin() ? "the map's force is in the drop" : "fielding");
                break;
            case MCStep::Fielding:
                FieldStep(MCCampaignMenu::Screen()->get());
                state.Wait = 1;

                if (state.Bought >= state.Mechs)
                {
                    state.Step = MCStep::Briefing;
                }

                break;
            case MCStep::Briefing:
                MCCampaignMenu::Screen()->get().ChooseTab(MCCampaignScreen::MCTab::Briefing);
                state.Step = MCStep::Deploying;
                state.Wait = 1;
                break;
            case MCStep::Deploying:
            {
                const std::vector<std::shared_ptr<MCLogPart>> ready = MCDeploy::ReadyUnits();
                int32_t sent = 0;

                for (const std::shared_ptr<MCLogPart>& unit : ready)
                {
                    sent += MCDeploy::Lift(*unit) == MCDeploy::MCRefusal::None &&
                                    MCDeploy::Send(*unit, std::nullopt) == MCDeploy::MCRefusal::None
                                ? 1
                                : 0;
                }

                Say(std::format("{} of {} ready units sent to the drop; BEGIN in {:.0f} s", sent, ready.size(),
                                state.BriefingS));
                state.Step = MCStep::Beginning;
                // A player's time at the briefing, which the HD art's hold and fill use (MC_PROBE_BRIEFING_S).
                state.Wait = 1 + static_cast<int32_t>(state.BriefingS * 10.0);
                break;
            }
            case MCStep::Beginning:
                if (MCDeploy::CanBegin())
                {
                    MCCampaignMenu::Screen()->get().PressBegin();
                    Say("BEGIN pressed");
                    state.Step = MCStep::Loading;
                }
                else if (++state.Tries > 20)
                {
                    Quit("can't begin");
                }
                else
                {
                    state.Wait = 1;
                }

                break;
            case MCStep::Loading:
                if (game != nullptr && game->InMission && Scenario() != nullptr && !Scenario()->StartingUp && Turn > 1)
                {
                    Say(std::format("the battle: {} units, {} computer, {} turrets, mine {}, theirs {}",
                                    game->NumMovers, ComputerUnits().size(), game->NumTurrets, Side(true).size(),
                                    Side(false).size()));
                    Watch(false);
                    state.Recording = true;
                    ParkCursor();
                    Follow();
                    const std::shared_ptr<MCMover> enemy = Enemy();

                    if (enemy != nullptr)
                    {
                        const MCWayPathPoint point{enemy->GetPosition(), true};
                        MCTacticalOrder advance;
                        advance.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::MoveToPoint, 0);
                        advance.InitWayPath(std::span(&point, 1));
                        advance.MoveParams.Wait = 0;
                        Say(std::format("advance on unit {}: {}", enemy->PartId, OrderMine(advance)));
                    }

                    state.Step = MCStep::Advancing;
                }

                break;
            case MCStep::Advancing:
                if (Over())
                {
                    Finish();
                }
                else if (Scenario()->RunningTime >= state.AttackAt)
                {
                    if (const std::shared_ptr<MCMover> enemy = Enemy(); enemy != nullptr)
                    {
                        MCTacticalOrder attack;
                        attack.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 0);
                        attack.Target = enemy;
                        attack.AttackParams.Type = 1;
                        attack.AttackParams.Range = -4;
                        Say(std::format("attack unit {}: {}", enemy->PartId, OrderMine(attack)));
                    }

                    if (game->IsServer && RenegadesTeam() != nullptr)
                    {
                        CaptureControls();
                    }

                    state.Step = MCStep::Attacking;
                }

                break;
            case MCStep::Attacking:
                if (Over())
                {
                    Finish();
                }
                else if (Scenario()->RunningTime >= state.StopAt)
                {
                    MCTacticalOrder stop;
                    stop.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::Stop, 0);
                    Say(std::format("stop: {}", OrderMine(stop)));
                    state.Step = MCStep::Stopped;
                }

                break;
            case MCStep::Stopped:
                if (Over() || Scenario()->RunningTime >= state.EndAt)
                {
                    Finish();
                    state.Step = MCStep::Done;
                }

                break;
            case MCStep::Done:
                break;
        }

        if (state.Recording && state.FrameCount % 60 == 0)
        {
            Follow();
        }
    }

    void FrameStart()
    {
        if (!ReadSettings())
        {
            return;
        }

        MCState& state = State();
        state.FrameStart = Clock::now();
        state.CpuStart = MCProbeThreadCpuMs();
        state.GpuWaitStart = MCProbeGpuWaitMs;
        state.RenderWaitStart = MCProbeRenderWaitMs;
        state.FrameCount++;
    }

    void FrameEnd()
    {
        if (!ReadSettings())
        {
            return;
        }

        MCState& state = State();
        const double wallMs = std::chrono::duration<double, std::milli>(Clock::now() - state.FrameStart).count();
        const double cpuMs = MCProbeThreadCpuMs() - state.CpuStart;
        const double gpuWaitMs = MCProbeGpuWaitMs - state.GpuWaitStart;
        const double renderWaitMs = MCProbeRenderWaitMs - state.RenderWaitStart;

        if (state.Recording && Scenario() != nullptr && MultiPlayer() != nullptr)
        {
            state.Frames.push_back(
                {Scenario()->RunningTime, static_cast<float>(wallMs), static_cast<float>(cpuMs), state.Shots,
                 std::chrono::duration<double, std::milli>(state.FrameStart - state.Started).count(),
                 static_cast<float>(gpuWaitMs), static_cast<float>(renderWaitMs)});

            if (!state.Contact)
            {
                Watch(true);
            }

            CheckCamera();
        }

        Drive();

        if (state.Pace.count() > 0)
        {
            const auto until = state.FrameStart + state.Pace;
            const auto now = Clock::now();

            if (until > now)
            {
                SDL_DelayPrecise(static_cast<Uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(until - now).count()));
            }
        }
    }
}

auto MCGuiSystem::Run() -> void
{
    for (int32_t i = 0; i < ScreenWindow()->NumberOfChildren(); i++)
    {
        if (const std::shared_ptr<MCGuiObject> child = ScreenWindow()->Child(i); child != nullptr)
        {
            child->Draw();
        }
    }

    UpdateDisplay(false, false, 0, false, 0);
    bool quit = false;

    do
    {
        PerfStartTime = MCPort::PerformanceCounter();
        MCFrameLog::NextFrame(MCFrameLog::Enabled() && _Display != nullptr ? FrameLogRefresh(*_Display) : 0.0, GVSync);
        MCProbeApp::FrameStart();
        // Port-only (HD weather's snow): whether the last frame threw the weather's pieces.
        const bool drewWeather = MCWeather::TakeSnowDrawn();

        // Port (personal): the reports' frame times, with the share of the weather's pieces thrown, and their
        // server's replies (main/MCTelemetry.h).
        if (drewWeather)
        {
            MCTelemetry::WeatherDrawn(MCWeatherPacing::Share());
        }

        // Port (personal): a frame the player can't see (the window minimized or covered) isn't play.
        if (_Display == nullptr || _Display->Seen())
        {
            MCTelemetry::Frame();
        }
        else
        {
            MCTelemetry::Unseen();
        }

        // Port (personal): the updater's content work, done on a thread of its own (main/MCUpdater.h); its downloads
        // wait while a match's mission plays, and while a benchmark runs (Redux HD, main/MCBenchmark.h).
        MCUpdater::PauseWork((MultiPlayer() != nullptr && MultiPlayer()->InMission) || MCBenchmark::Running());
        MCUpdater::Frame();

        // Port-only (Redux HD): a host's closed session keeps its joiners' links open until they've read that it ends,
        // after the session has gone (MCSessionManager::PumpClosed).
        if (const std::shared_ptr<MCMultiPlayer> game = MultiPlayer();
            game != nullptr && game->SessionManager != nullptr)
        {
            game->SessionManager->PumpClosed();
        }

        // Port-only (HD weather's snow): the frames' pace, which a machine that can't keep up thins it by.
        MCWeatherPacing::Frame(drewWeather);

        // The PeekMessage / TranslateMessage / DispatchMessage loop, which stopped at WM_QUIT.
        if (MCFrameLog::Scope pump("pump"); !MCInput::PumpMessages())
        {
            quit = true;
        }

        if (ApplicationActive)
        {
            if (SmackerWindow == nullptr)
            {
                MCFrameLog::Scope logic("logic");
                RunFrameCallbacks();
            }

            int32_t staticNoise = 0;
            int32_t noiseChance = 0;

            if (Scenario() != nullptr)
            {
                staticNoise = Scenario()->StartingUp;
                noiseChance = Scenario()->StartUpCountdown;
            }

            // Port-only: the frame may be shown after UpdateDisplay returns, drawn on the presenter's thread while the
            // next frame's logic runs (MCFramesAhead).
            const MCFramesAhead ahead;
            UpdateDisplay(TakeScreenShot, staticNoise, noiseChance, false, 0);
            TakeScreenShot = false;
        }
        else if (!quit)
        {
            // Port-only: the last frame presented ahead is shown before the wait for the window's events.
            if (_Display != nullptr)
            {
                _Display->ShowPresented();
            }

            MCInput::WaitMessage(-1);
            // Port (personal): the wait while the game wasn't the active window isn't play for the reports.
            MCTelemetry::Unseen();
        }
        else
        {
            // Quitting while inactive: close the movie and the feature screen.
            CloseMovie();
            CloseGuiObject(FeatureScreen);
            FeatureScreen.reset();
        }

        // Port-only: a frame the screen isn't holding (MCScreenPacing: the window covered or its Space sliding away
        // behind a game that keeps running, a screen that stopped taking the frames shown) is held here, to its share
        // of a refresh from the frame's start, so the game neither spins nor waits on the screen; the frame presented
        // ahead is shown first, as before the 15 fps lock's sleep.
        if (ApplicationActive && !quit && _Display != nullptr)
        {
            HoldUnheldFrame(*_Display);
        }

        MCProbeApp::FrameEnd();
        PerfStopTime = MCPort::PerformanceCounter();

        // The frame's length (MCFrameCounts: OB-062).
        PrevStart = PerfStartTime;
        const double elapsed = MCFrameCounts(PerfStartTime, PerfStopTime);
        const auto countsPerSecond = static_cast<double>(CountsPerSecond);
        FrameLength = static_cast<float>(elapsed / countsPerSecond);
        FrameRate = static_cast<float>(countsPerSecond / elapsed);

        if (FrameLength > 0.25f)
        {
            FrameLength = 0.25f;
        }

        if (FrameRate < 4.0f)
        {
            FrameRate = 4.0f;
        }

        if (LockFrameRate)
        {
            const int32_t wait = static_cast<int32_t>(67.0f - FrameLength * 1000.0f);

            if (wait > 0)
            {
                // Port-only: the frame presented ahead is shown before the sleep.
                if (_Display != nullptr)
                {
                    _Display->ShowPresented();
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(wait));
                FrameLength = 0.06666667f;
                FrameRate = 15.0f;
            }
        }
    } while (!quit);

    // Port-only: the last frame presented ahead is shown before the game goes on.
    if (_Display != nullptr)
    {
        _Display->ShowPresented();
    }
}

auto MCGuiSystem::AddCallback(std::weak_ptr<MCGuiCallback> callback) -> int32_t
{
    if (callback.expired())
    {
        return 2;
    }

    _Callbacks.push_back(std::move(callback));
    return 0;
}

auto MCGuiSystem::RemoveCallback(const MCGuiCallback& callback) -> int32_t
{
    const auto found = std::ranges::find_if(_Callbacks, [&](const std::weak_ptr<MCGuiCallback>& listed)
                                            { return listed.lock().get() == &callback; });

    if (found == _Callbacks.end())
    {
        return 1;
    }

    _Callbacks.erase(found);
    return 0;
}

auto MCGuiSystem::SetModalObject(MCGuiObject& obj) -> void
{
    Modal = obj.weak_from_this();
    obj.BringToFront(false);
}

auto MCGuiSystem::ClearModal() -> void
{
    Modal.reset();
}

auto MCGuiSystem::Grab(std::weak_ptr<MCGuiObject> obj) -> void
{
    Grabbed = std::move(obj);
    MCInput::SetCapture();
}

auto MCGuiSystem::SetText(std::weak_ptr<MCGuiObject> obj) -> void
{
    if (!TextFocus.expired())
    {
        ReleaseText();
    }

    TextFocus = obj;
    MCInput::SetTextInput(!TextFocus.expired());

    if (const std::shared_ptr<MCGuiObject> holder = obj.lock(); holder != nullptr)
    {
        MCGuiEvent event;
        event.Type = MCGuiEventType::Focus;
        event.Target = holder;
        event.Data = 7;
        holder->HandleEvent(event);
    }
}

auto MCGuiSystem::SetCurrentObject(std::weak_ptr<MCGuiObject> obj) -> void
{
    Current = std::move(obj);
}

auto MCGuiSystem::Release() -> void
{
    Grabbed.reset();
    MCInput::ReleaseCapture();
}

auto MCGuiSystem::ReleaseText() -> void
{
    if (const std::shared_ptr<MCGuiObject> holder = TextFocus.lock(); holder != nullptr)
    {
        MCGuiEvent event;
        event.Type = MCGuiEventType::Focus;
        event.Data = 8;
        event.Target = holder;
        holder->HandleEvent(event);
    }

    TextFocus.reset();
    MCInput::SetTextInput(false);
}

auto MCGuiSystem::LetGo(MCGuiObject& obj) -> void
{
    if (MCRefersTo(Grabbed, obj))
    {
        Release();
    }

    if (MCRefersTo(TextFocus, obj))
    {
        // The holder hears that it lost the focus, as it did when it destroyed itself (its last share may be gone).
        MCGuiEvent event;
        event.Type = MCGuiEventType::Focus;
        event.Data = 8;
        event.Target = TextFocus;
        obj.HandleEvent(event);
        TextFocus.reset();
        MCInput::SetTextInput(false);
    }

    if (MCRefersTo(Modal, obj))
    {
        ClearModal();
    }

    if (MCRefersTo(Current, obj))
    {
        const std::shared_ptr<MCGuiObject> screen = ScreenWindow();
        const MCPoint cursor = MCInput::GetCursorPos();
        SetCurrentObject(screen != nullptr && screen.get() != &obj ? screen->FindObject(cursor.x, cursor.y) : nullptr);
    }
}

auto MCGuiSystem::AddTimer(std::weak_ptr<MCGuiObject> target, int16_t id, int32_t interval, int32_t eventType,
                           int32_t eventData, bool useScenarioTime) const -> int32_t
{
    MCMouseThreadLock lock;
    return TimerManager->AddTimer(std::move(target), id, static_cast<uint32_t>(interval), eventType, eventData,
                                  useScenarioTime);
}

auto MCGuiSystem::AddUniqueTimer(std::weak_ptr<MCGuiObject> target, int16_t id, int32_t interval, int32_t eventType,
                                 int32_t eventData, bool useScenarioTime) const -> int32_t
{
    MCMouseThreadLock lock;
    return TimerManager->AddUniqueTimer(std::move(target), id, static_cast<uint32_t>(interval), eventType, eventData,
                                        useScenarioTime);
}

auto MCGuiSystem::RemoveTimer(const MCGuiObject& target, int16_t id) const -> void
{
    if (TimerManager != nullptr)
    {
        MCMouseThreadLock lock;
        TimerManager->RemoveTimer(target, id);
    }
}

auto MCGuiSystem::RemoveTimers(const MCGuiObject& target) const -> void
{
    if (TimerManager != nullptr)
    {
        MCMouseThreadLock lock;
        TimerManager->RemoveTimers(target);
    }
}

auto MCGuiSystem::HandOver(const MCGuiObject& from, const std::weak_ptr<MCGuiObject>& to) -> void
{
    if (TimerManager != nullptr)
    {
        MCMouseThreadLock lock;
        TimerManager->HandTimersOver(from, to);
    }

    if (HasText(from))
    {
        TextFocus = to;
    }
}

auto MCGuiSystem::SetCurrentCursor(MCCursorType cursor) -> void
{
    if (CursorHidden)
    {
        return;
    }

    CurrentCursor = cursor;
    CursorShape = static_cast<int32_t>(cursor);

    // 0xf..0x11 are offset by the interface's cursor set; 0x12 is shape 1.
    switch (static_cast<int32_t>(cursor))
    {
        case 0xf:
        {
            if (TacticalInterface() != nullptr)
            {
                CursorShape = TacticalInterface()->CursorOffset + 0xf;
            }
            break;
        }
        case 0x10:
        {
            if (TacticalInterface() != nullptr)
            {
                CursorShape = TacticalInterface()->CursorOffset + 0x2f;
            }
            break;
        }
        case 0x11:
        {
            if (TacticalInterface() != nullptr)
            {
                CursorShape = TacticalInterface()->CursorOffset + 0x4f;
            }
            break;
        }
        case 0x12:
            CursorShape = 1;
            break;
    }
}

auto MCGuiSystem::SetCursorVisible(bool show) -> void
{
    if (show)
    {
        CursorHidden = false;
        SetCurrentCursor(static_cast<MCCursorType>(0));
        return;
    }

    CursorShape = -1;
    CursorHidden = true;
}

auto MCGuiSystem::Retire(MCGuiHandle<MCGuiObject> object) -> void
{
    if (object == nullptr)
    {
        return;
    }

    // Hidden now, so it is no longer drawn or found by the mouse, as the original's taken off the screen.
    object->ShowGuiWindow(false);
    _Retired.push_back(std::move(object));
}

auto MCGuiSystem::CloseRetired() -> void
{
    // Taken out first: closing one may retire another.
    const std::vector<MCGuiHandle<MCGuiObject>> retired = std::exchange(_Retired, {});

    for (const MCGuiHandle<MCGuiObject>& object : retired)
    {
        CloseGuiObject(object);
    }
}

// The screen as a whole.

auto ARedrawScreen() -> void
{
    const std::shared_ptr<MCGuiObject> screen = ScreenWindow();

    for (int32_t i = 0; i < screen->NumberOfChildren(); i++)
    {
        if (const std::shared_ptr<MCGuiObject> child = screen->Child(i); child != nullptr)
        {
            child->Draw();
        }
    }
}

namespace
{
    /// <summary>Set while the screen port shows the display's buffer (ALockScreen).</summary>
    bool ScreenLocked = false;
}

auto ALockScreen() -> int32_t
{
    if (!ScreenLocked)
    {
        ScreenLocked = true;
        // The original locked the DirectDraw back surface here in 16-bit full screen and drew straight into it; the
        // port's screen is always 8-bit, so the screen port always shows the display's buffer.
        const std::shared_ptr<MCGuiPort> port = ScreenPort();
        port->Resize(GWidth, GHeight);
        const std::shared_ptr<MCDisplay> display = GuiSystem().Display();
        port->Bitmap().Pixels = display != nullptr ? display->Screen().Pixels : nullptr;
    }

    return 0;
}

auto AUnlockScreen() -> int32_t
{
    // Unlocking the 16-bit full-screen surface is gone with it (see ALockScreen).
    ScreenLocked = false;
    return 0;
}

auto APostMessage(MCGuiObject& obj, int32_t message) -> void
{
    MCGuiEvent event;
    event.Type = message;
    obj.HandleEvent(event);
}

auto APostMessage(std::weak_ptr<MCGuiObject> obj, int32_t message) -> void
{
    if (const std::shared_ptr<MCGuiObject> target = obj.lock(); target != nullptr)
    {
        APostMessage(*target, message);
    }
}
