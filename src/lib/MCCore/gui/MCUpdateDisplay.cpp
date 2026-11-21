#include "stdafx.h"
#include "gui/MCUpdateDisplay.h"
#include "logistics/MCLoadingMenu.h"
#include "engine/MCWriteTga.h"
#include "gameos/MCSoundRenderer.h"
#include "gui/MCGuiFont.h"
#include "gui/MCGuiSmackerWindow.h"
#include "gui/MCGuiSystem.h"
#include "gui/MCHardwareCursor.h"
#include "gui/MCScreenChange.h"
#include "lib/MCDice.h"
#include "lib/MCFatal.h"
#include "lib/MCFirstUse.h"
#include "main/MCLogistics.h"
#include "mission/MCMission.h"
#include "mission/MCMissionEnd.h"
#include "platform/MCDisplay.h"
#include "platform/MCFrameLog.h"
#include "platform/MCInput.h"
#include "platform/MCRenderer.h"
#include "sprite/MCHdArt.h"
#include "vfx/MCVfxFunctions.h"

bool LoadingScreenUp = false;
uint32_t MouseTicks = 0;
int MouseScreenX = 320;
int MouseScreenY = 240;
std::array<float, FrameGraphLength> FrameRateArray = {};
size_t FrPointer = 0;
bool KeepScreenBlack = false;
int32_t ShotNum = 0;

namespace
{
    /// <summary>The mouse timer's thread (timeSetEvent's periodic callback).</summary>
    std::jthread MouseTimerThread;
    /// <summary>Whether the mouse timer runs.</summary>
    bool MouseTimerRunning = false;
    /// <summary>Set while the mouse timer's tick runs.</summary>
    std::atomic<bool> InTimerThread = false;
    /// <summary>Counts the mouse timer's ticks, for the sound streams.</summary>
    int32_t SoundTicks = 0;

    /// <summary>The screen's window: the 8-bit buffer the game draws and the display shows.</summary>
    MCWindow& ScreenBuffer()
    {
        return ScreenPort()->Bitmap();
    }

    /// <summary>
    /// Port: the frame counter (<c>GShowFps</c>) in the shown view's top-right corner: frames a second and the mean
    /// frame time over the last half second of real time, on a black box that only grows (so shorter text leaves no
    /// digits behind where nothing else redraws the screen).
    /// </summary>
    void DrawFrameCounter()
    {
        static std::chrono::steady_clock::time_point periodStart = std::chrono::steady_clock::now();
        static int32_t periodFrames = 0;
        static std::string text = "-- fps";
        static int32_t boxWidth = 0;
        const std::shared_ptr<MCDisplay> display = MCInput::Display();
        std::shared_ptr<MCGuiFont> font = MedWhiteFont;

        if (display == nullptr || font == nullptr)
        {
            return;
        }

        periodFrames++;
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        const double seconds = std::chrono::duration<double>(now - periodStart).count();

        if (seconds >= 0.5)
        {
            text = std::format("{:.0f} fps  {:.1f} ms", periodFrames / seconds, seconds * 1000.0 / periodFrames);
            periodStart = now;
            periodFrames = 0;
        }

        const int32_t textWidth = font->Width(text);
        boxWidth = std::max(boxWidth, textWidth + 8);
        const SDL_Rect view = display->View();
        const int32_t right = view.x + view.w - 1;
        const int32_t top = view.y;
        MCWindow& screen = ScreenBuffer();
        MCRenderer::For(screen).Clear(screen, MCRect{right - boxWidth + 1, top, right, top + font->Height() + 3}, 0);
        font->WriteString(ScreenPort()->Frame(), right - 3 - textWidth, top + 2, text);
    }

    /// <summary>The window around a view smaller than it (a movie's): black.</summary>
    constexpr SDL_Color NoSurround{0, 0, 0, SDL_ALPHA_OPAQUE};

