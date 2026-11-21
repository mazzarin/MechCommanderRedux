#pragma once

#include "platform/MCPresenter.h"

/// <summary>How <see cref="MCDisplay::Create"/> opens the window.</summary>
struct MCDisplayOptions
{
    /// <summary>The window title (the original's <c>appName</c>).</summary>
    std::string Title = "MechCommander Redux";
    /// <summary>The logical screen: the size of the 8-bit buffer the game draws into (PREFS "Resolution").</summary>
    int Width = 640;
    int Height = 480;
    /// <summary>Start in (desktop) fullscreen.</summary>
    bool Fullscreen = false;
    /// <summary>Let the user resize the window; the screen is scaled to fit.</summary>
    bool Resizable = true;
    /// <summary>The windowed size as a multiple of the logical size; 0 picks the largest that fits the desktop.</summary>
    int WindowScale = 0;
    /// <summary>Wait for the display's refresh in <see cref="MCDisplay::Present"/>.</summary>
    bool VSync = true;
    /// <summary>Scale only by whole multiples (sharper, with wider borders).</summary>
    bool IntegerScale = false;
    /// <summary>Fill the whole window, ignoring the aspect ratio (no bars); wins over <see cref="IntegerScale"/>.</summary>
    bool Stretch = false;
    /// <summary>Filter the scaled image linearly instead of taking the nearest pixel.</summary>
    bool LinearFilter = false;
    /// <summary>Create the window hidden (tests).</summary>
    bool Hidden = false;
    /// <summary>
    /// Give the window the display's pixel density (a Retina screen's 2 pixels a point), so a window-following screen
    /// is that many pixels; else one pixel a point.
    /// </summary>
    bool HighPixelDensity = true;
    /// <summary>
    /// The logical screen follows the window: <see cref="Width"/> x <see cref="Height"/> is the smallest it gets (and
    /// the window's minimum size), the window opens at the scale of that size <see cref="WindowScale"/> picks, and the
    /// screen starts at the window's size in pixels. The window is never resized to fit the screen.
    /// </summary>
    bool FollowWindow = false;
    /// <summary>
    /// The tallest a window-following screen gets (0: as tall as the window); see
    /// <see cref="MCDisplay::SetMaxHeight"/>.
    /// </summary>
    int MaxHeight = 0;
    /// <summary>
    /// A window-following screen is also no taller than the window in points (its pixels over the display's scale):
    /// on a Retina screen or a scaled Windows desktop, a line takes what a point does, so the UI keeps the size it has
    /// on a 1x screen; see <see cref="MCDisplay::SetFollowDisplayScale"/>.
    /// </summary>
    bool FollowDisplayScale = false;
    /// <summary>
    /// A window-following screen has this many times fewer lines than the window and the limits above give it (but
    /// no fewer than <see cref="Height"/>), so what is drawn on it at a fixed size is that much bigger, or, at
    /// <see cref="MCDisplay::AutoInterface"/>, as many as suit the display (<see cref="MCDisplay::AutoInterfaceScale"/>);
    /// see <see cref="MCDisplay::SetInterfaceScale"/>.
    /// </summary>
    float InterfaceScale = 1.0f;
    /// <summary>The renderer asked for; Vulkan falls back to software when it can't start.</summary>
    MCRendererKind Renderer = MCRendererKind::Vulkan;
};

/// <summary>
/// The limits a window-following screen's size keeps to (<see cref="MCDisplay::WindowScreenSize"/>), as
/// <see cref="MCDisplayOptions"/> and the setters give them.
/// </summary>
struct MCScreenFit
{
    /// <summary>The smallest the screen gets.</summary>
    int MinWidth = 640;
    int MinHeight = 480;
    /// <summary>The tallest it gets (0: as tall as the window).</summary>
    int MaxHeight = 0;
    /// <summary>No taller than the window in points either.</summary>
    bool FollowDisplayScale = false;
    /// <summary>
    /// How many times fewer lines than the other limits give it (1: none; <see cref="MCDisplay::AutoInterface"/>: as
    /// many as suit the display).
    /// </summary>
    float InterfaceScale = 1.0f;
};

