#include "stdafx.h"
#include "platform/MCSdlPresenter.h"
#include "platform/MCFrameLog.h"

namespace
{
    std::string SdlError(std::string_view what)
    {
        return std::format("{}: {}", what, SDL_GetError());
    }
}

std::expected<std::unique_ptr<MCSdlPresenter>, std::string> MCSdlPresenter::Create(std::shared_ptr<SDL_Window> window,
                                                                                   bool vsync,
                                                                                   const MCPresentation& presentation)
{
    auto presenter = std::make_unique<MCSdlPresenter>(Key{});
    presenter->_Window = std::move(window);
    presenter->_Presentation = presentation;
    presenter->_Renderer.reset(SDL_CreateRenderer(presenter->_Window.get(), nullptr));

    if (presenter->_Renderer == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateRenderer"));
    }

    SDL_SetRenderVSync(presenter->_Renderer.get(), vsync ? 1 : 0);
    presenter->_VSync = vsync;
    presenter->_Palette.reset(SDL_CreatePalette(256));

    if (presenter->_Palette == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreatePalette"));
    }

    return presenter;
}

// The textures go first, then the palette, the renderer and (if the display let it go) the window: the members'
// order.
MCSdlPresenter::~MCSdlPresenter() = default;

std::string MCSdlPresenter::Name() const
{
    return std::format("software ({})", SDL_GetRendererName(_Renderer.get()));
}

void MCSdlPresenter::SetPresentation(const MCPresentation& presentation)
{
    const bool linearChanged = presentation.Linear != _Presentation.Linear;
    _Presentation = presentation;

    if (linearChanged)
    {
        // The RGBA step is made (or dropped) with the textures.
        _Width = 0;
        _Height = 0;
    }

    if (_View.w > 0 && _View.h > 0)
    {
        ApplyPresentation(_View);
    }
}

void MCSdlPresenter::SetVSync(bool on)
{
    SDL_SetRenderVSync(_Renderer.get(), on ? 1 : 0);
    _VSync = on;
}