    /// <summary>
    /// Port: picks the part of the screen the display shows: the whole screen (a scenario, its results, the remade
    /// screens over it; port-only, SPEC-menus.md's stage 9: the 640x480 frame the 1998 menus sat in is gone with them). A
    /// full-screen movie is centred on the screen, so the view is a 640x480 (or the movie's size, if larger) centred on
    /// it, on black.
    /// </summary>
    void UpdateDisplayView(MCDisplay& display)
    {
        int32_t x = 0;
        int32_t y = 0;
        int32_t width = display.Width();
        int32_t height = display.Height();
        const std::shared_ptr<MCGuiObject> movie = HasGuiSystem() ? GuiSystem().SmackerWindow.Lock() : nullptr;

        if (movie != nullptr)
        {
            width = std::max(MenuFrameWidth, movie->Width());
            height = std::max(MenuFrameHeight, movie->Height());
            x = movie->GlobalX() + movie->Width() / 2 - width / 2;
            y = movie->GlobalY() + movie->Height() / 2 - height / 2;
        }

        display.SetSurround(NoSurround);

        if (display.SetView(x, y, width, height))
        {
            MCInput::RefreshMouseArea();
        }
    }

    /// <summary>
    /// Shows the screen buffer: the original's flip (DirectDraw Blt/Flip full screen, BitBlt in a window, with the
    /// lost-surface retries and display resets) is the port's present. Port-only: <paramref name="ahead"/>, maybe after
    /// it returns (MCDisplay::Present).
    /// </summary>
    void PresentScreen(bool ahead = false)
    {
        if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
        {
            MCFrameLog::Scope present("present");
            UpdateDisplayView(*display);
            static_cast<void>(display->Present(ahead));

            // Port-only (the WIP 15 review): menus that no frame has drawn for seconds (each frame's draw of them
            // failing: a GPU that can't make what they need) end the game, saying why, rather than leave it taking
            // clicks and keys on menus no one sees.
            // The WIP 16 review: through the normal quit, said first, not Fatal's exit: a room is left with its goodbye, and
            // the settings' last save lands.
            if (const std::optional<std::string> undrawn = display->Presenter().MenusFailure().Lasted();
                undrawn.has_value() && !MCInput::QuitRequested())
            {
                MCSayFatal(std::format("The menus can't be drawn: {}", *undrawn));
                MCInput::PostQuitMessage(1);
            }
        }
    }

    /// <summary>Port-only: whether an MCFramesAhead lives.</summary>
    bool FramesAheadOn = false;

    /// <summary>
    /// Port-only (SPEC-menus.md's stage 1): the static's odds the load last rolled (a row in so many stays as it was),
    /// for the frames under the loading screen outside the load's own (LoadingScreenUp), which roll them as it did.
    /// </summary>
    constexpr int32_t LoadingStartNoise = 100;
    int32_t LoadingNoise = LoadingStartNoise;

    /// <summary>The palette waiting for the next frame (MCGuiSystem::ActivatePalette) put in.</summary>
    void ActivatePendingPalette(MCGuiSystem& gui)
    {
        if (GBitDepth != 16)
        {
            gui.TweakPalette(gui.PendingPaletteFirst, gui.PendingPaletteCount, gui.PendingPalette, true);
        }

        gui.PendingPaletteFirst = 0;
        gui.PendingPaletteCount = 0;
        gui.PendingPalette.clear();
    }

    /// <summary>Where the cursor is on the screen, kept inside it.</summary>
    void ReadCursorPosition()
    {
        const MCPoint cursor = MCInput::GetCursorPos();
        MouseScreenX = std::min(cursor.x, GWidth - 1);
        MouseScreenY = std::min(cursor.y, GHeight - 1);
    }

    /// <summary>Draws the software cursor into the screen buffer, or moves the system's.</summary>
    void DrawCursorInBuffer()
    {
        const bool drawn = GSoftwareCursor != 0 && GuiSystem().CursorShape != -1;
        MCInput::SetDrawnCursor(drawn);

        // Port fix: the cursor is the system's, which follows the mouse between frames; the original drew it here.
        if (GSoftwareCursor == 0)
        {
            MCFrameLog::Scope cursor("cursor");
            MCCursorDrawnOver(false);
            MCHardwareCursorUpdate();
            return;
        }

        // Port-only (SPEC-menus.md): where this frame can't carry the cursor at the mouse (under the remade screens,
        // drawn over it, a screen floating over the battle among them, or beside it, over the bars), the same picture is
        // drawn over the whole window there instead, at the size the battle shows it, and none here.
        const bool over = drawn && (MCInput::LayerShowsScreen() || MCInput::OverBars());
        MCCursorDrawnOver(over);

        if (!drawn || over)
        {
            return;
        }

        // (The original saved the screen under the cursor first, for a page-flipping display's timer to erase it.)
        AGShapeDraw(ScreenPort()->Frame(), GuiSystem().CursorShapeData(GuiSystem().CursorShape), 0, MouseScreenX,
                    MouseScreenY);
    }

