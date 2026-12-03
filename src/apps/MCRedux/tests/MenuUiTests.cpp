#include "stdafx.h"
#include "MCHdMovieFixture.h"
#include "MCScratchFolder.h"
#include "MCMenusPictures.h"
#include "MCTest.h"
#include "TestGame.h"
#include "gui/MCGuiGlobals.h"
#include "logistics/MCOperationVideo.h"
#include "platform/MCDisplay.h"
#include "platform/MCFrameLog.h"
#include "platform/MCGpuLimits.h"
#include "platform/MCInput.h"
#include "platform/MCUiGpu.h"
#include "platform/MCUiSoftware.h"
#include "platform/MCUtf8Path.h"
#include "platform/MCVulkanShaders.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCHdMovie.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlChecks.h"
#include "ui/MCRmlFlow.h"
#include "ui/MCRmlKit.h"
#include "ui/MCRmlMenus.h"
#include "ui/MCRmlProbe.h"
#include "ui/MCRmlSystem.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>

#include <random>
#include <regex>

// Port-only (SPEC-menus.md, stage 2): the remade menus' building blocks (MCCore's ui/) proved on the probe screen
// (src/res/ui/probe.rml), which no player sees: RmlUi's layout with the app's face, drawn on the software path the same
// on every machine; the layout and legibility checks at every window the players' reports name; a resize; the keys; a
// model's values and list; the mission's layer; and over the game, its whole window on both renderers.

namespace
{
    constexpr float FrameSeconds = 1.0f / 15.0f;
    /// <summary>Frames a change takes to show (the menus' layout, then the presenter's frame).</summary>
    constexpr int32_t SettleFrames = 3;
    /// <summary>The look's class of the tab chosen, and of a list's row picked.</summary>
    constexpr const char* NowClass = "now";
    constexpr const char* PickedClass = "picked";

    using namespace MCMenusPictures;

    constexpr size_t PixelBytes = 4;
    constexpr uint8_t Opaque = 255;

    /// <summary>Why <paramref name="made"/> failed; empty when it didn't.</summary>
    template <typename T> std::string WhyNot(const std::expected<T, std::string>& made)
    {
        return made.has_value() ? std::string() : made.error();
    }

    SDL_Event KeyEvent(uint32_t type, SDL_Keycode key, SDL_Keymod held)
    {
        SDL_Event event{};
        event.type = type;
        event.key.key = key;
        event.key.mod = held;
        event.key.down = type == SDL_EVENT_KEY_DOWN;
        return event;
    }

    /// <summary>An element's id, or its first class when it has none, or its tag.</summary>
    std::string NameOf(const Rml::Element* element)
    {
        if (element == nullptr)
        {
            return "nothing";
        }

        if (!element->GetId().empty())
        {
            return element->GetId();
        }

        const std::string classes = element->GetClassNames();
        return classes.empty() ? element->GetTagName() : classes.substr(0, classes.find(' '));
    }

    /// <summary>
    /// The menus' RmlUi without a window, for a test: the probe shown on the menus' layer at a window's pixels, its
    /// frames timeless (a clock that stays at 0) and silent, drawn on the software path. The probe's 1998 picture
    /// isn't drawn (no game here): what every machine draws alike is the face and the look.
    /// </summary>
    class MCHeadlessProbe
    {
    public:
        MCHeadlessProbe(int32_t width, int32_t height, MCRmlLayer::MCUnit missionUnit = MCRmlMenus::MenusUnit)
        {
            auto made = MCRmlMenus::Create(MCRmlMenus::MCOptions{
                .Width = width, .Height = height, .MissionUnit = std::move(missionUnit), .Sound = [](uint32_t) {}});

            if (!made)
            {
                Error = made.error();
                return;
            }

            Menus = std::move(*made);
            Menus->SetClock([] { return 0.0; });
            Menus->Kit().KeepPlayed(true);
            Probe = Menus->Menus().CreateChild<MCRmlProbe>([](MCRmlProbe&) {});

            if (const auto opened = Probe->Open(); !opened)
            {
                Error = opened.error();
            }
        }

        std::unique_ptr<MCRmlMenus> Menus;
        MCGuiHandle<MCRmlProbe> Probe;
        std::string Error;

        Rml::ElementDocument& Document() const { return Probe->Document()->get(); }
        Rml::Context& Context() const { return Menus->Menus().Context(); }

        /// <summary>Runs <paramref name="frames"/> of the menus' frames; the last's draws.</summary>
        std::shared_ptr<const MCUiDraws> Frames(int32_t frames = SettleFrames)
        {
            std::shared_ptr<const MCUiDraws> draws;

            for (int32_t frame = 0; frame < frames; ++frame)
            {
                draws = Menus->Frame();
            }

            return draws;
        }

        /// <summary>The settled frame drawn on the software path; its picture's hash (0: none drawn).</summary>
        uint32_t Drawn(const std::optional<std::filesystem::path>& save = std::nullopt)
        {
            const std::shared_ptr<const MCUiDraws> draws = Frames();

            if (draws == nullptr)
            {
                return 0;
            }

            if (const auto drawn = _Software.Draw(*draws); !drawn)
            {
                FAIL_CHECK(drawn.error());
                return 0;
            }

            const SDL_Surface& picture = *_Software.Picture();

            // SDL's save takes the surface as changeable; it only reads it.
            if (save.has_value() &&
                !SDL_SavePNG(const_cast<SDL_Surface*>(&picture), MCFileSystem::ToUtf8(*save).c_str()))
            {
                FAIL_CHECK(std::format("the probe's picture can't be saved to {}: {}", save->string(), SDL_GetError()));
            }

            return PictureHash(picture);
        }

        /// <summary>A key pressed and let go (with <paramref name="held"/>), then a frame.</summary>
        void Key(SDL_Keycode key, SDL_Keymod held = SDL_KMOD_NONE)
        {
            Menus->HandleEvent(KeyEvent(SDL_EVENT_KEY_DOWN, key, held));
            Menus->HandleEvent(KeyEvent(SDL_EVENT_KEY_UP, key, held));
            Frames(1);
        }

        /// <summary>Letters typed (a text box takes them), then a frame.</summary>
        void Type(const char* text)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_TEXT_INPUT;
            event.text.text = text;
            Menus->HandleEvent(event);
            Frames(1);
        }

        /// <summary>The mouse moved to window pixel (<paramref name="x"/>, <paramref name="y"/>), then a frame.</summary>
        void MouseTo(float x, float y)
        {
            SDL_Event event{};
            event.type = SDL_EVENT_MOUSE_MOTION;
            event.motion.x = x;
            event.motion.y = y;
            Menus->HandleEvent(event);
            Frames(1);
        }

        /// <summary>What has the keys' focus (its id; nothing: the document).</summary>
        std::string Focused() const
        {
            const Rml::Element* focus = Context().GetFocusElement();
            return focus == nullptr || focus == &Document() ? "nothing" : NameOf(focus);
        }

        /// <summary>Whether the focus ring shows.</summary>
        bool Ringed() const
        {
            const Rml::Element* ring = Document().QuerySelector(".focus-ring");
            return ring != nullptr && ring->IsVisible();
        }

        /// <summary>The tab chosen's words.</summary>
        std::string Tab() const
        {
            const Rml::Element* now = Document().QuerySelector(std::format(".tab.{}", NowClass));
            return now != nullptr ? now->GetInnerRML() : "none";
        }

        /// <summary>The list's rows shown, in order (not the model's row it makes them from, hidden).</summary>
        std::vector<Rml::Element*> Rows() const
        {
            Rml::ElementList rows;
            Document().GetElementsByClassName(rows, "list-row");
            std::erase_if(rows, [](Rml::Element* row) { return !row->IsVisible(); });
            return rows;
        }

        /// <summary>The sounds the kit played since the last call.</summary>
        std::vector<uint32_t> Sounds()
        {
            const std::vector<uint32_t>& played = Menus->Kit().Played();
            std::vector<uint32_t> since(played.begin() + static_cast<ptrdiff_t>(std::min(_Heard, played.size())),
                                        played.end());
            _Heard = played.size();
            return since;
        }

    private:
        MCUiSoftware _Software;
        size_t _Heard = 0;
    };
}

/// <summary>
/// The probe drawn on the software path at 640x480, 1280x720 and 1280x1024: its pictures' hashes the same on every
/// machine (the vendored FreeType's letters on whole pixels, SDL's software renderer), so these are the Mac's and
/// Windows' alike. With <c>--shots &lt;folder&gt;</c> each is saved there.
/// </summary>
TEST_CASE_ISOLATED("menus: the probe screen draws the same on every machine at 4:3, 16:9 and 5:4")
{
    struct MCFrame
    {
        MCWindowSize Window;
        uint32_t Hash;
    };

    constexpr std::array<MCFrame, FrameWindows.size()> Frames = {{
        {FrameWindows[0], 0x0a3f0023},
        {FrameWindows[1], 0x484162d0},
        {FrameWindows[2], 0xb2d6040e},
    }};

    MCHeadlessProbe probe(Frames[0].Window.Width, Frames[0].Window.Height);
    REQUIRE_EQ(probe.Error, "");

    for (const MCFrame& frame : Frames)
    {
        probe.Menus->SetWindow(frame.Window.Width, frame.Window.Height);
        const uint32_t hash =
            probe.Drawn(ShotPath(std::format("menus_probe_{}x{}", frame.Window.Width, frame.Window.Height)));
        CHECK_EQ(std::format("{}x{}: {:#010x}", frame.Window.Width, frame.Window.Height, hash),
                 std::format("{}x{}: {:#010x}", frame.Window.Width, frame.Window.Height, frame.Hash));
    }
}

namespace
{
    /// <summary>Where two pictures first differ (their sizes, or a pixel's bytes in each); nothing: the same bytes.</summary>
    std::string PictureDifference(const SDL_Surface& first, const SDL_Surface& second)
    {
        if (first.w != second.w || first.h != second.h)
        {
            return std::format("{}x{} against {}x{}", first.w, first.h, second.w, second.h);
        }

        for (int y = 0; y < first.h; ++y)
        {
            const auto* a = static_cast<const uint8_t*>(first.pixels) + static_cast<ptrdiff_t>(y) * first.pitch;
            const auto* b = static_cast<const uint8_t*>(second.pixels) + static_cast<ptrdiff_t>(y) * second.pitch;

            for (int x = 0; x < first.w; ++x)
            {
                const size_t at = static_cast<size_t>(x) * PixelBytes;

                if (std::memcmp(a + at, b + at, PixelBytes) != 0)
                {
                    return std::format("pixel {},{}: {:02x}{:02x}{:02x}{:02x} against {:02x}{:02x}{:02x}{:02x}", x, y,
                                       a[at], a[at + 1], a[at + 2], a[at + 3], b[at], b[at + 1], b[at + 2], b[at + 3]);
                }
            }
        }

        return {};
    }

    /// <summary>The pixels the last draw of <paramref name="software"/> drew (its boxes' areas, summed).</summary>
    int64_t ChangedArea(const MCUiSoftware& software)
    {
        int64_t area = 0;

        for (const SDL_Rect& box : software.Changed())
        {
            area += static_cast<int64_t>(box.w) * static_cast<int64_t>(box.h);
        }

        return area;
    }

    /// <summary>The middle of <paramref name="element"/>'s border box, in window pixels.</summary>
    Rml::Vector2f MiddleOf(Rml::Element& element)
    {
        return element.GetAbsoluteOffset(Rml::BoxArea::Border) + element.GetBox().GetSize() / 2.0f;
    }
}

/// <summary>
/// The software path draws again only the boxes a frame changes (MCUiSoftware), and its picture is the one a whole
/// redraw gives, byte for byte: over the mouse moving down the list's rows, the list scrolled, a change of tab, the
/// window opening (its veil over everything) and a hover in it, the window closing and the screen faded (its opacity
/// stepped down and back). A hover draws again only a small part of the window.
/// </summary>
TEST_CASE_ISOLATED("menus: the software path's partial redraw gives a whole redraw's picture, byte for byte")
{
    constexpr MCWindowSize Window = FrameWindows[1];
    constexpr int64_t WindowArea = static_cast<int64_t>(Window.Width) * Window.Height;
    // A hover's redraw: under a tenth of the window (the rows' boxes).
    constexpr int64_t HoverAreaMost = WindowArea / 10;
    // Games enough for the list to scroll.
    constexpr int ScrollingGames = 40;
    MCHeadlessProbe probe(Window.Width, Window.Height);
    REQUIRE_EQ(probe.Error, "");
    probe.Probe->SetGames(MCRmlProbe::SampleGames(ScrollingGames));
    MCUiSoftware kept;
    MCUiSoftware whole;

    // A step's settled frame drawn on the kept picture (only where it changed) and wholly, the two compared; the
    // pixels the kept picture drew.
    const auto drawn = [&](std::string_view step)
    {
        const std::shared_ptr<const MCUiDraws> draws = probe.Frames();
        REQUIRE(draws != nullptr);
        const auto keptDrawn = kept.Draw(*draws);
        REQUIRE_EQ(keptDrawn.has_value() ? std::string() : keptDrawn.error(), "");
        whole.Forget();
        const auto wholeDrawn = whole.Draw(*draws);
        REQUIRE_EQ(wholeDrawn.has_value() ? std::string() : wholeDrawn.error(), "");
        CHECK_EQ(std::format("{}: {}", step, PictureDifference(*kept.Picture(), *whole.Picture())),
                 std::format("{}: ", step));
        return ChangedArea(kept);
    };

    CHECK_EQ(drawn("first"), WindowArea);
    const std::vector<Rml::Element*> rows = probe.Rows();
    REQUIRE(rows.size() > 3);

    // The mouse's first move, onto the first row: the focus ring goes and the mouse's hints show.
    const Rml::Vector2f first = MiddleOf(*rows[0]);
    probe.MouseTo(first.x, first.y);
    CHECK(drawn("the mouse's first move") > 0);

    // On down the rows: each move restyles the row left and the row reached (the picked row looks the same hovered or
    // not), and draws little.
    for (size_t row = 1; row <= 3; ++row)
    {
        const Rml::Vector2f at = MiddleOf(*rows[row]);
        probe.MouseTo(at.x, at.y);
        const int64_t area = drawn(std::format("hover {}", row));
        CHECK(area > 0);
        CHECK(area < HoverAreaMost);
    }

    // The list scrolled a row and a little (the rows cut by its box), then back.
    constexpr float PastRow = 3.0f;
    Rml::Element& list = *probe.Document().GetElementById("list");
    list.SetScrollTop(rows[1]->GetAbsoluteTop() - rows[0]->GetAbsoluteTop() + PastRow);
    CHECK(drawn("scrolled") > 0);
    list.SetScrollTop(0.0f);
    drawn("scrolled back");

    // The next tab.
    probe.Key(SDLK_E);
    CHECK(drawn("tab") > 0);

    // The window, its veil over the whole screen; a hover on its LEAVE; closed.
    probe.Document().GetElementById("window")->Focus(true);
    probe.Key(SDLK_RETURN);
    REQUIRE(static_cast<bool>(probe.Probe->Window()));
    CHECK_EQ(drawn("window"), WindowArea);
    Rml::Element* leave = probe.Probe->Window().Lock()->Document()->get().GetElementById("leave");
    REQUIRE(leave != nullptr);
    const Rml::Vector2f atLeave = MiddleOf(*leave);
    probe.MouseTo(atLeave.x, atLeave.y);
    CHECK(drawn("hover in the window") < HoverAreaMost);
    probe.Key(SDLK_ESCAPE);
    drawn("window closed");

    // A fade: the screen's opacity stepped down, and back.
    for (const char* opacity : {"0.5", "0.25"})
    {
        probe.Document().SetProperty("opacity", opacity);
        drawn(std::format("opacity {}", opacity));
    }

    probe.Document().RemoveProperty("opacity");
    drawn("opacity back");

    // Nothing changed: nothing drawn.
    CHECK_EQ(drawn("again"), 0);
}

namespace
{
    /// <summary>
    /// The software path's draws drawn the plain way, for the tests: every rectangle a copy by SDL's software renderer (a
    /// box its white texel scaled and coloured, a picture its texels scaled), other triangles by its SDL_RenderGeometry,
    /// cut by the draw's scissor, the whole picture each time.
    /// </summary>
    class MCSdlPlain
    {
    public:
        MCSdlPlain(int width, int height)
            : _Surface(SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32))
            , _Renderer(_Surface != nullptr ? SDL_CreateSoftwareRenderer(_Surface.get()) : nullptr)
        {
            _White = Texture(MCUiTexture{.Id = 0, .Width = 1, .Height = 1, .Pixels = {255, 255, 255, 255}});
        }

        ~MCSdlPlain()
        {
            _Textures.clear();
            _White.reset();
            _Renderer.reset();
        }

        MCSdlPlain(const MCSdlPlain&) = delete;
        MCSdlPlain& operator=(const MCSdlPlain&) = delete;