/// <summary>
/// The window and the screen the game draws into: the port's replacement for DirectDraw's primary surface, its
/// palette and <c>Flip</c> (and the GDI DIB fallback of windowed mode).
/// </summary>
/// <remarks>
/// <para>The game draws every frame into one 8-bit buffer, the VFX <c>_window</c> <see cref="Screen"/> returns,
/// <see cref="Width"/> x <see cref="Height"/> palette indices with a pitch of <see cref="Width"/>. <see cref="Present"/>
/// hands it to the presenter of the renderer in use (<see cref="MCPresenter"/>), with its op plane, its underlays
/// (<see cref="MCRenderer::Underlays"/>: the world view, drawn at 1x into a surface of its own) and the palette.
/// Vulkan (<see cref="MCVulkanPresenter"/>) composites them in a shader and scales the shown view into the window;
/// software (<see cref="MCSdlPresenter"/>) composites on the CPU (<see cref="ComposeScreen"/>) and shows the result
/// with SDL's 2D renderer. Either way the view is letterboxed into the window, nearest unless
/// <see cref="MCDisplayOptions::LinearFilter"/>.</para>
/// <para>Threads: <see cref="SetPalette"/>, <see cref="Screen"/> and the getters may be called from any thread
/// (the palette is guarded); everything else, <see cref="Present"/> included, from the thread that created the
/// display (SDL's video thread).</para>
/// </remarks>
class MCDisplay
{
    /// <summary>Only <see cref="Create"/> makes one.</summary>
    struct Key
    {
        explicit Key() = default;
    };

public:
    /// <summary>A display with no window yet.</summary>
    explicit MCDisplay(Key) {}

    /// <summary>Opens the window and the renderer and makes the screen buffer (initialising SDL's video if needed).</summary>
    static std::expected<std::unique_ptr<MCDisplay>, std::string> Create(const MCDisplayOptions& options);

    ~MCDisplay();
    MCDisplay(const MCDisplay&) = delete;
    MCDisplay& operator=(const MCDisplay&) = delete;

    /// <summary>The original's screen's lines (640x480).</summary>
    static constexpr int OriginalLines = 480;

    /// <summary>The SDL window.</summary>
    SDL_Window& Window() const { return *_Window; }

    /// <summary>The renderer in use (Vulkan, or software when asked for or when Vulkan couldn't start).</summary>
    MCRendererKind RendererKind() const { return _Presenter->Kind(); }

    /// <summary>The renderer in use, for logs.</summary>
    std::string RendererName() const { return _Presenter->Name(); }

    /// <summary>The presenter showing the frames.</summary>
    const MCPresenter& Presenter() const { return *_Presenter; }

    /// <summary>
    /// Sets the window's title (the original's <c>SetWindowTextA</c>), with the renderer in use after it
    /// ("... [Vulkan]", "... [Software]").
    /// </summary>
    void SetTitle(std::string_view title);

    /// <summary>Whether the logical screen follows the window (<see cref="MCDisplayOptions::FollowWindow"/>).</summary>
    bool FollowsWindow() const { return _FollowWindow; }

    /// <summary>
    /// The size a window-following screen should have now: the window's size in pixels, or, for a window taller than
    /// the most (<see cref="SetMaxHeight"/>, or its height in points with <see cref="SetFollowDisplayScale"/>), that
    /// many lines at the window's aspect; with an interface scale (<see cref="SetInterfaceScale"/>), that many times
    /// fewer lines; no smaller than the minimum (<see cref="MCDisplayOptions::Width"/> x
    /// <see cref="MCDisplayOptions::Height"/>). A minimised window keeps the current size.
    /// </summary>
    void WindowScreenSize(int& width, int& height) const;
    /// <summary>
    /// Port-only: the screen <see cref="WindowScreenSize"/> gives a window of <paramref name="pixelWidth"/> x
    /// <paramref name="pixelHeight"/> pixels on this display with its limits now (the mission's INTERFACE SIZE among them).
    /// </summary>
    SDL_Point ScreenSizeFor(int pixelWidth, int pixelHeight) const;

    /// <summary>
    /// The pure form of <see cref="WindowScreenSize"/>: the screen a window <paramref name="pixelWidth"/> x
    /// <paramref name="pixelHeight"/> pixels big, at <paramref name="displayScale"/> pixels a point, gets within
    /// <paramref name="fit"/>'s limits.
    /// </summary>
    static SDL_Point FollowingScreenSize(int pixelWidth, int pixelHeight, float displayScale, const MCScreenFit& fit);

    /// <summary>The interface scale that asks for <see cref="AutoInterfaceScale"/>.</summary>
    static constexpr float AutoInterface = 0.0f;

    /// <summary>
    /// The interface scale that keeps a screen of <paramref name="lines"/> lines to the original's proportions: its
    /// lines over <see cref="OriginalLines"/>, in quarter steps from 1 to 2 (a Retina MacBook at NATIVE or 1080P, or a
    /// 1080-line desktop: 2; 720P: 1.5).
    /// </summary>
    static float AutoInterfaceScale(int lines);