    /// <summary>
    /// Port-only (SPEC-menus.md's stage 9): whether <see cref="DrawStatic"/> draws its rows, or only rolls their dice.
    /// </summary>
    enum class MCStatic : uint8_t
    {
        Drawn,
        /// <summary>Under the loading screen as designed, where 1998's static is gone (see UpdateDisplay).</summary>
        DiceOnly,
    };

    /// <summary>
    /// Turns rows of the screen to static, each with 1-in-<paramref name="noiseChance"/> odds; with
    /// <see cref="MCStatic::DiceOnly"/>, rolls the same dice and draws nothing.
    /// </summary>
    void DrawStatic(int32_t noiseChance, MCStatic shown)
    {
        // Port: the original wrote the noise into the screen's memory; the row goes to the renderer.
        const int32_t pairs = GuiSystem().Width() >> 1;
        const bool drawn = shown == MCStatic::Drawn;
        std::vector<uint8_t> line(drawn ? static_cast<size_t>(pairs) * 2 : 0);

        for (int32_t row = 0; row < GuiSystem().Height(); row++)
        {
            if (RollDice(noiseChance) == 0)
            {
                continue;
            }

            for (int32_t i = 0; i < pairs; i++)
            {
                const int32_t noise = MCPort::Rand();

                if (drawn)
                {
                    line[static_cast<size_t>(i) * 2] = static_cast<uint8_t>(noise & 0x1f);
                    line[static_cast<size_t>(i) * 2 + 1] = static_cast<uint8_t>((noise >> 5) & 0x1f);
                }
            }

            if (drawn)
            {
                MCWindow& screen = ScreenBuffer();
                // Port-only: as noise, which a sharp screen with HD art on shows at its own pixels.
                MCRenderer::For(screen).Noise(screen, 0, row, line);
            }
        }
    }

    /// <summary>The frame graph: 512 frames, 3 pixels per frame a second, 60 at the top.</summary>
    void DrawFrameGraph()
    {
        WhiteFont->WriteString(ScreenWindow()->Frame(), 0x20, 7, "60+ f/s");
        WhiteFont->WriteString(ScreenWindow()->Frame(), 0x20, 0xbb, "0   f/s");
        // Port: the original set the two lines in the screen's memory.
        MCWindow& screen = ScreenBuffer();
        MCRenderer::For(screen).Clear(screen, MCRect{0x40, 9, 0x40 + 0x1ff, 9}, 0xff);
        MCRenderer::For(screen).Clear(screen, MCRect{0x40, 0xbf, 0x40 + 0x1ff, 0xbf}, 0xff);

        for (int32_t y = 0xaf; y > 10; y -= 0xf)
        {
            AGPixelWrite(ScreenPort()->Frame(), 0x240, y, 0xff);
        }

        size_t frame = FrPointer;

        for (int32_t x = 0; x < static_cast<int32_t>(FrameGraphLength); x++)
        {
            const auto height = static_cast<int32_t>(FrameRateArray[frame] * 3.0f);
            AGPixelWrite(ScreenPort()->Frame(), x + 0x40, 0xbe - height, 0xf9);
            frame = (frame + 1) % FrameGraphLength;
        }
    }
}

MCFramesAhead::MCFramesAhead() : _Outer(FramesAheadOn)
{
    FramesAheadOn = true;
}

MCFramesAhead::~MCFramesAhead()
{
    FramesAheadOn = _Outer;
}

bool MCFramesAhead::On()
{
    return FramesAheadOn;
}

void BlankScreen()
{
    ALockScreen();
    VfxPaneWipe(ScreenPort()->Frame(), 0);
    AUnlockScreen();
    ReadCursorPosition();
    DrawCursorInBuffer();
    PresentScreen();
}

namespace
{
    /// <summary>
    /// The screen window's children drawn, as a frame draws the GUI: under logistics the window wiped first, as its
    /// screens draw all of it every frame.
    /// </summary>
    void DrawScreenWindow()
    {
        if (const std::shared_ptr<MCWindow> screen = ScreenWindow()->Frame().Window.lock();
            GlobalLog() != nullptr && screen != nullptr && screen->Pixels != nullptr)
        {
            VfxPaneWipe(ScreenWindow()->Frame(), 0);
        }

        for (int32_t i = 0; i < ScreenWindow()->NumberOfChildren(); i++)
        {
            ScreenWindow()->Child(i)->Display();
        }
    }
}