        const SDL_Surface& Draw(const MCUiDraws& draws)
        {
            SDL_Renderer* renderer = _Renderer.get();
            SDL_SetRenderClipRect(renderer, nullptr);
            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
            SDL_RenderClear(renderer);

            for (const MCUiDraw& draw : draws.Draws)
            {
                SDL_Texture* texture = _White.get();

                if (draw.Texture != nullptr)
                {
                    auto& kept = _Textures[draw.Texture->Id];
                    kept = kept != nullptr ? std::move(kept) : Texture(*draw.Texture);
                    texture = kept.get();
                }

                SDL_SetRenderClipRect(renderer, draw.Scissor.has_value() ? &*draw.Scissor : nullptr);

                for (const MCUiPiece& piece : MCUiPieces(draw))
                {
                    if (!piece.Quad.has_value())
                    {
                        constexpr Uint8 Full = 255;
                        MCUiSdlTriangles(draw, piece, _Vertices);
                        SDL_SetTextureColorMod(texture, Full, Full, Full);
                        SDL_SetTextureAlphaMod(texture, Full);
                        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
                        SDL_RenderGeometry(renderer, texture, _Vertices.data(), static_cast<int>(_Vertices.size()),
                                           nullptr, 0);
                        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
                        continue;
                    }

                    const MCUiQuad& quad = *piece.Quad;
                    SDL_SetTextureColorMod(texture, quad.Color[0], quad.Color[1], quad.Color[2]);
                    SDL_SetTextureAlphaMod(texture, quad.Color[3]);
                    const auto toFloat = [](const SDL_Rect& rect)
                    {
                        return SDL_FRect{static_cast<float>(rect.x), static_cast<float>(rect.y),
                                         static_cast<float>(rect.w), static_cast<float>(rect.h)};
                    };

                    const SDL_FRect target = toFloat(quad.Target);
                    SDL_RenderTexture(renderer, texture, quad.Texels.has_value() ? &*quad.Texels : nullptr, &target);
                }
            }

            REQUIRE(SDL_FlushRenderer(renderer));
            return *_Surface;
        }

    private:
        MCSdlHandle<SDL_Texture> Texture(const MCUiTexture& picture)
        {
            MCSdlHandle<SDL_Texture> made(SDL_CreateTexture(_Renderer.get(), SDL_PIXELFORMAT_RGBA32,
                                                            SDL_TEXTUREACCESS_STATIC, picture.Width, picture.Height));
            REQUIRE(made != nullptr);
            REQUIRE(SDL_UpdateTexture(made.get(), nullptr, picture.Pixels.data(),
                                      picture.Width * static_cast<int>(PixelBytes)));
            SDL_SetTextureBlendMode(made.get(), SDL_BLENDMODE_BLEND_PREMULTIPLIED);
            SDL_SetTextureScaleMode(made.get(), picture.Smooth ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
            return made;
        }

        MCSdlHandle<SDL_Surface> _Surface;
        MCSdlHandle<SDL_Renderer> _Renderer;
        MCSdlHandle<SDL_Texture> _White;
        std::unordered_map<uint64_t, MCSdlHandle<SDL_Texture>> _Textures;
        std::vector<SDL_Vertex> _Vertices;
    };

    /// <summary>
    /// Random draws over a window: rectangles as RmlUi draws them (two triangles over four corners), boxes of one colour
    /// and pictures (whole texels, scaled up, down or not, nearest or smooth); and triangles (a gradient's two, a
    /// border's slanted edge, any, and two kinds SDL takes as a rectangle: a box of one colour between triangles, a right
    /// triangle after one sharing two of its corners); some cut by a scissor, some partly outside the window, in
    /// premultiplied colours (some opaque, some nothing).
    /// </summary>
    class MCRandomDraws
    {
    public:
        MCRandomDraws(int width, int height) : _Width(width), _Height(height)
        {
            constexpr int Pictures = 6;
            constexpr int PictureSizeMost = 48;

            for (int i = 0; i < Pictures; ++i)
            {
                auto picture = std::make_shared<MCUiTexture>(MCUiTexture{
                    .Id = static_cast<uint64_t>(i + 1),
                    .Width = Between(1, PictureSizeMost),
                    .Height = Between(1, PictureSizeMost),
                    .Smooth = i % 2 == 0,
                });

                for (int texel = 0; texel < picture->Width * picture->Height; ++texel)
                {
                    const std::array<uint8_t, PixelBytes> color = Color();
                    picture->Pixels.insert(picture->Pixels.end(), color.begin(), color.end());
                }

                _Pictures.push_back(std::move(picture));
            }
        }

        /// <summary>A draw made anew: a rectangle, or (one in three) triangles.</summary>
        MCUiDraw Draw()
        {
            constexpr int Kinds = 3;
            MCUiDraw draw = Between(1, Kinds) == 1 ? Triangles() : Rectangle();
            constexpr int OneIn = 4;

            if (Between(1, OneIn) == 1)
            {
                draw.Scissor = SDL_Rect{Between(0, _Width / 2), Between(0, _Height / 2), Between(1, _Width / 2),
                                        Between(1, _Height / 2)};
            }

            return draw;
        }

        int Between(int low, int high) { return std::uniform_int_distribution<int>(low, high)(_Random); }

    private:
        // Some past the window's edges.
        static constexpr int Beyond = 40;
        static constexpr int SizeMost = 400;

        /// <summary>A place across and one down, some past the window's edges.</summary>
        float Across() { return static_cast<float>(Between(-Beyond, _Width + Beyond)); }
        float Down() { return static_cast<float>(Between(-Beyond, _Height + Beyond)); }

        /// <summary>
        /// Untextured triangles: a gradient's two, a border's slanted edge, any, or two SDL takes as a rectangle.
        /// </summary>
        MCUiDraw Triangles()
        {
            constexpr int Kinds = 5;
            auto geometry = std::make_shared<MCUiGeometry>();
            std::vector<MCUiVertex>& at = geometry->Vertices;
            const auto corner = [this](float x, float y, const std::array<uint8_t, PixelBytes>& color)
            { return MCUiVertex{.X = x, .Y = y, .Color = color}; };
            const float x = Across();
            const float y = Down();
            const auto w = static_cast<float>(Between(1, SizeMost));
            const auto h = static_cast<float>(Between(1, SizeMost));

            switch (Between(1, Kinds))
            {
                case 1:
                {
                    // A vertical gradient: two colours, top and bottom.
                    const std::array<uint8_t, PixelBytes> top = Color();
                    const std::array<uint8_t, PixelBytes> bottom = Color();
                    at = {corner(x, y, top), corner(x + w, y, top), corner(x + w, y + h, bottom),
                          corner(x, y + h, bottom)};
                    geometry->Indices = {0, 1, 2, 0, 2, 3};
                    break;
                }
                case 2:
                {
                    // A border's top edge, its ends slanted, in one colour.
                    constexpr int WidthMost = 8;
                    const auto width = static_cast<float>(Between(1, WidthMost));
                    const std::array<uint8_t, PixelBytes> color = Color();
                    at = {corner(x, y, color), corner(x + w + 2 * width, y, color),
                          corner(x + w + width, y + width, color), corner(x + width, y + width, color)};
                    geometry->Indices = {0, 1, 2, 0, 2, 3};
                    break;
                }
                case 3:
                {
                    // Any triangles, either way round, each corner its own colour.
                    constexpr int Most = 4;

                    for (int i = 0, count = Between(1, Most); i < count; ++i)
                    {
                        for (int k = 0; k < 3; ++k)
                        {
                            geometry->Indices.push_back(static_cast<int32_t>(at.size()));
                            at.push_back(corner(Across(), Down(), Color()));
                        }
                    }

                    break;
                }
                case 4:
                {
                    // A rectangle's lower left or upper right half after a triangle sharing an edge with its right
                    // angle (SDL fills the whole rectangle and leaves the first triangle out: SDL_SW_RenderGeometryRaw
                    // looks only at the corners it names) or its diagonal (SDL draws both, unless the first's third
                    // corner is a right angle too), that third corner sometimes in the same colour.
                    const std::array<uint8_t, PixelBytes> color = Color();
                    const bool lowerLeft = Between(0, 1) == 1;
                    const bool sameColour = Between(0, 1) == 1;
                    at = {corner(x, y, color), lowerLeft ? corner(x, y + h, color) : corner(x + w, y, color),
                          corner(Across(), Down(), sameColour ? color : Color()), corner(x + w, y + h, color)};
                    geometry->Indices = Between(0, 1) == 1 ? std::vector<int32_t>{0, 1, 2, 0, 3, 1}
                                                           : std::vector<int32_t>{0, 3, 2, 0, 3, 1};
                    break;
                }
                default:
                {
                    // A box of one colour between two triangles: not a rectangle to the pieces, one to SDL.
                    const std::array<uint8_t, PixelBytes> color = Color();
                    at = {corner(Across(), Down(), Color()), corner(Across(), Down(), Color()), corner(x, y, color),
                          corner(x + w, y, color),           corner(x + w, y + h, color),       corner(x, y + h, color),
                          corner(Across(), Down(), Color())};
                    geometry->Indices = {0, 1, 2, 2, 3, 4, 2, 4, 5, 5, 6, 0};
                    break;
                }
            }

            return MCUiDraw{.Geometry = std::move(geometry)};
        }

        /// <summary>A rectangle's draw: a box of one colour or a picture.</summary>
        MCUiDraw Rectangle()
        {
            const int x = Between(-Beyond, _Width);
            const int y = Between(-Beyond, _Height);
            const int w = Between(1, SizeMost);
            const int h = Between(1, SizeMost);
            MCUiDraw draw;
            std::array<float, 2> u{0.0f, 0.0f};
            std::array<float, 2> v{0.0f, 0.0f};

            if (Between(0, 1) == 0)
            {
                draw.Texture = _Pictures[static_cast<size_t>(Between(0, static_cast<int>(_Pictures.size()) - 1))];
                const int across = draw.Texture->Width;
                const int down = draw.Texture->Height;
                const int left = Between(0, across - 1);
                const int top = Between(0, down - 1);
                const auto place = [](int texels, int size)
                { return static_cast<float>(texels) / static_cast<float>(size); };
                u = {place(left, across), place(Between(left + 1, across), across)};
                v = {place(top, down), place(Between(top + 1, down), down)};
            }

            const std::array<uint8_t, PixelBytes> color = Color();
            auto geometry = std::make_shared<MCUiGeometry>();
            geometry->Vertices = {
                {.X = static_cast<float>(x), .Y = static_cast<float>(y), .Color = color, .U = u[0], .V = v[0]},
                {.X = static_cast<float>(x + w), .Y = static_cast<float>(y), .Color = color, .U = u[1], .V = v[0]},
                {.X = static_cast<float>(x + w), .Y = static_cast<float>(y + h), .Color = color, .U = u[1], .V = v[1]},
                {.X = static_cast<float>(x), .Y = static_cast<float>(y + h), .Color = color, .U = u[0], .V = v[1]},
            };

            geometry->Indices = {0, 1, 2, 0, 2, 3};
            draw.Geometry = std::move(geometry);
            return draw;
        }

        /// <summary>A premultiplied colour: opaque, nothing, or any alpha with channels no more than it.</summary>
        std::array<uint8_t, PixelBytes> Color()
        {
            constexpr int Kinds = 4;
            const int kind = Between(1, Kinds);
            const int alpha = kind == 1 ? 255 : kind == 2 ? 0 : Between(0, 255);
            const auto channel = [&] { return static_cast<uint8_t>(Between(0, alpha)); };
            return {channel(), channel(), channel(), static_cast<uint8_t>(alpha)};
        }

        int _Width;
        int _Height;
        std::mt19937 _Random{1};
        std::vector<std::shared_ptr<MCUiTexture>> _Pictures;
    };
}

/// <summary>
/// The software path's draws come out as SDL's software renderer draws them, byte for byte: boxes of one colour
/// (MCUiFill, SDL's blend), pictures scaled once and copied after (SDL's scale) and untextured triangles (MCUiTriangle,
/// SDL's), cut by scissors and the window's edges, drawn whole and then, as draws are taken away, changed and added,
/// only where they changed.
/// </summary>
TEST_CASE_ISOLATED("menus: the software path's draws come out as SDL's renderer draws them, byte for byte")
{
    constexpr int Width = 640;
    constexpr int Height = 480;
    constexpr int Draws = 400;
    constexpr int Changes = 12;
    MCRandomDraws random(Width, Height);
    MCUiDraws draws{.Width = Width, .Height = Height};

    for (int i = 0; i < Draws; ++i)
    {
        draws.Draws.push_back(random.Draw());
    }

    MCUiSoftware software;
    MCSdlPlain plain(Width, Height);
    REQUIRE(software.Draw(draws).has_value());
    CHECK_EQ(PictureDifference(*software.Picture(), plain.Draw(draws)), "");

    for (int change = 0; change < Changes; ++change)
    {
        // A few draws taken away, a few changed, a few added.
        constexpr int Each = 3;

        for (int i = 0; i < Each; ++i)
        {
            draws.Draws.erase(draws.Draws.begin() + random.Between(0, static_cast<int>(draws.Draws.size()) - 1));
            draws.Draws[static_cast<size_t>(random.Between(0, static_cast<int>(draws.Draws.size()) - 1))] =
                random.Draw();
            draws.Draws.insert(draws.Draws.begin() + random.Between(0, static_cast<int>(draws.Draws.size())),
                               random.Draw());
        }

        REQUIRE(software.Draw(draws).has_value());
        CHECK(software.Changed().size() > 0);
        CHECK_EQ(std::format("change {}: {}", change, PictureDifference(*software.Picture(), plain.Draw(draws))),
                 std::format("change {}: ", change));
    }
}

/// <summary>
/// The probe at every window the players' reports name, each of its tabs chosen: every element shown inside the
/// window, no two siblings in the flow overlapping, no text spilling from its box (MCRmlChecks::BoxProblems); every
/// text at least 8 units high, at its contrast, off the pictures, whole (MCRmlChecks::Illegible).
/// </summary>
TEST_CASE_ISOLATED("menus: the probe screen lays out and reads at every window the players' reports name")
{
    MCHeadlessProbe probe(PlayersWindows[0].Width, PlayersWindows[0].Height);
    REQUIRE_EQ(probe.Error, "");
    constexpr int TabCount = 3;

    for (const MCWindowSize& window : PlayersWindows)
    {
        probe.Menus->SetWindow(window.Width, window.Height);
        const float unit = MCRmlMenus::MenusUnit(window.Width, window.Height);

        for (int tab = 0; tab < TabCount; ++tab)
        {
            probe.Frames();
            const std::string where = std::format("{}x{}, {}: ", window.Width, window.Height, probe.Tab());
            CHECK_EQ(where + MCRmlChecks::BoxProblems(probe.Context()), where);
            CHECK_EQ(where + MCRmlChecks::Illegible(probe.Context(), unit), where);
            CHECK(!MCRmlChecks::Texts(probe.Context(), unit).empty());
            probe.Key(SDLK_E);
        }
    }
}

/// <summary>A probe resized while shown draws as one shown fresh at the new size: 1280x720 to 1920x1080, and 640x480 to 3440x1440.</summary>
TEST_CASE_ISOLATED("menus: a screen resized while shown draws as one shown fresh at its new size")
{
    struct MCResize
    {
        MCWindowSize From;
        MCWindowSize To;
    };

    constexpr std::array<MCResize, 2> Resizes = {{{{1280, 720}, {1920, 1080}}, {{640, 480}, {3440, 1440}}}};

    for (const MCResize& resize : Resizes)
    {
        uint32_t resized = 0;
        {
            MCHeadlessProbe probe(resize.From.Width, resize.From.Height);
            REQUIRE_EQ(probe.Error, "");
            CHECK(probe.Drawn() != 0);
            probe.Menus->SetWindow(resize.To.Width, resize.To.Height);
            resized = probe.Drawn();
        }

        MCHeadlessProbe fresh(resize.To.Width, resize.To.Height);
        REQUIRE_EQ(fresh.Error, "");
        CHECK_EQ(std::format("{:#010x}", resized), std::format("{:#010x}", fresh.Drawn()));
    }
}