    /// <summary>
    /// AUTO's interface scale (<see cref="AutoInterfaceScale"/>) for the window as it is now, whatever scale is set (1
    /// when it has no size), with the screen no taller than <paramref name="maxHeight"/> (0: as tall as the window)
    /// and, with <paramref name="followDisplayScale"/>, the window in points: the limits <see cref="SetMaxHeight"/> and
    /// <see cref="SetFollowDisplayScale"/> would set.
    /// </summary>
    float AutoInterfaceScaleNow(int maxHeight, bool followDisplayScale) const;

    /// <summary>
    /// Sets the tallest a window-following screen gets (0: as tall as the window), from the next
    /// <see cref="WindowScreenSize"/> on. A screen shorter than the window is shown scaled up, but its underlays (the
    /// world view) are composited at the window's pixels (<see cref="UnderlayScale"/>): only the UI drawn on the screen
    /// is coarser.
    /// </summary>
    void SetMaxHeight(int height) { _MaxHeight = std::max(height, 0); }

    /// <summary>
    /// Sets whether a window-following screen is also held to the window's height in points
    /// (<see cref="MCDisplayOptions::FollowDisplayScale"/>), from the next <see cref="WindowScreenSize"/> on.
    /// </summary>
    void SetFollowDisplayScale(bool follow) { _FollowDisplayScale = follow; }

    /// <summary>
    /// Sets how many times fewer lines a window-following screen has than it would otherwise (1: none; the interface
    /// drawn on it is that much bigger, the world view keeps the window's pixels), from the next
    /// <see cref="WindowScreenSize"/> on.
    /// </summary>
    void SetInterfaceScale(float scale)
    {
        _InterfaceScale = scale == AutoInterface ? AutoInterface : std::max(scale, 1.0f);
    }

    /// <summary>
    /// How many window pixels the underlays are composited at per screen pixel down: above 1 when the whole screen is
    /// shown scaled up (a screen held under the window's height by <see cref="SetMaxHeight"/>), else 1.
    /// </summary>
    float UnderlayScale() const;

    /// <summary>
    /// How many window pixels a screen pixel covers down when the whole screen is shown, as a running scenario shows
    /// it: <see cref="UnderlayScale"/> for the whole screen, even while only part of it is shown (the menus' corner).
    /// </summary>
    float ScreenScale() const;

    /// <summary>
    /// The largest size <see cref="WindowScreenSize"/> can return on this machine: the biggest desktop of any display,
    /// in pixels (at least the current screen).
    /// </summary>
    void LargestScreenSize(int& width, int& height) const;

    /// <summary>The logical screen's width.</summary>
    int Width() const { return _Width; }

    /// <summary>The logical screen's height.</summary>
    int Height() const { return _Height; }

    /// <summary>
    /// The screen as a VFX window. It stays the same window for the display's life; after
    /// <see cref="SetLogicalSize"/> its buffer and extents are the new ones.
    /// </summary>
    MCWindow& Screen() { return *_Screen; }

    /// <summary>The screen's pixels, <see cref="Width"/> bytes per row.</summary>
    std::span<uint8_t> Pixels() const { return _Screen->Bytes(); }

    /// <summary>
    /// Changes the logical screen (the game's mode switch, <c>aSystem::resetDirectDraw</c>). The buffer is
    /// reallocated and cleared to 0; a windowed window is resized to keep its scale, unless the screen follows the
    /// window.
    /// </summary>
    std::expected<void, std::string> SetLogicalSize(int width, int height);

    /// <summary>
    /// Shows only part of the screen: the <paramref name="width"/> x <paramref name="height"/> rectangle at
    /// (<paramref name="x"/>, <paramref name="y"/>), clamped to the screen, is what gets scaled into the window
    /// (letterboxed like the whole screen), and the mouse maps into it. The whole screen is the default and comes
    /// back after <see cref="SetLogicalSize"/>. Used to blow up the 640x480 menus the game draws in the top-left
    /// corner of a larger screen.
    /// </summary>
    /// <returns>Whether the view changed.</returns>
    bool SetView(int x, int y, int width, int height);

    /// <summary>The part of the screen that is shown (see <see cref="SetView"/>), in screen pixels.</summary>
    SDL_Rect View() const { return _View; }