namespace
{
    /// <summary>
    /// Whether a rehearsal can run: only where nothing it draws can show and its draws only draw: the GPU's surfaces
    /// are shown (not the screen's pixels, which the GUI draws into too) and logistics' screens are up (a mission's
    /// results screen steps its tallies as it draws), with no movie playing; and not inside a frame's draw.
    /// </summary>
    bool CanRehearse()
    {
        return InMouseCritSec == 0 && MCRenderer::GpuDrawing() == MCGpuDrawing::On && GlobalLog() != nullptr &&
               Mission() != nullptr && Mission()->State == MCMissionState::Logistics &&
               GuiSystem().SmackerWindow == nullptr;
    }

    /// <summary>The rehearsals run so far (RehearsalsRun).</summary>
    size_t Rehearsals = 0;

    /// <summary>
    /// What <paramref name="draw"/> draws, drawn as a frame's draws are (the mouse's lock held, the HD pictures read
    /// ahead kept first, as a frame's draws find them; frame log part <paramref name="drawPart"/>), then
    /// <paramref name="run"/> on the display, nothing shown (part <paramref name="runPart"/>); a run that fails is logged
    /// as <paramref name="what"/>.
    /// </summary>
    void DrawThenRun(std::string_view drawPart, std::string_view runPart, std::string_view what,
                     const std::function<void()>& draw,
                     const std::function<std::expected<void, std::string>(MCDisplay&)>& run)
    {
        std::scoped_lock lock(MouseCritSec);
        InMouseCritSec = 1;

        {
            MCFrameLog::Scope part(drawPart);
            MCHdArt::KeepReadAhead();
            draw();
        }

        if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
        {
            MCFrameLog::Scope sent(runPart);

            if (const std::expected<void, std::string> ran = run(*display); !ran)
            {
                SDL_Log("UpdateDisplay: %.*s failed: %s", static_cast<int>(what.size()), what.data(),
                        ran.error().c_str());
            }
        }

        InMouseCritSec = 0;
    }

    /// <summary>A rehearsal of what <paramref name="draw"/> draws (see <see cref="RehearseScreen"/>).</summary>
    void Rehearse(const std::function<void()>& draw)
    {
        Rehearsals++;
        // What it queued sent up now (tens of MB for a screen's first), nothing shown.
        DrawThenRun(
            "draw.rehearsal", "render.rehearsal", "sending up what a rehearsal queued",
            [&draw]
            {
                const MCRenderer::RehearsalScope rehearsal;
                draw();
            },
            [](MCDisplay& display) { return display.RunRecorded(); });
    }
}

std::vector<std::function<void()>> IntoScreenPieces()
{
    // Port-only (SPEC-menus.md's stage 9): the screen rehearsed; no 1998 screen slides in from it to ready hidden.
    return {[] { RehearseScreen(); }};
}

size_t RehearsalsRun()
{
    return Rehearsals;
}

void RehearseScreen()
{
    if (CanRehearse())
    {
        Rehearse(DrawScreenWindow);
    }
}

bool DrawUnshown(const std::function<void()>& draw)
{
    if (InMouseCritSec != 0 || MCRenderer::GpuDrawing() != MCGpuDrawing::On || MCInput::Display() == nullptr)
    {
        return false;
    }

    DrawThenRun("draw.unshown", "render.unshown", "running draws as a frame not shown", draw,
                [](MCDisplay& display)
                {
                    UpdateDisplayView(display);
                    return display.RunUnshown();
                });
    return true;
}

void ActivatePaletteNow()
{
    if (MCGuiSystem& gui = GuiSystem(); !gui.PendingPalette.empty())
    {
        ActivatePendingPalette(gui);
    }
}

void FadeOutWhile(const std::function<void()>& work)
{
    MCGuiSystem& gui = GuiSystem();

    if (!gui.CanFade())
    {
        work();
        return;
    }

    // The frame presented ahead shown first, as a frame's fade waits for it (UpdateDisplay).
    if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
    {
        display->ShowFinished();
    }

    std::vector<std::function<void()>> pieces = IntoScreenPieces();
    pieces.insert(pieces.begin(), work);
    gui.FadeDownCurrentPalette(pieces, MCGuiSystem::FadeNearBlack);
}