/// <summary>
/// The probe from the keys alone: the focus first on what it names (no ring until a key), Tab and Shift+Tab through
/// its controls in order, the ring on each, gone at the mouse's first move; a stepper's and a switch's Left and Right,
/// a slider's steps into its model; Q and E through the tabs (not while typing in a text box, whose letters are typed);
/// a list's Down to the row below, Enter picking it and pressing the screen's main button once; the window opened by
/// Enter, its Escape closing it; Escape to the screen's way back; and the 1998 sounds of each.
/// </summary>
TEST_CASE_ISOLATED("menus: the probe screen plays from the keys with the 1998 sounds")
{
    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    probe.Frames();
    MCRmlProbe& screen = *probe.Probe;
    int backs = 0;
    screen.Back = [&backs] { ++backs; };

    // The first focus, without its ring until a key is pressed.
    CHECK_EQ(probe.Focused(), "volume");
    CHECK(!probe.Ringed());

    // The slider's steps, into the model.
    const int volume = screen.Volume();
    probe.Key(SDLK_RIGHT);
    CHECK_EQ(screen.Volume(), volume + 5);
    CHECK(probe.Ringed());
    probe.Key(SDLK_LEFT);
    CHECK_EQ(screen.Volume(), volume);
    probe.Sounds();

    // Tab to the stepper; its Left and Right step through its choices, 1998's button press either way.
    probe.Key(SDLK_TAB);
    CHECK_EQ(probe.Focused(), "detail");
    CHECK(probe.Ringed());
    Rml::Element& detail = *probe.Document().GetElementById("detail");
    const int choice = MCRmlKit::Choice(detail);
    probe.Key(SDLK_RIGHT);
    CHECK_EQ(MCRmlKit::Choice(detail), choice + 1);
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::PressSound});
    probe.Key(SDLK_LEFT);
    CHECK_EQ(MCRmlKit::Choice(detail), choice);
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::PressSound});

    // The switch, its press too, and back with Shift+Tab.
    probe.Key(SDLK_TAB);
    CHECK_EQ(probe.Focused(), "music");
    Rml::Element& music = *probe.Document().GetElementById("music");
    probe.Key(SDLK_RIGHT);
    CHECK_EQ(MCRmlKit::Choice(music), 1);
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::PressSound});
    probe.Key(SDLK_TAB, SDL_KMOD_SHIFT);
    CHECK_EQ(probe.Focused(), "detail");
    probe.Key(SDLK_TAB);
    probe.Key(SDLK_TAB);
    CHECK_EQ(probe.Focused(), "name");

    // Q and E are letters in a text box; Enter leaves it.
    const std::string tab = probe.Tab();
    probe.Key(SDLK_E);
    probe.Type("e");
    CHECK_EQ(probe.Tab(), tab);
    probe.Key(SDLK_RETURN);
    CHECK(screen.Name().find('e') != std::string::npos);
    CHECK(probe.Focused() != "name");

    // Q and E through the tabs, with the tab's sound.
    probe.Sounds();
    probe.Key(SDLK_E);
    CHECK_EQ(probe.Tab(), "Games");
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::TabSound});
    probe.Key(SDLK_Q);
    CHECK_EQ(probe.Tab(), "Controls");

    // A list's row, Down to the next, Enter picks it and presses JOIN GAME once.
    const std::vector<Rml::Element*> rows = probe.Rows();
    REQUIRE(rows.size() > 3);
    rows[1]->Focus(true);
    probe.Frames(1);
    probe.Key(SDLK_DOWN);
    REQUIRE_EQ(probe.Context().GetFocusElement(), rows[2]);
    probe.Sounds();
    probe.Key(SDLK_RETURN);
    CHECK_EQ(screen.Picked(), 2);
    CHECK(rows[2]->IsClassSet(PickedClass));
    CHECK_EQ(screen.Joins(), 1);
    CHECK_EQ(screen.Status(), "Joining Game 3");
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::PressSound});

    // HOST GAME is off: its press refused with the 1998 sound, nothing done.
    probe.Document().GetElementById("host")->Focus(true);
    probe.Key(SDLK_RETURN);
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::OffClickSound});

    // The window: opened by Enter, the focus on its first button, Escape closes it and the focus comes back.
    probe.Document().GetElementById("window")->Focus(true);
    probe.Key(SDLK_RETURN);
    REQUIRE(static_cast<bool>(screen.Window()));
    CHECK_EQ(probe.Focused(), "cancel");
    CHECK_EQ(&probe.Menus->Menus().Top()->get(), screen.Window().Lock().get());
    probe.Key(SDLK_ESCAPE);
    CHECK_EQ(backs, 0);
    CHECK_EQ(&probe.Menus->Menus().Top()->get(), static_cast<MCRmlScreen*>(&screen));

    // Escape: the screen's way back, once however long it's held.
    probe.Key(SDLK_ESCAPE);
    CHECK_EQ(backs, 1);
    SDL_Event held = KeyEvent(SDL_EVENT_KEY_DOWN, SDLK_ESCAPE, SDL_KMOD_NONE);
    held.key.repeat = true;
    probe.Menus->HandleEvent(held);
    CHECK_EQ(backs, 1);

    // The mouse's first move takes the ring away.
    probe.Key(SDLK_TAB);
    CHECK(probe.Ringed());
    probe.MouseTo(1.0f, 1.0f);
    CHECK(!probe.Ringed());
}

/// <summary>
/// A text box's select all takes the platform's editing key, Command on the Mac (and Control too), Control elsewhere:
/// what it selects, a letter typed replaces. Copy, cut and paste go the same way (the system's clipboard is left alone
/// here). Command with any other key is still Command.
/// </summary>
TEST_CASE_ISOLATED("menus: a text box selects all with Command on the Mac, Control elsewhere")
{
    constexpr SDL_Keymod EditingKey =
#if defined(__APPLE__)
        SDL_KMOD_GUI;
#else
        SDL_KMOD_CTRL;
#endif

    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    probe.Frames();
    Rml::Element& name = *probe.Document().GetElementById("name");
    const auto value = [&name] { return name.GetAttribute<Rml::String>("value", ""); };

    for (const SDL_Keymod held : std::array<SDL_Keymod, 2>{EditingKey, SDL_KMOD_CTRL})
    {
        name.Focus(true);
        probe.Frames(1);
        REQUIRE_EQ(probe.Focused(), "name");
        name.SetAttribute("value", "Wolf");
        probe.Frames(1);
        probe.Key(SDLK_END);
        probe.Key(SDLK_A, held);
        probe.Type("z");
        CHECK_EQ(value(), "z");
    }

    // Command with Left is the box's own Left still: the cursor one back, not a word's or the line's start.
    name.SetAttribute("value", "ab");
    probe.Frames(1);
    probe.Key(SDLK_END);
    probe.Key(SDLK_LEFT, SDL_KMOD_GUI);
    probe.Type("z");
    CHECK_EQ(value(), "azb");
}

/// <summary>
/// Port-only (the WIP 15 review): a password's box (MCO's locked room's) copies and cuts nothing, with Command on the
/// Mac or Control, as the system's own password fields: RmlUi's text box put its value on the clipboard. A text box
/// still copies (onto the clipboard the test keeps, never the system's).
/// </summary>
TEST_CASE_ISOLATED("menus: a password's box copies and cuts nothing, with Command on the Mac or Control")
{
    constexpr SDL_Keymod EditingKey =
#if defined(__APPLE__)
        SDL_KMOD_GUI;
#else
        SDL_KMOD_CTRL;
#endif
    constexpr std::string_view Password = "hunter2";

    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    MCRmlSystem::KeepClipboardHere(true);
    probe.Frames();
    Rml::Element& box = *probe.Document().GetElementById("name");
    const auto value = [&box] { return box.GetAttribute<Rml::String>("value", ""); };
    const auto selectAll = [&](SDL_Keymod held)
    {
        box.Focus(true);
        probe.Frames(1);
        box.SetAttribute("value", std::string(Password));
        probe.Frames(1);
        probe.Key(SDLK_END);
        probe.Key(SDLK_A, held);
    };

    box.SetAttribute("type", "password");
    probe.Frames(1);

    for (const SDL_Keymod held : std::array<SDL_Keymod, 2>{EditingKey, SDL_KMOD_CTRL})
    {
        selectAll(held);
        probe.Key(SDLK_C, held);
        probe.Key(SDLK_X, held);
        CHECK_EQ(value(), std::string(Password));
        CHECK_EQ(MCRmlSystem::ClipboardKeptHere(), std::string());
    }

    // A text box's copy goes on the clipboard.
    box.SetAttribute("type", "text");
    probe.Frames(1);
    selectAll(EditingKey);
    probe.Key(SDLK_C, EditingKey);
    CHECK_EQ(MCRmlSystem::ClipboardKeptHere(), std::string(Password));
    MCRmlSystem::KeepClipboardHere(false);
}

/// <summary>
/// Every remade switch and stepper plays 1998's button press (0x0f, as its toggles, spinners and option lists did) on
/// a change, on or back, once, whether clicked or stepped by Left and Right; a click on the choice already picked
/// plays nothing; a step past the end (a stepper's dim arrow, Left or Right at the end) plays the refusal of something
/// off (0x33) and changes nothing. A button's press and a tab's sound stay their own.
/// </summary>
TEST_CASE_ISOLATED("menus: a switch's and a stepper's change plays 1998's button press, once")
{
    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    probe.Frames();
    probe.Sounds();
    const std::vector<uint32_t> press = {MCRmlKit::PressSound};
    const std::vector<uint32_t> refusal = {MCRmlKit::OffClickSound};
    const std::vector<uint32_t> none;

    // The stepper's arrows, clicked: back, on, then past its last choice.
    Rml::Element& detail = *probe.Document().GetElementById("detail");
    Rml::ElementList arrows;
    detail.GetElementsByClassName(arrows, "arrow");
    REQUIRE_EQ(arrows.size(), size_t{2});
    const int choice = MCRmlKit::Choice(detail);
    arrows.front()->Click();
    CHECK_EQ(MCRmlKit::Choice(detail), choice - 1);
    CHECK_EQ(probe.Sounds(), press);
    arrows.back()->Click();
    CHECK_EQ(MCRmlKit::Choice(detail), choice);
    CHECK_EQ(probe.Sounds(), press);
    constexpr int StepperLast = 4;
    MCRmlKit::SetChoice(detail, StepperLast);
    CHECK(probe.Sounds().empty());
    arrows.back()->Click();
    CHECK_EQ(MCRmlKit::Choice(detail), StepperLast);
    CHECK_EQ(probe.Sounds(), refusal);

    // The switch's other choice clicked, then the one already picked, then back.
    Rml::Element& music = *probe.Document().GetElementById("music");
    REQUIRE_EQ(MCRmlKit::Choice(music), 0);
    music.GetChild(1)->Click();
    CHECK_EQ(MCRmlKit::Choice(music), 1);
    CHECK_EQ(probe.Sounds(), press);
    music.GetChild(1)->Click();
    CHECK_EQ(MCRmlKit::Choice(music), 1);
    CHECK_EQ(probe.Sounds(), none);
    music.GetChild(0)->Click();
    CHECK_EQ(MCRmlKit::Choice(music), 0);
    CHECK_EQ(probe.Sounds(), press);

    // From the keys: Left at the switch's first choice refused, Right its press.
    music.Focus(true);
    probe.Frames(1);
    probe.Key(SDLK_LEFT);
    CHECK_EQ(MCRmlKit::Choice(music), 0);
    CHECK_EQ(probe.Sounds(), refusal);
    probe.Key(SDLK_RIGHT);
    CHECK_EQ(MCRmlKit::Choice(music), 1);
    CHECK_EQ(probe.Sounds(), press);

    // A tab keeps its own sound.
    probe.Key(SDLK_E);
    CHECK_EQ(probe.Sounds(), std::vector<uint32_t>{MCRmlKit::TabSound});
}

/// <summary>
/// A press that closes its own screen (the window's CANCEL, clicked or pressed by Enter, and Escape, its Back): the
/// screen is destroyed at once, but it and the press's action are let go only once the press is done, so what the
/// action does after the close is still there; then both are gone. The kit keeps no list of its sounds in the game.
/// </summary>
TEST_CASE_ISOLATED("menus: a press that closes its own screen finishes before the screen goes")
{
    // One menus at a time (RmlUi's): the probe's, then the game's.
    {
        MCHeadlessProbe probe(1280, 720);
        REQUIRE_EQ(probe.Error, "");
        probe.Frames();
        MCRmlProbe& screen = *probe.Probe;

        enum class MCPress
        {
            Click,
            Enter,
            Escape
        };

        for (const MCPress press : {MCPress::Click, MCPress::Enter, MCPress::Escape})
        {
            probe.Document().GetElementById("window")->Focus(true);
            probe.Key(SDLK_RETURN);
            const std::weak_ptr<MCRmlScreen> window = screen.Window().Lock();
            REQUIRE(!window.expired());
            REQUIRE_EQ(probe.Focused(), "cancel");
            Rml::Element* cancel = window.lock()->Document()->get().GetElementById("cancel");
            REQUIRE(cancel != nullptr);

            // The window's Back (CANCEL's and Escape's) closes it, then looks at itself and at what it holds.
            auto held = std::make_shared<int>(0);
            const std::weak_ptr<int> heldWatch = held;
            bool destroyedInside = false;
            bool heldInside = false;
            window.lock()->Back =
                [&closing = *window.lock(), held = std::move(held), &heldWatch, &destroyedInside, &heldInside]
            {
                closing.Close();
                destroyedInside = closing.WasDestroyed();
                heldInside = !heldWatch.expired() && *held == 0;
            };

            switch (press)
            {
                case MCPress::Click:
                    cancel->Click();
                    break;
                case MCPress::Enter:
                    probe.Key(SDLK_RETURN);
                    break;
                case MCPress::Escape:
                    probe.Key(SDLK_ESCAPE);
                    break;
            }

            CHECK(destroyedInside);
            CHECK(heldInside);
            CHECK(window.expired());
            CHECK(heldWatch.expired());
            probe.Frames(1);
            REQUIRE(probe.Menus->Menus().Top().has_value());
            CHECK_EQ(&probe.Menus->Menus().Top()->get(), static_cast<MCRmlScreen*>(&screen));
        }
    }

    // In the game (no test asking to keep them) the sounds are played, not kept.
    int played = 0;
    auto made = MCRmlMenus::Create(MCRmlMenus::MCOptions{.Width = 1280,
                                                         .Height = 720,
                                                         .MissionUnit = MCRmlMenus::MenusUnit,
                                                         .Sound = [&played](uint32_t) { ++played; }});
    REQUIRE(made.has_value());
    const std::unique_ptr<MCRmlMenus> menus = std::move(*made);
    menus->SetClock([] { return 0.0; });
    const MCGuiHandle<MCRmlProbe> quiet = menus->Menus().CreateChild<MCRmlProbe>([](MCRmlProbe&) {});
    REQUIRE(quiet->Open().has_value());
    menus->Frame();
    menus->HandleEvent(KeyEvent(SDL_EVENT_KEY_DOWN, SDLK_E, SDL_KMOD_NONE));
    menus->HandleEvent(KeyEvent(SDL_EVENT_KEY_UP, SDLK_E, SDL_KMOD_NONE));
    menus->Frame();
    CHECK_EQ(played, 1);
    CHECK(menus->Kit().Played().empty());
}

/// <summary>
/// Port-only (the WIP 13 review): the kit leaves a hidden screen as it is, its hint line too, and walks it again once
/// it shows, before it's drawn. INTERNET's, kept hidden under a room, was walked every frame (its ring, fades, lists and
/// hint line): its hint line then said nothing once the mouse left it.
/// </summary>
TEST_CASE_ISOLATED("menus: a hidden screen is left as it was until it shows again")
{
    constexpr const char* ShownHint = "data-shown-hint";
    constexpr const char* NoHint = "||";
    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    probe.Frames();
    Rml::Element* join = probe.Document().GetElementById("join");
    Rml::Element* hints = probe.Document().QuerySelector(".mouse-hints");
    REQUIRE(join != nullptr);
    REQUIRE(hints != nullptr);
    const auto hint = [hints] { return hints->GetAttribute<Rml::String>(ShownHint, ""); };

    // The mouse over JOIN GAME: its hint.
    const Rml::Vector2f at = join->GetAbsoluteOffset(Rml::BoxArea::Border) + join->GetBox().GetSize() / 2.0f;
    probe.MouseTo(at.x, at.y);
    const std::string joinHint = hint();
    CHECK(joinHint.ends_with("|Join"));

    // Another screen shown, the probe hidden, the mouse gone: its hint line as it was.
    MCGuiHandle<MCRmlProbe> other = probe.Menus->Menus().CreateChild<MCRmlProbe>([](MCRmlProbe&) {});
    REQUIRE(other->Open().has_value());
    probe.Probe->Hide();
    REQUIRE(other->Shown());
    probe.MouseTo(0.0f, 0.0f);
    // The menus' frames go on (the other screen's), the kit's walk with them.
    REQUIRE(probe.Frames() != nullptr);
    CHECK_EQ(hint(), joinHint);

    // Shown again: walked before its first frame is drawn, the mouse over nothing with a hint.
    other->Hide();
    probe.Probe->Show();
    probe.Frames(1);
    CHECK_EQ(hint(), std::string(NoHint));
}

