#include "stdafx.h"
#include "platform/MCVulkanRenderer.h"
#include "color/MCPalette.h"
#include "platform/MCFileSystem.h"
#include "lib/MCOptionalRef.h"
#include "platform/MCFrameLog.h"
#include "platform/MCGpuCounted.h"
#include "platform/MCShapeRows.h"
#include "platform/MCMemoryRoom.h"
#include "platform/MCSharpLines.h"
#include "platform/MCSharpPictures.h"
#include "platform/MCSharpText.h"
#include "platform/MCSoftwareRenderer.h"
#include "platform/MCVulkanShaders.h"
#include "smol-atlas.h"
#include "lib/MCFatal.h"
#include "lib/MCFnvHash.h"
#include "lib/MCWorkers.h"
#include "sprite/MCBc7.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCParticles.h"
#include "sprite/MCSceneLights.h"
#include "sprite/MCWeather.h"
#include "vfx/MCAgShape.h"
#include "vfx/MCVfxClip.h"
#include "vfx/MCVfxFunctions.h"
// xxHash, header-only: its functions inline in this file alone (the kept surfaces' tiles).
#define XXH_INLINE_ALL
#include "xxhash.h"

using MCMemoryLedger::MCHolder;

namespace
{
    /// <summary>Upload memory (the bytes a queued upload gives) seen as values of <typeparamref name="T"/>.</summary>
    template <typename T> std::span<T> UploadAs(std::span<uint8_t> bytes)
    {
        return std::span<T>(reinterpret_cast<T*>(bytes.data()), bytes.size() / sizeof(T));
    }

    std::string SdlError(std::string_view what)
    {
        return std::format("{}: {}", what, SDL_GetError());
    }

    /// <summary>
    /// Records the upload of a <paramref name="width"/> x <paramref name="height"/> rectangle of
    /// <paramref name="texture"/> at (<paramref name="x"/>, <paramref name="y"/>) from <paramref name="from"/> at
    /// <paramref name="offset"/>, its rows <paramref name="rowPixels"/> apart.
    /// </summary>
    void UploadRectangle(SDL_GPUCopyPass& pass, SDL_GPUTransferBuffer& from, size_t offset, uint32_t rowPixels,
                         SDL_GPUTexture& texture, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
    {
        SDL_GPUTextureTransferInfo source{};
        source.transfer_buffer = &from;
        source.offset = static_cast<uint32_t>(offset);
        source.pixels_per_row = rowPixels;
        source.rows_per_layer = height;
        SDL_GPUTextureRegion destination{};
        destination.texture = &texture;
        destination.x = x;
        destination.y = y;
        destination.w = width;
        destination.h = height;
        destination.d = 1;
        SDL_UploadToGPUTexture(&pass, &source, &destination, false);
    }

    /// <summary>A VFX shape's header: where its bounds (from its hot spot) lie, and its size (its rows follow).</summary>
    constexpr size_t ShapeXMinAt = 0x08;
    constexpr size_t ShapeYMinAt = 0x0c;
    constexpr size_t ShapeXMaxAt = 0x10;
    constexpr size_t ShapeYMaxAt = 0x14;
    constexpr size_t ShapeHeaderBytes = 0x18;

    // shaders/draw.pshader's kinds and flags.
    constexpr uint32_t KindFill = 0;
    constexpr uint32_t KindHash = 1;
    constexpr uint32_t KindTexture = 2;
    constexpr uint32_t KindGouraud = 3;
    constexpr uint32_t KindTexelWalk = 4;
    constexpr uint32_t KindHd = 5;
    /// <summary>Port-only: a glyph redrawn sharp (MCSharpText), on a sharp screen.</summary>
    constexpr uint32_t KindSharpGlyph = 6;
    /// <summary>Port-only: a line's and an ellipse's colour pass at the output's resolution (shaders/draw.pshader).</summary>
    constexpr uint32_t KindSmoothLine = 7;
    constexpr uint32_t KindSmoothEllipse = 8;
    /// <summary>Port-only: a textured polygon's picture shown from the HD art pack, turned and scaled (draw.pshader).</summary>
    constexpr uint32_t KindHdMap = 9;
    /// <summary>Port-only: a game-drawn picture mapped with its key transparent (the fog of war), its edges smooth.</summary>
    constexpr uint32_t KindSmoothMap = 10;
    /// <summary>Port-only: a flat or Gouraud polygon's colour pass at the output's resolution (a laser's beam).</summary>
    constexpr uint32_t KindSmoothPolygon = 11;
    /// <summary>Port-only: a status bar's part at the output's resolution, its fill ending where the game measured it.</summary>
    constexpr uint32_t KindSmoothBar = 12;
    /// <summary>
    /// Port-only (HD lighting): a unit's shadow (MCShadowCommand), drawn into the colours' alpha alone (the shadow
    /// pipeline): the composite lights the world that much less there.
    /// </summary>
    constexpr uint32_t KindShadow = 13;
    /// <summary>
    /// Port-only: an HD art frame drawn as KindHd is, its edges from the original's pixels it draws, smoothed
    /// (draw.pshader).
    /// </summary>
    constexpr uint32_t KindHdSmooth = 14;
    /// <summary>Port-only: a terrain tile's seam pass (shaders/terrain.vshader; drawn only there).</summary>
    [[maybe_unused]] constexpr uint32_t KindTerrainSeam = 15;
    /// <summary>The kind's bits of a draw's op.</summary>
    constexpr uint32_t KindMask = 15;
    constexpr uint32_t OpaqueSource = 1u << 4;
    constexpr uint32_t FillSkipped = 1u << 5;
    constexpr uint32_t SkipRunKey = 1u << 6;
    constexpr uint32_t TableBefore = 1u << 7;
    constexpr uint32_t SkipKeyAfterTable = 1u << 8;
    constexpr uint32_t ColorKey = 1u << 9;
    constexpr uint32_t UseColor = 1u << 10;
    /// <summary>
    /// Port-only (HD lighting): a light's glow (MCRenderer::GlowScope), blended as strong as the frame's look.x
    /// (shaders/draw.pshader).
    /// </summary>
    constexpr uint32_t Glow = 1u << 11;
    constexpr uint32_t AlphaBlend = 1u << 12;
    constexpr uint32_t TableAfter = 1u << 13;
    /// <summary>The alpha colour is the draw's op.w, not the pixel's value.</summary>
    constexpr uint32_t GivenAlpha = 1u << 14;
    /// <summary>The draw writes the indices alone (the index-only pipeline); the shader doesn't read it.</summary>
    constexpr uint32_t IndexOnly = 1u << 15;
    /// <summary>
    /// Port-only: a translucent shape's coverage taken between its pixels (smooth edges), its place in the source in
    /// the draw's walk (shaders/draw.pshader). Bit 16 is the terrain shader's HdColors.
    /// </summary>
    constexpr uint32_t SmoothEdges = 1u << 17;
    /// <summary>
    /// Port-only, for a translucent shape drawn from the HD art pack: only its opaque pixels, or only its blended ones
    /// (shaders/draw.pshader).
    /// </summary>
    constexpr uint32_t OpaqueOnly = 1u << 18;
    constexpr uint32_t BlendedOnly = 1u << 19;
    /// <summary>Port-only: an HD frame's colours shown as made, not corrected by the palette (MCVulkanRenderer::HdColours).</summary>
    constexpr uint32_t HdAsMade = 1u << 20;
    /// <summary>Port-only: an HD art frame holding its blended pixels, some of which may add light (MCHdArt::Frame).</summary>
    constexpr uint32_t HdLight = 1u << 21;
    /// <summary>Port-only (sun shadows): an HD art frame drawn as a unit's shadow (AddSunShadow).</summary>
    constexpr uint32_t SunShadowDraw = 1u << 22;
    /// <summary>
    /// Port-only (HD particles): a KindSmoothEllipse draw that is a particle (MCParticleCommand), not an ellipse's colour
    /// pass (shaders/draw.pshader's ParticlePixel).
    /// </summary>
    constexpr uint32_t ParticleDraw = 1u << 23;
    /// <summary>
    /// Port-only (HDSway): a draw of a forest's canopy. Its index pass, drawn first, marks its pixels in the index
    /// target's alpha for the composite to sway (shaders/draw.pshader's SwayMark); its HD frame then takes the mark off
    /// its painted shadow, which shows the ground under it (_BlendMarks: the indices' alpha alone).
    /// </summary>
    constexpr uint32_t Sways = 1u << 24;
    /// <summary>
    /// Port-only (HD weather's snow): a footprint's or a crater's draw under the snow (MCRenderer::GroundFillScope),
    /// filled in as far as the op's bits from GroundFillShift say (of GroundFillMost): it marks its pixels in the index
    /// target as flat ground filled in so far (shaders/draw.pshader), for the composite to lay the snow over them as far.
    /// </summary>
    constexpr uint32_t GroundFill = 1u << 25;
    constexpr uint32_t GroundFillShift = 26;
    constexpr uint32_t GroundFillMost = 63;
    /// <summary>
    /// Port-only: a KindHd draw's op.w, its edges: a picture's border is hard (HdEdges::Picture; shaders/draw.pshader's
    /// PictureBorder).
    /// </summary>
    constexpr uint32_t PictureBorder = 1u;
    /// <summary>
    /// Port-only: a KindHd draw's op.w bit for a forest's version 2 frame drawn with its index pass folded in
    /// (HdMarks::Folded; shaders/draw.pshader's FoldsIndex).
    /// </summary>
    constexpr uint32_t FoldsIndex = 2u;
    /// <summary>
    /// Port-only: the flags whose values a forest's HD frame's draw has (TreeFlags: smooth-edged, blended, swaying, and
    /// none of the rest), which the tree build of the draws' shader takes as given (shaders/draw.pshader's TreeKnown and
    /// TreeFlags): only such a draw goes through it (VariantOf).
    /// </summary>
    constexpr uint32_t TreeKnown =
        KindMask | ColorKey | Glow | AlphaBlend | IndexOnly | HdAsMade | HdLight | SunShadowDraw | Sways | GroundFill;
    constexpr uint32_t TreeFlags = KindHdSmooth | AlphaBlend | Sways;
    /// <summary>
    /// Port-only (SPEC-memory.md's indices): a draw's place.w bit for a source that is a version 2 HD frame's own index
    /// picture, read as its marks (Picture::HdMarks; shaders/draw.pshader's HdMarksSource).
    /// </summary>
    constexpr uint32_t HdMarksSource = 1u;
    /// <summary>The draw field carrying place.w (shaders/instance.vshader's <c>Draw::place</c>).</summary>
    constexpr size_t PlaceFlagsField = 23;
    /// <summary>
    /// Port-only (HDSmoothPlace): place.w's bit for a draw placed past its whole window pixel
    /// (MCRenderer::SubPixelScope), by SubPixelSteps-ths of one across (from SubPixelXShift) and down (SubPixelYShift):
    /// the shaders move it by that on the target's drawn grid (shaders/pixels.hlsli's SubPixelOffset).
    /// </summary>
    constexpr uint32_t SubPixelPlaced = 2u;
    constexpr uint32_t SubPixelXShift = 8;
    constexpr uint32_t SubPixelYShift = 16;
    /// <summary>
    /// Port-only (HD lighting's sun relief): place.w's bit for a draw laid on the ground (a terrain overlay's, a crater's
    /// or a footprint's: MCRenderer::OnGroundScope), whose pixels draw.pshader marks as the ground's (TerrainMark), not
    /// what stands on it's (shaders/draw.pshader's LaidOnGround).
    /// </summary>
    constexpr uint32_t LaidOnGround = 4u;

    constexpr float SubPixelSteps = 256.0f;
    constexpr int32_t SubPixelMost = 255;

    /// <summary>A fraction of a window pixel (0 to 1) as place.w's steps.</summary>
    uint32_t SubPixelBits(float fraction)
    {
        return static_cast<uint32_t>(
            std::clamp(static_cast<int32_t>(std::lround(fraction * SubPixelSteps)), 0, SubPixelMost));
    }

    /// <summary>
    /// Port-only: the most keyed holes a KindHd draw carries that later copies fill (FillHoles), in its draw's span and
    /// walk from FilledHolesSlot, two words a hole: its first original pixel and the one past its last, x in the low
    /// half and y in the high (shaders/draw.pshader's FilledHolesMost).
    /// </summary>
    constexpr int32_t FilledHolesMost = 4;
    constexpr size_t FilledHolesSlot = 12;
    constexpr uint32_t HalfShift = 16;
    /// <summary>
    /// Port-only (HD lighting's headlights): a unit's draw (MCRenderer::StandingScope) carries the window row its feet
    /// stand on in its colour's bits from FeetShift, FeetSteps a row and 1 more (0: none, so at most FeetMost), which
    /// its pixels write with their indices (shaders/channels.hlsli's FeetShift). Only the kinds whose colour leaves
    /// those bits free (CarriesFeet) carry it.
    /// </summary>
    using MCGpuChannels::FeetShift;
    using MCGpuChannels::FeetSteps;
    constexpr int32_t FeetMost = 0xffff;

    /// <summary>Whether a draw of op <paramref name="op"/> carries a unit's feet (FeetShift): a shape's or an HD frame's.</summary>
    bool CarriesFeet(uint32_t op)
    {
        const uint32_t kind = op & KindMask;
        return (kind == KindTexture || kind == KindTexelWalk || kind == KindHd || kind == KindHdSmooth ||
                kind == KindHdMap) &&
               (op & SunShadowDraw) == 0;
    }

    /// <summary>The bits a draw carries for feet standing on window row <paramref name="feet"/> (FeetShift).</summary>
    uint32_t FeetBits(float feet)
    {
        const auto code = static_cast<int32_t>(std::lround(feet * FeetSteps)) + 1;
        return static_cast<uint32_t>(std::clamp(code, 1, FeetMost)) << FeetShift;
    }

    /// <summary>
    /// Sways for an HD frame's draws when forests sway (GHdSway) and it is a forest's (a frame whose painted shadow the
    /// pack's generator marked: tools/upscale/baked_shadow.py marks only a forest's canopy and edges), else nothing.
    /// </summary>
    uint32_t SwaysOf(const MCHdArt::Frame& frame)
    {
        return GHdSway != 0 && frame.PaintedShadow ? Sways : 0u;
    }

    /// <summary>
    /// Port-only: whether a forest's version 2 frame drawn at <paramref name="frameAt"/> (its original pixel
    /// <paramref name="frameFrom"/> at the corner, a window pixel each; <paramref name="width"/> by
    /// <paramref name="height"/> of them) may fold in its index pass drawn at <paramref name="at"/> (HdMarks::Folded):
    /// it covers the pass's place, and what it covers past it lies outside the frame's pixels, so it writes indices
    /// where the pass would and nowhere else.
    /// </summary>
    bool FoldFits(const std::array<int32_t, 4>& at, const std::array<int32_t, 4>& frameAt,
                  const std::array<int32_t, 4>& frameFrom, int32_t width, int32_t height)
    {
        const int32_t firstX = frameFrom[0] + (at[0] - frameAt[0]);
        const int32_t firstY = frameFrom[1] + (at[1] - frameAt[1]);
        const int32_t lastX = firstX + (at[2] - at[0]);
        const int32_t lastY = firstY + (at[3] - at[1]);
        return frameAt[0] <= at[0] && frameAt[1] <= at[1] && frameAt[2] >= at[2] && frameAt[3] >= at[3] &&
               (frameAt[0] == at[0] || firstX <= 0) && (frameAt[1] == at[1] || firstY <= 0) &&
               (frameAt[2] == at[2] || lastX >= width - 1) && (frameAt[3] == at[3] || lastY >= height - 1);
    }

    /// <summary>An atlas page's width and height.</summary>
    constexpr int32_t PageSize = 2048;
    /// <summary>More pages than this and the atlas starts again at the next frame.</summary>
    constexpr size_t MaxPages = 6;
    /// <summary>A picture not used for this many frames is dropped.</summary>
    constexpr uint64_t PictureFrames = 300;
    /// <summary>
    /// Pictures past PictureFrames are looked for once in this many frames: going over them all every frame costs more
    /// than holding them a little longer.
    /// </summary>
    constexpr uint64_t PictureSweepFrames = 32;
    /// <summary>
    /// The bytes the pictures may take before the oldest go. Port-only: the HD art frames' room on the GPU is what the
    /// machine says it can spare (MCMemoryRoom::MCReader), and they go only past it: never for being unused a while.
    /// </summary>
    constexpr size_t PictureBudget = 128 * 1024 * 1024;
    using MCMemoryRoom::TrimmedBytesPerFrame;

    /// <summary>
    /// The bytes a pixel of an HD art frame's RGBA8 colours, and of its BC7 colours (a 16-byte block per 4x4; BC5's, a
    /// relief map's, as many).
    /// </summary>
    constexpr uint32_t HdRgbaBytes = 4;
    constexpr uint32_t HdBc7Bytes = 1;
    /// <summary>BC7's blocks: 4 x 4 pixels.</summary>
    constexpr uint32_t Bc7Block = 4;
    /// <summary>
    /// Port-only: the pages HD art frames share: their colours 2048 a side (BC7, 4 MB; 16 MB as RGBA8 on a GPU without
    /// BC7) and their indices half that (R8G8, 2 MB). One holds every frame a mission's interface and a forest draw
    /// together (3.4 million colour pixels over the trees at 1440 lines); a frame over half a page keeps its own
    /// textures.
    /// </summary>
    constexpr uint32_t HdPageSide = 2048;
    constexpr uint32_t HdIndexPageSide = 1024;

    /// <summary>
    /// Port-only (SPEC-memory.md's pages): the side of an HD page's indices for frames of <paramref name="scale"/> HD
    /// pixels an original pixel: the colours' side over the scale where that's less than HdIndexPageSide (683 at 3x,
    /// so the two fill together: at 1024, 55% of the indices' page stayed empty), else HdIndexPageSide (2x already
    /// matches). Frames of a scale with another side take pages of their own (SharedLayout): 1x and 2x share theirs.
    /// </summary>
    constexpr uint32_t HdIndexSideFor(int32_t scale)
    {
        const auto pixels = static_cast<uint32_t>(std::max(scale, 1));
        return pixels * HdIndexPageSide > HdPageSide ? (HdPageSide + pixels - 1) / pixels : HdIndexPageSide;
    }

    /// <summary>
    /// Port-only (SPEC-memory.md's pages): the frames before a spare page the GPU had no room for is tried again (each
    /// try that fails logs).
    /// </summary>
    constexpr uint64_t SpareRetryFrames = 60;

    /// <summary>Port-only: the pages sharp glyphs share (RGBA8, 4 MB; the interface's take 0.1 MB).</summary>
    constexpr uint32_t SharpPageSide = 1024;
    /// <summary>A place's corner or size packed as a draw's field: x in bits 0-15, y in 16-31.</summary>
    int32_t PackedPair(uint16_t x, uint16_t y)
    {
        return static_cast<int32_t>(static_cast<uint32_t>(x) | static_cast<uint32_t>(y) << 16);
    }

    /// <summary>
    /// draw.pshader's textures: the source, the tables, the alpha colours, the fits, the palette, the HD colours (an
    /// HD art frame's, or the terrain's two atlases) and the terrain's relief maps (two atlases); the palette where a
    /// draw has none.
    /// </summary>
    constexpr uint32_t DrawSamplers = 9;
    /// <summary>The surfaces' index targets (Surface::Index): RGBA8, the palette index in R.</summary>
    constexpr SDL_GPUTextureFormat IndexFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    constexpr uint32_t IndexPixelBytes = 4;
    /// <summary>
    /// Port-only: the surfaces' stands targets (Surface::Stands): the mark of what stands at a pixel, a byte
    /// (shaders/channels.hlsli's stands target).
    /// </summary>
    constexpr SDL_GPUTextureFormat StandsFormat = SDL_GPU_TEXTUREFORMAT_R8_UNORM;
    /// <summary>Port-only (HD weather): the surfaces' glint targets (Surface::Glints), premultiplied RGBA8.</summary>
    constexpr SDL_GPUTextureFormat GlintFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    /// <summary>
    /// Port-only (KindHdSmooth): an HD art frame's index texture (a shared page's or its own) is read, and drawn into as
    /// its frames' coverage is marked (MCVulkanRenderer::MarkHdCoverage).
    /// </summary>
    constexpr SDL_GPUTextureUsageFlags HdIndexUsage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    /// <summary>
    /// A surface's colour targets: its colours and its indices; port-only, then its stands, which a pass has only when
    /// the frame's draws on the surface fold a forest's index pass into its HD frame's draw (Surface::Folds), and (HD
    /// weather) its glints, which it has only when they catch light (Surface::CatchesLight).
    /// </summary>
    constexpr uint32_t MostSurfaceTargets = 4;
    constexpr uint32_t PlainTargets = 2;
    /// <summary>Port-only: a pass's stands target, when it has one.</summary>
    constexpr size_t StandsTarget = 2;

    /// <summary>
    /// Port-only: a surface pass's targets: with its stands or without, its glints or without; each has its own set of
    /// pipelines (MCVulkanRenderer::_SurfacePipelines).
    /// </summary>
    struct SurfaceLayout
    {
        bool Stands = false;
        bool Glints = false;

        /// <summary>How many targets the pass has.</summary>
        constexpr uint32_t Targets() const { return PlainTargets + (Stands ? 1u : 0u) + (Glints ? 1u : 0u); }
        /// <summary>The glints' target, after the stands.</summary>
        constexpr size_t GlintsTarget() const { return PlainTargets + (Stands ? 1u : 0u); }
        /// <summary>The pass's pipelines' set in _SurfacePipelines.</summary>
        constexpr size_t Set() const { return (Stands ? 2u : 0u) + (Glints ? 1u : 0u); }
    };

    /// <summary>Port-only: every pass's targets, in their sets' order.</summary>
    constexpr std::array<SurfaceLayout, 4> SurfaceLayouts{{{.Stands = false, .Glints = false},
                                                           {.Stands = false, .Glints = true},
                                                           {.Stands = true, .Glints = false},
                                                           {.Stands = true, .Glints = true}}};
    /// <summary>
    /// Port-only (SPEC-pan-water.md): the kept ground's pass's targets (MCVulkanRenderer::KeptGround): its colours,
    /// indices, weights' entries and weights, in the stands' and the glints' slots (shaders/channels.hlsli), through
    /// the pipelines with both.
    /// </summary>
    constexpr SurfaceLayout KeptGroundLayout{.Stands = true, .Glints = true};
    /// <summary>Port-only (SPEC-pan-water.md): FrameUniforms::Cycle's w in that pass (draw.pshader's KeptPass).</summary>
    constexpr int32_t KeptPassFlag = 1;
    /// <summary>
    /// Port-only: the channels of a surface's targets a pipeline writes (Record::Channels), four bits a target in the
    /// targets' order with all of them (colours, indices, stands, glints), red first: all of one target, and the parts
    /// the masks of makePipeline leave written. A pipeline writing the indices' alpha writes the stands too, when the
    /// pass has them (shaders/channels.hlsli).
    /// </summary>
    constexpr uint32_t ColoursChannels = 0x000f;
    constexpr uint32_t ColoursAlpha = 0x0008;
    constexpr uint32_t StandsChannels = 0x0100;
    constexpr uint32_t IndicesRedGreenBlue = 0x0070;
    constexpr uint32_t IndicesChannels = 0x00f0 | StandsChannels;
    constexpr uint32_t IndicesAlpha = 0x0080 | StandsChannels;
    constexpr uint32_t IndicesGreenBlueAlpha = 0x00e0 | StandsChannels;
    constexpr uint32_t GlintsChannels = 0xf000;
    /// <summary>Port-only: no draw (a record's latest draw's next, _Run->DrawNext).</summary>
    constexpr uint32_t NoDraw = UINT32_MAX;
    /// <summary>
    /// Port-only: how many records back a draw looks for a run it can join (MCVulkanRenderer::Add), each a check of
    /// the draws between.
    /// </summary>
    constexpr size_t JoinReach = 16;
    /// <summary>The black a terrain tile no one has seen is filled with (composite.pshader's UnseenIndex).</summary>
    constexpr uint32_t UnseenTileIndex = MCGpuChannels::UnseenIndex;

    /// <summary>
    /// Clears <paramref name="targets"/> (a surface's, with its glints or without) as a window's new pixels start:
    /// index 0 everywhere, in the colour of palette entry 0 (<paramref name="zero"/>); no glints. (Port-only: a pass's
    /// stands are cleared to their own, NoStand, by the pass.)
    /// </summary>
    void ClearBlank(std::span<SDL_GPUColorTargetInfo> targets, const SDL_Color& zero)
    {
        constexpr float Unit = 255.0f;
        targets[0].clear_color = SDL_FColor{zero.r / Unit, zero.g / Unit, zero.b / Unit, 1.0f};

        for (SDL_GPUColorTargetInfo& target : targets.subspan(1))
        {
            target.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 0.0f};
        }

        for (SDL_GPUColorTargetInfo& target : targets)
        {
            target.load_op = SDL_GPU_LOADOP_CLEAR;
        }
    }

    /// <summary>
    /// The palette texture's rows (shaders/channels.hlsli's): the colours shown, then the ones the HD art pack was made
    /// from (the shown ones when there is none), which draw.pshader corrects HD colours by; port-only, the colours
    /// before the game's brightness with how many times it brightened each in A, and its curve (MCFrame::BeforeColors,
    /// MCFrame::BrighteningColors).
    /// </summary>
    using MCGpuChannels::BeforeRow;
    using MCGpuChannels::BrighteningRow;
    using MCGpuChannels::MadeWithRow;
    using MCGpuChannels::PaletteRows;
    using MCGpuChannels::ShownRow;
    /// <summary>The bytes of a palette texel (RGBA8).</summary>
    constexpr size_t PaletteTexelBytes = 4;

    /// <summary>
    /// Port-only (the expansion's palette): how many entries of <paramref name="before"/> (the palette before the
    /// game's brightness) are recoloured from their pack colour in <paramref name="made"/>, not only brighter or
    /// darker: draw.pshader's Corrected's test (shaders/channels.hlsli's RecolouredBy), the water's cycled entries left
    /// out.
    /// </summary>
    auto RecolouredEntries(std::span<const uint8_t> made, std::span<const SDL_Color> before) -> uint32_t
    {
        constexpr size_t Channels = 3;
        constexpr float ByteMax = 255.0f;
        constexpr std::array<float, Channels> Luma{MCGpuChannels::LumaRed, MCGpuChannels::LumaGreen,
                                                   MCGpuChannels::LumaBlue};
        uint32_t recoloured = 0;

        for (size_t i = 0; i < before.size() && (i + 1) * Channels <= made.size(); ++i)
        {
            if (i - MCGpuChannels::FirstWaterColor < MCGpuChannels::WaterColors)
            {
                continue;
            }

            const std::array<float, Channels> now{before[i].r / ByteMax, before[i].g / ByteMax, before[i].b / ByteMax};
            std::array<float, Channels> then{};
            float nowLight = 0.0f;
            float thenLight = 0.0f;

            for (size_t c = 0; c < Channels; ++c)
            {
                then[c] = made[i * Channels + c] / ByteMax;
                nowLight += now[c] * Luma[c];
                thenLight += then[c] * Luma[c];
            }

            const float scale = std::clamp(nowLight / std::max(thenLight, MCGpuChannels::MadeWithFloor), 0.0f,
                                           MCGpuChannels::MaxCorrection);
            const bool strays =
                std::ranges::any_of(std::views::iota(size_t{0}, Channels), [&](size_t c)
                                    { return std::abs(now[c] - then[c] * scale) > MCGpuChannels::RecolouredBy; });
            recoloured += strays ? 1 : 0;
        }

        return recoloured;
    }

    /// <summary>The HD terrain atlas's widest and tallest (what the GPUs the port runs on sample).</summary>
    constexpr uint32_t MaxHdAtlasSide = 16384;
    /// <summary>The HD terrain's atlases at most (a big map's tiles fill more than one; shaders/draw.pshader's hdTex2).</summary>
    constexpr uint32_t HdTerrainAtlases = 2;
    /// <summary>A terrain image's ints in the mesh's image buffer (shaders/terrain.vshader's Image).</summary>
    constexpr size_t TerrainImageInts = 16;
    /// <summary>A terrain cell's ints in the mesh's cell buffer (shaders/terrain.vshader's cells: a uint4).</summary>
    constexpr size_t TerrainCellInts = 4;
    /// <summary>The bytes the glyphs redrawn sharp may take on the GPU (each a few kilobytes; RGBA8).</summary>
    constexpr size_t SharpGlyphBudget = 32 * 1024 * 1024;
    /// <summary>
    /// Port-only: a sharp glyph's colour field, above its scale (the low byte): the layer runs on past the glyph's
    /// border (MCSharpText::MCGlyphLayers::RunsOn), so its texels outside are its border's (shaders/draw.pshader).
    /// </summary>
    constexpr uint32_t SharpGlyphRunsOn = 1u << 8;
    /// <summary>A VFX font glyph's pixels follow its width (vfx/MCVfxFunctions.h's fonts).</summary>
    constexpr size_t GlyphPixelsAt = 4;
    /// <summary>FNV-1a's 64-bit offset basis, and a value mixed into a key (lib/MCFnvHash.h).</summary>
    constexpr uint64_t HashBasis = MCFnvHash::Basis;

    constexpr void MixHash(uint64_t& key, uint64_t value)
    {
        MCFnvHash::Mix(key, value);
    }

    /// <summary>The most colour tables held at once (the table texture's height).</summary>
    constexpr uint32_t MaxTableRows = 8192;
    /// <summary>The table texture's row that leaves every colour as it is.</summary>
    constexpr uint32_t IdentityRow = 0;
    /// <summary>A decoded shape's bytes a pixel (platform/MCShapeRows): its value, then its state.</summary>
    constexpr size_t DecodedBytes = MCShapeRows::DecodedBytes;
    /// <summary>The width of the strip of written pixels.</summary>
    constexpr int32_t StripWidth = 4096;
    /// <summary>The draw shader's vertex uniforms (shaders/instance.vshader, cbuffer Batch).</summary>
    struct BatchUniforms
    {
        float TargetSize[4];
        uint32_t Batch[4];
        /// <summary>
        /// Port-only: the target's drawn grid's offset across and down (MCDrawnGrid); zw (SPEC-kept-wrap.md) how far
        /// the draws are moved on it, onto a piece of the kept view.
        /// </summary>
        int32_t Offset[4];
    };

    /// <summary>The draw shader's fragment uniforms (shaders/draw.pshader, cbuffer Frame).</summary>
    struct FrameUniforms
    {
        int32_t Scale[4];
        int32_t SourceScale[4];
        /// <summary>
        /// The colour cycle: its first index, its step (-1: none), 1 when the key is drawn transparent; port-only
        /// (SPEC-pan-water.md), 1 in the kept ground's pass (KeptPassFlag).
        /// </summary>
        int32_t Cycle[4];
        uint32_t CycleSources[8];
        /// <summary>
        /// Port-only (HD lighting): x how strong a light's glow (Glow) shows, 1 as the original drew it; y with sun
        /// shadows on, how much of the light under it an object's baked shadow takes away (0: off, solid black).
        /// </summary>
        float Look[4];
        /// <summary>
        /// Port-only: the drawn grids' offsets across and down (MCDrawnGrid): xy the target's, zw the source's when it
        /// is a surface.
        /// </summary>
        int32_t Offset[4];
        /// <summary>
        /// Port-only (SPEC-kept-wrap.md): xy, in the kept ground's and the kept view's passes, how far the terrain's
        /// tiles or the draws are moved on the target (drawn pixels: DrawTerrain's moved, drawBatch's); zw unused.
        /// </summary>
        int32_t Moved[4];
    };

    /// <summary>shaders/draw.pshader's alpha colour kinds.</summary>
    constexpr float AlphaNothing = 0.0f;
    constexpr float AlphaOpaque = 1.0f;
    constexpr float AlphaBlended = 2.0f;

    /// <summary>
    /// Whether a translucent draw shows <paramref name="color"/> opaque (AlphaOpaque): not 0 or 0xff, which it leaves
    /// out, nor a special colour (AlphaPal.ini's), which it blends.
    /// </summary>
    bool OpaqueAlphaColor(int32_t color)
    {
        return color != 0 && color != 0xff && SpecialColor[static_cast<size_t>(color)] == 0;
    }

    /// <summary>Whether any of <paramref name="colors"/> is one a translucent draw shows opaque.</summary>
    bool AnyOpaqueAlphaColor(const std::bitset<256>& colors)
    {
        for (size_t color = 0; color < colors.size(); ++color)
        {
            if (colors.test(color) && OpaqueAlphaColor(static_cast<int32_t>(color)))
            {
                return true;
            }
        }

        return false;
    }

    /// <summary>
    /// Port-only (SPEC-kept-forest.md): the palette indices the colour cycle steps, the water's (MCWaterCycle's, the only
    /// cycle the game sets).
    /// </summary>
    std::bitset<256> CycledColours()
    {
        std::bitset<256> colours;

        for (uint32_t i = 0; i < MCGpuChannels::WaterColors; ++i)
        {
            colours.set(MCGpuChannels::FirstWaterColor + i);
        }

        return colours;
    }

    /// <summary>The colours of the drawn pixels of an image decoded into the atlas (DecodedBytes a pixel).</summary>
    std::bitset<256> DrawnColors(std::span<const uint8_t> decoded)
    {
        std::bitset<256> colors;

        for (size_t at = 0; at + DecodedBytes <= decoded.size(); at += DecodedBytes)
        {
            if (decoded[at + 1] == MCShapeRows::Drawn)
            {
                colors.set(decoded[at]);
            }
        }

        return colors;
    }

    /// <summary>Key spaces, so one block's bytes read as different formats don't share an atlas place.</summary>
    enum class ImageKind : uint64_t
    {
        Shape = 1,
        FastShape,
        Tile,
        Glyph,
        ShapeFill
    };

    uint64_t Seed(ImageKind kind, int32_t width, int32_t height)
    {
        return static_cast<uint64_t>(kind) << 56 ^ static_cast<uint64_t>(static_cast<uint32_t>(width)) << 28 ^
               static_cast<uint32_t>(height);
    }

    bool Empty(const MCRect& rect)
    {
        return rect.X1 < rect.X0 || rect.Y1 < rect.Y0;
    }

    bool Overlaps(const MCRect& a, const MCRect& b)
    {
        return !Empty(a) && !Empty(b) && a.X0 <= b.X1 && b.X0 <= a.X1 && a.Y0 <= b.Y1 && b.Y0 <= a.Y1;
    }

    bool Contains(const MCRect& outer, const MCRect& inner)
    {
        return !Empty(outer) && inner.X0 >= outer.X0 && inner.Y0 >= outer.Y0 && inner.X1 <= outer.X1 &&
               inner.Y1 <= outer.Y1;
    }

    MCRect Intersection(const MCRect& a, const MCRect& b)
    {
        return MCRect{std::max(a.X0, b.X0), std::max(a.Y0, b.Y0), std::min(a.X1, b.X1), std::min(a.Y1, b.Y1)};
    }

    /// <summary>
    /// The drawn pixels whose window pixels (draw.pshader's WindowPixel) lie in <paramref name="window"/>, on a surface
    /// of <paramref name="windowSize"/> window pixels drawn at <paramref name="drawnSize"/> on a grid offset by
    /// <paramref name="offset"/> (MCDrawnGrid): shaders/pixels.hlsli's DrawnCorner, those t with
    /// 2 * x0 * drawn &lt;= (2t + 1) * size - 2r &lt; 2 * (x1 + 1) * drawn. Empty when none.
    /// </summary>
    MCRect DrawnPixels(const MCRect& window, std::array<uint32_t, 2> windowSize, std::array<uint32_t, 2> drawnSize,
                       std::array<int32_t, 2> offset)
    {
        const auto floorDivide = [](int64_t n, int64_t d) { return n >= 0 ? n / d : -((-n + d - 1) / d); };
        std::array<int32_t, 2> first{};
        std::array<int32_t, 2> last{};

        for (size_t i = 0; i < 2; ++i)
        {
            const int64_t size = std::max(windowSize[i], 1u);
            const int64_t drawn = std::max(drawnSize[i], 1u);
            const int64_t from = i == 0 ? window.X0 : window.Y0;
            const int64_t to = i == 0 ? window.X1 : window.Y1;
            const int64_t r = offset[i];
            first[i] = static_cast<int32_t>(-floorDivide(size - 2 * from * drawn - 2 * r, 2 * size));
            last[i] = static_cast<int32_t>(floorDivide(2 * (to + 1) * drawn - 1 - size + 2 * r, 2 * size));
        }

        return MCRect{first[0], first[1], last[0], last[1]};
    }

    int64_t Area(const MCRect& rect)
    {
        return Empty(rect) ? 0 : static_cast<int64_t>(rect.X1 - rect.X0 + 1) * (rect.Y1 - rect.Y0 + 1);
    }

    /// <summary>Port-only (the kept surfaces): a tile's side, in window pixels (KeptPlan).</summary>
    constexpr int32_t KeptTile = 16;
    /// <summary>
    /// Port-only (the kept surfaces): past this share of a surface's tiles changed, it's drawn whole (a pass that clears
    /// costs less than one that loads what it held to draw most of it again).
    /// </summary>
    constexpr int64_t KeptMostPercent = 60;
    /// <summary>
    /// Port-only (the kept surfaces): past this many rectangles of changed tiles, their bounding box is drawn instead
    /// (each rectangle is a draw call for each batch over it).
    /// </summary>
    constexpr size_t KeptMostRects = 16;
    /// <summary>Port-only (the kept surfaces): a tile's hash before the draws over it.</summary>
    constexpr uint64_t KeptTileSeed = 0x6b65707474696c65ull;

    /// <summary>Port-only (the kept surfaces): <paramref name="hash"/> followed by <paramref name="value"/>.</summary>
    uint64_t HashOn(uint64_t hash, uint64_t value)
    {
        return XXH3_64bits_withSeed(&value, sizeof(value), hash);
    }

    /// <summary>
    /// Port-only (the kept surfaces): the tiles whose hashes in <paramref name="now"/> differ from
    /// <paramref name="before"/>'s (<paramref name="columns"/> a row), merged into rectangles of tiles: each row's runs,
    /// joined with the run of the same columns in the row above.
    /// </summary>
    std::vector<MCRect> ChangedTiles(std::span<const uint64_t> now, std::span<const uint64_t> before, uint32_t columns)
    {
        std::vector<MCRect> rects;
        // The rectangles that reach the row above, by index.
        std::vector<size_t> open;
        std::vector<size_t> reaching;
        const auto rows = static_cast<int32_t>(now.size() / std::max(columns, 1u));

        for (int32_t y = 0; y < rows; ++y)
        {
            reaching.clear();

            for (int32_t x = 0; x < static_cast<int32_t>(columns);)
            {
                const size_t at = static_cast<size_t>(y) * columns + static_cast<size_t>(x);

                if (now[at] == before[at])
                {
                    ++x;
                    continue;
                }

                int32_t end = x;

                while (end + 1 < static_cast<int32_t>(columns) &&
                       now[at + static_cast<size_t>(end + 1 - x)] != before[at + static_cast<size_t>(end + 1 - x)])
                {
                    ++end;
                }

                const auto above =
                    std::ranges::find_if(open, [&](size_t i) { return rects[i].X0 == x && rects[i].X1 == end; });

                if (above != open.end())
                {
                    rects[*above].Y1 = y;
                    reaching.push_back(*above);
                }
                else
                {
                    rects.push_back(MCRect{x, y, end, y});
                    reaching.push_back(rects.size() - 1);
                }

                x = end + 1;
            }

            std::swap(open, reaching);
        }

        return rects;
    }

    MCRect Union(const MCRect& a, const MCRect& b)
    {
        if (Empty(a))
        {
            return b;
        }

        if (Empty(b))
        {
            return a;
        }

        return MCRect{std::min(a.X0, b.X0), std::min(a.Y0, b.Y0), std::max(a.X1, b.X1), std::max(a.Y1, b.Y1)};
    }

    /// <summary>
    /// Port-only (SPEC-kept-forest.md, part 2): <paramref name="seeds"/> joined into rectangles none of which overlaps
    /// another, each the bounds of the seeds it took; past <paramref name="most"/> of them, the two whose bounds add the
    /// least area joined, until no more are left.
    /// </summary>
    std::vector<MCRect> JoinedPatches(const std::vector<MCRect>& seeds, size_t most)
    {
        const auto area = [](const MCRect& rect)
        { return Empty(rect) ? int64_t{0} : static_cast<int64_t>(rect.X1 - rect.X0 + 1) * (rect.Y1 - rect.Y0 + 1); };
        std::vector<MCRect> joined;

        // `rect` added, joined with each one it overlaps, until it overlaps none.
        const auto add = [&](MCRect rect)
        {
            for (bool grew = true; grew;)
            {
                grew = false;

                for (size_t i = 0; i < joined.size(); ++i)
                {
                    if (Overlaps(joined[i], rect))
                    {
                        rect = Union(rect, joined[i]);
                        joined[i] = joined.back();
                        joined.pop_back();
                        grew = true;
                        break;
                    }
                }
            }

            joined.push_back(rect);
        };

        for (const MCRect& seed : seeds)
        {
            if (!Empty(seed))
            {
                add(seed);
            }
        }

        while (joined.size() > most)
        {
            size_t first = 0;
            size_t second = 1;
            int64_t least = std::numeric_limits<int64_t>::max();

            for (size_t i = 0; i < joined.size(); ++i)
            {
                for (size_t j = i + 1; j < joined.size(); ++j)
                {
                    const int64_t added = area(Union(joined[i], joined[j])) - area(joined[i]) - area(joined[j]);

                    if (added < least)
                    {
                        least = added;
                        first = i;
                        second = j;
                    }
                }
            }

            const MCRect both = Union(joined[first], joined[second]);
            joined.erase(joined.begin() + static_cast<std::ptrdiff_t>(second));
            joined.erase(joined.begin() + static_cast<std::ptrdiff_t>(first));
            add(both);
        }

        return joined;
    }

    /// <summary>
    /// The picture AG_shape_fill makes of a shape in a buffer of its bounds: <paramref name="rows"/> rows of
    /// <paramref name="width"/> bytes, drawn pixels as stored (through <paramref name="table"/> when there is one),
    /// everything else colour 0, each row cut at the buffer's width.
    /// </summary>
    void FillShape(std::span<const uint8_t> bytes, int32_t rows, int32_t width, const std::optional<MCColorTable>& xlat,
                   std::span<uint8_t> out)
    {
        size_t data = 0;
        std::memset(out.data(), 0, static_cast<size_t>(width) * rows);

        for (int32_t row = 0; row < rows; ++row)
        {
            const std::span<uint8_t> line = out.subspan(static_cast<size_t>(row) * width);
            int32_t x = 0;

            for (;;)
            {
                const uint8_t token = bytes[data++];
                const int32_t count = token >> 1;

                if (count == 0)
                {
                    if ((token & 1) == 0)
                    {
                        break;
                    }

                    x += bytes[data++];
                    continue;
                }

                for (int32_t i = 0; i < count && x + i < width; ++i)
                {
                    const uint8_t pixel = (token & 1) ? bytes[data + i] : bytes[data];
                    line[x + i] = xlat.has_value() ? (*xlat)[pixel] : pixel;
                }

                data += (token & 1) ? count : 1;
                x += count;
            }
        }
    }

    // Fast shapes (fastshp.cpp's format): rows of packets covering width + 1 pixels; c < 0x80 is a run of c pixels of
    // the next byte, c >= 0x80 is c - 0x80 literal bytes.

    /// <summary>Decodes a fast-shape row into value + state pairs (1 a literal pixel, 3 a run's).</summary>
    void DecodeFastRow(std::span<const uint8_t> bytes, int32_t width, std::span<uint8_t> out)
    {
        size_t data = 0;
        const std::span<uint8_t> line = out;

        for (int32_t x = 0; x < width;)
        {
            const uint32_t c = bytes[data++];

            if (c >= 0x80)
            {
                const int32_t n = static_cast<int32_t>(c) - 0x80;

                for (int32_t i = 0; i < n && x < width; ++i, ++x)
                {
                    line[x * 2] = bytes[data + i];
                    line[x * 2 + 1] = 1;
                }

                data += n;
            }
            else
            {
                const uint8_t color = bytes[data++];

                for (uint32_t i = 0; i < c && x < width; ++i, ++x)
                {
                    line[x * 2] = color;
                    line[x * 2 + 1] = 3;
                }
            }
        }
    }

    /// <summary>Where tile row <paramref name="row"/> starts, from the tile's start.</summary>
    uint32_t TileOffset(std::span<const uint8_t> tile, int32_t row)
    {
        return static_cast<uint32_t>(MCRead32(tile, 4 + static_cast<size_t>(row) * 4));
    }

    /// <summary>Decodes a tile into <paramref name="width"/> x height value + state pairs (1 a pixel, 0 none).</summary>
    void DecodeTile(std::span<const uint8_t> tile, int32_t width, std::span<uint8_t> image)
    {
        const int32_t height = tile[2];
        std::memset(image.data(), 0, static_cast<size_t>(width) * height * 2);

        for (int32_t row = 0; row < height; ++row)
        {
            const uint32_t offset = TileOffset(tile, row);
            const int32_t length = static_cast<int32_t>(TileOffset(tile, row + 1) - offset);
            const std::span<uint8_t> line = image.subspan(static_cast<size_t>(row) * width * 2);

            for (int32_t i = 0; i < length - 1; ++i)
            {
                line[(tile[offset] + i) * 2] = tile[offset + 1 + i];
                line[(tile[offset] + i) * 2 + 1] = 1;
            }
        }
    }

    /// <summary>
    /// Port-only (SPEC-kept-forest.md): the palette indices a tile's pixels hold (those DecodeTile draws), for the cells
    /// the kept view draws again at a step of the colour cycle.
    /// </summary>
    std::bitset<256> TileColors(std::span<const uint8_t> tile)
    {
        std::bitset<256> colors;

        for (int32_t row = 0; row < tile[2]; ++row)
        {
            const uint32_t offset = TileOffset(tile, row);
            const int32_t length = static_cast<int32_t>(TileOffset(tile, row + 1) - offset);

            for (int32_t i = 0; i < length - 1; ++i)
            {
                colors.set(tile[offset + 1 + i]);
            }
        }

        return colors;
    }

    /// <summary>
    /// Port-only (HD ground's seam pass, draw.pshader's PatchMask): with HD ground, the terrain atlas's columns past each
    /// tile's place, which hold its rows' runs (a tile's row is one run, DecodeTile's): red the first column drawn, green
    /// the last (first past last: none). A column is a byte, so a tile with HD ground is at most TerrainRunWidest wide.
    /// </summary>
    constexpr int32_t TerrainRunColumns = 1;
    constexpr int32_t TerrainRunWidest = UINT8_MAX + 1;

    /// <summary>
    /// Writes the rows' runs of a tile <paramref name="width"/> pixels wide into the last column of
    /// <paramref name="texels"/>, where DecodeTile decoded it as <paramref name="height"/> rows of width +
    /// TerrainRunColumns value + state pairs.
    /// </summary>
    void WriteTileRuns(int32_t width, int32_t height, std::span<uint8_t> texels)
    {
        const int32_t stride = width + TerrainRunColumns;

        for (int32_t y = 0; y < height; ++y)
        {
            const std::span<uint8_t> line = texels.subspan(static_cast<size_t>(y) * stride * 2);
            int32_t first = UINT8_MAX;
            int32_t last = 0;

            for (int32_t x = 0; x < width; ++x)
            {
                if (line[x * 2 + 1] != 0)
                {
                    first = std::min(first, x);
                    last = std::max(last, x);
                }
            }

            line[width * 2] = static_cast<uint8_t>(first);
            line[width * 2 + 1] = static_cast<uint8_t>(last);
        }
    }

    /// <summary>Port-only (the kept ground): terrain.vshader's SeamReach, how far the seam pass reaches past a tile.</summary>
    constexpr int32_t TerrainSeamReach = 2;
    /// <summary>
    /// Port-only (the kept ground): the most parts a frame draws again (each launches the terrain's grid again; more go
    /// as their bounds) and the most it merges a pair at a time, the share of the clip past which it is drawn again
    /// whole, and the drawn pixels two parts' bounds may add to them to be drawn as one.
    /// </summary>
    constexpr size_t MostGroundParts = 8;
    constexpr size_t MostMergedParts = 64;
    constexpr int64_t WholeGroundPercent = 60;
    constexpr int64_t GroundMergeSlack = 64 * 64;
    /// <summary>
    /// Port-only (the kept ground, a zoom easing): the most a kept ground is magnified laid scaled to the view (a zoom
    /// key's step, 1.5x, and a little), past which it's drawn again; the least share of the terrain's clip it must
    /// cover (zoomed out past it, the rest is drawn directly: a zoom key's step out leaves it 44%).
    /// </summary>
    constexpr double MostGroundMagnification = 1.6;
    constexpr int64_t LeastScaledCoverPercent = 40;
    /// <summary>
    /// Port-only (SPEC-kept-forest.md): the colour a cell none of whose vertices the home side sees is filled with
    /// (shaders/terrain.vshader's fill), for the cells the kept view draws again at a step of the colour cycle.
    /// </summary>
    constexpr size_t UnseenHazeColor = 0x10;
    /// <summary>Port-only (the kept ground): a cell's draw in the terrain's first pass and its seam pass, and its haze.</summary>
    struct GroundCellDraw
    {
        bool First = false;
        bool Seam = false;
        /// <summary>The corners seen (0-4), or AllHazed for the fill (everything filled).</summary>
        int32_t Seen = 0;

        bool operator==(const GroundCellDraw&) const = default;
    };

    constexpr int32_t AllHazed = -1;

    /// <summary>The quad shader's uniforms (shaders/quad.vshader, cbuffer Quad), and the vertices it draws.</summary>
    struct QuadUniforms
    {
        float Rect[4];
        float TargetSize[4];
    };

    constexpr uint32_t QuadVertices = 6;
    /// <summary>
    /// Port-only (SPEC-kept-forest.md): the most parts a frame draws its kept view again in; past it, the parts'
    /// bounds as one.
    /// </summary>
    constexpr size_t MostViewParts = 32;
    /// <summary>
    /// Port-only (SPEC-kept-forest.md): how far past a part of the kept ground drawn again its laying in the kept view
    /// changes (drawn pixels): its gaps' fill reads that far (shaders/ground.pshader's GapReach).
    /// </summary>
    constexpr int32_t GroundGapReach = 3;

    /// <summary>Port-only: the kept ground's uniforms (shaders/ground.pshader, cbuffer Ground).</summary>
    struct GroundUniforms
    {
        /// <summary>The kept ground's origin (KeptGround::Origin) and the mode.</summary>
        int32_t Origin[4];
        float Scale[4];
        /// <summary>
        /// Port-only (SPEC-pan-water.md), for Over: the colour cycle's first index, its step now and the kept ground's;
        /// and its sources.
        /// </summary>
        int32_t Cycle[4];
        uint32_t CycleSources[8];
        /// <summary>Port-only (the view's Blank mode): palette entry 0's colour, as ClearBlank clears a surface to.</summary>
        float Blank[4];
        /// <summary>Port-only (SPEC-kept-wrap.md): how far the quad is moved on the target, onto a piece of the view.</summary>
        int32_t Moved[4];
    };

    /// <summary>
    /// Port-only (SPEC-kept-wrap.md): the kept ground's origin (KeptGround::Origin) from <paramref name="origin"/> once
    /// the view moved <paramref name="shift"/> (its drawn pixels now showing the kept pixels that far before them), in
    /// textures <paramref name="size"/> big.
    /// </summary>
    std::array<int32_t, 2> MovedOrigin(std::array<int32_t, 2> origin, std::array<int32_t, 2> shift,
                                       std::array<uint32_t, 2> size)
    {
        std::array<int32_t, 2> moved{};

        for (size_t axis = 0; axis < moved.size(); ++axis)
        {
            const int32_t span = std::max(static_cast<int32_t>(size[axis]), 1);
            moved[axis] = ((origin[axis] - shift[axis]) % span + span) % span;
        }

        return moved;
    }

    /// <summary>Port-only (SPEC-kept-wrap.md): a piece of a part of the kept ground drawn again.</summary>
    struct KeptPiece
    {
        /// <summary>Its texels in the kept ground's textures (inclusive).</summary>
        MCRect Texels{};
        /// <summary>How far the drawn pixels it shows are moved onto them (DrawTerrain's moved).</summary>
        std::array<int32_t, 2> Moved{};
    };

    /// <summary>
    /// Port-only (SPEC-kept-wrap.md): where drawn pixels <paramref name="part"/> lie in the kept ground's textures,
    /// <paramref name="size"/> big and wrapping at their edges from <paramref name="origin"/>: in up to four pieces,
    /// split at those edges.
    /// </summary>
    std::vector<KeptPiece> KeptPieces(const MCRect& part, std::array<int32_t, 2> origin, std::array<uint32_t, 2> size)
    {
        const int32_t width = static_cast<int32_t>(size[0]);
        const int32_t height = static_cast<int32_t>(size[1]);
        std::vector<KeptPiece> pieces;

        for (const int32_t down : {origin[1], origin[1] - height})
        {
            for (const int32_t across : {origin[0], origin[0] - width})
            {
                const MCRect texels{std::max(part.X0 + across, 0), std::max(part.Y0 + down, 0),
                                    std::min(part.X1 + across, width - 1), std::min(part.Y1 + down, height - 1)};

                if (texels.X0 <= texels.X1 && texels.Y0 <= texels.Y1)
                {
                    pieces.push_back({texels, {across, down}});
                }
            }
        }

        return pieces;
    }

    /// <summary>Port-only (HD movies): the movie conversion's uniforms (shaders/movie.pshader, cbuffer Movie).</summary>
    struct MovieUniforms
    {
        int32_t Factors[4];
        int32_t BlueFactors[4];
        int32_t Sizes[4];
    };

    /// <summary>
    /// Port-only (KindHdSmooth): the coverage marks' uniforms (shaders/hdcoverage.pshader, cbuffer Coverage): the frame's
    /// places, then its scale and which pass.
    /// </summary>
    struct CoverageUniforms
    {
        int32_t Place[4];
        int32_t Marking[4];
    };

    /// <summary>
    /// Port-only (KindHdSmooth): MarkHdCoverage's passes (_HdCoveragePipelines), in their order: the pixels a frame
    /// doesn't cover, then those it does.
    /// </summary>
    constexpr size_t HdCoverageSpread = 0;
    constexpr size_t HdCoverageCovered = 1;

    /// <summary>Port-only (HD movies): the textures a movie's frame takes: its three planes, colours and indices.</summary>
    constexpr size_t MovieTextures = 5;

    /// <summary>The terrain shader's vertex uniforms (shaders/terrain.vshader, cbuffer Terrain).</summary>
    struct TerrainUniforms
    {
        float TargetSize[4];
        int32_t Origin[4];
        int32_t Steps[4];
        int32_t Mesh[4];
        int32_t Grid[4];
        int32_t Corners[4];
        int32_t Clip[4];
        uint32_t Haze[4];
        int32_t Pane[4];
        /// <summary>
        /// Port-only: the target's drawn grid's offset across and down (MCDrawnGrid); zw (SPEC-kept-wrap.md) how far
        /// the tiles are moved on it (DrawTerrain's moved).
        /// </summary>
        int32_t Offset[4];
    };

    /// <summary>The address of the frame surface <paramref name="window"/> is (or lies over), or none.</summary>
    MCAddressKey SurfaceKeyOf(const MCWindow& window)
    {
        const std::shared_ptr<MCWindow> surface = MCRenderer::FrameSurfaceOf(window);
        return surface != nullptr ? MCAddressKey::Of(*surface) : MCAddressKey();
    }

    /// <summary>The address of the frame surface an underlay shows, or none.</summary>
    MCAddressKey SourceSurfaceKey(const MCUnderlay& underlay)
    {
        const std::shared_ptr<const MCWindow> source = underlay.Source.lock();
        return source != nullptr ? SurfaceKeyOf(*source) : MCAddressKey();
    }

    /// <summary>The address of the frame surface an underlay lies under, or none.</summary>
    MCAddressKey TargetSurfaceKey(const MCUnderlay& underlay)
    {
        const std::shared_ptr<MCWindow> target = MCRenderer::FrameSurfaceOver(underlay.TargetPixels);
        return target != nullptr ? MCAddressKey::Of(*target) : MCAddressKey();
    }

    /// <summary>The terrain atlas's width (tiles are packed in shelves; its height is what they take).</summary>
    constexpr int32_t TerrainAtlasWidth = 4096;

    /// <summary>
    /// The index shown at (<paramref name="x"/>, <paramref name="y"/>) of the GPU's screen (index
    /// <paramref name="pixel"/>) over an underlay shown in <paramref name="shown"/>: the index; at the key, the world
    /// pixel under the pixel's centre (<paramref name="world"/>'s indices, <paramref name="worldWidth"/> x
    /// <paramref name="worldHeight"/>, of a window <paramref name="window"/> big on a grid offset by
    /// <paramref name="offset"/>, MCDrawnGrid: the drawn pixel holding that place of the window). The composite
    /// shader's rule.
    /// </summary>
    uint8_t ShownIndex(uint8_t pixel, int32_t x, int32_t y, const MCRect& shown, std::span<const uint8_t> world,
                       int64_t worldWidth, int64_t worldHeight, std::array<uint32_t, 2> window,
                       std::array<int32_t, 2> offset)
    {
        if (pixel != MCRenderer::UnderlayKey)
        {
            return pixel;
        }

        // (2 * at + 1) * drawn / (2 * shown) + r / window, rounded down, within the drawn pixels that show a window
        // pixel (MCDrawnGrid::Showing: past them, the edge's).
        const auto drawnAt = [](int64_t at, int64_t shownSize, int64_t drawn, int64_t windowSize, int64_t r)
        {
            const int64_t size = std::max<int64_t>(windowSize, 1);
            const int64_t n = (2 * at + 1) * drawn * size + 2 * r * shownSize;
            const int64_t d = 2 * shownSize * size;
            const int64_t place = n >= 0 ? n / d : -((-n + d - 1) / d);
            const std::array<int64_t, 2> showing = MCDrawnGrid::Showing(
                static_cast<uint32_t>(windowSize), static_cast<uint32_t>(drawn), static_cast<int32_t>(r));
            return static_cast<size_t>(std::clamp<int64_t>(place, showing[0], showing[1]));
        };

        const size_t wx = drawnAt(x - shown.X0, shown.X1 - shown.X0 + 1, worldWidth, window[0], offset[0]);
        const size_t wy = drawnAt(y - shown.Y0, shown.Y1 - shown.Y0 + 1, worldHeight, window[1], offset[1]);
        return world[wy * static_cast<size_t>(worldWidth) + wx];
    }

    /// <summary>An HD frame's place in one of the terrain's HD atlases (or relief atlases), on a block's corner.</summary>
    struct HdPlace
    {
        uint32_t X = 0;
        uint32_t Y = 0;
        uint32_t Atlas = 0;
    };

    /// <summary>
    /// Places <paramref name="frames"/> (null: none) in shelves across up to HdTerrainAtlases atlases MaxHdAtlasSide
    /// wide (the GPUs' largest texture; a big map's tiles need more than one), each on whole blocks, into
    /// <paramref name="places"/>; gives each atlas's height, or none when they don't fit.
    /// </summary>
    std::optional<std::array<uint32_t, HdTerrainAtlases>> ShelveHdFrames(
        std::span<const std::shared_ptr<const MCHdArt::Frame>> frames, std::vector<HdPlace>& places)
    {
        places.assign(frames.size(), HdPlace{});
        std::array<uint32_t, HdTerrainAtlases> heights{};
        uint32_t atlas = 0;
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t rowHeight = 0;

        for (size_t i = 0; i < frames.size(); ++i)
        {
            if (frames[i] == nullptr)
            {
                continue;
            }

            const auto width = static_cast<uint32_t>(MCBc7::Padded(frames[i]->Width));
            const auto height = static_cast<uint32_t>(MCBc7::Padded(frames[i]->Height));

            if (x + width > MaxHdAtlasSide)
            {
                y += rowHeight;
                x = 0;
                rowHeight = 0;
            }

            if (y + height > MaxHdAtlasSide)
            {
                ++atlas;
                x = 0;
                y = 0;
                rowHeight = 0;
            }

            if (atlas >= HdTerrainAtlases || width > MaxHdAtlasSide)
            {
                return std::nullopt;
            }

            places[i] = HdPlace{x, y, atlas};
            x += width;
            rowHeight = std::max(rowHeight, height);
            heights[atlas] = std::max(heights[atlas], y + rowHeight);
        }

        return heights;
    }
}

namespace
{
    // Port-only: the most helper threads MakePipelines takes. The longest single pipeline bounds the wait once a few
    // run at a time (~50 pipelines, the slowest ~0.7 s on its own on the A10), so more threads would add nothing.
    constexpr size_t MostPipelineHelpers = 7;
    // A wait for the pipelines this long is logged (a driver's empty shader cache): warm, they take milliseconds.
    constexpr std::chrono::duration<double> SlowPipelines{1.0};
}

void MCVulkanRenderer::MakePipelines(std::vector<PipelineJob>& jobs)
{
    // The slow ones first, so that the last to finish is a quick one.
    std::ranges::stable_partition(jobs, &PipelineJob::Slow);
    const size_t threads = std::thread::hardware_concurrency();
    MCWorkers workers(std::min(threads > 1 ? threads - 1 : 0, MostPipelineHelpers));
    const auto started = std::chrono::steady_clock::now();
    workers.Run(jobs.size(),
                [&jobs](size_t i)
                {
                    if (!jobs[i].Make())
                    {
                        SDL_Log("MCVulkanRenderer: the %s pipeline wasn't made (%s)", jobs[i].Name.c_str(),
                                SDL_GetError());
                    }
                });

    if (const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started; took >= SlowPipelines)
    {
        SDL_Log("MCVulkanRenderer: %zu pipelines took %.1f s on %zu threads (the driver's shader cache empty?)",
                jobs.size(), took.count(), workers.Helpers() + 1);
    }

    jobs.clear();
}

std::expected<std::unique_ptr<MCVulkanRenderer>, std::string> MCVulkanRenderer::Create(
    std::shared_ptr<SDL_GPUDevice> device, std::shared_ptr<MCUploadSlots> slots, std::vector<PipelineJob>& moreJobs)
{
    auto renderer = std::make_unique<MCVulkanRenderer>(Key{});
    renderer->_Device = device;
    renderer->_Slots = std::move(slots);
    renderer->_Run = renderer->NewRun();
    // Port-only (MCHdArt::FillGpu): the mission's fill stages its pictures in the renderer's upload slots.
    MCHdArt::SetUploadSlots(renderer->_Slots, renderer->TakesBc7());
    // Port-only: the card the HD art frames' room is asked of is the one SDL's device runs on, which SDL names.
    const char* const deviceName =
        SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device.get()), SDL_PROP_GPU_DEVICE_NAME_STRING, "");
    renderer->_Room.emplace(deviceName != nullptr ? deviceName : "");

    auto vertex = MCVulkanShaders::Load(device, MCVulkanShaders::DrawVertex);

    if (!vertex)
    {
        return std::unexpected(vertex.error());
    }

    renderer->_VertexShader = std::move(*vertex);
    auto fragment = MCVulkanShaders::Load(device, MCVulkanShaders::DrawFragment);

    if (!fragment)
    {
        return std::unexpected(fragment.error());
    }

    renderer->_FragmentShader = std::move(*fragment);

    // Port-only: the same for the draws of the original's own kinds alone and of HD art frames alone, and for the
    // terrain layer's.
    // Port-only: and the stands builds of them all and of the kept ground's (for the passes with a surface's stands).
    for (auto [info, shader] :
         {std::pair{&MCVulkanShaders::DrawBasicFragment, &renderer->_BasicFragmentShader},
          std::pair{&MCVulkanShaders::DrawHdFragment, &renderer->_HdFragmentShader},
          std::pair{&MCVulkanShaders::DrawTreesFragment, &renderer->_TreesFragmentShader},
          std::pair{&MCVulkanShaders::DrawTerrainFragment, &renderer->_TerrainFragmentShader},
          std::pair{&MCVulkanShaders::DrawStandsFragment, &renderer->_StandsFragmentShader},
          std::pair{&MCVulkanShaders::DrawBasicStandsFragment, &renderer->_StandsBasicFragmentShader},
          std::pair{&MCVulkanShaders::DrawHdStandsFragment, &renderer->_StandsHdFragmentShader},
          std::pair{&MCVulkanShaders::DrawTreesStandsFragment, &renderer->_StandsTreesFragmentShader},
          std::pair{&MCVulkanShaders::DrawTerrainStandsFragment, &renderer->_StandsTerrainFragmentShader},
          std::pair{&MCVulkanShaders::GroundStandsFragment, &renderer->_StandsGroundShader}})
    {
        auto loaded = MCVulkanShaders::Load(device, *info);

        if (!loaded)
        {
            return std::unexpected(loaded.error());
        }

        *shader = std::move(*loaded);
    }

    // The terrain layer: its own vertex shader, and its own fragment shader (the draws' for its kinds alone).
    auto terrain = MCVulkanShaders::Load(device, MCVulkanShaders::TerrainVertex);

    if (!terrain)
    {
        return std::unexpected(terrain.error());
    }

    renderer->_TerrainShader = std::move(*terrain);

    // Port-only: the kept ground's copy (KeepGround): a rectangle of the target, with its own fragment shader; and
    // (HD movies) the movie conversion, the same way.
    for (auto [info, shader] : {std::pair{&MCVulkanShaders::Quad, &renderer->_QuadShader},
                                std::pair{&MCVulkanShaders::GroundFragment, &renderer->_GroundShader},
                                std::pair{&MCVulkanShaders::MovieFragment, &renderer->_MovieShader},
                                std::pair{&MCVulkanShaders::HdCoverageFragment, &renderer->_HdCoverageShader}})
    {
        auto loaded = MCVulkanShaders::Load(device, *info);

        if (!loaded)
        {
            return std::unexpected(loaded.error());
        }

        *shader = std::move(*loaded);
    }

    // A surface's targets: its colours, its indices and (port-only, HD weather) its glints. Opaque draws write all
    // three; blended draws blend their premultiplied colour over the colours and the glints (ONE, ONE_MINUS_SRC_ALPHA)
    // and leave the indices. A shadow (HD lighting) takes the colours' alpha down by its own (ZERO,
    // ONE_MINUS_SRC_ALPHA) and leaves the rest, as an index-only draw leaves all but the indices. Port-only (HD
    // weather): each is made for a pass's targets (`layout`), with the glints and without, and port-only, with the
    // stands before them, which are written wherever the indices' alpha is, and by a fold (a forest's HD frame with its
    // index pass folded in): that blends the indices' red, green and blue in by its alpha there (1 where it writes its
    // index, 0 where it leaves the one under it) and leaves their alpha, writing what stands in the stands alone
    // (shaders/channels.hlsli).
    const auto makePipeline = [&](SurfaceLayout layout, SDL_GPUShader& vertexShader, bool blend, bool indexOnly = false,
                                  bool shadow = false, bool marks = false,
                                  MCOptionalRef<SDL_GPUShader> fragmentShader = std::nullopt, bool fold = false)
    {
        const size_t glints = layout.GlintsTarget();
        SDL_GPUColorTargetDescription targets[MostSurfaceTargets]{};
        targets[0].format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
        targets[1].format = IndexFormat;
        targets[glints].format = GlintFormat;

        if (indexOnly)
        {
            targets[0].blend_state.enable_color_write_mask = true;
            targets[0].blend_state.color_write_mask = 0;
            targets[glints].blend_state.enable_color_write_mask = true;
            targets[glints].blend_state.color_write_mask = 0;
        }

        if (blend)
        {
            for (SDL_GPUColorTargetBlendState* const colors : {&targets[0].blend_state, &targets[glints].blend_state})
            {
                colors->enable_blend = true;
                colors->src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                colors->dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
                colors->color_blend_op = SDL_GPU_BLENDOP_ADD;
                colors->src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                colors->dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
                colors->alpha_blend_op = SDL_GPU_BLENDOP_ADD;
            }

            targets[1].blend_state.enable_color_write_mask = true;
            targets[1].blend_state.color_write_mask = 0;
        }

        if (shadow)
        {
            SDL_GPUColorTargetBlendState& light = targets[0].blend_state;
            light.enable_blend = true;
            light.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            light.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            light.color_blend_op = SDL_GPU_BLENDOP_ADD;
            light.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            light.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            light.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
            light.enable_color_write_mask = true;
            light.color_write_mask = SDL_GPU_COLORCOMPONENT_A;
            targets[1].blend_state.enable_color_write_mask = true;
            targets[1].blend_state.color_write_mask = 0;
            targets[glints].blend_state.enable_color_write_mask = true;
            targets[glints].blend_state.color_write_mask = 0;
        }

        // Port-only: a forest's HD frame (HDSway) writes the sway mark (the indices' alpha) alone, as an HD frame's
        // mark pass (indexOnly too) writes what stands on the ground, with the feet of the unit it is (green and blue,
        // shaders/channels.hlsli's FeetShift; none for anything else).
        if (marks)
        {
            targets[1].blend_state.enable_color_write_mask = true;
            targets[1].blend_state.color_write_mask =
                indexOnly ? SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B | SDL_GPU_COLORCOMPONENT_A
                          : SDL_GPU_COLORCOMPONENT_A;
        }

        if (fold)
        {
            SDL_GPUColorTargetBlendState& indices = targets[1].blend_state;
            indices.enable_blend = true;
            indices.src_color_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
            indices.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
            indices.color_blend_op = SDL_GPU_BLENDOP_ADD;
            indices.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
            indices.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
            indices.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
            indices.enable_color_write_mask = true;
            indices.color_write_mask = SDL_GPU_COLORCOMPONENT_R | SDL_GPU_COLORCOMPONENT_G | SDL_GPU_COLORCOMPONENT_B;
        }

        // Port-only: the stands are written wherever the indices' alpha is, and by a fold.
        if (layout.Stands)
        {
            const SDL_GPUColorTargetBlendState& indices = targets[1].blend_state;
            const bool writesMark =
                !indices.enable_color_write_mask || (indices.color_write_mask & SDL_GPU_COLORCOMPONENT_A) != 0;
            targets[StandsTarget].format = StandsFormat;
            targets[StandsTarget].blend_state.enable_color_write_mask = true;
            targets[StandsTarget].blend_state.color_write_mask = writesMark || fold ? SDL_GPU_COLORCOMPONENT_R : 0;
        }

        SDL_GPUGraphicsPipelineCreateInfo pipeline{};
        pipeline.vertex_shader = &vertexShader;
        pipeline.fragment_shader =
            fragmentShader.has_value() ? &fragmentShader->get() : renderer->_FragmentShader.get();
        pipeline.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
        pipeline.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
        pipeline.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
        pipeline.target_info.num_color_targets = layout.Targets();
        pipeline.target_info.color_target_descriptions = targets;
        return MCGpuHandle<SDL_GPUGraphicsPipeline>(SDL_CreateGPUGraphicsPipeline(device.get(), &pipeline),
                                                    MCGpuRelease{device});
    };

    // Port-only: each pipeline a job, all made at once with the presenter's (MakePipelines), here, before Create
    // returns (so the jobs may use what Create holds). Slow: a full build of the draw shader ("every") and the shadow,
    // which NVIDIA's driver took 0.48-0.69 s each to compile with its cache empty (the A10, 13 Nov; the rest 0.15 s
    // or less).
    std::vector<PipelineJob> jobs;
    const auto job = [&jobs](std::string name, bool slow, MCGpuHandle<SDL_GPUGraphicsPipeline>& into,
                             std::function<MCGpuHandle<SDL_GPUGraphicsPipeline>()> make)
    {
        jobs.push_back(PipelineJob{std::move(name), slow, [&into, make = std::move(make)]
                                   {
                                       into = make();
                                       return into != nullptr;
                                   }});
    };

    // Port-only: a set's fragment shaders: the draws' (every kind, the original's own, HD frames', a forest's HD
    // frames'), the terrain's and the kept ground's; the stands builds for the passes with the stands.
    // Borrowed from the renderer's handles, every one loaded above, while the pipelines are made.
    struct SetShaders
    {
        SDL_GPUShader& Every;
        SDL_GPUShader& Basic;
        SDL_GPUShader& Hd;
        SDL_GPUShader& Trees;
        SDL_GPUShader& Terrain;
        SDL_GPUShader& Ground;
    };

    const SetShaders plainShaders{*renderer->_FragmentShader,        *renderer->_BasicFragmentShader,
                                  *renderer->_HdFragmentShader,      *renderer->_TreesFragmentShader,
                                  *renderer->_TerrainFragmentShader, *renderer->_GroundShader};
    const SetShaders standsShaders{*renderer->_StandsFragmentShader,        *renderer->_StandsBasicFragmentShader,
                                   *renderer->_StandsHdFragmentShader,      *renderer->_StandsTreesFragmentShader,
                                   *renderer->_StandsTerrainFragmentShader, *renderer->_StandsGroundShader};

    const auto makeSurfacePipelines = [&](SurfaceLayout layout, std::string_view surface)
    {
        SurfacePipelines& pipelines = renderer->_SurfacePipelines[layout.Set()];
        const SetShaders& shaders = layout.Stands ? standsShaders : plainShaders;
        // Port-only: the tree build's draws are a forest's HD frames alone, blended with their marks (VariantOf).
        const auto makeDrawPipelines =
            [&](DrawPipelines& draws, SDL_GPUShader& fragmentShader, std::string_view variant, bool slow, bool trees)
        {
            SDL_GPUShader& vertexShader = *renderer->_VertexShader;
            const auto draw = [&](std::string_view kind, MCGpuHandle<SDL_GPUGraphicsPipeline>& into, bool blend,
                                  bool indexOnly, bool marks, bool fold = false)
            {
                job(std::format("{} draw ({}, {})", surface, variant, kind), slow, into,
                    [&makePipeline, vertex = std::ref(vertexShader), fragment = std::ref(fragmentShader), layout, blend,
                     indexOnly, marks, fold]
                    { return makePipeline(layout, vertex, blend, indexOnly, false, marks, fragment, fold); });
            };

            if (!trees)
            {
                draw("opaque", draws.Opaque, false, false, false);
                draw("blend", draws.Blend, true, false, false);
                draw("index only", draws.IndexOnly, false, true, false);
                draw("index marks", draws.IndexMarks, false, true, true);
            }

            draw("blend marks", draws.BlendMarks, true, false, true);

            // Port-only: a fold, only in a pass with the stands.
            if (layout.Stands)
            {
                draw("blend fold", draws.BlendFold, true, false, true, true);
            }
        };

        makeDrawPipelines(pipelines.Draws[static_cast<size_t>(DrawVariant::Every)], shaders.Every, "every", true,
                          false);
        makeDrawPipelines(pipelines.Draws[static_cast<size_t>(DrawVariant::Basic)], shaders.Basic, "basic", false,
                          false);
        makeDrawPipelines(pipelines.Draws[static_cast<size_t>(DrawVariant::Hd)], shaders.Hd, "hd", false, false);
        makeDrawPipelines(pipelines.Draws[static_cast<size_t>(DrawVariant::Trees)], shaders.Trees, "trees", false,
                          true);
        job(std::format("{} shadow", surface), true, pipelines.Shadow, [&, layout]
            { return makePipeline(layout, *renderer->_VertexShader, false, false, true, false, shaders.Every); });
        job(std::format("{} terrain", surface), false, pipelines.Terrain, [&, layout]
            { return makePipeline(layout, *renderer->_TerrainShader, false, false, false, false, shaders.Terrain); });
        job(std::format("{} terrain seam", surface), false, pipelines.TerrainSeam, [&, layout]
            { return makePipeline(layout, *renderer->_TerrainShader, true, false, false, false, shaders.Terrain); });
        job(std::format("{} ground", surface), false, pipelines.Ground, [&, layout]
            { return makePipeline(layout, *renderer->_QuadShader, false, false, false, false, shaders.Ground); });
        job(std::format("{} ground over", surface), false, pipelines.GroundOver, [&, layout]
            { return makePipeline(layout, *renderer->_QuadShader, true, false, false, false, shaders.Ground); });
        job(std::format("{} ground indices", surface), false, pipelines.GroundIndex, [&, layout]
            { return makePipeline(layout, *renderer->_QuadShader, false, true, false, false, shaders.Ground); });
    };

    makeSurfacePipelines(SurfaceLayouts[0], "plain");
    makeSurfacePipelines(SurfaceLayouts[1], "glints");
    makeSurfacePipelines(SurfaceLayouts[2], "stands");
    makeSurfacePipelines(SurfaceLayouts[3], "stands and glints");

    // Port-only (HD movies): the movie conversion writes a movie picture's colours alone, every pixel.
    job("movie", false, renderer->_MoviePipeline,
        [&]
        {
            SDL_GPUColorTargetDescription colors{};
            colors.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
            SDL_GPUGraphicsPipelineCreateInfo pipeline{};
            pipeline.vertex_shader = renderer->_QuadShader.get();
            pipeline.fragment_shader = renderer->_MovieShader.get();
            pipeline.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
            pipeline.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
            pipeline.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
            pipeline.target_info.num_color_targets = 1;
            pipeline.target_info.color_target_descriptions = &colors;
            return MCGpuHandle<SDL_GPUGraphicsPipeline>(SDL_CreateGPUGraphicsPipeline(device.get(), &pipeline),
                                                        MCGpuRelease{device});
        });

    // Port-only (KindHdSmooth): MarkHdCoverage's passes write an HD index texture's green alone, blended so its marks
    // change without being read: less where a frame doesn't cover a pixel, at least where it does.
    for (const auto [pass, op] : {std::pair{HdCoverageSpread, SDL_GPU_BLENDOP_REVERSE_SUBTRACT},
                                  std::pair{HdCoverageCovered, SDL_GPU_BLENDOP_MAX}})
    {
        job(std::format("hd coverage {}", pass), false, renderer->_HdCoveragePipelines[pass],
            [&, op]
            {
                SDL_GPUColorTargetDescription indices{};
                indices.format = SDL_GPU_TEXTUREFORMAT_R8G8_UNORM;
                indices.blend_state.enable_blend = true;
                indices.blend_state.color_blend_op = op;
                indices.blend_state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                indices.blend_state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                indices.blend_state.alpha_blend_op = op;
                indices.blend_state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                indices.blend_state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
                indices.blend_state.enable_color_write_mask = true;
                indices.blend_state.color_write_mask = SDL_GPU_COLORCOMPONENT_G;
                SDL_GPUGraphicsPipelineCreateInfo pipeline{};
                pipeline.vertex_shader = renderer->_QuadShader.get();
                pipeline.fragment_shader = renderer->_HdCoverageShader.get();
                pipeline.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
                pipeline.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
                pipeline.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
                pipeline.target_info.num_color_targets = 1;
                pipeline.target_info.color_target_descriptions = &indices;
                return MCGpuHandle<SDL_GPUGraphicsPipeline>(SDL_CreateGPUGraphicsPipeline(device.get(), &pipeline),
                                                            MCGpuRelease{device});
            });
    }

    std::ranges::move(moreJobs, std::back_inserter(jobs));
    moreJobs.clear();
    MakePipelines(jobs);

    if (!std::ranges::all_of(SurfaceLayouts, [&](SurfaceLayout layout)
                             { return renderer->_SurfacePipelines[layout.Set()].Made(layout.Stands); }))
    {
        return std::unexpected(std::string("SDL_CreateGPUGraphicsPipeline(draw) failed"));
    }

    if (renderer->_MoviePipeline == nullptr)
    {
        return std::unexpected(std::string("SDL_CreateGPUGraphicsPipeline(movie) failed"));
    }

    if (!std::ranges::all_of(renderer->_HdCoveragePipelines, [](const auto& made) { return made != nullptr; }))
    {
        return std::unexpected(std::string("SDL_CreateGPUGraphicsPipeline(hd coverage) failed"));
    }

    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    renderer->_Nearest =
        MCGpuHandle<SDL_GPUSampler>(SDL_CreateGPUSampler(device.get(), &sampler), MCGpuRelease{device});

    if (renderer->_Nearest == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUSampler"));
    }

    sampler.min_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    sampler.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sampler.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    renderer->_Linear = MCGpuHandle<SDL_GPUSampler>(SDL_CreateGPUSampler(device.get(), &sampler), MCGpuRelease{device});

    if (renderer->_Linear == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUSampler(linear)"));
    }

    for (auto made :
         {renderer->EnsureTexture(renderer->_Blank, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, 1, 1),
          renderer->EnsureTexture(renderer->_AlphaTexture, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, AlphaColorCount, 2),
          renderer->EnsureTexture(renderer->_PaletteTexture, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, 256, PaletteRows)})
    {
        if (!made)
        {
            return std::unexpected(made.error());
        }
    }

    std::ranges::fill(renderer->QueueUpload(renderer->_Blank.Handle, 0, 0, 1, 1, 4), uint8_t{0});
    return renderer;
}

MCVulkanRenderer::~MCVulkanRenderer()
{
    if (_Device == nullptr)
    {
        return;
    }

    // Port-only: the fill stages no more in this renderer's slots.
    if (_Slots != nullptr)
    {
        MCHdArt::SetUploadSlots(nullptr, false);
    }

    SDL_WaitForGPUIdle(_Device.get());

    for (Surface& surface : _RunSurfaces)
    {
        Release(surface.Target);
        Release(surface.Index);
        Release(surface.Stands);
        Release(surface.Copy);
        Release(surface.Glints);
    }

    for (Page& page : _Pages)
    {
        Release(page.Texture);
    }

    for (auto& [key, picture] : _Pictures)
    {
        Release(picture.Texture);
    }

    for (auto& [key, picture] : _HdPictures)
    {
        Release(picture.Texture);
        Release(picture.HdColors);
    }

    _HdMovies.clear();

    for (auto& [key, picture] : _SharpGlyphs)
    {
        Release(picture.Texture);
    }

    for (std::vector<SharedPage>* pages : {&_HdPages, &_SharpPages, &_SparePages})
    {
        for (SharedPage& page : *pages)
        {
            Release(page.Texture);
            Release(page.HdColors);
        }
    }

    for (const std::shared_ptr<MCTexture>& texture : MCRenderer::Textures())
    {
        OnTextureReleased(*texture);
    }

    for (SealedFrame* run : {&_Run, &_SpareRun})
    {
        if (*run != nullptr)
        {
            EmptyRun(**run);
        }
    }

    Release(_Blank);
    Release(_TableTexture);
    Release(_AlphaTexture);
    Release(_FitTexture);
    Release(_PaletteTexture);
    Release(_Strip);

    _DrawBuffer.reset();
    _Nearest.reset();
    _Linear.reset();
    ReleaseTerrainMesh();
    _SurfacePipelines = {};
    _MoviePipeline.reset();
    _MovieShader.reset();
    _HdCoveragePipelines = {};
    _HdCoverageShader.reset();
    _VertexShader.reset();
    _FragmentShader.reset();
    _BasicFragmentShader.reset();
    _HdFragmentShader.reset();
    _TerrainFragmentShader.reset();
    _StandsFragmentShader.reset();
    _StandsBasicFragmentShader.reset();
    _StandsHdFragmentShader.reset();
    _StandsTerrainFragmentShader.reset();
    _StandsGroundShader.reset();
    _TerrainShader.reset();
}

void MCVulkanRenderer::Release(Texture& texture)
{
    // Released to the device once nothing holds it (an upload or a frame picture of the frame being recorded).
    texture = Texture{};
}

std::expected<void, std::string> MCVulkanRenderer::EnsureTexture(Texture& texture, MCMemoryLedger::MCHolder holder,
                                                                 SDL_GPUTextureFormat format,
                                                                 SDL_GPUTextureUsageFlags usage, uint32_t width,
                                                                 uint32_t height)
{
    if (texture.Handle != nullptr && texture.Width == width && texture.Height == height)
    {
        return {};
    }

    Release(texture);
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = format;
    info.usage = usage;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    texture.Handle = MCGpuCounted::MakeTexture(_Device, info, holder);

    if (texture.Handle == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUTexture"));
    }

    texture.Width = width;
    texture.Height = height;

    if (MCFrameLog::Enabled())
    {
        MCFrameLog::Note(std::format("GPU texture made, {}x{}", width, height));
    }

    return {};
}

std::span<uint8_t> MCVulkanRenderer::QueueUpload(std::shared_ptr<SDL_GPUTexture> texture, uint32_t x, uint32_t y,
                                                 uint32_t width, uint32_t height, uint32_t bytesPerPixel)
{
    return QueueUpload(*_Run, std::move(texture), x, y, width, height, bytesPerPixel);
}

std::span<uint8_t> MCVulkanRenderer::QueueUpload(FrameRun& run, std::shared_ptr<SDL_GPUTexture> texture, uint32_t x,
                                                 uint32_t y, uint32_t width, uint32_t height, uint32_t bytesPerPixel)
{
    // Port-only (SPEC-memory.md's upload slots): into the slots, never waiting (past them when none are free).
    const size_t size = static_cast<size_t>(width) * height * bytesPerPixel;
    const MCUploadBatch::MCStaged staged = run.Staging.Stage(size, FrameLeaseBytes, false);
    run.Uploads.push_back(
        Upload{std::move(texture), x, y, width, height, bytesPerPixel, staged.Offset, staged.Buffer, nullptr});
    return staged.Bytes;
}

void MCVulkanRenderer::NotSupported(std::string_view command)
{
    if (_Unsupported[std::string(command)]++ == 0)
    {
        SDL_Log("MCVulkanRenderer: %.*s isn't drawn on the GPU yet", static_cast<int>(command.size()), command.data());
    }
}

void MCVulkanRenderer::BeginRecording()
{
    if (_Recording)
    {
        return;
    }

    _Recording = true;

    if (RecordingStarts)
    {
        RecordingStarts();
    }

    // Port-only: the shared pages' places let go before the last frame ran are free now.
    FreeRetiredPlaces();

    // The atlas starts again when it has grown too big (nothing of the last frame is drawn from it any more).
    if (_Pages.size() > MaxPages)
    {
        for (Page& page : _Pages)
        {
            Release(page.Texture);
        }

        _Pages.clear();
        _DataImages.clear();
    }

    // Pictures go when unused for a while, or, oldest first, when they take more than their budget (pictures drawn
    // each frame, such as the shape transforms' work buffer, make a new one every frame); a few at a time.
    TrimPictures(_Pictures, _PictureBytes, PictureBudget, 1);
    // Port-only: the sharp pictures stay while their budget holds them, drawn lately or not: made again, each costs a
    // redraw on the CPU, and a screen's are hundreds (at 240 Hz the 300 frames unused took 1.25 s, so a return to a
    // screen redrew its text and line art).
    TrimPictures(_SharpGlyphs, _SharpGlyphBytes, SharpGlyphBudget, HdRgbaBytes, true);

    // Port-only (HD art): the HD art frames go only past the room the machine gives them (and the frames kept in
    // memory only while it's short of memory), or, once the pack changes, those of the old one (drawn before the
    // change: no frame of the new pack has their numbers).
    if (const uint64_t pack = MCHdArt::PackVersion(); pack != _HdPicturesPack)
    {
        _HdPicturesPack = pack;
        _HdPackChanged = _Frame;
    }

    const MCMemoryRoom::MCFrameRoom room =
        _Room.has_value() ? _Room->Frame(_HdPictureBytes) : MCMemoryRoom::MCFrameRoom{};
    // Port-only (SPEC-memory.md's indices): the weather, shown, reads every unit's indices on the CPU.
    MCHdArt::KeepIndices(MCWeather::Shown() != MCWeatherKind::Clear);
    // Port-only (SPEC-memory.md's plan): on shared memory, the pictures' share of the art's room too.
    MCHdArt::NoteGpuRoom(room.PictureBytes);
    const std::optional<uint64_t> planned = MCHdArt::NextFrame(room.MemoryShort);
    TrimHdPictures(static_cast<size_t>(std::min(room.PictureBytes, planned.value_or(room.PictureBytes))));
    KeepSparePages();

    // Port-only (SPEC-memory.md's upload slots): the slots whose copies are done freed, waking a reader waiting for room.
    if (_Slots != nullptr)
    {
        _Slots->Reclaim();
    }

    // Port-only (MCHdArt::FillGpu): the mission's pictures the readers put in the upload slots, as the caps let them.
    PlaceStagedPictures();
    _HdPicturePayload.Set({.Payload = static_cast<int64_t>(_HdPictureBytes)});

    // Row 0 is the identity; rows dropped before the last frame ran are free now.
    if (_Tables.empty())
    {
        _Tables.resize(256);

        for (size_t i = 0; i < 256; ++i)
        {
            _Tables[i] = static_cast<uint8_t>(i);
        }

        _NewRows.push_back(0);
    }

    _FreeRows.insert(_FreeRows.end(), _ReleasedRows.begin(), _ReleasedRows.end());
    _ReleasedRows.clear();
}

auto MCVulkanRenderer::DropPicture(std::unordered_map<uint64_t, Picture>& pictures,
                                   std::unordered_map<uint64_t, Picture>::iterator it, size_t& bytes,
                                   size_t bytesPerPixel) -> std::unordered_map<uint64_t, Picture>::iterator
{
    bytes -= it->second.Bytes != 0
                 ? it->second.Bytes
                 : static_cast<size_t>(it->second.Texture.Width) * it->second.Texture.Height * bytesPerPixel;
    FreeShared(it->second);
    Release(it->second.Texture);
    Release(it->second.HdColors);
    return pictures.erase(it);
}

void MCVulkanRenderer::ForgetHdPicture(uint64_t id)
{
    _HdRefused.erase(id);

    if (const auto found = _HdPictures.find(id); found != _HdPictures.end())
    {
        DropHdPicture(found);
    }
}

void MCVulkanRenderer::ForgetShownHd(const MCHdArt::Frame& shown, MCOptionalRef<const MCHdArt::Frame> next)
{
    // Port-only (HD movies): a movie's picture stays for its next frame, which takes its place (its textures go once
    // nothing of the frame recorded holds them).
    if (shown.Movie == 0)
    {
        ForgetHdPicture(shown.Id);
        return;
    }

    _HdRefused.erase(shown.Id);

    if (!next || next->get().Movie != shown.Movie)
    {
        ReleaseMovie(shown.Movie);
    }
}

void MCVulkanRenderer::ReleaseMovie(uint64_t movie)
{
    const auto found = _HdMovies.find(movie);

    if (found == _HdMovies.end())
    {
        return;
    }

    // A frame drawn this frame still has its colours made as the frame runs (its textures go after).
    if (found->second.Convert)
    {
        const MoviePicture& movie = found->second;

        for (const Texture* texture :
             {&movie.Shown.Texture, &movie.Shown.HdColors, &movie.Luma, &movie.Blue, &movie.Red})
        {
            MCGpuCounted::Retire(texture->Handle);
        }

        _Run->RetiredMovies.push_back(std::move(found->second));
    }

    _HdMovies.erase(found);
}

void MCVulkanRenderer::TrimPictures(std::unordered_map<uint64_t, Picture>& pictures, size_t& bytes, size_t budget,
                                    size_t bytesPerPixel, bool keepIdle)
{
    // Those unused for a while (looked for every PictureSweepFrames frames), and past the budget those not drawn in
    // the last frame (they'd only go up again).
    const bool sweep = !keepIdle && _Frame % PictureSweepFrames == 0;

    if (!sweep && bytes <= budget)
    {
        return;
    }

    const auto idle = [&](uint64_t lastFrame) { return sweep && lastFrame + PictureFrames < _Frame; };
    std::vector<std::pair<uint64_t, uint64_t>> byAge;

    for (const auto& [key, picture] : pictures)
    {
        if (idle(picture.LastFrame) || (bytes > budget && picture.LastFrame + 1 < _Frame))
        {
            byAge.emplace_back(picture.LastFrame, key);
        }
    }

    // Oldest first, so the idle ones go first; at most TrimmedBytesPerFrame.
    std::ranges::sort(byAge);
    const size_t before = bytes;

    for (const auto& [lastFrame, key] : byAge)
    {
        if ((!idle(lastFrame) && bytes <= budget) || before - bytes >= TrimmedBytesPerFrame)
        {
            break;
        }

        DropPicture(pictures, pictures.find(key), bytes, bytesPerPixel);
    }
}

void MCVulkanRenderer::TrimHdPictures(size_t budget)
{
    // Least recently drawn first: those of an old pack, then, past the budget, those not drawn in the last frame;
    // past them, every picture was drawn since.
    const size_t before = _HdPictureBytes;

    while (!_HdOrder.empty() && before - _HdPictureBytes < TrimmedBytesPerFrame)
    {
        const auto oldest = _HdPictures.find(_HdOrder.front());

        if (oldest == _HdPictures.end())
        {
            _HdOrder.pop_front();
            continue;
        }

        const uint64_t lastFrame = oldest->second.LastFrame;

        if (lastFrame >= _HdPackChanged && (_HdPictureBytes <= budget || lastFrame + 1 >= _Frame))
        {
            break;
        }

        DropHdPicture(oldest);
    }
}

void MCVulkanRenderer::DropHdPicture(std::unordered_map<uint64_t, Picture>::iterator it)
{
    ++_HdPictureDrops;
    MCHdArt::PictureDropped(it->first);
    _HdOrder.erase(it->second.InOrder);
    DropPicture(_HdPictures, it, _HdPictureBytes, HdRgbaBytes);
}

uint16_t MCVulkanRenderer::SurfaceFor(const MCWindow& window)
{
    BeginRecording();
    const std::shared_ptr<MCWindow> surfaceWindow = MCRenderer::FrameSurfaceOf(window);
    const MCWindow& canonical = surfaceWindow != nullptr ? *surfaceWindow : window;
    const MCAddressKey key = MCAddressKey::Of(canonical);
    size_t index = 0;

    while (index < _Surfaces.size() && _Surfaces[index].Key != key)
    {
        ++index;
    }

    if (index == _Surfaces.size())
    {
        _Surfaces.push_back(Surface{});
        _Surfaces.back().Key = key;
        _Surfaces.back().Window = surfaceWindow;
    }

    Surface& surface = _Surfaces[index];
    const auto width = static_cast<uint32_t>(canonical.XMax + 1);
    const auto height = static_cast<uint32_t>(canonical.YMax + 1);

    if (surface.RecordedWidth != width || surface.RecordedHeight != height)
    {
        surface.RecordedWidth = width;
        surface.RecordedHeight = height;
        Record resize;
        resize.Resize = true;
        resize.SurfaceIndex = static_cast<uint16_t>(index);
        _Run->Records.push_back(resize);
    }

    return static_cast<uint16_t>(index);
}

auto MCVulkanRenderer::VariantOf(uint32_t op) -> DrawVariant
{
    const uint32_t kind = op & KindMask;

    if (kind <= KindTexelWalk && (op & SmoothEdges) == 0)
    {
        return DrawVariant::Basic;
    }

    // Port-only: a forest's HD frame (TreeFlags) through its own build.
    if ((op & TreeKnown) == TreeFlags)
    {
        return DrawVariant::Trees;
    }

    return kind == KindHd || kind == KindHdSmooth ? DrawVariant::Hd : DrawVariant::Every;
}

std::optional<uint8_t> MCVulkanRenderer::WipeColor(const FrameRun& run, const Record& record, const Surface& surface)
{
    if (record.Resize || record.TerrainDraw >= 0 || record.Count == 0 || record.Source != SourceKind::None ||
        record.Blend || record.IndexOnly || record.Shadow || record.Marks)
    {
        return std::nullopt;
    }

    // An opaque fill (no flags: no key, table or blend) over every window pixel the surface's drawn size shows.
    const DrawFields& draw = run.Draws[record.First];

    if (static_cast<uint32_t>(draw[8]) != KindFill || draw[0] > 0 || draw[1] > 0 ||
        draw[2] < static_cast<int32_t>(surface.MappedWidth) - 1 ||
        draw[3] < static_cast<int32_t>(surface.MappedHeight) - 1)
    {
        return std::nullopt;
    }

    return static_cast<uint8_t>(draw[9] & 255);
}

bool MCVulkanRenderer::DrawPipelines::Made(bool folds, bool trees) const
{
    return (trees || (Opaque != nullptr && Blend != nullptr && IndexOnly != nullptr && IndexMarks != nullptr)) &&
           BlendMarks != nullptr && (!folds || BlendFold != nullptr);
}

bool MCVulkanRenderer::SurfacePipelines::Made(bool folds) const
{
    for (size_t variant = 0; variant < Draws.size(); ++variant)
    {
        if (!Draws[variant].Made(folds, variant == static_cast<size_t>(DrawVariant::Trees)))
        {
            return false;
        }
    }

    return Shadow != nullptr && Terrain != nullptr && TerrainSeam != nullptr && Ground != nullptr &&
           GroundOver != nullptr && GroundIndex != nullptr;
}

const MCVulkanRenderer::SurfacePipelines& MCVulkanRenderer::PipelinesFor(const Surface& surface) const
{
    static_assert(SurfaceLayouts.size() == SurfaceSets);
    return _SurfacePipelines[SurfaceLayout{.Stands = surface.Folds, .Glints = surface.CatchesLight}.Set()];
}

SDL_GPUGraphicsPipeline* MCVulkanRenderer::DrawPipelines::For(const Record& record) const
{
    return record.IndexOnly ? (record.Marks ? IndexMarks.get() : IndexOnly.get())
           : record.Blend   ? (record.Fold    ? BlendFold.get()
                               : record.Marks ? BlendMarks.get()
                                              : Blend.get())
                            : Opaque.get();
}

uint32_t MCVulkanRenderer::WrittenChannels(bool blend, bool indexOnly, bool shadow, bool marks, bool fold)
{
    if (shadow)
    {
        return ColoursAlpha;
    }

    if (indexOnly)
    {
        return marks ? IndicesGreenBlueAlpha : IndicesChannels;
    }

    if (blend && fold)
    {
        return ColoursChannels | GlintsChannels | IndicesRedGreenBlue | StandsChannels;
    }

    if (blend)
    {
        return ColoursChannels | GlintsChannels | (marks ? IndicesAlpha : 0u);
    }

    return ColoursChannels | IndicesChannels | GlintsChannels;
}

bool MCVulkanRenderer::DrawsApart(const Record& later, uint16_t surface, SourceKind source, uint32_t sourceIndex,
                                  uint32_t channels, const MCRect& written)
{
    // A resize, or a terrain layer (which the kept ground takes as its surface's first, and which reads the fog's),
    // stays where it was among the draws.
    if (later.Resize || later.TerrainDraw >= 0)
    {
        return false;
    }

    // Another surface's draws write other targets: apart unless one reads the other's.
    if (later.SurfaceIndex != surface)
    {
        return !(later.Source == SourceKind::Surface && later.SourceIndex == surface) &&
               !(source == SourceKind::Surface && sourceIndex == later.SurfaceIndex);
    }

    // A draw's quad covers its rectangle's pixels alone (pixels.hlsli's DrawnCorner), so draws whose rectangles
    // don't meet, or that write other channels, never touch each other's pixels; neither may it write what the later
    // draws read of the target's copy.
    if (later.ReadsCopy && Overlaps(later.Reads, written))
    {
        return false;
    }

    return (later.Channels & channels) == 0 || !Overlaps(later.Writes, written);
}

void MCVulkanRenderer::LayOutDraws(FrameRun& run)
{
    // With no draw joining an earlier record, each record's draws are already together and in order.
    if (!run.DrawsMoved)
    {
        return;
    }

    _LaidDraws.clear();
    _LaidDraws.reserve(run.Draws.size());

    for (Record& record : run.Records)
    {
        const auto first = static_cast<uint32_t>(_LaidDraws.size());

        for (uint32_t draw = record.First, taken = 0; taken < record.Count; ++taken, draw = run.DrawNext[draw])
        {
            _LaidDraws.push_back(run.Draws[draw]);
        }

        record.First = first;
        record.Last = record.Count > 0 ? first + record.Count - 1 : first;
    }

    // (The links aren't followed again: the frame is run once, and emptied whatever happens.)
    std::swap(run.Draws, _LaidDraws);
    run.DrawsMoved = false;
}

MCRect MCVulkanRenderer::Clipped(const Surface& surface, const Quad& rect)
{
    return MCRect{std::max(rect[0], 0), std::max(rect[1], 0),
                  std::min(rect[2], static_cast<int32_t>(surface.RecordedWidth) - 1),
                  std::min(rect[3], static_cast<int32_t>(surface.RecordedHeight) - 1)};
}

void MCVulkanRenderer::NoteBlended(uint16_t surfaceIndex, const Quad& rect)
{
    Surface& surface = _Surfaces[surfaceIndex];

    if (const MCRect clipped = Clipped(surface, rect); !Empty(clipped))
    {
        surface.Blended.push_back(clipped);
    }
}

bool MCVulkanRenderer::Add(uint16_t surfaceIndex, SourceKind source, uint32_t sourceIndex, const Quad& rect,
                           const std::optional<Quad>& sourceAt, uint32_t op, uint32_t color, uint32_t before,
                           uint32_t after, bool join)
{
    // Port-only: a rehearsal's draws are left out; what they needed done first (their pictures found and queued to
    // go up) is done (MCRenderer::RehearsalScope).
    if (MCRenderer::Rehearsing())
    {
        return false;
    }

    // Port-only: a frame that ran meanwhile on another thread is shown now (the presenter's).
    if (Checkpoint && ++_DrawsSinceCheckpoint >= CheckpointDraws)
    {
        _DrawsSinceCheckpoint = 0;
        Checkpoint();
    }

    Surface& surface = _Surfaces[surfaceIndex];
    const MCRect clipped = Clipped(surface, rect);

    if (Empty(clipped))
    {
        return false;
    }

    DrawFields draw{};
    draw[0] = clipped.X0;
    draw[1] = clipped.Y0;
    draw[2] = clipped.X1;
    draw[3] = clipped.Y1;

    if (sourceAt.has_value())
    {
        // The source pixel of the clipped corner.
        const Quad& from = *sourceAt;
        draw[4] = from[0] + (draw[0] - rect[0]) * from[2];
        draw[5] = from[1] + (draw[1] - rect[1]) * from[3];
        draw[6] = from[2];
        draw[7] = from[3];
    }

    if (_Audited.has_value())
    {
        const uint32_t kind = op & KindMask;
        _Audited->Scaled = DrawnLarger(surfaceIndex);
        _Audited->Pixels += static_cast<int64_t>(draw[2] - draw[0] + 1) * (draw[3] - draw[1] + 1);
        // A table applied to what lies under a fill on a surface drawn larger (a fade: the logistics rows' darkening)
        // recolours the drawn colours at the output's resolution, drawing nothing of the original's pixels.
        const bool recolours = kind == KindFill && (op & TableAfter) != 0 && _Audited->Scaled;
        _Audited->Sharp |= kind == KindHd || kind == KindHdSmooth || kind == KindHdMap || kind == KindSmoothMap ||
                           kind == KindSmoothPolygon || kind == KindSharpGlyph || kind == KindSmoothLine ||
                           kind == KindSmoothEllipse || kind == KindSmoothBar || (op & SmoothEdges) != 0 || recolours;
    }

    const MCRect written{draw[0], draw[1], draw[2], draw[3]};
    const bool blend = (op & (AlphaBlend | TableAfter | SmoothEdges)) != 0 || (op & KindMask) == KindSmoothLine ||
                       (op & KindMask) == KindSmoothEllipse || (op & KindMask) == KindSmoothPolygon;

    // Only a blended draw can show fainter: an opaque one replaces what lies under it.
    if (blend && MCRenderer::DrawingGlow())
    {
        op |= Glow;
    }

    if (const std::optional<float> fill = MCRenderer::DrawingGroundFill(); fill.has_value())
    {
        const auto filled =
            static_cast<uint32_t>(std::lround(std::clamp(*fill, 0.0f, 1.0f) * static_cast<float>(GroundFillMost)));
        op |= GroundFill | filled << GroundFillShift;
    }

    if (const std::optional<float> feet = MCRenderer::DrawingStanding(); feet.has_value() && CarriesFeet(op))
    {
        color |= FeetBits(*feet);
    }

    draw[8] = static_cast<int32_t>(op);
    draw[9] = static_cast<int32_t>(color);
    draw[10] = static_cast<int32_t>(before);
    draw[11] = static_cast<int32_t>(after);

    // Port-only: where its picture lies in the textures it reads (a shared page's).
    if (source == SourceKind::Picture)
    {
        const FramePicture& picture = _Run->Pictures[sourceIndex];
        const PicturePlace& place = picture.Place;
        draw[20] = PackedPair(place.X, place.Y);
        draw[21] = PackedPair(place.HdX, place.HdY);
        draw[22] = PackedPair(place.Width, place.Height);
        draw[PlaceFlagsField] = picture.HdMarks ? static_cast<int32_t>(HdMarksSource) : 0;
    }

    // Port-only (HDSmoothPlace): placed past its whole window pixel by the scope's fraction.
    if (const std::optional<std::array<float, 2>> fraction = MCRenderer::DrawingSubPixel(); fraction.has_value())
    {
        draw[PlaceFlagsField] |= static_cast<int32_t>(SubPixelPlaced | SubPixelBits((*fraction)[0]) << SubPixelXShift |
                                                      SubPixelBits((*fraction)[1]) << SubPixelYShift);
    }

    // Port-only (HD lighting's sun relief): a terrain overlay's draws and a crater's or a footprint's lie on the ground.
    if (_DrawingOverlay || MCRenderer::DrawingOnGround())
    {
        draw[PlaceFlagsField] |= static_cast<int32_t>(LaidOnGround);
    }

    const bool indexOnly = (op & IndexOnly) != 0;
    const bool shadow = (op & KindMask) == KindShadow;
    // A forest's HD frame marks its sway; an HD frame's index-only draw is its mark pass (HdMarks::Standing).
    const bool hdFrame = (op & KindMask) == KindHd || (op & KindMask) == KindHdSmooth;
    const bool marks = indexOnly ? hdFrame : (op & Sways) != 0 && blend;
    // A forest's HD frame with its index pass folded in (HdMarks::Folded): the HD draw's last field says.
    const bool fold = hdFrame && marks && !indexOnly && (after & FoldsIndex) != 0;
    const DrawVariant variant = VariantOf(op);
    const uint32_t channels = WrittenChannels(blend, indexOnly, shadow, marks, fold);
    // Port-only (SPEC-kept-forest.md): an overlay's draws keep to records of their own, which the kept view can hold.
    // One may show a colour the cycle steps where its original pixels hold one, its colour field is one (the kinds
    // drawing a colour read it), or through a colour table (whose fits sample the cycled entries); its key takes the
    // content of the tables it reads (a row let go is another table's).
    const bool overlay = _DrawingOverlay;
    // Port-only (SPEC-kept-forest.md, part 2): a standing tree's draws too, keyed as an overlay's by its shape's colours
    // (a sun shadow shows none); one whose shape's colours aren't known taken as able to show a cycled colour.
    const bool tree = !overlay && MCRenderer::DrawingStandingTree();
    static const std::bitset<256> cycledColours = CycledColours();
    const bool cyclesBy = cycledColours.test(color & 0xffu) || (op & (TableBefore | TableAfter)) != 0;
    const bool treeColoursKnown = _TreeColours.has_value() || (op & SunShadowDraw) != 0;
    const bool overlayCycles =
        (overlay && ((_OverlayColours & cycledColours).any() || cyclesBy)) ||
        (tree && (!treeColoursKnown || (_TreeColours.value_or(std::bitset<256>{}) & cycledColours).any() || cyclesBy));
    uint64_t overlayTables = 0;

    for (const auto& [flag, row] : {std::pair{TableBefore, before}, std::pair{TableAfter, after}})
    {
        if ((overlay || tree) && (op & flag) != 0 && (static_cast<size_t>(row) + 1) * 256 <= _Tables.size())
        {
            overlayTables = XXH3_64bits_withSeed(&_Tables[static_cast<size_t>(row) * 256], 256, overlayTables ^ flag);
        }
    }

    // The draw's record, should it start one (its draws, First and Last, set then).
    Record fresh;
    fresh.SurfaceIndex = surfaceIndex;
    fresh.Source = source;
    fresh.SourceIndex = sourceIndex;
    fresh.Blend = blend;
    fresh.IndexOnly = indexOnly;
    fresh.Shadow = shadow;
    fresh.Marks = marks;
    fresh.Fold = fold;
    fresh.Variant = variant;
    fresh.Overlay = overlay;
    fresh.Tree = tree;
    fresh.OverlayCycles = overlayCycles;
    fresh.OverlayTables = overlayTables;
    fresh.Channels = channels;

    // A run of draws with the same target, bindings and pipeline, and (an overlay's or a tree's) the same key's parts for
    // the kept view (which Run's batches of records need not share).
    const auto sameRun = [&](const Record& last)
    {
        return SameDrawCall(*_Run, fresh, last) && last.OverlayCycles == overlayCycles &&
               last.OverlayTables == overlayTables;
    };

    std::optional<size_t> into;

    // The latest record's run goes on: a copy within the surface only when the draws are one command's and apart (else
    // each must see the ones before).
    if (!_Run->Records.empty() && sameRun(_Run->Records.back()) &&
        (join || (!_Run->Records.back().ReadsCopy && source != SourceKind::TargetCopy)))
    {
        into = _Run->Records.size() - 1;
    }
    else if (source != SourceKind::TargetCopy)
    {
        // Port-only: else an earlier record's, when no record since touches what the draw does (a forest's trees, each
        // drawing its colours, then its indices, take one batch for each pass rather than one a tree: SDL's Vulkan
        // driver writes all of a batch's bindings again).
        for (size_t at = _Run->Records.size(), looked = 0; at-- > 0 && looked < JoinReach; ++looked)
        {
            const Record& earlier = _Run->Records[at];

            if (sameRun(earlier) && !earlier.ReadsCopy)
            {
                into = at;
                _Run->DrawsMoved = true;
                break;
            }

            if (!DrawsApart(earlier, surfaceIndex, source, sourceIndex, channels, written))
            {
                break;
            }
        }
    }

    const auto drawn = static_cast<uint32_t>(_Run->Draws.size());

    if (into.has_value())
    {
        Record& joined = _Run->Records[*into];
        _Run->DrawNext[joined.Last] = drawn;
        joined.Last = drawn;
    }
    else
    {
        fresh.First = drawn;
        fresh.Last = drawn;
        _Run->Records.push_back(fresh);
        into = _Run->Records.size() - 1;
    }

    _Run->DrawNext.push_back(NoDraw);
    Record& record = _Run->Records[*into];

    // Port-only: the surface's passes this frame have its stands, which a fold writes (Surface::Folds).
    if (fold)
    {
        surface.Folds = true;
    }

    // Mirror mode leaves the blended pixels out of its comparison (an HD art frame's leave the indices under them
    // the original's).
    // An HD frame's or a smooth shape's colour pass leaves the indices an index-only pass wrote: they still compare.
    const uint32_t kind = op & KindMask;
    const bool keepsIndices = kind == KindHd || kind == KindHdSmooth || kind == KindHdMap || kind == KindSmoothMap ||
                              kind == KindSmoothPolygon || kind == KindSmoothLine || kind == KindSmoothEllipse;

    if (blend && !keepsIndices)
    {
        surface.Blended.push_back(written);
    }

    if (source == SourceKind::TargetCopy)
    {
        // The source rectangle of the target, read from the copy.
        const int32_t width = draw[2] - draw[0];
        const int32_t height = draw[3] - draw[1];
        const MCRect read{std::min(draw[4], draw[4] + width * draw[6]), std::min(draw[5], draw[5] + height * draw[7]),
                          std::max(draw[4], draw[4] + width * draw[6]), std::max(draw[5], draw[5] + height * draw[7])};
        record.ReadsCopy = true;
        record.Reads = Union(record.Reads, read);
    }

    record.Writes = Union(record.Writes, written);
    ++record.Count;
    _Run->Draws.push_back(draw);
    return true;
}

bool MCVulkanRenderer::AddSpan(uint16_t surface, const SourceRef& source, const Quad& at, const Quad& from, uint32_t op,
                               uint32_t color, uint32_t before, uint32_t after, const MCSpan& span, bool join)
{
    if (!Add(surface, source.Kind, source.Index, at, std::nullopt, op, color, before, after, join))
    {
        return false;
    }

    // The span's first column (the values are counted from it, wherever the draw was clipped) and the texture's
    // size, then its values.
    DrawFields& draw = _Run->Draws.back();
    draw[4] = span.X0;
    draw[6] = from[2];
    draw[7] = from[3];

    if ((op & 15u) == KindGouraud)
    {
        draw[12] = static_cast<int32_t>(span.Value);
        draw[13] = span.Slope;
    }
    else if ((op & 15u) == KindTexelWalk)
    {
        draw[12] = static_cast<int32_t>(span.Texel);
        draw[13] = span.Step0;
        draw[14] = span.StepU;
        draw[15] = span.StepV;
        draw[16] = static_cast<int32_t>(span.UFraction);
        draw[17] = static_cast<int32_t>(span.UStep);
        draw[18] = static_cast<int32_t>(span.VFraction);
        draw[19] = static_cast<int32_t>(span.VStep);
    }

    if (source.Kind == SourceKind::TargetCopy)
    {
        // A walk through the target itself may read any of it.
        Record& record = _Run->Records.back();
        record.ReadsCopy = true;
        record.Reads = MCRect{0, 0, from[2] - 1, from[3] - 1};
    }

    return true;
}

auto MCVulkanRenderer::TableSlotOf(MCColorTable table) -> std::optional<TableSlot>
{
    BeginRecording();
    const MCAddressKey key = MCAddressKey::OfData(table);

    if (const auto found = _TableSlots.find(key); found != _TableSlots.end())
    {
        const TableSlot& slot = found->second;

        // Mirror mode checks that nobody changed the bytes without saying so.
        if (MCRenderer::GpuDrawing() == MCGpuDrawing::Mirror &&
            std::memcmp(&_Tables[static_cast<size_t>(slot.Row) * 256], table.data(), 256) != 0)
        {
            Fatal(0, "MCVulkanRenderer: a colour table changed without MCRenderer::DataChanged");
        }

        return slot;
    }

    const std::optional<MCDataBlock> block = MCRenderer::DataBlockOf(key);

    if (!block.has_value() || block->Kind != MCDataKind::Tables || block->BytesFrom(key) < 256)
    {
        MCRenderer::NoteUnregistered("a colour table");
        return std::nullopt;
    }

    uint32_t row;

    if (!_FreeRows.empty())
    {
        row = _FreeRows.back();
        _FreeRows.pop_back();
    }
    else
    {
        row = static_cast<uint32_t>(_Tables.size() / 256);
        _Tables.resize(_Tables.size() + 256);
    }

    std::ranges::copy(table, _Tables.begin() + static_cast<ptrdiff_t>(row) * 256);
    _NewRows.push_back(row);
    ++_FrameUploads.TableRows;
    return _TableSlots.emplace(key, TableSlot{row, ++_LastTableId}).first->second;
}

uint32_t MCVulkanRenderer::TableRow(MCColorTable table)
{
    const std::optional<TableSlot> slot = TableSlotOf(table);
    return slot.has_value() ? slot->Row : 0;
}

void MCVulkanRenderer::SetColors(std::span<const SDL_Color> palette, std::span<const SDL_Color> before,
                                 std::span<const SDL_Color> brightening, const MCColorCycle& cycle)
{
    if (palette.size() >= _Colors.size())
    {
        std::array<SDL_Color, 256> beforeColors{};
        std::array<SDL_Color, 256> brighteningColors{};

        for (size_t i = 0; i < _Colors.size(); ++i)
        {
            const uint8_t value = static_cast<uint8_t>(i);
            beforeColors[i] = before.size() > i ? before[i] : SDL_Color{palette[i].r, palette[i].g, palette[i].b, 0};
            brighteningColors[i] = brightening.size() > i ? brightening[i] : SDL_Color{value, value, value, 255};
        }

        const auto same = [](const SDL_Color& a, const SDL_Color& b)
        { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };
        const auto sameRgb = [](const SDL_Color& a, const SDL_Color& b)
        { return a.r == b.r && a.g == b.g && a.b == b.b; };

        if (!std::equal(_Colors.begin(), _Colors.end(), palette.begin(), sameRgb) ||
            !std::ranges::equal(beforeColors, _BeforeColors, same) ||
            !std::ranges::equal(brighteningColors, _BrighteningColors, same))
        {
            std::copy_n(palette.begin(), _Colors.size(), _Colors.begin());
            _BeforeColors = beforeColors;
            _BrighteningColors = brighteningColors;
            _ColorsChanged = true;
        }
    }

    _Cycle = cycle;
}

void MCVulkanRenderer::UploadAlphaColors()
{
    // Per colour: the kind (row 0), and the premultiplied colour and coverage drawn over the pixel (row 1).
    const std::span<float> out = UploadAs<float>(QueueUpload(_AlphaTexture.Handle, 0, 0, AlphaColorCount, 2, 16));
    std::ranges::fill(out.first(static_cast<size_t>(AlphaColorCount) * 2 * 4), 0.0f);

    for (int32_t color = 0; color < AlphaColorCount; ++color)
    {
        const std::span<float> kind = out.subspan(static_cast<size_t>(color) * 4, 4);
        const std::span<float> blend = out.subspan(static_cast<size_t>(AlphaColorCount + color) * 4, 4);
        const MCAlphaColor& entry = MCAlphaColors[color];

        if (color == 0 || color == 0xff)
        {
            kind[0] = AlphaNothing;
        }
        else if (OpaqueAlphaColor(color))
        {
            kind[0] = AlphaOpaque;
        }
        else
        {
            const MCAlphaBlend drawn = AlphaColorBlend(entry);
            kind[0] = AlphaBlended;
            blend[0] = drawn.R;
            blend[1] = drawn.G;
            blend[2] = drawn.B;
            blend[3] = drawn.Coverage;
        }
    }

    _AlphaColorsChanged = false;
}

std::expected<void, std::string> MCVulkanRenderer::UploadTables()
{
    const auto rows = static_cast<uint32_t>(_Tables.size() / 256);
    bool all = _ColorsChanged;

    // Grown textures start empty: every row goes up again.
    if (_TableTexture.Handle == nullptr || _TableTexture.Height < rows)
    {
        if (rows > MaxTableRows)
        {
            return std::unexpected(
                std::format("MCVulkanRenderer: {} colour tables in use (at most {})", rows, MaxTableRows));
        }

        const uint32_t height = std::bit_ceil(std::max(rows, 64u));

        for (auto made : {EnsureTexture(_TableTexture, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R8_UNORM,
                                        SDL_GPU_TEXTUREUSAGE_SAMPLER, 256, height),
                          EnsureTexture(_FitTexture, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT,
                                        SDL_GPU_TEXTUREUSAGE_SAMPLER, 1, height)})
        {
            if (!made)
            {
                return made;
            }
        }

        all = true;
    }

    std::vector<uint32_t> changed;

    if (all)
    {
        changed.resize(rows);
        std::iota(changed.begin(), changed.end(), 0u);
    }
    else
    {
        changed = std::move(_NewRows);
        std::ranges::sort(changed);
        changed.erase(std::ranges::unique(changed).begin(), changed.end());
    }

    _NewRows.clear();

    // Each run of consecutive rows in one upload a texture. A colour change refits the rows: their tables stay.
    for (size_t first = 0; first < changed.size();)
    {
        size_t end = first + 1;

        while (end < changed.size() && changed[end] == changed[end - 1] + 1)
        {
            ++end;
        }

        const uint32_t row = changed[first];
        const auto count = static_cast<uint32_t>(end - first);
        std::memcpy(QueueUpload(_TableTexture.Handle, 0, row, 256, count, 1).data(),
                    &_Tables[static_cast<size_t>(row) * 256], static_cast<size_t>(count) * 256);
        const std::span<float> fits = UploadAs<float>(QueueUpload(_FitTexture.Handle, 0, row, 1, count, 16));

        for (uint32_t i = 0; i < count; ++i)
        {
            FitTable(row + i, fits.subspan(static_cast<size_t>(i) * 4).first<4>());
        }

        first = end;
    }

    return {};
}

void MCVulkanRenderer::FitTable(uint32_t row, std::span<float, 4> fit) const
{
    // What table T does to the free colours (FitColorTable), drawn as C over the pixel with coverage 1 - k.
    const MCColorTable table =
        std::span<const uint8_t>(_Tables).subspan(static_cast<size_t>(row) * 256).first<MCPalette::FadeTableSize>();
    const MCTableFit fitted = FitColorTable(
        [this](int32_t index)
        {
            const SDL_Color& colour = _Colors[static_cast<size_t>(index)];
            return std::array<uint8_t, 3>{colour.r, colour.g, colour.b};
        },
        table);

    for (size_t c = 0; c < fitted.Offset.size(); ++c)
    {
        fit[c] = static_cast<float>(fitted.Offset[c]);
    }

    fit[3] = static_cast<float>(1.0 - fitted.Slope);
}

auto MCVulkanRenderer::AtlasFor(int32_t width, int32_t height, const std::function<void(std::span<uint8_t>)>& decode)
    -> std::optional<AtlasPlace>
{
    if (width <= 0 || height <= 0 || width > PageSize || height > PageSize)
    {
        return std::nullopt;
    }

    if (!_Pages.empty() && _Pages.back().ShelfX + width > PageSize)
    {
        // A new shelf.
        Page& last = _Pages.back();
        last.ShelfY += last.ShelfHeight;
        last.ShelfX = 0;
        last.ShelfHeight = 0;
    }

    if (_Pages.empty() || _Pages.back().ShelfY + height > PageSize)
    {
        _Pages.push_back(Page{});

        if (!EnsureTexture(_Pages.back().Texture, MCHolder::GpuShapes, SDL_GPU_TEXTUREFORMAT_R8G8_UNORM,
                           SDL_GPU_TEXTUREUSAGE_SAMPLER, PageSize, PageSize))
        {
            _Pages.pop_back();
            return std::nullopt;
        }
    }

    Page& page = _Pages.back();
    const AtlasPlace place{static_cast<uint32_t>(_Pages.size() - 1), page.ShelfX, page.ShelfY};
    page.ShelfX += width;
    page.ShelfHeight = std::max(page.ShelfHeight, height);
    decode(QueueUpload(page.Texture.Handle, static_cast<uint32_t>(place.X), static_cast<uint32_t>(place.Y),
                       static_cast<uint32_t>(width), static_cast<uint32_t>(height), 2));
    ++_FrameUploads.AtlasImages;
    _FrameUploads.AtlasBytes += static_cast<int64_t>(width) * height * 2;
    return place;
}

auto MCVulkanRenderer::ImageOf(std::span<const uint8_t> data, uint64_t seed, std::string_view what,
                               const std::function<Extent()>& measure) -> MCOptionalRef<DataImage>
{
    BeginRecording();
    const bool mirror = MCRenderer::GpuDrawing() == MCGpuDrawing::Mirror;
    const MCAddressKey key = MCAddressKey::OfData(data);

    if (const auto found = _DataImages.find({key, seed}); found != _DataImages.end())
    {
        DataImage& image = found->second;

        // Mirror mode checks that nobody changed the bytes without saying so.
        if (mirror && std::memcmp(image.Bytes.data(), data.data(), image.Bytes.size()) != 0)
        {
            Fatal(0, std::format("MCVulkanRenderer: {} changed without MCRenderer::DataChanged", what).c_str());
        }

        return image;
    }

    const std::optional<MCDataBlock> block = MCRenderer::DataBlockOf(key);

    if (!block.has_value())
    {
        MCRenderer::NoteUnregistered(what);
        return std::nullopt;
    }

    const Extent extent = measure();

    if (extent.Size > block->BytesFrom(key))
    {
        MCRenderer::NoteUnregistered(std::format("{} reaching past its registered block", what));
        return std::nullopt;
    }

    DataImage image;
    image.Measured = extent;

    if (mirror)
    {
        image.Bytes.assign(data.begin(), data.begin() + static_cast<ptrdiff_t>(extent.Size));
    }

    return _DataImages.emplace(std::pair{key, seed}, std::move(image)).first->second;
}

auto MCVulkanRenderer::AtlasForData(std::span<const uint8_t> data, uint64_t seed, std::string_view what,
                                    const std::function<Extent()>& measure,
                                    const std::function<void(std::span<uint8_t>, const Extent&)>& decode)
    -> MCOptionalRef<DataImage>
{
    const MCOptionalRef<DataImage> found = ImageOf(data, seed, what, measure);

    if (!found.has_value())
    {
        return found;
    }

    DataImage& image = found->get();

    if (image.Place || image.Measured.Width <= 0 || image.Measured.Height <= 0)
    {
        return found;
    }

    const Extent& extent = image.Measured;
    image.Place = AtlasFor(extent.Width, extent.Height,
                           [&](std::span<uint8_t> out)
                           {
                               decode(out, extent);
                               image.Colors = DrawnColors(out);
                           });
    return found;
}

auto MCVulkanRenderer::RowsGone(std::span<const uint8_t> table, int32_t shapeNum) -> bool
{
    if (!MCHdArt::Stripped(table))
    {
        return false;
    }

    if (_StrippedRowsAsked++ == 0)
    {
        SDL_Log("MCVulkanRenderer: frame %d of a stripped shape table drawn without its HD frame, as nothing",
                static_cast<int>(shapeNum));
    }

    return true;
}

auto MCVulkanRenderer::AtlasShapeIndices(std::span<const uint8_t> table, int32_t shapeNum,
                                         std::span<const uint8_t> data, uint64_t seed, int32_t rows)
    -> std::optional<ShapeIndices>
{
    const MCOptionalRef<DataImage> found = AtlasForData(
        data, seed, "a shape",
        [&]
        {
            Extent extent;

            // Port-only: a stripped table's frame without its HD frame has nothing to draw it from.
            if (RowsGone(table, shapeNum))
            {
                return extent;
            }

            extent.Height = rows;
            extent.Size = MCShapeRows::Extent(data, rows, extent.Width);
            return extent;
        },
        [&](std::span<uint8_t> out, const Extent& extent) { MCShapeRows::Decode(data, rows, extent.Width, out); });

    if (!found.has_value() || found->get().Measured.Width == 0)
    {
        return std::nullopt;
    }

    const DataImage& image = found->get();

    if (!image.Place)
    {
        NotSupported("Shape larger than an atlas page");
        return std::nullopt;
    }

    return ShapeIndices{SourceKind::Atlas, image.Place->Page,    image.Place->X,
                        image.Place->Y,    image.Measured.Width, image.Colors};
}

auto MCVulkanRenderer::HdShapeIndices(const MCHdArt::Frame& frame) -> std::optional<ShapeIndices>
{
    const std::optional<uint32_t> picture = HdPictureOf(frame);
    const auto found = _HdPictures.find(frame.Id);

    if (!picture.has_value() || found == _HdPictures.end() || frame.OriginalWidth() <= 0)
    {
        return std::nullopt;
    }

    ++_HdIndexPicturesDrawn;
    return ShapeIndices{SourceKind::Picture, *picture, 0, 0, frame.OriginalWidth(), found->second.DrawnColors};
}

void MCVulkanRenderer::OnDataChanged(MCAddressKey first, size_t size)
{
    _DataImages.erase(_DataImages.lower_bound({first, 0}), _DataImages.lower_bound({first + size, 0}));
    _ShapeHashes.erase(_ShapeHashes.lower_bound(first), _ShapeHashes.lower_bound(first + size));
    _FontLayers.erase(_FontLayers.lower_bound(first), _FontLayers.lower_bound(first + size));

    // Tables reaching into the bytes: their rows stay as they are for the draws recorded, and are reused from the
    // next frame on.
    const auto last = _TableSlots.lower_bound(first + size);

    for (auto it = _TableSlots.lower_bound(MCFirstTableReaching(first)); it != last;)
    {
        _ReleasedRows.push_back(it->second.Row);
        it = _TableSlots.erase(it);
    }
}

std::optional<uint32_t> MCVulkanRenderer::PictureFor(const MCWindow& window)
{
    BeginRecording();

    if (window.Pixels == nullptr)
    {
        return std::nullopt;
    }

    const std::shared_ptr<MCTexture> texture = window.Texture.lock();

    if (texture == nullptr)
    {
        MCRenderer::NoteUnregistered(std::format("a {}x{} window drawn from", window.XMax + 1, window.YMax + 1));
        return std::nullopt;
    }

    // A window over other pixels than its texture's (a window re-pointed without telling it) is its owner's bug.
    if (texture->Pixels.data() != window.Pixels.get() || texture->Width != window.XMax + 1 ||
        texture->Height != window.YMax + 1)
    {
        MCRenderer::NoteUnregistered("a window whose texture is over other pixels");
        return std::nullopt;
    }

    return PictureOf(*texture);
}

std::optional<uint32_t> MCVulkanRenderer::PictureOf(MCTexture& texture)
{
    BeginRecording();

    if (texture.Pixels.data() == nullptr || texture.Width <= 0 || texture.Height <= 0)
    {
        return std::nullopt;
    }

    TextureState& state = StateOf(texture);
    const auto width = static_cast<uint32_t>(texture.Width);
    const auto height = static_cast<uint32_t>(texture.Height);
    const size_t size = static_cast<size_t>(width) * height;
    const bool mirror = MCRenderer::GpuDrawing() == MCGpuDrawing::Mirror;

    if (texture.Dirty && state.Frame == _Frame && state.Copy.Handle != nullptr)
    {
        // A draw of this frame read the copy before the pixels changed, and the frame's uploads all run before its
        // draws: the new pixels go into a picture of their own for the rest of the frame, the copy next frame.
        Texture picture;

        if (!EnsureTexture(picture, MCHolder::GpuPictures, SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                           width, height))
        {
            return std::nullopt;
        }

        std::memcpy(QueueUpload(picture.Handle, 0, 0, width, height, 1).data(), texture.Pixels.data(), size);
        MCGpuCounted::Retire(picture.Handle);
        _Run->Retired.push_back(picture);
        ++_FrameUploads.Pictures;
        _FrameUploads.PictureBytes += static_cast<int64_t>(size);
        texture.Dirty = false;
        state.Behind = true;
        state.HdLooked = false;
        state.Index = static_cast<uint32_t>(_Run->Pictures.size());
        _Run->Pictures.push_back(FramePicture{picture.Handle, nullptr, {}});
        return state.Index;
    }

    if (texture.Dirty || state.Behind || state.Copy.Handle == nullptr)
    {
        if (auto uploaded = UploadWhole(texture, state); !uploaded)
        {
            NotSupported(uploaded.error().c_str());
            return std::nullopt;
        }
    }
    else if (mirror && state.Frame != _Frame &&
             (state.Uploaded.size() != size || std::memcmp(state.Uploaded.data(), texture.Pixels.data(), size) != 0))
    {
        // Mirror mode checks that nobody changed a texture's pixels without saying so.
        Fatal(0, std::format("MCVulkanRenderer: a {}x{} texture's pixels changed without MCRenderer::UnlockTexture",
                             width, height)
                     .c_str());
    }

    if (state.Frame != _Frame)
    {
        state.Frame = _Frame;
        state.Index = static_cast<uint32_t>(_Run->Pictures.size());
        _Run->Pictures.push_back(FramePicture{state.Copy.Handle, nullptr, {}});
    }

    return state.Index;
}

MCVulkanRenderer::TextureState& MCVulkanRenderer::StateOf(MCTexture& texture)
{
    if (texture.Hardware == nullptr)
    {
        texture.Hardware = std::make_unique<TextureState>();
    }

    return static_cast<TextureState&>(*texture.Hardware);
}

std::expected<void, std::string> MCVulkanRenderer::UploadWhole(MCTexture& texture, TextureState& state)
{
    if (!texture.Dirty && !state.Behind && state.Copy.Handle != nullptr)
    {
        return {};
    }

    const auto width = static_cast<uint32_t>(texture.Width);
    const auto height = static_cast<uint32_t>(texture.Height);
    const size_t size = static_cast<size_t>(width) * height;

    if (auto made = EnsureTexture(state.Copy, MCHolder::GpuPictures, SDL_GPU_TEXTUREFORMAT_R8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
        !made)
    {
        return made;
    }

    std::memcpy(QueueUpload(state.Copy.Handle, 0, 0, width, height, 1).data(), texture.Pixels.data(), size);
    ++_FrameUploads.Pictures;
    _FrameUploads.PictureBytes += static_cast<int64_t>(size);
    texture.Dirty = false;
    state.Behind = false;
    state.HdLooked = false;

    if (MCRenderer::GpuDrawing() == MCGpuDrawing::Mirror)
    {
        state.Uploaded.assign(texture.Pixels.data(), texture.Pixels.data() + size);
    }

    return {};
}

std::expected<void, std::string> MCVulkanRenderer::KeepFramePicture(MCTexture& texture, TextureState& state)
{
    if (state.Frame != _Frame)
    {
        return {};
    }

    Texture kept;
    const auto width = static_cast<uint32_t>(texture.Width);
    const auto height = static_cast<uint32_t>(texture.Height);

    if (auto made = EnsureTexture(kept, MCHolder::GpuPictures, SDL_GPU_TEXTUREFORMAT_R8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
        !made)
    {
        return made;
    }

    _Run->Uploads.push_back(
        Upload{kept.Handle, 0, 0, width, height, 1, 0, nullptr, _Run->Pictures[state.Index].Texture});
    _Run->Pictures[state.Index].Texture = kept.Handle;
    MCGpuCounted::Retire(kept.Handle);
    _Run->Retired.push_back(kept);
    state.Frame = ~0ull;
    return {};
}

std::span<uint8_t> MCVulkanRenderer::OnLockStream(MCTexture& texture)
{
    BeginRecording();
    TextureState& state = StateOf(texture);
    const auto size = static_cast<size_t>(texture.Width) * static_cast<size_t>(texture.Height);

    // Port-only: memory of the texture's own, copied into the frame's staging as it's unlocked (a frame running on
    // another thread meanwhile reads only its own staging).
    if (state.Stream.size() != size)
    {
        state.Stream.assign(size, 0);
    }

    return state.Stream;
}

void MCVulkanRenderer::OnUnlockStream(MCTexture& texture, std::span<const uint8_t> written)
{
    BeginRecording();
    TextureState& state = StateOf(texture);
    const MCRect& rect = texture.Locked;
    const auto width = static_cast<uint32_t>(rect.X1 - rect.X0 + 1);
    const auto height = static_cast<uint32_t>(rect.Y1 - rect.Y0 + 1);
    const auto pitch = static_cast<size_t>(texture.Width);
    // The locked rows: in the stream's memory, or (mirror mode) in the texture's own pixels, from its top left pixel.
    const std::span<const uint8_t> rows = !written.empty() ? written : std::span<const uint8_t>(state.Stream);

    if (rows.size() < (height - 1) * pitch + width)
    {
        Fatal(0, std::format("MCVulkanRenderer: a movie frame's {}x{} rows aren't all there", width, height).c_str());
    }

    // Earlier draws of the frame keep the old frame; the rest of the texture (all but the rectangle) is what its
    // pixels hold.
    auto kept = KeepFramePicture(texture, state);

    if (kept)
    {
        kept = UploadWhole(texture, state);
    }

    if (!kept)
    {
        Fatal(0, std::format("MCVulkanRenderer: a movie frame can't be uploaded: {}", kept.error()).c_str());
    }

    // A second frame before the first went up goes up after it, so it's what the later draws read.
    const std::span<uint8_t> staged = QueueUpload(state.Copy.Handle, static_cast<uint32_t>(rect.X0),
                                                  static_cast<uint32_t>(rect.Y0), width, height, 1);

    for (uint32_t row = 0; row < height; ++row)
    {
        std::ranges::copy(rows.subspan(row * pitch, width), staged.begin() + static_cast<ptrdiff_t>(row * width));
    }

    ++_FrameUploads.MovieFrames;
    _FrameUploads.MovieBytes += static_cast<int64_t>(width) * height;

    if (!written.empty() && state.Uploaded.size() == pitch * static_cast<size_t>(texture.Height))
    {
        for (uint32_t row = 0; row < height; ++row)
        {
            const size_t at = (rect.Y0 + row) * pitch + rect.X0;
            std::ranges::copy(written.subspan(row * pitch, width), state.Uploaded.begin() + static_cast<ptrdiff_t>(at));
        }
    }
}

uint32_t MCVulkanRenderer::UsePicture(Picture& picture)
{
    picture.LastFrame = _Frame;

    // Port-only: a picture drawn again keeps its place while that place still holds it (the frame's: the same textures,
    // and the same place in them, which pictures in a shared page each have their own of).
    if (picture.FrameIndex < _Run->Pictures.size())
    {
        const FramePicture& held = _Run->Pictures[picture.FrameIndex];

        if (held.Texture == picture.Texture.Handle && held.HdColors == picture.HdColors.Handle &&
            held.Place == picture.Place)
        {
            return picture.FrameIndex;
        }
    }

    const auto index = static_cast<uint32_t>(_Run->Pictures.size());
    picture.FrameIndex = index;
    _Run->Pictures.push_back(
        FramePicture{picture.Texture.Handle, picture.HdColors.Handle, picture.Place, picture.HdMarks});
    return index;
}

void MCVulkanRenderer::DestroyPlaces::operator()(smol_atlas_t* places) const
{
    sma_atlas_destroy(places);
}

std::vector<MCVulkanRenderer::SharedPage>& MCVulkanRenderer::PagesOf(PageKind kind)
{
    return kind == PageKind::Sharp ? _SharpPages : _HdPages;
}

bool MCVulkanRenderer::PlaceShared(PageKind kind, const SharedLayout& layout, Picture& picture, uint32_t width,
                                   uint32_t height, uint32_t hdWidth, uint32_t hdHeight)
{
    const bool hd = layout.HdFormat != SDL_GPU_TEXTUREFORMAT_INVALID;

    // A picture over half a page keeps its own textures: a shelf as tall would leave its page to few others.
    if (width == 0 || height == 0 || width > layout.Side / 2 || height > layout.Side / 2 ||
        (hd && (hdWidth == 0 || hdHeight == 0 || hdWidth > layout.HdSide / 2 || hdHeight > layout.HdSide / 2)))
    {
        return false;
    }

    const auto blocks = [&](uint32_t pixels)
    { return static_cast<int>((pixels + layout.HdBlock - 1) / layout.HdBlock); };
    std::vector<SharedPage>& pages = PagesOf(kind);

    // In page `at` when it has room for both: the picture then reads the page's textures.
    const auto placeIn = [&](uint32_t at)
    {
        SharedPage& page = pages[at];
        smol_atlas_item_t* const item =
            sma_item_add(page.Places.get(), static_cast<int>(width), static_cast<int>(height));

        if (item == nullptr)
        {
            return false;
        }

        smol_atlas_item_t* hdItem = nullptr;

        if (hd)
        {
            hdItem = sma_item_add(page.HdPlaces.get(), blocks(hdWidth), blocks(hdHeight));

            if (hdItem == nullptr)
            {
                sma_item_remove(page.Places.get(), item);
                return false;
            }
        }

        ++page.Pictures;
        picture.Shares = kind;
        picture.Page = at;
        picture.Item = item;
        picture.HdItem = hdItem;
        picture.Place =
            PicturePlace{static_cast<uint16_t>(sma_item_x(item)),
                         static_cast<uint16_t>(sma_item_y(item)),
                         static_cast<uint16_t>(hd ? sma_item_x(hdItem) * static_cast<int>(layout.HdBlock) : 0),
                         static_cast<uint16_t>(hd ? sma_item_y(hdItem) * static_cast<int>(layout.HdBlock) : 0),
                         static_cast<uint16_t>(width),
                         static_cast<uint16_t>(height)};
        picture.Texture = page.Texture;
        picture.HdColors = hd ? page.HdColors : Texture{};
        return true;
    };

    // Port-only (SPEC-memory.md's pages): the page of the layout placed in last.
    auto open = std::ranges::find_if(_OpenPages,
                                     [&](const OpenPage& page) { return page.Kind == kind && page.Layout == layout; });

    if (open == _OpenPages.end())
    {
        open = _OpenPages.insert(_OpenPages.end(), OpenPage{kind, layout, 0});
    }

    // Only a page of the picture's own layout: its formats and its places' unit are the page's; not one that refused a
    // picture no bigger. A refusal is kept as the page's smallest.
    const PlaceSize size{width, height, hd ? static_cast<uint32_t>(blocks(hdWidth)) : 0,
                         hd ? static_cast<uint32_t>(blocks(hdHeight)) : 0};
    const auto tryIn = [&](uint32_t at)
    {
        SharedPage& page = pages[at];

        if (page.Places == nullptr || page.Layout != layout ||
            (page.Refused.has_value() && size.AtLeast(*page.Refused)))
        {
            return false;
        }

        if (placeIn(at))
        {
            open->Page = at;
            return true;
        }

        if (!page.Refused.has_value() || page.Refused->AtLeast(size))
        {
            page.Refused = size;
        }

        return false;
    };

    // The open page first, then the others.
    if (open->Page < pages.size() && tryIn(open->Page))
    {
        return true;
    }

    for (uint32_t at = 0; at < pages.size(); ++at)
    {
        if (at != open->Page && tryIn(at))
        {
            return true;
        }
    }

    // A new page (the one made ahead, when there is one: KeepSparePages), in an emptied one's slot when there is one.
    std::optional<SharedPage> made;

    if (const auto spare =
            std::ranges::find_if(_SparePages, [&](const SharedPage& one) { return one.Layout == layout; });
        kind == PageKind::Hd && spare != _SparePages.end())
    {
        made = std::move(*spare);
        _SparePages.erase(spare);
    }
    else
    {
        made = MakePage(layout);
    }

    if (!made.has_value())
    {
        return false;
    }

    SharedPage& page = *made;
    const auto empty = std::ranges::find_if(pages, [](const SharedPage& one) { return one.Places == nullptr; });
    const auto at = static_cast<uint32_t>(std::distance(pages.begin(), empty));

    if (empty == pages.end())
    {
        pages.push_back(std::move(page));
    }
    else
    {
        *empty = std::move(page);
    }

    open->Page = at;
    return placeIn(at);
}

auto MCVulkanRenderer::MakePage(const SharedLayout& layout) -> std::optional<SharedPage>
{
    const bool hd = layout.HdFormat != SDL_GPU_TEXTUREFORMAT_INVALID;
    SharedPage page;
    page.Layout = layout;
    // Port-only (KindHdSmooth): an HD page's indices are drawn into too, its frames' coverage marked (MarkHdCoverage).
    auto made = EnsureTexture(page.Texture, (hd ? MCHolder::GpuHdPictures : MCHolder::GpuPictures), layout.Format,
                              hd ? HdIndexUsage : SDL_GPU_TEXTUREUSAGE_SAMPLER, layout.Side, layout.Side);

    if (made && hd)
    {
        made = EnsureTexture(page.HdColors, MCHolder::GpuHdPictures, layout.HdFormat, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                             layout.HdSide, layout.HdSide);
    }

    if (!made)
    {
        SDL_Log("MCVulkanRenderer: a shared page %ux%u: %s", layout.Side, layout.Side, made.error().c_str());
        return std::nullopt;
    }

    page.Places.reset(sma_atlas_create(static_cast<int>(layout.Side), static_cast<int>(layout.Side)));
    const auto hdBlocks = static_cast<int>(layout.HdSide / layout.HdBlock);
    page.HdPlaces.reset(hd ? sma_atlas_create(hdBlocks, hdBlocks) : nullptr);
    return page;
}

void MCVulkanRenderer::KeepSparePages()
{
    for (const OpenPage& open : _OpenPages)
    {
        if (open.Kind != PageKind::Hd)
        {
            continue;
        }

        const auto ofLayout = [&](const SharedPage& page) { return page.Layout == open.Layout; };
        const bool inUse = std::ranges::any_of(_HdPages, [&](const SharedPage& page)
                                               { return page.Places != nullptr && ofLayout(page); });
        const auto spare = std::ranges::find_if(_SparePages, ofLayout);

        if (!inUse && spare != _SparePages.end())
        {
            Release(spare->Texture);
            Release(spare->HdColors);
            _SparePages.erase(spare);
        }
        else if (inUse && spare == _SparePages.end() && _Frame >= _SpareRetryFrame)
        {
            if (std::optional<SharedPage> made = MakePage(open.Layout); made.has_value())
            {
                _SparePages.push_back(std::move(*made));
            }
            else
            {
                _SpareRetryFrame = _Frame + SpareRetryFrames;
            }
        }
    }
}

void MCVulkanRenderer::FreeShared(Picture& picture)
{
    if (picture.Shares == PageKind::None)
    {
        return;
    }

    // The frame being recorded may have drawn it, and its uploads run before its draws: its place is kept from the
    // pictures made until the frame has run.
    _RetiredPlaces.push_back(RetiredPlace{picture.Shares, picture.Page, picture.Item, picture.HdItem});
    picture.Shares = PageKind::None;
    picture.Item = nullptr;
    picture.HdItem = nullptr;
}

void MCVulkanRenderer::FreeRetiredPlaces()
{
    for (const RetiredPlace& retired : _RetiredPlaces)
    {
        SharedPage& page = PagesOf(retired.Kind)[retired.Page];
        sma_item_remove(page.Places.get(), retired.Item);
        // Port-only (SPEC-memory.md's pages): room again, for any picture.
        page.Refused.reset();

        if (retired.HdItem != nullptr)
        {
            sma_item_remove(page.HdPlaces.get(), retired.HdItem);
        }

        // An emptied page goes (its textures once the frames that read them have run, counted as retired till then:
        // SPEC-memory.md's pages).
        if (--page.Pictures == 0)
        {
            MCGpuCounted::Retire(page.Texture.Handle);
            MCGpuCounted::Retire(page.HdColors.Handle);
            Release(page.Texture);
            Release(page.HdColors);
            page = SharedPage{};
        }
    }

    _RetiredPlaces.clear();
}

bool MCVulkanRenderer::SameBindings(const FrameRun& run, SourceKind source, uint32_t a, uint32_t b)
{
    if (a == b)
    {
        return true;
    }

    // Port-only: pictures in one shared page are read from its textures.
    return source == SourceKind::Picture && run.Pictures[a].Texture == run.Pictures[b].Texture &&
           run.Pictures[a].HdColors == run.Pictures[b].HdColors;
}

bool MCVulkanRenderer::SameDrawCall(const FrameRun& run, const Record& record, const Record& other)
{
    return !record.Resize && !other.Resize && record.TerrainDraw < 0 && other.TerrainDraw < 0 &&
           record.SurfaceIndex == other.SurfaceIndex && record.Source == other.Source &&
           SameBindings(run, record.Source, other.SourceIndex, record.SourceIndex) && record.Blend == other.Blend &&
           record.IndexOnly == other.IndexOnly && record.Shadow == other.Shadow && record.Marks == other.Marks &&
           record.Fold == other.Fold && record.Variant == other.Variant && record.Overlay == other.Overlay &&
           record.Tree == other.Tree;
}

std::optional<uint32_t> MCVulkanRenderer::PictureForKey(uint64_t key, uint32_t width, uint32_t height,
                                                        const std::function<void(std::span<uint8_t>)>& fill)
{
    BeginRecording();
    const size_t size = static_cast<size_t>(width) * height;
    auto found = _Pictures.find(key);

    if (found == _Pictures.end())
    {
        Picture picture;

        if (!EnsureTexture(picture.Texture, MCHolder::GpuPictures, SDL_GPU_TEXTUREFORMAT_R8_UNORM,
                           SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height))
        {
            return std::nullopt;
        }

        fill(QueueUpload(picture.Texture.Handle, 0, 0, width, height, 1));
        found = _Pictures.emplace(key, picture).first;
        _PictureBytes += size;
        ++_FrameUploads.Pictures;
        _FrameUploads.PictureBytes += static_cast<int64_t>(size);
    }

    return UsePicture(found->second);
}

auto MCVulkanRenderer::SourceFor(uint16_t target, const MCWindow& window) -> std::optional<SourceRef>
{
    if (const std::shared_ptr<MCWindow> surface = MCRenderer::FrameSurfaceOf(window); surface != nullptr)
    {
        // A surface: read from the target's copy when it is the target (the pixels as they were before the draw).
        const uint16_t index = SurfaceFor(*surface);
        return SourceRef{index == target ? SourceKind::TargetCopy : SourceKind::Surface, index};
    }

    const std::optional<uint32_t> picture = PictureFor(window);

    if (!picture)
    {
        return std::nullopt;
    }

    return SourceRef{SourceKind::Picture, *picture};
}

// Commands ---------------------------------------------------------------------------------------------------------

MCVulkanRenderer::AuditScope::AuditScope(MCVulkanRenderer& renderer, std::string_view command, const MCWindow& target,
                                         std::span<const uint8_t> data, int32_t frame,
                                         MCOptionalRef<const MCWindow> from)
    : _Renderer(renderer)
{
    if (renderer.Audit && !renderer._Audited.has_value())
    {
        _Outermost = true;
        renderer._Audited = AuditedDraw{command, target, false, data, frame, from, 0, false, false};
    }
}

MCVulkanRenderer::AuditScope::~AuditScope()
{
    if (_Outermost && _Renderer._Audited.has_value())
    {
        const AuditedDraw audited = *_Renderer._Audited;
        _Renderer._Audited.reset();
        _Renderer.Audit(audited);
    }
}

void MCVulkanRenderer::Clear(MCWindow& target, const MCRect& rect, uint8_t color)
{
    const AuditScope audit(*this, "Clear", target);
    const uint16_t surface = SurfaceFor(target);
    const Quad at = {rect.X0, rect.Y0, rect.X1, rect.Y1};
    Add(surface, SourceKind::None, 0, at, std::nullopt, KindFill, color, 0, 0);
}

void MCVulkanRenderer::Hash(MCWindow& target, const MCRect& rect, uint8_t color)
{
    const AuditScope audit(*this, "Hash", target);
    const uint16_t surface = SurfaceFor(target);
    const Quad at = {rect.X0, rect.Y0, rect.X1, rect.Y1};

    // The pattern counts from the rectangle's left column and bottom row, kept apart from the clipped rectangle.
    if (Add(surface, SourceKind::None, 0, at, std::nullopt, KindHash, color, 0, 0))
    {
        _Run->Draws.back()[12] = rect.X0;
        _Run->Draws.back()[13] = rect.Y1;
    }
}

void MCVulkanRenderer::Translate(MCWindow& target, const MCRect& rect, MCColorTable table)
{
    const AuditScope audit(*this, "Translate", target);
    const uint16_t surface = SurfaceFor(target);
    const Quad at = {rect.X0, rect.Y0, rect.X1, rect.Y1};
    Add(surface, SourceKind::None, 0, at, std::nullopt, KindFill | TableAfter, 0, 0, TableRow(table));
}

void MCVulkanRenderer::Copy(MCWindow& target, const MCCopyCommand& command)
{
    const AuditScope audit(*this, "Copy", target, {}, -1, command.Source.get());
    const uint16_t surface = SurfaceFor(target);
    const MCRect& rect = command.SourceRect;
    const Quad at = {command.X, command.Y, command.X + rect.X1 - rect.X0, command.Y + rect.Y1 - rect.Y0};
    const Quad from = {rect.X0, rect.Y0, 1, 1};
    const uint32_t op = KindTexture | OpaqueSource | (command.ColorKey ? ColorKey : 0);
    const uint32_t color = static_cast<uint32_t>(command.Key) << 8;

    // A copy within a surface reads the target's copy: the pixels as they were, as the software renderer's ordered
    // copy reads them.
    const std::optional<SourceRef> source = SourceFor(surface, command.Source.get());

    if (!source)
    {
        NotSupported("Copy from a window without pixels");
        return;
    }

    // Port-only: on a sharp screen, a copy filling an HD picture's keyed hole edge to edge keeps the hole's edges hard.
    if (SharpScreenSurface(surface))
    {
        FillHoles(surface, at);
    }

    const std::optional<uint8_t> key = command.ColorKey ? std::optional(command.Key) : std::nullopt;

    // Port-only: on a sharp screen, a frame shown over the source's pixels (a movie's HD frame) is drawn over the part
    // of the copy it covers, blended after the pixels themselves, which keep their indices.
    if (const std::optional<ShownHdPart> shown = ShownHdPartOf(surface, command))
    {
        Add(surface, source->Kind, source->Index, at, from, op, color, 0, 0);
        AddHd(surface, *shown->Frame, shown->At, shown->From, std::nullopt, key, HdColours::AsMade, HdEdges::Picture);
        return;
    }

    // Port-only: on a sharp screen, a picture the HD art pack has is shown from the pack; the copy keeps the indices. A
    // keyed one is kept for the copies that may fill its holes (FillHoles).
    if (const std::shared_ptr<const MCHdArt::Frame> hd = HdPictureFor(surface, command.Source.get()); hd != nullptr)
    {
        const size_t drawn = _Run->Draws.size();

        if (AddHd(surface, *hd, at, from, std::nullopt, key, HdColours::AsMade, HdEdges::Picture))
        {
            if (key.has_value() && _Run->Draws.size() > drawn)
            {
                _KeyedPictures.push_back(KeyedPicture{surface, drawn, hd, at, from, *key, 0});
            }

            Add(surface, source->Kind, source->Index, at, from, op | IndexOnly, color, 0, 0);
            return;
        }
    }

    Add(surface, source->Kind, source->Index, at, from, op, color, 0, 0);
}

void MCVulkanRenderer::FillHoles(uint16_t surface, const Quad& at)
{
    for (KeyedPicture& keyed : _KeyedPictures | std::views::reverse)
    {
        if (keyed.Surface != surface || keyed.Holes >= FilledHolesMost || at[0] < keyed.At[0] || at[1] < keyed.At[1] ||
            at[2] > keyed.At[2] || at[3] > keyed.At[3])
        {
            continue;
        }

        // The copy's place in the picture's pixels (inclusive), every one of them the key.
        const Quad hole = {keyed.From[0] + at[0] - keyed.At[0], keyed.From[1] + at[1] - keyed.At[1],
                           keyed.From[0] + at[2] - keyed.At[0], keyed.From[1] + at[3] - keyed.At[1]};

        if (!KeyedThroughout(*keyed.Frame, hole, keyed.Key))
        {
            continue;
        }

        // The hole's first pixel and the one past its last, as the draw carries them (a hole it carries already, the same
        // copy made again, takes no more room).
        const auto first =
            static_cast<int32_t>(static_cast<uint32_t>(hole[0]) | static_cast<uint32_t>(hole[1]) << HalfShift);
        const auto past =
            static_cast<int32_t>(static_cast<uint32_t>(hole[2] + 1) | static_cast<uint32_t>(hole[3] + 1) << HalfShift);
        DrawFields& draw = _Run->Draws[keyed.Draw];
        bool carried = false;

        for (int32_t held = 0; held < keyed.Holes; ++held)
        {
            const size_t slot = FilledHolesSlot + static_cast<size_t>(held) * 2;
            carried = carried || (draw[slot] == first && draw[slot + 1] == past);
        }

        if (!carried)
        {
            const size_t slot = FilledHolesSlot + static_cast<size_t>(keyed.Holes) * 2;
            draw[slot] = first;
            draw[slot + 1] = past;
            ++keyed.Holes;
        }
    }
}

bool MCVulkanRenderer::KeyedThroughout(const MCHdArt::Frame& frame, const Quad& rect, uint8_t key)
{
    const int32_t width = frame.OriginalWidth();
    const int32_t height = frame.OriginalHeight();

    if (rect[0] < 0 || rect[1] < 0 || rect[2] >= width || rect[3] >= height || rect[2] < rect[0] || rect[3] < rect[1])
    {
        return false;
    }

    // Port-only (SPEC-memory.md's indices): read on the CPU, so the menu pictures keep their indices.
    const std::span<const uint8_t> indices = MCHdArt::IndicesOf(frame);

    if (indices.size() != static_cast<size_t>(width) * height * MCHdArt::IndexBytes)
    {
        return false;
    }

    for (int32_t y = rect[1]; y <= rect[3]; ++y)
    {
        for (int32_t x = rect[0]; x <= rect[2]; ++x)
        {
            const size_t at = (static_cast<size_t>(y) * width + x) * MCHdArt::IndexBytes;

            // As the draw shader's HdTexel leaves the key out: a pixel with an index (shaders/draw.pshader's
            // HasIndexIn) of the key.
            if (!MCHdArt::HasIndexMark(indices[at + 1]) || indices[at] != key)
            {
                return false;
            }
        }
    }

    return true;
}

std::shared_ptr<const MCHdArt::Frame> MCVulkanRenderer::HdPictureFor(uint16_t target, const MCWindow& window)
{
    return SharpScreenSurface(target) ? HdPicture(window) : nullptr;
}

auto MCVulkanRenderer::ShownHdPartOf(uint16_t surface, const MCCopyCommand& command) -> std::optional<ShownHdPart>
{
    const std::shared_ptr<MCTexture> texture = command.Source.get().Texture.lock();

    if (!SharpScreenSurface(surface) || texture == nullptr || texture->Hardware == nullptr)
    {
        return std::nullopt;
    }

    const TextureState& state = StateOf(*texture);

    if (state.ShownHd == nullptr)
    {
        return std::nullopt;
    }

    // The copied rectangle within the frame's, in the source's pixels (rectangles inclusive).
    const MCRect& rect = command.SourceRect;
    const int32_t left = std::max(rect.X0, state.ShownHdX);
    const int32_t top = std::max(rect.Y0, state.ShownHdY);
    const int32_t right = std::min(rect.X1, state.ShownHdX + state.ShownHd->OriginalWidth() - 1);
    const int32_t bottom = std::min(rect.Y1, state.ShownHdY + state.ShownHd->OriginalHeight() - 1);

    if (left > right || top > bottom)
    {
        return std::nullopt;
    }

    return ShownHdPart{state.ShownHd,
                       {command.X + left - rect.X0, command.Y + top - rect.Y0, command.X + right - rect.X0,
                        command.Y + bottom - rect.Y0},
                       {left - state.ShownHdX, top - state.ShownHdY, 1, 1}};
}

std::shared_ptr<const MCHdArt::Frame> MCVulkanRenderer::HdPicture(const MCWindow& window)
{
    if (!MCHdArt::Active() || MCRenderer::FrameSurfaceOf(window) != nullptr)
    {
        return nullptr;
    }

    const std::shared_ptr<MCTexture> texture = window.Texture.lock();

    if (texture == nullptr || texture->Hardware == nullptr || texture->CpuStale)
    {
        return nullptr;
    }

    TextureState& state = StateOf(*texture);

    if (!state.HdLooked || state.HdPack != MCHdArt::PackVersion())
    {
        state.HdLooked = true;
        state.HdPack = MCHdArt::PackVersion();
        state.Hd = MCHdArt::FindPicture(texture->Pixels, texture->Width, texture->Height);
    }

    return state.Hd;
}

std::shared_ptr<const MCHdArt::Frame> MCVulkanRenderer::HdShape(std::span<const uint8_t> table, int32_t frame,
                                                                int32_t width, int32_t height, int32_t step)
{
    if (!MCHdArt::Active())
    {
        return nullptr;
    }

    const MCHdArt::Probe::Timer probeTimer(MCHdArt::Probe::Kind::HdShape);
    // A table the pack's frames are attached to (one look, no copy of its folder's name).
    std::optional<std::shared_ptr<const MCHdArt::Frame>> attached =
        MCHdArt::FindAttached(table, frame, width, height, step);
    MCHdArt::Probe::Shape(table.data(), frame, attached.has_value());

    if (attached.has_value())
    {
        return std::move(*attached);
    }

    // The table's bytes to the end of its block: the whole file or packet its loader read.
    const MCAddressKey key = MCAddressKey::OfData(table);
    const auto [found, fresh] = _ShapeHashes.try_emplace(key);

    if (fresh)
    {
        if (const std::optional<MCDataBlock> block = MCRenderer::DataBlockOf(key);
            block.has_value() && block->Kind == MCDataKind::Shapes)
        {
            found->second = MCHdArt::ShapeTableHash(std::span(table.data(), block->BytesFrom(key)));
        }
    }

    return found->second.has_value()
               ? MCHdArt::FindShape(*found->second, frame, width, height, step, VfxShapeCount(table))
               : nullptr;
}

auto MCVulkanRenderer::HdInBetween(std::span<const uint8_t> table, int32_t shapeNum) -> std::optional<HdInBetweenFrame>
{
    const std::optional<MCInBetween>& inBetween = MCRenderer::DrawingInBetween();
    const int32_t count = VfxShapeCount(table);

    if (!inBetween.has_value() || inBetween->Frame != shapeNum || shapeNum < 0 || shapeNum >= count ||
        inBetween->Next < 0 || inBetween->Next >= count)
    {
        return std::nullopt;
    }

    const auto shown = [this](HdInBetweenFrame found) -> std::optional<HdInBetweenFrame>
    {
        if (found.Frame == nullptr || !HdPictureOf(*found.Frame).has_value())
        {
            return std::nullopt;
        }

        return found;
    };

    // A mech's legs' turn middle: where it lies, the draw says.
    if (const std::optional<MCInBetweenBounds>& bounds = inBetween->Bounds; bounds.has_value())
    {
        return shown(HdInBetweenFrame{HdShape(table, shapeNum, bounds->Width, bounds->Height, inBetween->Step),
                                      bounds->FrameX, bounds->FrameY, bounds->Width, bounds->Height});
    }

    // An effect's in-between, or a plain frame's (a tree's, a building's), where the pack holds it; none for a state of
    // one frame that loops, whose next is itself.
    if (inBetween->Next == shapeNum)
    {
        return std::nullopt;
    }

    const size_t frameAt = MCShapeOffset(table, shapeNum);
    const size_t nextAt = MCShapeOffset(table, inBetween->Next);

    if (table.size() < frameAt + ShapeHeaderBytes || table.size() < nextAt + ShapeHeaderBytes)
    {
        return std::nullopt;
    }

    // The bounds of the frame and of the next, together.
    const std::span<const uint8_t> frame = table.subspan(frameAt);
    const std::span<const uint8_t> next = table.subspan(nextAt);
    const int32_t xMin = std::min(MCRead32(frame, ShapeXMinAt), MCRead32(next, ShapeXMinAt));
    const int32_t yMin = std::min(MCRead32(frame, ShapeYMinAt), MCRead32(next, ShapeYMinAt));
    const int32_t xMax = std::max(MCRead32(frame, ShapeXMaxAt), MCRead32(next, ShapeXMaxAt));
    const int32_t yMax = std::max(MCRead32(frame, ShapeYMaxAt), MCRead32(next, ShapeYMaxAt));

    if (xMax < xMin || yMax < yMin)
    {
        return std::nullopt;
    }

    return shown(HdInBetweenFrame{HdShape(table, shapeNum, xMax - xMin + 1, yMax - yMin + 1, inBetween->Step),
                                  MCRead32(frame, ShapeXMinAt) - xMin, MCRead32(frame, ShapeYMinAt) - yMin,
                                  xMax - xMin + 1, yMax - yMin + 1});
}

auto MCVulkanRenderer::BlitPlace(const MCAlphaBlitCommand& blit, int32_t width, int32_t height,
                                 std::string_view command) -> std::optional<std::pair<Quad, Quad>>
{
    // Where the blit's first pixel lies in the picture, and its steps: the bytes CopySprite reads, as coordinates
    // (each run stays within a row of the picture).
    const int32_t rows = blit.FullSize ? blit.Rows : static_cast<int32_t>(static_cast<uint32_t>(blit.Rows) >> 1);
    const int32_t columns =
        blit.FullSize ? blit.Columns : static_cast<int32_t>(static_cast<uint32_t>(blit.Columns) >> 1);
    const int32_t stepX = (blit.FullSize ? 1 : 2) * (blit.Mirror ? -1 : 1);
    const int32_t stepY = blit.FullSize ? 1 : 2;
    const intptr_t first = blit.Offset + (blit.Mirror ? static_cast<intptr_t>(stepY) * width - 1 : 0);
    const auto x0 = static_cast<int32_t>(first >= 0 ? first % width : width - 1 - (-first - 1) % width);
    const auto y0 = static_cast<int32_t>((first - x0) / width);
    const int32_t lastX = x0 + (columns - 1) * stepX;
    const int32_t lastY = y0 + (rows - 1) * stepY;

    if (rows <= 0 || columns <= 0)
    {
        return std::nullopt;
    }

    // CopySprite's clipping keeps every pixel read inside the picture (the mirrored half size reads the odd rows).
    if (std::min(x0, lastX) < 0 || std::max(x0, lastX) >= width || y0 < 0 || lastY >= height)
    {
        NotSupported(command);
        return std::nullopt;
    }

    const Quad at = {blit.Left, blit.Top, blit.Left + columns - 1, blit.Top + rows - 1};
    const Quad from = {x0, y0, stepX, stepY};
    return std::pair{at, from};
}

void MCVulkanRenderer::BlitPicture(MCWindow& target, const MCAlphaBlitCommand& blit, int32_t width, int32_t height,
                                   std::string_view command, const std::function<std::optional<uint32_t>()>& picture,
                                   bool smoothEdges, BlitPixels pixels, const std::optional<MCColorTable>& table)
{
    const std::optional<std::pair<Quad, Quad>> place = BlitPlace(blit, width, height, command);

    if (!place)
    {
        return;
    }

    const std::optional<uint32_t> index = picture();

    if (!index)
    {
        return;
    }

    const uint16_t surface = SurfaceFor(target);
    const uint32_t op = KindTexture | OpaqueSource | AlphaBlend | (smoothEdges ? SmoothEdges : 0u) |
                        (pixels == BlitPixels::Blended ? BlendedOnly : 0u) |
                        (pixels == BlitPixels::OpaqueIndices ? IndexOnly | OpaqueOnly : 0u) |
                        (table.has_value() ? TableBefore : 0u);
    const uint32_t before = table.has_value() ? TableRow(*table) : 0u;

    // A smooth-edged picture's place in the source is the whole picture.
    if (Add(surface, SourceKind::Picture, *index, place->first, place->second, op, 0, before, 0) && smoothEdges)
    {
        DrawFields& draw = _Run->Draws.back();
        draw[16] = 0;
        draw[17] = 0;
        draw[18] = width - 1;
        draw[19] = height - 1;
    }
}

void MCVulkanRenderer::AlphaBlit(MCWindow& target, const MCAlphaBlitCommand& command)
{
    const AuditScope audit(*this, "AlphaBlit", target, command.Sprite);

    if (!command.Texture.has_value())
    {
        MCRenderer::NoteUnregistered("a CopySprite bitmap");
        return;
    }

    MCTexture& texture = command.Texture.value().get();

    // The bitmap is the texture's pixels, the texture's width a row.
    if (command.Sprite.data() != texture.Pixels.data() || command.Pitch != texture.Width)
    {
        NotSupported("CopySprite from other pixels than its texture's");
        return;
    }

    BlitPicture(target, command, texture.Width, texture.Height, "CopySprite reading outside its bitmap",
                [&] { return PictureOf(texture); });
}

void MCVulkanRenderer::ShapeBlit(MCWindow& target, const MCShapeBlitCommand& command)
{
    const AuditScope audit(*this, "ShapeBlit", target, command.ShapeTable, command.ShapeNum);

    // Port-only: a unit's sun shadow, or a turned draw (a blown-off arm's) or its shadow, from the blit's place (a whole
    // frame at full size: mirrored, its first column drawn is its last), clipped as the blit was.
    if (MCRenderer::DrawingSunShadow() || MCRenderer::DrawingTurn().has_value())
    {
        const MCAlphaBlitCommand& blit = command.Blit;
        const std::optional<std::pair<Quad, Quad>> place =
            BlitPlace(blit, command.Width, command.Height, "a sun shadow's blit reading outside its shape");

        if (place.has_value() && blit.FullSize)
        {
            const auto& [at, from] = *place;
            const int32_t left = blit.Mirror ? at[0] + from[0] - command.Width + 1 : at[0] - from[0];
            const bool clipKnown = blit.Clip.X1 >= blit.Clip.X0 && blit.Clip.Y1 >= blit.Clip.Y0;
            const std::optional<Quad> clip =
                clipKnown ? std::optional(Quad{blit.Clip.X0, blit.Clip.Y0, blit.Clip.X1, blit.Clip.Y1}) : std::nullopt;

            if (MCRenderer::DrawingTurn().has_value())
            {
                AddTurned(target, command.ShapeTable, command.ShapeNum, left, at[1] - from[1], blit.Mirror,
                          command.Table, clip);
            }
            else
            {
                AddSunShadow(target, command.ShapeTable, command.ShapeNum, left, at[1] - from[1], blit.Mirror, clip);
            }
        }

        return;
    }

    const std::span<const uint8_t> data =
        command.ShapeTable.subspan(MCShapeOffset(command.ShapeTable, command.ShapeNum) + 0x18);
    const int32_t width = command.Width;
    const int32_t height = command.Height;
    constexpr std::string_view ReadsOutside = "ShapeBlit reading outside the shape's picture";

    // The picture of a shape's image (by its number) through the table (by its slot's number), filled by fill.
    const auto pictureOf = [&](DataImage& image,
                               const std::function<void(std::span<uint8_t>)>& fill) -> std::optional<uint32_t>
    {
        if (image.PictureId == 0)
        {
            image.PictureId = ++_LastPictureId;
        }

        uint64_t key = image.PictureId;

        if (command.Table.has_value())
        {
            const std::optional<TableSlot> slot = TableSlotOf(*command.Table);

            if (!slot.has_value())
            {
                return std::nullopt;
            }

            key = key << 32 | slot->Id;
        }

        return PictureForKey(key, static_cast<uint32_t>(width), static_cast<uint32_t>(height), fill);
    };

    // The shape as a picture of indices (FillShape), its colour or blended pixels' blit's source.
    const auto picture = [&]() -> std::optional<uint32_t>
    {
        const MCOptionalRef<DataImage> found =
            ImageOf(data, Seed(ImageKind::ShapeFill, width, height), "a transformed shape",
                    [&]
                    {
                        // Port-only: a stripped table's frame without its HD frame has nothing to draw it from.
                        if (RowsGone(command.ShapeTable, command.ShapeNum))
                        {
                            return Extent{};
                        }

                        Extent extent{0, width, height};
                        int32_t widest = 0;
                        extent.Size = MCShapeRows::Extent(data, height, widest);
                        return extent;
                    });

        if (!found.has_value() || found->get().Measured.Width == 0)
        {
            return std::nullopt;
        }

        return pictureOf(found->get(),
                         [&](std::span<uint8_t> out) { FillShape(data, height, width, command.Table, out); });
    };

    // The shape's opaque pixels' indices, as the original's transform writes them (its colours' blit, blended, leaves
    // the indices): the composite tells what stands on the ground by them (the water, the relief's light, the rain's
    // wet look).
    const auto indices = [&](const std::function<std::optional<uint32_t>()>& source,
                             const std::optional<MCColorTable>& through = std::nullopt)
    {
        BlitPicture(target, command.Blit, width, height, ReadsOutside, source, false, BlitPixels::OpaqueIndices,
                    through);
    };

    // Port-only: the HD art pack's frame instead, where it has one, its edges smooth unless it holds its blended pixels
    // (an effect's). A translucent shape's blended pixels that its frame leaves out are blended first, with smooth
    // edges, so the frame's edge lies over them.
    if (const std::shared_ptr<const MCHdArt::Frame> hd = HdShape(command.ShapeTable, command.ShapeNum, width, height);
        hd != nullptr && HdPictureOf(*hd).has_value())
    {
        // A version 2 frame's index picture stands for the original's rows, which a pack's shape table may leave out
        // (SPEC-pack-v2.md's record 1): its indices where the original draws, read from its own picture on the GPU
        // through the blit's table (SPEC-memory.md's indices).
        const bool fromHd = hd->Marked && hd->OriginalWidth() == width && hd->OriginalHeight() == height;
        const std::function<std::optional<uint32_t>()> shape =
            fromHd ? std::function<std::optional<uint32_t>()>([&] { return HdPictureOf(*hd); })
                   : std::function<std::optional<uint32_t>()>(picture);
        const std::optional<MCColorTable> shapeTable = fromHd ? command.Table : std::nullopt;
        const std::optional<std::pair<Quad, Quad>> place = BlitPlace(command.Blit, width, height, ReadsOutside);

        if (!place)
        {
            return;
        }

        const HdEdges edges = HdEdgesOf(*hd, command.ShapeTable);
        const bool smooth = edges == HdEdges::Smooth;
        const bool blendsOwn = !hd->Blended && MCAgShapeIsAlpha(command.ShapeTable, command.ShapeNum);

        if (blendsOwn && smooth)
        {
            BlitPicture(target, command.Blit, width, height, ReadsOutside, shape, true, BlitPixels::Blended,
                        shapeTable);
        }

        // A frame part of the way to its next (an effect's, a tree's, a building's, or a mech's legs turning) shows the pack's in-between
        // instead, over the two frames' bounds, when the transform draws its whole frame at full size (no clipping to
        // follow): mirrored, the in-between's last column comes first.
        const auto& [at, from] = *place;
        const bool whole = command.Blit.FullSize && command.Blit.Columns == width && command.Blit.Rows == height &&
                           from[1] == 0 && from[3] == 1 && (from[2] == 1 ? from[0] == 0 : from[0] == width - 1);
        const std::optional<HdInBetweenFrame> inBetween =
            whole ? HdInBetween(command.ShapeTable, command.ShapeNum) : std::nullopt;
        bool drawn = false;

        if (inBetween.has_value())
        {
            const bool mirrored = from[2] < 0;
            const int32_t left =
                mirrored ? at[0] + width - inBetween->Width + inBetween->FrameX : at[0] - inBetween->FrameX;
            const int32_t top = at[1] - inBetween->FrameY;
            const Quad betweenAt = {left, top, left + inBetween->Width - 1, top + inBetween->Height - 1};
            const Quad betweenFrom = {mirrored ? inBetween->Width - 1 : 0, 0, from[2], 1};
            drawn = AddHd(SurfaceFor(target), *inBetween->Frame, betweenAt, betweenFrom, command.Table, std::nullopt,
                          HdColours::Corrected, HdEdgesOf(*inBetween->Frame, command.ShapeTable), HdMarks::Standing);
        }

        if (!drawn)
        {
            AddHd(SurfaceFor(target), *hd, at, from, command.Table, std::nullopt, HdColours::Corrected, edges,
                  HdMarks::Standing);
        }

        // A frame keeping its own edges has its blended pixels blended over it as the original draws them.
        if (blendsOwn && !smooth)
        {
            BlitPicture(target, command.Blit, width, height, ReadsOutside, shape, false, BlitPixels::Blended,
                        shapeTable);
        }

        indices(shape, shapeTable);
        return;
    }

    BlitPicture(target, command.Blit, width, height, ReadsOutside, picture, MCHdArt::SmoothEdges(command.ShapeTable));
    indices(picture);
}

bool MCVulkanRenderer::TakesBc7()
{
    if (!_Bc7.has_value())
    {
        _Bc7 = SDL_GPUTextureSupportsFormat(_Device.get(), SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                            SDL_GPU_TEXTUREUSAGE_SAMPLER);
    }

    return *_Bc7;
}

auto MCVulkanRenderer::NewHdPicture(const MCHdArt::Frame& frame, uint32_t colorWidth, uint32_t colorHeight, bool bc7)
    -> std::optional<Picture>
{
    const auto originalWidth = static_cast<uint32_t>(frame.OriginalWidth());
    const auto originalHeight = static_cast<uint32_t>(frame.OriginalHeight());
    // Port-only: in a page the HD frames share, so draws from any of them share their bindings, or, too big for one, in
    // textures of its own.
    const SDL_GPUTextureFormat colorFormat =
        bc7 ? SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM : SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    const SharedLayout layout{SDL_GPU_TEXTUREFORMAT_R8G8_UNORM, HdIndexSideFor(frame.Scale), colorFormat, HdPageSide,
                              bc7 ? Bc7Block : 1};
    Picture picture;

    if (!PlaceShared(PageKind::Hd, layout, picture, originalWidth, originalHeight, colorWidth, colorHeight))
    {
        auto made = EnsureTexture(picture.Texture, MCHolder::GpuHdPictures, SDL_GPU_TEXTUREFORMAT_R8G8_UNORM,
                                  HdIndexUsage, originalWidth, originalHeight);

        if (made)
        {
            made = EnsureTexture(picture.HdColors, MCHolder::GpuHdPictures, colorFormat, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                 colorWidth, colorHeight);
        }

        if (!made)
        {
            SDL_Log("MCVulkanRenderer: HD art frame %dx%d: %s", frame.Width, frame.Height, made.error().c_str());
            Release(picture.Texture);
            Release(picture.HdColors);
            _HdRefused.insert(frame.Id);
            return std::nullopt;
        }
    }

    return picture;
}

auto MCVulkanRenderer::KeepHdPicture(const MCHdArt::Frame& frame, Picture&& picture, std::bitset<256> drawnColors)
    -> std::unordered_map<uint64_t, Picture>::iterator
{
    // Port-only (KindHdSmooth): a version 1 frame's marks say which pixels have an index, its spread ones too; which its
    // frame covers is marked on the GPU (MarkHdCoverage). A frame holding its blended pixels draws its own edges.
    if (!frame.Marked && !frame.Blended)
    {
        _Run->CoverageMarks.push_back(HdCoverageMark{
            picture.Texture, picture.HdColors, picture.Place, static_cast<uint32_t>(frame.OriginalWidth()),
            static_cast<uint32_t>(frame.OriginalHeight()), static_cast<uint32_t>(frame.Scale)});
    }

    // Port-only (SPEC-memory.md's indices): a version 2 frame's index passes read this picture, not the CPU's copy.
    picture.HdMarks = frame.Marked;
    picture.DrawnColors = drawnColors;
    MCHdArt::ColorsUploaded(frame);
    const size_t bytes = picture.Bytes;
    const auto found = _HdPictures.emplace(frame.Id, std::move(picture)).first;
    found->second.InOrder = _HdOrder.insert(_HdOrder.end(), frame.Id);
    _HdPictureBytes += bytes;
    ++_FrameUploads.Pictures;
    _FrameUploads.PictureBytes += static_cast<int64_t>(bytes);
    return found;
}

auto MCVulkanRenderer::PlaceStagedPicture(const MCHdArt::StagedPicture& staged)
    -> std::optional<std::unordered_map<uint64_t, Picture>::iterator>
{
    const MCHdArt::Frame& frame = *staged.Record;
    const auto originalWidth = static_cast<uint32_t>(frame.OriginalWidth());
    const auto originalHeight = static_cast<uint32_t>(frame.OriginalHeight());
    const bool bc7 = staged.Bc7;
    const auto colorWidth = static_cast<uint32_t>(bc7 ? MCBc7::Padded(frame.Width) : frame.Width);
    const auto colorHeight = static_cast<uint32_t>(bc7 ? MCBc7::Padded(frame.Height) : frame.Height);

    if (_HdPictures.contains(frame.Id) || _HdRefused.contains(frame.Id) || staged.Lease == nullptr)
    {
        return std::nullopt;
    }

    if (staged.IndexBytes != static_cast<size_t>(originalWidth) * originalHeight * MCHdArt::IndexBytes ||
        staged.ColorBytes != static_cast<size_t>(colorWidth) * colorHeight * (bc7 ? HdBc7Bytes : HdRgbaBytes))
    {
        NotSupported("an HD art frame whose pixels don't match its size");
        MCHdArt::PictureDropped(frame.Id);
        return std::nullopt;
    }

    std::optional<Picture> made = NewHdPicture(frame, colorWidth, colorHeight, bc7);

    if (!made.has_value())
    {
        MCHdArt::PictureDropped(frame.Id);
        return std::nullopt;
    }

    // Copied from where the reader put them, the lease carried by the frame's uploads until their copies have run.
    const PicturePlace& place = made->Place;
    SDL_GPUTransferBuffer* const from = staged.Lease->Buffer();
    _Run->Uploads.push_back(Upload{made->Texture.Handle, place.X, place.Y, originalWidth, originalHeight,
                                   static_cast<uint32_t>(MCHdArt::IndexBytes), staged.IndicesAt, from, nullptr});
    _Run->Uploads.push_back(Upload{made->HdColors.Handle, place.HdX, place.HdY, colorWidth, colorHeight,
                                   bc7 ? HdBc7Bytes : HdRgbaBytes, staged.ColorsAt, from, nullptr});
    _Run->Staging.Carry(staged.Lease, size_t{staged.ColorBytes} + staged.IndexBytes);
    made->Bytes = size_t{staged.ColorBytes} + staged.IndexBytes;
    return KeepHdPicture(frame, std::move(*made), staged.DrawnColors);
}

void MCVulkanRenderer::PlaceStagedPictures()
{
    if (_Slots == nullptr)
    {
        return;
    }

    // Port-only (SPEC-memory.md's fill caps): under the loading bar, all there are; in play, a share of a frame's time
    // at the copy speed measured (an estimate before one is), at least a floor, and a count (each copy costs barriers).
    const auto now = std::chrono::steady_clock::now();
    const double interval =
        _LastFrameStart.has_value() ? std::chrono::duration<double>(now - *_LastFrameStart).count() : FillLeastPeriod;
    _LastFrameStart = now;
    _FramePeriod = _FramePeriod * (1.0 - FillPeriodWeight) +
                   std::clamp(interval, FillLeastPeriod, FillMostPeriod) * FillPeriodWeight;
    const bool loading = MCHdArt::LoadFilling();

    // Port-only (SPEC-memory.md's upload slots): more of them while a load's fill runs; without them it goes on in those
    // kept.
    if (loading && !_WasLoadFilling)
    {
        if (const std::expected<void, std::string> grown = _Slots->Grow(MCUploadSlots::LoadBytesNow()); !grown)
        {
            SDL_Log("MCVulkanRenderer: the upload slots not grown for the load (%s)", grown.error().c_str());
        }
    }

    // The slots at a load's end in the frame log: the copy speed measured (a copy's GPU time is its bytes over it), the
    // most in use, and the waits and refusals by kind.
    if (_WasLoadFilling && !loading && MCFrameLog::Enabled())
    {
        const MCUploadSlots::MCTally tally = _Slots->Tally();
        std::string kinds;

        for (size_t kind = 0; kind < MCUploadSlots::KindCount; ++kind)
        {
            const MCUploadSlots::MCKindTally& of = tally.Kinds[kind];
            kinds += std::format("{}{} {} waits ({:.1f} ms), {} full", kinds.empty() ? "" : "; ",
                                 MCUploadSlots::KindName(static_cast<MCUploadSlots::MCKind>(kind)), of.Waits,
                                 std::chrono::duration<double, std::milli>(of.Waited).count(), of.Refused);
        }

        MCFrameLog::Note(std::format("upload slots at the load's end: {} MB, copies at {:.2f} GB/s, at most {} of {} "
                                     "slots in use; {}",
                                     _Slots->Bytes() >> 20, _Slots->CopyBytesPerSecond() / BytesPerGb, tally.PeakInUse,
                                     _Slots->Slots(), kinds));
    }

    // The load's own slots go once their copies have run (MCUploadSlots::Reclaim).
    if (_WasLoadFilling && !loading)
    {
        _Slots->Shrink();
    }

    _WasLoadFilling = loading;
    const double speed = _Slots->CopyBytesPerSecond() > 0.0 ? _Slots->CopyBytesPerSecond() : FillGuessBytesPerSecond;
    const size_t bytes = loading ? std::numeric_limits<size_t>::max()
                                 : std::max(FillLeastBytes, static_cast<size_t>(FillShare * _FramePeriod * speed));
    const size_t count = loading                      ? std::numeric_limits<size_t>::max()
                         : MCHdArt::BriefingFilling() ? FillMostPerBriefingFrame
                                                      : FillMostPerFrame;

    for (const MCHdArt::StagedPicture& staged : MCHdArt::TakeStagedPictures(count, bytes))
    {
        PlaceStagedPicture(staged);
    }
}

auto MCVulkanRenderer::HdEdgesOf(const MCHdArt::Frame& frame, std::span<const uint8_t> table) -> HdEdges
{
    return frame.Blended || MCHdArt::KeepsFrameEdges(table) ? HdEdges::Frame : HdEdges::Smooth;
}

std::optional<uint32_t> MCVulkanRenderer::HdPictureOf(const MCHdArt::Frame& frame)
{
    const MCHdArt::Probe::Timer probeTimer(MCHdArt::Probe::Kind::Picture);
    BeginRecording();

    if (frame.Format == MCHdArt::ColorFormat::Yuv420)
    {
        return MoviePictureOf(frame);
    }

    // Port-only (unit-cost): the picture the last look found, as the look below finds it, while none has gone since.
    if (_LastHdPicture.has_value() && _LastHdPicture->Id == frame.Id && _LastHdPicture->Drops == _HdPictureDrops)
    {
        Picture& picture = _LastHdPicture->Found;

        if (MCHdArt::Probe::On())
        {
            const auto whole = _HdPictures.find(frame.Id);
            MCHdArt::Probe::Memo(true, whole != _HdPictures.end() && &whole->second == &picture);
        }

        if (picture.LastFrame != _Frame)
        {
            _HdOrder.splice(_HdOrder.end(), _HdOrder, picture.InOrder);
        }

        return UsePicture(picture);
    }

    auto found = _HdPictures.find(frame.Id);
    MCHdArt::Probe::Picture(found != _HdPictures.end());

    if (found == _HdPictures.end() && _HdRefused.contains(frame.Id))
    {
        return std::nullopt;
    }

    // Port-only (MCHdArt::FillGpu): a picture a reader put in the upload slots, which the draw took from them: copied up
    // from there now, never capped.
    if (found == _HdPictures.end())
    {
        if (std::optional<MCHdArt::StagedPicture> staged = MCHdArt::TakeStagedPicture(frame.Id); staged.has_value())
        {
            if (const auto placed = PlaceStagedPicture(*staged); placed.has_value())
            {
                found = *placed;
            }
        }
    }

    if (found == _HdPictures.end())
    {
        const auto width = static_cast<uint32_t>(frame.Width);
        const auto height = static_cast<uint32_t>(frame.Height);
        const auto originalWidth = static_cast<uint32_t>(frame.OriginalWidth());
        const auto originalHeight = static_cast<uint32_t>(frame.OriginalHeight());
        const bool bc7 = frame.Format == MCHdArt::ColorFormat::Bc7;
        uint32_t colorWidth = bc7 ? static_cast<uint32_t>(MCBc7::Padded(frame.Width)) : width;
        uint32_t colorHeight = bc7 ? static_cast<uint32_t>(MCBc7::Padded(frame.Height)) : height;
        // Port-only (SPEC-memory.md's one copy of a frame's colours): the cache's, which go once they're here, and the
        // indices, which go after too unless code on the CPU reads them (SPEC-memory.md's indices).
        const std::span<const uint8_t> source = MCHdArt::ColorsOf(frame);
        const std::span<const uint8_t> indices = MCHdArt::IndicesOf(frame, MCHdArt::MCIndicesUse::Upload);

        if (source.empty())
        {
            _HdRefused.insert(frame.Id);
            return std::nullopt;
        }

        if (indices.size() != static_cast<size_t>(originalWidth) * originalHeight * MCHdArt::IndexBytes ||
            source.size() != static_cast<size_t>(colorWidth) * colorHeight * (bc7 ? HdBc7Bytes : HdRgbaBytes))
        {
            NotSupported("an HD art frame whose pixels don't match its size");
            return std::nullopt;
        }

        // A GPU without BC7 gets the colours decoded here.
        const bool sendBc7 = bc7 && TakesBc7();
        std::vector<uint8_t> decoded;
        std::span<const uint8_t> colors = source;

        if (bc7 && !sendBc7)
        {
            decoded = MCBc7::Decode(source, frame.Width, frame.Height);
            colors = decoded;
            colorWidth = width;
            colorHeight = height;
        }

        std::optional<Picture> made = NewHdPicture(frame, colorWidth, colorHeight, sendBc7);

        if (!made.has_value())
        {
            return std::nullopt;
        }

        Picture& picture = *made;
        const PicturePlace& place = picture.Place;
        std::ranges::copy(indices, QueueUpload(picture.Texture.Handle, place.X, place.Y, originalWidth, originalHeight,
                                               static_cast<uint32_t>(MCHdArt::IndexBytes))
                                       .begin());
        std::ranges::copy(colors, QueueUpload(picture.HdColors.Handle, place.HdX, place.HdY, colorWidth, colorHeight,
                                              sendBc7 ? HdBc7Bytes : HdRgbaBytes)
                                      .begin());
        picture.Bytes = indices.size() + colors.size();
        found = KeepHdPicture(frame, std::move(picture),
                              frame.Marked ? MCHdArt::DrawnColorsOf(indices) : std::bitset<256>{});
    }
    else if (found->second.LastFrame != _Frame)
    {
        // Port-only: the first draw of a frame takes it to the end of the order, so the order is by when last drawn.
        _HdOrder.splice(_HdOrder.end(), _HdOrder, found->second.InOrder);
    }

    _LastHdPicture = LastHdPicture{.Id = frame.Id, .Drops = _HdPictureDrops, .Found = found->second};
    return UsePicture(found->second);
}

std::optional<uint32_t> MCVulkanRenderer::MoviePictureOf(const MCHdArt::Frame& frame)
{
    const auto width = static_cast<uint32_t>(frame.Width);
    const auto height = static_cast<uint32_t>(frame.Height);
    const uint32_t chromaWidth = (width + 1) / 2;
    const uint32_t chromaHeight = (height + 1) / 2;
    const size_t lumaBytes = static_cast<size_t>(width) * height;
    const size_t chromaBytes = static_cast<size_t>(chromaWidth) * chromaHeight;
    const auto originalWidth = static_cast<uint32_t>(frame.OriginalWidth());
    const auto originalHeight = static_cast<uint32_t>(frame.OriginalHeight());
    const std::optional<MCYuvFactors> factors = MCHdMovie::Factors(frame.Colorspace);

    if (frame.Movie == 0 || !factors.has_value() || frame.Colors.size() != lumaBytes + 2 * chromaBytes ||
        frame.Indices.size() != static_cast<size_t>(originalWidth) * originalHeight * MCHdArt::IndexBytes)
    {
        NotSupported("an HD movie frame whose planes don't match its size or colour space");
        return std::nullopt;
    }

    if (_HdRefused.contains(frame.Id))
    {
        return std::nullopt;
    }

    MoviePicture& movie = _HdMovies[frame.Movie];

    // Made with the movie's first frame, and kept: each frame after goes up into the same textures.
    if (movie.Frame != frame.Id)
    {
        constexpr SDL_GPUTextureUsageFlags sampled = SDL_GPU_TEXTUREUSAGE_SAMPLER;
        constexpr SDL_GPUTextureUsageFlags drawnInto = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        const std::array<std::expected<void, std::string>, MovieTextures> made = {
            EnsureTexture(movie.Shown.Texture, MCHolder::GpuMovies, SDL_GPU_TEXTUREFORMAT_R8G8_UNORM, sampled,
                          originalWidth, originalHeight),
            EnsureTexture(movie.Shown.HdColors, MCHolder::GpuMovies, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, drawnInto,
                          width, height),
            EnsureTexture(movie.Luma, MCHolder::GpuMovies, SDL_GPU_TEXTUREFORMAT_R8_UNORM, sampled, width, height),
            EnsureTexture(movie.Blue, MCHolder::GpuMovies, SDL_GPU_TEXTUREFORMAT_R8_UNORM, sampled, chromaWidth,
                          chromaHeight),
            EnsureTexture(movie.Red, MCHolder::GpuMovies, SDL_GPU_TEXTUREFORMAT_R8_UNORM, sampled, chromaWidth,
                          chromaHeight)};

        if (const auto failed = std::ranges::find_if(made, [](const auto& one) { return !one.has_value(); });
            failed != made.end())
        {
            SDL_Log("MCVulkanRenderer: HD movie frame %ux%u: %s", width, height, failed->error().c_str());
            ReleaseMovie(frame.Movie);
            _HdRefused.insert(frame.Id);
            return std::nullopt;
        }

        const std::span<const uint8_t> planes = frame.Colors;
        std::ranges::copy(frame.Indices, QueueUpload(movie.Shown.Texture.Handle, 0, 0, originalWidth, originalHeight,
                                                     static_cast<uint32_t>(MCHdArt::IndexBytes))
                                             .begin());
        std::ranges::copy(planes.first(lumaBytes), QueueUpload(movie.Luma.Handle, 0, 0, width, height, 1).begin());
        std::ranges::copy(planes.subspan(lumaBytes, chromaBytes),
                          QueueUpload(movie.Blue.Handle, 0, 0, chromaWidth, chromaHeight, 1).begin());
        std::ranges::copy(planes.subspan(lumaBytes + chromaBytes, chromaBytes),
                          QueueUpload(movie.Red.Handle, 0, 0, chromaWidth, chromaHeight, 1).begin());
        movie.Frame = frame.Id;
        movie.Factors = *factors;
        movie.Convert = true;
        ++_FrameUploads.Pictures;
        _FrameUploads.PictureBytes += static_cast<int64_t>(frame.Indices.size() + planes.size());
    }

    return UsePicture(movie.Shown);
}

void MCVulkanRenderer::ConvertMovies(SDL_GPUCommandBuffer& commands, FrameRun& run)
{
    for (const MovieConversion& movie : run.Conversions)
    {
        ConvertMovie(commands, movie);
    }
}

void MCVulkanRenderer::ConvertMovie(SDL_GPUCommandBuffer& commands, const MovieConversion& movie)
{
    const Texture& colors = movie.Colors;
    const MCYuvFactors& factors = movie.Factors;
    const QuadUniforms quad{{0.0f, 0.0f, static_cast<float>(colors.Width), static_cast<float>(colors.Height)},
                            {static_cast<float>(colors.Width), static_cast<float>(colors.Height), 0.0f, 0.0f}};
    const MovieUniforms uniforms{{factors.YShift, factors.YFactor, factors.VRed, factors.UGreen},
                                 {factors.VGreen, factors.UBlue, 0, 0},
                                 {static_cast<int32_t>(movie.Luma.Width), static_cast<int32_t>(movie.Luma.Height),
                                  static_cast<int32_t>(movie.Blue.Width), static_cast<int32_t>(movie.Blue.Height)}};
    const SDL_GPUTextureSamplerBinding planes[] = {{movie.Luma.Handle.get(), _Nearest.get()},
                                                   {movie.Blue.Handle.get(), _Nearest.get()},
                                                   {movie.Red.Handle.get(), _Nearest.get()}};
    // Every pixel is drawn: what the colours held needn't be kept, and while a frame in flight still reads them
    // SDL draws into another texture of the same (cycled).
    SDL_GPUColorTargetInfo target{};
    target.texture = colors.Handle.get();
    target.load_op = SDL_GPU_LOADOP_DONT_CARE;
    target.store_op = SDL_GPU_STOREOP_STORE;
    target.cycle = true;
    SDL_GPURenderPass* const pass = SDL_BeginGPURenderPass(&commands, &target, 1, nullptr);
    SDL_BindGPUGraphicsPipeline(pass, _MoviePipeline.get());
    SDL_BindGPUFragmentSamplers(pass, 0, planes, static_cast<uint32_t>(std::size(planes)));
    SDL_PushGPUVertexUniformData(&commands, 0, &quad, sizeof(quad));
    SDL_PushGPUFragmentUniformData(&commands, 0, &uniforms, sizeof(uniforms));
    SDL_DrawGPUPrimitives(pass, QuadVertices, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
}

void MCVulkanRenderer::MarkHdCoverage(SDL_GPUCommandBuffer& commands, const FrameRun& run)
{
    // A render pass for each index texture the frames went up into, each pass's frames drawn in turn.
    std::vector<SDL_GPUTexture*> marked;

    for (const HdCoverageMark& first : run.CoverageMarks)
    {
        SDL_GPUTexture* const indices = first.Indices.Handle.get();

        if (std::ranges::contains(marked, indices))
        {
            continue;
        }

        marked.push_back(indices);
        // The other frames in the texture keep their marks.
        SDL_GPUColorTargetInfo target{};
        target.texture = indices;
        target.load_op = SDL_GPU_LOADOP_LOAD;
        target.store_op = SDL_GPU_STOREOP_STORE;
        SDL_GPURenderPass* const pass = SDL_BeginGPURenderPass(&commands, &target, 1, nullptr);

        for (const size_t which : {HdCoverageSpread, HdCoverageCovered})
        {
            SDL_BindGPUGraphicsPipeline(pass, _HdCoveragePipelines[which].get());

            for (const HdCoverageMark& mark : run.CoverageMarks)
            {
                if (mark.Indices.Handle.get() != indices)
                {
                    continue;
                }

                const PicturePlace& place = mark.Place;
                const QuadUniforms quad{
                    {static_cast<float>(place.X), static_cast<float>(place.Y), static_cast<float>(mark.Width),
                     static_cast<float>(mark.Height)},
                    {static_cast<float>(mark.Indices.Width), static_cast<float>(mark.Indices.Height), 0.0f, 0.0f}};
                const CoverageUniforms uniforms{{place.X, place.Y, place.HdX, place.HdY},
                                                {static_cast<int32_t>(mark.Scale), static_cast<int32_t>(which), 0, 0}};
                const SDL_GPUTextureSamplerBinding colors{mark.Colors.Handle.get(), _Nearest.get()};
                SDL_BindGPUFragmentSamplers(pass, 0, &colors, 1);
                SDL_PushGPUVertexUniformData(&commands, 0, &quad, sizeof(quad));
                SDL_PushGPUFragmentUniformData(&commands, 0, &uniforms, sizeof(uniforms));
                SDL_DrawGPUPrimitives(pass, QuadVertices, 1, 0, 0);
            }
        }

        SDL_EndGPURenderPass(pass);
    }
}

bool MCVulkanRenderer::AddSharpGlyph(uint16_t surface, std::span<const uint8_t> font, std::span<const uint8_t> glyph,
                                     int32_t columns, int32_t rows, const Quad& at, int32_t sourceX, int32_t sourceY,
                                     const MCColorTable& table)
{
    // Kept by the glyph's bytes (and size), so the same glyph from any font or place is redrawn once; a two-tone glyph
    // by its layers as well (its font's say how its bytes stack): the key the glyphs made ahead are kept by too.
    const MCSharpPictures::MCGlyphPictures how = MCSharpPictures::GlyphPictures(glyph, columns, rows, FontLayers(font));
    const std::optional<MCSharpText::MCGlyphLayers>& layers = how.Layers;

    // One picture per layer (a one-colour glyph's one), each by the glyph's key and its place, all redrawn together
    // the first time one is missing (unless made ahead); every layer is up before any is drawn.
    const size_t count = how.Count();
    std::optional<std::vector<std::vector<uint8_t>>> redrawn;
    std::vector<std::reference_wrapper<Picture>> pictures;

    for (size_t layer = 0; layer < count; ++layer)
    {
        const auto redrawLayer = [&]
        {
            if (!redrawn.has_value())
            {
                redrawn = MCSharpPictures::RedrawGlyph(glyph, columns, rows, how);
            }

            return layer < redrawn->size() ? (*redrawn)[layer] : std::vector<uint8_t>{};
        };

        const MCOptionalRef<Picture> picture = SharpPicture(how.KeyOf(layer), redrawLayer, columns, rows);

        if (!picture)
        {
            return false;
        }

        pictures.push_back(*picture);
    }

    // Back to front, each blended over the one before: whether the layer runs on past the glyph's border, and the drawn
    // part's place in the glyph.
    const Quad from = {sourceX, sourceY, 1, 1};

    for (size_t layer = 0; layer < count; ++layer)
    {
        DrawSharpPicture(surface, pictures[layer], at, from, TableRow(table),
                         layers.has_value() && layers->RunsOn(layer) ? SharpGlyphRunsOn : 0u);
    }

    return true;
}

bool MCVulkanRenderer::AddSharpLines(uint16_t surface, std::span<const uint8_t> art, int32_t columns, int32_t rows,
                                     const Quad& at, const Quad& from, uint32_t tableRow,
                                     std::span<const MCSharpLines::MCDrawnLoop> drawn)
{
    const uint64_t key = MCSharpPictures::LineArtKey(art, columns, rows, drawn);
    const auto redraw = [&]
    {
        ++_SharpCounts.LinesRedrawn;
        return MCSharpLines::Redraw(art, columns, columns, rows, drawn);
    };

    // Port-only: the first put on the GPU timed, the game's thread's share of line art (SharpCounts::LinesTime).
    const bool first = !_SharpGlyphs.contains(key);
    const auto start = first ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const bool added = AddSharpPicture(surface, key, redraw, columns, rows, at, from, tableRow);

    if (first)
    {
        _SharpCounts.LinesTime += std::chrono::steady_clock::now() - start;
        _SharpCounts.LinesPut += added ? 1 : 0;
    }

    return added;
}

MCOptionalRef<MCVulkanRenderer::Picture> MCVulkanRenderer::SharpPicture(
    uint64_t key, const std::function<std::vector<uint8_t>()>& redraw, int32_t columns, int32_t rows)
{
    BeginRecording();
    auto found = _SharpGlyphs.find(key);

    if (found == _SharpGlyphs.end())
    {
        // Port-only: made ahead or the HD art pack's (platform/MCSharpPictures), else redrawn now; the game's thread's
        // time for it counted (SharpCounts::PutTime, and the redraw's RedrawnTime).
        const auto start = std::chrono::steady_clock::now();
        const std::optional<MCSharpPictures::MCMadePicture> made = MCSharpPictures::Take(key, columns, rows);
        std::vector<uint8_t> redrawn;

        if (!made.has_value())
        {
            const auto redrawStart = std::chrono::steady_clock::now();
            redrawn = redraw();
            _SharpCounts.RedrawnTime += std::chrono::steady_clock::now() - redrawStart;
        }

        const size_t bytes = made.has_value() ? made->RgbaBytes() : redrawn.size();
        const auto width = static_cast<uint32_t>(columns * MCSharpText::Scale);
        const auto height = static_cast<uint32_t>(rows * MCSharpText::Scale);
        Picture picture;

        if (bytes != static_cast<size_t>(width) * height * HdRgbaBytes)
        {
            return std::nullopt;
        }

        // Port-only: in a page the sharp glyphs share, so draws from any of them share their bindings, or, too big
        // for one, in a texture of its own.
        const SharedLayout layout{SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SharpPageSide};

        if (!PlaceShared(PageKind::Sharp, layout, picture, width, height, 0, 0) &&
            !EnsureTexture(picture.Texture, MCHolder::GpuPictures, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                           SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height))
        {
            return std::nullopt;
        }

        const std::span<uint8_t> upload =
            QueueUpload(picture.Texture.Handle, picture.Place.X, picture.Place.Y, width, height, HdRgbaBytes);

        if (made.has_value())
        {
            made->CopyRgbaTo(upload);
            ++_SharpCounts.TakenAhead;
        }
        else
        {
            std::ranges::copy(redrawn, upload.begin());
            ++_SharpCounts.Redrawn;
        }

        picture.Bytes = bytes;
        found = _SharpGlyphs.emplace(key, picture).first;
        _SharpGlyphBytes += bytes;
        ++_FrameUploads.Pictures;
        _FrameUploads.PictureBytes += static_cast<int64_t>(bytes);
        _SharpCounts.PutTime += std::chrono::steady_clock::now() - start;
    }

    return found->second;
}

void MCVulkanRenderer::DrawSharpPicture(uint16_t surface, Picture& picture, const Quad& at, const Quad& from,
                                        uint32_t tableRow, uint32_t flags)
{
    // The colour field carries the redrawn picture's scale, and the flags above it (shaders/draw.pshader's
    // KindSharpGlyph).
    Add(surface, SourceKind::Picture, UsePicture(picture), at, from, KindSharpGlyph | AlphaBlend | TableBefore,
        static_cast<uint32_t>(MCSharpText::Scale) | flags, tableRow, 0);
}

bool MCVulkanRenderer::AddSharpPicture(uint16_t surface, uint64_t key,
                                       const std::function<std::vector<uint8_t>()>& redraw, int32_t columns,
                                       int32_t rows, const Quad& at, const Quad& from, uint32_t tableRow)
{
    const MCOptionalRef<Picture> picture = SharpPicture(key, redraw, columns, rows);

    if (!picture)
    {
        return false;
    }

    DrawSharpPicture(surface, *picture, at, from, tableRow, 0);
    return true;
}

const MCSharpText::MCFontLayers& MCVulkanRenderer::FontLayers(std::span<const uint8_t> font)
{
    const MCAddressKey key = MCAddressKey::OfData(font);
    auto found = _FontLayers.find(key);

    if (found == _FontLayers.end())
    {
        found = _FontLayers.emplace(key, MCSharpText::LayersOf(font)).first;
    }

    return found->second;
}

bool MCVulkanRenderer::ScaledHdArt(uint16_t surface) const
{
    return DrawnLarger(surface) && MCHdArt::Active();
}

bool MCVulkanRenderer::DrawnLarger(uint16_t surface) const
{
    const Surface& drawn = _Surfaces[surface];
    return SharpScreenSurface(surface) || drawn.DrawnWidth > drawn.RecordedWidth;
}

bool MCVulkanRenderer::SharpScreenSurface(uint16_t surface) const
{
    return _ScaledScreen && _Surfaces[surface].Key == _ScaledScreen;
}

bool MCVulkanRenderer::AddHd(uint16_t surface, const MCHdArt::Frame& frame, const Quad& at, const Quad& from,
                             const std::optional<MCColorTable>& table, std::optional<uint8_t> key, HdColours colours,
                             HdEdges edges, HdMarks marks)
{
    const std::optional<uint32_t> picture = HdPictureOf(frame);

    if (!picture)
    {
        return false;
    }

    // The colour field carries the frame's scale (shaders/draw.pshader's KindHd), and the key a keyed copy leaves out;
    // the last field a picture's hard border.
    uint32_t op = (edges == HdEdges::Smooth ? KindHdSmooth : KindHd) | AlphaBlend | (key.has_value() ? ColorKey : 0) |
                  (colours == HdColours::AsMade ? HdAsMade : 0) | (frame.Blended ? HdLight : 0u) | SwaysOf(frame);
    uint32_t before = 0;

    if (table.has_value())
    {
        op |= TableBefore;
        before = TableRow(*table);
    }

    const uint32_t color = static_cast<uint32_t>(frame.Scale) | static_cast<uint32_t>(key.value_or(0)) << 8;
    const uint32_t border =
        (edges == HdEdges::Picture ? PictureBorder : 0u) | (marks == HdMarks::Folded ? FoldsIndex : 0u);

    if (Add(surface, SourceKind::Picture, *picture, at, from, op, color, before, border))
    {
        ++_HdDrawn;
        _HdFolds += marks == HdMarks::Folded ? 1 : 0;
    }

    // Its mark pass: what stands on the ground wherever the frame shows, past the original's pixels too, which the
    // original's index pass leaves the ground's (draw.pshader's HdPixelAt).
    if (marks == HdMarks::Standing && !frame.Blended && (op & Sways) == 0)
    {
        Add(surface, SourceKind::Picture, *picture, at, from, op | IndexOnly, color, before, 0);
    }

    return true;
}

void MCVulkanRenderer::Write(MCWindow& target, int32_t x, int32_t y, std::span<const uint8_t> pixels)
{
    const AuditScope audit(*this, "Write", target);
    const uint16_t surface = SurfaceFor(target);
    const auto count = static_cast<int32_t>(pixels.size());

    // Each piece of the row goes into a row of the frame's strip, drawn from there.
    for (int32_t done = 0; done < count; done += StripWidth)
    {
        const int32_t length = std::min(count - done, StripWidth);
        const uint32_t row = _Run->StripRows++;
        _Run->StripPixels.resize(static_cast<size_t>(_Run->StripRows) * StripWidth);
        std::memcpy(&_Run->StripPixels[static_cast<size_t>(row) * StripWidth], pixels.data() + done,
                    static_cast<size_t>(length));
        const Quad at = {x + done, y, x + done + length - 1, y};
        const Quad from = {0, static_cast<int32_t>(row), 1, 1};
        Add(surface, SourceKind::Strip, 0, at, from, KindTexture | OpaqueSource, 0, 0, 0);
    }
}

void MCVulkanRenderer::Noise(MCWindow& target, int32_t x, int32_t y, std::span<const uint8_t> pixels)
{
    Write(target, x, y, pixels);
    const uint16_t surface = SurfaceFor(target);

    // Port-only: on a sharp screen with HD art on, the noise picture over the row (which keeps its indices), from a
    // random row and column of it, a picture pixel to each screen pixel: static as fine as the screen, not the
    // original's pixels shown larger.
    if (!SharpScreenSurface(surface) || !MCHdArt::Active())
    {
        return;
    }

    const MCHdArt::Frame& noise = NoisePicture();
    const auto count = static_cast<int32_t>(pixels.size());

    for (int32_t done = 0; done < count; done += NoiseColumns)
    {
        const int32_t length = std::min(count - done, NoiseColumns);
        const auto fromX = static_cast<int32_t>(NextNoise() % static_cast<uint32_t>(NoiseColumns - length + 1));
        const auto fromY = static_cast<int32_t>(NextNoise() % static_cast<uint32_t>(NoiseRows));
        // From there a picture pixel a step each way, as the strip's row is drawn (Write's).
        AddHd(surface, noise, Quad{x + done, y, x + done + length - 1, y}, Quad{fromX, fromY, 1, 1}, std::nullopt,
              std::nullopt, HdColours::AsMade, HdEdges::Picture);
    }
}

const MCHdArt::Frame& MCVulkanRenderer::NoisePicture()
{
    const auto shown = std::span(_Colors).first<NoiseColors>();
    const auto same = [](const SDL_Color& a, const SDL_Color& b)
    { return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a; };

    if (_NoisePicture != nullptr && std::ranges::equal(shown, _NoiseMadeFrom, same))
    {
        return *_NoisePicture;
    }

    constexpr size_t RgbaBytes = 4;
    constexpr uint8_t Drawn = 255;
    auto made = std::make_shared<MCHdArt::Frame>();
    made->Id = MCHdArt::NewFrameId();
    made->Width = NoiseColumns * NoiseScale;
    made->Height = NoiseRows * NoiseScale;
    made->Scale = NoiseScale;
    made->Colors.resize(static_cast<size_t>(made->Width) * static_cast<size_t>(made->Height) * RgbaBytes);
    made->Indices.resize(static_cast<size_t>(NoiseColumns) * NoiseRows * 2);

    // Each picture pixel a colour of the noise drawn as the original draws it (any of the first NoiseColors, evenly);
    // an original pixel's index is its first picture pixel's.
    for (int32_t y = 0; y < made->Height; ++y)
    {
        for (int32_t x = 0; x < made->Width; ++x)
        {
            const auto index = static_cast<uint8_t>(NextNoise() % NoiseColors);
            const SDL_Color& colour = shown[index];
            const size_t at =
                (static_cast<size_t>(y) * static_cast<size_t>(made->Width) + static_cast<size_t>(x)) * RgbaBytes;
            // Opaque: premultiplied is the colour itself.
            made->Colors[at] = colour.r;
            made->Colors[at + 1] = colour.g;
            made->Colors[at + 2] = colour.b;
            made->Colors[at + 3] = Drawn;

            if (x % NoiseScale == 0 && y % NoiseScale == 0)
            {
                const size_t pixel =
                    static_cast<size_t>(y / NoiseScale) * NoiseColumns + static_cast<size_t>(x / NoiseScale);
                made->Indices[pixel * 2] = index;
                made->Indices[pixel * 2 + 1] = Drawn;
            }
        }
    }

    std::ranges::copy(shown, _NoiseMadeFrom.begin());
    _NoisePicture = std::move(made);
    return *_NoisePicture;
}

uint32_t MCVulkanRenderer::NextNoise()
{
    // xorshift32 (Marsaglia): the renderer's own numbers, so drawing the noise finer never moves the game's dice.
    constexpr int ShiftLeftFirst = 13;
    constexpr int ShiftRight = 17;
    constexpr int ShiftLeftLast = 5;
    _NoiseRandom ^= _NoiseRandom << ShiftLeftFirst;
    _NoiseRandom ^= _NoiseRandom >> ShiftRight;
    _NoiseRandom ^= _NoiseRandom << ShiftLeftLast;
    return _NoiseRandom;
}

void MCVulkanRenderer::Pixel(MCWindow& target, int32_t x, int32_t y, uint8_t color)
{
    const AuditScope audit(*this, "Pixel", target);
    const uint16_t surface = SurfaceFor(target);
    const Quad at = {x, y, x, y};
    Add(surface, SourceKind::None, 0, at, std::nullopt, KindFill, color, 0, 0);
}

void MCVulkanRenderer::Shape(MCWindow& target, const MCShapeCommand& command)
{
    const AuditScope audit(*this, "Shape", target, command.ShapeTable, command.ShapeNum);
    const bool rowsClipped = command.ClipBottom >= command.ClipTop;

    // Port-only: a turned draw (a blown-off arm's) or its sun shadow, within the pane.
    if (MCRenderer::DrawingTurn().has_value())
    {
        AddTurned(target, command.ShapeTable, command.ShapeNum, command.Left, command.Top - command.SkipRows, false,
                  command.Table,
                  rowsClipped ? std::optional(Quad{command.Lo, command.ClipTop, command.Hi, command.ClipBottom})
                              : std::nullopt);
        return;
    }

    // Port-only: a unit's sun shadow, clipped as the shape is.
    if (MCRenderer::DrawingSunShadow())
    {
        AddSunShadow(target, command.ShapeTable, command.ShapeNum, command.Left, command.Top - command.SkipRows, false,
                     rowsClipped ? std::optional(Quad{command.Lo, command.ClipTop, command.Hi, command.ClipBottom})
                                 : std::nullopt);
        return;
    }

    const uint16_t surface = SurfaceFor(target);
    const std::span<const uint8_t> header =
        command.ShapeTable.subspan(MCShapeOffset(command.ShapeTable, command.ShapeNum));
    const std::span<const uint8_t> data = header.subspan(0x18);
    const int32_t headerRows = MCRead32(header, 0x14) - MCRead32(header, 0x0c) + 1;
    const int32_t boundsWidth = MCRead32(header, 0x10) - MCRead32(header, 0x08) + 1;
    const bool translucent = command.Op == MCShapeOp::Alpha || command.Op == MCShapeOp::XlatAlpha;
    // Port-only: whether the HD art pack's frame may show the shape (below), and whether it may be line art on a sharp
    // screen, redrawn from the original's rows (below).
    const bool hdOp = command.Op == MCShapeOp::Draw || command.Op == MCShapeOp::Xlat || translucent;
    const bool mayLineArt = (command.Op == MCShapeOp::Draw || command.Op == MCShapeOp::Xlat) &&
                            SharpScreenSurface(surface) && MCHdArt::LineArt(command.ShapeTable, command.ShapeNum);
    const auto shownHd = [&]() -> std::shared_ptr<const MCHdArt::Frame>
    {
        std::shared_ptr<const MCHdArt::Frame> frame =
            HdShape(command.ShapeTable, command.ShapeNum, boundsWidth, headerRows);
        return frame != nullptr && HdPictureOf(*frame).has_value() ? frame : nullptr;
    };

    std::shared_ptr<const MCHdArt::Frame> hd = hdOp && !mayLineArt ? shownHd() : nullptr;
    // Port-only: a version 2 HD frame's index picture stands for the original's rows, which a pack's shape table may
    // leave out (SPEC-pack-v2.md's record 1): its indices where the original draws, its own size.
    const bool fromHd = hd != nullptr && hd->Marked;

    // The whole shape when its header covers the rows drawn (so a shape scrolling past an edge keeps one atlas place).
    const int32_t rows = fromHd ? hd->OriginalHeight() : std::max(command.SkipRows + command.Rows, headerRows);
    // Port-only (SPEC-memory.md's indices): a version 2 frame's index passes read its own index picture on the GPU.
    const std::optional<ShapeIndices> indices =
        fromHd ? HdShapeIndices(*hd)
               : AtlasShapeIndices(command.ShapeTable, command.ShapeNum, data, Seed(ImageKind::Shape, 0, rows), rows);

    if (!indices.has_value())
    {
        return;
    }

    // Port-only (SPEC-kept-forest.md, part 2): a standing tree's draws keyed by its pixels' colours (Add).
    struct TreeColoursScope
    {
        std::optional<std::bitset<256>>& Colours;
        TreeColoursScope(std::optional<std::bitset<256>>& colours, const std::bitset<256>& shape) : Colours(colours)
        {
            Colours = shape;
        }

        ~TreeColoursScope() { Colours.reset(); }
        TreeColoursScope(const TreeColoursScope&) = delete;
        TreeColoursScope& operator=(const TreeColoursScope&) = delete;
    };

    std::optional<TreeColoursScope> treeColours;

    if (MCRenderer::DrawingStandingTree())
    {
        treeColours.emplace(_TreeColours, indices->Colors);
    }

    const int32_t width = indices->Width;

    // The rows drawn, within the image's (a version 2 frame's may be fewer than a malformed header's rows drawn).
    const Quad at = {std::max(command.Left, command.Lo), command.Top, std::min(command.Left + width - 1, command.Hi),
                     std::min(command.Top + command.Rows, command.Top - command.SkipRows + rows) - 1};
    const Quad from = {indices->X + at[0] - command.Left, indices->Y + command.SkipRows, 1, 1};

    if (at[2] < at[0])
    {
        return;
    }

    uint32_t op = KindTexture;
    uint32_t before = 0;
    uint32_t after = 0;
    // Port-only: line art (the store's and the mech bay's diagrams, the store's sold-out outlines) on a sharp screen is
    // redrawn as smooth strokes at the output's resolution (MCSharpLines), in the colours its table gives its bytes, in
    // place of any pack's copy; the original's draw keeps the indices.
    bool lineArt = false;

    if (mayLineArt)
    {
        const std::vector<uint8_t> art = MCSharpPictures::LineArt(data, width, rows);

        const Quad artFrom = {at[0] - command.Left, command.SkipRows, 1, 1};
        const uint32_t tableRow = command.Op == MCShapeOp::Xlat ? TableRow(*command.Table) : IdentityRow;
        lineArt = AddSharpLines(surface, art, width, rows, at, artFrom, tableRow,
                                MCHdArt::LineArtDrawn(command.ShapeTable, command.ShapeNum));
        op |= lineArt ? IndexOnly : 0u;

        if (_Audited.has_value())
        {
            _Audited->LineArt |= lineArt;
        }
    }

    switch (command.Op)
    {
        case MCShapeOp::Draw:
            break;
        case MCShapeOp::Xlat:
        {
            op |= TableBefore;
            before = TableRow(*command.Table);
            break;
        }
        case MCShapeOp::Alpha:
        {
            op |= AlphaBlend;
            break;
        }
        case MCShapeOp::XlatAlpha:
        {
            op |= AlphaBlend | TableAfter;
            after = TableRow(*command.Table);
            break;
        }
        case MCShapeOp::Fill:
        {
            op |= FillSkipped;
            break;
        }
        case MCShapeOp::XlatFill:
        {
            op |= FillSkipped | TableBefore;
            before = TableRow(*command.Table);
            break;
        }
    }

    // Port-only: a smooth-edged draw's place (window pixels and its first source pixel), a window pixel wider each way
    // the pane allows, as its smooth edges reach a little past its pixels (draw.pshader's SmoothCoverage).
    const auto widened = [&](const Quad& rect, const Quad& source)
    {
        const bool rowsKnown = command.ClipBottom >= command.ClipTop;
        const int32_t left = std::max(rect[0] - 1, command.Lo);
        const int32_t top = rowsKnown ? std::max(rect[1] - 1, command.ClipTop) : rect[1];
        const int32_t right = std::min(rect[2] + 1, command.Hi);
        const int32_t bottom = rowsKnown ? std::min(rect[3] + 1, command.ClipBottom) : rect[3];
        return std::pair{Quad{left, top, right, bottom},
                         Quad{source[0] - (rect[0] - left), source[1] - (rect[1] - top), source[2], source[3]}};
    };

    // Port-only: a colour pass with smooth edges, its coverage taken between the shape's own pixels (its place in the
    // atlas).
    const auto addSmooth = [&](const Quad& rect, const Quad& source, uint32_t smoothOp)
    {
        if (Add(surface, indices->Source, indices->Index, rect, source, smoothOp, 0, before, after))
        {
            DrawFields& draw = _Run->Draws.back();
            draw[16] = indices->X;
            draw[17] = indices->Y;
            draw[18] = indices->X + width - 1;
            draw[19] = indices->Y + rows - 1;
        }
    };

    // Port-only: a shape the HD art pack has a frame of keeps the original's indices (a translucent one's opaque
    // pixels') and is shown from the pack (its bounds: the header's), its edges smooth unless the frame holds its
    // blended pixels (an effect's; drawn through a table, XlatAlpha's haze, they take the table's change of colour:
    // draw.pshader's TableShift). A translucent shape's blended pixels that its frame leaves out (a shadow, glass) are
    // drawn first, with smooth edges, so the frame's edge lies over them. Line art the sharp lines didn't draw looks
    // for its frame now.
    if (!lineArt && hdOp)
    {
        if (mayLineArt)
        {
            hd = shownHd();
        }

        if (hd != nullptr)
        {
            // The frame covers the bounds, which may be wider than the shape's widest row.
            const Quad hdAt = {at[0], at[1], std::min(command.Left + boundsWidth - 1, command.Hi), at[3]};
            const Quad shapeFrom = {at[0] - command.Left, command.SkipRows, 1, 1};
            const HdEdges edges = HdEdgesOf(*hd, command.ShapeTable);
            const bool smooth = edges == HdEdges::Smooth;
            const bool blendsOwn = translucent && !hd->Blended;

            if (blendsOwn && smooth)
            {
                const auto [blendedAt, blendedFrom] = widened(at, from);
                addSmooth(blendedAt, blendedFrom, op | SmoothEdges | BlendedOnly);
            }

            const auto [frameAt, frameFrom] = smooth ? widened(hdAt, shapeFrom) : std::pair{hdAt, shapeFrom};
            AddPaintedShadow(surface, *hd, hdAt[0] - shapeFrom[0], hdAt[1] - shapeFrom[1],
                             Quad{command.Lo, command.ClipTop, command.Hi, command.ClipBottom});
            // A forest's index pass comes first, marking the sway, which its HD frame takes off its painted shadow.
            // Port-only: a version 2 frame, drawn as it is (no table, no in-between, no fill under the snow), folds it
            // into its own draw (HdMarks::Folded): its index picture is what the pass reads, at the pixel the frame's
            // draw reads it (FoldFits).
            const uint32_t indexOp = op | IndexOnly | (translucent ? OpaqueOnly : 0u) | SwaysOf(*hd);
            // A frame part of the way to its next (an effect's, a tree's, a building's, or a mech's legs turning) shows the pack's in-between
            // there instead (over the two frames' bounds, clipped as the command's rows and columns; widened as the
            // frame for smooth edges), over the frame's own indices.
            const std::optional<HdInBetweenFrame> inBetween = HdInBetween(command.ShapeTable, command.ShapeNum);
            const bool folds = _FoldsIndexPasses && (indexOp & Sways) != 0 && fromHd && command.Op == MCShapeOp::Draw &&
                               !command.Table.has_value() && !inBetween.has_value() &&
                               !MCRenderer::DrawingGroundFill().has_value() &&
                               FoldFits(at, frameAt, frameFrom, hd->OriginalWidth(), hd->OriginalHeight());

            if ((indexOp & Sways) != 0 && !folds)
            {
                Add(surface, indices->Source, indices->Index, at, from, indexOp, 0, before, after);
            }

            bool drawn = false;

            if (inBetween.has_value())
            {
                const int32_t betweenX = command.Left - inBetween->FrameX;
                const int32_t betweenY = command.Top - command.SkipRows - inBetween->FrameY;
                const int32_t left = std::max(betweenX, command.Lo);
                const int32_t top = std::max(betweenY, command.ClipTop);
                const int32_t right = std::min(betweenX + inBetween->Width - 1, command.Hi);
                const int32_t bottom = std::min(betweenY + inBetween->Height - 1, command.ClipBottom);
                const HdEdges betweenEdges = HdEdgesOf(*inBetween->Frame, command.ShapeTable);
                const Quad betweenAt = {left, top, right, bottom};
                const Quad betweenFrom = {left - betweenX, top - betweenY, 1, 1};
                const auto [placedAt, placedFrom] = betweenEdges == HdEdges::Smooth ? widened(betweenAt, betweenFrom)
                                                                                    : std::pair{betweenAt, betweenFrom};
                drawn = left <= right && top <= bottom &&
                        AddHd(surface, *inBetween->Frame, placedAt, placedFrom, command.Table, std::nullopt,
                              HdColours::Corrected, betweenEdges, HdMarks::Standing);
            }

            if (!drawn)
            {
                AddHd(surface, *hd, frameAt, frameFrom, command.Table, std::nullopt, HdColours::Corrected, edges,
                      folds ? HdMarks::Folded : HdMarks::Standing);
            }

            // A translucent shape with no colour it shows opaque keeps no indices: its index pass would draw nothing.
            if ((indexOp & Sways) == 0 && translucent && !AnyOpaqueAlphaColor(indices->Colors))
            {
                NoteBlended(surface, at);
            }
            else if ((indexOp & Sways) == 0)
            {
                Add(surface, indices->Source, indices->Index, at, from, indexOp, 0, before, after);
            }

            // A frame keeping its own edges has its blended pixels blended over it as the original draws them.
            if (blendsOwn && !smooth)
            {
                Add(surface, indices->Source, indices->Index, at, from, op | BlendedOnly, 0, before, after);
            }

            return;
        }
    }

    // Port-only: a shape with smooth edges (with HD art on: the mechs' shadows) writes its indices as always, then its
    // colour through the blend pipeline with its coverage taken between its own pixels.
    if (command.Op == MCShapeOp::Draw && MCHdArt::SmoothEdges(command.ShapeTable))
    {
        Add(surface, indices->Source, indices->Index, at, from, op | IndexOnly, 0, before, after);
        addSmooth(at, from, op | SmoothEdges);
        return;
    }

    Add(surface, indices->Source, indices->Index, at, from, op, 0, before, after);
}

void MCVulkanRenderer::FastShape(MCWindow& target, const MCFastShapeCommand& command)
{
    const AuditScope audit(*this, "FastShape", target, command.Shape);
    // Port-only (SPEC-kept-forest.md): a terrain overlay's draws (MCTerrainBlock::DrawOverlay), whatever they record.
    struct OverlayScope
    {
        bool& Drawing;
        explicit OverlayScope(bool& drawing) : Drawing(drawing) { Drawing = true; }
        ~OverlayScope() { Drawing = false; }
        OverlayScope(const OverlayScope&) = delete;
        OverlayScope& operator=(const OverlayScope&) = delete;
    };

    const OverlayScope overlay(_DrawingOverlay);
    const uint16_t surface = SurfaceFor(target);
    const std::span<const uint8_t> shape = command.Shape;
    const int32_t height = MCRead16(shape, 8);
    const int32_t width = MCRead16(shape, 10) + 1;

    // The shape's bytes: its header and row offsets, then the rows' packets, one row after another, so they end where
    // the row that starts last ends.
    const auto rowStart = [&](int32_t row) -> size_t { return MCRead16(shape, 0xc + static_cast<size_t>(row) * 2); };
    const std::optional<size_t> size = FastShapeSize(shape);

    if (!size.has_value())
    {
        Fatal(0, "MCVulkanRenderer: a fast shape runs past its registered block");
    }

    const MCOptionalRef<DataImage> found = AtlasForData(
        shape, Seed(ImageKind::FastShape, width, height), "a fast shape", [&] { return Extent{*size, width, height}; },
        [&](std::span<uint8_t> out, const Extent& extent)
        {
            std::ranges::fill(out.first(static_cast<size_t>(width) * height * 2), uint8_t{0});

            for (int32_t row = 0; row < height; ++row)
            {
                // A row reaching past the last row's end would be outside the bytes the shape is known by.
                const std::optional<size_t> rowBytes = FastShapeRowBytes(shape.subspan(rowStart(row)), width);

                if (!rowBytes.has_value() || rowStart(row) + *rowBytes > extent.Size)
                {
                    Fatal(0, "MCVulkanRenderer: a fast shape's rows are out of order");
                }

                DecodeFastRow(shape.subspan(rowStart(row)), width, out.subspan(static_cast<size_t>(row) * width * 2));
            }
        });

    if (!found.has_value() || found->get().Measured.Height <= 0 || found->get().Measured.Width <= 0)
    {
        return;
    }

    _OverlayColours = found->get().Colors;
    const std::optional<AtlasPlace>& place = found->get().Place;

    if (!place)
    {
        NotSupported("FastShape larger than an atlas page");
        return;
    }

    // Shape columns LeftSkip.. are drawn from ClipX0 when the left is clipped, else from column 0 at StartX; Limit
    // of them a row.
    const int32_t left = command.LeftSkip > 0 ? command.ClipX0 : command.StartX;
    const int32_t column = command.LeftSkip > 0 ? command.LeftSkip : 0;
    const Quad at = {left, command.Top, left + command.Limit - 1, command.Top + command.EndRow - command.FirstRow - 1};
    const Quad from = {place->X + column, place->Y + command.FirstRow, 1, 1};
    uint32_t op = KindTexture;
    uint32_t before = 0;

    if (command.Table.has_value())
    {
        op |= TableBefore | SkipKeyAfterTable;
        before = TableRow(*command.Table);
    }
    else
    {
        op |= SkipRunKey;
    }

    if (command.Alpha)
    {
        op |= AlphaBlend;
    }

    // Port-only: an overlay the HD art pack has a frame of is shown from it, the original's draw keeping its indices; a
    // translucent one's frame holds its blended pixels too (MCHdArt::Frame::Blended), and the original draws nothing.
    // An opaque one's edges are smooth (KindHdSmooth), reaching a window pixel past it each way the pane allows.
    if (!found->get().HdKey.has_value() && MCHdArt::Active())
    {
        found->get().HdKey = MCHdArt::TerrainTileKey(shape.first(*size));
    }

    if (const std::shared_ptr<const MCHdArt::Frame> hd =
            found->get().HdKey.has_value() ? MCHdArt::FindOverlayByKey(*found->get().HdKey, width, height) : nullptr;
        hd != nullptr && hd->Blended == command.Alpha)
    {
        const HdEdges edges = hd->Blended ? HdEdges::Frame : HdEdges::Smooth;
        Quad frameAt = at;
        Quad frameFrom = {column, command.FirstRow, 1, 1};

        if (edges == HdEdges::Smooth && command.ClipX1 >= command.ClipX0 && command.ClipY1 >= command.ClipY0)
        {
            frameAt = {std::max(at[0] - 1, command.ClipX0), std::max(at[1] - 1, command.ClipY0),
                       std::min(at[2] + 1, command.ClipX1), std::min(at[3] + 1, command.ClipY1)};
            frameFrom = {column - (at[0] - frameAt[0]), command.FirstRow - (at[1] - frameAt[1]), 1, 1};
        }

        AddPaintedShadow(surface, *hd, at[0] - column, at[1] - command.FirstRow,
                         Quad{command.ClipX0, command.ClipY0, command.ClipX1, command.ClipY1});
        // A forest's index pass comes first, marking the sway, which its HD frame takes off its painted shadow; a
        // version 2 frame's folds it into its own draw (HdMarks::Folded), its index picture standing for the
        // original's pixels, through the overlay's table as the pass reads them (FoldFits).
        const uint32_t sways = command.Alpha ? 0u : SwaysOf(*hd);
        const bool folds = _FoldsIndexPasses && sways != 0 && hd->Marked &&
                           !MCRenderer::DrawingGroundFill().has_value() &&
                           FoldFits(at, frameAt, frameFrom, hd->OriginalWidth(), hd->OriginalHeight());

        if (sways != 0 && !folds)
        {
            Add(surface, SourceKind::Atlas, place->Page, at, from, op | IndexOnly | sways, 0, before, 0);
        }

        if (AddHd(surface, *hd, frameAt, frameFrom, command.Table, std::nullopt, HdColours::Corrected, edges,
                  folds ? HdMarks::Folded : HdMarks::None))
        {
            if (command.Alpha || sways != 0)
            {
                return;
            }

            op |= IndexOnly;
        }
    }

    Add(surface, SourceKind::Atlas, place->Page, at, from, op, 0, before, 0);
}

void MCVulkanRenderer::Tile(MCWindow& target, const MCTileCommand& command)
{
    const AuditScope audit(*this, "Tile", target, command.Tile);
    const uint16_t surface = SurfaceFor(target);

    // A terrain layer drew this pass's tiles from the mesh.
    if (static_cast<int32_t>(surface) == _TerrainLayerSurface)
    {
        if (_Audited.has_value())
        {
            _Audited->Sharp = HdTerrain();
        }

        return;
    }

    const std::span<const uint8_t> tile = command.Tile;
    const MCOptionalRef<DataImage> found = AtlasForData(
        tile, Seed(ImageKind::Tile, 0, 0), "a terrain tile",
        [&] { return Extent{TileOffset(tile, tile[2]), VfxTileWidth(tile), tile[2]}; },
        [&](std::span<uint8_t> out, const Extent& extent) { DecodeTile(tile, extent.Width, out); });

    if (!found.has_value() || found->get().Measured.Width == 0)
    {
        return;
    }

    const int32_t width = found->get().Measured.Width;
    const std::optional<AtlasPlace>& place = found->get().Place;

    if (!place)
    {
        NotSupported("Tile larger than an atlas page");
        return;
    }

    const int32_t lo = command.Unclipped ? command.Left : std::max(command.Left, command.Lo);
    const int32_t hi = command.Unclipped ? command.Left + width - 1 : std::min(command.Left + width - 1, command.Hi);
    const Quad at = {lo, command.Top, hi, command.Top + command.EndRow - command.FirstRow - 1};
    const Quad from = {place->X + lo - command.Left, place->Y + command.FirstRow, 1, 1};

    if (hi < lo)
    {
        return;
    }

    uint32_t op = KindTexture;
    uint32_t color = 0;
    uint32_t before = 0;

    if (command.Fill)
    {
        op |= UseColor;
        color = UnseenTileIndex;
    }
    else if (command.Table.has_value())
    {
        op |= TableBefore;
        before = TableRow(*command.Table);
    }

    Add(surface, SourceKind::Atlas, place->Page, at, from, op, color, before, 0);
}

void MCVulkanRenderer::Polygon(MCWindow& target, const MCPolygonCommand& command)
{
    const AuditScope audit(*this, "Polygon", target);

    if (command.Kind == MCPolygonKind::DitheredGouraud || command.Kind == MCPolygonKind::Illuminate)
    {
        NotSupported("Polygon (dithered)");
        return;
    }

    if (command.Vertices.empty())
    {
        return;
    }

    const uint16_t surface = SurfaceFor(target);
    SourceRef source;
    int32_t textureSize[2] = {0, 0};
    uint32_t op = KindFill;
    uint32_t color = 0;
    uint32_t before = 0;
    uint32_t after = 0;

    switch (command.Kind)
    {
        case MCPolygonKind::Flat:
        {
            color = ((static_cast<uint32_t>(command.Vertices[0].C) + 0x8000) >> 16) & 0xff;
            break;
        }
        case MCPolygonKind::Gouraud:
        {
            op = KindGouraud;
            break;
        }
        case MCPolygonKind::Translate:
        {
            op = KindFill | TableAfter;
            after = TableRow(*command.Table);
            break;
        }
        case MCPolygonKind::Map:
        {
            if (!command.Texture.has_value())
            {
                NotSupported("Polygon mapped from a window without pixels");
                return;
            }

            const MCWindow& texture = command.Texture->get();
            const std::optional<SourceRef> found = SourceFor(surface, texture);

            if (!found)
            {
                NotSupported("Polygon mapped from a window without pixels");
                return;
            }

            source = *found;
            textureSize[0] = texture.XMax + 1;
            textureSize[1] = texture.YMax + 1;
            op = KindTexelWalk;

            if ((command.MapFlags & VfxMapXlat) != 0)
            {
                op |= TableBefore;
                before = TableRow(*command.Table);
            }

            if ((command.MapFlags & VfxMapTransparent) != 0)
            {
                op |= SkipKeyAfterTable;
            }

            // Port-only: a picture the HD art pack has (a tactical or briefing map's) is shown from it at the output's
            // resolution, turned and scaled as the polygon maps it; the walk then writes the indices alone. A map read
            // through the lookaside table shows the original.
            if ((command.MapFlags & VfxMapXlat) == 0)
            {
                if (const std::shared_ptr<const MCHdArt::Frame> hd = HdPicture(texture);
                    hd != nullptr && AddHdMap(surface, *hd, command))
                {
                    op |= IndexOnly;
                }

                // Port-only: on a window shown larger, a picture the game draws (the fog of war) mapped with its key
                // transparent has its edges drawn smooth at the output's resolution, as a mech's shadow's are; the
                // walk then writes the indices alone.
                else if ((command.MapFlags & VfxMapTransparent) != 0 && ScaledHdArt(surface) &&
                         MCRenderer::FrameSurfaceOf(texture) != nullptr && AddSmoothMap(surface, source, command))
                {
                    op |= IndexOnly;
                }
            }
            break;
        }
        default:
            break;
    }

    // Port-only: on a window shown larger with HD art on, a flat or Gouraud polygon (a laser's beam) is drawn again at
    // the output's resolution with smooth edges (KindSmoothPolygon); the spans then write the indices alone.
    if ((command.Kind == MCPolygonKind::Flat || command.Kind == MCPolygonKind::Gouraud) && ScaledHdArt(surface) &&
        AddSmoothPolygon(surface, command))
    {
        op |= IndexOnly;
    }

    // The spans never share a pixel: they all read the target's copy taken before the polygon.
    bool join = false;
    MCPolygonSpans(command, _Spans,
                   [&](const MCSpan& span)
                   {
                       const Quad at = {span.X0, span.Y, span.X1, span.Y};
                       const Quad from = {0, 0, textureSize[0], textureSize[1]};

                       if (AddSpan(surface, source, at, from, op, color, before, after, span, join))
                       {
                           join = true;
                       }
                   });
}

namespace
{
    /// <summary>A textured polygon's vertex as the HD map takes it: its window position and its texel, in pixels.</summary>
    using MappedPoint = std::array<float, 4>;

    /// <summary>
    /// The affine map from window to texture positions that three of a textured polygon's vertices give (pixel centres to
    /// texel centres): u = m0 x + m1 y + m2, v = m3 x + m4 y + m5; none when they lie in a line.
    /// </summary>
    std::optional<std::array<float, 6>> TextureMapping(MappedPoint c0, MappedPoint c1, MappedPoint c2)
    {
        constexpr float Centre = 0.5f;
        constexpr float Flat = 1e-6f;

        for (MappedPoint& point : {std::ref(c0), std::ref(c1), std::ref(c2)})
        {
            std::ranges::for_each(point, [](float& value) { value += Centre; });
        }

        const float x1 = c1[0] - c0[0];
        const float y1 = c1[1] - c0[1];
        const float x2 = c2[0] - c0[0];
        const float y2 = c2[1] - c0[1];
        const float det = x1 * y2 - x2 * y1;

        if (std::abs(det) < Flat)
        {
            return std::nullopt;
        }

        // The texture's steps along the two sides, through the inverse of the window's.
        const float u1 = c1[2] - c0[2];
        const float v1 = c1[3] - c0[3];
        const float u2 = c2[2] - c0[2];
        const float v2 = c2[3] - c0[3];
        const float ux = (u1 * y2 - u2 * y1) / det;
        const float uy = (u2 * x1 - u1 * x2) / det;
        const float vx = (v1 * y2 - v2 * y1) / det;
        const float vy = (v2 * x1 - v1 * x2) / det;
        return std::array{ux, uy, c0[2] - ux * c0[0] - uy * c0[1], vx, vy, c0[3] - vx * c0[0] - vy * c0[1]};
    }
}

namespace
{
    /// <summary>
    /// The affine map from window to texture positions of a textured polygon: from its first two vertices and its last
    /// (a quad's corners 0, 1 and 3), their texels 16.16; none for fewer than three vertices, or ones in a line.
    /// </summary>
    std::optional<std::array<float, 6>> PolygonMapping(const MCPolygonCommand& command)
    {
        constexpr size_t Triangle = 3;
        constexpr float Fixed = 65536.0f;

        if (command.Vertices.size() < Triangle)
        {
            return std::nullopt;
        }

        const auto point = [&command](const MCScreenVertex& vertex)
        {
            return MappedPoint{static_cast<float>(command.OriginX + vertex.X),
                               static_cast<float>(command.OriginY + vertex.Y), static_cast<float>(vertex.U) / Fixed,
                               static_cast<float>(vertex.V) / Fixed};
        };

        return TextureMapping(point(command.Vertices[0]), point(command.Vertices[1]), point(command.Vertices.back()));
    }
}

bool MCVulkanRenderer::AddMapped(uint16_t surface, SourceKind source, uint32_t sourceIndex, uint32_t op, uint32_t color,
                                 const std::array<float, 6>& mapping, const MCPolygonCommand& command)
{
    // The vertices' bounding box, clipped to the pane (the game's mapped polygons are rectangles); the shader leaves out
    // what lies outside the texture.
    Quad at = {std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::max(),
               std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::min()};

    for (const MCScreenVertex& vertex : command.Vertices)
    {
        const int32_t x = command.OriginX + vertex.X;
        const int32_t y = command.OriginY + vertex.Y;
        at = {std::min(at[0], x), std::min(at[1], y), std::max(at[2], x), std::max(at[3], y)};
    }

    at = {std::max(at[0], command.OriginX), std::max(at[1], command.OriginY),
          std::min(at[2], command.OriginX + command.XMax), std::min(at[3], command.OriginY + command.YMax)};

    if (!Add(surface, source, sourceIndex, at, Quad{0, 0, 1, 1}, op, color, 0, 0))
    {
        return false;
    }

    // The map in span and walk.xy (floats), the texture's size in walk.zw.
    DrawFields& draw = _Run->Draws.back();
    std::ranges::transform(mapping, draw.begin() + 12, [](float value) { return std::bit_cast<int32_t>(value); });
    const MCWindow& texture = command.Texture->get();
    draw[18] = texture.XMax + 1;
    draw[19] = texture.YMax + 1;
    return true;
}

void MCVulkanRenderer::AddSunShadow(MCWindow& target, std::span<const uint8_t> table, int32_t shapeNum, int32_t left,
                                    int32_t top, bool mirrored, const std::optional<Quad>& clip)
{
    const MCSceneLights::MCLighting lighting = MCSceneLights::ShownLighting();
    const float up = lighting.SunShadowUp;

    if (GHdSunShadows == 0 || up == 0.0f)
    {
        return;
    }

    const std::span<const uint8_t> header = table.subspan(MCShapeOffset(table, shapeNum));
    const int32_t yMin = MCRead32(header, ShapeYMinAt);
    int32_t width = MCRead32(header, ShapeXMaxAt) - MCRead32(header, ShapeXMinAt) + 1;
    int32_t height = MCRead32(header, ShapeYMaxAt) - yMin + 1;
    std::shared_ptr<const MCHdArt::Frame> frame = HdShape(table, shapeNum, width, height);

    if (frame == nullptr)
    {
        return;
    }

    const auto foot = static_cast<float>(top - yMin);

    // A frame drawn as its in-between (a tree's, a building's, an effect's) or a mech's legs drawn as their turn middle
    // (HDTurns) cast what's drawn, where the draw places it (as Shape and ShapeBlit do: mirrored, its last column comes
    // first).
    if (const std::optional<HdInBetweenFrame> inBetween = HdInBetween(table, shapeNum); inBetween.has_value())
    {
        left = mirrored ? left + width - inBetween->Width + inBetween->FrameX : left - inBetween->FrameX;
        top -= inBetween->FrameY;
        width = inBetween->Width;
        height = inBetween->Height;
        frame = inBetween->Frame;
    }

    const std::optional<uint32_t> picture = HdPictureOf(*frame);

    if (!picture)
    {
        return;
    }

    // A point h window pixels above the foot (the hot spot's row) casts its shadow right * h right and up * h up of
    // it (down, for a sun beyond the camera's side); the draw maps each window point back to the frame's (a picture point, the frame's original pixels).
    const float right = lighting.SunShadowRight;
    const float x0 = static_cast<float>(left);
    const float y0 = static_cast<float>(top);
    const float step = mirrored ? -1.0f : 1.0f;
    const float firstColumn = mirrored ? x0 + static_cast<float>(width) : -x0;
    const std::array<float, 6> mapping = {step, step * right / up, firstColumn - step * right * foot / up,
                                          0.0f, 1.0f / up,         foot - foot / up - y0};

    // The shadow's bounds: the frame's corners cast.
    const auto [minX, minY, maxX, maxY] = MCSceneLights::CastShadowBox(
        x0, y0, x0 + static_cast<float>(width), y0 + static_cast<float>(height), foot, right, up);
    const Quad bounds = clip.value_or(Quad{0, 0, target.XMax, target.YMax});
    const Quad at = {std::max(static_cast<int32_t>(std::floor(minX)), bounds[0]),
                     std::max(static_cast<int32_t>(std::floor(minY)), bounds[1]),
                     std::min(static_cast<int32_t>(std::ceil(maxX)) - 1, bounds[2]),
                     std::min(static_cast<int32_t>(std::ceil(maxY)) - 1, bounds[3])};

    if (at[2] < at[0] || at[3] < at[1])
    {
        return;
    }

    AddMappedSunShadow(SurfaceFor(target), *frame, *picture, at, mapping, 0);
}

void MCVulkanRenderer::AddTurned(MCWindow& target, std::span<const uint8_t> table, int32_t shapeNum, int32_t left,
                                 int32_t top, bool mirrored, const std::optional<MCColorTable>& paint,
                                 const std::optional<Quad>& clip)
{
    const MCSpriteTurn& turn = *MCRenderer::DrawingTurn();
    const bool shadow = MCRenderer::DrawingSunShadow();
    const MCSceneLights::MCLighting lighting = MCSceneLights::ShownLighting();

    if (shadow && (GHdSunShadows == 0 || lighting.SunShadowUp == 0.0f))
    {
        return;
    }

    const std::span<const uint8_t> header = table.subspan(MCShapeOffset(table, shapeNum));
    const int32_t xMin = MCRead32(header, ShapeXMinAt);
    const int32_t yMin = MCRead32(header, ShapeYMinAt);
    const int32_t width = MCRead32(header, ShapeXMaxAt) - xMin + 1;
    const int32_t height = MCRead32(header, ShapeYMaxAt) - yMin + 1;
    const std::shared_ptr<const MCHdArt::Frame> frame = HdShape(table, shapeNum, width, height);
    const std::optional<uint32_t> picture = frame != nullptr ? HdPictureOf(*frame) : std::nullopt;

    if (!picture)
    {
        return;
    }

    // The point turned about (from the hot spot, mirrored with the frame), and the shadow's way from the frame: down to
    // the ground under it, then as far as a point that high casts, the frame taken as lying flat (ShadowThickness thick).
    constexpr float ShadowThickness = 2.0f;
    const auto x0 = static_cast<float>(left);
    const auto y0 = static_cast<float>(top);
    const float hotX = mirrored ? x0 + static_cast<float>(width + xMin) : x0 - static_cast<float>(xMin);
    const float pivotX = hotX + turn.PivotX;
    const float pivotY = y0 - static_cast<float>(yMin) + turn.PivotY;
    const float above = shadow ? turn.Lift + ShadowThickness : 0.0f;
    const float awayX = lighting.SunShadowRight * above;
    const float awayY = shadow ? turn.Lift - lighting.SunShadowUp * above : 0.0f;

    // Each window point turned back about the pivot to where it lay upright, then read from the frame's original pixels
    // (mirrored: its first column read at the right); the shadow's from the point it lies away from.
    const float c = std::cos(turn.Radians);
    const float s = std::sin(turn.Radians);
    const float step = mirrored ? -1.0f : 1.0f;
    const float firstColumn = mirrored ? x0 + static_cast<float>(width) : -x0;
    std::array<float, 6> mapping = {step * c, step * s, step * (pivotX - c * pivotX - s * pivotY) + firstColumn,
                                    -s,       c,        pivotY + s * pivotX - c * pivotY - y0};
    mapping[2] -= mapping[0] * awayX + mapping[1] * awayY;
    mapping[5] -= mapping[3] * awayX + mapping[4] * awayY;

    // Its bounds: the upright frame's corners turned (and moved away for the shadow).
    float minX = std::numeric_limits<float>::max();
    float minY = minX;
    float maxX = std::numeric_limits<float>::lowest();
    float maxY = maxX;

    for (const float x : {x0, x0 + static_cast<float>(width)})
    {
        for (const float y : {y0, y0 + static_cast<float>(height)})
        {
            const float turnedX = pivotX + c * (x - pivotX) - s * (y - pivotY) + awayX;
            const float turnedY = pivotY + s * (x - pivotX) + c * (y - pivotY) + awayY;
            minX = std::min(minX, turnedX);
            maxX = std::max(maxX, turnedX);
            minY = std::min(minY, turnedY);
            maxY = std::max(maxY, turnedY);
        }
    }

    const Quad bounds = clip.value_or(Quad{0, 0, target.XMax, target.YMax});
    const Quad at = {std::max(static_cast<int32_t>(std::floor(minX)), bounds[0]),
                     std::max(static_cast<int32_t>(std::floor(minY)), bounds[1]),
                     std::min(static_cast<int32_t>(std::ceil(maxX)), bounds[2]),
                     std::min(static_cast<int32_t>(std::ceil(maxY)), bounds[3])};

    if (at[2] < at[0] || at[3] < at[1])
    {
        return;
    }

    // A piece: its left, top, right and bottom, each past the last, in op.w's bytes (draw.pshader's HdMapPixel).
    uint32_t piece = 0;

    if (turn.Piece.has_value())
    {
        const std::array<uint8_t, 4>& part = *turn.Piece;
        piece = part[0] | static_cast<uint32_t>(part[1]) << 8 | (part[2] + 1u) << 16 | (part[3] + 1u) << 24;
    }

    const uint16_t surface = SurfaceFor(target);

    if (shadow)
    {
        AddMappedSunShadow(surface, *frame, *picture, at, mapping, 0, piece);
        return;
    }

    const uint32_t op =
        KindHdMap | AlphaBlend | (paint.has_value() ? TableBefore : 0u) | (frame->Blended ? HdLight : 0u);
    const uint32_t before = paint.has_value() ? TableRow(*paint) : 0u;

    if (Add(surface, SourceKind::Picture, *picture, at, Quad{0, 0, 1, 1}, op, static_cast<uint32_t>(frame->Scale),
            before, piece))
    {
        SetDrawMapping(*frame, mapping);
        ++_HdDrawn;
    }
}

void MCVulkanRenderer::AddPaintedShadow(uint16_t surface, const MCHdArt::Frame& frame, int32_t x, int32_t y,
                                        const Quad& clip)
{
    const std::array<float, 2> reach = MCSceneLights::PaintedShadowReach();

    if (!frame.PaintedShadow || (reach[0] <= 0.0f && reach[1] <= 0.0f))
    {
        return;
    }

    const std::optional<uint32_t> picture = HdPictureOf(frame);

    if (!picture)
    {
        return;
    }

    // The frame's bounds, reaching right and up as far as the shadow does.
    const auto right = static_cast<int32_t>(std::ceil(reach[0]));
    const auto up = static_cast<int32_t>(std::ceil(reach[1]));
    const Quad at = {std::max(x, clip[0]), std::max(y - up, clip[1]),
                     std::min(x + frame.OriginalWidth() - 1 + right, clip[2]),
                     std::min(y + frame.OriginalHeight() - 1, clip[3])};

    if (at[2] < at[0] || at[3] < at[1])
    {
        return;
    }

    // The reach in the frame's pixels, right and down, in 16ths: op.z's low and high halves (LengthenedShadowPixel).
    constexpr float Sixteenths = 16.0f;
    const auto half = [](float pixels)
    { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(pixels * Sixteenths)))); };
    const std::array<float, 6> mapping = {1.0f, 0.0f, static_cast<float>(-x), 0.0f, 1.0f, static_cast<float>(-y)};
    AddMappedSunShadow(surface, frame, *picture, at, mapping, half(reach[0]) | half(-reach[1]) << 16);
}

bool MCVulkanRenderer::AddMappedSunShadow(uint16_t surface, const MCHdArt::Frame& frame, uint32_t picture,
                                          const Quad& at, const std::array<float, 6>& mapping, uint32_t reach,
                                          uint32_t piece)
{
    if (!Add(surface, SourceKind::Picture, picture, at, Quad{0, 0, 1, 1}, KindHdMap | AlphaBlend | SunShadowDraw,
             static_cast<uint32_t>(frame.Scale), reach, piece))
    {
        return false;
    }

    SetDrawMapping(frame, mapping);
    ++_HdDrawn;
    return true;
}

void MCVulkanRenderer::SetDrawMapping(const MCHdArt::Frame& frame, const std::array<float, 6>& mapping)
{
    // The map in span and walk.xy (floats), the picture's size in walk.zw, as AddMapped lays them.
    DrawFields& draw = _Run->Draws.back();
    std::ranges::transform(mapping, draw.begin() + 12, [](float value) { return std::bit_cast<int32_t>(value); });
    draw[18] = frame.OriginalWidth();
    draw[19] = frame.OriginalHeight();
}

bool MCVulkanRenderer::AddHdMap(uint16_t surface, const MCHdArt::Frame& frame, const MCPolygonCommand& command)
{
    const std::optional<std::array<float, 6>> mapping = PolygonMapping(command);
    const std::optional<uint32_t> picture = mapping.has_value() ? HdPictureOf(frame) : std::nullopt;

    if (!picture)
    {
        return false;
    }

    // The colour field carries the frame's scale and the key (a transparent map's colour, 255).
    constexpr uint32_t Key = 255;
    const uint32_t color = static_cast<uint32_t>(frame.Scale) | Key << 8;
    const uint32_t keyed = (command.MapFlags & VfxMapTransparent) != 0 ? ColorKey : 0;

    if (AddMapped(surface, SourceKind::Picture, *picture, KindHdMap | AlphaBlend | keyed | HdAsMade, color, *mapping,
                  command))
    {
        ++_HdDrawn;
    }

    return true;
}

bool MCVulkanRenderer::AddSmoothPolygon(uint16_t surface, const MCPolygonCommand& command)
{
    constexpr size_t Segment = 2;
    constexpr size_t Triangle = 3;
    constexpr size_t MostCorners = 4;
    const size_t corners = command.Vertices.size();

    if (corners < Triangle || corners > MostCorners)
    {
        return false;
    }

    // A polygon one row high draws nothing (the walk's first check).
    if (std::ranges::all_of(command.Vertices,
                            [&command](const MCScreenVertex& vertex) { return vertex.Y == command.Vertices[0].Y; }))
    {
        return false;
    }

    const auto corner = [&command](size_t i)
    {
        const MCScreenVertex& vertex = command.Vertices[i % command.Vertices.size()];
        return std::array{command.OriginX + vertex.X, command.OriginY + vertex.Y};
    };

    // Each corner's turn: the sign of the cross product of the sides meeting there.
    std::array<int32_t, MostCorners> turns{};

    for (size_t i = 0; i < corners; ++i)
    {
        const auto a = corner(i + corners - 1);
        const auto b = corner(i);
        const auto c = corner(i + 1);
        const int64_t cross =
            static_cast<int64_t>(b[0] - a[0]) * (c[1] - b[1]) - static_cast<int64_t>(b[1] - a[1]) * (c[0] - b[0]);
        turns[i] = cross > 0 ? 1 : cross < 0 ? -1 : 0;
    }

    const auto turning = std::span(turns).first(corners);
    const auto left = static_cast<size_t>(std::ranges::count(turning, 1));
    const auto right = static_cast<size_t>(std::ranges::count(turning, -1));

    // Each corner's colour index, rounded as the walk starts a side from it (a flat polygon's all its fill's). Four
    // Gouraud corners needn't lie on a plane, so the shader steps them as the walk does: down the sides, then across.
    constexpr float Fixed = 65536.0f;
    constexpr float HalfIndex = 0.5f;
    constexpr uint32_t Round = 0x8000;
    const float flat =
        static_cast<float>(((static_cast<uint32_t>(command.Vertices[0].C) + Round) >> 16) & 0xff) + HalfIndex;

    // Adds the colour pass over the polygon's corners `drawn` (`count` of them): its edges smooth, `turn` the way round
    // its corners go. With `skipped` (a concave quad's half), the triangle without that corner: the quad's two sides
    // smooth, the diagonal hard (its pixels this half's when `owns`).
    const auto add = [&](std::span<const size_t> drawn, int32_t turn, std::optional<size_t> skipped, bool owns)
    {
        Quad at = {std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::max(),
                   std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::min()};

        for (size_t i = 0; i < drawn.size(); ++i)
        {
            if (skipped.has_value() && drawn[i] == *skipped)
            {
                continue;
            }

            const auto [x, y] = corner(drawn[i]);
            at = {std::min(at[0], x), std::min(at[1], y), std::max(at[2], x), std::max(at[3], y)};
        }

        at = {std::max(at[0], command.OriginX), std::max(at[1], command.OriginY),
              std::min(at[2], command.OriginX + command.XMax), std::min(at[3], command.OriginY + command.YMax)};

        if (!Add(surface, SourceKind::None, 0, at, std::nullopt, KindSmoothPolygon, 0, 0, 0))
        {
            return;
        }

        // The corners in source (x in the low 16 bits, y in the high), their colour indices in span, the corners'
        // count and turn in walk.xy, and a half's left-out corner (plus 1) and whether it owns the diagonal in walk.zw.
        DrawFields& draw = _Run->Draws.back();
        constexpr uint32_t LowHalf = 0xffff;
        constexpr int HalfShift = 16;

        for (size_t i = 0; i < MostCorners; ++i)
        {
            const size_t vertex = drawn[std::min(i, drawn.size() - 1)];
            const auto [x, y] = corner(vertex);
            draw[4 + i] =
                static_cast<int32_t>((static_cast<uint32_t>(x) & LowHalf) | (static_cast<uint32_t>(y) << HalfShift));
            const float index = command.Kind == MCPolygonKind::Flat
                                    ? flat
                                    : static_cast<float>(command.Vertices[vertex].C) / Fixed + HalfIndex;
            draw[12 + i] = std::bit_cast<int32_t>(index);
        }

        draw[16] = static_cast<int32_t>(drawn.size());
        draw[17] = turn;
        draw[18] = skipped.has_value() ? static_cast<int32_t>(*skipped) + 1 : 0;
        draw[19] = owns ? 1 : 0;
    };

    constexpr std::array<size_t, MostCorners> all = {0, 1, 2, 3};

    // Whether the walk fills the whole polygon: going round it, its corners go down from one top to one bottom and
    // back up (the walk stops at a side running upwards). A convex polygon's always do.
    const auto filledWhole = [&]
    {
        std::array<int32_t, MostCorners> steps{};
        size_t moves = 0;

        for (size_t i = 0; i < corners; ++i)
        {
            const int32_t dy = command.Vertices[(i + 1) % corners].Y - command.Vertices[i].Y;

            if (dy != 0)
            {
                steps[moves++] = dy > 0 ? 1 : -1;
            }
        }

        size_t changes = 0;

        for (size_t i = 0; i < moves; ++i)
        {
            changes += steps[i] != steps[(i + 1) % moves] ? 1 : 0;
        }

        constexpr size_t OneTopOneBottom = 2;
        return changes == OneTopOneBottom;
    };

    // Port-only: a polygon of no area (corners in a line, or a beam's sides on one point: a path out and back), which the
    // walk draws as lines of pixels (all of them when it fills the polygon whole): corners in a line as a line between
    // the two farthest apart, a path as its sides (each once). A line is the coverage of two sides along it, either way
    // round. (A crossed quad whose halves' areas cancel isn't a path, and is left to the original's pixels.)
    int64_t area = 0;

    for (size_t i = 0; i < corners; ++i)
    {
        const auto [ax, ay] = corner(i);
        const auto [bx, by] = corner(i + 1);
        area += static_cast<int64_t>(ax) * by - static_cast<int64_t>(bx) * ay;
    }

    if (area == 0)
    {
        if (!filledWhole())
        {
            return false;
        }

        const auto apart = [&corner](size_t a, size_t b)
        {
            const auto [ax, ay] = corner(a);
            const auto [bx, by] = corner(b);
            return static_cast<int64_t>(bx - ax) * (bx - ax) + static_cast<int64_t>(by - ay) * (by - ay);
        };

        if (left + right == 0)
        {
            std::array<size_t, Segment> ends = {0, 1};

            for (size_t a = 0; a < corners; ++a)
            {
                for (size_t b = a + 1; b < corners; ++b)
                {
                    if (apart(a, b) > apart(ends[0], ends[1]))
                    {
                        ends = {a, b};
                    }
                }
            }

            add(ends, 1, std::nullopt, false);
            return true;
        }

        // A path: each side's way back is a side too.
        const auto back = [&](size_t i)
        {
            for (size_t j = 0; j < corners; ++j)
            {
                if (corner(j) == corner(i + 1) && corner(j + 1) == corner(i))
                {
                    return true;
                }
            }

            return false;
        };

        for (size_t i = 0; i < corners; ++i)
        {
            if (apart(i, (i + 1) % corners) > 0 && !back(i))
            {
                return false;
            }
        }

        std::vector<std::array<size_t, Segment>> sides;

        for (size_t i = 0; i < corners; ++i)
        {
            const std::array<size_t, Segment> side = {i, (i + 1) % corners};
            const auto same = [&](const std::array<size_t, Segment>& other)
            {
                return (corner(other[0]) == corner(side[0]) && corner(other[1]) == corner(side[1])) ||
                       (corner(other[0]) == corner(side[1]) && corner(other[1]) == corner(side[0]));
            };

            if (apart(side[0], side[1]) > 0 && std::ranges::none_of(sides, same))
            {
                sides.push_back(side);
                add(side, 1, std::nullopt, false);
            }
        }

        return true;
    }

    // Convex, one way round (the coverage is the nearest edge's distance); the turn's sign goes to the shader.
    if (left == 0 || right == 0)
    {
        add(std::span(all).first(corners), left > 0 ? 1 : -1, std::nullopt, false);
        return true;
    }

    // Port-only: a quad with one corner turned in (a thin beam's rounding) that the walk fills whole is drawn as the
    // two triangles either side of the diagonal from that corner.
    if (corners != MostCorners || std::min(left, right) != 1 || left + right != MostCorners || !filledWhole())
    {
        return false;
    }

    const int32_t turn = left > right ? 1 : -1;
    const auto in = static_cast<size_t>(std::ranges::find(turning, -turn) - turning.begin());
    add(all, turn, (in + 1) % MostCorners, true);
    add(all, turn, (in + MostCorners - 1) % MostCorners, false);
    return true;
}

bool MCVulkanRenderer::AddSmoothMap(uint16_t surface, SourceRef source, const MCPolygonCommand& command)
{
    const std::optional<std::array<float, 6>> mapping = PolygonMapping(command);

    if (!mapping)
    {
        return false;
    }

    AddMapped(surface, source.Kind, source.Index, KindSmoothMap | AlphaBlend, 0, *mapping, command);
    return true;
}

void MCVulkanRenderer::MapQuad(MCWindow& target, const MCMapQuadCommand& command)
{
    const AuditScope audit(*this, "MapQuad", target);
    const uint16_t surface = SurfaceFor(target);
    const MCWindow& texture = command.Texture.get();
    const std::optional<SourceRef> source = SourceFor(surface, texture);

    if (!source)
    {
        NotSupported("MapQuad from a window without pixels");
        return;
    }

    const Quad from = {0, 0, texture.XMax + 1, texture.YMax + 1};
    bool join = false;
    MCMapQuadSpans(command, _Spans,
                   [&](const MCSpan& span)
                   {
                       const Quad at = {span.X0, span.Y, span.X1, span.Y};

                       if (AddSpan(surface, *source, at, from, KindTexelWalk | SkipKeyAfterTable, 0, 0, 0, span, join))
                       {
                           join = true;
                       }
                   });
}

void MCVulkanRenderer::Line(MCWindow& target, const MCLineCommand& command)
{
    const AuditScope audit(*this, "Line", target);
    const uint16_t surface = SurfaceFor(target);
    uint32_t op = KindFill;
    uint32_t after = 0;

    if (command.Table.has_value())
    {
        op |= TableAfter;
        after = TableRow(*command.Table);
    }

    // Port-only: a line of one colour shown at the output's resolution: its pixels write their indices alone, and its
    // colour is drawn along it smooth (KindSmoothLine).
    const bool smooth = !command.Table.has_value() && ScaledHdArt(surface);

    if (smooth)
    {
        op |= IndexOnly;
    }

    // The pixels in runs along a row (a line never comes back to a pixel).
    bool join = false;
    bool open = false;
    std::optional<std::array<int32_t, 2>> first;
    std::array<int32_t, 2> last{};
    int32_t runY = 0;
    int32_t runX0 = 0;
    int32_t runX1 = 0;
    const auto flush = [&]
    {
        if (open)
        {
            const Quad at = {runX0, runY, runX1, runY};

            if (Add(surface, SourceKind::None, 0, at, std::nullopt, op, command.Color, 0, after, join))
            {
                join = true;
            }
        }
    };

    MCLinePixels(command,
                 [&](int32_t x, int32_t y)
                 {
                     if (!first.has_value())
                     {
                         first = std::array{x, y};
                     }

                     last = {x, y};

                     if (open && y == runY && (x == runX1 + 1 || x == runX0 - 1))
                     {
                         runX0 = std::min(runX0, x);
                         runX1 = std::max(runX1, x);
                         return;
                     }

                     flush();
                     open = true;
                     runY = y;
                     runX0 = x;
                     runX1 = x;
                 });
    flush();

    if (smooth && first.has_value())
    {
        // Out past its ends' pixels' centres by half its width and its edge's ramp (a pixel for the original's).
        const auto reach = static_cast<int32_t>(std::ceil(std::max(command.Width, 1.0f) / 2.0f + 0.5f));
        const Quad at = {std::min((*first)[0], last[0]) - reach, std::min((*first)[1], last[1]) - reach,
                         std::max((*first)[0], last[0]) + reach, std::max((*first)[1], last[1]) + reach};

        if (Add(surface, SourceKind::None, 0, at, std::nullopt, KindSmoothLine, command.Color, 0, 0))
        {
            DrawFields& draw = _Run->Draws.back();
            std::ranges::copy(std::array{(*first)[0], (*first)[1], last[0], last[1]}, draw.begin() + 12);

            // A wider line's half width (shaders/draw.pshader's SmoothShapePixel); 0, the original's, as before.
            if (command.Width != 1.0f)
            {
                draw[17] = std::bit_cast<int32_t>(command.Width / 2.0f);
            }
        }
    }
}

void MCVulkanRenderer::Ellipse(MCWindow& target, const MCEllipseCommand& command)
{
    const AuditScope audit(*this, "Ellipse", target);
    const uint16_t surface = SurfaceFor(target);
    uint32_t op = KindFill;

    if (command.Alpha)
    {
        op |= AlphaBlend;
    }

    // Port-only: an opaque ellipse shown at the output's resolution: its pixels write their indices alone, and its
    // colour is drawn smooth (KindSmoothEllipse).
    const bool smooth = !command.Alpha && ScaledHdArt(surface);

    if (smooth)
    {
        op |= IndexOnly;
    }

    // Each pixel once (MCEllipseRuns), so the runs can share the target's copy. Port-only (Redux HD): drawn as the
    // fewest rectangles that cover their pixels each once (MCRunRects), a dot's five rows three draws, a ring's points
    // on a side one: a draw costs far more than its pixels, and a fill's pixel doesn't depend on its draw's rectangle.
    _EllipseRuns.clear();
    MCEllipseRuns(command, [&](int32_t y, int32_t x0, int32_t x1) { _EllipseRuns.push_back({y, x0, x1}); });

    if (!MCRunRects(_EllipseRuns, _EllipseRects))
    {
        // Runs that share a pixel (none of MCEllipseRuns') are drawn as they are: of one colour, in any order.
        std::ranges::transform(_EllipseRuns, std::back_inserter(_EllipseRects),
                               [](const MCPixelRun& run) { return Quad{run.X0, run.Y, run.X1, run.Y}; });
    }

    bool join = false;

    for (const Quad& at : _EllipseRects)
    {
        if (Add(surface, SourceKind::None, 0, at, std::nullopt, op, command.Color, 0, 0, join))
        {
            join = true;
        }
    }

    if (smooth)
    {
        const Quad at = {std::max(command.CenterX - command.Width - 1, command.Clip.X0),
                         std::max(command.CenterY - command.Height - 1, command.Clip.Y0),
                         std::min(command.CenterX + command.Width + 1, command.Clip.X1),
                         std::min(command.CenterY + command.Height + 1, command.Clip.Y1)};

        if (at[2] >= at[0] && at[3] >= at[1] &&
            Add(surface, SourceKind::None, 0, at, std::nullopt, KindSmoothEllipse, command.Color, 0, 0))
        {
            DrawFields& draw = _Run->Draws.back();
            std::ranges::copy(std::array{command.CenterX, command.CenterY, command.Width, command.Height},
                              draw.begin() + 12);
            draw[16] = command.Fill ? 1 : 0;
        }
    }
}

void MCVulkanRenderer::Shadow(MCWindow& target, const MCShadowCommand& command)
{
    const AuditScope audit(*this, "Shadow", target);
    const uint16_t surface = SurfaceFor(target);
    // The band's box: its ends and their widths (a ground width down the screen Aspect of one across).
    const float across = std::max(command.Width0, command.Width1);
    const float down = across * command.Aspect;
    const Quad at = {static_cast<int32_t>(std::floor(std::min(command.X0, command.X1) - across)),
                     static_cast<int32_t>(std::floor(std::min(command.Y0, command.Y1) - down)),
                     static_cast<int32_t>(std::ceil(std::max(command.X0, command.X1) + across)),
                     static_cast<int32_t>(std::ceil(std::max(command.Y0, command.Y1) + down))};

    if (Add(surface, SourceKind::None, 0, at, std::nullopt, KindShadow, 0, 0, 0))
    {
        DrawFields& draw = _Run->Draws.back();
        std::ranges::transform(std::array{command.X0, command.Y0, command.X1, command.Y1, command.Width0,
                                          command.Width1, command.Strength, command.Aspect},
                               draw.begin() + 12, [](float value) { return std::bit_cast<int32_t>(value); });
    }
}

void MCVulkanRenderer::Particle(MCWindow& target, const MCParticleCommand& command)
{
    const AuditScope audit(*this, "Particle", target);
    AddParticle(SurfaceFor(target), command);
}

void MCVulkanRenderer::Particles(MCWindow& target, std::span<const MCParticleCommand> commands)
{
    if (commands.empty())
    {
        return;
    }

    const uint16_t surface = SurfaceFor(target);

    for (const MCParticleCommand& command : commands)
    {
        const AuditScope audit(*this, "Particle", target);
        AddParticle(surface, command);
    }
}

void MCVulkanRenderer::AddParticle(uint16_t surface, const MCParticleCommand& command)
{
    // Its box: its ends and its edge (a ring's outer one), and a pixel for the smooth edge.
    const float across = command.Radius + std::max(command.Ring, 0.0f) + 1.0f;
    const float down = across * command.Aspect + 1.0f;
    const Quad at = {static_cast<int32_t>(std::floor(std::min(command.X0, command.X1) - across)),
                     static_cast<int32_t>(std::floor(std::min(command.Y0, command.Y1) - down)),
                     static_cast<int32_t>(std::ceil(std::max(command.X0, command.X1) + across)),
                     static_cast<int32_t>(std::ceil(std::max(command.Y0, command.Y1) + down))};
    const uint32_t color = static_cast<uint32_t>(command.Red) | static_cast<uint32_t>(command.Green) << 8 |
                           static_cast<uint32_t>(command.Blue) << 16 | static_cast<uint32_t>(command.Alpha) << 24;

    if (Add(surface, SourceKind::None, 0, at, std::nullopt, KindSmoothEllipse | ParticleDraw, color, 0, 0))
    {
        DrawFields& draw = _Run->Draws.back();
        std::ranges::transform(std::array{command.X0, command.Y0, command.X1, command.Y1, command.Radius,
                                          command.Aspect, command.Softness, command.Ring},
                               draw.begin() + 12, [](float value) { return std::bit_cast<int32_t>(value); });
        // Its style and a raindrop's tip in the source's slots, which a particle has none of; the light it caught in
        // the op's (its table's, which it has none of either).
        draw[4] = static_cast<int32_t>(command.Style);
        draw[5] = std::bit_cast<int32_t>(command.Tip);
        draw[10] = static_cast<int32_t>(command.Glint);

        // Port-only (HD weather): the surface's passes this frame draw into its glints (draw.pshader's CaughtLight).
        if (command.Glint != 0)
        {
            _Surfaces[surface].CatchesLight = true;
        }
    }
}

void MCVulkanRenderer::StatusBar(MCWindow& target, const MCStatusBarCommand& command)
{
    const AuditScope audit(*this, "StatusBar", target);
    // The AlphaTable row status-bar frames are darkened through (0x008011d0 in MCX.EXE).
    constexpr int32_t StatusFrameAlpha = 0x108;
    const uint16_t surface = SurfaceFor(target);
    // The frame and the bar are the alpha colours whose AlphaTable rows the software renderer maps them through.
    const auto frame = static_cast<uint32_t>(StatusFrameAlpha);
    const auto fill = static_cast<uint32_t>(command.AlphaColor);
    const MCRect& box = command.Box;
    const int32_t width = box.X1 - box.X0;
    const auto blends = [](uint32_t color) { return color < SpecialColor.size() && SpecialColor[color] != 0; };

    // Port-only: on a surface shown at the output's resolution with HD art on, a bar that blends (an opaque colour
    // writes indices) is drawn there (KindSmoothBar): its fill ends where the game measured it, inside its last pixel;
    // its frame, on whole pixels, as before.
    const bool smooth = ScaledHdArt(surface) && blends(frame) && blends(fill);
    const uint32_t op = (smooth ? KindSmoothBar : KindFill) | AlphaBlend | GivenAlpha;

    // The frame's top and bottom rows (the pixels between the corners), then the body rows: their left and right
    // pixels through the frame's table, then the bar through the fill's. A pixel the bar shares with the right
    // edge is mapped by both, in that order (each part reads the pixels the one before left). A smooth part ends at
    // window x right (exclusive).
    bool join = false;
    const auto add = [&](int32_t x0, int32_t y0, int32_t x1, int32_t y1, uint32_t table, bool joins,
                         std::optional<float> right = std::nullopt)
    {
        const Quad at = {x0, y0, x1, y1};

        if (Add(surface, SourceKind::None, 0, at, std::nullopt, op, 0, 0, table, joins && join))
        {
            join = true;

            if (smooth)
            {
                _Run->Draws.back()[12] = std::bit_cast<int32_t>(right.value_or(static_cast<float>(x1 + 1)));
            }
        }
    };

    for (const int32_t row : {command.FrameTop, command.FrameBottom})
    {
        // A box of one row has the same frame row twice; it is mapped once.
        if (row >= box.Y0 && row <= box.Y1)
        {
            add(box.X0 + 1, row, box.X0 + width - 1, row, frame, true);
        }

        if (command.FrameTop == command.FrameBottom)
        {
            break;
        }
    }

    // The body rows: the box's rows less the frame rows, in up to three runs.
    std::vector<std::pair<int32_t, int32_t>> body;
    int32_t first = box.Y0;

    for (int32_t y = box.Y0; y <= box.Y1 + 1; ++y)
    {
        if (y > box.Y1 || y == command.FrameTop || y == command.FrameBottom)
        {
            if (y > first)
            {
                body.emplace_back(first, y - 1);
            }

            first = y + 1;
        }
    }

    for (const auto& [y0, y1] : body)
    {
        add(box.X0, y0, box.X0, y1, frame, true);
        // A box one pixel wide maps its one pixel twice.
        add(box.X0 + width, y0, box.X0 + width, y1, frame, width != 0);
    }

    if (command.BarLength != 0)
    {
        // The fill covers its length plus one pixels from the frame's left column on, so it ends (exclusive) two
        // pixels past that column plus its length: the measured length reaches into the pixel past the rounded one's.
        const float right =
            static_cast<float>(box.X0 + 2) + (smooth ? command.FillLength : static_cast<float>(command.BarLength));
        const int32_t last = static_cast<int32_t>(std::ceil(right)) - 1;

        for (const auto& [y0, y1] : body)
        {
            add(box.X0 + 1, y0, last, y1, fill, false, right);
        }
    }
}

void MCVulkanRenderer::Glyph(MCWindow& target, const MCGlyphCommand& command)
{
    const AuditScope audit(*this, "Glyph", target, command.Font, command.Character);
    const uint16_t surface = SurfaceFor(target);
    const std::span<const uint8_t> font = command.Font;
    const auto glyphAt = static_cast<uint32_t>(MCRead32(font, 0x10 + static_cast<size_t>(command.Character) * 4));
    const int32_t pitch = MCRead32(font, glyphAt);
    const std::span<const uint8_t> source =
        font.subspan(glyphAt + GlyphPixelsAt +
                     static_cast<size_t>(static_cast<intptr_t>(command.SourceY) * pitch + command.SourceX));
    const int32_t columns = command.Columns;
    const int32_t rows = command.Rows;

    if (columns <= 0 || rows <= 0)
    {
        return;
    }

    // The rows lie a pitch apart: the bytes from the first row's start to the last row's end (the pitch in the seed).
    const size_t size = static_cast<size_t>(rows - 1) * static_cast<size_t>(pitch) + static_cast<size_t>(columns);
    const MCOptionalRef<DataImage> found = AtlasForData(
        source, Seed(ImageKind::Glyph, columns, rows), "a font", [&] { return Extent{size, columns, rows}; },
        [&](std::span<uint8_t> out, const Extent&)
        {
            for (int32_t row = 0; row < rows; ++row)
            {
                for (int32_t i = 0; i < columns; ++i)
                {
                    out[(row * columns + i) * 2] = source[row * pitch + i];
                    out[(row * columns + i) * 2 + 1] = 1;
                }
            }
        });

    if (!found.has_value())
    {
        return;
    }

    const std::optional<AtlasPlace>& place = found->get().Place;

    if (!place)
    {
        NotSupported("Glyph larger than an atlas page");
        return;
    }

    const Quad at = {command.X, command.Y, command.X + columns - 1, command.Y + rows - 1};
    const Quad from = {place->X, place->Y, 1, 1};
    uint32_t op = KindTexture;
    uint32_t before = 0;

    if (command.Table.has_value())
    {
        op |= TableBefore | SkipKeyAfterTable;
        before = TableRow(*command.Table);

        // Port-only: on a sharp screen, the text is shown from its glyphs redrawn sharp (whole, the drawn part shown);
        // the original's draw keeps the indices.
        if (SharpScreenSurface(surface))
        {
            if (const std::optional<MCSharpPictures::MCFontGlyph> glyph =
                    MCSharpPictures::FontGlyph(font, command.Character);
                glyph.has_value() && AddSharpGlyph(surface, font, glyph->Pixels, glyph->Pitch, glyph->Height, at,
                                                   command.SourceX, command.SourceY, *command.Table))
            {
                op |= IndexOnly;
            }
        }
    }

    Add(surface, SourceKind::Atlas, place->Page, at, from, op, 0, before, 0);
}

// The terrain ---------------------------------------------------------------------------------------------------------

/// <summary>
/// Port-only: the ground's upload (hundreds of megabytes with HD art). Staged with a frame's uploads, it took that
/// much twice (the staging, then the transfer buffer) and kept both for the session. Here its bytes are written straight
/// into the upload slots (SPEC-memory.md), a lease (GroundLeaseBytes, less of few slots) at a time, each sent up on a command buffer of its
/// own as it fills (the GPU runs them before the frame being recorded), its slots free again once the GPU has copied it.
/// At a load it waits for slots as the copies sent before run (the load's wait; never for leases not yet sent, which
/// only this thread sends); inside a frame (the mesh's cells again
/// in play) it never waits, going past the slots when none are free. A span it gives is written in full before the next
/// is asked for, and only written (transfer memory is write-combined: reading it back is slow).
/// </summary>
class MCVulkanRenderer::ChunkedUpload
{
public:
    ChunkedUpload(std::shared_ptr<SDL_GPUDevice> device, std::shared_ptr<MCUploadSlots> slots, bool waits)
        : _LeaseBytes(LeaseBytesFor(MCOptionalOf(std::shared_ptr<const MCUploadSlots>(slots))))
        , _Batch(std::move(device), std::move(slots), MCUploadSlots::MCKind::Ground)
        , _Waits(waits)
    {
    }

    ChunkedUpload(const ChunkedUpload&) = delete;
    ChunkedUpload& operator=(const ChunkedUpload&) = delete;

    /// <summary>
    /// Where to write the bytes of an upload into a rectangle of <paramref name="texture"/>, <paramref name="width"/>
    /// x <paramref name="height"/> at (<paramref name="x"/>, <paramref name="y"/>), rows <paramref name="width"/>
    /// apart; or why there's nowhere.
    /// </summary>
    std::expected<std::span<uint8_t>, std::string> Texture(std::shared_ptr<SDL_GPUTexture> texture, uint32_t x,
                                                           uint32_t y, uint32_t width, uint32_t height,
                                                           uint32_t bytesPerPixel)
    {
        Region region;
        region.Texture = std::move(texture);
        region.X = x;
        region.Y = y;
        region.Width = width;
        region.Height = height;
        return Place(std::move(region), static_cast<size_t>(width) * height * bytesPerPixel);
    }

    /// <summary>Where to write the <paramref name="size"/> bytes of an upload into <paramref name="buffer"/>.</summary>
    std::expected<std::span<uint8_t>, std::string> Buffer(std::shared_ptr<SDL_GPUBuffer> buffer, uint32_t size)
    {
        Region region;
        region.Buffer = std::move(buffer);
        return Place(std::move(region), size);
    }

    /// <summary>Sends up what's written since the last lease went.</summary>
    std::expected<void, std::string> Finish() { return Send(); }

private:
    /// <summary>An upload in the lease being written: into a texture's rectangle, or into a buffer.</summary>
    struct Region
    {
        std::shared_ptr<SDL_GPUTexture> Texture;
        std::shared_ptr<SDL_GPUBuffer> Buffer;
        uint32_t X = 0;
        uint32_t Y = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        SDL_GPUTransferBuffer* From = nullptr;
        uint32_t Offset = 0;
        uint32_t Size = 0;
    };

    /// <summary>
    /// A lease's bytes: GroundLeaseBytes, or a quarter of what the ground may hold of fewer slots (several in flight as
    /// the GPU copies them).
    /// </summary>
    static size_t LeaseBytesFor(MCOptionalRef<const MCUploadSlots> slots)
    {
        constexpr size_t LeasesInFlight = 4;
        const size_t most = slots.has_value() ? slots->get().MostFor(MCUploadSlots::MCKind::Ground) : 0;
        return std::clamp(most * MCUploadSlots::SlotBytes / LeasesInFlight, MCUploadSlots::SlotBytes, GroundLeaseBytes);
    }

    /// <summary>
    /// Room for <paramref name="size"/> bytes of <paramref name="region"/> (in the next lease, once what's written goes
    /// up, when they'd take this one past its bytes).
    /// </summary>
    std::expected<std::span<uint8_t>, std::string> Place(Region region, size_t size)
    {
        if (!_Regions.empty() && _Batch.StagedBytes() + size > _LeaseBytes)
        {
            if (auto sent = Send(); !sent)
            {
                return std::unexpected(sent.error());
            }
        }

        const MCUploadBatch::MCStaged staged = _Batch.Stage(size, _LeaseBytes, _Waits);

        if (staged.Buffer == nullptr)
        {
            return std::unexpected(std::format("the ground's upload of {} bytes has nowhere to go", size));
        }

        region.From = staged.Buffer;
        region.Offset = staged.Offset;
        region.Size = static_cast<uint32_t>(size);
        _Regions.push_back(std::move(region));
        return staged.Bytes;
    }

    /// <summary>Sends what's written up, on a command buffer of its own.</summary>
    std::expected<void, std::string> Send()
    {
        if (_Regions.empty())
        {
            return {};
        }

        auto sent = _Batch.Submit(
            [&](SDL_GPUCopyPass& pass)
            {
                for (const Region& region : _Regions)
                {
                    if (region.Texture != nullptr)
                    {
                        UploadRectangle(pass, *region.From, region.Offset, region.Width, *region.Texture, region.X,
                                        region.Y, region.Width, region.Height);
                    }
                    else
                    {
                        SDL_GPUTransferBufferLocation source{region.From, region.Offset};
                        SDL_GPUBufferRegion destination{region.Buffer.get(), 0, region.Size};
                        SDL_UploadToGPUBuffer(&pass, &source, &destination, false);
                    }
                }
            });

        _Regions.clear();
        return sent;
    }

    size_t _LeaseBytes = GroundLeaseBytes;
    MCUploadBatch _Batch;
    /// <summary>Whether it waits for slots (at a load), else goes past them (inside a frame).</summary>
    bool _Waits = false;
    std::vector<Region> _Regions;
};

std::expected<void, std::string> MCVulkanRenderer::PrepareTerrain(const MCTerrainMesh& mesh)
{
    if (_TerrainMesh.Version == mesh.Version && _TerrainMesh.HdPack == HdPackInUse() &&
        _TerrainMesh.Relief == ReliefMapsInUse())
    {
        return {};
    }

    return UploadTerrainMesh(mesh);
}

size_t MCVulkanRenderer::PrepareHdPictures(std::span<const std::shared_ptr<const MCHdArt::Frame>> frames)
{
    return static_cast<size_t>(std::ranges::count_if(frames, [this](const std::shared_ptr<const MCHdArt::Frame>& frame)
                                                     { return frame != nullptr && HdPictureOf(*frame).has_value(); }));
}

std::expected<void, std::string> MCVulkanRenderer::TerrainLayer(MCWindow& target, const MCTerrainFrame& frame)
{
    if (!frame.Mesh.has_value() || frame.Mesh->get().Cols <= 0 || frame.Mesh->get().Rows <= 0)
    {
        return std::unexpected("the terrain layer has no mesh");
    }

    // The haze reads the fog of war's flags on the GPU.
    if (!frame.Fog.has_value() || MCRenderer::FrameSurfaceOf(frame.Fog->get()) == nullptr)
    {
        return std::unexpected("the fog of war isn't a frame surface");
    }

    const MCTerrainMesh& mesh = frame.Mesh->get();
    const uint16_t surface = SurfaceFor(target);
    const uint16_t fog = SurfaceFor(frame.Fog->get());

    if (auto uploaded = PrepareTerrain(mesh); !uploaded)
    {
        return uploaded;
    }

    if (!_TerrainMesh.Usable)
    {
        return std::unexpected("the terrain mesh isn't on the GPU");
    }

    TerrainDraw draw;
    draw.FogIndex = fog;
    draw.Frame = frame;
    draw.Frame.Mesh.reset();
    draw.Frame.Fog.reset();
    draw.Frame.Haze = {};

    // Port-only: the frame's first terrain layer on the surface places its drawn grid (MCDrawnGrid) at the window
    // point of map vertex (0, 0).
    Surface& drawn = _Surfaces[surface];

    if (!drawn.GridPlaced)
    {
        drawn.GridOrigin = std::array{frame.PaneX + frame.OriginX, frame.PaneY + frame.OriginY};
        drawn.GridFraction = frame.OriginFraction;
        drawn.GridPlaced = true;
    }

    // The pane's clip, within the surface.
    draw.Frame.Clip = MCRect{std::max(frame.Clip.X0, 0), std::max(frame.Clip.Y0, 0),
                             std::min(frame.Clip.X1, static_cast<int32_t>(drawn.RecordedWidth) - 1),
                             std::min(frame.Clip.Y1, static_cast<int32_t>(drawn.RecordedHeight) - 1)};

    _MirrorHaze.clear();

    if (!frame.AllFilled)
    {
        for (size_t i = 0; i < 3; ++i)
        {
            draw.HazeRows[i] = frame.Haze[i].has_value() ? TableRow(*frame.Haze[i]) : 0;

            if (frame.Haze[i].has_value())
            {
                std::ranges::copy(*frame.Haze[i], _MirrorHaze.emplace_back().begin());
            }
        }
    }

    // The mesh's cells the grid covers (terrain.vshader launches an instance each).
    const int32_t firstRow = std::max(frame.FirstRow, _TerrainMesh.FirstRow);
    const int32_t lastRow = std::min(frame.LastRow, _TerrainMesh.FirstRow + _TerrainMesh.Rows - 1);
    const int32_t firstCol = std::max(frame.FirstCol, _TerrainMesh.FirstCol);
    const int32_t lastCol = std::min(frame.LastCol, _TerrainMesh.FirstCol + _TerrainMesh.Cols - 1);

    if (lastRow >= firstRow && lastCol >= firstCol && !Empty(draw.Frame.Clip) && !MCRenderer::Rehearsing())
    {
        draw.CellCount = static_cast<uint32_t>((lastRow - firstRow + 1) * (lastCol - firstCol + 1));
        Record record;
        record.SurfaceIndex = surface;
        record.TerrainDraw = static_cast<int32_t>(_Run->TerrainDraws.size());
        record.Writes = draw.Frame.Clip;
        _Run->TerrainDraws.push_back(draw);
        _Run->Records.push_back(record);
    }

    _TerrainLayerSurface = surface;
    ++_TerrainLayersDrawn;
    return {};
}

void MCVulkanRenderer::EndTerrainLayer(MCWindow& /*target*/)
{
    _TerrainLayerSurface = -1;
}

void MCVulkanRenderer::ReleaseTerrainMesh()
{
    // A frame running reads the mesh.
    WaitForRunning();
    Release(_TerrainMesh.Atlas);
    Release(_TerrainMesh.HdAtlas);
    Release(_TerrainMesh.HdAtlas2);
    Release(_TerrainMesh.ReliefAtlas);
    Release(_TerrainMesh.ReliefAtlas2);
    _TerrainMesh = TerrainMeshState{};
}

std::expected<void, std::string> MCVulkanRenderer::UploadTerrainMesh(const MCTerrainMesh& mesh)
{
    if (mesh.CellTiles.size() != static_cast<size_t>(mesh.Cols) * mesh.Rows ||
        mesh.CellElevations.size() != mesh.CellTiles.size() || mesh.CellBlocked.size() != mesh.CellTiles.size() ||
        mesh.CellBlockedRound.size() != mesh.CellTiles.size())
    {
        return std::unexpected(std::format("the terrain mesh's {}x{} cells come with {} tiles, {} elevations, {} "
                                           "blocked counts and {} neighbours' counts",
                                           mesh.Cols, mesh.Rows, mesh.CellTiles.size(), mesh.CellElevations.size(),
                                           mesh.CellBlocked.size(), mesh.CellBlockedRound.size()));
    }

    // Port-only: a frame running reads the mesh, and the uploads go up on command buffers of their own, after its.
    WaitForRunning();

    // The mesh's place and cells, and which upload it is (the kept ground's drawn from one).
    const auto placeMesh = [&]
    {
        _TerrainMesh.Version = mesh.Version;
        _TerrainMesh.Upload = ++_TerrainUploads;
        _TerrainMesh.FirstRow = mesh.FirstRow;
        _TerrainMesh.FirstCol = mesh.FirstCol;
        _TerrainMesh.Cols = mesh.Cols;
        _TerrainMesh.Rows = mesh.Rows;
        _TerrainMesh.CellTiles = mesh.CellTiles;
        _TerrainMesh.CellElevations = mesh.CellElevations;
    };

    // Port-only: a mesh of the tiles already up, from the same pack and relief maps (the map's heights changed: its
    // off-map ground is raised on the first turn, after the mission's load put the ground up), keeps them, its images
    // too; only its cells go up.
    if (_TerrainMesh.Usable && _TerrainMesh.HdPack == HdPackInUse() && _TerrainMesh.Relief == ReliefMapsInUse() &&
        _TerrainMesh.Tiles == mesh.Tiles)
    {
        placeMesh();
        ChunkedUpload upload(_Device, _Slots, !_Recording);

        if (auto sent = UploadTerrainCells(upload, mesh); !sent)
        {
            _TerrainMesh.Usable = false;
            return sent;
        }

        return upload.Finish();
    }

    ++_TerrainTileUploads;
    ReleaseTerrainMesh();
    placeMesh();
    _TerrainMesh.Shapes.resize(mesh.Tiles.size());
    _TerrainMesh.HdPack = HdPackInUse();

    // The tiles in shelves across the atlas.
    struct Place
    {
        int32_t X = 0;
        int32_t Y = 0;
        int32_t Width = 0;
        int32_t Height = 0;
    };

    std::vector<Place> places(mesh.Tiles.size());
    int32_t shelfX = 0;
    int32_t shelfY = 0;
    int32_t shelfHeight = 0;

    // Port-only: the HD art pack's colours for the tiles (all at one scale). Then the places lie on whole BC7 blocks
    // (4 x 4, so a place's HD copy, at the scale, starts on a block and has room for its padded blocks).
    std::vector<std::shared_ptr<const MCHdArt::Frame>> hdTiles(mesh.Tiles.size());
    int32_t hdScale = 0;

    if (_TerrainMesh.HdPack != 0)
    {
        for (size_t i = 0; i < mesh.Tiles.size(); ++i)
        {
            const std::span<const uint8_t> tile = mesh.Tiles[i];

            if (const int32_t width = VfxTileWidth(tile); width != 0)
            {
                if (auto frame = MCHdArt::FindTerrainTile(tile, width, tile[2]);
                    frame != nullptr && (hdScale == 0 || frame->Scale == hdScale))
                {
                    hdScale = frame->Scale;
                    hdTiles[i] = std::move(frame);
                }
            }
        }
    }

    // The seam pass's runs hold a column in a byte (TerrainRunWidest), so a wider tile keeps the map's ground original.
    const auto tooWide = [](std::span<const uint8_t> tile) { return VfxTileWidth(tile) > TerrainRunWidest; };

    if (const auto wide = hdScale != 0 ? std::ranges::find_if(mesh.Tiles, tooWide) : mesh.Tiles.end();
        wide != mesh.Tiles.end())
    {
        SDL_Log("MCVulkanRenderer: the HD terrain is off for this map: a tile is %d pixels wide, more than its runs "
                "hold (%d)",
                VfxTileWidth(*wide), TerrainRunWidest);
        hdScale = 0;
        std::ranges::fill(hdTiles, nullptr);
    }

    const int32_t align = hdScale != 0 ? MCBc7::BlockSide : 1;
    const auto aligned = [align](int32_t value) { return (value + align - 1) / align * align; };
    // Port-only: with HD ground, each place has its rows' runs beside it (TerrainRunColumns), for the seam pass.
    const int32_t runColumns = hdScale != 0 ? TerrainRunColumns : 0;

    for (size_t i = 0; i < mesh.Tiles.size(); ++i)
    {
        const std::span<const uint8_t> tile = mesh.Tiles[i];
        Place& place = places[i];
        place.Width = VfxTileWidth(tile);
        place.Height = tile[2];

        if (place.Width == 0)
        {
            continue;
        }

        if (shelfX + aligned(place.Width + runColumns) > TerrainAtlasWidth)
        {
            shelfY += shelfHeight;
            shelfX = 0;
            shelfHeight = 0;
        }

        place.X = shelfX;
        place.Y = shelfY;
        shelfX += aligned(place.Width + runColumns);
        shelfHeight = std::max(shelfHeight, aligned(place.Height));
    }

    const auto atlasHeight =
        static_cast<uint32_t>(std::bit_ceil(static_cast<uint32_t>(std::max(shelfY + shelfHeight, 1))));
    SDL_GPUBufferCreateInfo imagesInfo{};
    imagesInfo.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
    imagesInfo.size = static_cast<uint32_t>(std::max<size_t>(places.size(), 1) * TerrainImageInts * sizeof(int32_t));

    if (atlasHeight > 16384)
    {
        return std::unexpected(std::format("the terrain's {} tiles need a {}x{} atlas", mesh.Tiles.size(),
                                           TerrainAtlasWidth, atlasHeight));
    }

    if (auto made = EnsureTexture(_TerrainMesh.Atlas, MCHolder::GpuGround, SDL_GPU_TEXTUREFORMAT_R8G8_UNORM,
                                  SDL_GPU_TEXTUREUSAGE_SAMPLER, TerrainAtlasWidth, atlasHeight);
        !made)
    {
        return made;
    }

    _TerrainMesh.Images = MCGpuCounted::MakeBuffer(_Device, imagesInfo, MCHolder::GpuGround);

    if (_TerrainMesh.Images == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUBuffer(the terrain's images)"));
    }

    // Port-only: the HD tiles in shelves of their own across up to two atlases (ShelveHdFrames), each place on whole
    // BC7 blocks.
    for (size_t i = 0; i < hdTiles.size(); ++i)
    {
        hdTiles[i] = places[i].Width != 0 ? hdTiles[i] : nullptr;
    }

    // The atlases a set of frames is shelved across, made in their format; or why there are none.
    const auto shelve = [this](std::span<const std::shared_ptr<const MCHdArt::Frame>> frames,
                               std::array<Texture*, HdTerrainAtlases> atlases, SDL_GPUTextureFormat format,
                               std::vector<HdPlace>& shelved) -> std::expected<void, std::string>
    {
        const std::optional<std::array<uint32_t, HdTerrainAtlases>> heights = ShelveHdFrames(frames, shelved);

        if (!heights)
        {
            return std::unexpected(std::format("its tiles need more than {} {}x{} atlases", HdTerrainAtlases,
                                               MaxHdAtlasSide, MaxHdAtlasSide));
        }

        for (size_t atlas = 0; atlas < atlases.size(); ++atlas)
        {
            if ((*heights)[atlas] == 0)
            {
                continue;
            }

            if (auto made = MakeHdTerrainAtlas(*atlases[atlas], (*heights)[atlas], format); !made)
            {
                return made;
            }
        }

        return {};
    };

    std::vector<HdPlace> hdPlaces;

    if (hdScale != 0)
    {
        if (auto made = shelve(hdTiles, {&_TerrainMesh.HdAtlas, &_TerrainMesh.HdAtlas2},
                               SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM, hdPlaces);
            !made)
        {
            SDL_Log("MCVulkanRenderer: the HD terrain is off for this map: %s", made.error().c_str());
            hdScale = 0;
        }
    }

    if (hdScale == 0)
    {
        std::ranges::fill(hdTiles, nullptr);
    }

    hdPlaces.resize(mesh.Tiles.size());
    _TerrainMesh.HdScale = hdScale;

    // Port-only (HD lighting's relief maps): the HD tiles' relief maps (all at one scale), shelved the same way in BC5
    // atlases of their own; a tile without one is lit by its brightness.
    std::vector<std::shared_ptr<const MCHdArt::Frame>> reliefTiles(mesh.Tiles.size());
    std::vector<HdPlace> reliefPlaces;
    int32_t reliefScale = 0;
    _TerrainMesh.Relief = ReliefMapsInUse();

    for (size_t i = 0; i < hdTiles.size() && _TerrainMesh.Relief; ++i)
    {
        if (hdTiles[i] != nullptr)
        {
            const std::span<const uint8_t> tile = mesh.Tiles[i];

            if (auto frame = MCHdArt::FindTerrainRelief(tile, places[i].Width, tile[2]);
                frame != nullptr && frame->Format == MCHdArt::ColorFormat::Bc5 &&
                (reliefScale == 0 || frame->Scale == reliefScale))
            {
                reliefScale = frame->Scale;
                reliefTiles[i] = std::move(frame);
            }
        }
    }

    if (reliefScale != 0)
    {
        if (auto made = shelve(reliefTiles, {&_TerrainMesh.ReliefAtlas, &_TerrainMesh.ReliefAtlas2},
                               SDL_GPU_TEXTUREFORMAT_BC5_RG_UNORM, reliefPlaces);
            !made)
        {
            SDL_Log("MCVulkanRenderer: the relief maps are off for this map: %s", made.error().c_str());
            Release(_TerrainMesh.ReliefAtlas);
            Release(_TerrainMesh.ReliefAtlas2);
            reliefScale = 0;
        }
    }

    if (reliefScale == 0)
    {
        std::ranges::fill(reliefTiles, nullptr);
    }

    reliefPlaces.resize(mesh.Tiles.size());
    _TerrainMesh.ReliefScale = reliefScale;

    if (reliefScale != 0)
    {
        SDL_Log(
            "MCVulkanRenderer: relief maps: %zu of %zu tiles at %dx, BC5 atlases %ux%u and %ux%u",
            static_cast<size_t>(std::ranges::count_if(reliefTiles, [](const auto& tile) { return tile != nullptr; })),
            mesh.Tiles.size(), reliefScale, _TerrainMesh.ReliefAtlas.Width, _TerrainMesh.ReliefAtlas.Height,
            _TerrainMesh.ReliefAtlas2.Width, _TerrainMesh.ReliefAtlas2.Height);
    }

    if (hdScale != 0)
    {
        const double megabytes = (static_cast<double>(_TerrainMesh.HdAtlas.Width) * _TerrainMesh.HdAtlas.Height +
                                  static_cast<double>(_TerrainMesh.HdAtlas2.Width) * _TerrainMesh.HdAtlas2.Height) /
                                 (1024.0 * 1024.0);
        SDL_Log("MCVulkanRenderer: HD terrain: %zu of %zu tiles, BC7 atlases %ux%u and %ux%u (%.0f MB)",
                static_cast<size_t>(std::ranges::count_if(hdTiles, [](const auto& tile) { return tile != nullptr; })),
                mesh.Tiles.size(), _TerrainMesh.HdAtlas.Width, _TerrainMesh.HdAtlas.Height, _TerrainMesh.HdAtlas2.Width,
                _TerrainMesh.HdAtlas2.Height, megabytes);
    }

    // Straight to the GPU, a chunk at a time. A tile's texels are decoded here first (its runs read them back).
    ChunkedUpload upload(_Device, _Slots, !_Recording);
    std::vector<uint8_t> texels;

    for (size_t i = 0; i < places.size(); ++i)
    {
        const Place& place = places[i];

        if (place.Width != 0 && hdTiles[i] != nullptr)
        {
            if (auto sent = UploadHdTile(upload, hdPlaces[i].Atlas == 0 ? _TerrainMesh.HdAtlas : _TerrainMesh.HdAtlas2,
                                         *hdTiles[i], hdPlaces[i].X, hdPlaces[i].Y);
                !sent)
            {
                return sent;
            }
        }

        if (place.Width != 0 && reliefTiles[i] != nullptr)
        {
            if (auto sent = UploadHdTile(
                    upload, reliefPlaces[i].Atlas == 0 ? _TerrainMesh.ReliefAtlas : _TerrainMesh.ReliefAtlas2,
                    *reliefTiles[i], reliefPlaces[i].X, reliefPlaces[i].Y);
                !sent)
            {
                return sent;
            }
        }

        if (place.Width != 0)
        {
            const int32_t stride = place.Width + runColumns;
            texels.resize(static_cast<size_t>(stride) * place.Height * 2);
            DecodeTile(mesh.Tiles[i], stride, texels);
            _TerrainMesh.Shapes[i].Colors = TileColors(mesh.Tiles[i]);

            if (runColumns != 0)
            {
                WriteTileRuns(place.Width, place.Height, texels);
            }

            const auto room = upload.Texture(_TerrainMesh.Atlas.Handle, static_cast<uint32_t>(place.X),
                                             static_cast<uint32_t>(place.Y), static_cast<uint32_t>(stride),
                                             static_cast<uint32_t>(place.Height), 2);

            if (!room)
            {
                return std::unexpected(room.error());
            }

            std::ranges::copy(texels, room->begin());
            ++_FrameUploads.AtlasImages;
            _FrameUploads.AtlasBytes += static_cast<int64_t>(texels.size());
        }
    }

    std::vector<int32_t> images(imagesInfo.size / sizeof(int32_t), 0);

    for (size_t i = 0; i < places.size(); ++i)
    {
        const std::vector<uint8_t>& tile = mesh.Tiles[i];
        const std::span<int32_t> image = std::span(images).subspan(i * TerrainImageInts, TerrainImageInts);
        image[0] = places[i].X;
        image[1] = places[i].Y;
        image[2] = places[i].Width;
        image[3] = places[i].Height;
        image[4] = tile[0];
        image[5] = tile[1];
        // Port-only: the HD tile's atlas (1 or 2; 0 none) and its place there in whole blocks (x low, y high 16 bits).
        constexpr uint32_t HalfShift = 16;
        image[6] = hdTiles[i] != nullptr ? static_cast<int32_t>(hdPlaces[i].Atlas + 1) : 0;
        image[7] =
            static_cast<int32_t>(hdPlaces[i].X / MCBc7::BlockSide | hdPlaces[i].Y / MCBc7::BlockSide << HalfShift);
        // Port-only: its relief map's atlas (1 or 2; 0 none) and place there, as the HD tile's.
        image[8] = reliefTiles[i] != nullptr ? static_cast<int32_t>(reliefPlaces[i].Atlas + 1) : 0;
        image[9] = static_cast<int32_t>(reliefPlaces[i].X / MCBc7::BlockSide | reliefPlaces[i].Y / MCBc7::BlockSide
                                                                                   << HalfShift);
        // The width its header gives, which VFX_nTile_draw's test for a tile off the pane reads.
        image[12] = tile[3];
        TerrainTileShape& shape = _TerrainMesh.Shapes[i];
        shape.Width = image[2];
        shape.Height = image[3];
        shape.HotX = image[4];
        shape.HotY = image[5];
        shape.HeaderWidth = image[12];
    }

    const auto room = upload.Buffer(_TerrainMesh.Images, imagesInfo.size);

    if (!room)
    {
        return std::unexpected(room.error());
    }

    std::memcpy(room->data(), images.data(), imagesInfo.size);

    if (auto sent = UploadTerrainCells(upload, mesh); !sent)
    {
        return sent;
    }

    if (auto sent = upload.Finish(); !sent)
    {
        return sent;
    }

    _TerrainMesh.Tiles = mesh.Tiles;
    _TerrainMesh.Usable = true;
    return {};
}

std::expected<void, std::string> MCVulkanRenderer::UploadTerrainCells(ChunkedUpload& upload, const MCTerrainMesh& mesh)
{
    SDL_GPUBufferCreateInfo info{};
    info.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
    info.size = static_cast<uint32_t>(mesh.CellTiles.size() * TerrainCellInts * sizeof(uint32_t));
    _TerrainMesh.Cells = MCGpuCounted::MakeBuffer(_Device, info, MCHolder::GpuGround);

    if (_TerrainMesh.Cells == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUBuffer(the terrain's cells)"));
    }

    const auto room = upload.Buffer(_TerrainMesh.Cells, info.size);

    if (!room)
    {
        return std::unexpected(room.error());
    }

    const std::span<uint32_t> cells = UploadAs<uint32_t>(*room);

    for (size_t i = 0; i < mesh.CellTiles.size(); ++i)
    {
        cells[i * TerrainCellInts] = mesh.CellTiles[i];
        cells[i * TerrainCellInts + 1] = mesh.CellElevations[i];
        cells[i * TerrainCellInts + 2] = mesh.CellBlocked[i];
        cells[i * TerrainCellInts + 3] = mesh.CellBlockedRound[i];
    }

    return {};
}

uint64_t MCVulkanRenderer::HdPackInUse()
{
    return MCHdArt::Active() ? MCHdArt::PackVersion() : 0;
}

std::expected<void, std::string> MCVulkanRenderer::MakeHdTerrainAtlas(Texture& atlas, uint32_t height,
                                                                      SDL_GPUTextureFormat format)
{
    if (format == SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM && !_Bc7.has_value())
    {
        _Bc7 = SDL_GPUTextureSupportsFormat(_Device.get(), SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM, SDL_GPU_TEXTURETYPE_2D,
                                            SDL_GPU_TEXTUREUSAGE_SAMPLER);
    }

    // An RGBA8 atlas would take four times the memory: without BC7, the ground stays the original's (and without BC5,
    // it's lit by its brightness).
    const bool sampled =
        format == SDL_GPU_TEXTUREFORMAT_BC7_RGBA_UNORM
            ? *_Bc7
            : SDL_GPUTextureSupportsFormat(_Device.get(), format, SDL_GPU_TEXTURETYPE_2D, SDL_GPU_TEXTUREUSAGE_SAMPLER);

    if (!sampled)
    {
        return std::unexpected(std::format("the GPU doesn't sample its format ({})", static_cast<int>(format)));
    }

    return EnsureTexture(atlas, MCHolder::GpuHdGround, format, SDL_GPU_TEXTUREUSAGE_SAMPLER, MaxHdAtlasSide, height);
}

bool MCVulkanRenderer::ReliefMapsInUse()
{
    return MCSceneLights::ReliefMapsOn();
}

std::expected<void, std::string> MCVulkanRenderer::UploadHdTile(ChunkedUpload& upload, Texture& atlas,
                                                                const MCHdArt::Frame& frame, uint32_t x, uint32_t y)
{
    const auto width = static_cast<uint32_t>(MCBc7::Padded(frame.Width));
    const auto height = static_cast<uint32_t>(MCBc7::Padded(frame.Height));
    std::vector<uint8_t> encoded;
    // Port-only: the cache's colours (the ground's frames go whole once its tiles are up: MCHdArt::DropGround).
    std::span<const uint8_t> blocks = MCHdArt::ColorsOf(frame);

    if (frame.Format == MCHdArt::ColorFormat::Rgba8)
    {
        encoded = MCBc7::Encode(blocks, frame.Width, frame.Height);
        blocks = encoded;
    }

    if (blocks.size() != static_cast<size_t>(width) * height * HdBc7Bytes)
    {
        NotSupported("an HD terrain tile whose blocks don't match its size");
        return {};
    }

    const auto room = upload.Texture(atlas.Handle, x, y, width, height, HdBc7Bytes);

    if (!room)
    {
        return std::unexpected(room.error());
    }

    std::ranges::copy(blocks, room->begin());
    ++_FrameUploads.AtlasImages;
    _FrameUploads.AtlasBytes += static_cast<int64_t>(blocks.size());
    return {};
}

void MCVulkanRenderer::DrawTerrain(SDL_GPUCommandBuffer& commands, SDL_GPURenderPass& pass,
                                   const SurfacePipelines& pipelines, const FrameRun& run, const Surface& surface,
                                   const TerrainDraw& draw, std::span<const std::byte> frameUniforms, bool seams,
                                   std::array<int32_t, 2> moved)
{
    const Surface& fog = _RunSurfaces[draw.FogIndex];

    if (!_TerrainMesh.Usable || fog.Index.Handle == nullptr || draw.CellCount == 0)
    {
        return;
    }

    const MCTerrainFrame& frame = draw.Frame;
    TerrainUniforms uniforms{};
    uniforms.TargetSize[0] = static_cast<float>(surface.MappedWidth);
    uniforms.TargetSize[1] = static_cast<float>(surface.MappedHeight);
    uniforms.TargetSize[2] = static_cast<float>(surface.Target.Width);
    uniforms.TargetSize[3] = static_cast<float>(surface.Target.Height);
    uniforms.Origin[0] = frame.OriginX;
    uniforms.Origin[1] = frame.OriginY;
    uniforms.Origin[2] = frame.ElevStep;
    uniforms.Steps[0] = frame.StepX;
    uniforms.Steps[1] = frame.StepY;
    uniforms.Steps[2] = _TerrainMesh.FirstRow;
    uniforms.Steps[3] = _TerrainMesh.FirstCol;
    uniforms.Mesh[0] = _TerrainMesh.Cols;
    uniforms.Mesh[1] = _TerrainMesh.HdAtlas.Handle != nullptr ? _TerrainMesh.HdScale : 0;
    uniforms.Mesh[2] = static_cast<int32_t>(fog.RecordedWidth);
    uniforms.Mesh[3] = static_cast<int32_t>(fog.RecordedHeight);
    uniforms.Grid[0] = frame.FirstRow;
    uniforms.Grid[1] = frame.FirstCol;
    uniforms.Grid[2] = frame.LastRow;
    uniforms.Grid[3] = frame.LastCol;
    uniforms.Corners[0] = frame.MinX;
    uniforms.Corners[1] = frame.MaxX;
    uniforms.Corners[2] = frame.MinY;
    uniforms.Corners[3] = frame.MaxY;
    uniforms.Clip[0] = frame.Clip.X0;
    uniforms.Clip[1] = frame.Clip.Y0;
    uniforms.Clip[2] = frame.Clip.X1;
    uniforms.Clip[3] = frame.Clip.Y1;
    uniforms.Haze[0] = frame.AllFilled ? 1u : 0u;
    uniforms.Haze[1] = draw.HazeRows[0];
    uniforms.Haze[2] = draw.HazeRows[1];
    uniforms.Haze[3] = draw.HazeRows[2];
    uniforms.Pane[0] = frame.PaneX;
    uniforms.Pane[1] = frame.PaneY;
    uniforms.Pane[3] = _TerrainMesh.ReliefAtlas.Handle != nullptr ? _TerrainMesh.ReliefScale : 0;
    uniforms.Offset[0] = surface.Offset[0];
    uniforms.Offset[1] = surface.Offset[1];
    uniforms.Offset[2] = moved[0];
    uniforms.Offset[3] = moved[1];

    SDL_BindGPUGraphicsPipeline(&pass, pipelines.Terrain.get());
    const SDL_GPUTextureSamplerBinding fogBinding{fog.Index.Handle.get(), _Nearest.get()};
    SDL_BindGPUVertexSamplers(&pass, 0, &fogBinding, 1);
    SDL_GPUBuffer* const buffers[2] = {_TerrainMesh.Cells.get(), _TerrainMesh.Images.get()};
    SDL_BindGPUVertexStorageBuffers(&pass, 0, buffers, 2);
    SDL_GPUTexture* const hdAtlas =
        _TerrainMesh.HdAtlas.Handle != nullptr ? _TerrainMesh.HdAtlas.Handle.get() : run.Palette.get();
    SDL_GPUTexture* const hdAtlas2 =
        _TerrainMesh.HdAtlas2.Handle != nullptr ? _TerrainMesh.HdAtlas2.Handle.get() : hdAtlas;
    SDL_GPUTexture* const reliefAtlas =
        _TerrainMesh.ReliefAtlas.Handle != nullptr ? _TerrainMesh.ReliefAtlas.Handle.get() : run.Palette.get();
    SDL_GPUTexture* const reliefAtlas2 =
        _TerrainMesh.ReliefAtlas2.Handle != nullptr ? _TerrainMesh.ReliefAtlas2.Handle.get() : reliefAtlas;
    const SDL_GPUTextureSamplerBinding bindings[DrawSamplers] = {
        {_TerrainMesh.Atlas.Handle.get(), _Nearest.get()},
        {run.Tables.get(), _Nearest.get()},
        {run.Alpha.get(), _Nearest.get()},
        {run.Fits.get(), _Nearest.get()},
        {run.Palette.get(), _Nearest.get()},
        {hdAtlas, _Nearest.get()},
        {hdAtlas2, _Nearest.get()},
        {reliefAtlas, _Nearest.get()},
        {reliefAtlas2, _Nearest.get()},
    };

    SDL_BindGPUFragmentSamplers(&pass, 0, bindings, DrawSamplers);
    SDL_PushGPUVertexUniformData(&commands, 0, &uniforms, sizeof(uniforms));
    SDL_PushGPUFragmentUniformData(&commands, 0, frameUniforms.data(), static_cast<uint32_t>(frameUniforms.size()));
    SDL_DrawGPUPrimitives(&pass, 6, draw.CellCount, 0, 0);

    // Port-only: with HD ground, every tile again, faded into the ones drawn before it across their seams, once every
    // tile is drawn (terrain.vshader's seam pass, KindTerrainSeam).
    if (seams && _TerrainMesh.HdAtlas.Handle != nullptr)
    {
        uniforms.Pane[2] = 1;
        SDL_BindGPUGraphicsPipeline(&pass, pipelines.TerrainSeam.get());
        SDL_PushGPUVertexUniformData(&commands, 0, &uniforms, sizeof(uniforms));
        SDL_DrawGPUPrimitives(&pass, 6, draw.CellCount, 0, 0);
    }

    // The draws that follow read their own buffer.
    SDL_GPUBuffer* const drawBuffer = _DrawBuffer.get();
    SDL_BindGPUVertexStorageBuffers(&pass, 0, &drawBuffer, 1);
}

std::vector<uint8_t> MCVulkanRenderer::GroundLooks(const FrameRun& run, const Surface& surface, const TerrainDraw& draw,
                                                   std::span<const std::byte> frameUniforms) const
{
    std::vector<uint8_t> looks;
    const auto add = [&looks](std::span<const std::byte> bytes)
    {
        const auto* first = reinterpret_cast<const uint8_t*>(bytes.data());
        looks.insert(looks.end(), first, first + bytes.size());
    };

    const auto addValue = [&add](const auto& value) { add(std::as_bytes(std::span(&value, 1))); };
    const MCTerrainFrame& frame = draw.Frame;
    const Surface& fog = _RunSurfaces[draw.FogIndex];

    for (const uint32_t size : {surface.MappedWidth, surface.MappedHeight, surface.Target.Width, surface.Target.Height,
                                fog.RecordedWidth, fog.RecordedHeight})
    {
        addValue(size);
    }

    for (const int32_t number : {frame.StepX, frame.StepY, frame.ElevStep, frame.MinX, frame.MaxX, frame.MinY,
                                 frame.MaxY, frame.PaneX, frame.PaneY, frame.Clip.X0, frame.Clip.Y0, frame.Clip.X1,
                                 frame.Clip.Y1, frame.AllFilled ? 1 : 0, static_cast<int32_t>(draw.FogIndex)})
    {
        addValue(number);
    }

    // The haze's tables as the table texture held them when the frame was sealed.
    for (const std::optional<std::array<uint8_t, 256>>& table : draw.HazeTables)
    {
        addValue(table.has_value());

        if (table.has_value())
        {
            add(std::as_bytes(std::span(*table)));
        }
    }

    // The palette, but the colours the cycle shows from others (theirs don't show), and the HD pack's.
    for (size_t i = 0; i < run.Colors.size(); ++i)
    {
        const bool cycled = run.Cycle.Step >= 0 && i - run.Cycle.First < run.Cycle.Sources.size();
        const SDL_Color color = cycled ? SDL_Color{} : run.Colors[i];
        addValue(std::array{color.r, color.g, color.b});
    }

    addValue(run.HdPaletteVersion);
    add(frameUniforms);
    return looks;
}

auto MCVulkanRenderer::PlanGround(uint16_t surfaceIndex, const TerrainDraw& draw, std::span<const uint8_t> looks,
                                  std::span<const uint8_t> seen, int32_t fogColumns, const MCColorCycle& cycle,
                                  std::optional<int32_t> viewStep) const -> GroundPlan
{
    const int32_t cycleStep = cycle.Step;
    GroundPlan plan;
    const KeptGround& kept = _KeptGround;
    const Surface& surface = _RunSurfaces[surfaceIndex];
    const MCTerrainFrame& now = draw.Frame;
    const MCTerrainFrame& then = kept.Frame;

    if (!kept.Held || kept.SurfaceIndex != surfaceIndex || kept.SurfaceKey != surface.Key ||
        kept.Upload != _TerrainMesh.Upload || !std::ranges::equal(kept.Looks, looks) ||
        kept.Seen.size() != seen.size() || kept.FogColumns != fogColumns || fogColumns <= 0 ||
        (kept.CycleStep < 0) != (cycleStep < 0))
    {
        return plan;
    }

    // The view's move (window pixels). The kept pixels move with it by whole drawn pixels: the surface's drawn grid
    // (MCDrawnGrid) puts the window point of map vertex (0, 0) on a whole drawn pixel, so every pixel showing a place
    // on the map moves with it by the difference (the window places drawn pixels show move by the view's move
    // exactly), and the shaders' sums there come out the same but for rounding (exactly, when a window pixel is a
    // power of two drawn).
    const int32_t moveX = now.OriginX - then.OriginX;
    const int32_t moveY = now.OriginY - then.OriginY;
    const bool moved = moveX != 0 || moveY != 0;
    const MCRect& clip = now.Clip;
    // Port-only (HDSmoothCamera): each with the camera's fraction of a pixel it was drawn at, which moves the grid too.
    const auto drawnMove = [&now, &then](size_t axis, uint32_t window, uint32_t drawn)
    {
        const int32_t pane = axis == 0 ? now.PaneX : now.PaneY;
        const int32_t from = pane + (axis == 0 ? then.OriginX : then.OriginY);
        const int32_t to = pane + (axis == 0 ? now.OriginX : now.OriginY);
        return static_cast<int32_t>(MCDrawnGrid::Whole(to, window, drawn, now.OriginFraction[axis]) -
                                    MCDrawnGrid::Whole(from, window, drawn, then.OriginFraction[axis]));
    };

    const int32_t shiftX = drawnMove(0, surface.MappedWidth, surface.Target.Width);
    const int32_t shiftY = drawnMove(1, surface.MappedHeight, surface.Target.Height);

    if (moved && (std::abs(moveX) > clip.X1 - clip.X0 || std::abs(moveY) > clip.Y1 - clip.Y0))
    {
        return plan;
    }

    // Port-only (SPEC-pan-water.md): a step of the colour cycle draws nothing again: the kept ground holds the step it
    // was drawn whole at, and its lay shows the frame's (shaders/ground.pshader's Over).

    // Port-only (HDSmoothCamera): the window pixels the kept pixels' move uncovers at the edge they move away from: the
    // view's move, but where the camera's fraction moved the picture by more drawn pixels than that (or by some, the
    // view not moving), as many window pixels as cover the drawn move and the one it starts inside. Without a fraction
    // the kept pixels move by the view's move exactly, as before.
    const auto uncovered = [&now, &then](size_t axis, int32_t move, int32_t shift, uint32_t window, uint32_t drawn)
    {
        if (shift == 0 || (now.OriginFraction[axis] == 0 && then.OriginFraction[axis] == 0))
        {
            return move;
        }

        const int64_t w = std::max(window, 1u);
        const int64_t d = std::max(drawn, 1u);
        const auto reach = static_cast<int32_t>((std::abs(int64_t{shift}) * w + d - 1) / d + 1);
        const int32_t along = (move > 0) == (shift > 0) ? std::abs(move) : 0;
        return (shift > 0 ? 1 : -1) * std::max(along, reach);
    };

    const int32_t openX = uncovered(0, moveX, shiftX, surface.MappedWidth, surface.Target.Width);
    const int32_t openY = uncovered(1, moveY, shiftY, surface.MappedHeight, surface.Target.Height);
    const bool opened = openX != 0 || openY != 0;

    const bool fogChanged = !std::ranges::equal(seen, kept.Seen);
    // Port-only (SPEC-kept-forest.md): the kept view, laid at another step of the cycle, draws its cycled cells again.
    const bool viewCycled = viewStep.has_value() && *viewStep != cycleStep;
    plan.Whole = false;
    plan.Shift = {shiftX, shiftY};

    if (!opened && !fogChanged && !viewCycled)
    {
        return plan;
    }

    // What the view moved onto (window pixels).
    std::vector<MCRect> parts;

    if (openX != 0)
    {
        parts.push_back(openX > 0 ? MCRect{clip.X0, clip.Y0, std::min(clip.X0 + openX - 1, clip.X1), clip.Y1}
                                  : MCRect{std::max(clip.X1 + openX + 1, clip.X0), clip.Y0, clip.X1, clip.Y1});
    }

    if (openY != 0)
    {
        parts.push_back(openY > 0 ? MCRect{clip.X0, clip.Y0, clip.X1, std::min(clip.Y0 + openY - 1, clip.Y1)}
                                  : MCRect{clip.X0, std::max(clip.Y1 + openY + 1, clip.Y0), clip.X1, clip.Y1});
    }

    // Port-only (SPEC-kept-forest.md): for the kept view, the indices showing a cycled colour, themselves or through
    // the haze's tables (its rows as sealed: the recording may grow or reuse the tables while the frame runs), and the
    // cells showing one (window pixels).
    std::bitset<256> cycledColors;
    std::vector<MCRect> cycledParts;

    for (size_t i = 0; viewCycled && i < cycle.Sources.size() && cycle.First + i < cycledColors.size(); ++i)
    {
        cycledColors.set(cycle.First + i);
    }

    for (const std::optional<std::array<uint8_t, 256>>& table : draw.HazeTables)
    {
        for (size_t i = 0; viewCycled && table.has_value() && i < table->size(); ++i)
        {
            if (cycledColors.test((*table)[i]))
            {
                cycledColors.set(i);
            }
        }
    }

    // A cell's draw in a frame (terrain.vshader's tests), with its haze when the fog changed.
    const TerrainMeshState& mesh = _TerrainMesh;
    const int32_t fogRows = static_cast<int32_t>(seen.size()) / fogColumns;
    const auto seenAt = [fogColumns, fogRows](std::span<const uint8_t> flags, int32_t row, int32_t col)
    {
        const auto r = static_cast<uint32_t>(row);
        const uint32_t c = static_cast<uint32_t>(col) & 0xffffu;
        const auto columns = static_cast<uint32_t>(fogColumns);
        const auto rows = static_cast<uint32_t>(fogRows);
        const uint32_t index = columns * r + c;
        return r < rows && c <= columns && index < columns * rows ? static_cast<int32_t>(flags[index]) : 0;
    };

    const auto shapeOf = [&mesh](int32_t row, int32_t col) -> MCOptionalRef<const TerrainTileShape>
    {
        const int32_t r = row - mesh.FirstRow;
        const int32_t c = col - mesh.FirstCol;

        if (r < 0 || c < 0 || r >= mesh.Rows || c >= mesh.Cols)
        {
            return std::nullopt;
        }

        const uint32_t tile = mesh.CellTiles[static_cast<size_t>(r) * mesh.Cols + c];
        return tile < mesh.Shapes.size() ? MCOptionalRef<const TerrainTileShape>(mesh.Shapes[tile]) : std::nullopt;
    };

    const auto cornerOf = [&mesh](int32_t row, int32_t col, size_t corner)
    {
        const uint32_t elevations =
            mesh.CellElevations[static_cast<size_t>(row - mesh.FirstRow) * mesh.Cols + (col - mesh.FirstCol)];
        return static_cast<int32_t>(elevations >> (corner * 8) & 255u);
    };

    // A cell's box in the window (the seam pass's, the widest), from its top-left vertex's point.
    const auto boxOf = [](const MCTerrainFrame& frame, const TerrainTileShape& shape, int32_t x, int32_t y)
    {
        const int32_t atX = frame.PaneX + x - shape.HotX;
        const int32_t atY = frame.PaneY + y - shape.HotY;
        return MCRect{atX - TerrainSeamReach, atY - TerrainSeamReach, atX + shape.Width - 1 + TerrainSeamReach,
                      atY + shape.Height - 1 + TerrainSeamReach};
    };

    const auto drawOf = [&](const MCTerrainFrame& frame, std::span<const uint8_t> flags, int32_t row, int32_t col)
    {
        GroundCellDraw cell;
        const MCOptionalRef<const TerrainTileShape> shape = shapeOf(row, col);

        if (!shape || row < frame.FirstRow || col < frame.FirstCol || row > frame.LastRow || col > frame.LastCol)
        {
            return cell;
        }

        constexpr std::array<std::array<int32_t, 2>, 4> Corners{{{0, 0}, {0, 1}, {1, 1}, {1, 0}}};
        std::array<std::array<int32_t, 2>, 4> points{};
        bool clipped = true;

        for (size_t i = 0; i < Corners.size(); ++i)
        {
            const int32_t r = row + Corners[i][0];
            const int32_t c = col + Corners[i][1];
            points[i] = {frame.OriginX + (c - r) * frame.StepX,
                         frame.OriginY + (r + c) * frame.StepY - cornerOf(row, col, i) * frame.ElevStep};
            clipped = clipped && (points[i][0] < frame.MinX || points[i][0] > frame.MaxX || points[i][1] < frame.MinY ||
                                  points[i][1] > frame.MaxY);
        }

        if (clipped)
        {
            return cell;
        }

        const MCRect box = boxOf(frame, shape->get(), points[0][0], points[0][1]);
        const MCRect firstBox{box.X0 + TerrainSeamReach, box.Y0 + TerrainSeamReach, box.X1 - TerrainSeamReach,
                              box.Y1 - TerrainSeamReach};
        cell.Seam = !Empty(Intersection(box, frame.Clip));
        cell.First =
            firstBox.X0 > frame.Clip.X0 - shape->get().HeaderWidth && !Empty(Intersection(firstBox, frame.Clip));
        cell.Seen = frame.AllFilled ? AllHazed
                    : fogChanged    ? seenAt(flags, row, col) + seenAt(flags, row, col + 1) +
                                          seenAt(flags, row + 1, col + 1) + seenAt(flags, row + 1, col)
                                    : 0;
        return cell;
    };

    // The cells whose draw changed, in either frame's grid; port-only (SPEC-kept-forest.md), else those showing a
    // cycled colour, for the kept view.
    for (int32_t row = std::min(now.FirstRow, then.FirstRow); row <= std::max(now.LastRow, then.LastRow); ++row)
    {
        for (int32_t col = std::min(now.FirstCol, then.FirstCol); col <= std::max(now.LastCol, then.LastCol); ++col)
        {
            const GroundCellDraw before = drawOf(then, kept.Seen, row, col);
            const GroundCellDraw after = drawOf(now, seen, row, col);
            const MCOptionalRef<const TerrainTileShape> shape = shapeOf(row, col);

            if (!shape)
            {
                continue;
            }

            const bool cycles = viewCycled && after.Seam &&
                                ((shape->get().Colors & cycledColors).any() ||
                                 ((after.Seen == 0 || after.Seen == AllHazed) && cycledColors.test(UnseenHazeColor)));

            if (before != after || cycles)
            {
                const int32_t x = now.OriginX + (col - row) * now.StepX;
                const int32_t y = now.OriginY + (row + col) * now.StepY - cornerOf(row, col, 0) * now.ElevStep;
                (before != after ? parts : cycledParts).push_back(boxOf(now, shape->get(), x, y));
            }
        }
    }

    // In drawn pixels (on the surface's drawn grid), a pixel wider each way (drawing more again changes nothing), in
    // the surface.
    const auto width = static_cast<int64_t>(surface.Target.Width);
    const auto height = static_cast<int64_t>(surface.Target.Height);
    const auto toDrawn = [&](std::span<const MCRect> windowParts)
    {
        std::vector<MCRect> drawnParts;

        for (const MCRect& part : windowParts)
        {
            const MCRect cut = Intersection(part, clip);

            if (Empty(cut))
            {
                continue;
            }

            const MCRect drawn = DrawnPixels(cut, {surface.MappedWidth, surface.MappedHeight},
                                             {surface.Target.Width, surface.Target.Height}, surface.Offset);

            if (Empty(drawn))
            {
                continue;
            }

            drawnParts.push_back(MCRect{std::max(drawn.X0 - 1, 0), std::max(drawn.Y0 - 1, 0),
                                        static_cast<int32_t>(std::min<int64_t>(drawn.X1 + 1, width - 1)),
                                        static_cast<int32_t>(std::min<int64_t>(drawn.Y1 + 1, height - 1))});
        }

        return drawnParts;
    };

    // Parts drawn as one where their bounds add little, then as few as MostGroundParts (as their bounds). Past
    // MostMergedParts (the fog's change over much of the view, a lake's cycled colours), as their bounds at once:
    // merging them a pair at a time takes too long.
    const auto merge = [](std::vector<MCRect>& merging)
    {
        const auto asBounds = [&merging]
        {
            MCRect all{0, 0, -1, -1};

            for (const MCRect& part : merging)
            {
                all = Union(all, part);
            }

            merging.assign(1, all);
        };

        if (merging.size() > MostMergedParts)
        {
            asBounds();
        }

        for (bool merged = true; merged;)
        {
            merged = false;

            for (size_t i = 0; i < merging.size() && !merged; ++i)
            {
                for (size_t j = i + 1; j < merging.size() && !merged; ++j)
                {
                    const MCRect both = Union(merging[i], merging[j]);

                    if (Area(both) <= Area(merging[i]) + Area(merging[j]) + GroundMergeSlack)
                    {
                        merging[i] = both;
                        merging.erase(merging.begin() + static_cast<ptrdiff_t>(j));
                        merged = true;
                    }
                }
            }
        }

        if (merging.size() > MostGroundParts)
        {
            asBounds();
        }
    };

    plan.Redrawn = toDrawn(parts);
    merge(plan.Redrawn);
    plan.Cycled = toDrawn(cycledParts);
    merge(plan.Cycled);
    int64_t redrawn = 0;

    for (const MCRect& part : plan.Redrawn)
    {
        redrawn += Area(part);
    }

    if (redrawn * 100 > width * height * WholeGroundPercent)
    {
        return GroundPlan{};
    }

    return plan;
}

bool MCVulkanRenderer::ScalesGround()
{
    return ScaleGroundWhileZooming && MCRenderer::GpuDrawing() != MCGpuDrawing::Mirror;
}

auto MCVulkanRenderer::ScaleGround(uint16_t surfaceIndex, const Surface& surface, const TerrainDraw& draw,
                                   int32_t fogColumns) const -> std::optional<GroundScale>
{
    const KeptGround& kept = _KeptGround;
    const std::array<uint32_t, 2> mapped{surface.MappedWidth, surface.MappedHeight};
    const std::array<uint32_t, 2> drawn{surface.Target.Width, surface.Target.Height};
    const Texture& colors = kept.Colors;

    // A zoom easing: the drawn size covers another part of the window than the frame before, and than the kept
    // ground's, drawn for this surface and mesh at this drawn size. Not in mirror mode, whose indices are checked.
    if (!ScalesGround() || !kept.Held || kept.SurfaceIndex != surfaceIndex || kept.SurfaceKey != surface.Key ||
        kept.Upload != _TerrainMesh.Upload || kept.FogColumns != fogColumns || mapped == kept.LastMapped ||
        mapped == kept.Mapped || colors.Handle == nullptr || colors.Width != drawn[0] || colors.Height != drawn[1] ||
        kept.Mapped[0] == 0 || kept.Mapped[1] == 0 || mapped[0] == 0 || mapped[1] == 0)
    {
        return std::nullopt;
    }

    // A drawn place d now shows window place (d W - r) / D (MCDrawnGrid::WindowPlace), the map's place that less the
    // window point of map vertex (0, 0); the kept ground shows that map place at kept drawn place
    // ((map place + its point) D + its r) / its W: d W / its W + ((its point - the point) D + its r - r) / its W.
    GroundScale scale;
    const MCTerrainFrame& now = draw.Frame;
    const MCTerrainFrame& then = kept.Frame;
    const std::array<int64_t, 2> pointNow{static_cast<int64_t>(now.PaneX) + now.OriginX,
                                          static_cast<int64_t>(now.PaneY) + now.OriginY};
    const std::array<int64_t, 2> pointThen{static_cast<int64_t>(then.PaneX) + then.OriginX,
                                           static_cast<int64_t>(then.PaneY) + then.OriginY};
    const MCRect keptDrawn = DrawnPixels(then.Clip, kept.Mapped, drawn, kept.Offset);
    // The clip's drawn pixels within the target: the smooth camera's fraction can put them a pixel or two past its edge
    // (MCDrawnGrid::Offset), and the scissors made of them must lie in it (Vulkan's rule; on Metal a draw under one
    // past it draws nothing, the ground left blank).
    const MCRect target{0, 0, static_cast<int32_t>(drawn[0]) - 1, static_cast<int32_t>(drawn[1]) - 1};
    const MCRect clipDrawn = Intersection(DrawnPixels(now.Clip, mapped, drawn, surface.Offset), target);
    std::array<int32_t, 2> first{};
    std::array<int32_t, 2> last{};

    for (size_t i = 0; i < 2; ++i)
    {
        const double keptMapped = kept.Mapped[i];
        const double per = static_cast<double>(mapped[i]) / keptMapped;

        if (1.0 / per > MostGroundMagnification)
        {
            return std::nullopt;
        }

        const double at =
            (static_cast<double>(pointThen[i] - pointNow[i]) * drawn[i] + kept.Offset[i] - surface.Offset[i]) /
            keptMapped;
        scale.Scale[i] = static_cast<float>(per);
        scale.Scale[2 + i] = static_cast<float>(at);

        // The drawn pixels p whose centres lie in the kept clip's drawn pixels' centres: its first k0 + 1/2 <=
        // (p + 1/2) per + at <= its last k1 + 1/2.
        const double from = (i == 0 ? keptDrawn.X0 : keptDrawn.Y0) + 0.5;
        const double to = (i == 0 ? keptDrawn.X1 : keptDrawn.Y1) + 0.5;
        first[i] = static_cast<int32_t>(std::ceil((from - at) / per - 0.5));
        last[i] = static_cast<int32_t>(std::floor((to - at) / per - 0.5));
    }

    const MCRect covered = Intersection(MCRect{first[0], first[1], last[0], last[1]}, clipDrawn);

    if (Empty(covered) || Area(covered) * 100 < Area(clipDrawn) * LeastScaledCoverPercent)
    {
        return std::nullopt;
    }

    const auto toScissor = [](const MCRect& rect)
    { return SDL_Rect{rect.X0, rect.Y0, rect.X1 - rect.X0 + 1, rect.Y1 - rect.Y0 + 1}; };

    scale.Covered = toScissor(covered);

    // The clip's drawn pixels past it: the rows above and below, then the columns either side of it between them.
    for (const MCRect& part : {MCRect{clipDrawn.X0, clipDrawn.Y0, clipDrawn.X1, covered.Y0 - 1},
                               MCRect{clipDrawn.X0, covered.Y1 + 1, clipDrawn.X1, clipDrawn.Y1},
                               MCRect{clipDrawn.X0, covered.Y0, covered.X0 - 1, covered.Y1},
                               MCRect{covered.X1 + 1, covered.Y0, clipDrawn.X1, covered.Y1}})
    {
        if (!Empty(part))
        {
            scale.Uncovered.push_back(toScissor(part));
        }
    }

    return scale;
}

void MCVulkanRenderer::DrawKeptGround(SDL_GPUCommandBuffer& commands, SDL_GPURenderPass& pass,
                                      const SurfacePipelines& pipelines, const FrameRun& run, const Surface& surface,
                                      const MCRect& clip, KeptGroundMode mode,
                                      const std::optional<std::array<float, 4>>& scale, bool view, SDL_Color blank,
                                      std::array<int32_t, 2> moved)
{
    // The drawn pixels showing the clip's window pixels, every one of which the ground's shader draws; port-only
    // (SPEC-kept-wrap.md), Clear's and Blank's all the target's, whose wrapped pieces (their scissor) needn't lie in the
    // clip's, and the others moved onto a piece of the kept view.
    const bool fills = mode == KeptGroundMode::Clear || mode == KeptGroundMode::Blank;
    const MCRect shown = DrawnPixels(clip, {surface.MappedWidth, surface.MappedHeight},
                                     {surface.Target.Width, surface.Target.Height}, surface.Offset);
    const MCRect drawn =
        fills ? MCRect{0, 0, static_cast<int32_t>(surface.Target.Width) - 1,
                       static_cast<int32_t>(surface.Target.Height) - 1}
              : MCRect{shown.X0 + moved[0], shown.Y0 + moved[1], shown.X1 + moved[0], shown.Y1 + moved[1]};
    const QuadUniforms quad{
        {static_cast<float>(drawn.X0), static_cast<float>(drawn.Y0),
         static_cast<float>(std::max(drawn.X1 - drawn.X0 + 1, 0)),
         static_cast<float>(std::max(drawn.Y1 - drawn.Y0 + 1, 0))},
        {static_cast<float>(surface.Target.Width), static_cast<float>(surface.Target.Height), 0.0f, 0.0f}};
    // (Scale 0: not scaled.) Port-only (SPEC-pan-water.md): Over takes the cycle from the kept ground's step to the
    // frame's.
    constexpr float Unit = 255.0f;
    const std::array<float, 4> scaled = scale.value_or(std::array<float, 4>{});
    GroundUniforms ground{{_KeptGround.Origin[0], _KeptGround.Origin[1], static_cast<int32_t>(mode), 0},
                          {scaled[0], scaled[1], scaled[2], scaled[3]},
                          {run.Cycle.First, run.Cycle.Step, _KeptGround.CycleStep, 0},
                          {},
                          {blank.r / Unit, blank.g / Unit, blank.b / Unit, 1.0f},
                          {moved[0], moved[1], 0, 0}};
    std::ranges::copy(run.Cycle.Sources, ground.CycleSources);
    // Port-only (SPEC-kept-forest.md): the view's colours, indices and stands (in the entries' place; it has no
    // weights), or the ground's; Clear and Blank draw into them (their pass's targets), so read none.
    const KeptGround& kept = _KeptGround;
    const auto handle = [&](const Texture& texture) { return fills ? _Blank.Handle.get() : texture.Handle.get(); };
    const SDL_GPUTextureSamplerBinding bindings[MCVulkanShaders::GroundSamplers] = {
        {handle(view ? kept.ViewColors : kept.Colors), scale.has_value() ? _Linear.get() : _Nearest.get()},
        {handle(view ? kept.ViewIndices : kept.Indices), _Nearest.get()},
        {view ? _Blank.Handle.get() : handle(kept.Weights), _Nearest.get()},
        {run.Palette.get(), _Nearest.get()},
        {handle(view ? kept.ViewStands : kept.Slots), _Nearest.get()},
    };

    SDL_BindGPUGraphicsPipeline(&pass, mode == KeptGroundMode::Over      ? pipelines.GroundOver.get()
                                       : mode == KeptGroundMode::Indices ? pipelines.GroundIndex.get()
                                                                         : pipelines.Ground.get());
    SDL_BindGPUFragmentSamplers(&pass, 0, bindings, MCVulkanShaders::GroundSamplers);
    SDL_PushGPUVertexUniformData(&commands, 0, &quad, sizeof(quad));
    SDL_PushGPUFragmentUniformData(&commands, 0, &ground, sizeof(ground));
    SDL_DrawGPUPrimitives(&pass, QuadVertices, 1, 0, 0);

    // The draws that follow read their own buffer, bound again. SDL's Metal driver takes this draw, which reads none,
    // as having bound one, and binds a buffer again only when it is another: so the terrain's goes first.
    for (SDL_GPUBuffer* const buffer : {_TerrainMesh.Cells.get(), _DrawBuffer.get()})
    {
        if (buffer != nullptr)
        {
            SDL_BindGPUVertexStorageBuffers(&pass, 0, &buffer, 1);
        }
    }
}

// The frame ----------------------------------------------------------------------------------------------------------

uint64_t MCVulkanRenderer::StampOf(const std::shared_ptr<SDL_GPUTexture>& texture)
{
    if (texture == nullptr)
    {
        return 0;
    }

    TextureStamp& stamp = _TextureStamps[texture.get()];

    // A texture made where one let go was has a stamp of its own.
    if (stamp.Stamp == 0 || stamp.Texture.owner_before(texture) || texture.owner_before(stamp.Texture))
    {
        stamp.Texture = texture;
        stamp.Stamp = ++_LastStamp;
    }

    return stamp.Stamp;
}

void MCVulkanRenderer::Restamp(const std::shared_ptr<SDL_GPUTexture>& texture)
{
    if (texture != nullptr)
    {
        TextureStamp& stamp = _TextureStamps[texture.get()];
        stamp.Texture = texture;
        stamp.Stamp = ++_LastStamp;
    }
}

auto MCVulkanRenderer::PlanKept(const FrameRun& run, std::span<const uint32_t> order,
                                const std::function<uint64_t(uint16_t surface, const Record& record)>& recordUniforms)
    -> std::vector<KeptPlan>
{
    // The textures' stamps a while: those gone go once there are twice as many as after the last pruning.
    constexpr size_t FewestPruned = 1024;

    if (_TextureStamps.size() > 2 * std::max(_StampsPruned, FewestPruned))
    {
        std::erase_if(_TextureStamps, [](const auto& entry) { return entry.second.Texture.expired(); });
        _StampsPruned = _TextureStamps.size();
    }

    // Which surfaces the frame draws on, and those it wipes first whose draws read only what the tiles follow: not
    // the target's copy (pixels of other tiles), a terrain layer, glints or stands (kept apart from the tiles).
    std::vector<KeptPlan> plans(_RunSurfaces.size());
    std::vector<bool> drawn(_RunSurfaces.size(), false);
    std::vector<bool> keepable(_RunSurfaces.size(), KeepSurfaces);

    for (const uint32_t at : order)
    {
        const Record& record = run.Records[at];
        const uint16_t index = record.SurfaceIndex;
        const Surface& surface = _RunSurfaces[index];

        // A surface made this frame starts again (drawn whole).
        if (record.Resize)
        {
            keepable[index] = false;
            continue;
        }

        if (!drawn[index])
        {
            drawn[index] = true;
            keepable[index] = keepable[index] && surface.Target.Handle != nullptr && !surface.CatchesLight &&
                              !surface.Folds && WipeColor(run, record, surface).has_value();
        }

        if (record.TerrainDraw >= 0 || record.ReadsCopy || record.Source == SourceKind::TargetCopy)
        {
            keepable[index] = false;
        }
    }

    for (size_t i = 0; i < plans.size(); ++i)
    {
        if (keepable[i] && drawn[i])
        {
            const Surface& surface = _RunSurfaces[i];
            plans[i].Columns = (surface.MappedWidth + KeptTile - 1) / KeptTile;
            const uint32_t rows = (surface.MappedHeight + KeptTile - 1) / KeptTile;
            plans[i].Tiles.assign(static_cast<size_t>(plans[i].Columns) * rows, KeptTileSeed);
        }
    }

    // What every draw reads besides its source: the colour tables, the alpha colours, the tables' fits and the palette.
    const uint64_t bound =
        HashOn(HashOn(HashOn(HashOn(KeptTileSeed, StampOf(run.Tables)), StampOf(run.Alpha)), StampOf(run.Fits)),
               StampOf(run.Palette));

    // Each tile's hash: the hashes of the draws over it in turn, each of what it reads and how it draws. And where in
    // the order each surface is last drawn on, and where a kept surface's draws read another (for the kept check).
    struct SurfaceRead
    {
        uint16_t Reader = 0;
        uint16_t Read = 0;
        size_t Position = 0;
    };

    std::vector<size_t> lastDrawn(_RunSurfaces.size(), 0);
    std::vector<SurfaceRead> surfaceReads;

    for (size_t position = 0; position < order.size(); ++position)
    {
        const Record& record = run.Records[order[position]];
        lastDrawn[record.SurfaceIndex] = position;
        const uint16_t index = record.SurfaceIndex;
        Surface& surface = _RunSurfaces[index];
        KeptPlan& plan = plans[index];

        if (!record.Resize && keepable[index])
        {
            uint64_t source = 0;

            if (record.Source == SourceKind::Atlas)
            {
                source = StampOf(run.Pages[record.SourceIndex]);
            }
            else if (record.Source == SourceKind::Picture)
            {
                const FramePicture& picture = run.Pictures[record.SourceIndex];
                source = HashOn(StampOf(picture.Texture), StampOf(picture.HdColors));
            }
            else if (record.Source == SourceKind::Surface)
            {
                source = _RunSurfaces[record.SourceIndex].Stamp;
                surfaceReads.push_back(SurfaceRead{index, static_cast<uint16_t>(record.SourceIndex), position});
            }

            const uint64_t how =
                static_cast<uint64_t>(record.Source) | static_cast<uint64_t>(record.Blend) << 8 |
                static_cast<uint64_t>(record.IndexOnly) << 9 | static_cast<uint64_t>(record.Shadow) << 10 |
                static_cast<uint64_t>(record.Marks) << 11 | static_cast<uint64_t>(record.Variant) << 12;
            const uint64_t reads = HashOn(HashOn(HashOn(bound, source), how), recordUniforms(index, record));
            const MCRect shown{0, 0, static_cast<int32_t>(surface.MappedWidth) - 1,
                               static_cast<int32_t>(surface.MappedHeight) - 1};

            for (uint32_t d = record.First; d < record.First + record.Count; ++d)
            {
                DrawFields draw = run.Draws[d];
                uint64_t hash = reads;

                // Written pixels are read from the frame's strip: their row's pixels, not its place.
                if (record.Source == SourceKind::Strip)
                {
                    hash = XXH3_64bits_withSeed(&run.StripPixels[static_cast<size_t>(draw[5]) * StripWidth], StripWidth,
                                                hash);
                    draw[5] = 0;
                }

                hash = XXH3_64bits_withSeed(draw.data(), sizeof(draw), hash);
                const MCRect covered = Intersection(MCRect{draw[0], draw[1], draw[2], draw[3]}, shown);

                if (Empty(covered))
                {
                    continue;
                }

                for (int32_t y = covered.Y0 / KeptTile; y <= covered.Y1 / KeptTile; ++y)
                {
                    for (int32_t x = covered.X0 / KeptTile; x <= covered.X1 / KeptTile; ++x)
                    {
                        uint64_t& tile = plan.Tiles[static_cast<size_t>(y) * plan.Columns + static_cast<size_t>(x)];
                        tile = HashOn(tile, hash);
                    }
                }
            }
        }

        // What it holds once the record has drawn: new, for the draws that read it after.
        surface.Stamp = ++_LastStamp;
    }

    // A kept surface whose draws read another drawn on after them.
    for (const SurfaceRead& read : surfaceReads)
    {
        plans[read.Reader].ReadsChanging = plans[read.Reader].ReadsChanging || lastDrawn[read.Read] > read.Position;
    }

    // How each surface drawn on is drawn: as recorded; whole, its tiles new; only the tiles that changed; or not.
    for (size_t i = 0; i < plans.size(); ++i)
    {
        Surface& surface = _RunSurfaces[i];
        KeptPlan& plan = plans[i];

        if (!drawn[i])
        {
            continue;
        }

        const bool held =
            surface.TilesHeld && surface.TileColumns == plan.Columns && surface.Tiles.size() == plan.Tiles.size();
        // Not held until the frame has run.
        surface.TilesHeld = false;

        if (!keepable[i])
        {
            continue;
        }

        if (!held)
        {
            plan.Mode = KeptMode::Whole;
            continue;
        }

        std::vector<MCRect> changed = ChangedTiles(plan.Tiles, surface.Tiles, plan.Columns);
        plan.Changed = std::ranges::fold_left(changed | std::views::transform(Area), int64_t{0}, std::plus{});

        if (plan.Changed == 0)
        {
            plan.Mode = KeptMode::Unchanged;
            continue;
        }

        if (plan.Changed * 100 > static_cast<int64_t>(plan.Tiles.size()) * KeptMostPercent)
        {
            plan.Mode = KeptMode::Whole;
            continue;
        }

        if (changed.size() > KeptMostRects)
        {
            changed.assign(1, std::ranges::fold_left(changed, MCRect{0, 0, -1, -1}, Union));
        }

        plan.Mode = KeptMode::Tiled;
        const MCRect shown{0, 0, static_cast<int32_t>(surface.MappedWidth) - 1,
                           static_cast<int32_t>(surface.MappedHeight) - 1};
        const MCRect target{0, 0, static_cast<int32_t>(surface.Target.Width) - 1,
                            static_cast<int32_t>(surface.Target.Height) - 1};

        for (const MCRect& tiles : changed)
        {
            const MCRect window = Intersection(MCRect{tiles.X0 * KeptTile, tiles.Y0 * KeptTile,
                                                      (tiles.X1 + 1) * KeptTile - 1, (tiles.Y1 + 1) * KeptTile - 1},
                                               shown);
            const MCRect scissor =
                Intersection(DrawnPixels(window, {surface.MappedWidth, surface.MappedHeight},
                                         {surface.Target.Width, surface.Target.Height}, surface.Offset),
                             target);

            if (!Empty(scissor))
            {
                plan.Rects.push_back(window);
                plan.Scissors.push_back(
                    SDL_Rect{scissor.X0, scissor.Y0, scissor.X1 - scissor.X0 + 1, scissor.Y1 - scissor.Y0 + 1});
            }
        }
    }

    return plans;
}

auto MCVulkanRenderer::CompareKept() -> std::expected<KeptComparison, std::string>
{
    WaitForRunning();
    KeptComparison comparison;
    constexpr uint32_t BytesPerPixel = 4;

    for (const KeptCheck& check : _KeptChecks)
    {
        const Surface& surface = _RunSurfaces[check.Surface];

        if (surface.Target.Handle == nullptr || surface.Target.Width != check.Colors.Width ||
            surface.Target.Height != check.Colors.Height)
        {
            continue;
        }

        const std::array<std::reference_wrapper<const Texture>, 4> textures{surface.Target, surface.Index, check.Colors,
                                                                            check.Indices};
        auto downloaded = DownloadTextures(textures, BytesPerPixel);

        if (!downloaded)
        {
            return std::unexpected(std::format("MCVulkanRenderer: surface {}'s kept pixels aren't read back: {}",
                                               check.Surface, downloaded.error()));
        }

        const std::vector<std::vector<uint8_t>>& pixels = *downloaded;
        const size_t count = pixels[0].size() / BytesPerPixel;
        ++comparison.Surfaces;
        comparison.Pixels += static_cast<int64_t>(count);

        for (size_t p = 0; p < count; ++p)
        {
            const size_t at = p * BytesPerPixel;
            comparison.DifferentColors += std::memcmp(&pixels[0][at], &pixels[2][at], BytesPerPixel) != 0 ? 1 : 0;
            comparison.DifferentIndices += std::memcmp(&pixels[1][at], &pixels[3][at], BytesPerPixel) != 0 ? 1 : 0;
        }
    }

    _KeptChecks.clear();
    return comparison;
}

auto MCVulkanRenderer::CompareKeptGround() -> std::expected<std::optional<GroundComparison>, std::string>
{
    WaitForRunning();
    GroundCheck& check = _GroundCheck;

    if (!check.Taken)
    {
        return std::nullopt;
    }

    check.Taken = false;
    constexpr uint32_t BytesPerPixel = 4;
    constexpr size_t Alpha = 3;
    // How far a colour may round apart in a channel (bytes).
    constexpr int32_t Rounding = 1;
    const std::array<std::reference_wrapper<const Texture>, 5> textures{
        check.LaidColors, check.LaidIndices, check.DrawnColors, check.DrawnIndices, check.FirstColors};
    auto downloaded = DownloadTextures(textures, BytesPerPixel);

    if (!downloaded)
    {
        return std::unexpected(std::format("MCVulkanRenderer: the kept ground's check ({}x{}) isn't read back: {}",
                                           check.DrawnColors.Width, check.DrawnColors.Height, downloaded.error()));
    }

    const std::vector<std::vector<uint8_t>>& pixels = *downloaded;
    const std::vector<uint8_t>& laidColors = pixels[0];
    const std::vector<uint8_t>& laidIndices = pixels[1];
    const std::vector<uint8_t>& drawnColors = pixels[2];
    const std::vector<uint8_t>& drawnIndices = pixels[3];
    const std::vector<uint8_t>& firstColors = pixels[4];
    const auto width = static_cast<int32_t>(check.DrawnColors.Width);
    const auto height = static_cast<int32_t>(check.DrawnColors.Height);
    const auto count = static_cast<size_t>(width) * static_cast<size_t>(height);

    if (std::ranges::any_of(pixels,
                            [&](const std::vector<uint8_t>& read) { return read.size() != count * BytesPerPixel; }))
    {
        return std::unexpected(std::format("MCVulkanRenderer: the kept ground's check read back {}x{} pixels in parts "
                                           "of other sizes",
                                           width, height));
    }

    // The pixels the seam pass changes, and those within SeamMargin of them (where both passes' colours clip alike, it
    // may change one unseen).
    constexpr int32_t SeamMargin = 2;
    std::vector<uint8_t> changed(count);

    for (size_t p = 0; p < count; ++p)
    {
        changed[p] = std::memcmp(&firstColors[p * BytesPerPixel], &drawnColors[p * BytesPerPixel], BytesPerPixel) != 0;
    }

    const auto nearSeam = [&](int32_t x, int32_t y)
    {
        for (int32_t row = std::max(y - SeamMargin, 0); row <= std::min(y + SeamMargin, height - 1); ++row)
        {
            for (int32_t column = std::max(x - SeamMargin, 0); column <= std::min(x + SeamMargin, width - 1); ++column)
            {
                if (changed[static_cast<size_t>(row) * static_cast<size_t>(width) + static_cast<size_t>(column)] != 0)
                {
                    return true;
                }
            }
        }

        return false;
    };

    GroundComparison comparison;

    for (size_t p = 0; p < count; ++p)
    {
        const size_t at = p * BytesPerPixel;

        if (drawnColors[at + Alpha] != UINT8_MAX)
        {
            continue;
        }

        int32_t difference = 0;

        for (size_t channel = 0; channel < BytesPerPixel; ++channel)
        {
            difference = std::max(difference, std::abs(static_cast<int32_t>(laidColors[at + channel]) -
                                                       static_cast<int32_t>(drawnColors[at + channel])));
        }

        const bool seam = nearSeam(static_cast<int32_t>(p % static_cast<size_t>(width)),
                                   static_cast<int32_t>(p / static_cast<size_t>(width)));

        ++comparison.Pixels;
        comparison.Cycled +=
            static_cast<uint32_t>(drawnIndices[at]) - MCGpuChannels::FirstWaterColor < MCGpuChannels::WaterColors ? 1
                                                                                                                  : 0;
        comparison.DifferentIndices += laidIndices[at] != drawnIndices[at] ? 1 : 0;

        if (seam)
        {
            ++comparison.Seam;
            comparison.DifferentSeamColors += difference > Rounding ? 1 : 0;
            comparison.MostSeamDifference = std::max(comparison.MostSeamDifference, difference);
        }
        else
        {
            comparison.DifferentColors += difference > Rounding ? 1 : 0;
            comparison.MostDifference = std::max(comparison.MostDifference, difference);
        }
    }

    return comparison;
}

void MCVulkanRenderer::TakeCopy(SDL_GPUCommandBuffer& commands, Surface& surface, const MCRect& rect)
{
    surface.Copied = rect;
    surface.DrawnSinceCopy.clear();

    if (Empty(rect))
    {
        return;
    }

    // The drawn pixels showing the rectangle's window pixels, and one more each way (a drawn pixel near the edge may
    // show either side of it).
    const int64_t windowWidth = std::max<int64_t>(surface.MappedWidth, 1);
    const int64_t windowHeight = std::max<int64_t>(surface.MappedHeight, 1);
    const int64_t drawnWidth = surface.Target.Width;
    const int64_t drawnHeight = surface.Target.Height;
    const auto x0 = static_cast<int32_t>(std::max<int64_t>(rect.X0 * drawnWidth / windowWidth - 1, 0));
    const auto y0 = static_cast<int32_t>(std::max<int64_t>(rect.Y0 * drawnHeight / windowHeight - 1, 0));
    const auto x1 = static_cast<int32_t>(
        std::min<int64_t>((static_cast<int64_t>(rect.X1) + 1) * drawnWidth / windowWidth + 1, drawnWidth - 1));
    const auto y1 = static_cast<int32_t>(
        std::min<int64_t>((static_cast<int64_t>(rect.Y1) + 1) * drawnHeight / windowHeight + 1, drawnHeight - 1));

    if (x1 < x0 || y1 < y0)
    {
        return;
    }

    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(&commands);
    SDL_GPUTextureLocation from{};
    from.texture = surface.Index.Handle.get();
    from.x = static_cast<uint32_t>(x0);
    from.y = static_cast<uint32_t>(y0);
    SDL_GPUTextureLocation to = from;
    to.texture = surface.Copy.Handle.get();
    SDL_CopyGPUTextureToTexture(pass, &from, &to, static_cast<uint32_t>(x1 - x0 + 1),
                                static_cast<uint32_t>(y1 - y0 + 1), 1, false);
    SDL_EndGPUCopyPass(pass);
}

void MCVulkanRenderer::SetScreenScale(MCOptionalRef<const MCWindow> screen, float scaleX, float scaleY, int32_t right,
                                      int32_t bottom)
{
    _ScaledScreen = screen && (scaleX > 1.0f || scaleY > 1.0f) ? SurfaceKeyOf(screen->get()) : MCAddressKey();
    _ScreenScaleX = scaleX;
    _ScreenScaleY = scaleY;
    _ScreenRight = right;
    _ScreenBottom = bottom;
}

void MCVulkanRenderer::PlaceSurfaces(std::span<const MCUnderlay> underlays)
{
    for (Surface& surface : _Surfaces)
    {
        surface.DrawnWidth = surface.RecordedWidth;
        surface.DrawnHeight = surface.RecordedHeight;
        surface.MappedWidth = surface.RecordedWidth;
        surface.MappedHeight = surface.RecordedHeight;

        if (!surface.Key)
        {
            continue;
        }

        // Port-only: a sharp screen, drawn at the size it's shown as far as the view reaches.
        if (surface.Key == _ScaledScreen && surface.RecordedWidth > 0 && surface.RecordedHeight > 0)
        {
            surface.MappedWidth =
                std::clamp(static_cast<uint32_t>(std::max(_ScreenRight, 1)), 1u, surface.RecordedWidth);
            surface.MappedHeight =
                std::clamp(static_cast<uint32_t>(std::max(_ScreenBottom, 1)), 1u, surface.RecordedHeight);
            surface.DrawnWidth = static_cast<uint32_t>(
                std::max(1L, std::lround(static_cast<float>(surface.MappedWidth) * _ScreenScaleX)));
            surface.DrawnHeight = static_cast<uint32_t>(
                std::max(1L, std::lround(static_cast<float>(surface.MappedHeight) * _ScreenScaleY)));
            continue;
        }

        for (const MCUnderlay& underlay : underlays)
        {
            if (SourceSurfaceKey(underlay) == surface.Key && !Empty(underlay.Rect))
            {
                surface.DrawnWidth = static_cast<uint32_t>(std::max(
                    1L, std::lround(static_cast<float>(underlay.Rect.X1 - underlay.Rect.X0 + 1) * _UnderlayScaleX)));
                surface.DrawnHeight = static_cast<uint32_t>(std::max(
                    1L, std::lround(static_cast<float>(underlay.Rect.Y1 - underlay.Rect.Y0 + 1) * _UnderlayScaleY)));
                break;
            }
        }
    }
}

std::expected<void, std::string> MCVulkanRenderer::MakeSurfaceTextures(SDL_GPUCommandBuffer& commands, Surface& surface,
                                                                       SDL_Color blank)
{
    constexpr SDL_GPUTextureUsageFlags target = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
    // Port-only: at the drawn size it has (its window's size changed alone: a zoom easing), its textures are kept, its
    // next pass starting it blank and its glints and stands holding nothing, not made or cleared again.
    const auto drawnAt = [&surface](const Texture& texture)
    {
        return texture.Handle != nullptr && texture.Width == surface.DrawnWidth &&
               texture.Height == surface.DrawnHeight;
    };

    const bool kept = drawnAt(surface.Target) && drawnAt(surface.Index) && drawnAt(surface.Copy);

    for (auto made : {EnsureTexture(surface.Target, MCHolder::GpuTargets, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, target,
                                    surface.DrawnWidth, surface.DrawnHeight),
                      EnsureTexture(surface.Index, MCHolder::GpuTargets, IndexFormat, target, surface.DrawnWidth,
                                    surface.DrawnHeight),
                      EnsureTexture(surface.Copy, MCHolder::GpuTargets, IndexFormat, SDL_GPU_TEXTUREUSAGE_SAMPLER,
                                    surface.DrawnWidth, surface.DrawnHeight)})
    {
        if (!made)
        {
            return made;
        }
    }

    surface.GlintsHeld = false;
    surface.StandsHeld = false;

    if (kept)
    {
        surface.Blank = true;
    }
    else
    {
        // Port-only (HD weather): the glints go, made again at the new size by the next pass that draws into them;
        // port-only, the stands too.
        Release(surface.Glints);
        Release(surface.Stands);
        SDL_GPUColorTargetInfo clear[PlainTargets]{};
        clear[0].texture = surface.Target.Handle.get();
        clear[1].texture = surface.Index.Handle.get();
        ClearBlank(clear, blank);

        for (SDL_GPUColorTargetInfo& info : clear)
        {
            info.store_op = SDL_GPU_STOREOP_STORE;
        }

        SDL_EndGPURenderPass(SDL_BeginGPURenderPass(&commands, clear, PlainTargets, nullptr));
        surface.Blank = false;
    }

    surface.Copied = MCRect{0, 0, -1, -1};
    surface.DrawnSinceCopy.clear();
    // Port-only (the kept surfaces): it holds nothing a frame drew.
    surface.TilesHeld = false;
    surface.Stamp = ++_LastStamp;
    return {};
}

std::expected<void, std::string> MCVulkanRenderer::Execute(SDL_GPUCommandBuffer& commands,
                                                           std::span<const MCUnderlay> underlays)
{
    // On this thread: a frame running on another (the presenter's) finishes first.
    WaitForRunning();
    auto sealed = Seal(underlays);

    if (!sealed)
    {
        return std::unexpected(sealed.error());
    }

    if (*sealed == nullptr)
    {
        return {};
    }

    auto ran = Run(commands, **sealed);
    Recycle(std::move(*sealed));
    return ran;
}

void MCVulkanRenderer::DestroyRun::operator()(FrameRun* run) const
{
    delete run;
}

void MCVulkanRenderer::WaitForRunning() const
{
    if (WaitForRun)
    {
        WaitForRun();
    }
}

auto MCVulkanRenderer::Seal(std::span<const MCUnderlay> underlays) -> std::expected<SealedFrame, std::string>
{
    if (!_Recording && _Run->Uploads.empty())
    {
        return SealedFrame();
    }

    BeginRecording();
    PlaceSurfaces(underlays);

    // Port-only: each surface's drawn grid, from the last terrain layer drawn on it at its sizes now (MCDrawnGrid).
    for (Surface& surface : _Surfaces)
    {
        surface.Offset = {};

        if (surface.GridOrigin.has_value())
        {
            surface.Offset = {MCDrawnGrid::Offset((*surface.GridOrigin)[0], surface.MappedWidth, surface.DrawnWidth,
                                                  surface.GridFraction[0]),
                              MCDrawnGrid::Offset((*surface.GridOrigin)[1], surface.MappedHeight, surface.DrawnHeight,
                                                  surface.GridFraction[1])};
        }

        surface.GridPlaced = false;
    }

    // Port-only (HD weather), for the tests: every surface drawn as one whose draws catch light.
    if (GlintsEveryFrame)
    {
        for (Surface& surface : _Surfaces)
        {
            surface.CatchesLight = true;
        }
    }

    // The new tables (before the palette goes up: a colour change refits them all).
    if (auto uploaded = UploadTables(); !uploaded)
    {
        return std::unexpected(uploaded.error());
    }

    if (_AlphaColorsChanged)
    {
        UploadAlphaColors();
    }

    // The HD art pack's colours go in the palette's second row; they change with the pack in use.
    if (const uint64_t pack = MCHdArt::Active() ? MCHdArt::PackVersion() : 0; pack != _HdPaletteVersion)
    {
        _HdPaletteVersion = pack;
        _ColorsChanged = true;
    }

    if (_ColorsChanged)
    {
        const std::span<uint8_t> palette =
            QueueUpload(_PaletteTexture.Handle, 0, 0, 256, PaletteRows, static_cast<uint32_t>(PaletteTexelBytes));
        const auto& madeWith = _HdPaletteVersion != 0 ? MCHdArt::MadeWith() : std::nullopt;
        // Port-only (the expansion's palette): a palette that recolours the pack's marks the pack's row (its A) for the
        // HD ground (shaders/channels.hlsli's RecolouredPaletteEntries).
        const bool recolouring = madeWith.has_value() &&
                                 RecolouredEntries(*madeWith, _BeforeColors) >= MCGpuChannels::RecolouredPaletteEntries;
        const auto texel = [&](uint32_t row, size_t entry)
        { return palette.subspan((row * _Colors.size() + entry) * PaletteTexelBytes, PaletteTexelBytes); };
        const auto put = [](std::span<uint8_t> to, const SDL_Color& color)
        { std::ranges::copy(std::array<uint8_t, PaletteTexelBytes>{color.r, color.g, color.b, color.a}, to.begin()); };

        for (size_t i = 0; i < _Colors.size(); ++i)
        {
            const std::span<uint8_t> shown = texel(ShownRow, i);
            const std::span<uint8_t> then = texel(MadeWithRow, i);
            put(shown, {_Colors[i].r, _Colors[i].g, _Colors[i].b, 255});

            if (madeWith.has_value())
            {
                std::copy_n(madeWith->begin() + static_cast<ptrdiff_t>(i * 3), 3, then.begin());
                then[3] = recolouring ? 0 : 255;
            }
            else
            {
                std::ranges::copy(shown, then.begin());
            }

            put(texel(BeforeRow, i), _BeforeColors[i]);
            put(texel(BrighteningRow, i), _BrighteningColors[i]);
        }

        _ColorsChanged = false;
    }

    // What the run reads of the renderer's state and the game's, as it stands now: the recording of the next frame
    // changes none of it.
    FrameRun& run = *_Run;
    run.Surfaces.resize(_Surfaces.size());

    for (size_t i = 0; i < _Surfaces.size(); ++i)
    {
        const Surface& surface = _Surfaces[i];
        SealedSurface& sealed = run.Surfaces[i];
        sealed.Key = surface.Key;
        sealed.RecordedWidth = surface.RecordedWidth;
        sealed.RecordedHeight = surface.RecordedHeight;
        sealed.MappedWidth = surface.MappedWidth;
        sealed.MappedHeight = surface.MappedHeight;
        sealed.DrawnWidth = surface.DrawnWidth;
        sealed.DrawnHeight = surface.DrawnHeight;
        sealed.Offset = surface.Offset;
        sealed.CatchesLight = surface.CatchesLight;
        sealed.Folds = surface.Folds;

        // The kept surfaces are drawn first (the fog of war, which the terrain layer reads), then those shown as
        // underlays (the screen's see-through draws read them finished), then the rest.
        if (const std::shared_ptr<MCWindow> window = surface.Window.lock();
            surface.Key && window != nullptr && MCRenderer::KeptSurface(*window))
        {
            sealed.Rank = 0;
        }
        else
        {
            sealed.Rank = std::ranges::any_of(underlays, [&](const MCUnderlay& underlay)
                                              { return SourceSurfaceKey(underlay) == surface.Key; })
                              ? 1
                              : 2;
        }

        // On a surface shown over an underlay, the key is drawn transparent.
        sealed.KeyClear = std::ranges::any_of(underlays, [&](const MCUnderlay& underlay)
                                              { return surface.Key && TargetSurfaceKey(underlay) == surface.Key; });
    }

    run.Pages.clear();

    for (const Page& page : _Pages)
    {
        run.Pages.push_back(page.Texture.Handle);
    }

    run.Tables = _TableTexture.Handle;
    run.Alpha = _AlphaTexture.Handle;
    run.Fits = _FitTexture.Handle;
    run.Palette = _PaletteTexture.Handle;
    run.Colors = _Colors;
    run.Cycle = _Cycle;
    run.HdPaletteVersion = _HdPaletteVersion;
    run.Look = {GHdLighting != HdLightingOff ? std::clamp(MCSceneLights::ShownLighting().GlowOvals, 0.0f, 1.0f) : 1.0f,
                GHdSunShadows != 0 ? std::clamp(MCSceneLights::ShownLighting().SunShadow, 0.0f, 1.0f) : 0.0f,
                MCSceneLights::RecastsSunShadows() ? 1.0f : 0.0f};

    // Port-only (HD movies): the movie pictures given a frame have their colours made as the frame runs (those let
    // go too, which the frame's draws still read).
    const auto convert = [&run](MoviePicture& movie)
    {
        if (movie.Convert)
        {
            run.Conversions.push_back(
                MovieConversion{movie.Shown.HdColors, movie.Luma, movie.Blue, movie.Red, movie.Factors});
            movie.Convert = false;
        }
    };

    for (MoviePicture& movie : _HdMovies | std::views::values)
    {
        convert(movie);
    }

    for (MoviePicture& movie : run.RetiredMovies)
    {
        convert(movie);
    }

    // Port-only (KeepGround): each terrain layer's fog of war's flags and haze tables, as they are now.
    for (TerrainDraw& draw : run.TerrainDraws)
    {
        if (const std::shared_ptr<MCWindow> fog = _Surfaces[draw.FogIndex].Window.lock();
            fog != nullptr && !fog->Bytes().empty())
        {
            draw.Seen.resize(fog->Bytes().size());
            std::ranges::transform(fog->Bytes(), draw.Seen.begin(),
                                   [](uint8_t flag) { return flag == UINT8_MAX ? uint8_t{1} : uint8_t{0}; });
            draw.FogColumns = fog->XMax + 1;
        }

        for (size_t k = 0; k < std::size(draw.HazeRows); ++k)
        {
            std::optional<std::array<uint8_t, 256>>& table = draw.HazeTables[k];
            table.reset();

            if (const size_t at = static_cast<size_t>(draw.HazeRows[k]) * 256; at + 256 <= _Tables.size())
            {
                std::copy_n(_Tables.begin() + static_cast<ptrdiff_t>(at), 256, table.emplace().begin());
            }
        }
    }

    // The recording's end of the frame.
    for (Surface& surface : _Surfaces)
    {
        surface.LastBlended = std::move(surface.Blended);
        surface.Blended.clear();
        surface.CatchesLight = false;
        surface.Folds = false;
    }

    if (MCFrameLog::Enabled() && (_FrameUploads.Pictures > 0 || _FrameUploads.AtlasImages > 0))
    {
        MCFrameLog::Note(std::format("GPU uploads: {} pictures ({} bytes), {} atlas images ({} bytes)",
                                     _FrameUploads.Pictures, _FrameUploads.PictureBytes, _FrameUploads.AtlasImages,
                                     _FrameUploads.AtlasBytes));
    }

    _LastFrameUploads = _FrameUploads;
    _FrameUploads = UploadTally{};
    _Recording = false;
    ++_Frame;
    // The keyed pictures' draws are the run's.
    _KeyedPictures.clear();
    SealedFrame sealed = std::move(_Run);
    _Run = _SpareRun != nullptr ? std::move(_SpareRun) : NewRun();
    return sealed;
}

auto MCVulkanRenderer::NewRun() const -> SealedFrame
{
    SealedFrame run(new FrameRun);
    run->Staging = MCUploadBatch(_Device, _Slots, MCUploadSlots::MCKind::Frame);
    return run;
}

void MCVulkanRenderer::Recycle(SealedFrame run)
{
    if (run == nullptr)
    {
        return;
    }

    EmptyRun(*run);

    if (_SpareRun == nullptr)
    {
        _SpareRun = std::move(run);
    }
}

void MCVulkanRenderer::EmptyRun(FrameRun& run)
{
    run.Records.clear();
    run.Draws.clear();
    run.DrawNext.clear();
    run.DrawsMoved = false;
    run.Uploads.clear();
    // A run that ran sent its uploads' slots; one dropped gives them back.
    run.Staging.Clear();

    run.TerrainDraws.clear();
    run.Pictures.clear();
    run.StripPixels.clear();
    run.StripRows = 0;
    // The commands that read what was let go are submitted, or never will be (SDL frees it once the GPU is done).
    run.Retired.clear();
    run.RetiredMovies.clear();
    run.Conversions.clear();
    run.CoverageMarks.clear();
    run.Pages.clear();
    run.Tables.reset();
    run.Alpha.reset();
    run.Fits.reset();
    run.Palette.reset();
}

std::expected<void, std::string> MCVulkanRenderer::Run(SDL_GPUCommandBuffer& commands, FrameRun& run)
{
    // Emptied whatever happens: a frame that fails is dropped (the game draws the next whole).
    struct Emptied
    {
        MCVulkanRenderer& Renderer;
        FrameRun& Run;

        ~Emptied() { Renderer.EmptyRun(Run); }
    } emptied{*this, run};

    // The surfaces as the frame was sealed: a surface keeps its place for good, its textures the run's own.
    if (_RunSurfaces.size() < run.Surfaces.size())
    {
        _RunSurfaces.resize(run.Surfaces.size());
    }

    for (size_t i = 0; i < run.Surfaces.size(); ++i)
    {
        const SealedSurface& sealed = run.Surfaces[i];
        Surface& surface = _RunSurfaces[i];
        surface.Key = sealed.Key;
        surface.RecordedWidth = sealed.RecordedWidth;
        surface.RecordedHeight = sealed.RecordedHeight;
        surface.MappedWidth = sealed.MappedWidth;
        surface.MappedHeight = sealed.MappedHeight;
        surface.DrawnWidth = sealed.DrawnWidth;
        surface.DrawnHeight = sealed.DrawnHeight;
        surface.Offset = sealed.Offset;
        surface.CatchesLight = sealed.CatchesLight;
        surface.Folds = sealed.Folds;
    }

    // The frame's written pixels.
    if (run.StripRows > 0)
    {
        if (_Strip.Handle == nullptr || _Strip.Height < run.StripRows)
        {
            if (auto made = EnsureTexture(_Strip, MCHolder::GpuOther, SDL_GPU_TEXTUREFORMAT_R8_UNORM,
                                          SDL_GPU_TEXTUREUSAGE_SAMPLER, StripWidth,
                                          std::bit_ceil(std::max(run.StripRows, 64u)));
                !made)
            {
                return made;
            }
        }

        std::memcpy(QueueUpload(run, _Strip.Handle, 0, 0, StripWidth, run.StripRows, 1).data(), run.StripPixels.data(),
                    run.StripPixels.size());
    }

    // Port-only: the draws in their records' order.
    LayOutDraws(run);

    // Port-only (SPEC-memory.md's upload slots): the draws go up with the uploads, staged after them.
    const size_t drawBytes = run.Draws.size() * sizeof(run.Draws[0]);
    MCUploadBatch::MCStaged draws;

    if (drawBytes > 0)
    {
        draws = run.Staging.Stage(drawBytes, FrameLeaseBytes, false);
        std::memcpy(draws.Bytes.data(), run.Draws.data(), draws.Bytes.size());
    }

    if (drawBytes > 0 && (_DrawBuffer == nullptr || _DrawBufferSize < drawBytes))
    {
        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        info.size = static_cast<uint32_t>(drawBytes + drawBytes / 2);
        _DrawBuffer = MCGpuCounted::MakeBuffer(_Device, info, MCHolder::GpuOther);
        _DrawBufferSize = _DrawBuffer != nullptr ? info.size : 0;

        if (_DrawBuffer == nullptr)
        {
            return std::unexpected(SdlError("SDL_CreateGPUBuffer"));
        }
    }

    // Port-only: the uploads in order (a frame's picture kept before its texture goes up again reads it as it was),
    // then the draws, on a command buffer of their own submitted before the frame's (the GPU runs its queue in order),
    // whose fence frees their slots.
    const auto record = [&](SDL_GPUCopyPass& copyPass)
    {
        for (const Upload& upload : run.Uploads)
        {
            if (upload.Texture == nullptr)
            {
                continue;
            }

            if (upload.From != nullptr)
            {
                SDL_GPUTextureLocation from{};
                from.texture = upload.From.get();
                from.x = upload.X;
                from.y = upload.Y;
                SDL_GPUTextureLocation to{};
                to.texture = upload.Texture.get();
                to.x = upload.X;
                to.y = upload.Y;
                SDL_CopyGPUTextureToTexture(&copyPass, &from, &to, upload.Width, upload.Height, 1, false);
                continue;
            }

            // Nothing could hold its bytes (logged as staged): not sent.
            if (upload.Buffer != nullptr)
            {
                UploadRectangle(copyPass, *upload.Buffer, upload.Offset, upload.Width, *upload.Texture, upload.X,
                                upload.Y, upload.Width, upload.Height);
            }
        }

        if (draws.Buffer != nullptr)
        {
            SDL_GPUTransferBufferLocation source{draws.Buffer, draws.Offset};
            SDL_GPUBufferRegion destination{_DrawBuffer.get(), 0, static_cast<uint32_t>(drawBytes)};
            SDL_UploadToGPUBuffer(&copyPass, &source, &destination, false);
        }
    };

    if (!run.Uploads.empty() || drawBytes > 0)
    {
        if (auto sent = run.Staging.Submit(record); !sent)
        {
            return sent;
        }
    }

    // Port-only (the kept surfaces): what the uploads wrote is new to the draws that read it.
    for (const Upload& upload : run.Uploads)
    {
        Restamp(upload.Texture);
    }

    // A surface now drawn at another size (its window or the rectangle it's shown in changed) starts again.
    for (Surface& surface : _RunSurfaces)
    {
        if (surface.Key && surface.Target.Handle != nullptr &&
            (surface.Target.Width != surface.DrawnWidth || surface.Target.Height != surface.DrawnHeight))
        {
            if (auto made = MakeSurfaceTextures(commands, surface, run.Colors[0]); !made)
            {
                return made;
            }
        }
    }

    // Port-only (HD movies): the movies' new frames' colours, from the planes just uploaded, before any draw reads them.
    ConvertMovies(commands, run);
    // Port-only (KindHdSmooth): the new HD art frames' coverage, from their colours just uploaded, likewise.
    MarkHdCoverage(commands, run);

    for (const MovieConversion& movie : run.Conversions)
    {
        Restamp(movie.Colors.Handle);
    }

    // The kept surfaces first (the fog of war, which the terrain layer reads), then those shown as underlays (the
    // screen's see-through draws read them finished), then the rest.
    // (Each surface's rank was taken as the frame was sealed.)
    std::vector<int32_t> ranks(run.Surfaces.size());

    for (size_t i = 0; i < run.Surfaces.size(); ++i)
    {
        ranks[i] = run.Surfaces[i].Rank;
    }

    std::vector<uint32_t> order(run.Records.size());
    std::iota(order.begin(), order.end(), 0u);
    std::ranges::stable_sort(order, [&](uint32_t a, uint32_t b)
                             { return ranks[run.Records[a].SurfaceIndex] < ranks[run.Records[b].SurfaceIndex]; });

    SDL_GPURenderPass* pass = nullptr;
    int32_t passSurface = -1;
    FrameUniforms passFrame{};
    // Port-only: what the pass has bound and the command buffer has pushed (none: not yet), so a draw call binding
    // the same as the one before binds nothing again.
    SDL_GPUGraphicsPipeline* boundPipeline = nullptr;
    std::optional<std::array<SDL_GPUTextureSamplerBinding, DrawSamplers>> boundSamplers;
    std::optional<FrameUniforms> pushedFrame;
    const auto forgetBound = [&]
    {
        boundPipeline = nullptr;
        boundSamplers.reset();
        pushedFrame.reset();
    };

    // The surfaces a pass has begun on this frame.
    std::vector<bool> begun(_RunSurfaces.size(), false);
    const auto endPass = [&]
    {
        if (pass != nullptr)
        {
            SDL_EndGPURenderPass(pass);
            pass = nullptr;
            passSurface = -1;
        }
    };

    // A pass's frame uniforms: the frame's colours; on a surface shown over an underlay, the key is drawn transparent.
    const auto framePass = [&](uint16_t surface)
    {
        FrameUniforms frame{};
        frame.Cycle[0] = run.Cycle.First;
        frame.Cycle[1] = run.Cycle.Step;
        frame.Cycle[2] = run.Surfaces[surface].KeyClear ? 1 : 0;

        for (size_t i = 0; i < 8; ++i)
        {
            frame.CycleSources[i] = run.Cycle.Sources[i];
        }

        std::ranges::copy(run.Look, frame.Look);
        return frame;
    };

    // The clear a pass starting with a fill of all of a surface (its wipe, WipeColor) starts with instead of the fill:
    // what draw.pshader's Opaque writes for the fill's colour, none for the key on a surface shown over another (with
    // the pass's frame uniforms set).
    const auto clearToWipe = [&](std::span<SDL_GPUColorTargetInfo> targets, uint8_t wipe)
    {
        const SDL_Color shown = run.Colors[run.Cycle.Remap(wipe)];
        constexpr float Unit = 255.0f;
        targets[0].clear_color = passFrame.Cycle[2] != 0 && wipe == UINT8_MAX
                                     ? SDL_FColor{0.0f, 0.0f, 0.0f, 0.0f}
                                     : SDL_FColor{shown.r / Unit, shown.g / Unit, shown.b / Unit, 1.0f};
        targets[1].clear_color = SDL_FColor{wipe / Unit, 0.0f, 0.0f, 0.0f};
    };

    // The target's scale, and the source's when it is a surface.
    const auto scaleOf = [](const Surface& of, std::span<int32_t, 4> out)
    {
        out[0] = static_cast<int32_t>(std::max(of.MappedWidth, 1u));
        out[1] = static_cast<int32_t>(std::max(of.MappedHeight, 1u));
        out[2] = static_cast<int32_t>(std::max(of.Target.Width, 1u));
        out[3] = static_cast<int32_t>(std::max(of.Target.Height, 1u));
    };

    // A record's frame uniforms on a surface: the pass's, with the target's scale and the source's, and their drawn
    // grids' offsets (MCDrawnGrid).
    const auto recordFrame = [&](const Surface& surface, const Record& record, const FrameUniforms& pass)
    {
        FrameUniforms frame = pass;
        scaleOf(surface, frame.Scale);
        std::ranges::fill(frame.SourceScale, 1);
        frame.Offset[0] = surface.Offset[0];
        frame.Offset[1] = surface.Offset[1];

        if (record.Source == SourceKind::Surface && _RunSurfaces[record.SourceIndex].Index.Handle != nullptr)
        {
            const Surface& source = _RunSurfaces[record.SourceIndex];
            scaleOf(source, frame.SourceScale);
            frame.Offset[2] = source.Offset[0];
            frame.Offset[3] = source.Offset[1];
        }
        else if (record.Source == SourceKind::TargetCopy)
        {
            scaleOf(surface, frame.SourceScale);
            frame.Offset[2] = surface.Offset[0];
            frame.Offset[3] = surface.Offset[1];
        }

        return frame;
    };

    // Port-only (SPEC-kept-wrap.md): how far the draws drawBatch draws are moved on their target (drawn pixels), onto
    // a piece of the kept view; none elsewhere.
    std::array<int32_t, 2> batchMoved{};

    // Draws `count` draws from draw `first` on, which share `record`'s bindings, in render pass `into` on `surface`.
    const auto drawBatch =
        [&](SDL_GPURenderPass& into, Surface& surface, const Record& record, uint32_t first, uint32_t count)
    {
        SDL_GPUTexture* source = _Blank.Handle.get();

        switch (record.Source)
        {
            case SourceKind::None:
                break;
            case SourceKind::Atlas:
            {
                source = run.Pages[record.SourceIndex].get();
                break;
            }
            case SourceKind::Picture:
            {
                source = run.Pictures[record.SourceIndex].Texture.get();
                break;
            }
            case SourceKind::Surface:
            {
                if (_RunSurfaces[record.SourceIndex].Index.Handle != nullptr)
                {
                    source = _RunSurfaces[record.SourceIndex].Index.Handle.get();
                }
                break;
            }
            case SourceKind::TargetCopy:
            {
                source = surface.Copy.Handle.get();
                break;
            }
            case SourceKind::Strip:
            {
                source = _Strip.Handle.get();
                break;
            }
        }

        SDL_GPUTexture* hdColors = run.Palette.get();

        if (record.Source == SourceKind::Picture && run.Pictures[record.SourceIndex].HdColors != nullptr)
        {
            hdColors = run.Pictures[record.SourceIndex].HdColors.get();
        }

        const std::array<SDL_GPUTextureSamplerBinding, DrawSamplers> bindings{{
            {source, _Nearest.get()},
            {run.Tables.get(), _Nearest.get()},
            {run.Alpha.get(), _Nearest.get()},
            {run.Fits.get(), _Nearest.get()},
            {run.Palette.get(), _Nearest.get()},
            {hdColors, _Nearest.get()},
            {hdColors, _Nearest.get()},
            {run.Palette.get(), _Nearest.get()},
            {run.Palette.get(), _Nearest.get()},
        }};

        if (SDL_GPUGraphicsPipeline* const pipeline =
                record.Shadow ? PipelinesFor(surface).Shadow.get()
                              : PipelinesFor(surface).Draws[static_cast<size_t>(record.Variant)].For(record);
            pipeline != boundPipeline)
        {
            SDL_BindGPUGraphicsPipeline(&into, pipeline);
            boundPipeline = pipeline;
        }

        const auto sameBinding = [](const SDL_GPUTextureSamplerBinding& a, const SDL_GPUTextureSamplerBinding& b)
        { return a.texture == b.texture && a.sampler == b.sampler; };

        if (!boundSamplers.has_value() || !std::ranges::equal(*boundSamplers, bindings, sameBinding))
        {
            SDL_BindGPUFragmentSamplers(&into, 0, bindings.data(), DrawSamplers);
            boundSamplers = bindings;
        }

        const BatchUniforms batch{{static_cast<float>(surface.MappedWidth), static_cast<float>(surface.MappedHeight),
                                   static_cast<float>(surface.Target.Width), static_cast<float>(surface.Target.Height)},
                                  {first, 0, 0, 0},
                                  {surface.Offset[0], surface.Offset[1], batchMoved[0], batchMoved[1]}};
        SDL_PushGPUVertexUniformData(&commands, 0, &batch, sizeof(batch));
        FrameUniforms frame = recordFrame(surface, record, passFrame);
        frame.Moved[0] = batchMoved[0];
        frame.Moved[1] = batchMoved[1];

        if (!pushedFrame.has_value() || std::memcmp(&*pushedFrame, &frame, sizeof(frame)) != 0)
        {
            SDL_PushGPUFragmentUniformData(&commands, 0, &frame, sizeof(frame));
            pushedFrame = frame;
        }

        SDL_DrawGPUPrimitives(&into, 6, count, 0, 0);
        ++_FrameBatches;
    };

    // A render pass's start on a surface's size: the viewport, and the draws' buffer.
    const auto startPass = [&](SDL_GPURenderPass& started, const Surface& surface)
    {
        forgetBound();
        const SDL_GPUViewport viewport{
            0.0f, 0.0f, static_cast<float>(surface.Target.Width), static_cast<float>(surface.Target.Height),
            0.0f, 1.0f};
        SDL_SetGPUViewport(&started, &viewport);
        SDL_GPUBuffer* const drawBuffer = _DrawBuffer.get();
        SDL_BindGPUVertexStorageBuffers(&started, 0, &drawBuffer, 1);
    };

    // Port-only: the terrain layers each surface draws this frame (the kept ground is a surface's one), and the
    // surface whose kept ground holds the frame's, for its terrain layer to copy in.
    std::vector<uint32_t> terrainLayers(_RunSurfaces.size(), 0);
    int32_t keptSurface = -1;
    // Port-only (SPEC-kept-forest.md): the surface whose kept view holds the frame's ground and overlays, copied in for
    // its terrain layer, its overlays' records left out.
    int32_t viewSurface = -1;
    // Port-only (SPEC-kept-forest.md, part 2): the standing trees' records the view holds (by record), and the frame's
    // patches on the view's surface (drawn pixels): where a draw it doesn't hold comes before a tree it does.
    std::vector<uint8_t> treeInView;
    std::vector<MCRect> patches;
    // Port-only (SPEC-kept-forest.md): the drawn pixels each draw of the records the view holds can reach (each record's
    // draws in turn, from its first's, heldFirst), and each record's (heldBounds), for a part of it or a patch to draw
    // only the draws reaching it, not every record once a part.
    std::vector<MCRect> heldReach;
    std::vector<MCRect> heldBounds;
    std::vector<size_t> heldFirst;

    // Draws held record `index` (an overlay's or a tree's the view holds) into `pass` on `target`: in `part`, its draws
    // from the first to the last reaching it (the others draw none of its pixels), held to it when `scissor`; all of
    // them without a part. How many it drew.
    const auto drawHeld = [&](SDL_GPURenderPass& pass, Surface& target, uint32_t index,
                              const std::optional<MCRect>& part, bool scissor) -> uint32_t
    {
        const Record& record = run.Records[index];
        uint32_t from = 0;
        uint32_t to = record.Count;

        if (part.has_value())
        {
            const size_t at = heldFirst[index];

            if (!Overlaps(heldBounds[index], *part))
            {
                return 0;
            }

            while (from < to && !Overlaps(heldReach[at + from], *part))
            {
                ++from;
            }

            while (to > from && !Overlaps(heldReach[at + to - 1], *part))
            {
                --to;
            }

            if (from < to && scissor)
            {
                const SDL_Rect held{part->X0, part->Y0, part->X1 - part->X0 + 1, part->Y1 - part->Y0 + 1};
                SDL_SetGPUScissor(&pass, &held);
            }
        }

        if (from < to)
        {
            drawBatch(pass, target, record, record.First + from, to - from);
        }

        return to - from;
    };

    // Port-only (SPEC-kept-forest.md): each draw of `overlays` (records on `surface`, in order) with its key, everything
    // it draws with: the palette as shown and the HD art pack's colours, its source, how and with what uniforms (but the
    // drawn grid's offset, which follows the view, and the colour cycle's step for a draw showing no cycled colour,
    // Record::OverlayCycles), the colour tables it reads, its fields, its window rectangle taken from `origin` (the
    // window point of the map's corner, MCTerrainFrame) but on a side cut by `clip` (the terrain's on the surface), and its source as
    // its mapping puts the map's corner (a draw scrolling past the clip's edge keeps its key: what it draws inside is
    // the same, and what the pan uncovers is drawn again); with its rectangle.
    const auto overlayKeys = [&](const Surface& surface, std::span<const uint32_t> overlays,
                                 std::array<int32_t, 2> origin, const MCRect& clip)
    {
        std::vector<std::pair<uint64_t, MCRect>> keys;
        const uint64_t palette = HashOn(XXH3_64bits(run.Colors.data(), sizeof(run.Colors)), run.HdPaletteVersion);
        const uint64_t bound = HashOn(HashOn(HashOn(KeptTileSeed, StampOf(run.Alpha)), StampOf(run.Fits)), palette);
        // A cycle of other colours than the water's (none the game sets) is taken as showing in every draw.
        const bool waterCycle = run.Cycle.Step < 0 || run.Cycle.First == MCGpuChannels::FirstWaterColor;

        for (const uint32_t at : overlays)
        {
            const Record& record = run.Records[at];
            uint64_t source = 0;

            if (record.Source == SourceKind::Atlas)
            {
                source = StampOf(run.Pages[record.SourceIndex]);
            }
            else if (record.Source == SourceKind::Picture)
            {
                const FramePicture& picture = run.Pictures[record.SourceIndex];
                source = HashOn(StampOf(picture.Texture), StampOf(picture.HdColors));
            }

            FrameUniforms frame = recordFrame(surface, record, passFrame);
            std::ranges::fill(frame.Offset, 0);

            if (!record.OverlayCycles && waterCycle)
            {
                frame.Cycle[1] = 0;
            }

            const uint64_t how = static_cast<uint64_t>(record.Source) | static_cast<uint64_t>(record.Blend) << 8 |
                                 static_cast<uint64_t>(record.IndexOnly) << 9 |
                                 static_cast<uint64_t>(record.Shadow) << 10 |
                                 static_cast<uint64_t>(record.Marks) << 11 | static_cast<uint64_t>(record.Fold) << 12 |
                                 static_cast<uint64_t>(record.Tree) << 13 | static_cast<uint64_t>(record.Variant) << 16;
            const uint64_t reads = HashOn(
                HashOn(HashOn(HashOn(bound, source), how), XXH3_64bits(&frame, sizeof(frame))), record.OverlayTables);

            for (uint32_t d = record.First; d < record.First + record.Count; ++d)
            {
                const DrawFields& draw = run.Draws[d];
                const auto side = [](int32_t at, int32_t edge, int32_t from)
                { return at == edge ? std::numeric_limits<int32_t>::min() : at - from; };
                DrawFields keyed = draw;
                keyed[0] = side(draw[0], clip.X0, origin[0]);
                keyed[1] = side(draw[1], clip.Y0, origin[1]);
                keyed[2] = side(draw[2], clip.X1, origin[0]);
                keyed[3] = side(draw[3], clip.Y1, origin[1]);
                keyed[4] = draw[4] - (draw[0] - origin[0]) * draw[6];
                keyed[5] = draw[5] - (draw[1] - origin[1]) * draw[7];
                keys.emplace_back(
                    XXH3_64bits_withSeed(keyed.data(), sizeof(keyed), reads),
                    MCRect{draw[0] - origin[0], draw[1] - origin[1], draw[2] - origin[0], draw[3] - origin[1]});
            }
        }

        return keys;
    };

    // Port-only (SPEC-kept-forest.md, part 1): brings the kept view up to date for terrain layer `draw` on `surface`,
    // once its kept ground is (`plan`; `held`: whether the view held the last frame's), in a render pass of its own:
    // the ground laid as the surface's pass lays it, its overlays drawn over it, then (part 2) its standing trees, in
    // order. Only while the terrain's clip covers the surface (the void past the map keeps what the surface held) and it
    // has overlays or trees.
    const auto keepView =
        [&](Surface& surface, uint16_t surfaceIndex, const TerrainDraw& draw, const GroundPlan& plan, bool held)
    {
        KeptGround& kept = _KeptGround;
        const MCRect shown{0, 0, static_cast<int32_t>(surface.MappedWidth) - 1,
                           static_cast<int32_t>(surface.MappedHeight) - 1};
        // The records the view holds, in order: the overlays', and the trees' that read no copy.
        std::vector<uint32_t> overlays;
        std::vector<uint8_t> trees(run.Records.size(), 0);
        bool anyTree = false;

        for (const uint32_t at : order)
        {
            const Record& record = run.Records[at];

            if (record.Resize || record.SurfaceIndex != surfaceIndex)
            {
                continue;
            }

            if (record.Overlay)
            {
                // One reading the surface's copy would read the view's, made before the frame's: none kept.
                if (record.ReadsCopy || record.Source == SourceKind::TargetCopy)
                {
                    return;
                }

                overlays.push_back(at);
            }
            else if (record.Tree && _KeepsTrees && !record.ReadsCopy && record.Source != SourceKind::TargetCopy)
            {
                overlays.push_back(at);
                trees[at] = 1;
                anyTree = true;
            }
        }

        if (overlays.empty() || !Contains(draw.Frame.Clip, shown))
        {
            return;
        }

        const std::array<int32_t, 2> origin{draw.Frame.OriginX, draw.Frame.OriginY};
        std::vector<std::pair<uint64_t, MCRect>> keys =
            overlayKeys(surface, overlays, origin, Intersection(draw.Frame.Clip, shown));
        const uint32_t width = surface.Target.Width;
        const uint32_t height = surface.Target.Height;
        const bool whole = plan.Whole || !held || kept.ViewColors.Width != width || kept.ViewColors.Height != height;
        const MCRect drawnAll{0, 0, static_cast<int32_t>(width) - 1, static_cast<int32_t>(height) - 1};
        std::vector<MCRect> parts;

        // The drawn pixels a draw over `from` (its window rectangle from `origin`, as its key holds it) can reach: a pixel
        // more on each side, in the view's; empty when none.
        const auto reach = [&](const MCRect& from)
        {
            const MCRect at = Intersection(
                MCRect{from.X0 + origin[0], from.Y0 + origin[1], from.X1 + origin[0], from.Y1 + origin[1]}, shown);

            if (Empty(at))
            {
                return MCRect{0, 0, -1, -1};
            }

            const MCRect drawn =
                DrawnPixels(at, {surface.MappedWidth, surface.MappedHeight}, {width, height}, surface.Offset);
            return Intersection(MCRect{drawn.X0 - 1, drawn.Y0 - 1, drawn.X1 + 1, drawn.Y1 + 1}, drawnAll);
        };

        // Each held draw's reach (in the keys' order, each record's draws in turn) and each record's.
        heldReach.clear();
        heldReach.reserve(keys.size());
        heldBounds.assign(run.Records.size(), MCRect{0, 0, -1, -1});
        heldFirst.assign(run.Records.size(), 0);

        for (const uint32_t index : overlays)
        {
            heldFirst[index] = heldReach.size();

            for (uint32_t d = 0; d < run.Records[index].Count; ++d)
            {
                heldReach.push_back(reach(keys[heldReach.size()].second));
                heldBounds[index] = Union(heldBounds[index], heldReach.back());
            }
        }

        if (!whole)
        {
            // The ground's parts drawn again and, at a step of the colour cycle, its cells showing a cycled colour (the
            // lay takes the kept ground to the frame's step), and the pixels round them whose gaps' fill reads them.
            for (const std::vector<MCRect>* drawnAgain : {&plan.Redrawn, &plan.Cycled})
            {
                for (const MCRect& part : *drawnAgain)
                {
                    parts.push_back(Intersection(MCRect{part.X0 - GroundGapReach, part.Y0 - GroundGapReach,
                                                        part.X1 + GroundGapReach, part.Y1 + GroundGapReach},
                                                 drawnAll));
                }
            }

            // The overlays' draws new, gone or changed: where they are and where they were, in the drawn pixels.
            const auto byKey = [](const std::pair<uint64_t, MCRect>& a, const std::pair<uint64_t, MCRect>& b)
            { return a.first < b.first; };
            std::vector<std::pair<uint64_t, MCRect>> now = keys;
            std::vector<std::pair<uint64_t, MCRect>> before = kept.ViewOverlays;
            std::ranges::sort(now, byKey);
            std::ranges::sort(before, byKey);
            std::vector<std::pair<uint64_t, MCRect>> changed;
            std::ranges::set_symmetric_difference(now, before, std::back_inserter(changed), byKey);

            for (const auto& [key, from] : changed)
            {
                const MCRect part = reach(from);

                if (!Empty(part))
                {
                    parts.push_back(part);
                }
            }

            if (parts.size() > MostViewParts)
            {
                MCRect bounds{0, 0, -1, -1};

                for (const MCRect& part : parts)
                {
                    bounds = Union(bounds, part);
                }

                parts.assign(1, bounds);
            }
        }

        // Port-only (SPEC-kept-wrap.md): moved, it moved with the kept ground (its origin), so only its parts are drawn.
        if (whole || !parts.empty())
        {
            constexpr SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;

            for (auto made : {EnsureTexture(kept.ViewColors, MCHolder::GpuTargets, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                            usage, width, height),
                              EnsureTexture(kept.ViewIndices, MCHolder::GpuTargets, IndexFormat, usage, width, height),
                              EnsureTexture(kept.ViewStands, MCHolder::GpuTargets, StandsFormat, usage, width, height)})
            {
                if (!made)
                {
                    SDL_Log("MCVulkanRenderer: the overlays aren't kept: %s", made.error().c_str());
                    Release(kept.ViewColors);
                    Release(kept.ViewIndices);
                    Release(kept.ViewStands);
                    kept.ViewOverlays.clear();
                    return;
                }
            }

            // A pass with the stands (a version 2 forest frame folds its index pass in), without the glints.
            constexpr SurfaceLayout layout{.Stands = true};
            SDL_GPUColorTargetInfo targets[layout.Targets()]{};
            targets[0].texture = kept.ViewColors.Handle.get();
            targets[1].texture = kept.ViewIndices.Handle.get();
            targets[StandsTarget].texture = kept.ViewStands.Handle.get();

            for (SDL_GPUColorTargetInfo& target : targets)
            {
                target.load_op = SDL_GPU_LOADOP_LOAD;
                target.store_op = SDL_GPU_STOREOP_STORE;
            }

            if (whole)
            {
                ClearBlank(std::span(targets).first(PlainTargets), run.Colors[0]);
                targets[StandsTarget].load_op = SDL_GPU_LOADOP_CLEAR;
                targets[StandsTarget].clear_color = SDL_FColor{MCGpuChannels::NoStand, 0.0f, 0.0f, 0.0f};
            }

            const SurfacePipelines& pipelines = _SurfacePipelines[layout.Set()];
            SDL_GPURenderPass* const viewing = SDL_BeginGPURenderPass(&commands, targets, layout.Targets(), nullptr);
            startPass(*viewing, surface);

            // Its overlays drawn as the surface's pass draws them (Surface: the view's targets, a pass with the stands).
            Surface viewed;
            viewed.MappedWidth = surface.MappedWidth;
            viewed.MappedHeight = surface.MappedHeight;
            viewed.Offset = surface.Offset;
            viewed.Target = kept.ViewColors;
            viewed.Index = kept.ViewIndices;
            viewed.Folds = true;
            const std::array<uint32_t, 2> size{width, height};

            // A part (drawn pixels; all of them, drawn whole): the ground laid as the surface's pass lays it, over its
            // blank (cleared already when whole), then the overlays and the trees: in a part, each record's draws from
            // the first to the last reaching it, in order. Port-only (SPEC-kept-wrap.md): where it lies in the wrapped
            // textures, in pieces split at their edges, everything drawn moved onto each, and in each piece the draws
            // reaching it.
            const auto drawPart = [&](std::optional<MCRect> part)
            {
                for (const KeptPiece& piece : KeptPieces(part.value_or(drawnAll), kept.Origin, size))
                {
                    const SDL_Rect scissor{piece.Texels.X0, piece.Texels.Y0, piece.Texels.X1 - piece.Texels.X0 + 1,
                                           piece.Texels.Y1 - piece.Texels.Y0 + 1};
                    SDL_SetGPUScissor(viewing, &scissor);

                    if (part.has_value())
                    {
                        DrawKeptGround(commands, *viewing, pipelines, run, surface, draw.Frame.Clip,
                                       KeptGroundMode::Blank, std::nullopt, false, run.Colors[0]);
                    }

                    DrawKeptGround(commands, *viewing, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Over,
                                   std::nullopt, false, {}, piece.Moved);
                    DrawKeptGround(commands, *viewing, pipelines, run, surface, draw.Frame.Clip,
                                   KeptGroundMode::Indices, std::nullopt, false, {}, piece.Moved);
                    forgetBound();
                    batchMoved = piece.Moved;
                    // (The piece's drawn pixels; all of them when whole, each record's draws all drawn.)
                    const std::optional<MCRect> reached =
                        part.has_value() ? std::optional<MCRect>(MCRect{
                                               piece.Texels.X0 - piece.Moved[0], piece.Texels.Y0 - piece.Moved[1],
                                               piece.Texels.X1 - piece.Moved[0], piece.Texels.Y1 - piece.Moved[1]})
                                         : std::nullopt;

                    for (const uint32_t index : overlays)
                    {
                        _GroundCounts.OverlaysDrawn += drawHeld(*viewing, viewed, index, reached, false);
                    }

                    batchMoved = {};
                }
            };

            if (whole)
            {
                drawPart(std::nullopt);
                _GroundCounts.ViewPixels += static_cast<int64_t>(width) * height;
            }

            for (const MCRect& part : parts)
            {
                drawPart(part);
                _GroundCounts.ViewPixels += static_cast<int64_t>(part.X1 - part.X0 + 1) * (part.Y1 - part.Y0 + 1);
            }

            SDL_EndGPURenderPass(viewing);
            forgetBound();
        }

        // Part 2: the frame's patches, where a draw the view doesn't hold comes before a tree it does in the painter's
        // order (the run's, which keeps each pixel's): the pixels both can reach, and for a draw reading the surface's
        // copy, the part it reads and a later tree's.
        patches.clear();

        if (anyTree)
        {
            const auto windowReach = [&](const MCRect& window)
            {
                return reach(
                    MCRect{window.X0 - origin[0], window.Y0 - origin[1], window.X1 - origin[0], window.Y1 - origin[1]});
            };

            // The trees' draws later in the run than the one looked at, by the cells of the view they reach.
            constexpr int32_t Cell = 128;
            const int32_t columns = static_cast<int32_t>(width + Cell - 1) / Cell;
            const int32_t rows = static_cast<int32_t>(height + Cell - 1) / Cell;
            std::vector<std::vector<MCRect>> later(static_cast<size_t>(columns) * rows);
            std::vector<MCRect> seeds;

            for (size_t k = order.size(); k-- > 0;)
            {
                const Record& record = run.Records[order[k]];

                if (record.Resize || record.SurfaceIndex != surfaceIndex || record.Overlay)
                {
                    continue;
                }

                // (What's drawn before the terrain layer is under the ground's lay.)
                if (record.TerrainDraw >= 0)
                {
                    break;
                }

                for (uint32_t d = record.First; d < record.First + record.Count; ++d)
                {
                    const DrawFields& f = run.Draws[d];
                    const MCRect at = windowReach(MCRect{f[0], f[1], f[2], f[3]});

                    if (Empty(at))
                    {
                        continue;
                    }

                    for (int32_t row = at.Y0 / Cell; row <= at.Y1 / Cell; ++row)
                    {
                        for (int32_t column = at.X0 / Cell; column <= at.X1 / Cell; ++column)
                        {
                            std::vector<MCRect>& cell = later[static_cast<size_t>(row) * columns + column];

                            if (trees[order[k]] != 0)
                            {
                                cell.push_back(at);
                                continue;
                            }

                            MCRect seed{0, 0, -1, -1};

                            for (const MCRect& tree : cell)
                            {
                                seed = Union(seed, Intersection(at, tree));
                            }

                            if (!Empty(seed))
                            {
                                seeds.push_back(seed);
                            }
                        }
                    }
                }

                if (trees[order[k]] == 0 && record.ReadsCopy)
                {
                    const MCRect reads = windowReach(record.Reads);

                    for (int32_t row = std::max(reads.Y0, 0) / Cell; !Empty(reads) && row <= reads.Y1 / Cell; ++row)
                    {
                        for (int32_t column = std::max(reads.X0, 0) / Cell; column <= reads.X1 / Cell; ++column)
                        {
                            for (const MCRect& tree : later[static_cast<size_t>(row) * columns + column])
                            {
                                seeds.push_back(Intersection(reads, tree));
                            }
                        }
                    }
                }
            }

            patches = JoinedPatches(seeds, MostViewParts);
        }

        kept.ViewHeld = true;
        kept.ViewCycleStep = run.Cycle.Step;
        kept.ViewOverlays = std::move(keys);
        viewSurface = surfaceIndex;
        treeInView = std::move(trees);
    };

    // Port-only (a zoom easing): how the kept ground is laid scaled to the view, when it is (ScaleGround).
    std::optional<GroundScale> scaledGround;

    for (const Record& record : run.Records)
    {
        terrainLayers[record.SurfaceIndex] += record.TerrainDraw >= 0 ? 1 : 0;
    }

    // Port-only, for the tests (CheckKeptGround): the kept ground just brought up to date for terrain layer `draw` on
    // `surface`, laid over nothing as the surface's pass lays it, and its terrain drawn whole over nothing at the frame's
    // colour cycle step (its uniforms `frame`), with the seam pass and without, each in a render pass of its own
    // (_GroundCheck).
    const auto checkGround = [&](const Surface& surface, const TerrainDraw& draw, const FrameUniforms& frame)
    {
        GroundCheck& check = _GroundCheck;
        constexpr SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;
        const uint32_t width = surface.Target.Width;
        const uint32_t height = surface.Target.Height;

        // The pictures: laid, drawn whole, and drawn without the seam pass.
        enum class Picture
        {
            Laid,
            Drawn,
            First
        };

        const std::array<std::pair<Texture*, Texture*>, 3> pictures{std::pair{&check.LaidColors, &check.LaidIndices},
                                                                    std::pair{&check.DrawnColors, &check.DrawnIndices},
                                                                    std::pair{&check.FirstColors, &check.FirstIndices}};

        for (const auto& [colors, indices] : pictures)
        {
            for (auto made : {EnsureTexture(*colors, MCHolder::GpuTargets, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, usage,
                                            width, height),
                              EnsureTexture(*indices, MCHolder::GpuTargets, IndexFormat, usage, width, height)})
            {
                if (!made)
                {
                    SDL_Log("MCVulkanRenderer: the kept ground isn't checked (%ux%u): %s", width, height,
                            made.error().c_str());
                    check.Taken = false;
                    return;
                }
            }
        }

        const SurfacePipelines& plain = _SurfacePipelines[SurfaceLayout{}.Set()];

        for (const Picture picture : {Picture::Laid, Picture::Drawn, Picture::First})
        {
            const auto& [colors, indices] = pictures[static_cast<size_t>(picture)];
            SDL_GPUColorTargetInfo targets[PlainTargets]{};
            targets[0].texture = colors->Handle.get();
            targets[1].texture = indices->Handle.get();

            for (SDL_GPUColorTargetInfo& target : targets)
            {
                target.load_op = SDL_GPU_LOADOP_CLEAR;
                target.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 0.0f};
                target.store_op = SDL_GPU_STOREOP_STORE;
            }

            SDL_GPURenderPass* const checking = SDL_BeginGPURenderPass(&commands, targets, PlainTargets, nullptr);
            startPass(*checking, surface);

            if (picture == Picture::Laid)
            {
                for (const KeptGroundMode mode : {KeptGroundMode::Over, KeptGroundMode::Indices})
                {
                    DrawKeptGround(commands, *checking, plain, run, surface, draw.Frame.Clip, mode);
                }
            }
            else
            {
                DrawTerrain(commands, *checking, plain, run, surface, draw, std::as_bytes(std::span(&frame, 1)),
                            picture == Picture::Drawn);
            }

            SDL_EndGPURenderPass(checking);
            forgetBound();
        }

        check.Taken = true;
    };

    // Port-only: brings the kept ground up to date for terrain layer `draw` on `surface` (KeptGround), in a render pass
    // of its own before the surface's; whether it then holds the frame's ground.
    const auto keepGround = [&](Surface& surface, uint16_t surfaceIndex, const TerrainDraw& draw)
    {
        // Port-only (SPEC-kept-forest.md): the view holds the frame's overlays only once brought up to date with it
        // (left as it was while it's off, so long as the kept ground is).
        const bool viewHeld = _KeptGround.ViewHeld;
        _KeptGround.ViewHeld = false;

        // The fog's flags, taken as the frame was sealed (none without its pixels).
        if (draw.Seen.empty())
        {
            return false;
        }

        std::vector<uint8_t> seen = draw.Seen;
        const int32_t fogColumns = draw.FogColumns;
        // The terrain's frame uniforms (a record with no source's).
        const FrameUniforms frame = recordFrame(surface, Record{}, passFrame);
        // What the ground depends on of them: not the cycle's step (PlanGround follows it), nor the looks, which only
        // glows and shapes read (they change as the light does), nor the drawn grid's offset, which follows the view
        // (PlanGround's shift).
        FrameUniforms unstepped = frame;
        unstepped.Cycle[1] = 0;
        std::ranges::fill(unstepped.Look, 0.0f);
        std::ranges::fill(unstepped.Offset, 0);
        std::vector<uint8_t> looks = GroundLooks(run, surface, draw, std::as_bytes(std::span(&unstepped, 1)));
        KeptGround& kept = _KeptGround;
        const std::array<int32_t, 2> origin{draw.Frame.OriginX, draw.Frame.OriginY};
        const bool moving = origin != kept.LastOrigin;
        const bool changing = looks != kept.LastLooks;
        // While a zoom eases, the view's size changing from frame to frame, the kept ground is laid scaled to it (at
        // most MostGroundMagnification, so a little soft zooming in; zoomed out past it, the rest drawn directly), not
        // drawn again: it's drawn whole the first frame the size holds.
        const bool zooming = ScalesGround() && std::array{surface.MappedWidth, surface.MappedHeight} != kept.LastMapped;
        scaledGround = ScaleGround(surfaceIndex, surface, draw, fogColumns);
        kept.LastOrigin = origin;
        kept.LastLooks = looks;
        kept.LastMapped = {surface.MappedWidth, surface.MappedHeight};

        if (scaledGround.has_value())
        {
            ++_GroundCounts.Scaled;
            return true;
        }

        const GroundPlan plan = PlanGround(surfaceIndex, draw, looks, seen, fogColumns, run.Cycle,
                                           viewHeld ? std::optional<int32_t>(_KeptGround.ViewCycleStep) : std::nullopt);

        // Drawn whole once while the view moves (a jump, the fog's change over much of it), it's kept: the frames after
        // move it by whole drawn pixels (the drawn grid), and draw again only what changed. Drawn whole while the view
        // moves and what it's drawn from changes from frame to frame, the next frame would draw it whole again: drawn
        // directly instead; but for a zoom easing past what the kept ground can be scaled to (further than
        // MostGroundMagnification, or zoomed out past LeastScaledCoverPercent), whose frames after are laid scaled
        // from it.
        if (plan.Whole && moving && changing && !zooming)
        {
            return false;
        }

        const bool shifted = !plan.Whole && (plan.Shift[0] != 0 || plan.Shift[1] != 0);
        ++(plan.Whole ? _GroundCounts.Whole : shifted ? _GroundCounts.Shifted : _GroundCounts.Kept);
        _GroundCounts.Parts += static_cast<int64_t>(plan.Redrawn.size());

        // Port-only (SPEC-pan-water.md): drawn whole at the frame's step of the colour cycle, which it then holds; any
        // part drawn into it at the step it holds, its weights beside its colours (draw.pshader's KeptPass).
        const int32_t keptStep = plan.Whole ? run.Cycle.Step : kept.CycleStep;
        FrameUniforms keptUniforms = frame;
        keptUniforms.Cycle[1] = keptStep;
        keptUniforms.Cycle[3] = KeptPassFlag;
        const std::span<const std::byte> keptFrame = std::as_bytes(std::span(&keptUniforms, 1));
        const std::array<uint32_t, 2> size{surface.Target.Width, surface.Target.Height};
        // Port-only (SPEC-kept-wrap.md): drawn whole from origin 0; moved, the kept pixels stay where they are and the
        // origin moves with the view.
        kept.Origin = plan.Whole ? std::array<int32_t, 2>{} : MovedOrigin(kept.Origin, plan.Shift, size);

        if (plan.Whole || !plan.Redrawn.empty())
        {
            constexpr SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;

            for (auto made : {EnsureTexture(kept.Colors, MCHolder::GpuTargets, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM,
                                            usage, size[0], size[1]),
                              EnsureTexture(kept.Indices, MCHolder::GpuTargets, IndexFormat, usage, size[0], size[1]),
                              EnsureTexture(kept.Weights, MCHolder::GpuTargets, GlintFormat, usage, size[0], size[1]),
                              EnsureTexture(kept.Slots, MCHolder::GpuTargets, StandsFormat, usage, size[0], size[1])})
            {
                if (!made)
                {
                    SDL_Log("MCVulkanRenderer: the ground isn't kept (%ux%u): %s", size[0], size[1],
                            made.error().c_str());
                    Release(kept.Colors);
                    Release(kept.Indices);
                    Release(kept.Weights);
                    Release(kept.Slots);
                    kept.Held = false;
                    return false;
                }
            }

            // Drawn whole over nothing; else kept but where drawn again. Port-only (SPEC-pan-water.md): the weights and
            // their entries in the glints' and the stands' slots (the terrain catches no light, and nothing stands in
            // it), so through the pipelines with them.
            SDL_GPUColorTargetInfo targets[KeptGroundLayout.Targets()]{};
            targets[0].texture = kept.Colors.Handle.get();
            targets[1].texture = kept.Indices.Handle.get();
            targets[StandsTarget].texture = kept.Slots.Handle.get();
            targets[KeptGroundLayout.GlintsTarget()].texture = kept.Weights.Handle.get();

            for (SDL_GPUColorTargetInfo& target : targets)
            {
                target.load_op = plan.Whole ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
                target.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 0.0f};
                target.store_op = SDL_GPU_STOREOP_STORE;
            }

            const SurfacePipelines& weighed = _SurfacePipelines[KeptGroundLayout.Set()];
            SDL_GPURenderPass* const keeping =
                SDL_BeginGPURenderPass(&commands, targets, KeptGroundLayout.Targets(), nullptr);
            startPass(*keeping, surface);

            if (plan.Whole)
            {
                DrawTerrain(commands, *keeping, weighed, run, surface, draw, keptFrame);
            }

            // Port-only (SPEC-kept-wrap.md): each part where it lies in the wrapped textures, in pieces split at their
            // edges, its tiles moved onto each.
            for (const MCRect& part : plan.Redrawn)
            {
                for (const KeptPiece& piece : KeptPieces(part, kept.Origin, size))
                {
                    ++_GroundCounts.Pieces;
                    const SDL_Rect scissor{piece.Texels.X0, piece.Texels.Y0, piece.Texels.X1 - piece.Texels.X0 + 1,
                                           piece.Texels.Y1 - piece.Texels.Y0 + 1};
                    SDL_SetGPUScissor(keeping, &scissor);
                    keptUniforms.Moved[0] = piece.Moved[0];
                    keptUniforms.Moved[1] = piece.Moved[1];
                    DrawKeptGround(commands, *keeping, weighed, run, surface, draw.Frame.Clip, KeptGroundMode::Clear);
                    DrawTerrain(commands, *keeping, weighed, run, surface, draw, keptFrame, true, piece.Moved);
                }
            }

            SDL_EndGPURenderPass(keeping);
            forgetBound();
        }

        // (The step its pixels hold, which the view's lay of it reads.)
        kept.CycleStep = keptStep;

        if (_KeepsOverlays)
        {
            keepView(surface, surfaceIndex, draw, plan, viewHeld);
        }
        else
        {
            kept.ViewHeld = viewHeld && !plan.Whole && !shifted && plan.Redrawn.empty() && plan.Cycled.empty();
        }

        kept.Held = true;
        kept.SurfaceIndex = surfaceIndex;
        kept.SurfaceKey = surface.Key;
        kept.Upload = _TerrainMesh.Upload;
        kept.Frame = draw.Frame;
        kept.Mapped = {surface.MappedWidth, surface.MappedHeight};
        kept.Offset = surface.Offset;
        kept.Seen = std::move(seen);
        kept.FogColumns = fogColumns;
        kept.Looks = std::move(looks);

        if (CheckKeptGround)
        {
            checkGround(surface, draw, frame);
        }

        return true;
    };

    // Port-only (the kept surfaces): how each surface is drawn (KeptMode), and whether its draws are checked.
    std::vector<KeptPlan> plans = PlanKept(run, order,
                                           [&](uint16_t surfaceIndex, const Record& record)
                                           {
                                               const FrameUniforms frame = recordFrame(_RunSurfaces[surfaceIndex],
                                                                                       record, framePass(surfaceIndex));
                                               return XXH3_64bits(&frame, sizeof(frame));
                                           });

    if (CheckKeptSurfaces)
    {
        _KeptChecks.clear();
    }

    for (size_t k = 0; k < order.size(); ++k)
    {
        const Record& record = run.Records[order[k]];
        Surface& surface = _RunSurfaces[record.SurfaceIndex];
        const KeptPlan& plan = plans[record.SurfaceIndex];

        if (record.Resize)
        {
            endPass();

            // A new surface starts as zeros, as the window's new pixels do.
            if (auto made = MakeSurfaceTextures(commands, surface, run.Colors[0]); !made)
            {
                return made;
            }

            continue;
        }

        // Port-only (SPEC-kept-forest.md): an overlay's draws the kept view holds, copied in with the ground.
        if (record.Overlay && static_cast<int32_t>(record.SurfaceIndex) == viewSurface)
        {
            _GroundCounts.OverlaysLeft += record.Count;
            continue;
        }

        // Port-only (the kept surfaces): a surface whose draws changed nowhere keeps what it held.
        if (surface.Target.Handle == nullptr || plan.Mode == KeptMode::Unchanged)
        {
            continue;
        }

        if (record.ReadsCopy)
        {
            const bool covered = Contains(surface.Copied, record.Reads) &&
                                 std::ranges::none_of(surface.DrawnSinceCopy, [&](const MCRect& drawn)
                                                      { return Overlaps(drawn, record.Reads); });

            if (!covered)
            {
                // One copy for this and the draws reading the target that follow it, as long as none reads what
                // another of them draws.
                MCRect bounds = record.Reads;
                std::vector<MCRect> groupWrites{record.Writes};

                for (size_t j = k + 1; j < order.size(); ++j)
                {
                    const Record& next = run.Records[order[j]];

                    if (next.Resize || next.SurfaceIndex != record.SurfaceIndex || !next.ReadsCopy ||
                        std::ranges::any_of(groupWrites,
                                            [&](const MCRect& drawn) { return Overlaps(drawn, next.Reads); }))
                    {
                        break;
                    }

                    bounds = Union(bounds, next.Reads);
                    groupWrites.push_back(next.Writes);
                }

                endPass();
                TakeCopy(commands, surface, bounds);
            }
        }

        // The draws at the record's start a pass's clear stood for (its wipe), which aren't drawn.
        uint32_t wiped = 0;

        if (passSurface != record.SurfaceIndex)
        {
            endPass();

            // Port-only (HD weather): the glints only when the frame's draws on the surface catch light; else its
            // colours and indices alone, through the pipelines without them. Glints made now, or left behind by a frame
            // drawn without them, start with no light caught: every draw over them since would have covered them.
            // Port-only: the stands the same way, only when its draws fold a forest's index pass in; made now or left
            // behind, they start with nothing standing (the indices' alpha holding every mark).
            const SurfaceLayout layout{.Stands = surface.Folds, .Glints = surface.CatchesLight};

            for (auto [has, texture, format, held] :
                 {std::tuple{layout.Glints, &surface.Glints, GlintFormat, &surface.GlintsHeld},
                  std::tuple{layout.Stands, &surface.Stands, StandsFormat, &surface.StandsHeld}})
            {
                if (has && (texture->Handle == nullptr || texture->Width != surface.Target.Width ||
                            texture->Height != surface.Target.Height))
                {
                    constexpr SDL_GPUTextureUsageFlags usage =
                        SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;

                    if (auto made = EnsureTexture(*texture, MCHolder::GpuTargets, format, usage, surface.Target.Width,
                                                  surface.Target.Height);
                        !made)
                    {
                        return made;
                    }

                    *held = false;
                }
            }

            SDL_GPUColorTargetInfo allTargets[MostSurfaceTargets]{};
            const std::span targets(allTargets, layout.Targets());
            targets[0].texture = surface.Target.Handle.get();
            targets[1].texture = surface.Index.Handle.get();

            // Port-only: a surface's first pass of the frame starting with a fill of all of it (the screen's wipe to
            // its key, shown over the world) needn't load what the surface held, every texel of which the fill
            // writes: it starts cleared to what the fill writes instead, and the fill isn't drawn (a clear costs a
            // tile-based GPU nothing; the fill ran the draw shader for each pixel).
            // Port-only (the kept surfaces): nor one drawn from its tiles, whose fill (the wipe) is drawn over the tiles
            // that changed alone.
            const bool firstPass = !begun[record.SurfaceIndex];
            const std::optional<uint8_t> wipe =
                firstPass && plan.Mode != KeptMode::Tiled ? WipeColor(run, record, surface) : std::nullopt;
            begun[record.SurfaceIndex] = true;
            passFrame = framePass(record.SurfaceIndex);

            // Port-only: with HD ground, a surface's one terrain layer, drawn first on it (over what it held), comes
            // from the kept ground (KeptGround); not on a surface whose key is drawn transparent, which the kept
            // ground's coverage would leave out.
            if (firstPass && record.TerrainDraw >= 0 && _TerrainMesh.HdAtlas.Handle != nullptr &&
                terrainLayers[record.SurfaceIndex] == 1 && passFrame.Cycle[2] == 0)
            {
                keptSurface =
                    keepGround(surface, record.SurfaceIndex, run.TerrainDraws[static_cast<size_t>(record.TerrainDraw)])
                        ? record.SurfaceIndex
                        : -1;
            }

            for (SDL_GPUColorTargetInfo& target : targets)
            {
                target.load_op = wipe.has_value() ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
                target.store_op = SDL_GPU_STOREOP_STORE;
            }

            // Port-only: nor does one whose kept ground, laid first, covers all of it: its gaps filled
            // (shaders/ground.pshader), it leaves only the void past the map, which starts blank, as a new surface does.
            if (keptSurface == record.SurfaceIndex &&
                Contains(run.TerrainDraws[static_cast<size_t>(record.TerrainDraw)].Frame.Clip,
                         MCRect{0, 0, static_cast<int32_t>(surface.MappedWidth) - 1,
                                static_cast<int32_t>(surface.MappedHeight) - 1}))
            {
                ClearBlank(targets, run.Colors[0]);
            }

            // Port-only: nor one kept at its drawn size through a resize (MakeSurfaceTextures), which starts blank.
            if (surface.Blank)
            {
                ClearBlank(targets, run.Colors[0]);
                surface.Blank = false;
            }

            if (wipe.has_value())
            {
                clearToWipe(targets, *wipe);
                wiped = 1;
            }

            // A target only some frames have (Port-only: the glints, the stands) loads what it holds as the colours
            // do, but starts as `clear` when the surface is wiped or it holds nothing yet.
            const auto occasional = [&](size_t at, Texture& texture, bool& held, float clear)
            {
                targets[at].texture = texture.Handle.get();
                targets[at].load_op = wipe.has_value() || !held ? SDL_GPU_LOADOP_CLEAR : targets[0].load_op;
                targets[at].clear_color = SDL_FColor{clear, 0.0f, 0.0f, 0.0f};
                targets[at].store_op = SDL_GPU_STOREOP_STORE;
                held = true;
            };

            if (layout.Glints)
            {
                occasional(layout.GlintsTarget(), surface.Glints, surface.GlintsHeld, 0.0f);
                ++_FrameGlintPasses;
            }

            if (layout.Stands)
            {
                occasional(StandsTarget, surface.Stands, surface.StandsHeld, MCGpuChannels::NoStand);
                ++_FrameStandsPasses;
            }

            pass = SDL_BeginGPURenderPass(&commands, targets.data(), static_cast<uint32_t>(targets.size()), nullptr);
            passSurface = record.SurfaceIndex;
            startPass(*pass, surface);
        }

        if (record.TerrainDraw >= 0)
        {
            const TerrainDraw& draw = run.TerrainDraws[static_cast<size_t>(record.TerrainDraw)];
            const SurfacePipelines& pipelines = PipelinesFor(surface);

            if (keptSurface == record.SurfaceIndex && scaledGround.has_value())
            {
                // Port-only (a zoom easing): the kept ground scaled to the view where it covers it, the terrain drawn
                // directly past it; then the whole surface's scissor again.
                const SDL_Rect whole{0, 0, static_cast<int>(surface.Target.Width),
                                     static_cast<int>(surface.Target.Height)};
                SDL_SetGPUScissor(pass, &scaledGround->Covered);
                DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Over,
                               scaledGround->Scale);
                DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Indices,
                               scaledGround->Scale);

                if (!scaledGround->Uncovered.empty())
                {
                    const FrameUniforms frame = recordFrame(surface, record, passFrame);

                    for (const SDL_Rect& part : scaledGround->Uncovered)
                    {
                        SDL_SetGPUScissor(pass, &part);
                        DrawTerrain(commands, *pass, pipelines, run, surface, draw,
                                    std::as_bytes(std::span(&frame, 1)));
                    }
                }

                SDL_SetGPUScissor(pass, &whole);
                scaledGround.reset();
                keptSurface = -1;
            }
            else if (keptSurface == record.SurfaceIndex && viewSurface == record.SurfaceIndex)
            {
                // Port-only (SPEC-kept-forest.md): the ground laid and the overlays drawn, as the kept view holds them,
                // with its trees (part 2). In each patch, the ground laid and the overlays drawn again, without them:
                // the frame's draws there, the trees' too, go over it in order (below).
                DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Copy,
                               std::nullopt, true);
                ++_GroundCounts.Viewed;
                keptSurface = -1;

                if (!patches.empty())
                {
                    const SDL_Rect whole{0, 0, static_cast<int>(surface.Target.Width),
                                         static_cast<int>(surface.Target.Height)};

                    for (const MCRect& patch : patches)
                    {
                        const SDL_Rect scissor{patch.X0, patch.Y0, patch.X1 - patch.X0 + 1, patch.Y1 - patch.Y0 + 1};
                        SDL_SetGPUScissor(pass, &scissor);
                        forgetBound();
                        DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Blank,
                                       std::nullopt, false, run.Colors[0]);
                        DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Over);
                        DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip,
                                       KeptGroundMode::Indices);
                        forgetBound();

                        for (const uint32_t index : order)
                        {
                            if (run.Records[index].Overlay && run.Records[index].SurfaceIndex == record.SurfaceIndex)
                            {
                                drawHeld(*pass, surface, index, patch, false);
                            }
                        }

                        ++_GroundCounts.Patches;
                        _GroundCounts.PatchPixels +=
                            static_cast<int64_t>(patch.X1 - patch.X0 + 1) * (patch.Y1 - patch.Y0 + 1);
                    }

                    SDL_SetGPUScissor(pass, &whole);
                }
            }
            else if (keptSurface == record.SurfaceIndex)
            {
                DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Over);
                DrawKeptGround(commands, *pass, pipelines, run, surface, draw.Frame.Clip, KeptGroundMode::Indices);
                keptSurface = -1;
            }
            else
            {
                const FrameUniforms frame = recordFrame(surface, record, passFrame);
                DrawTerrain(commands, *pass, pipelines, run, surface, draw, std::as_bytes(std::span(&frame, 1)));
                ++_GroundCounts.Direct;
            }

            // The terrain binds and pushes its own.
            forgetBound();
            surface.DrawnSinceCopy.push_back(record.Writes);
            continue;
        }

        // Port-only (SPEC-kept-forest.md, part 2): a tree's draws the kept view holds, copied in with the ground: drawn
        // again only in the patches, held to each.
        if (record.Tree && static_cast<int32_t>(record.SurfaceIndex) == viewSurface && order[k] < treeInView.size() &&
            treeInView[order[k]] != 0)
        {
            _GroundCounts.TreesLeft += record.Count;
            uint32_t patched = 0;

            for (const MCRect& patch : patches)
            {
                patched += drawHeld(*pass, surface, order[k], patch, true);
            }

            if (patched != 0)
            {
                const SDL_Rect whole{0, 0, static_cast<int>(surface.Target.Width),
                                     static_cast<int>(surface.Target.Height)};
                SDL_SetGPUScissor(pass, &whole);
                surface.DrawnSinceCopy.push_back(record.Writes);
                _GroundCounts.TreesPatched += patched;
            }

            continue;
        }

        // Records that follow on with the same bindings and pipeline (DrawPipelines::For: port-only, a fold's too), and
        // need no new copy, go in the same draw call.
        uint32_t count = record.Count;
        size_t last = k;

        while (last + 1 < order.size())
        {
            const Record& next = run.Records[order[last + 1]];
            const Record& previous = run.Records[order[last]];

            if (!SameDrawCall(run, record, next) || next.ReadsCopy || record.ReadsCopy ||
                next.First != previous.First + previous.Count)
            {
                break;
            }

            count += next.Count;
            ++last;
        }

        if (count > wiped && plan.Mode == KeptMode::Tiled)
        {
            // Port-only (the kept surfaces): over the tiles that changed alone.
            MCRect writes{0, 0, -1, -1};

            for (size_t i = k; i <= last; ++i)
            {
                writes = Union(writes, run.Records[order[i]].Writes);
            }

            for (size_t r = 0; r < plan.Rects.size(); ++r)
            {
                if (Overlaps(plan.Rects[r], writes))
                {
                    SDL_SetGPUScissor(pass, &plan.Scissors[r]);
                    drawBatch(*pass, surface, record, record.First + wiped, count - wiped);
                }
            }
        }
        else if (count > wiped)
        {
            drawBatch(*pass, surface, record, record.First + wiped, count - wiped);
        }

        for (size_t i = k; i <= last; ++i)
        {
            surface.DrawnSinceCopy.push_back(run.Records[order[i]].Writes);
        }

        if (surface.DrawnSinceCopy.size() > 64)
        {
            MCRect all{0, 0, -1, -1};

            for (const MCRect& drawn : surface.DrawnSinceCopy)
            {
                all = Union(all, drawn);
            }

            surface.DrawnSinceCopy.assign(1, all);
        }

        k = last;
    }

    endPass();

    // Port-only, for the tests (CheckKeptSurfaces): each surface drawn from its tiles drawn whole too, apart, as a frame
    // that doesn't keep it draws it (not one whose draws read another surface drawn on after them, which has since
    // changed).
    for (size_t i = 0; CheckKeptSurfaces && i < plans.size(); ++i)
    {
        const KeptPlan& plan = plans[i];

        if ((plan.Mode != KeptMode::Tiled && plan.Mode != KeptMode::Unchanged) || plan.ReadsChanging)
        {
            continue;
        }

        const Surface& kept = _RunSurfaces[i];
        KeptCheck& check = _KeptChecks.emplace_back();
        check.Surface = static_cast<uint16_t>(i);
        constexpr SDL_GPUTextureUsageFlags usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET | SDL_GPU_TEXTUREUSAGE_SAMPLER;

        for (auto made : {EnsureTexture(check.Colors, MCHolder::GpuTargets, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, usage,
                                        kept.Target.Width, kept.Target.Height),
                          EnsureTexture(check.Indices, MCHolder::GpuTargets, IndexFormat, usage, kept.Target.Width,
                                        kept.Target.Height)})
        {
            if (!made)
            {
                return made;
            }
        }

        Surface whole;
        whole.MappedWidth = kept.MappedWidth;
        whole.MappedHeight = kept.MappedHeight;
        whole.Offset = kept.Offset;
        whole.Target = check.Colors;
        whole.Index = check.Indices;
        passFrame = framePass(static_cast<uint16_t>(i));
        bool first = true;

        for (const uint32_t at : order)
        {
            const Record& record = run.Records[at];

            if (record.Resize || record.SurfaceIndex != i)
            {
                continue;
            }

            if (first)
            {
                SDL_GPUColorTargetInfo targets[PlainTargets]{};
                targets[0].texture = whole.Target.Handle.get();
                targets[1].texture = whole.Index.Handle.get();

                for (SDL_GPUColorTargetInfo& target : targets)
                {
                    target.load_op = SDL_GPU_LOADOP_CLEAR;
                    target.store_op = SDL_GPU_STOREOP_STORE;
                }

                clearToWipe(targets, WipeColor(run, record, kept).value_or(0));
                pass = SDL_BeginGPURenderPass(&commands, targets, PlainTargets, nullptr);
                startPass(*pass, whole);
            }

            const uint32_t skipped = first ? 1 : 0;

            if (record.Count > skipped)
            {
                drawBatch(*pass, whole, record, record.First + skipped, record.Count - skipped);
            }

            first = false;
        }

        endPass();
        forgetBound();
    }

    // Port-only (the kept surfaces): the frame has run, so what it drew is held, with its tiles.
    for (size_t i = 0; i < plans.size(); ++i)
    {
        KeptPlan& plan = plans[i];
        Surface& surface = _RunSurfaces[i];

        if (plan.Mode == KeptMode::Drawn)
        {
            continue;
        }

        ++(plan.Mode == KeptMode::Whole   ? _KeptCounts.Whole
           : plan.Mode == KeptMode::Tiled ? _KeptCounts.Tiled
                                          : _KeptCounts.Unchanged);
        _KeptCounts.TilesDrawn += plan.Changed;
        surface.Tiles = std::move(plan.Tiles);
        surface.TileColumns = plan.Columns;
        surface.TilesHeld = true;
    }

    for (size_t i = 0; i < run.Surfaces.size(); ++i)
    {
        Surface& surface = _RunSurfaces[i];

        // Port-only (HD weather): a surface drawn without its glints left them behind (the composite reads none);
        // port-only, without its stands the same (nothing stands: the indices' alpha holds every mark).
        if (i < begun.size() && begun[i] && !surface.CatchesLight)
        {
            surface.GlintsHeld = false;
        }

        if (i < begun.size() && begun[i] && !surface.Folds)
        {
            surface.StandsHeld = false;
        }

        // Let go: its textures go once the commands that read them are submitted (SDL frees them once the GPU is done).
        if (!surface.Key)
        {
            Release(surface.Target);
            Release(surface.Index);
            Release(surface.Stands);
            Release(surface.Copy);
            Release(surface.Glints);
            surface.GlintsHeld = false;
            surface.StandsHeld = false;
            surface.TilesHeld = false;
        }
    }

    _LastFrameBatches = _FrameBatches;
    _FrameBatches = 0;
    _LastFrameGlintPasses = _FrameGlintPasses;
    _FrameGlintPasses = 0;
    _LastFrameStandsPasses = _FrameStandsPasses;
    _FrameStandsPasses = 0;
    return {};
}

void MCVulkanRenderer::OnShowHdPicture(MCTexture& texture, std::shared_ptr<const MCHdArt::Frame> frame, int32_t x,
                                       int32_t y)
{
    TextureState& state = StateOf(texture);

    // A movie shows each frame once: the one shown before leaves the GPU now rather than when unused for a while.
    if (state.ShownHd != nullptr && state.ShownHd != frame)
    {
        ForgetShownHd(*state.ShownHd, MCOptionalOf(frame));
    }

    state.ShownHd = std::move(frame);
    state.ShownHdX = x;
    state.ShownHdY = y;
}

void MCVulkanRenderer::OnTextureReleased(MCTexture& texture)
{
    if (texture.Hardware == nullptr)
    {
        return;
    }

    auto& state = static_cast<TextureState&>(*texture.Hardware);

    if (state.ShownHd != nullptr)
    {
        ForgetShownHd(*state.ShownHd);
    }

    if (state.Copy.Handle != nullptr)
    {
        MCGpuCounted::Retire(state.Copy.Handle);
        _Run->Retired.push_back(state.Copy);
    }

    texture.Hardware.reset();
    texture.Dirty = true;
}

void MCVulkanRenderer::OnFrameSurfaceRemoved(const MCWindow& window)
{
    const MCAddressKey key = MCAddressKey::Of(window);

    for (Surface& surface : _Surfaces)
    {
        if (surface.Key == key)
        {
            surface.Key = MCAddressKey();
            surface.Window.reset();
            surface.RecordedWidth = 0;
            surface.RecordedHeight = 0;
        }
    }
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceTexture(const MCWindow& window, uint32_t& width,
                                                                 uint32_t& height) const
{
    WaitForRunning();
    return SurfaceTexture(SurfaceKeyOf(window), width, height);
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceTexture(MCAddressKey key, uint32_t& width,
                                                                 uint32_t& height) const
{
    for (const Surface& surface : _RunSurfaces)
    {
        if (key && surface.Key == key && surface.Target.Handle != nullptr)
        {
            width = surface.Target.Width;
            height = surface.Target.Height;
            return surface.Target.Handle;
        }
    }

    width = 0;
    height = 0;
    return nullptr;
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceIndexTexture(const MCWindow& window) const
{
    WaitForRunning();
    return SurfaceIndexTexture(SurfaceKeyOf(window));
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceIndexTexture(MCAddressKey key) const
{
    const auto found = std::ranges::find_if(_RunSurfaces, [&](const Surface& surface)
                                            { return key && surface.Key == key && surface.Index.Handle != nullptr; });
    return found != _RunSurfaces.end() ? found->Index.Handle : nullptr;
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceStandsTexture(MCAddressKey key) const
{
    const auto found = std::ranges::find_if(_RunSurfaces, [&](const Surface& surface)
                                            { return key && surface.Key == key && surface.Target.Handle != nullptr; });

    // None (nothing stands) when the last frame drew the surface without a fold.
    return found != _RunSurfaces.end() && found->StandsHeld ? found->Stands.Handle : nullptr;
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceGlintTexture(const MCWindow& window) const
{
    WaitForRunning();
    return SurfaceGlintTexture(SurfaceKeyOf(window));
}

std::shared_ptr<SDL_GPUTexture> MCVulkanRenderer::SurfaceGlintTexture(MCAddressKey key) const
{
    const auto found = std::ranges::find_if(_RunSurfaces, [&](const Surface& surface)
                                            { return key && surface.Key == key && surface.Target.Handle != nullptr; });

    if (found == _RunSurfaces.end())
    {
        return nullptr;
    }

    // Port-only (HD weather): none caught (the blank texel) when the last frame drew the surface without them.
    return found->GlintsHeld && found->Glints.Handle != nullptr ? found->Glints.Handle : _Blank.Handle;
}

std::pair<float, float> MCVulkanRenderer::SurfaceScale(const MCWindow& window) const
{
    WaitForRunning();
    return SurfaceScale(SurfaceKeyOf(window));
}

std::pair<float, float> MCVulkanRenderer::SurfaceScale(MCAddressKey key) const
{
    for (const Surface& surface : _RunSurfaces)
    {
        if (key && surface.Key == key && surface.Target.Handle != nullptr && surface.MappedWidth > 0 &&
            surface.MappedHeight > 0)
        {
            return {static_cast<float>(surface.Target.Width) / static_cast<float>(surface.MappedWidth),
                    static_cast<float>(surface.Target.Height) / static_cast<float>(surface.MappedHeight)};
        }
    }

    return {1.0f, 1.0f};
}

MCAddressKey MCVulkanRenderer::SurfaceKey(const MCWindow& window)
{
    return SurfaceKeyOf(window);
}

auto MCVulkanRenderer::SealedSize(MCAddressKey key) const -> std::optional<SealedPlace>
{
    for (const Surface& surface : _Surfaces)
    {
        if (key && surface.Key == key && surface.DrawnWidth > 0 && surface.DrawnHeight > 0)
        {
            return SealedPlace{surface.DrawnWidth, surface.DrawnHeight, surface.MappedWidth, surface.MappedHeight,
                               surface.Offset};
        }
    }

    return std::nullopt;
}

size_t MCVulkanRenderer::UploadBytesKept() const
{
    WaitForRunning();
    size_t pastSlots = 0;

    for (const SealedFrame* run : {&_Run, &_SpareRun})
    {
        pastSlots += *run != nullptr ? (*run)->Staging.PastSlots() : 0;
    }

    return (_Slots != nullptr ? _Slots->Bytes() : 0) + pastSlots;
}

size_t MCVulkanRenderer::QueuedUploadBytes() const
{
    return _Run->Staging.StagedBytes();
}

bool MCVulkanRenderer::HoldsDraws() const
{
    return !_Run->Records.empty() || !_Run->TerrainDraws.empty();
}

std::expected<void, std::string> MCVulkanRenderer::Flush(std::span<const MCUnderlay> underlays)
{
    // On this thread: a frame running on another (the presenter's) finishes first.
    WaitForRunning();

    if (!_Recording && _Run->Uploads.empty())
    {
        return {};
    }

    SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(_Device.get());

    if (commands == nullptr)
    {
        return std::unexpected(SdlError("SDL_AcquireGPUCommandBuffer"));
    }

    if (auto executed = Execute(*commands, underlays); !executed)
    {
        SDL_CancelGPUCommandBuffer(commands);
        return executed;
    }

    // Waited for: this command buffer asks for no swapchain image, and SDL's Vulkan driver frees what its finished
    // command buffers hold (descriptor sets, uniform buffers, the copies of a transfer buffer it cycled, released
    // textures) only at a submit that asked for one, or in a fence wait. A minimised window's frames come here one after
    // another, with no swapchain or vsync to pace them: unwaited, each left its command buffer and a new copy of the
    // frames' upload buffer behind until an allocation in the driver failed (0.6.3's crash in vkUpdateDescriptorSets).
    SDL_GPUFence* const fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);

    if (fence == nullptr)
    {
        return std::unexpected(SdlError("SDL_SubmitGPUCommandBufferAndAcquireFence"));
    }

    const bool waited = SDL_WaitForGPUFences(_Device.get(), true, &fence, 1);
    SDL_ReleaseGPUFence(_Device.get(), fence);

    if (!waited)
    {
        return std::unexpected(SdlError("SDL_WaitForGPUFences"));
    }

    return {};
}

auto MCVulkanRenderer::Download(std::span<const std::reference_wrapper<const Surface>> surfaces)
    -> std::expected<std::vector<std::vector<uint8_t>>, std::string>
{
    std::vector<std::reference_wrapper<const Texture>> textures;

    for (const Surface& surface : surfaces)
    {
        textures.emplace_back(surface.Index);
    }

    auto downloaded = DownloadTextures(textures, IndexPixelBytes);

    if (!downloaded)
    {
        return downloaded;
    }

    // The palette indices: each pixel's R.
    for (std::vector<uint8_t>& pixels : *downloaded)
    {
        const size_t size = pixels.size() / IndexPixelBytes;

        for (size_t pixel = 0; pixel < size; ++pixel)
        {
            pixels[pixel] = pixels[pixel * IndexPixelBytes];
        }

        pixels.resize(size);
    }

    return downloaded;
}

auto MCVulkanRenderer::DownloadTextures(std::span<const std::reference_wrapper<const Texture>> textures,
                                        uint32_t bytesPerPixel)
    -> std::expected<std::vector<std::vector<uint8_t>>, std::string>
{
    WaitForRunning();
    std::vector<std::vector<uint8_t>> pixels(textures.size());

    if (textures.empty())
    {
        return pixels;
    }

    std::vector<uint32_t> offsets;
    uint32_t total = 0;

    for (const Texture& texture : textures)
    {
        offsets.push_back(total);
        total += texture.Width * texture.Height * bytesPerPixel;
    }

    SDL_GPUCommandBuffer* commands = SDL_AcquireGPUCommandBuffer(_Device.get());

    if (commands == nullptr)
    {
        return std::unexpected(SdlError("SDL_AcquireGPUCommandBuffer"));
    }

    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
    info.size = total;
    SDL_GPUTransferBuffer* buffer = SDL_CreateGPUTransferBuffer(_Device.get(), &info);

    if (buffer == nullptr)
    {
        SDL_CancelGPUCommandBuffer(commands);
        return std::unexpected(SdlError("SDL_CreateGPUTransferBuffer(download)"));
    }

    SDL_GPUCopyPass* pass = SDL_BeginGPUCopyPass(commands);

    for (size_t i = 0; i < textures.size(); ++i)
    {
        SDL_GPUTextureRegion source{};
        const Texture& texture = textures[i];
        source.texture = texture.Handle.get();
        source.w = texture.Width;
        source.h = texture.Height;
        source.d = 1;
        SDL_GPUTextureTransferInfo destination{};
        destination.transfer_buffer = buffer;
        destination.offset = offsets[i];
        destination.pixels_per_row = texture.Width;
        destination.rows_per_layer = texture.Height;
        SDL_DownloadFromGPUTexture(pass, &source, &destination);
    }

    SDL_EndGPUCopyPass(pass);
    SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);

    if (fence == nullptr)
    {
        SDL_ReleaseGPUTransferBuffer(_Device.get(), buffer);
        return std::unexpected(SdlError("SDL_SubmitGPUCommandBufferAndAcquireFence"));
    }

    SDL_WaitForGPUFences(_Device.get(), true, &fence, 1);
    SDL_ReleaseGPUFence(_Device.get(), fence);
    const void* const memory = SDL_MapGPUTransferBuffer(_Device.get(), buffer, false);

    if (memory == nullptr)
    {
        SDL_ReleaseGPUTransferBuffer(_Device.get(), buffer);
        return std::unexpected(SdlError("SDL_MapGPUTransferBuffer(download)"));
    }

    const std::span<const uint8_t> mapped(static_cast<const uint8_t*>(memory), total);

    for (size_t i = 0; i < textures.size(); ++i)
    {
        const Texture& texture = textures[i];
        const std::span<const uint8_t> bytes =
            mapped.subspan(offsets[i], static_cast<size_t>(texture.Width) * texture.Height * bytesPerPixel);
        pixels[i].assign(bytes.begin(), bytes.end());
    }

    SDL_UnmapGPUTransferBuffer(_Device.get(), buffer);
    SDL_ReleaseGPUTransferBuffer(_Device.get(), buffer);
    return pixels;
}

auto MCVulkanRenderer::MovieColors(const MCHdArt::Frame& frame) -> std::expected<std::vector<uint8_t>, std::string>
{
    WaitForRunning();
    const auto found = _HdMovies.find(frame.Movie);

    if (frame.Format != MCHdArt::ColorFormat::Yuv420 || found == _HdMovies.end() || found->second.Frame != frame.Id ||
        found->second.Convert)
    {
        return std::unexpected(std::format("movie frame {} isn't on the GPU", frame.Id));
    }

    const std::array<std::reference_wrapper<const Texture>, 1> colors{found->second.Shown.HdColors};
    auto downloaded = DownloadTextures(colors, HdRgbaBytes);

    if (!downloaded)
    {
        return std::unexpected(downloaded.error());
    }

    return std::move(downloaded->front());
}

auto MCVulkanRenderer::HdIndices(const MCHdArt::Frame& frame) -> std::expected<std::vector<uint8_t>, std::string>
{
    WaitForRunning();
    const auto found = _HdPictures.find(frame.Id);

    if (found == _HdPictures.end())
    {
        return std::unexpected(std::format("HD frame {} isn't on the GPU", frame.Id));
    }

    const Picture& picture = found->second;
    const std::array<std::reference_wrapper<const Texture>, 1> indices{picture.Texture};
    auto downloaded = DownloadTextures(indices, static_cast<uint32_t>(MCHdArt::IndexBytes));

    if (!downloaded)
    {
        return std::unexpected(downloaded.error());
    }

    // Its place in the page (a texture of its own: all of it).
    const auto width = static_cast<size_t>(frame.OriginalWidth());
    const auto height = static_cast<size_t>(frame.OriginalHeight());
    const std::vector<uint8_t>& whole = downloaded->front();
    const size_t row = width * MCHdArt::IndexBytes;
    std::vector<uint8_t> pixels(row * height);

    for (size_t y = 0; y < height; ++y)
    {
        const size_t from = ((picture.Place.Y + y) * picture.Texture.Width + picture.Place.X) * MCHdArt::IndexBytes;
        std::copy_n(whole.begin() + static_cast<ptrdiff_t>(from), row,
                    pixels.begin() + static_cast<ptrdiff_t>(y * row));
    }

    return pixels;
}

auto MCVulkanRenderer::ReadShown(const MCWindow& screen, std::span<const MCUnderlay> underlays)
    -> std::expected<std::vector<uint8_t>, std::string>
{
    if (auto flushed = Flush(underlays); !flushed)
    {
        return std::unexpected(flushed.error());
    }

    // The surface whose window has the address (with its indices), as an index into the surfaces.
    const auto surfaceOf = [this](MCAddressKey canonical) -> std::optional<size_t>
    {
        for (size_t i = 0; i < _RunSurfaces.size(); ++i)
        {
            if (canonical && _RunSurfaces[i].Key == canonical && _RunSurfaces[i].Index.Handle != nullptr)
            {
                return i;
            }
        }

        return std::nullopt;
    };

    const std::optional<size_t> screenIndex = surfaceOf(SurfaceKeyOf(screen));

    if (!screenIndex.has_value())
    {
        return std::vector<uint8_t>{};
    }

    const Surface& screenSurface = _RunSurfaces[*screenIndex];
    const int32_t width = screen.XMax + 1;
    const int32_t height = screen.YMax + 1;
    const bool scaledScreen = screenSurface.Index.Width != static_cast<uint32_t>(width) ||
                              screenSurface.Index.Height != static_cast<uint32_t>(height);

    if (scaledScreen && (screenSurface.RecordedWidth != static_cast<uint32_t>(width) ||
                         screenSurface.RecordedHeight != static_cast<uint32_t>(height)))
    {
        return std::unexpected(std::format("the screen's surface is {}x{}, the screen {}x{}",
                                           screenSurface.RecordedWidth, screenSurface.RecordedHeight, width, height));
    }

    // The screen and the world surfaces under it, in the order the composite draws them (a later one over an earlier).
    struct Shown
    {
        MCRect Rect;
        size_t World;
    };

    std::vector<size_t> wanted{*screenIndex};
    std::vector<Shown> shown;

    for (const MCUnderlay& underlay : underlays)
    {
        const std::optional<size_t> world = surfaceOf(SourceSurfaceKey(underlay));

        if (TargetSurfaceKey(underlay) != screenSurface.Key || !world.has_value() || *world == *screenIndex)
        {
            continue;
        }

        const auto found = std::ranges::find(wanted, *world);
        shown.push_back(Shown{underlay.Rect, static_cast<size_t>(found - wanted.begin())});

        if (found == wanted.end())
        {
            wanted.push_back(*world);
        }
    }

    std::vector<std::reference_wrapper<const Surface>> wantedSurfaces;

    for (const size_t index : wanted)
    {
        wantedSurfaces.emplace_back(_RunSurfaces[index]);
    }

    auto downloaded = Download(wantedSurfaces);

    if (!downloaded)
    {
        return std::unexpected(downloaded.error());
    }

    // A sharp screen (drawn at the size it's shown) gives each window pixel the drawn pixel holding its centre, as the
    // draws that read a surface do; the window beyond the drawn part is index 0.
    if (scaledScreen)
    {
        std::vector<uint8_t> window(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
        const std::vector<uint8_t>& drawn = (*downloaded)[0];
        const uint64_t mappedWidth = std::max(screenSurface.MappedWidth, 1u);
        const uint64_t mappedHeight = std::max(screenSurface.MappedHeight, 1u);

        for (uint64_t y = 0; y < std::min<uint64_t>(mappedHeight, static_cast<uint64_t>(height)); ++y)
        {
            const uint64_t drawnY = (2 * y + 1) * screenSurface.Index.Height / (2 * mappedHeight);

            for (uint64_t x = 0; x < std::min<uint64_t>(mappedWidth, static_cast<uint64_t>(width)); ++x)
            {
                const uint64_t drawnX = (2 * x + 1) * screenSurface.Index.Width / (2 * mappedWidth);
                window[y * static_cast<uint64_t>(width) + x] = drawn[drawnY * screenSurface.Index.Width + drawnX];
            }
        }

        (*downloaded)[0] = std::move(window);
    }

    const std::vector<uint8_t>& gpu = (*downloaded)[0];
    std::vector<uint8_t> pixels = gpu;

    for (const Shown& over : shown)
    {
        const Surface& world = _RunSurfaces[wanted[over.World]];
        const std::span<const uint8_t> worldPixels = (*downloaded)[over.World];

        for (int32_t y = std::max(over.Rect.Y0, 0); y <= std::min(over.Rect.Y1, height - 1); ++y)
        {
            for (int32_t x = std::max(over.Rect.X0, 0); x <= std::min(over.Rect.X1, width - 1); ++x)
            {
                const size_t at = static_cast<size_t>(y) * width + x;
                pixels[at] = ShownIndex(gpu[at], x, y, over.Rect, worldPixels, world.Index.Width, world.Index.Height,
                                        {world.MappedWidth, world.MappedHeight}, world.Offset);
            }
        }
    }

    return pixels;
}

auto MCVulkanRenderer::Compare(std::span<const MCUnderlay> /*underlays*/, std::span<const SDL_Color> colors)
    -> std::expected<Comparison, std::string>
{
    // On this thread: the frame sealed last has run.
    WaitForRunning();

    // Every live surface, downloaded at once (the run's side: its textures), with its window (held while it is
    // compared) and the recording's side (the blended draws).
    std::vector<std::reference_wrapper<const Surface>> surfaces;
    std::vector<std::reference_wrapper<const Surface>> recordedSurfaces;
    std::vector<std::shared_ptr<MCWindow>> windows;

    for (size_t i = 0; i < _Surfaces.size() && i < _RunSurfaces.size(); ++i)
    {
        const Surface& surface = _Surfaces[i];
        const std::shared_ptr<MCWindow> window = surface.Window.lock();

        if (_RunSurfaces[i].Index.Handle != nullptr && surface.Key && window != nullptr &&
            SurfaceKeyOf(*window) == surface.Key && window->Pixels != nullptr &&
            static_cast<uint32_t>(window->XMax + 1) == surface.RecordedWidth &&
            static_cast<uint32_t>(window->YMax + 1) == surface.RecordedHeight)
        {
            surfaces.emplace_back(_RunSurfaces[i]);
            recordedSurfaces.emplace_back(surface);
            windows.push_back(window);
        }
    }

    Comparison result;

    if (surfaces.empty())
    {
        return result;
    }

    auto downloaded = Download(surfaces);

    if (!downloaded)
    {
        return std::unexpected(downloaded.error());
    }

    for (size_t surfaceIndex = 0; surfaceIndex < surfaces.size(); ++surfaceIndex)
    {
        const MCWindow& window = *windows[surfaceIndex];
        const Surface& compared = surfaces[surfaceIndex];
        const std::vector<uint8_t>& gpu = (*downloaded)[surfaceIndex];
        const int32_t width = window.XMax + 1;
        const int32_t height = window.YMax + 1;
        // A surface drawn scaled is compared drawn pixel by drawn pixel with the window pixel each one shows (on its
        // drawn grid, MCDrawnGrid).
        const auto drawnWidth = static_cast<int32_t>(compared.Index.Width);
        const auto drawnHeight = static_cast<int32_t>(compared.Index.Height);
        // The software renderer maps what blended draws covered through AlphaTable; the GPU blended colours there.
        std::vector<uint8_t> blended(static_cast<size_t>(width) * height);

        for (const MCRect& rect : recordedSurfaces[surfaceIndex].get().LastBlended)
        {
            for (int32_t y = std::max(rect.Y0, 0); y <= std::min(rect.Y1, height - 1); ++y)
            {
                const int32_t x0 = std::max(rect.X0, 0);
                const int32_t x1 = std::min(rect.X1, width - 1);

                if (x1 >= x0)
                {
                    std::fill_n(&blended[static_cast<size_t>(y) * width + x0], x1 - x0 + 1, uint8_t{1});
                }
            }
        }

        const int64_t differentBefore = result.Different;
        // Water the haze draws keeps its own index on the GPU (draw.pshader's HazedWater): the software renderer's
        // pixel is a haze table's for it.
        const auto hazedWater = [this](uint8_t cpu, uint8_t drawn)
        {
            return MCParticles::IsWaterColor(drawn) &&
                   std::ranges::any_of(_MirrorHaze,
                                       [&](const std::array<uint8_t, 256>& table) { return table[drawn] == cpu; });
        };

        // Port-only (HDSmoothCamera): only the drawn pixels that show a window pixel; the strip past the edge the
        // camera's fraction moved the picture off is never shown (MCDrawnGrid::Showing).
        const std::array<int64_t, 2> acrossShowing =
            MCDrawnGrid::Showing(static_cast<uint32_t>(width), static_cast<uint32_t>(drawnWidth), compared.Offset[0]);
        const std::array<int64_t, 2> downShowing =
            MCDrawnGrid::Showing(static_cast<uint32_t>(height), static_cast<uint32_t>(drawnHeight), compared.Offset[1]);

        for (auto y = static_cast<int32_t>(downShowing[0]); y <= downShowing[1]; ++y)
        {
            const int32_t wy =
                std::clamp(MCDrawnGrid::WindowPixel(y, static_cast<uint32_t>(height),
                                                    static_cast<uint32_t>(drawnHeight), compared.Offset[1]),
                           0, height - 1);

            for (auto x = static_cast<int32_t>(acrossShowing[0]); x <= acrossShowing[1]; ++x)
            {
                const int32_t wx =
                    std::clamp(MCDrawnGrid::WindowPixel(x, static_cast<uint32_t>(width),
                                                        static_cast<uint32_t>(drawnWidth), compared.Offset[0]),
                               0, width - 1);
                const uint8_t cpu = window.Pixels[static_cast<size_t>(wy) * width + wx];
                const uint8_t drawn = gpu[static_cast<size_t>(y) * drawnWidth + x];

                if (cpu != drawn && blended[static_cast<size_t>(wy) * width + wx] == 0 && !hazedWater(cpu, drawn))
                {
                    if (result.First.empty())
                    {
                        result.First = std::format("{}x{} surface (drawn {}x{}) at ({}, {}): software {} GPU {}", width,
                                                   height, drawnWidth, drawnHeight, wx, wy, cpu, drawn);
                    }

                    ++result.Different;
                }
            }
        }

        // -gpudump <folder>: the first differing frame of each surface, as both renderers drew it.
        const std::filesystem::path& dump = MCRenderer::MirrorDumpFolder();

        if (!dump.empty() && !colors.empty() && result.Different != differentBefore &&
            _Dumped.insert(recordedSurfaces[surfaceIndex].get().Key).second)
        {
            using Image = std::tuple<std::string_view, std::span<const uint8_t>, int32_t, int32_t>;

            for (const auto& [name, pixels, imageWidth, imageHeight] :
                 {Image{"software", window.Bytes(), width, height}, Image{"gpu", gpu, drawnWidth, drawnHeight}})
            {
                SDL_Surface* image = SDL_CreateSurface(imageWidth, imageHeight, SDL_PIXELFORMAT_INDEX8);

                if (image == nullptr)
                {
                    continue;
                }

                // The colours shown, or false colours while they are all black (a fade).
                std::array<SDL_Color, 256> shown{};
                const bool black = std::all_of(colors.begin(), colors.begin() + 256, [](const SDL_Color& color)
                                               { return color.r == 0 && color.g == 0 && color.b == 0; });

                for (size_t i = 0; i < 256; ++i)
                {
                    shown[i] = black ? SDL_Color{static_cast<uint8_t>(i), static_cast<uint8_t>(i * 7),
                                                 static_cast<uint8_t>(i * 13), 255}
                                     : colors[i];
                }

                SDL_SetPaletteColors(SDL_CreateSurfacePalette(image), shown.data(), 0, 256);

                for (int32_t y = 0; y < imageHeight; ++y)
                {
                    std::memcpy(
                        static_cast<uint8_t*>(image->pixels) + static_cast<ptrdiff_t>(y) * image->pitch,
                        pixels.subspan(static_cast<size_t>(y) * imageWidth, static_cast<size_t>(imageWidth)).data(),
                        static_cast<size_t>(imageWidth));
                }

                const std::filesystem::path path =
                    dump / std::format("mirror{}_{}x{}_{}.png", _Mirror.Frames, width, height, name);
                SDL_SavePNG(image, MCFileSystem::ToUtf8(path).c_str());
                SDL_DestroySurface(image);
            }
        }
    }

    if (result.Different != 0)
    {
        if (_Mirror.DifferentFrames < 5)
        {
            SDL_Log("MCVulkanRenderer: frame %lld differs in %lld pixels: %s", static_cast<long long>(_Mirror.Frames),
                    static_cast<long long>(result.Different), result.First.c_str());
        }

        if (_Mirror.FirstFrame < 0)
        {
            _Mirror.FirstFrame = _Mirror.Frames;
            _Mirror.First = result.First;
        }

        ++_Mirror.DifferentFrames;
    }

    ++_Mirror.Frames;
    _Mirror.Last = result;
    return result;
}