int32_t UpdateDisplay(bool screenShot, bool staticNoise, int32_t noiseChance, bool showProgress, int32_t progress)
{
    if (InMouseCritSec != 0)
    {
        return 0;
    }

    MCGuiSystem& gui = GuiSystem();

    // Port-only: a check for the frame presented ahead, shown once it's drawn, before this one's drawing starts.
    if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
    {
        display->ShowFinished();
    }

    // Port-only: the screen the palette is for, set up already, rehearsed once the fade is nearly black
    // (IntoScreenPieces): there its step, darkened by its time, can't be seen, where at the fade's start it held the
    // bright screen (up to 35 ms on the A10). A fade of
    // FadeOutWhile's did them already. Port-only (SPEC-menus.md's stage 1): in a change of screen's fade
    // (gui/MCScreenChange.h) there's no palette fade: the palette goes in once the screen is dark, before the frame is
    // drawn, and the frame fades in from there.
    if (!gui.PendingPalette.empty())
    {
        if (!MCScreenChange::Fading())
        {
            gui.FadeDownCurrentPalette(IntoScreenPieces(), MCGuiSystem::FadeNearBlack);
        }
        else if (MCScreenChange::Phase() != MCScreenChange::MCPhase::Out)
        {
            ActivatePendingPalette(gui);
        }
    }

    // Port-only (SPEC-menus.md's stage 1): the frame loop's frames while the loading screen is up outside the load's
    // own (faded in before it, out after it) draw nothing in place of the screen window, under the loading screen as
    // designed (MCLoadingMenu), rolling the static's dice as the load last did.
    const bool loadingScreen = LoadingScreenUp && !showProgress;

    if (loadingScreen)
    {
        staticNoise = true;
        noiseChance = LoadingNoise;
    }

    std::scoped_lock lock(MouseCritSec);
    InMouseCritSec = 1;
    // Port: a new frame's op tables (translucent UI over the world view; see MCUnderlay).
    MCRenderer::ResetOpTables();
    // Port-only: the HD pictures read ahead kept, before the frame's draws look for them.
    MCHdArt::KeepReadAhead();
    // Port-only (lib/MCFirstUse.h): the frame its first uses in play are noted in.
    MCFirstUses::NextFrame();

    if (gui.SmackerWindow == nullptr)
    {
        // Port-only (SPEC-menus.md's stage 9): under the loading screen as designed (a load's own frames, and the frame
        // loop's while it's up) the screen is wiped every frame, dark frames too: nothing of the screen left by the
        // briefing shows under it, and the renderer's frame runs (MCVulkanRenderer::BeginRecording), placing the
        // pictures the load's fill staged and freeing its upload slots, which 1998's static, drawn every such frame,
        // ran it for. Without it the fill stalls until play's first frames (2 s on mission 3, its gestures late).
        if (showProgress || loadingScreen)
        {
            VfxPaneWipe(ScreenPort()->Frame(), 0);
        }

        // Port-only (SPEC-menus.md's stage 1): a change of screen's dark frames draw nothing (they show black), so none
        // draws the screens halfway through the work between them.
        if (!loadingScreen && !MCScreenChange::Dark())
        {
            MCFrameLog::Scope draw("draw");
            DrawScreenWindow();
        }
    }
    else
    {
        // Full screen with page flipping, the original first copied the front page to the back one.
        ALockScreen();
        gui.SmackerWindow->Display();
        AUnlockScreen();
    }

    ALockScreen();

    if (screenShot)
    {
        ShotNum++;

        // Port: the screen as shown (the world view under the key, read back when the GPU draws the frame), not its
        // memory.
        if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr)
        {
            const std::vector<uint8_t> shown = display->ComposeScreen();
            WriteTga8Bit(std::format("scrn{:04}.tga", ShotNum), shown, static_cast<uint32_t>(display->Width()),
                         static_cast<uint32_t>(display->Height()));
        }
    }

    // Port-only (SPEC-menus.md's stage 9): every load shows the loading screen as designed (MCLoadingMenu), and
    // 1998's loading picture is gone: the load's static (and the frames' under it outside the load's own) isn't drawn,
    // and its connect shape and bar aren't loaded or drawn. Its dice are still rolled as it rolled them, so the play
    // after the load rolls the same (a staged battle, a test's fight, a campaign's state log). The static over the
    // battlefield as the mission starts up (MCScenario::StartingUp's) is the battle's, drawn as ever.
    if (staticNoise && noiseChance != 0)
    {
        DrawStatic(noiseChance, showProgress || loadingScreen ? MCStatic::DiceOnly : MCStatic::Drawn);
    }

    if (showProgress)
    {
        LoadingNoise = noiseChance;
        // Port-only (SPEC-menus.md's stage 8): the loading screen's meter. Port-only (SPEC-memory.md): the bar's last
        // stretch is the mission's art going into memory.
        MCLoadingMenu::Progress(MCHdArt::LoadBarPercent(progress));
    }

    FrameRateArray[FrPointer] = std::min(FrameRate, 60.0f);
    FrPointer = (FrPointer + 1) % FrameGraphLength;

    if (AndyFramerate != 0)
    {
        DrawFrameGraph();
    }

    if (KeepScreenBlack)
    {
        VfxPaneWipe(ScreenPort()->Frame(), 0);
    }

    if (GShowFps != 0)
    {
        DrawFrameCounter();
    }

    AUnlockScreen();

    if (gui.SmackerWindow != nullptr)
    {
        if (MovieOver == 0)
        {
            gui.SmackerWindow->CheckSmackerPalette();
            PresentScreen();
        }
        else
        {
            gui.CloseMovie();
        }
    }

    ReadCursorPosition();
    DrawCursorInBuffer();
    // Port-only (SPEC-menus.md's stage 1): a change of screen's fade, by the game's clock, on the frame drawn live.
    const bool changing = MCScreenChange::Running();
    const int changeFade = changing ? MCScreenChange::FadeNow() : 0;

    if (const std::shared_ptr<MCDisplay> display = MCInput::Display(); display != nullptr && changing)
    {
        display->SetFade(changeFade, true);
    }

    // Port-only: ahead in a frame loop (MCFramesAhead), unless a palette waits to go in after the frame is shown.
    PresentScreen(MCFramesAhead::On() && gui.PendingPalette.empty());

    if (changing)
    {
        MCScreenChange::Presented(changeFade);
    }
    else if (!gui.PendingPalette.empty())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(17));
        ActivatePendingPalette(gui);
    }

    InMouseCritSec = 0;
    return 0;
}