    /// <summary>
    /// Sets the palette entries from <paramref name="first"/> to <paramref name="entries"/> (DirectDraw's
    /// <c>SetEntries</c> and <c>AnimatePalette</c>, GDI's <c>SetDIBColorTable</c>); those past entry 255 are left out.
    /// 8 bits per channel. Takes effect at the next <see cref="Present"/>; calling it every frame is cheap (palette
    /// animation).
    /// </summary>
    void SetPalette(int first, std::span<const MCVfxRgb> entries);

    /// <summary>As the other overload, from packed r, g, b bytes (three per entry).</summary>
    void SetPalette(int first, std::span<const uint8_t> rgb);

    /// <summary>
    /// Port-only: as the first overload, with each entry's colour before the game's brightness
    /// (<paramref name="before"/>) and how many times <see cref="SetBrightening"/>'s curve brightened it
    /// (<paramref name="brightened"/>, 0 to 3), which HD colours take instead of following the entry's change
    /// (MCFrame::BeforeColors). The other overloads set entries brightened none.
    /// </summary>
    void SetPalette(int first, std::span<const MCVfxRgb> entries, std::span<const MCVfxRgb> before,
                    std::span<const uint8_t> brightened);

    /// <summary>Port-only: the game's brightness's curve (one step, a value to a value), for HD colours.</summary>
    void SetBrightening(std::span<const uint8_t, 256> curve);

    /// <summary>Reads the palette entries from <paramref name="first"/> into <paramref name="out"/> (as set, without
    /// gamma); those past entry 255 are left as they are.</summary>
    void GetPalette(int first, std::span<MCVfxRgb> out) const;

    /// <summary>
    /// A display gamma applied to the palette on its way to the GPU (1 = none; above 1 brightens the midtones), and a
    /// brightness factor (1 = none). The game's own gamma steps (<c>gammaCorrectCurrentPalette</c>) edit the palette
    /// itself; this is the port's extra hook for the options screen.
    /// </summary>
    void SetGamma(float gamma, float brightness = 1.0f);

    /// <summary>The gamma set last.</summary>
    float Gamma() const { return _Gamma; }

    /// <summary>
    /// Sets the colour cycle shown over the palette (the water's): takes effect at the next <see cref="Present"/>
    /// without changing the palette.
    /// </summary>
    void SetColorCycle(const MCColorCycle& cycle);

    /// <summary>
    /// Fades the whole picture toward black: <paramref name="levels"/> (0 none .. 255 black) are taken off every shown
    /// colour's components, by the presenter (the composite shader on the GPU), whatever the surfaces hold; port-only,
    /// with <paramref name="scales"/> each component is scaled toward black by levels / 255 instead (a change of
    /// screen's, gui/MCScreenChange.h: even over its length on a dark screen). Takes effect at the next
    /// <see cref="Present"/>; the palette isn't changed.
    /// </summary>
    void SetFade(int levels, bool scales = false);

    /// <summary>The fade set last.</summary>
    int Fade() const { return _Fade; }

    /// <summary>Port-only: whether the fade set last scales the colours (<see cref="SetFade"/>).</summary>
    bool FadeScales() const { return _FadeScales; }

    /// <summary>
    /// Port-only: the colour the window shows around the view (black unless set), faded with the picture. Takes effect
    /// at the next <see cref="Present"/>.
    /// </summary>
    void SetSurround(SDL_Color color) { _Surround = color; }

    /// <summary>The surround set last (<see cref="SetSurround"/>).</summary>
    SDL_Color Surround() const { return _Surround; }

    /// <summary>Port-only: the frames presented (or, the window minimised, not shown) since the display opened.</summary>
    uint64_t Presents() const { return _Presents; }

    /// <summary>Port-only, a tool's: the presenter's <see cref="MCPresenter::RecordWindow"/>.</summary>
    bool RecordWindow(std::function<void(MCWindowFrame&&)> taken);

    /// <summary>The 256 colours as they are shown: the palette through the gamma and brightness, then the cycle.</summary>
    void GetShownColors(std::span<SDL_Color, 256> out) const;

    /// <summary>
    /// How many output pixels one logical pixel covers across and down (window pixels, not points; the two differ
    /// on high-density displays). 1 before the first present.
    /// </summary>
    void PixelScale(float& scaleX, float& scaleY) const;

    /// <summary>
    /// Port-only: whether the screen is drawn at the size it is shown (<see cref="MCFrame::SharpScreen"/>): with HD art
    /// on (<see cref="GHdArt"/>), when the GPU renderer draws the frame surfaces alone (not mirror mode).
    /// </summary>
    bool SharpScreen() const;