/// <summary>
/// A screen shows its model: a list's rows made from its rows, an empty list's line, a value's words; and keeps its
/// draws while nothing changes (the software path then keeps its picture), records new ones when something does.
/// </summary>
TEST_CASE_ISOLATED("menus: a screen shows its model and keeps its draws while nothing changes")
{
    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    MCRmlProbe& screen = *probe.Probe;

    screen.SetGames(MCRmlProbe::SampleGames(3));
    probe.Frames();
    CHECK_EQ(probe.Rows().size(), size_t{3});
    CHECK_EQ(probe.Rows()[1]->GetChild(0)->GetInnerRML(), "Game 2");
    CHECK(!probe.Document().QuerySelector(".empty")->IsVisible(true));

    screen.SetGames({});
    probe.Frames();
    CHECK(probe.Rows().empty());
    const Rml::Element* empty = probe.Document().QuerySelector(".empty");
    REQUIRE(empty != nullptr);
    CHECK(empty->IsVisible(true));

    // Unchanged: the same draws, the same object.
    const std::shared_ptr<const MCUiDraws> first = probe.Frames();
    CHECK_EQ(probe.Frames().get(), first.get());

    // A change: new draws.
    screen.SetGames(MCRmlProbe::SampleGames(2));
    CHECK(probe.Frames().get() != first.get());

    // Hidden: none at all.
    screen.Hide();
    CHECK(probe.Frames() == nullptr);
}

/// <summary>
/// The two layers: the menus' unit the window over 640x480, the mission's its own (the mission's INTERFACE SIZE in the
/// game); a screen on each, the mission's drawn under the menus', the keys the menus' while one of theirs shows.
/// </summary>
TEST_CASE_ISOLATED("menus: the mission's layer has its own unit and draws under the menus'")
{
    constexpr float MissionUnit = 2.0f;
    MCHeadlessProbe probe(1280, 720, [](int32_t, int32_t) { return MissionUnit; });
    REQUIRE_EQ(probe.Error, "");
    CHECK_EQ(probe.Menus->Menus().Unit(), 1.5f);
    CHECK_EQ(probe.Menus->Mission().Unit(), MissionUnit);

    const size_t menusDraws = probe.Frames()->Draws.size();
    MCGuiHandle<MCRmlProbe> mission = probe.Menus->Mission().CreateChild<MCRmlProbe>([](MCRmlProbe&) {});
    REQUIRE(mission->Open().has_value());
    const std::shared_ptr<const MCUiDraws> both = probe.Frames();
    CHECK(both->Draws.size() > menusDraws);

    // The mission's letters drawn larger: its title's box taller than the menus' at the same font size.
    Rml::Element* menusTitle = probe.Document().QuerySelector(".title");
    Rml::Element* missionTitle = mission->Document()->get().QuerySelector(".title");
    REQUIRE(menusTitle != nullptr);
    REQUIRE(missionTitle != nullptr);
    CHECK(missionTitle->GetBox().GetSize().y > menusTitle->GetBox().GetSize().y);

    // The mouse on a button with a hint, a screen on each layer: the hint shows, and unchanged frames keep their draws
    // (each layer keeps up its own documents' hint lines).
    Rml::Element* join = probe.Document().GetElementById("join");
    REQUIRE(join != nullptr);
    probe.MouseTo(join->GetAbsoluteLeft() + 2.0f, join->GetAbsoluteTop() + 2.0f);
    const Rml::Element* hints = probe.Document().QuerySelector(".mouse-hints");
    REQUIRE(hints != nullptr);
    CHECK(hints->GetInnerRML().find("Join") != std::string::npos);
    const std::shared_ptr<const MCUiDraws> hovered = probe.Frames();
    CHECK_EQ(probe.Frames().get(), hovered.get());

    // The keys go to the menus' screen while it shows, then to the mission's.
    probe.Key(SDLK_E);
    CHECK_EQ(probe.Tab(), "Games");
    probe.Probe->Hide();
    probe.Key(SDLK_E);
    const Rml::Element* missionTab = mission->Document()->get().QuerySelector(std::format(".tab.{}", NowClass));
    REQUIRE(missionTab != nullptr);
    CHECK_EQ(missionTab->GetInnerRML(), "Games");
}

namespace
{
    /// <summary>A PNG of <paramref name="width"/> x <paramref name="height"/> pixels in one colour, RGB (no alpha) as the menus' opaque art is.</summary>
    void WriteRgbPng(const std::filesystem::path& path, int width, int height, SDL_Color color)
    {
        std::filesystem::create_directories(path.parent_path());
        SDL_Surface* surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGB24);
        REQUIRE(surface != nullptr);
        SDL_FillSurfaceRect(surface, nullptr, SDL_MapSurfaceRGB(surface, color.r, color.g, color.b));
        const bool saved = SDL_SavePNG(surface, MCFileSystem::ToUtf8(path).c_str());
        SDL_DestroySurface(surface);
        REQUIRE(saved);
    }
}

/// <summary>
/// The app's own art (SPEC-menus.md, "The art"): an RGB PNG under the <c>ui</c> folder's <c>art</c>, read whole and
/// opaque; with HD art on, its HD copy in <c>art/hd</c> drawn in its place, smoothly, while RmlUi is told the 1998 size;
/// with HD art off, or no copy, the 1998 picture.
/// </summary>
TEST_CASE("menus: the app's art reads as RGB, its HD copy in its place at the 1998 size")
{
    constexpr int Width = 6;
    constexpr int Height = 4;
    constexpr int HdScale = 4;
    constexpr SDL_Color Painted{40, 80, 120, 255};
    constexpr SDL_Color HdPainted{60, 90, 130, 255};
    const MCScratchFolder scratch("mc_menu_ui_tests", "app-art");
    const std::filesystem::path& folder = scratch.Path();
    WriteRgbPng(folder / "art" / "painting.png", Width, Height, Painted);
    WriteRgbPng(folder / "art" / "hd" / "painting.png", Width * HdScale, Height * HdScale, HdPainted);
    WriteRgbPng(folder / "art" / "plain.png", Width, Height, Painted);
    const MCRmlFiles files(folder);
    CHECK_EQ(MCRmlArt::HdPath("art/painting.png"), "art/hd/painting.png");

    for (const bool hd : {false, true})
    {
        const auto loaded = MCRmlArt::Load("art/painting.png", hd, files);
        REQUIRE(loaded.has_value());
        CHECK_EQ(loaded->Width, Width);
        CHECK_EQ(loaded->Height, Height);
        const MCUiTexture& texture = *loaded->Texture;
        CHECK_EQ(texture.Width, hd ? Width * HdScale : Width);
        CHECK_EQ(texture.Height, hd ? Height * HdScale : Height);
        CHECK_EQ(texture.Smooth, true);
        const SDL_Color want = hd ? HdPainted : Painted;
        REQUIRE(texture.Pixels.size() == static_cast<size_t>(texture.Width * texture.Height) * PixelBytes);
        CHECK_EQ(std::format("{},{},{},{}", texture.Pixels[0], texture.Pixels[1], texture.Pixels[2], texture.Pixels[3]),
                 std::format("{},{},{},255", want.r, want.g, want.b));
    }

    // No HD copy: the 1998 picture with HD art on too; a picture that isn't there, or isn't a PNG, an error.
    const auto plain = MCRmlArt::Load("art/plain.png", true, files);
    REQUIRE(plain.has_value());
    CHECK_EQ(plain->Texture->Width, Width);
    CHECK(!MCRmlArt::Load("art/missing.png", true, files).has_value());
    CHECK(!MCRmlArt::Load("../painting.png", false, files).has_value());
}

/// <summary>
/// Port-only (SPEC-menus.md: a screen fades in once its first frame is whole, every picture in, no late read): pictures
/// read ahead (MCRmlArt::ReadAhead, a screen's as it's prepared) are read and decoded on the menus' readers; their
/// first draw (Load, RmlUi's) takes them made, reading nothing, the HD copy in its place and a missing one's error
/// kept. One drawn isn't read ahead again until RmlUi lets go of its pictures (an HD switch); one being read is shared
/// by a later batch that wants it, and that batch let go of first doesn't drop it (the WIP 16 review: CHOOSE MAP's).
/// </summary>
TEST_CASE("menus: pictures read ahead are made off the game's thread, and their first draw reads nothing")
{
    constexpr int Width = 6;
    constexpr int Height = 4;
    constexpr int HdScale = 4;
    constexpr SDL_Color Painted{40, 80, 120, 255};
    constexpr std::chrono::seconds MostWait{10};
    const MCScratchFolder scratch("mc_menu_ui_tests", "pictures-ahead");
    const std::filesystem::path& folder = scratch.Path();
    WriteRgbPng(folder / "art" / "painting.png", Width, Height, Painted);
    WriteRgbPng(folder / "art" / "hd" / "painting.png", Width * HdScale, Height * HdScale, Painted);
    const MCRmlFiles files(folder);
    const std::vector<std::string> sources{"art/painting.png", "art/missing.png"};
    // What earlier tests drew forgotten, as when the menus start; the pictures made on the readers, as the app's are.
    MCRmlArt::Forget();
    const bool atOnce = MCRmlArt::ReadsAtOnce();
    MCRmlArt::SetReadsAtOnce(false);

    const std::shared_ptr<MCRmlArt::MCPicturesAhead> ahead = MCRmlArt::ReadAhead(sources, true, files);
    CHECK_EQ(ahead->Count(), sources.size());
    // Shared, not read twice: the second batch let go of at once, the first's still come in.
    CHECK_EQ(MCRmlArt::ReadAhead(sources, true, files)->Count(), sources.size());
    const auto until = std::chrono::steady_clock::now() + MostWait;

    while (!ahead->Advance() && std::chrono::steady_clock::now() < until)
    {
        SDL_Delay(1);
    }

    REQUIRE(ahead->Advance());
    const uint64_t read = MCRmlFiles::BytesRead;
    const auto loaded = MCRmlArt::Load("art/painting.png", true, files);
    CHECK_EQ(MCRmlFiles::BytesRead.load(), read);
    REQUIRE(loaded.has_value());
    CHECK_EQ(loaded->Width, Width);
    CHECK_EQ(loaded->Texture->Width, Width * HdScale);
    CHECK(!MCRmlArt::Load("art/missing.png", true, files).has_value());

    // Drawn: not read ahead again, until RmlUi lets go of its pictures; then read for the 1998 art as for HD.
    CHECK_EQ(MCRmlArt::ReadAhead(sources, true, files)->Count(), 0);
    CHECK_EQ(MCRmlArt::ReadAhead(sources, false, files)->Count(), sources.size());
    MCRmlArt::TexturesReleased();
    CHECK_EQ(MCRmlArt::ReadAhead(sources, true, files)->Count(), sources.size());
    MCRmlArt::Forget();
    MCRmlArt::SetReadsAtOnce(atOnce);
}

namespace
{
    /// <summary>The longest the menus' readers are waited for, reading a test's few files ahead.</summary>
    constexpr std::chrono::seconds MostFilesWait{10};

    /// <summary>
    /// The bytes RmlUi's open of <paramref name="path"/> in <paramref name="files"/> gives (none: refused).
    /// </summary>
    std::optional<std::string> OpenedBytes(MCRmlFiles& files, const std::string& path)
    {
        const Rml::FileHandle file = files.Open(path);

        if (file == 0)
        {
            return std::nullopt;
        }

        std::string bytes(files.Length(file), '\0');
        bytes.resize(files.Read(bytes.data(), bytes.size(), file));
        files.Close(file);
        return bytes;
    }
}

/// <summary>
/// Port-only (SPEC-menus.md: no stutter): a document read ahead (MCRmlFiles::ReadAhead, a screen's at its press) and
/// the files its head links are read on the menus' readers; RmlUi's opens of them then read nothing, each read ahead
/// serving one open. A file RmlUi opened already (a style sheet it keeps) isn't read ahead again; one not read ahead
/// is read at its open.
/// </summary>
TEST_CASE("menus: the design system's tokens are written as their values into a sheet as it's read")
{
    const MCRmlFiles::MCTokens tokens =
        MCRmlFiles::ParseTokens("/* --c-old: #000000; */\nbody {\n    --c-cyan: #7cd4ec;\n    --s-8:  8dp ;\n}\n");
    CHECK_EQ(tokens.size(), 2U);
    CHECK_EQ(tokens.at("--c-cyan"), "#7cd4ec");
    CHECK_EQ(tokens.at("--s-8"), "8dp");

    const MCRmlFiles::MCResolved resolved = MCRmlFiles::ResolveTokens(
        ".a { color: var(--c-cyan); margin: var( --s-8 ) 0; border: var(--c-gone); }", tokens);
    CHECK_EQ(resolved.Text, ".a { color: #7cd4ec; margin: 8dp 0; border: var(--c-gone); }");
    CHECK_EQ(resolved.Unknown, std::vector<std::string>{"--c-gone"});
}

namespace
{
    /// <summary>The design system's properties a sheet sets only by a token (SPEC-design-system.md, "Rules").</summary>
    constexpr std::array<std::string_view, 3> TokenOnlyProperties = {"font-size", "font-weight", "letter-spacing"};
    /// <summary>
    /// The properties whose lengths are the design system's spaces, leadings, lines and corners: each a token or 0, but
    /// in a declaration marked as a placement (<see cref="PlaceComment"/>: a page's offset, an optical nudge).
    /// </summary>
    constexpr std::array<std::string_view, 29> MeasuredProperties = {"margin",
                                                                     "margin-top",
                                                                     "margin-right",
                                                                     "margin-bottom",
                                                                     "margin-left",
                                                                     "padding",
                                                                     "padding-top",
                                                                     "padding-right",
                                                                     "padding-bottom",
                                                                     "padding-left",
                                                                     "gap",
                                                                     "row-gap",
                                                                     "column-gap",
                                                                     "line-height",
                                                                     "border",
                                                                     "border-top",
                                                                     "border-right",
                                                                     "border-bottom",
                                                                     "border-left",
                                                                     "border-width",
                                                                     "border-top-width",
                                                                     "border-right-width",
                                                                     "border-bottom-width",
                                                                     "border-left-width",
                                                                     "border-radius",
                                                                     "border-top-left-radius",
                                                                     "border-top-right-radius",
                                                                     "border-bottom-right-radius",
                                                                     "border-bottom-left-radius"};
    /// <summary>A placement's mark after its value, and the word it's kept as when the comments are taken out.</summary>
    constexpr std::string_view PlaceComment = "/* place */";
    constexpr std::string_view PlaceMark = " @place ";

    /// <summary>Each declaration (property, value) in a block of declarations.</summary>
    std::vector<std::pair<std::string, std::string>> Declarations(std::string_view block)
    {
        static const std::regex declaration(R"(([a-z-]+)\s*:\s*([^;]*))");
        std::vector<std::pair<std::string, std::string>> found;
        const std::string text(block);

        for (auto at = std::sregex_iterator(text.begin(), text.end(), declaration); at != std::sregex_iterator(); ++at)
        {
            found.emplace_back((*at)[1].str(), (*at)[2].str());
        }

        return found;
    }

    /// <summary><paramref name="text"/> with its placements' marks kept as words and its other comments left out.</summary>
    std::string Uncommented(std::string_view text)
    {
        static const std::regex comment(R"(/\*[\s\S]*?\*/)");
        std::string marked(text);

        for (size_t at = marked.find(PlaceComment); at != std::string::npos; at = marked.find(PlaceComment, at))
        {
            marked.replace(at, PlaceComment.size(), PlaceMark);
        }

        return std::regex_replace(marked, comment, " ");
    }

    /// <summary>A sheet's declaration blocks (the innermost braces' insides), its comments left out.</summary>
    std::vector<std::string> SheetBlocks(std::string_view sheet)
    {
        const std::string text = Uncommented(sheet);
        std::vector<std::string> blocks;
        std::vector<std::pair<size_t, bool>> open;

        for (size_t at = 0; at < text.size(); ++at)
        {
            if (text[at] == '{')
            {
                if (!open.empty())
                {
                    open.back().second = true;
                }

                open.emplace_back(at, false);
            }
            else if (text[at] == '}' && !open.empty())
            {
                const auto [start, nested] = open.back();
                open.pop_back();

                if (!nested)
                {
                    blocks.push_back(text.substr(start + 1, at - start - 1));
                }
            }
        }

        return blocks;
    }