void MouseTimerInit()
{
    // timeGetDevCaps / timeBeginPeriod ("No Mouse Timer available") have no counterpart.
    InMouseCritSec = 0;
    const uint32_t period = 1000 / ResultsStepTicks;
    MouseTimerThread = std::jthread(
        [period](std::stop_token stop)
        {
            auto next = std::chrono::steady_clock::now();

            while (!stop.stop_requested())
            {
                next += std::chrono::milliseconds(period);
                std::this_thread::sleep_until(next);

                if (stop.stop_requested())
                {
                    break;
                }

                MouseTimerTick();
            }
        });
    MouseTimerRunning = true;
    FrameRateArray.fill(0.0f);
    MouseThreadStarted = 1;
}

void MouseTimerKill()
{
    MouseThreadStarted = 0;

    if (!MouseTimerRunning)
    {
        return;
    }

    if (InMouseCritSec != 0)
    {
        // Killed from inside UpdateDisplay (a Fatal while drawing): the original left the lock it held.
        MouseCritSec.unlock();
        InMouseCritSec = 0;
    }

    while (InTimerThread)
    {
        std::this_thread::yield();
    }

    MouseTimerThread.request_stop();

    if (MouseTimerThread.joinable() && MouseTimerThread.get_id() != std::this_thread::get_id())
    {
        MouseTimerThread.join();
    }

    while (InTimerThread)
    {
        std::this_thread::yield();
    }

    MouseTimerRunning = false;
    // Port-only: the streams' service count starts over, so a caller that ticks the timer itself from here (the tests,
    // MouseTimerTick) services them on the same ticks however long the real timer ran.
    SoundTicks = 0;
}

void MouseTimerTick()
{
    InTimerThread = true;

    {
        std::scoped_lock lock(MouseCritSec);
        MouseTicks++;
    }

    SoundTicks++;
    // Port: the streams are filled every tick, so the quarter second a music change primes never runs dry (the
    // original filled its whole 4 s ring on the game's thread); their ends are still checked every ResultsStepTicks / 2
    // + 1 ticks (550 ms), as its stream timer serviced them.
    const bool checkEnds = static_cast<int32_t>(ResultsStepTicks / 2) < SoundTicks;

    if (checkEnds)
    {
        SoundTicks = 0;
    }

    if (const std::shared_ptr<MCSoundRenderer> renderer = SoundRenderer(); renderer != nullptr)
    {
        renderer->ServiceStreams(checkEnds);
    }

    InTimerThread = false;
}