std::expected<void, std::string> MCSdlPresenter::EnsureTextures(int width, int height)
{
    if (width == _Width && height == _Height && _Texture != nullptr)
    {
        return {};
    }

    _Target.reset();
    _Texture.reset();

    _Width = 0;
    _Height = 0;
    _Texture.reset(
        SDL_CreateTexture(_Renderer.get(), SDL_PIXELFORMAT_INDEX8, SDL_TEXTUREACCESS_STREAMING, width, height));

    if (_Texture == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateTexture(INDEX8)"));
    }

    if (!SDL_SetTexturePalette(_Texture.get(), _Palette.get()))
    {
        return std::unexpected(SdlError("SDL_SetTexturePalette"));
    }

    SDL_SetTextureBlendMode(_Texture.get(), SDL_BLENDMODE_NONE);
    SDL_SetTextureScaleMode(_Texture.get(), SDL_SCALEMODE_NEAREST);

    if (_Presentation.Linear)
    {
        // A palette lookup can't be filtered, so the screen is expanded to RGBA at its own size first.
        _Target.reset(
            SDL_CreateTexture(_Renderer.get(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width, height));

        if (_Target != nullptr)
        {
            SDL_SetTextureBlendMode(_Target.get(), SDL_BLENDMODE_NONE);
            SDL_SetTextureScaleMode(_Target.get(), SDL_SCALEMODE_LINEAR);
        }
    }

    _Width = width;
    _Height = height;
    return {};
}

void MCSdlPresenter::ApplyPresentation(const SDL_Rect& view)
{
    _View = view;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_LETTERBOX;

    if (_Presentation.Stretch)
    {
        mode = SDL_LOGICAL_PRESENTATION_STRETCH;
    }
    else if (_Presentation.IntegerScale)
    {
        mode = SDL_LOGICAL_PRESENTATION_INTEGER_SCALE;
    }

    SDL_SetRenderLogicalPresentation(_Renderer.get(), view.w, view.h, mode);
}

SDL_Rect MCSdlPresenter::ShownRect(const MCFrame& frame)
{
    return frame.ScaledOutput() ? SDL_Rect{0, 0, frame.OutputWidth, frame.OutputHeight} : frame.View;
}

std::expected<void, std::string> MCSdlPresenter::Upload(const MCFrame& frame)
{
    const int width = frame.ScaledOutput() ? frame.OutputWidth : frame.Width;
    const int height = frame.ScaledOutput() ? frame.OutputHeight : frame.Height;

    if (auto made = EnsureTextures(width, height); !made)
    {
        return made;
    }

    if (frame.ColorsChanged || frame.Fade != _Fade || frame.FadeScales != _FadeScales)
    {
        // The screen fade, on the colours: every pixel is a palette index here.
        std::array<SDL_Color, 256> colors;

        for (size_t i = 0; i < colors.size(); ++i)
        {
            const SDL_Color& color = frame.Colors[i];
            colors[i] = MCFadedColor(color, frame.Fade, frame.FadeScales);
        }

        SDL_SetPaletteColors(_Palette.get(), colors.data(), 0, 256);
        _Fade = frame.Fade;
        _FadeScales = frame.FadeScales;
    }

    std::span<const uint8_t> pixels = frame.Pixels;

    if (frame.ScaledOutput())
    {
        // The view at the window's pixels: the UI taken nearest, the underlays at their own resolution.
        MCComposeScaled(frame, _Composed);
        pixels = _Composed;
    }
    else if (!frame.Underlays.empty())
    {
        _Composed.assign(frame.Pixels.begin(),
                         frame.Pixels.begin() + static_cast<ptrdiff_t>(frame.Width) * frame.Height);
        MCRenderer::ComposeUnderlays(frame.Screen.get(), _Composed, MCRect{0, 0, frame.Width - 1, frame.Height - 1});
        pixels = _Composed;
    }

    if (!SDL_UpdateTexture(_Texture.get(), nullptr, pixels.data(), width))
    {
        return std::unexpected(SdlError("SDL_UpdateTexture"));
    }

    if (const SDL_Rect shown = ShownRect(frame);
        shown.x != _View.x || shown.y != _View.y || shown.w != _View.w || shown.h != _View.h)
    {
        ApplyPresentation(shown);
    }

    return {};
}

std::expected<void, std::string> MCSdlPresenter::Present(const MCFrame& frame)
{
    // The frame log's parts: the frame, the menus over it and the show (with the log open, the renderer's queue is run
    // at each part's end, so each part's draws count in it, not in the show).
    std::optional<MCFrameLog::Scope> part(std::in_place, "present.frame");

    if (auto uploaded = Upload(frame); !uploaded)
    {
        return uploaded;
    }

    // Port-only: a frame that can't reach the screen isn't drawn (MCScreenPacing): the window covered, or its Space
    // sliding away, where the renderer's wait for an image lasts a second.
    if (!_Pacing.Reaches(*_Window))
    {
        return {};
    }

    // Its drawing and show, timed: the renderer waits for the screen's image as it starts drawing into it.
    const uint64_t drawStart = SDL_GetPerformanceCounter();

    // Port-only: the window around the view in the frame's surround (the menus' stone colour), faded with the picture.
    const SDL_Color surround = MCFadedSurround(frame);
    SDL_SetRenderDrawColor(_Renderer.get(), surround.r, surround.g, surround.b, surround.a);
    SDL_RenderClear(_Renderer.get());
    const SDL_Rect shown = ShownRect(frame);
    const SDL_FRect view{static_cast<float>(shown.x), static_cast<float>(shown.y), static_cast<float>(shown.w),
                         static_cast<float>(shown.h)};

    if (_Target != nullptr)
    {
        // Converted at the screen's size, then filtered up.
        SDL_SetRenderLogicalPresentation(_Renderer.get(), 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
        SDL_SetRenderTarget(_Renderer.get(), _Target.get());
        SDL_RenderTexture(_Renderer.get(), _Texture.get(), nullptr, nullptr);
        SDL_SetRenderTarget(_Renderer.get(), nullptr);
        ApplyPresentation(shown);
        SDL_RenderClear(_Renderer.get());
        SDL_RenderTexture(_Renderer.get(), _Target.get(), &view, nullptr);
    }
    else
    {
        SDL_RenderTexture(_Renderer.get(), _Texture.get(), &view, nullptr);
    }

    RunQueueForLog();
    // Port-only (the WIP 14 review): menus that can't be drawn are the presenter's failure, said once while it lasts;
    // the frame is still shown (it stopped at them before: the window froze). A frame without them ends it, as the
    // Vulkan presenter's does.
    std::optional<std::string> menusFailed;

    if (frame.Overlay != nullptr && !frame.Overlay->Draws.empty())
    {
        part.emplace("present.menus");
        menusFailed = _MenusFailure.Noted("MCSdlPresenter", DrawOverlay(frame.Overlay, MCUiShown(frame.Fade)));
        RunQueueForLog();
    }
    else
    {
        menusFailed = _MenusFailure.Noted("MCSdlPresenter", {});
    }

    part.emplace("present.show");

    if (!SDL_RenderPresent(_Renderer.get()))
    {
        return std::unexpected(SdlError("SDL_RenderPresent"));
    }

    part.reset();
    _Pacing.Shown(*_Window,
                  static_cast<double>(SDL_GetPerformanceCounter() - drawStart) * 1000.0 /
                      static_cast<double>(SDL_GetPerformanceFrequency()),
                  _VSync);

    // The frame handed to the screen: the frame log's time between these is the screen's (a benchmark's hitches).
    MCFrameLog::Presented();

    if (menusFailed.has_value())
    {
        return std::unexpected(std::move(*menusFailed));
    }

    return {};
}

std::expected<std::vector<SDL_Color>, std::string> MCSdlPresenter::ReadFrame(const MCFrame& frame)
{
    if (auto uploaded = Upload(frame); !uploaded)
    {
        return std::unexpected(uploaded.error());
    }

    // The upload's size: the window pixels of a scaled frame, else the screen's.
    const int width = frame.ScaledOutput() ? frame.OutputWidth : frame.Width;
    const int height = frame.ScaledOutput() ? frame.OutputHeight : frame.Height;
    SDL_Texture* target =
        SDL_CreateTexture(_Renderer.get(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, width, height);

    if (target == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateTexture(read frame)"));
    }

    SDL_SetRenderLogicalPresentation(_Renderer.get(), 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderTarget(_Renderer.get(), target);
    SDL_RenderTexture(_Renderer.get(), _Texture.get(), nullptr, nullptr);
    SDL_Surface* read = SDL_RenderReadPixels(_Renderer.get(), nullptr);
    SDL_SetRenderTarget(_Renderer.get(), nullptr);
    SDL_DestroyTexture(target);
    ApplyPresentation(ShownRect(frame));

    if (read == nullptr)
    {
        return std::unexpected(SdlError("SDL_RenderReadPixels"));
    }

    SDL_Surface* rgba = SDL_ConvertSurface(read, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(read);

    if (rgba == nullptr)
    {
        return std::unexpected(SdlError("SDL_ConvertSurface"));
    }

    std::vector<SDL_Color> pixels(static_cast<size_t>(width) * height);

    for (int y = 0; y < height && y < rgba->h; ++y)
    {
        std::memcpy(pixels.data() + static_cast<size_t>(y) * width,
                    static_cast<const uint8_t*>(rgba->pixels) + static_cast<ptrdiff_t>(y) * rgba->pitch,
                    static_cast<size_t>(std::min(width, rgba->w)) * sizeof(SDL_Color));
    }

    SDL_DestroySurface(rgba);
    return pixels;
}

std::expected<void, std::string> MCSdlPresenter::DrawOverlay(const std::shared_ptr<const MCUiDraws>& overlay,
                                                             float shown)
{
    // The menus' picture is drawn by the CPU where it changed and uploaded there; else the one kept is shown again.
    if (overlay != _OverlayDrawn || _Overlay == nullptr)
    {
        MCFrameLog::Scope part("present.menus.draw");

        if (auto drawn = _Ui.Draw(*overlay); !drawn)
        {
            return drawn;
        }

        _OverlayStale.insert(_OverlayStale.end(), _Ui.Changed().begin(), _Ui.Changed().end());

        if (auto uploaded = UploadOverlay(); !uploaded)
        {
            return uploaded;
        }

        _OverlayDrawn = overlay;
        ++_OverlayUploads;
    }

    // Over the whole window, one picture pixel a window pixel, its colours faded with the frame (premultiplied: the
    // colour scaled, the coverage kept).
    constexpr float Full = 255.0f;
    const auto kept = static_cast<uint8_t>(std::lround(std::clamp(shown, 0.0f, 1.0f) * Full));
    SDL_SetTextureColorMod(_Overlay.get(), kept, kept, kept);
    SDL_SetRenderLogicalPresentation(_Renderer.get(), 0, 0, SDL_LOGICAL_PRESENTATION_DISABLED);
    const SDL_FRect whole{0.0f, 0.0f, static_cast<float>(_Overlay->w), static_cast<float>(_Overlay->h)};
    SDL_RenderTexture(_Renderer.get(), _Overlay.get(), nullptr, &whole);
    ApplyPresentation(_View);
    return {};
}

std::expected<void, std::string> MCSdlPresenter::UploadOverlay()
{
    const SDL_Surface& picture = *_Ui.Picture();

    if (_Overlay == nullptr || _Overlay->w != picture.w || _Overlay->h != picture.h)
    {
        _Overlay.reset(SDL_CreateTexture(_Renderer.get(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                         picture.w, picture.h));

        if (_Overlay == nullptr)
        {
            return std::unexpected(SdlError(std::format("SDL_CreateTexture(the menus, {}x{})", picture.w, picture.h)));
        }

        SDL_SetTextureBlendMode(_Overlay.get(), SDL_BLENDMODE_BLEND_PREMULTIPLIED);
        SDL_SetTextureScaleMode(_Overlay.get(), SDL_SCALEMODE_NEAREST);
        _OverlayWhole = true;
    }

    if (_OverlayWhole)
    {
        _OverlayStale.assign(1, SDL_Rect{0, 0, picture.w, picture.h});
    }

    for (const SDL_Rect& box : _OverlayStale)
    {
        const auto* from = static_cast<const uint8_t*>(picture.pixels) + static_cast<ptrdiff_t>(box.y) * picture.pitch +
                           static_cast<ptrdiff_t>(box.x) * SDL_BYTESPERPIXEL(picture.format);

        if (!SDL_UpdateTexture(_Overlay.get(), &box, from, picture.pitch))
        {
            return std::unexpected(
                SdlError(std::format("SDL_UpdateTexture(the menus, {},{} {}x{})", box.x, box.y, box.w, box.h)));
        }
    }

    _OverlayStale.clear();
    _OverlayWhole = false;
    return {};
}

void MCSdlPresenter::RunQueueForLog()
{
    if (MCFrameLog::Enabled() && !SDL_FlushRenderer(_Renderer.get()))
    {
        SDL_Log("MCSdlPresenter: the frame log's flush of the renderer's queue failed: %s", SDL_GetError());
    }
}

std::expected<std::vector<SDL_Color>, std::string> MCSdlPresenter::ReadOverlay(const MCUiDraws& overlay)
{
    if (auto drawn = _Ui.Draw(overlay); !drawn)
    {
        return std::unexpected(drawn.error());
    }

    // What it drew is uploaded with the next frame's menus (the overlay drawn last is drawn again then).
    _OverlayStale.insert(_OverlayStale.end(), _Ui.Changed().begin(), _Ui.Changed().end());

    if (!_Ui.Changed().empty())
    {
        _OverlayDrawn.reset();
    }

    const SDL_Surface& picture = *_Ui.Picture();
    std::vector<SDL_Color> pixels(static_cast<size_t>(picture.w) * static_cast<size_t>(picture.h));

    for (int y = 0; y < picture.h; ++y)
    {
        std::memcpy(pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(picture.w),
                    static_cast<const uint8_t*>(picture.pixels) + static_cast<ptrdiff_t>(y) * picture.pitch,
                    static_cast<size_t>(picture.w) * sizeof(SDL_Color));
    }

    return pixels;
}

MCViewport MCSdlPresenter::Viewport(int viewWidth, int viewHeight) const
{
    SDL_FRect rect{};

    if (viewWidth == _View.w && viewHeight == _View.h && SDL_GetRenderLogicalPresentationRect(_Renderer.get(), &rect) &&
        rect.w > 0.0f && rect.h > 0.0f)
    {
        return MCViewport{rect.x, rect.y, rect.w, rect.h};
    }

    int width = 0;
    int height = 0;
    SDL_GetRenderOutputSize(_Renderer.get(), &width, &height);
    return MCPresentViewport(width, height, viewWidth, viewHeight, _Presentation);
}