    /// <summary>A screen's style blocks' and style attributes' declaration blocks.</summary>
    std::vector<std::string> ScreenBlocks(std::string_view screen)
    {
        static const std::regex style(R"(<style[^>]*>([\s\S]*?)</style>)");
        static const std::regex attribute(R"re(style="([^"]*)")re");
        const std::string text(screen);
        std::vector<std::string> blocks;

        for (auto at = std::sregex_iterator(text.begin(), text.end(), style); at != std::sregex_iterator(); ++at)
        {
            std::ranges::move(SheetBlocks((*at)[1].str()), std::back_inserter(blocks));
        }

        for (auto at = std::sregex_iterator(text.begin(), text.end(), attribute); at != std::sregex_iterator(); ++at)
        {
            blocks.push_back(Uncommented((*at)[1].str()));
        }

        return blocks;
    }
}

TEST_CASE("menus: every sheet and screen takes its colours, letters, spaces, lines and corners from the design "
          "system's tokens")
{
    static const std::regex colour(R"(#[0-9a-fA-F]{3,8}\b)");
    // A length not 0 written out (0.5dp, 12dp, -2dp), not a token's.
    static const std::regex length(R"((^|[\s(,])-?(\d*\.\d+|\d*[1-9]\d*(\.\d+)?)(dp|px)\b)");
    static const std::regex token(R"(^\s*var\(\s*--[a-z0-9-]+\s*\)\s*$)");
    const std::filesystem::path folder = MCRmlFiles::AppFolder();
    const MCRmlFiles files(folder);
    const auto tokensSheet = files.ReadFile(MCRmlMenus::TokensFile);
    REQUIRE(tokensSheet.has_value());
    const MCRmlFiles::MCTokens tokens =
        MCRmlFiles::ParseTokens(std::string_view(tokensSheet->data(), tokensSheet->size()));
    REQUIRE(!tokens.empty());
    std::string problems;
    int read = 0;

    for (const auto& entry : std::filesystem::directory_iterator(folder))
    {
        const std::string name = MCFileSystem::ToUtf8(entry.path().filename());
        const bool sheet = entry.path().extension() == ".rcss";

        if ((!sheet && entry.path().extension() != ".rml") || name == MCRmlMenus::TokensFile)
        {
            continue;
        }

        const auto bytes = files.ReadFile(name);
        REQUIRE(bytes.has_value());
        const std::string_view text(bytes->data(), bytes->size());
        ++read;

        for (const std::string& unknown : MCRmlFiles::ResolveTokens(text, tokens).Unknown)
        {
            problems += std::format("{}: {} isn't a token\n", name, unknown);
        }

        for (const std::string& block : sheet ? SheetBlocks(text) : ScreenBlocks(text))
        {
            for (const auto& [property, value] : Declarations(block))
            {
                const bool tokenOnly = std::ranges::find(TokenOnlyProperties, property) != TokenOnlyProperties.end();
                const bool measured = std::ranges::find(MeasuredProperties, property) != MeasuredProperties.end();

                if (std::regex_search(value, colour) ||
                    (tokenOnly && !std::regex_match(value, token) &&
                     value.find_first_not_of("0 ") != std::string::npos) ||
                    (measured && value.find(PlaceMark) == std::string::npos && std::regex_search(value, length)))
                {
                    problems += std::format("{}: {}: {}\n", name, property, value);
                }
            }
        }
    }

    CHECK(read > 0);
    CHECK_EQ(problems, "");
}

TEST_CASE("menus: a document's files read ahead are opened without a read, a style sheet opened before left out")
{
    const std::string document = "<rml><head><link type=\"text/rcss\" href=\"screen.rcss\"/><link type=\"text/rcss\" "
                                 "href=\"shared.rcss\"/></head><body></body></rml>";
    const std::string next = "<rml><head><link type=\"text/rcss\" href=\"shared.rcss\"/></head><body></body></rml>";
    const std::string screenSheet = "body { width: 100%; }";
    const std::string sharedSheet = "div { height: 8px; }";
    const std::string unread = "p { width: 4px; }";
    const MCScratchFolder scratch("mc_menu_ui_tests", "files-ahead");
    const std::filesystem::path& folder = scratch.Path();

    for (const auto& [name, text] :
         {std::pair{"screen.rml", document}, std::pair{"next.rml", next}, std::pair{"screen.rcss", screenSheet},
          std::pair{"shared.rcss", sharedSheet}, std::pair{"unread.rcss", unread}})
    {
        std::ofstream(folder / name, std::ios::binary) << text;
    }

    MCRmlFiles files(folder);
    // The readers' reads counted in BytesRead too: waited for until all of them are in.
    const auto readAhead = [&files](std::string_view path, uint64_t bytes)
    {
        const uint64_t want = MCRmlFiles::BytesRead + bytes;
        files.ReadAhead(path);
        const auto until = std::chrono::steady_clock::now() + MostFilesWait;

        while (MCRmlFiles::BytesRead < want && std::chrono::steady_clock::now() < until)
        {
            SDL_Delay(1);
        }

        CHECK_EQ(MCRmlFiles::BytesRead.load(), want);
    };

    readAhead("screen.rml", document.size() + screenSheet.size() + sharedSheet.size());
    uint64_t read = MCRmlFiles::BytesRead;
    CHECK_EQ(OpenedBytes(files, "screen.rml").value_or(""), document);
    CHECK_EQ(OpenedBytes(files, "screen.rcss").value_or(""), screenSheet);
    CHECK_EQ(OpenedBytes(files, "shared.rcss").value_or(""), sharedSheet);
    CHECK_EQ(MCRmlFiles::BytesRead.load(), read);

    // Each read ahead serves one open: the next reads again.
    CHECK_EQ(OpenedBytes(files, "screen.rml").value_or(""), document);
    CHECK_EQ(MCRmlFiles::BytesRead.load(), read + document.size());
    CHECK_EQ(OpenedBytes(files, "unread.rcss").value_or(""), unread);
    CHECK_EQ(MCRmlFiles::BytesRead.load(), read + document.size() + unread.size());

    // The shared sheet RmlUi opened isn't read ahead with the next document.
    readAhead("next.rml", next.size());
    read = MCRmlFiles::BytesRead;
    CHECK_EQ(OpenedBytes(files, "next.rml").value_or(""), next);
    CHECK_EQ(MCRmlFiles::BytesRead.load(), read);
    CHECK(!OpenedBytes(files, "../screen.rml").has_value());
}

/// <summary>
/// Port-only (SPEC-menus.md: no late read): a document's pictures as a screen reads them ahead: those shown
/// (MCRmlArt::SourcesOf, its fade waiting for them) apart from those it hides now (HiddenSourcesOf: another tab's, a
/// picture its style sheet puts in, read ahead too), and none of a list's template (data-for's, which draws nothing).
/// </summary>
TEST_CASE("menus: a document's hidden pictures are named apart from its shown ones, a list's template's left out")
{
    auto made = MCRmlMenus::Create(MCRmlMenus::MCOptions{.Width = 1280, .Height = 720});
    REQUIRE(made.has_value());
    const std::unique_ptr<MCRmlMenus> menus = std::move(*made);
    Rml::Context& context = menus->Menus().Context();
    Rml::ElementDocument* const document = context.LoadDocumentFromMemory(
        "<rml><head><style>body { width: 100%; height: 100%; } .tile { width: 8px; height: 8px; decorator: "
        "image(art/tile.png); }</style></head><body><img src=\"art/shown.png\"/><div style=\"display: none;\"><img "
        "src=\"art/tab.png\"/><div class=\"tile\"></div></div><div data-for=\"row : rows\" style=\"display: "
        "none;\"><img "
        "src=\"art/row.png\"/></div></body></rml>",
        "sources.rml");
    REQUIRE(document != nullptr);
    document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    context.Update();

    const auto named = [](const std::vector<std::string>& sources, std::string_view name)
    { return std::ranges::count_if(sources, [name](const std::string& source) { return source.ends_with(name); }); };
    const std::vector<std::string> shown = MCRmlArt::SourcesOf(*document);
    const std::vector<std::string> hidden = MCRmlArt::HiddenSourcesOf(*document);
    CHECK_EQ(shown.size(), 1u);
    CHECK_EQ(named(shown, "art/shown.png"), 1);
    CHECK_EQ(hidden.size(), 2u);
    CHECK_EQ(named(hidden, "art/tab.png"), 1);
    CHECK_EQ(named(hidden, "art/tile.png"), 1);
    document->Close();
    context.Update();
}

/// <summary>
/// Port-only: the app's art drawn by its HD copy reads the 1998 file's header alone, for the size RmlUi is told (a
/// painting's 1998 file is read whole only when it's drawn: HD art off, or no copy).
/// </summary>
TEST_CASE("menus: the app's art drawn by its HD copy reads only the 1998 picture's header")
{
    constexpr int Width = 64;
    constexpr int Height = 48;
    constexpr int HdScale = 4;
    // A PNG's signature and its IHDR chunk, up to its width and height.
    constexpr uint64_t PngHeaderBytes = 24;
    constexpr SDL_Color Painted{40, 80, 120, 255};
    const MCScratchFolder scratch("mc_menu_ui_tests", "app-art-header");
    const std::filesystem::path& folder = scratch.Path();
    WriteRgbPng(folder / "art" / "painting.png", Width, Height, Painted);
    WriteRgbPng(folder / "art" / "hd" / "painting.png", Width * HdScale, Height * HdScale, Painted);
    const MCRmlFiles files(folder);
    const uint64_t original = std::filesystem::file_size(folder / "art" / "painting.png");
    const uint64_t copy = std::filesystem::file_size(folder / "art" / "hd" / "painting.png");

    const uint64_t before = MCRmlFiles::BytesRead;
    const auto drawn = MCRmlArt::Load("art/painting.png", true, files);
    REQUIRE(drawn.has_value());
    CHECK_EQ(drawn->Width, Width);
    CHECK_EQ(MCRmlFiles::BytesRead - before, PngHeaderBytes + copy);

    const uint64_t off = MCRmlFiles::BytesRead;
    REQUIRE(MCRmlArt::Load("art/painting.png", false, files).has_value());
    CHECK_EQ(MCRmlFiles::BytesRead - off, original);
}

/// <summary>
/// The app's menus' files are checked at the game's start (Main.cpp, before anything opens): a copy whose ui folder is
/// gone, or lacks or has a damaged face or look, says the menus' files are missing, the reason naming the file, and
/// leaves no menus started (it shows no screen: there are none to fall back to); the app's own folder loads.
/// </summary>
TEST_CASE_ISOLATED("menus: a start whose menus' files don't load says so, naming the file, and opens no menu")
{
    const MCScratchFolder scratch("mc_menu_ui_tests", "files-at-start");
    const std::filesystem::path app = MCRmlFiles::AppFolder();
    REQUIRE(std::filesystem::is_directory(app));
    const std::string bold = "fonts/SairaSemiCondensed-Bold.ttf";
    std::vector<std::string> told;
    const auto tell = [&told](std::string_view words) { told.emplace_back(words); };

    // A copy of the app's folder, changed by <c>change</c>; the reason it doesn't load, or empty when it does.
    int copies = 0;
    const auto reason = [&](const std::function<void(const std::filesystem::path&)>& change)
    {
        const std::filesystem::path folder = scratch.Path() / std::to_string(++copies);
        std::filesystem::copy(app, folder, std::filesystem::copy_options::recursive);
        change(folder);
        const auto checked = MCRmlMenus::CheckFiles(folder);
        // Shut down again whatever the outcome: the game's own may start after.
        CHECK(!MCRmlMenus::Running().has_value());
        CHECK(MCRmlMenus::Create(MCRmlMenus::MCOptions{.Folder = app}).has_value());
        return checked ? std::string() : checked.error();
    };

    const auto write = [](const std::filesystem::path& file, std::string_view bytes)
    {
        std::ofstream stream(file, std::ios::binary | std::ios::trunc);
        stream << bytes;
    };

    CHECK_EQ(reason([](const std::filesystem::path&) {}), std::string());
    CHECK(MCRmlFlow::FilesLoad(app, tell));
    CHECK(told.empty());

    const std::filesystem::path gone = scratch.Path() / "gone";
    CHECK(!MCRmlFlow::FilesLoad(gone, tell));
    CHECK(told == std::vector<std::string>{std::string(MCRmlFlow::FilesMissing)});
    CHECK_EQ(told.front(), "Redux HD's menu files are missing.");
    CHECK(!MCRmlMenus::Running().has_value());
    CHECK(!MCRmlFlow::Showing());
    const auto none = MCRmlMenus::CheckFiles(gone);
    REQUIRE(!none.has_value());
    CHECK(none.error().find("isn't there") != std::string::npos);

    CHECK(reason([&](const std::filesystem::path& folder) { std::filesystem::remove(folder / bold); }).find(bold) !=
          std::string::npos);
    CHECK(reason([&](const std::filesystem::path& folder) { write(folder / bold, "not a face"); }).find(bold) !=
          std::string::npos);

    for (const std::string_view name : {MCRmlMenus::TokensFile, MCRmlMenus::LookFile})
    {
        const std::string sheet(name);
        CHECK(
            reason([&](const std::filesystem::path& folder) { std::filesystem::remove(folder / sheet); }).find(sheet) !=
            std::string::npos);
        CHECK(reason([&](const std::filesystem::path& folder) { write(folder / sheet, ""); }).find("empty") !=
              std::string::npos);
    }
}

namespace
{
    /// <summary>The look's stone (look.rcss's <c>.stone</c>), under the painting.</summary>
    constexpr std::array<uint8_t, PixelBytes> StonePixel = {0x38, 0x3b, 0x3c, 0xff};

    /// <summary>A document of the painting alone over the whole window (look.rcss's <c>.painting</c>).</summary>
    constexpr std::string_view PaintingDocument = "painting_alone.rml";
    constexpr std::string_view PaintingRml =
        R"(<rml><head><link type="text/rcss" href="look.rcss"/></head><body class="painting"></body></rml>)";

    /// <summary>The pixel at (<paramref name="x"/>, <paramref name="y"/>) of an RGBA32 picture.</summary>
    std::array<uint8_t, PixelBytes> PixelAt(const SDL_Surface& picture, int x, int y)
    {
        const auto* at = static_cast<const uint8_t*>(picture.pixels) + static_cast<ptrdiff_t>(y) * picture.pitch +
                         static_cast<ptrdiff_t>(x) * static_cast<ptrdiff_t>(PixelBytes);
        return {at[0], at[1], at[2], at[3]};
    }

    /// <summary>How many of the picture's pixels are the stone's.</summary>
    int64_t StonePixels(const SDL_Surface& picture)
    {
        int64_t stone = 0;

        for (int y = 0; y < picture.h; ++y)
        {
            for (int x = 0; x < picture.w; ++x)
            {
                stone += PixelAt(picture, x, y) == StonePixel ? 1 : 0;
            }
        }

        return stone;
    }
}

/// <summary>
/// The main menu's painting (look.rcss's <c>.painting</c>: <c>image(art/main_menu.png cover)</c>, its height the
/// window's) drawn on the software path with HD art off and on, at the frames' windows and 1024x768: the painting over
/// the whole window, not the stone under it. At 640x480 its cut falls on whole texels (256 in); at the others between
/// texels (1280x720's 149 1/3 in), which the software path gave SDL's textured triangles, whose overflow check dropped
/// them unsaid ("triangle area overflow"): the stone alone. Its middle pixel isn't the stone's, and hardly any are.
/// </summary>
TEST_CASE_ISOLATED("menus: the main menu's painting covers the window on the software path, cut between texels too")
{
    constexpr std::array<MCWindowSize, FrameWindows.size() + 1> Windows = {
        {FrameWindows[0], FrameWindows[1], FrameWindows[2], {1024, 768}}};
    // The painting has the stone's exact colour in few of its pixels, if any: fewer than one in this many.
    constexpr int64_t StoneOneIn = 100;
    const MCScratchFolder scratch("mc_menu_ui_tests", "painting");
    std::filesystem::copy(MCRmlFiles::AppFolder(), scratch.Path(), std::filesystem::copy_options::recursive);

    {
        std::ofstream document(scratch.Path() / PaintingDocument);
        document << PaintingRml;
        REQUIRE(document.good());
    }

    for (const bool hd : {false, true})
    {
        auto made = MCRmlMenus::Create(MCRmlMenus::MCOptions{.Width = Windows[0].Width,
                                                             .Height = Windows[0].Height,
                                                             .Hd = hd,
                                                             .Folder = scratch.Path(),
                                                             .Sound = [](uint32_t) {}});
        REQUIRE_EQ(made.has_value() ? std::string() : made.error(), "");
        const std::unique_ptr<MCRmlMenus> menus = std::move(*made);
        menus->SetClock([] { return 0.0; });
        const MCGuiHandle<MCRmlScreen> screen = menus->Menus().CreateChild<MCRmlScreen>(
            [](MCRmlScreen& painting) { painting.SetDocument(std::string(PaintingDocument)); });
        const auto opened = screen->Open();
        REQUIRE_EQ(opened.has_value() ? std::string() : opened.error(), "");

        for (const MCWindowSize window : Windows)
        {
            const std::string name = std::format("{}x{}{}", window.Width, window.Height, hd ? " HD" : "");
            menus->SetWindow(window.Width, window.Height);
            std::shared_ptr<const MCUiDraws> draws;

            for (int32_t frame = 0; frame < SettleFrames; ++frame)
            {
                draws = menus->Frame();
            }

            REQUIRE(draws != nullptr);
            MCUiSoftware software;
            const auto drawn = software.Draw(*draws);
            REQUIRE_EQ(drawn.has_value() ? std::string() : drawn.error(), "");
            const SDL_Surface& picture = *software.Picture();

            // The HD painting, larger than any of these windows, is drawn from its scaled copy alone: no texture of it
            // at its own size (33.75 MiB) is made.
            if (hd)
            {
                CHECK_EQ(std::format("{}: textures at their own size {}", name, software.TexturesKept()),
                         std::format("{}: textures at their own size 0", name));
            }

            // SDL's save takes the surface as changeable; it only reads it.
            if (const std::optional<std::filesystem::path> path =
                    ShotPath(std::format("menus_painting_{}x{}{}", window.Width, window.Height, hd ? "_hd" : ""));
                path.has_value())
            {
                CHECK(SDL_SavePNG(const_cast<SDL_Surface*>(&picture), MCFileSystem::ToUtf8(*path).c_str()));
            }

            const std::array<uint8_t, PixelBytes> middle = PixelAt(picture, picture.w / 2, picture.h / 2);
            CHECK_EQ(std::format("{}: middle {}", name, middle == StonePixel ? "the stone" : "the painting"),
                     std::format("{}: middle the painting", name));
            CHECK_EQ(std::format("{}: middle's alpha {}", name, middle[3]),
                     std::format("{}: middle's alpha 255", name));
            const int64_t area = static_cast<int64_t>(picture.w) * picture.h;
            CHECK_EQ(
                std::format("{}: the stone {}", name, StonePixels(picture) * StoneOneIn > area ? "shows" : "hidden"),
                std::format("{}: the stone hidden", name));
        }
    }
}

/// <summary>
/// The size a picture over a GPU's largest texture is uploaded at: the HD main menu painting (4608 x 1920) on a Vulkan
/// device of Vulkan's least (4096) scaled to fit, its shape kept; a picture that fits, or no limit, as it is. And the
/// copy as SDL scales it.
/// </summary>
TEST_CASE("menus: a picture over the GPU's largest texture is uploaded scaled down to fit, its shape kept")
{
    constexpr SDL_Point Painting{4608, 1920};
    constexpr SDL_Point PaintingFitted{4096, 1707};
    constexpr SDL_Point Original{1152, 480};
    constexpr int32_t NoLimit = 0;
    constexpr int32_t Long = 100000;
    const auto same = [](const SDL_Point& a, const SDL_Point& b) { return a.x == b.x && a.y == b.y; };

    CHECK(same(MCUiFittedSize(Painting.x, Painting.y, MCGpuLimits::VulkanLeast), PaintingFitted));
    CHECK(same(MCUiFittedSize(Painting.y, Painting.x, MCGpuLimits::VulkanLeast), SDL_Point{1707, 4096}));
    CHECK(same(MCUiFittedSize(Painting.x, Painting.y, MCGpuLimits::MetalLeast), Painting));
    CHECK(same(MCUiFittedSize(Painting.x, Painting.y, NoLimit), Painting));
    CHECK(same(MCUiFittedSize(Original.x, Original.y, MCGpuLimits::VulkanLeast), Original));
    CHECK(same(MCUiFittedSize(Long, 1, MCGpuLimits::VulkanLeast), SDL_Point{MCGpuLimits::VulkanLeast, 1}));

    // A smooth picture's copy, half its size: RGBA32 rows of its own width.
    constexpr int Width = 8;
    constexpr int Height = 4;
    const std::shared_ptr<const MCUiTexture> picture = MCRmlRecorder::MakeTexture(
        Width, Height, std::vector<uint8_t>(static_cast<size_t>(Width) * Height * PixelBytes, Opaque), true);
    const auto scaled = MCUiScaled(*picture, SDL_Rect{0, 0, Width, Height}, Width / 2, Height / 2);
    REQUIRE_EQ(WhyNot(scaled), "");
    CHECK_EQ((*scaled)->w, Width / 2);
    CHECK_EQ((*scaled)->h, Height / 2);
    CHECK_EQ((*scaled)->pitch, Width / 2 * static_cast<int>(PixelBytes));
    CHECK(!MCUiScaled(*picture, SDL_Rect{1, 0, Width, Height}, Width, Height).has_value());
}

namespace
{
    /// <summary>SDL's GPU device of <paramref name="driver"/>; none (why printed) when this machine has none.</summary>
    std::shared_ptr<SDL_GPUDevice> GpuDevice(SDL_GPUShaderFormat format, const char* driver)
    {
        std::shared_ptr<SDL_GPUDevice> device(SDL_CreateGPUDevice(format, false, driver), MCSdlDeleter{});

        if (device == nullptr)
        {
            std::cout << std::format("  (no {} GPU device: {})\n", driver, SDL_GetError());
        }

        return device;
    }

    std::string DeviceName(SDL_GPUDevice& device)
    {
        const char* const name =
            SDL_GetStringProperty(SDL_GetGPUDeviceProperties(&device), SDL_PROP_GPU_DEVICE_NAME_STRING, "");
        return name != nullptr ? name : "";
    }

    /// <summary>The menus' GPU drawing's targets in the tests (RGBA8, as SDL_Color).</summary>
    constexpr SDL_GPUTextureFormat GpuFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;

    /// <summary>What draws on a target in <see cref="GpuReadBack"/>: the command buffer, and the target.</summary>
    using MCGpuDrawing = std::function<std::expected<void, std::string>(SDL_GPUCommandBuffer&, SDL_GPUTexture&)>;

    /// <summary>
    /// A target of <paramref name="width"/> x <paramref name="height"/> on <paramref name="device"/> drawn on by
    /// <paramref name="draw"/>, read back (RGBA8, premultiplied); why not.
    /// </summary>
    std::expected<std::vector<uint8_t>, std::string> GpuReadBack(const std::shared_ptr<SDL_GPUDevice>& device,
                                                                 uint32_t width, uint32_t height,
                                                                 const MCGpuDrawing& draw)
    {
        SDL_GPUTextureCreateInfo info{};
        info.type = SDL_GPU_TEXTURETYPE_2D;
        info.format = GpuFormat;
        info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        info.width = width;
        info.height = height;
        info.layer_count_or_depth = 1;
        info.num_levels = 1;
        const MCGpuHandle<SDL_GPUTexture> target(SDL_CreateGPUTexture(device.get(), &info), MCGpuRelease{device});
        SDL_GPUTransferBufferCreateInfo download{};
        download.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
        download.size = width * height * static_cast<uint32_t>(PixelBytes);
        const MCGpuHandle<SDL_GPUTransferBuffer> buffer(SDL_CreateGPUTransferBuffer(device.get(), &download),
                                                        MCGpuRelease{device});
        SDL_GPUCommandBuffer* const commands = SDL_AcquireGPUCommandBuffer(device.get());

        if (target == nullptr || buffer == nullptr || commands == nullptr)
        {
            return std::unexpected(std::format("a {}x{} target to read back: {}", width, height, SDL_GetError()));
        }

        if (auto drawn = draw(*commands, *target); !drawn)
        {
            SDL_CancelGPUCommandBuffer(commands);
            return std::unexpected(drawn.error());
        }

        SDL_GPUCopyPass* const copy = SDL_BeginGPUCopyPass(commands);
        SDL_GPUTextureRegion region{};
        region.texture = target.get();
        region.w = width;
        region.h = height;
        region.d = 1;
        SDL_GPUTextureTransferInfo to{};
        to.transfer_buffer = buffer.get();
        to.pixels_per_row = width;
        to.rows_per_layer = height;
        SDL_DownloadFromGPUTexture(copy, &region, &to);
        SDL_EndGPUCopyPass(copy);
        SDL_GPUFence* const fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);

        if (fence == nullptr || !SDL_WaitForGPUFences(device.get(), true, &fence, 1))
        {
            return std::unexpected(std::format("the read back's fence: {}", SDL_GetError()));
        }

        SDL_ReleaseGPUFence(device.get(), fence);
        const auto* const mapped =
            static_cast<const uint8_t*>(SDL_MapGPUTransferBuffer(device.get(), buffer.get(), false));

        if (mapped == nullptr)
        {
            return std::unexpected(std::format("the read back's buffer: {}", SDL_GetError()));
        }

        std::vector<uint8_t> pixels(mapped, mapped + download.size);
        SDL_UnmapGPUTransferBuffer(device.get(), buffer.get());
        return pixels;
    }

    /// <summary>
    /// <paramref name="draws"/> drawn by a new MCUiGpu on <paramref name="device"/> over a cleared target of their size,
    /// their colours scaled by <paramref name="shown"/>, read back (RGBA8, premultiplied); why not.
    /// </summary>
    std::expected<std::vector<uint8_t>, std::string> GpuDrawn(const std::shared_ptr<SDL_GPUDevice>& device,
                                                              const MCUiDraws& draws, float shown = 1.0f)
    {
        const auto width = static_cast<uint32_t>(draws.Width);
        const auto height = static_cast<uint32_t>(draws.Height);
        auto ui = MCUiGpu::Create(device);

        if (!ui)
        {
            return std::unexpected(ui.error());
        }

        return GpuReadBack(device, width, height, [&](SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target)
                           { return (*ui)->Draw(commands, target, GpuFormat, width, height, draws, true, shown); });
    }
}

/// <summary>
/// The largest texture SDL's GPU device holds, which a picture over it is scaled down to: Metal's on the Mac; a Vulkan
/// device's own, read from Vulkan by the name SDL gives it (on Windows, and on a Mac with a Vulkan loader, SDL's Vulkan
/// device through MoltenVK); none for a name no device has. On the game's own device, a picture one texel wider than
/// that drawn over a small target: its colour, from the copy that fits. Skipped without a GPU.
/// </summary>
TEST_CASE_ISOLATED("menus: the GPU's largest texture is the device's own, and a picture over it is drawn from a copy")
{
    constexpr int Target = 16;
    constexpr std::array<uint8_t, PixelBytes> Blue{0x0c, 0x34, 0x6c, Opaque};

    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        std::cout << std::format("  (skipped: no video: {})\n", SDL_GetError());
        return;
    }