    /// <summary>
    /// Shows the screen: uploads the pixels and the palette and presents (waiting for the display's refresh when
    /// vsync is on). A minimised window's frame (<see cref="Minimised"/>) isn't shown: the GPU draws what was recorded
    /// for it, and the game waits for that rather than the refresh.
    /// </summary>
    /// <param name="ahead">
    /// Port-only: the frame may be shown after this returns, once the presenter's thread has drawn it
    /// (<see cref="MCFrame::Ahead"/>): the caller presents again soon, and checks for it meanwhile
    /// (<see cref="ShowFinished"/>).
    /// </param>
    std::expected<void, std::string> Present(bool ahead = false);

    /// <summary>Port-only: shows a frame presented ahead if it's drawn by now (<see cref="MCPresenter::ShowFinished"/>).</summary>
    void ShowFinished();

    /// <summary>
    /// Port-only: shows a frame presented ahead, waiting for its drawing (<see cref="MCPresenter::ShowPresented"/>):
    /// before the game waits for something else.
    /// </summary>
    void ShowPresented();

    /// <summary>
    /// Port-only: shows a frame presented ahead, then waits until the GPU has done all it was given
    /// (<see cref="MCPresenter::WaitForGpu"/>).
    /// </summary>
    void WaitForGpu();

    /// <summary>
    /// Port-only: a check for a frame presented ahead before the next frame's input is read
    /// (<see cref="MCPresenter::ShowBeforeInput"/>).
    /// </summary>
    void ShowBeforeInput();

    /// <summary>Whether the window is minimised, or a test takes it as minimised (<see cref="TakenAsMinimised"/>).</summary>
    bool Minimised() const;

    /// <summary>Switches between desktop fullscreen and the window (the original's InitFullScreen / InitWindowMode).</summary>
    bool SetFullscreen(bool fullscreen);

    /// <summary>Flips <see cref="IsFullscreen"/>.</summary>
    bool ToggleFullscreen() { return SetFullscreen(!IsFullscreen()); }

    /// <summary>Whether the window is fullscreen.</summary>
    bool IsFullscreen() const;

    /// <summary>Turns waiting for the display's refresh on or off.</summary>
    void SetVSync(bool on);

    /// <summary>
    /// Whether the player can see the window: not minimized, nor wholly covered (another Space, the screen off). A
    /// hidden window counts as seen: only the tests' windows are hidden.
    /// </summary>
    bool Seen() const;

    /// <summary>
    /// Writes the shown view as it is now (the screen with its underlays, at the screen's size) as an 8-bit PNG with its
    /// palette (the game's screenshot key).
    /// </summary>
    std::expected<void, std::string> SaveScreenshot(const std::filesystem::path& path) const;

    /// <summary>
    /// Writes the picture the window shows as an RGBA PNG: the frame composited by the presenter as
    /// <see cref="Present"/> does (on the GPU with Vulkan, GPU-drawn surfaces included), at the window pixels a scaled
    /// view covers, else the shown view at the screen's size; without the bars around it.
    /// </summary>
    std::expected<void, std::string> SaveShownScreenshot(const std::filesystem::path& path);

    /// <summary>The picture <see cref="ReadShownScreen"/> reads: its RGBA pixels, row after row.</summary>
    struct MCShownScreen
    {
        int Width = 0;
        int Height = 0;
        std::vector<SDL_Color> Pixels;
    };

    /// <summary>The picture <see cref="SaveShownScreenshot"/> writes, as pixels.</summary>
    std::expected<MCShownScreen, std::string> ReadShownScreen();

    /// <summary>
    /// Port-only (SPEC-menus.md): the remade menus' draws, drawn over the whole window from the next frame on
    /// (<see cref="MCFrame::Overlay"/>); none: nothing over the game's picture.
    /// </summary>
    void SetOverlay(std::shared_ptr<const MCUiDraws> overlay) { _Overlay = std::move(overlay); }

    /// <summary>Port-only: what records the menus' draws for a window of so many pixels (MCRmlMenus::Frame).</summary>
    using MCOverlaySource = std::function<std::shared_ptr<const MCUiDraws>(int pixelWidth, int pixelHeight)>;

    /// <summary>
    /// Port-only: the menus' draws asked of <paramref name="source"/> as each frame is presented, for the window's pixels
    /// then, in place of <see cref="SetOverlay"/>'s (none: <see cref="SetOverlay"/>'s again, nothing until it's set).
    /// </summary>
    void SetOverlaySource(MCOverlaySource source)
    {
        _OverlaySource = std::move(source);
        _Overlay.reset();
    }