    CHECK(!MCGpuLimits::VulkanLargestSide("no such device").has_value());

    if (std::shared_ptr<SDL_GPUDevice> device = GpuDevice(MCVulkanShaders::Format, MCVulkanShaders::Driver))
    {
        const int32_t largest = MCGpuLimits::LargestTextureSide(*device);
#ifdef __APPLE__
        CHECK_EQ(largest, MCGpuLimits::MetalLeast);
#else
        const std::expected<int32_t, std::string> own = MCGpuLimits::VulkanLargestSide(DeviceName(*device));
        REQUIRE_EQ(WhyNot(own), "");
        CHECK_EQ(largest, *own);
#endif
        std::vector<uint8_t> pixels(static_cast<size_t>(largest + 1) * PixelBytes);

        for (size_t at = 0; at < pixels.size(); at += PixelBytes)
        {
            std::copy(Blue.begin(), Blue.end(), pixels.begin() + static_cast<ptrdiff_t>(at));
        }

        auto geometry = std::make_shared<MCUiGeometry>();
        const auto corner = [](float x, float y, float u, float v)
        { return MCUiVertex{.X = x, .Y = y, .Color = {Opaque, Opaque, Opaque, Opaque}, .U = u, .V = v}; };
        constexpr auto Side = static_cast<float>(Target);
        geometry->Vertices = {corner(0, 0, 0, 0), corner(Side, 0, 1, 0), corner(Side, Side, 1, 1),
                              corner(0, Side, 0, 1)};
        geometry->Indices = {0, 3, 1, 1, 3, 2};
        MCUiDraws draws{.Width = Target, .Height = Target};
        draws.Draws.push_back(MCUiDraw{
            .Geometry = geometry, .Texture = MCRmlRecorder::MakeTexture(largest + 1, 1, std::move(pixels), false)});
        const std::expected<std::vector<uint8_t>, std::string> drawn = GpuDrawn(device, draws);
        REQUIRE_EQ(WhyNot(drawn), "");
        const size_t middle = (static_cast<size_t>(Target / 2) * Target + Target / 2) * PixelBytes;
        CHECK(std::equal(Blue.begin(), Blue.end(), drawn->begin() + static_cast<ptrdiff_t>(middle)));
    }

    if (const std::shared_ptr<SDL_GPUDevice> vulkan = GpuDevice(SDL_GPU_SHADERFORMAT_SPIRV, "vulkan"))
    {
        const std::expected<int32_t, std::string> side = MCGpuLimits::VulkanLargestSide(DeviceName(*vulkan));
        REQUIRE_EQ(WhyNot(side), "");
        CHECK(*side >= MCGpuLimits::VulkanLeast);
        CHECK_EQ(MCGpuLimits::LargestTextureSide(*vulkan), *side);
        std::cout << std::format("  (Vulkan's {}: {} a side)\n", DeviceName(*vulkan), *side);
    }

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

/// <summary>
/// Port-only (the WIP 13 review): the GPU's menus keep the last draws' vertices. The same draws again, or a frame made
/// again of the same draws (the cursor's), upload nothing; a frame whose last draw moved packs that one alone; another
/// fade packs them all; each picture as the draws drawn whole on a new MCUiGpu. They were packed and uploaded at every
/// present. Skipped without a GPU.
/// </summary>
TEST_CASE_ISOLATED("menus: the GPU draws the same menus again from the vertices kept, and packs only what changed")
{
    constexpr int Target = 16;
    constexpr float Side = 4.0f;
    constexpr float Half = 0.5f;

    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        std::cout << std::format("  (skipped: no video: {})\n", SDL_GetError());
        return;
    }

    if (const std::shared_ptr<SDL_GPUDevice> device = GpuDevice(MCVulkanShaders::Format, MCVulkanShaders::Driver))
    {
        auto made = MCUiGpu::Create(device);
        REQUIRE_EQ(WhyNot(made), "");
        MCUiGpu& ui = **made;
        // Three boxes, each a colour, side by side.
        const auto box = [](float x, std::array<uint8_t, PixelBytes> color)
        {
            auto geometry = std::make_shared<MCUiGeometry>();
            const auto corner = [color](float cx, float cy) { return MCUiVertex{.X = cx, .Y = cy, .Color = color}; };
            geometry->Vertices = {corner(0, 0), corner(Side, 0), corner(Side, Side), corner(0, Side)};
            geometry->Indices = {0, 3, 1, 1, 3, 2};
            return MCUiDraw{.Geometry = geometry, .X = x};
        };

        auto draws = std::make_shared<MCUiDraws>(MCUiDraws{.Width = Target, .Height = Target});
        draws->Draws = {box(0, {Opaque, 0, 0, Opaque}), box(Side, {0, Opaque, 0, Opaque}),
                        box(2 * Side, {0, 0, Opaque, Opaque})};
        const auto kept = [&](const std::shared_ptr<const MCUiDraws>& frame, float shown = 1.0f)
        {
            const auto width = static_cast<uint32_t>(frame->Width);
            const auto height = static_cast<uint32_t>(frame->Height);
            auto drawn =
                GpuReadBack(device, width, height, [&](SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target)
                            { return ui.DrawKept(commands, target, GpuFormat, width, height, frame, true, shown); });
            REQUIRE_EQ(WhyNot(drawn), "");
            return *drawn;
        };

        const auto whole = [&](const MCUiDraws& frame, float shown = 1.0f)
        {
            auto drawn = GpuDrawn(device, frame, shown);
            REQUIRE_EQ(WhyNot(drawn), "");
            return *drawn;
        };

        CHECK(kept(draws) == whole(*draws));
        CHECK_EQ(ui.VertexUploads(), 1u);
        CHECK_EQ(ui.DrawsPacked(), 3u);

        // The same draws again, then a frame made again of them: nothing packed or uploaded.
        CHECK(kept(draws) == whole(*draws));
        CHECK(kept(std::make_shared<MCUiDraws>(*draws)) == whole(*draws));
        CHECK_EQ(ui.VertexUploads(), 1u);
        CHECK_EQ(ui.DrawsPacked(), 3u);

        // The last box moved down: it alone packed, the vertices uploaded again.
        auto moved = std::make_shared<MCUiDraws>(*draws);
        moved->Draws.back().Y = Side;
        CHECK(kept(moved) == whole(*moved));
        CHECK_EQ(ui.VertexUploads(), 2u);
        CHECK_EQ(ui.DrawsPacked(), 4u);

        // Faded by half: drawn from the same vertices (the shader scales the colours), the red box's red halved, its
        // coverage kept.
        const std::vector<uint8_t> faded = kept(moved, Half);
        CHECK(faded == whole(*moved, Half));
        CHECK_EQ(ui.VertexUploads(), 2u);
        CHECK_EQ(ui.DrawsPacked(), 4u);
        constexpr int HalfRed = Opaque / 2;
        constexpr int Rounding = 1;
        const size_t red = (static_cast<size_t>(Side / 2) * Target + static_cast<size_t>(Side / 2)) * PixelBytes;
        REQUIRE(faded.size() > red + 3);
        CHECK(std::abs(static_cast<int>(faded[red]) - HalfRed) <= Rounding);
        CHECK_EQ(static_cast<int>(faded[red + 3]), static_cast<int>(Opaque));
    }

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

/// <summary>
/// Port-only (the WIP 13 review): a live picture's frames (the operation's video's) share one texture on the GPU, each
/// written over the last's: the next frame drawn from it, no texture made; one of another size gets its own. The video
/// made a new 1.4 MB texture for each frame. Skipped without a GPU.
/// </summary>
TEST_CASE_ISOLATED("menus: the GPU writes a live picture's next frame over its last one's texture")
{
    constexpr int Target = 8;

    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        std::cout << std::format("  (skipped: no video: {})\n", SDL_GetError());
        return;
    }

    if (const std::shared_ptr<SDL_GPUDevice> device = GpuDevice(MCVulkanShaders::Format, MCVulkanShaders::Driver))
    {
        auto made = MCUiGpu::Create(device);
        REQUIRE_EQ(WhyNot(made), "");
        MCUiGpu& ui = **made;
        const uint64_t live = MCUiNewLive();
        // A frame of the live picture, all one colour, over the whole target.
        const auto frame = [live](int side, std::array<uint8_t, PixelBytes> color)
        {
            std::vector<uint8_t> pixels;

            for (int at = 0; at < side * side; at++)
            {
                pixels.insert(pixels.end(), color.begin(), color.end());
            }

            auto geometry = std::make_shared<MCUiGeometry>();
            const auto corner = [](float x, float y, float u, float v)
            { return MCUiVertex{.X = x, .Y = y, .Color = {Opaque, Opaque, Opaque, Opaque}, .U = u, .V = v}; };
            constexpr auto Side = static_cast<float>(Target);
            geometry->Vertices = {corner(0, 0, 0, 0), corner(Side, 0, 1, 0), corner(Side, Side, 1, 1),
                                  corner(0, Side, 0, 1)};
            geometry->Indices = {0, 3, 1, 1, 3, 2};
            MCUiDraws draws{.Width = Target, .Height = Target};
            draws.Draws.push_back(
                MCUiDraw{.Geometry = geometry, .Texture = MCUiMakeTexture(side, side, std::move(pixels), false, live)});
            return draws;
        };

        const auto drawn = [&](const MCUiDraws& draws)
        {
            auto read = GpuReadBack(device, Target, Target, [&](SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target)
                                    { return ui.Draw(commands, target, GpuFormat, Target, Target, draws, true); });
            REQUIRE_EQ(WhyNot(read), "");
            return std::vector<uint8_t>(read->begin(), read->begin() + PixelBytes);
        };

        constexpr std::array<uint8_t, PixelBytes> Red{Opaque, 0, 0, Opaque};
        constexpr std::array<uint8_t, PixelBytes> Green{0, Opaque, 0, Opaque};
        constexpr std::array<uint8_t, PixelBytes> Blue{0, 0, Opaque, Opaque};
        const auto as = [](const std::array<uint8_t, PixelBytes>& color)
        { return std::vector<uint8_t>(color.begin(), color.end()); };

        // The first frame, then the next of the same size over its texture.
        const MCUiDraws first = frame(Target, Red);
        CHECK(drawn(first) == as(Red));
        const uint64_t textures = ui.TexturesMade();
        const MCUiDraws next = frame(Target, Green);
        CHECK(drawn(next) == as(Green));
        CHECK_EQ(ui.TexturesMade(), textures);
        CHECK_EQ(ui.TexturesKept(), 1u);

        // The first again (an older frame drawn later): written back over it.
        CHECK(drawn(first) == as(Red));
        CHECK_EQ(ui.TexturesMade(), textures);

        // One of another size: a texture of its own.
        CHECK(drawn(frame(Target / 2, Blue)) == as(Blue));
        CHECK_EQ(ui.TexturesMade(), textures + 1);
    }

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

/// <summary>
/// Port-only (the WIP 14 review): the operation video's HD frames go to the GPU's menus as their planes, which make
/// their colours byte for byte as the CPU made them (SDL's conversion, MCHdMovie::Rgba, then each row through its scan
/// line's table, MCVideoMenu::ScanLinesOver), as release 9 had the game's renderer make them; WIP 14 converted each
/// frame on the game's thread. Random planes in each colour space SDL converts, of odd sizes, under scan lines and not,
/// one frame after another of one live picture in its textures (none made for the next), then at another size; the
/// same draws again make no colours. Planes of every byte too where SDL converts with its C code (not on an x86 CPU).
/// Skipped without a GPU.
/// </summary>
TEST_CASE_ISOLATED("menus: the GPU makes the operation video's HD frames' colours as the CPU made them")
{
    constexpr int32_t Width = 37;
    constexpr int32_t Height = 21;
    // As the game's: an HD frame four times a 1998 interlaced movie's, a scan line for each of its lit rows.
    constexpr int32_t ScanLines = Height / 8;
    constexpr uint32_t Seed = 0x55494d56;
    constexpr uint8_t Index = 0x30;
    constexpr std::array<SDL_Colorspace, 5> Colorspaces = {SDL_COLORSPACE_BT601_LIMITED, SDL_COLORSPACE_BT601_FULL,
                                                           SDL_COLORSPACE_BT709_LIMITED, SDL_COLORSPACE_BT709_FULL,
                                                           SDL_COLORSPACE_BT2020_FULL};

    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        std::cout << std::format("  (skipped: no video: {})\n", SDL_GetError());
        return;
    }

    if (const std::shared_ptr<SDL_GPUDevice> device = GpuDevice(MCVulkanShaders::Format, MCVulkanShaders::Driver))
    {
        auto made = MCUiGpu::Create(device);
        REQUIRE_EQ(WhyNot(made), "");
        MCUiGpu& ui = **made;
        const uint64_t live = MCUiNewLive();
        const auto tablesFor = [](int32_t height)
        {
            return std::make_shared<const std::vector<MCUiScanTable>>(
                MCVideoMenu::ScanTables(MCVideoMenu::ScanLines(height, ScanLines)));
        };

        // The frame drawn by the GPU's menus over a target its size, against the CPU's colours: the bytes that differ.
        const auto differing = [&](const std::shared_ptr<const MCHdArt::Frame>& frame,
                                   const std::shared_ptr<const std::vector<MCUiScanTable>>& tables)
        {
            const auto width = static_cast<uint32_t>(frame->Width);
            const auto height = static_cast<uint32_t>(frame->Height);
            auto draws = std::make_shared<MCUiDraws>(MCUiDraws{.Width = frame->Width, .Height = frame->Height});
            draws->Draws.push_back(MCUiDraw{.Geometry = MCUiPictureRectangle(frame->Width, frame->Height),
                                            .Texture = MCUiMakeMovieTexture(frame, tables, live)});
            const auto gpu =
                GpuReadBack(device, width, height, [&](SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target)
                            { return ui.DrawKept(commands, target, GpuFormat, width, height, draws, true); });
            std::expected<std::vector<uint8_t>, std::string> cpu = MCHdMovie::Rgba(*frame);
            REQUIRE_EQ(WhyNot(gpu), "");
            REQUIRE_EQ(WhyNot(cpu), "");

            if (tables != nullptr)
            {
                MCVideoMenu::ScanLinesOver(*cpu, frame->Width, *tables);
            }

            REQUIRE_EQ(gpu->size(), cpu->size());
            size_t differ = 0;

            for (size_t at = 0; at < gpu->size(); ++at)
            {
                differ += (*gpu)[at] != (*cpu)[at] ? 1 : 0;
            }

            return std::pair{differ, draws};
        };

        std::mt19937 random(Seed);
        const uint64_t movie = MCHdArt::NewFrameId();
        const bool everyByte = !SDL_HasSSE2();
        const std::shared_ptr<const std::vector<MCUiScanTable>> tables = tablesFor(Height);
        std::optional<uint64_t> textures;
        uint64_t frames = 0;

        for (const SDL_Colorspace colorspace : Colorspaces)
        {
            MCTest::Scope scope(std::format("colour space {:#x}", static_cast<uint32_t>(colorspace)));
            const MCHdMovieFixture::PlaneBytes& inTable = SDL_ISCOLORSPACE_LIMITED_RANGE(colorspace)
                                                              ? MCHdMovieFixture::InTableLimited
                                                              : MCHdMovieFixture::InTableFull;

            for (const bool scanned : {true, false})
            {
                const auto frame =
                    MCHdMovieFixture::RandomMovieFrame(random, movie, colorspace, inTable, Width, Height, 1, Index);
                CHECK_EQ(differing(frame, scanned ? tables : nullptr).first, size_t{0});
                frames++;
                // The first frame made the textures; the others went into them.
                textures = textures.value_or(ui.TexturesMade());
                CHECK_EQ(ui.TexturesMade(), *textures);
            }

            if (everyByte)
            {
                const auto frame = MCHdMovieFixture::RandomMovieFrame(
                    random, movie, colorspace, MCHdMovieFixture::EveryByte, Width, Height, 1, Index);
                CHECK_EQ(differing(frame, tables).first, size_t{0});
                frames++;
            }
        }

        CHECK_EQ(ui.MoviesMade(), frames);

        // Another size: textures of its own, its own tables.
        const auto larger =
            MCHdMovieFixture::RandomMovieFrame(random, movie, SDL_COLORSPACE_BT709_LIMITED,
                                               MCHdMovieFixture::InTableLimited, Width + 1, Height + 1, 1, Index);
        const auto [largerDiffer, draws] = differing(larger, tablesFor(Height + 1));
        CHECK_EQ(largerDiffer, size_t{0});
        CHECK_EQ(ui.TexturesMade(), *textures + 1);
        CHECK_EQ(ui.MoviesMade(), frames + 1);

        // The same draws again (a frame of the menus whose video holds): its colours not made again.
        const auto again =
            GpuReadBack(device, static_cast<uint32_t>(Width + 1), static_cast<uint32_t>(Height + 1),
                        [&](SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target)
                        { return ui.DrawKept(commands, target, GpuFormat, Width + 1, Height + 1, draws, true); });
        CHECK_EQ(WhyNot(again), "");
        CHECK_EQ(ui.MoviesMade(), frames + 1);
    }

    SDL_QuitSubSystem(SDL_INIT_VIDEO);
}

namespace
{
    /// <summary>The game's own menus' RmlUi started over the display, the probe shown on its menus' layer; stopped at the end.</summary>
    class MCGameProbe
    {
    public:
        MCGameProbe(MCDisplay& display, bool hd)
        {
            int width = 0;
            int height = 0;
            SDL_GetWindowSizeInPixels(&display.Window(), &width, &height);
            auto started = MCRmlMenus::Start(MCRmlMenus::MCOptions{.Width = width, .Height = height, .Hd = hd});

            if (!started)
            {
                Error = started.error();
                return;
            }

            started->get().SetClock([] { return 0.0; });
            Probe = started->get().Menus().CreateChild<MCRmlProbe>([](MCRmlProbe&) {});

            if (const auto opened = Probe->Open(); !opened)
            {
                Error = opened.error();
            }
        }

        ~MCGameProbe() { MCRmlMenus::Stop(); }
        MCGameProbe(const MCGameProbe&) = delete;
        MCGameProbe& operator=(const MCGameProbe&) = delete;

        MCGuiHandle<MCRmlProbe> Probe;
        std::string Error;
    };

    void RunFrames(int32_t frames)
    {
        for (int32_t frame = 0; frame < frames; ++frame)
        {
            MCTestGame::RunFrame(FrameSeconds);
        }
    }
}

/// <summary>
/// Over the game on the software renderer, the game's own menus' RmlUi: the probe drawn over the logistics screen as
/// each frame is presented, the whole window's picture at 640x480, 1280x720 and 1280x1024 (the 1998 painting from the
/// game's art among it), its hash recorded: the Mac's and Windows' alike with the game's data (the A10, the laptop).
/// The software presenter draws the menus' picture again only when it changes. With <c>--shots</c> each is saved.
/// </summary>
TEST_CASE_ISOLATED("game: the probe screen draws over the game with the 1998 art the same on every machine")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    GRenderer = static_cast<int>(MCRendererKind::Software);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    REQUIRE(display->RendererKind() == MCRendererKind::Software);
    REQUIRE(SetWindowPixels(*display, FrameWindows[0].Width, FrameWindows[0].Height));
    MCGameProbe probe(*display, false);
    REQUIRE_EQ(probe.Error, "");

    // The probe covers the window: at 4:3 and 5:4 (no painting) the same pictures as the headless probe's.
    constexpr std::array<uint32_t, FrameWindows.size()> Hashes = {0x0a3f0023, 0x522ed784, 0xb2d6040e};

    for (size_t i = 0; i < FrameWindows.size(); ++i)
    {
        const MCWindowSize& size = FrameWindows[i];
        REQUIRE(SetWindowPixels(*display, size.Width, size.Height));
        RunFrames(SettleFrames);
        const auto window = display->ReadWindow();
        REQUIRE(window.has_value());
        REQUIRE_EQ(window->Width, size.Width);
        REQUIRE_EQ(window->Height, size.Height);
        CHECK_EQ(std::format("{}x{}: {:#010x}", size.Width, size.Height, PictureHash(*window)),
                 std::format("{}x{}: {:#010x}", size.Width, size.Height, Hashes[i]));

        if (const std::optional<std::filesystem::path> path =
                ShotPath(std::format("game_probe_{}x{}", size.Width, size.Height));
            path.has_value())
        {
            REQUIRE(display->SaveWindowScreenshot(*path).has_value());
        }
    }

    // Nothing changes: the software presenter keeps its picture of the menus.
    const uint64_t redraws = display->OverlayRedraws();
    RunFrames(SettleFrames);
    CHECK_EQ(display->OverlayRedraws(), redraws);

    // Something does: drawn again.
    probe.Probe->SetGames(MCRmlProbe::SampleGames(2));
    RunFrames(SettleFrames);
    CHECK(display->OverlayRedraws() > redraws);
}

/// <summary>
/// On the GPU renderer the menus' draws are on the window itself, and in its recording (MCDisplay::RecordWindow, the
/// tour's whole-window pictures): JOIN GAME's blue where the probe's layout puts it, not the logistics screen under it.
/// Skipped where the GPU renderer isn't there (it fell back to the software one).
/// </summary>
TEST_CASE_ISOLATED("game: the probe screen shows on the GPU renderer's window and in its recording")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    GRenderer = static_cast<int>(MCRendererKind::Vulkan);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);

    if (display->RendererKind() != MCRendererKind::Vulkan)
    {
        return;
    }

    constexpr MCWindowSize Window{1280, 720};
    REQUIRE(SetWindowPixels(*display, Window.Width, Window.Height));
    MCGameProbe probe(*display, false);
    REQUIRE_EQ(probe.Error, "");
    RunFrames(SettleFrames);

    std::optional<MCWindowFrame> taken;
    REQUIRE(display->RecordWindow([&taken](MCWindowFrame&& frame) { taken = std::move(frame); }));
    MCTestGame::RunFrame(FrameSeconds);
    display->ShowPresented();
    display->RecordWindow({});
    REQUIRE(taken.has_value());
    REQUIRE_EQ(taken->Width, Window.Width);
    REQUIRE_EQ(taken->Height, Window.Height);

    // JOIN GAME's middle, in window pixels: the look's main button blue (.button.main, #0c346c).
    Rml::Element* join = probe.Probe->Document()->get().GetElementById("join");
    REQUIRE(join != nullptr);
    const Rml::Vector2f at = join->GetAbsoluteOffset(Rml::BoxArea::Border) + join->GetBox().GetSize() / 2.0f;
    const SDL_Color& pixel = taken->Pixels[static_cast<size_t>(std::lround(at.y)) * static_cast<size_t>(Window.Width) +
                                           static_cast<size_t>(std::lround(at.x))];
    CHECK_EQ(std::format("{:02x}{:02x}{:02x}", pixel.r, pixel.g, pixel.b), "0c346c");

    // Port-only (the WIP 13 review): nothing changes, the menus' vertices aren't uploaded again; something does, they
    // are.
    const uint64_t uploads = display->OverlayRedraws();
    RunFrames(SettleFrames);
    CHECK_EQ(display->OverlayRedraws(), uploads);
    probe.Probe->SetGames(MCRmlProbe::SampleGames(2));
    RunFrames(SettleFrames);
    CHECK(display->OverlayRedraws() > uploads);
}

namespace
{
    /// <summary>The milliseconds from <paramref name="start"/> to <paramref name="end"/> (SDL's performance counter).</summary>
    double Milliseconds(uint64_t start, uint64_t end)
    {
        constexpr double PerSecond = 1000.0;
        return static_cast<double>(end - start) * PerSecond / static_cast<double>(SDL_GetPerformanceFrequency());
    }

    /// <summary>A mouse move to window pixel (<paramref name="x"/>, <paramref name="y"/>), as SDL gives it (points).</summary>
    SDL_Event MouseAt(MCDisplay& display, float x, float y)
    {
        const float density = std::max(SDL_GetWindowPixelDensity(&display.Window()), 1.0f);
        SDL_Event event{};
        event.type = SDL_EVENT_MOUSE_MOTION;
        event.motion.windowID = SDL_GetWindowID(&display.Window());
        event.motion.x = x / density;
        event.motion.y = y / density;
        return event;
    }

    /// <summary>The present's parts in <paramref name="tally"/> (the frame log's), in ms a frame of
    /// <paramref name="frames"/>.</summary>
    std::string PresentParts(const MCFrameLog::MCTally& tally, int32_t frames)
    {
        std::string parts;

        for (const auto& [name, ms] : tally.PartsMs)
        {
            if (name.starts_with("present"))
            {
                parts += std::format("{}{} {:.3f}", parts.empty() ? "" : ", ", name, ms / frames);
            }
        }

        return parts.empty() ? std::string("none") : parts;
    }
}