    /// <summary>
    /// Port-only (SPEC-menus.md): the game's cursor drawn over the whole window, over the menus' draws too, from the
    /// next frame on: one draw at the window's pixels (MCCursor::DrawShapeOver: the software cursor where the game's
    /// frame can't carry it); none: none.
    /// </summary>
    void SetCursorOver(std::optional<MCUiDraw> cursor) { _CursorOver = std::move(cursor); }

    /// <summary>Port-only: the cursor drawn over the window (<see cref="SetCursorOver"/>), if any.</summary>
    const std::optional<MCUiDraw>& CursorOver() const { return _CursorOver; }

    /// <summary>
    /// Port-only: how many window pixels a screen pixel covers across and down as a scenario shows it in the window now
    /// (the screen <see cref="ScreenSizeFor"/> gives its pixels, shown whole), whatever screen is shown: the battle's
    /// size for what the game draws on its screen (its cursor over the menus: MCCursor::DrawShapeOver). The screen
    /// shown now's (<see cref="PixelScale"/>) when the screen doesn't follow the window or the window has no pixels.
    /// </summary>
    void FollowingPixelScale(float& scaleX, float& scaleY) const;

    /// <summary>
    /// Port-only: the whole window's picture at its pixels: <see cref="ReadShownScreen"/>'s where the view lands (its
    /// nearest pixel), black around it, and the menus' draws over it all (<see cref="SetOverlay"/>, as the presenter
    /// draws them: MCPresenter::ReadOverlay), the cursor over them (<see cref="SetCursorOver"/>). An error when the
    /// window has no pixels (minimised).
    /// </summary>
    std::expected<MCShownScreen, std::string> ReadWindow();

    /// <summary>
    /// Port-only: the menus' draws <paramref name="overlay"/> alone, as the presenter draws them over the window, over a
    /// transparent one (MCPresenter::ReadOverlay: premultiplied RGBA, the draws' window's size).
    /// </summary>
    std::expected<std::vector<SDL_Color>, std::string> ReadOverlay(const MCUiDraws& overlay)
    {
        return _Presenter->ReadOverlay(overlay);
    }

    /// <summary>Port-only, for the tests: the presenter's <see cref="MCPresenter::OverlayRedraws"/>.</summary>
    uint64_t OverlayRedraws() const { return _Presenter->OverlayRedraws(); }

    /// <summary>Port-only: writes <see cref="ReadWindow"/>'s picture as an RGBA PNG.</summary>
    std::expected<void, std::string> SaveWindowScreenshot(const std::filesystem::path& path);

    /// <summary>
    /// The whole screen as the player sees it, at the screen's size: its pixels with the underlays' pixels in place of
    /// the key, as <see cref="Present"/> shows them (nearest). When the GPU draws the frame, read back from it (what was
    /// drawn so far is run first).
    /// </summary>
    std::vector<uint8_t> ComposeScreen() const;

    /// <summary>Whether the screen's underlays are composited by the shader (else by the CPU).</summary>
    bool CompositesOnGpu() const { return _Presenter->CompositesOnGpu(); }

    /// <summary>
    /// Port-only: what the GPU renderer has recorded since the last frame (a rehearsal's uploads) run now, nothing shown
    /// and no frame taken (MCPresenter::RunRecorded).
    /// </summary>
    std::expected<void, std::string> RunRecorded();

    /// <summary>
    /// Port-only: the frame as it stands (its view, its colours, its underlays now) run whole as <see cref="Present"/>
    /// would run it, the GPU renderer's draws and the composite, but shown nowhere and waited for
    /// (MCPresenter::ComposeUnshown): for draws made before the frame they're for is shown (play's first view, drawn
    /// under the loading bar).
    /// </summary>
    std::expected<void, std::string> RunUnshown();

    /// <summary>
    /// Draws the frame as <see cref="Present"/> would, at the screen's size, into an offscreen texture and reads it
    /// back as RGBA (tests compare it with <see cref="ComposeScreen"/>).
    /// </summary>
    std::expected<std::vector<SDL_Color>, std::string> ReadFrame();

    /// <summary>
    /// Maps a point in window coordinates (as SDL's mouse events give them) to the logical screen.
    /// </summary>
    /// <returns>Whether the point is on the shown view (not on a border). The mapped point is set either way.</returns>
    bool WindowToLogical(float windowX, float windowY, float& logicalX, float& logicalY) const;