/// <summary>
/// Tool: <c>--rml-probe &lt;folder&gt;</c> shows the probe screen at <c>--window WxH</c> (1280x720 by default) over the
/// logistics screen, HD art on with the pack (<c>--hd-pack</c>, else the user folder's) or off with <c>--hd-original
/// 1</c>, on the GPU renderer or with <c>--rml-software 1</c> the software one, and saves the whole window's picture
/// into the folder. Then it times <c>--rml-frames</c> frames (200 by default) without vsync, the mouse moving down the
/// list's rows (each frame restyles two): the menus' layout and recording a frame, the present with their draws and
/// without, and their draws drawn alone and read back; and the present's parts from a frame log beside the picture.
/// On the software path also a redraw's time (the boxes changed) and a whole picture's (the median of
/// <c>--rml-whole</c>, 20 by default).
/// </summary>
TEST_CASE_ISOLATED("tool: --rml-probe pictures and times the RmlUi probe screen")
{
    const std::optional<std::string_view> shots = MCTest::Option("rml-probe");

    if (!shots.has_value() || !MCTestGame::Available())
    {
        return;
    }

    const bool software = MCTest::Option("rml-software").has_value();
    const bool hd = !MCTest::Option("hd-original").has_value();
    const std::optional<std::string_view> packOption = MCTest::Option("hd-pack");
    const std::filesystem::path pack = packOption.has_value()
                                           ? std::filesystem::absolute(std::filesystem::path(*packOption))
                                           : std::filesystem::path();
    GRenderer = static_cast<int>(software ? MCRendererKind::Software : MCRendererKind::Vulkan);
    REQUIRE(MCTestGame::StartLogistics());
    const std::shared_ptr<MCDisplay> display = MCInput::Display();
    REQUIRE(display != nullptr);
    std::cout << std::format("  renderer: {}\n", display->RendererName());

    constexpr MCWindowSize DefaultWindow{1280, 720};
    int width = DefaultWindow.Width;
    int height = DefaultWindow.Height;

    if (const std::optional<std::string_view> window = MCTest::Option("window"); window.has_value())
    {
        const size_t x = window->find('x');
        REQUIRE(x != std::string_view::npos);
        std::from_chars(window->data(), window->data() + x, width);
        std::from_chars(window->data() + x + 1, window->data() + window->size(), height);
    }

    REQUIRE(SetWindowPixels(*display, width, height));

    if (hd)
    {
        GHdArt = 1;
        MCHdArt::SetPackFolder(pack);
    }

    MCGameProbe probe(*display, hd);
    REQUIRE_EQ(probe.Error, "");
    MCRmlMenus& menus = MCRmlMenus::Running()->get();
    RunFrames(SettleFrames);
    const std::filesystem::path folder(*shots);
    std::filesystem::create_directories(folder);
    const std::filesystem::path path = folder / std::format("rml_probe_{}x{}_{}_{}.png", width, height,
                                                            software ? "software" : "gpu", hd ? "hd" : "original");
    REQUIRE(display->SaveWindowScreenshot(path).has_value());
    std::cout << std::format("  {}\n  boxes: {}\n  legibility: {}\n", path.string(),
                             MCRmlChecks::BoxProblems(menus.Menus().Context()),
                             MCRmlChecks::Illegible(menus.Menus().Context(), menus.Menus().Unit()));

    constexpr int32_t DefaultFrames = 200;
    int32_t frames = DefaultFrames;

    if (const std::optional<std::string_view> option = MCTest::Option("rml-frames"); option.has_value())
    {
        std::from_chars(option->data(), option->data() + option->size(), frames);
    }

    // The menus' frames recorded here, timed apart from the present (the display's own source off meanwhile).
    display->SetOverlaySource(nullptr);
    Rml::Element* list = probe.Probe->Document()->get().GetElementById("list");
    REQUIRE(list != nullptr);
    const float rowsX = list->GetAbsoluteLeft() + list->GetClientWidth() / 2.0f;
    const float rowsTop = list->GetAbsoluteTop();
    const float rowsHeight = list->GetClientHeight();
    // The mouse's step down the rows each frame, in window pixels.
    constexpr float RowStep = 7.0f;
    // Presents timed alone (no game frame, whose pacing hides the work), without waiting for the display.
    display->SetVSync(false);
    double menusMs = 0.0;
    double withMs = 0.0;
    double readMs = 0.0;
    const uint64_t redrawsBefore = display->OverlayRedraws();
    // The present's parts, each loop's tallied apart, from a frame log beside the picture.
    const std::filesystem::path log = std::filesystem::path(path).replace_extension(".framelog");
    REQUIRE(MCFrameLog::Open(log));
    MCFrameLog::NextFrame();
    MCFrameLog::StartTally();

    std::shared_ptr<const MCUiDraws> lastDraws;

    for (int32_t frame = 0; frame < frames; ++frame)
    {
        MCFrameLog::NextFrame();
        const float y = rowsTop + std::fmod(static_cast<float>(frame) * RowStep, rowsHeight);
        MCInput::HandleEvent(MouseAt(*display, rowsX, y));
        const uint64_t start = SDL_GetPerformanceCounter();
        const std::shared_ptr<const MCUiDraws> draws = menus.FrameFor(width, height);
        lastDraws = draws;
        const uint64_t laid = SDL_GetPerformanceCounter();
        display->SetOverlay(draws);
        REQUIRE(display->Present(false).has_value());
        const uint64_t shown = SDL_GetPerformanceCounter();
        // Drawn alone, offscreen, waited for and read back (a hidden window's GPU frame has no image to draw on).
        REQUIRE(display->ReadOverlay(*draws).has_value());
        menusMs += Milliseconds(start, laid);
        withMs += Milliseconds(laid, shown);
        readMs += Milliseconds(shown, SDL_GetPerformanceCounter());
    }

    // The software presenter's redraws of the menus' picture (the GPU's: its uploads of their vertices).
    const uint64_t redraws = display->OverlayRedraws() - redrawsBefore;
    MCFrameLog::NextFrame();
    const MCFrameLog::MCTally withParts = MCFrameLog::TakeTally();

    // The same without the menus: a present alone, and an empty window's read back.
    const auto empty = std::make_shared<MCUiDraws>(MCUiDraws{.Width = width, .Height = height, .Draws = {}});
    display->SetOverlay(nullptr);
    double withoutMs = 0.0;
    double readEmptyMs = 0.0;
    MCFrameLog::StartTally();

    for (int32_t frame = 0; frame < frames; ++frame)
    {
        MCFrameLog::NextFrame();
        const uint64_t start = SDL_GetPerformanceCounter();
        REQUIRE(display->Present(false).has_value());
        const uint64_t shown = SDL_GetPerformanceCounter();
        REQUIRE(display->ReadOverlay(*empty).has_value());
        withoutMs += Milliseconds(start, shown);
        readEmptyMs += Milliseconds(shown, SDL_GetPerformanceCounter());
    }

    std::cout << std::format(
        "  {} frames at {}x{}, no vsync, ms a frame: the menus' layout and recording {:.3f}; a present {:.3f} with "
        "their draws ({} redrawn by the presenter), {:.3f} without (+{:.3f}); drawn alone and read back "
        "{:.3f}, "
        "an empty window {:.3f} (+{:.3f})\n",
        frames, width, height, menusMs / frames, withMs / frames, redraws, withoutMs / frames,
        (withMs - withoutMs) / frames, readMs / frames, readEmptyMs / frames, (readMs - readEmptyMs) / frames);
    MCFrameLog::NextFrame();
    const MCFrameLog::MCTally withoutParts = MCFrameLog::TakeTally();
    MCFrameLog::Close();
    std::cout << std::format("  the present's parts, ms a frame, with the menus: {}; without: {}\n",
                             PresentParts(withParts, frames), PresentParts(withoutParts, frames));

    // The software path: a redraw's time (only the boxes changed), and a whole picture's drawn on the CPU.
    if (software && redraws > 0 && lastDraws != nullptr)
    {
        const auto drawPart = std::ranges::find(withParts.PartsMs, std::string("present.menus.draw"),
                                                &std::pair<std::string, double>::first);
        const double redrawMs = drawPart != withParts.PartsMs.end() ? drawPart->second / redraws : 0.0;
        constexpr int32_t DefaultWholeRedraws = 20;
        int32_t wholeRedraws = DefaultWholeRedraws;

        if (const std::optional<std::string_view> option = MCTest::Option("rml-whole"); option.has_value())
        {
            std::from_chars(option->data(), option->data() + option->size(), wholeRedraws);
        }

        MCUiSoftware whole;
        std::vector<double> wholeMs;

        for (int32_t i = 0; i < std::max(wholeRedraws, 1); ++i)
        {
            whole.Forget();
            const uint64_t start = SDL_GetPerformanceCounter();
            REQUIRE(whole.Draw(*lastDraws).has_value());
            wholeMs.push_back(Milliseconds(start, SDL_GetPerformanceCounter()));
        }

        std::ranges::sort(wholeMs);
        std::cout << std::format(
            "  the software path: a redraw {:.3f} ms (of {}, the boxes changed, uploaded); a whole "
            "picture drawn {:.3f} ms (the median of {})\n",
            redrawMs, redraws, wholeMs[wholeMs.size() / 2], wholeMs.size());
    }

    GHdArt = 0;
    MCHdArt::SetPackFolder({});
}

/// <summary>
/// Port-only (hotfix 0.8.1; the first tester's report): Alt+Enter, either Enter, is the game's switch between full
/// screen and a window on every screen: the menus leave it to the game (gui/MCGuiInput.cpp's WindowProc), its letting go
/// too, and press no button with it; Enter alone still presses the button with the keys' focus.
/// </summary>
TEST_CASE_ISOLATED("menus: Alt+Enter is left to the game's full screen switch and presses no button")
{
    MCHeadlessProbe probe(1280, 720);
    REQUIRE_EQ(probe.Error, "");
    probe.Frames();
    MCRmlProbe& screen = *probe.Probe;
    probe.Document().GetElementById("window")->Focus(true);
    probe.Frames(1);

    // Each Enter's press and its letting go, the game's: its key state never keeps it held, whether Alt is let go
    // first or after.
    const auto key = [](uint32_t type, std::pair<SDL_Keycode, SDL_Scancode> enter, SDL_Keymod held)
    {
        SDL_Event event = KeyEvent(type, enter.first, held);
        event.key.scancode = enter.second;
        return event;
    };

    for (const std::pair<SDL_Keycode, SDL_Scancode> enter :
         {std::pair{SDLK_RETURN, SDL_SCANCODE_RETURN}, std::pair{SDLK_KP_ENTER, SDL_SCANCODE_KP_ENTER}})
    {
        const MCTest::Scope scope{std::format("key {}", enter.first)};
        CHECK(!probe.Menus->HandleEvent(key(SDL_EVENT_KEY_DOWN, enter, SDL_KMOD_LALT)));
        CHECK(!probe.Menus->HandleEvent(key(SDL_EVENT_KEY_UP, enter, SDL_KMOD_LALT)));
        CHECK(!probe.Menus->HandleEvent(key(SDL_EVENT_KEY_DOWN, enter, SDL_KMOD_LALT)));
        CHECK(!probe.Menus->HandleEvent(key(SDL_EVENT_KEY_UP, enter, SDL_KMOD_NONE)));
        probe.Frames(1);
        CHECK(!static_cast<bool>(screen.Window()));
        CHECK_EQ(probe.Focused(), "window");
    }

    // A plain Enter, the menus': its press and its letting go.
    const std::pair enter{SDLK_RETURN, SDL_SCANCODE_RETURN};
    CHECK(probe.Menus->HandleEvent(key(SDL_EVENT_KEY_DOWN, enter, SDL_KMOD_NONE)));
    CHECK(probe.Menus->HandleEvent(key(SDL_EVENT_KEY_UP, enter, SDL_KMOD_NONE)));
    probe.Frames(1);
    CHECK(static_cast<bool>(screen.Window()));
}

/// <summary>
/// Port-only (hotfix 0.8.1; the first tester's touch screen): a finger on a touch screen dragged up a list scrolls it
/// as far as the finger went and picks nothing; a tap picks the row under it (RmlUi's touch); the mouse SDL makes of a
/// touch goes no further. A finger on a trackpad (not on the screen: the Mac's) is the mouse's and the wheel's, not the
/// menus'.
/// </summary>
TEST_CASE_ISOLATED("menus: a finger dragged on a list scrolls it and a tap picks a row")
{
    // SDL's own touch screen for the mouse (its video's: the dummy driver's, no window needed): a touch device on the
    // screen, as a touch screen's is.
    REQUIRE(SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy"));
    REQUIRE(SDL_InitSubSystem(SDL_INIT_VIDEO));
    REQUIRE(SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "1"));
    REQUIRE_EQ(SDL_GetTouchDeviceType(SDL_MOUSE_TOUCHID), SDL_TOUCH_DEVICE_DIRECT);
    constexpr int32_t Width = 1280;
    constexpr int32_t Height = 720;
    constexpr int Games = 40;
    constexpr int Steps = 6;
    constexpr int DraggedRows = 3;
    constexpr SDL_FingerID Finger = 1;
    // A trackpad's: no touch device SDL knows (none of the tests').
    constexpr SDL_TouchID Trackpad = 0x7ac;
    // How far the list may be from the finger's travel (RmlUi's layout is floats).
    constexpr float Slack = 1.0f;
    MCHeadlessProbe probe(Width, Height);
    REQUIRE_EQ(probe.Error, "");
    MCRmlProbe& screen = *probe.Probe;
    screen.SetGames(MCRmlProbe::SampleGames(Games));
    probe.Frames();
    const std::vector<Rml::Element*> rows = probe.Rows();
    REQUIRE(rows.size() == static_cast<size_t>(Games));
    Rml::Element& list = *probe.Document().GetElementById("list");
    REQUIRE(list.GetScrollHeight() > list.GetClientHeight());
    REQUIRE_EQ(list.GetScrollTop(), 0.0f);
    const int picked = screen.Picked();

    const auto finger = [&](uint32_t type, Rml::Vector2f at, SDL_TouchID touch = SDL_MOUSE_TOUCHID)
    {
        SDL_Event event{};
        event.type = type;
        event.tfinger.touchID = touch;
        event.tfinger.fingerID = Finger;
        event.tfinger.x = at.x / static_cast<float>(Width);
        event.tfinger.y = at.y / static_cast<float>(Height);
        const bool taken = probe.Menus->HandleEvent(event);
        probe.Frames(1);
        return taken;
    };

    // Dragged up three rows' height, in steps: the list as far, nothing picked.
    const float rowStep = rows[1]->GetAbsoluteTop() - rows[0]->GetAbsoluteTop();
    const float drag = rowStep * DraggedRows;
    const Rml::Vector2f start = MiddleOf(*rows[DraggedRows + 1]);
    CHECK(finger(SDL_EVENT_FINGER_DOWN, start));

    for (int step = 1; step <= Steps; ++step)
    {
        CHECK(finger(SDL_EVENT_FINGER_MOTION, start - Rml::Vector2f(0.0f, drag * static_cast<float>(step) / Steps)));
    }

    CHECK(finger(SDL_EVENT_FINGER_UP, start - Rml::Vector2f(0.0f, drag)));
    CHECK(std::abs(list.GetScrollTop() - drag) <= Slack);
    CHECK_EQ(screen.Picked(), picked);

    // A tap: the row under it picked.
    constexpr int Tapped = 6;
    const Rml::Vector2f tap = MiddleOf(*rows[Tapped]);
    CHECK(finger(SDL_EVENT_FINGER_DOWN, tap));
    CHECK(finger(SDL_EVENT_FINGER_UP, tap));
    CHECK_EQ(screen.Picked(), Tapped);

    // The mouse SDL makes of a touch: taken, nothing done with it.
    const Rml::Vector2f other = MiddleOf(*rows[Tapped + 2]);

    for (const bool down : {true, false})
    {
        SDL_Event button{};
        button.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        button.button.which = SDL_TOUCH_MOUSEID;
        button.button.button = SDL_BUTTON_LEFT;
        button.button.down = down;
        button.button.x = other.x;
        button.button.y = other.y;
        CHECK(probe.Menus->HandleEvent(button));
        probe.Frames(1);
    }

    CHECK_EQ(screen.Picked(), Tapped);

    // A trackpad's finger: not the menus'; the list stays.
    const float top = list.GetScrollTop();
    CHECK(!finger(SDL_EVENT_FINGER_DOWN, start, Trackpad));
    CHECK(!finger(SDL_EVENT_FINGER_MOTION, start - Rml::Vector2f(0.0f, drag), Trackpad));
    CHECK(!finger(SDL_EVENT_FINGER_UP, start - Rml::Vector2f(0.0f, drag), Trackpad));
    CHECK_EQ(list.GetScrollTop(), top);
    CHECK(SDL_ResetHint(SDL_HINT_MOUSE_TOUCH_EVENTS));
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    CHECK(SDL_ResetHint(SDL_HINT_VIDEO_DRIVER));
}