    /// <summary>Maps a point of the logical screen to window coordinates (for warping and clipping the mouse).</summary>
    void LogicalToWindow(float logicalX, float logicalY, float& windowX, float& windowY) const;

    /// <summary>Maps an output point through a viewport to the logical screen (the pure form of <see cref="WindowToLogical"/>).</summary>
    static bool MapToLogical(const MCViewport& viewport, int logicalWidth, int logicalHeight, float x, float y,
                             float& logicalX, float& logicalY);

    /// <summary>
    /// Port-only: moves a point of the logical screen over a world drawn on a grid of its own (<paramref name="grids"/>,
    /// the last over it: MCPresenter::ShownGrids) to the place of its window the picture shows there (MCDrawnGrid), so
    /// what the player points at is what they see (by less than half a drawn pixel); kept in the world's rectangle. The
    /// rest of <see cref="WindowToLogical"/>'s mapping.
    /// </summary>
    static void OnShownGrids(std::span<const MCShownGrid> grids, float& logicalX, float& logicalY);

    /// <summary>
    /// Port-only: on one axis, a point of the logical screen at <paramref name="screen"/> that
    /// <see cref="OnShownGrids"/> moved to <paramref name="moved"/>: the moved place, but on the screen's first and
    /// last pixels (of the <paramref name="size"/> from <paramref name="first"/>), which keep the screen's. The game
    /// scrolls the view with the mouse there (at the top only on the first: MCGuiInput's ScrollScreen), and with the
    /// smooth camera's place between pixels the picture, and the point with it, moves by up to a window pixel and a
    /// half: over a screen pixel at the closest zoom.
    /// </summary>
    static float KeptOnScreenEdge(float screen, float moved, int32_t first, int32_t size);

    /// <summary>
    /// Tests: called at the start of each <see cref="Present"/>, with the screen as it is about to be shown (frames
    /// drawn inside the game's own loops, such as the logistics screen wipes, are seen too).
    /// </summary>
    std::function<void()> OnPresent;

    /// <summary>Tests: the window taken as minimised (<see cref="Minimised"/>); SDL can't minimise their hidden windows.</summary>
    bool TakenAsMinimised = false;

    /// <summary>Where the shown view lands in the window, in window pixels.</summary>
    MCViewport ShownViewport() const;

private:
    /// <summary>Resizes the window to the screen's size times its scale (windowed, not following the window).</summary>
    void ResizeWindowToScale();
    /// <summary>Makes the screen's buffer and op plane for its size.</summary>
    void MakeScreen();
    /// <summary>
    /// This frame for the presenter: the screen, its ops, its underlays and the colours as shown (marked changed when
    /// they changed since the last frame, or always with <paramref name="allColors"/>).
    /// </summary>
    MCFrame BuildFrame(bool allColors);
    /// <summary>
    /// This frame as it will be shown: the screen, its pixels and ops, the view, the output's size and whether the
    /// screen is sharp (no underlays or colours; <see cref="MCPresenter::FrameLayout"/>).
    /// </summary>
    MCFrame LayoutFrame() const;
    /// <summary>The underlays shown on the screen now (those that lie under it and have pixels).</summary>
    std::vector<MCUnderlay> ScreenUnderlays() const;
    /// <summary>
    /// Ends the colour cycle when palette entries <paramref name="first"/>.. (<paramref name="count"/> of them) cover
    /// any it remaps: setting them replaced the animated colours. Called with the palette lock held.
    /// </summary>
    void EndCycleOver(int first, int count);
    /// <summary>
    /// The size the frame is composited at when the whole screen is shown scaled up (the window's pixels it covers), so
    /// the underlays keep the window's resolution, or, with <see cref="SharpScreen"/>, any view shown scaled up (the
    /// 640x480 screens'); false (and nothing set) otherwise.
    /// </summary>
    bool ScaledOutput(int& width, int& height) const;
    /// <summary>
    /// <see cref="ScaledOutput"/> for the whole screen shown, whatever part of it is shown now: the window pixels it
    /// would cover when the screen follows the window and is shown scaled up; false (and nothing set) otherwise.
    /// </summary>
    bool WholeScreenOutput(int& width, int& height) const;
    /// <summary>The window's size in pixels; false (and nothing set) when it is minimised or has none.</summary>
    bool WindowPixelSize(int& pixelWidth, int& pixelHeight) const;
    /// <summary>The limits the setters give a window-following screen.</summary>
    MCScreenFit ScreenFit() const;
    /// <summary>
    /// Port-only: the draws over the window a frame shows: the menus' (<see cref="SetOverlay"/>), then the cursor over
    /// them (<see cref="SetCursorOver"/>); the same ones again while neither changes, so the presenters keep their
    /// picture. None: nothing over the game's picture.
    /// </summary>
    std::shared_ptr<const MCUiDraws> ShownOverlay();

    /// <summary>The window; the presenter shares it, so it outlives what draws into it.</summary>
    std::shared_ptr<SDL_Window> _Window;
    std::unique_ptr<MCPresenter> _Presenter;
    /// <summary>The screen's op plane (see <see cref="MCRenderer::SetOpPlane"/>).</summary>
    std::shared_ptr<std::vector<uint8_t>> _Ops = std::make_shared<std::vector<uint8_t>>();
    /// <summary>This frame's underlays on the screen, and the colours as shown.</summary>
    std::vector<MCUnderlay> _FrameUnderlays;
    std::array<SDL_Color, 256> _ShownColors{};
    /// <summary>The palette's colours as shown, before the cycle.</summary>
    std::array<SDL_Color, 256> _PaletteColors{};
    /// <summary>Port-only: MCFrame::BeforeColors and MCFrame::BrighteningColors.</summary>
    std::array<SDL_Color, 256> _BeforeColors{};
    std::array<SDL_Color, 256> _BrighteningColors{};

    int _Width = 0;
    int _Height = 0;
    /// <summary>The shown part of the screen.</summary>
    SDL_Rect _View{};
    int _WindowScale = 1;
    /// <summary>The smallest a window-following screen gets.</summary>
    int _MinWidth = 0;
    int _MinHeight = 0;
    /// <summary>The tallest a window-following screen gets (0: no limit).</summary>
    int _MaxHeight = 0;
    bool _FollowDisplayScale = false;
    float _InterfaceScale = 1.0f;
    bool _FollowWindow = false;
    /// <summary>
    /// The screen's window. Its pixels are shared by the screen ports; they are reallocated only when the screen grows
    /// past <see cref="_PixelCapacity"/>, so a smaller screen keeps the pixels the ports share.
    /// </summary>
    std::shared_ptr<MCWindow> _Screen = std::make_shared<MCWindow>();
    /// <summary>How many pixels the screen's pixels hold.</summary>
    size_t _PixelCapacity = 0;

    mutable std::mutex _PaletteLock;
    std::array<MCVfxRgb, 256> _Palette{};
    /// <summary>Port-only: the entries before the game's brightness, and how many times it brightened each.</summary>
    std::array<MCVfxRgb, 256> _Before{};
    std::array<uint8_t, 256> _Brightened{};
    /// <summary>Port-only: <see cref="SetBrightening"/>'s curve (none: each value itself).</summary>
    std::array<uint8_t, 256> _BrighteningCurve = []
    {
        std::array<uint8_t, 256> identity{};

        for (size_t i = 0; i < identity.size(); ++i)
        {
            identity[i] = static_cast<uint8_t>(i);
        }

        return identity;
    }();
    bool _PaletteDirty = true;
    MCColorCycle _Cycle;
    bool _CycleDirty = false;
    float _Gamma = 1.0f;
    float _Brightness = 1.0f;
    /// <summary>The screen fade (<see cref="SetFade"/>).</summary>
    std::atomic<int> _Fade = 0;
    std::atomic<bool> _FadeScales = false;
    /// <summary>The window around the view (<see cref="SetSurround"/>).</summary>
    SDL_Color _Surround{0, 0, 0, SDL_ALPHA_OPAQUE};
    /// <summary>The frames presented (<see cref="Presents"/>).</summary>
    uint64_t _Presents = 0;
    /// <summary>Port-only: the menus' draws over the window (<see cref="SetOverlay"/>).</summary>
    std::shared_ptr<const MCUiDraws> _Overlay;
    /// <summary>Port-only: what gives the menus' draws each frame (<see cref="SetOverlaySource"/>).</summary>
    MCOverlaySource _OverlaySource;
    /// <summary>Port-only: the cursor drawn over the window (<see cref="SetCursorOver"/>).</summary>
    std::optional<MCUiDraw> _CursorOver;
    /// <summary>
    /// Port-only: the draws <see cref="ShownOverlay"/> gave last with the cursor over the menus', and the menus' they
    /// were made from.
    /// </summary>
    std::shared_ptr<const MCUiDraws> _ShownOverlay;
    std::shared_ptr<const MCUiDraws> _ShownMenus;
};
