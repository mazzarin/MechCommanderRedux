#pragma once

#include "platform/MCSdlHandle.h"
#include "platform/MCUiDraws.h"

#include <unordered_set>

/// <summary>
/// Port-only (SPEC-menus.md, "How it's built"): the remade menus' draws (platform/MCUiDraws.h) drawn by the GPU, for the
/// GPU renderer's presenter (MCVulkanPresenter): over the window's swapchain image once the frame is blitted to it, as
/// the last thing before it's shown. Each draw's triangles from a storage buffer (shaders/ui.vshader), its picture's
/// texel times its colour, both premultiplied, blended over (ONE, ONE_MINUS_SRC_ALPHA; shaders/ui_picture.pshader),
/// its scissor SDL GPU's. A 1998 picture is sampled nearest, an HD one linearly.
/// </summary>
/// <remarks>
/// Threads: the game's (the presenter shows its frames there), with the command buffer the frame is shown on.
/// </remarks>
class MCUiGpu
{
    struct Key
    {
        explicit Key() = default;
    };

public:
    explicit MCUiGpu(Key) {}
    ~MCUiGpu();
    MCUiGpu(const MCUiGpu&) = delete;
    MCUiGpu& operator=(const MCUiGpu&) = delete;

    /// <summary>The shaders and samplers for <paramref name="device"/>; why not when they can't be made.</summary>
    static std::expected<std::unique_ptr<MCUiGpu>, std::string> Create(std::shared_ptr<SDL_GPUDevice> device);

    /// <summary>
    /// Draws <paramref name="draws"/> on <paramref name="commands"/> over <paramref name="target"/> (its
    /// <paramref name="format"/>, <paramref name="width"/> x <paramref name="height"/> pixels), first cleared to
    /// transparent when <paramref name="clear"/>; the pictures it hasn't drawn before uploaded first. Their colours
    /// are scaled by <paramref name="shown"/> (the frame's fade: 1 none, 0 black), their coverage kept.
    /// </summary>
    std::expected<void, std::string> Draw(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                          SDL_GPUTextureFormat format, uint32_t width, uint32_t height,
                                          const MCUiDraws& draws, bool clear, float shown = 1.0f);

    /// <summary>
    /// Port-only (the WIP 13 review): <paramref name="draws"/> drawn as <see cref="Draw"/> draws them, their vertices
    /// kept on the GPU for the next: the same draws again (a frame whose menus didn't change, or only their fade), on a
    /// target of the same size, are drawn from them, nothing packed or uploaded; other draws are packed from the first
    /// that differs from the last ones' (MCUiSameDraw: a frame whose cursor or a row under the mouse changed packs only
    /// from there), then uploaded.
    /// </summary>
    std::expected<void, std::string> DrawKept(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                              SDL_GPUTextureFormat format, uint32_t width, uint32_t height,
                                              const std::shared_ptr<const MCUiDraws>& draws, bool clear,
                                              float shown = 1.0f);

    /// <summary>The pictures' textures kept (each let go of once its picture is gone).</summary>
    size_t TexturesKept() const { return _Textures.size(); }

    /// <summary>
    /// The pipeline drawing on a target of <paramref name="format"/>, made the first time (Port-only, the WIP 14
    /// review: the presenter has the window's made as it starts, a job with its own, not in the first menu's frame).
    /// </summary>
    std::expected<std::reference_wrapper<SDL_GPUGraphicsPipeline>, std::string> PipelineFor(
        SDL_GPUTextureFormat format);

    /// <summary>
    /// Port-only, for the tests (the WIP 15 review): from now on every pipeline not made yet is refused, as a GPU that
    /// can't make the menus' leaves them; false, made again.
    /// </summary>
    static void RefusePipelinesForTests(bool refused);

    /// <summary>
    /// Port-only (the WIP 14 review): the longest side of a texture the device holds asked now (MCGpuLimits: on
    /// Vulkan, an instance of the game's own), as the presenter starts, not at the first picture over Vulkan's least.
    /// </summary>
    void AskLargestSide();

    /// <summary>
    /// Port-only, for the tests: whether <see cref="PipelineFor"/> has made <paramref name="format"/>'s and the largest
    /// side is known.
    /// </summary>
    bool Prepared(SDL_GPUTextureFormat format) const { return _Pipelines.contains(format) && _LargestSide.has_value(); }

    /// <summary>
    /// For the tests: the times the vertices were uploaded, the draws packed into them, and the pictures' textures made,
    /// in all.
    /// </summary>
    uint64_t VertexUploads() const { return _VertexUploads; }
    uint64_t DrawsPacked() const { return _DrawsPacked; }
    uint64_t TexturesMade() const { return _TexturesMade; }
    /// <summary>For the tests: the movie frames whose colours it made (MCUiTexture::Movie), in all.</summary>
    uint64_t MoviesMade() const { return _MoviesMade; }

private:
    /// <summary>A movie frame's planes (Y, U, V), and the textures ui_movie.pshader samples (the planes, the scan lines).</summary>
    static constexpr size_t MoviePlanes = 3;
    static constexpr size_t MovieSampled = MoviePlanes + 1;

    /// <summary>
    /// A vertex as ui.vshader reads it: its place and texture place, then its premultiplied colour (unfaded: the shader
    /// scales it by the frame's fade).
    /// </summary>
    struct MCGpuVertex
    {
        std::array<float, 4> Place;
        std::array<float, 4> Color;
    };

    /// <summary>A draw's run in the vertices' buffer.</summary>
    struct MCRun
    {
        uint32_t First = 0;
        uint32_t Count = 0;
        SDL_GPUTexture* Texture = nullptr;
        SDL_GPUSampler* Sampler = nullptr;
        SDL_Rect Scissor{};
    };

    /// <summary>
    /// What the vertices' buffer holds: the draws packed into it, for a target of <see cref="Width"/> x
    /// <see cref="Height"/>, as the vertices (a copy of the buffer's) and the runs drawn from them, and where each draw's
    /// start in each.
    /// </summary>
    struct MCPacked
    {
        /// <summary>The draws kept (<see cref="DrawKept"/>'s, which keeps their pictures); none: not kept.</summary>
        std::shared_ptr<const MCUiDraws> Draws;
        uint32_t Width = 0;
        uint32_t Height = 0;
        std::vector<MCGpuVertex> Vertices;
        std::vector<MCRun> Runs;
        std::vector<size_t> DrawVertices;
        std::vector<size_t> DrawRuns;
    };

    /// <summary>
    /// <paramref name="draws"/>' draws from <paramref name="from"/> on packed after those <see cref="_Packed"/> holds of
    /// the first <paramref name="from"/>, for a target of <paramref name="width"/> x <paramref name="height"/>, their
    /// pictures uploaded first, then the vertices uploaded, on one copy pass.
    /// </summary>
    std::expected<void, std::string> Pack(SDL_GPUCommandBuffer& commands, uint32_t width, uint32_t height,
                                          const MCUiDraws& draws, size_t from);
    /// <summary>
    /// The runs <see cref="_Packed"/> holds drawn over <paramref name="target"/>, their colours scaled by
    /// <paramref name="shown"/>.
    /// </summary>
    std::expected<void, std::string> DrawRuns(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                              SDL_GPUGraphicsPipeline& pipeline, uint32_t width, uint32_t height,
                                              bool clear, float shown);

    /// <summary>
    /// A texture of the <paramref name="width"/> x <paramref name="height"/> RGBA8 <paramref name="pixels"/>, uploaded on
    /// <paramref name="pass"/>; why not when it can't be made.
    /// </summary>
    std::expected<MCGpuHandle<SDL_GPUTexture>, std::string> Upload(SDL_GPUCopyPass& pass,
                                                                   std::span<const uint8_t> pixels, uint32_t width,
                                                                   uint32_t height);
    /// <summary>
    /// <paramref name="picture"/>'s texture, uploaded on <paramref name="pass"/>: a copy scaled down to fit when it's over
    /// the largest texture the device holds (MCGpuLimits, asked the first time a picture is over the least any holds:
    /// the HD main menu painting is 4608 wide, some Vulkan devices take 4096), which draws the same parts.
    /// </summary>
    std::expected<MCGpuHandle<SDL_GPUTexture>, std::string> UploadPicture(SDL_GPUCopyPass& pass,
                                                                          const MCUiTexture& picture);
    /// <summary>
    /// The <paramref name="width"/> x <paramref name="height"/> RGBA8 <paramref name="pixels"/> copied into
    /// <paramref name="transfer"/> and uploaded on <paramref name="pass"/> over the whole of <paramref name="texture"/>,
    /// both cycled when <paramref name="cycle"/> (the frames drawing what they held keep it).
    /// </summary>
    std::expected<void, std::string> CopyInto(SDL_GPUCopyPass& pass, SDL_GPUTransferBuffer& transfer,
                                              SDL_GPUTexture& texture, std::span<const uint8_t> pixels, uint32_t width,
                                              uint32_t height, bool cycle);
    /// <summary>The vertices' buffer, grown to hold <paramref name="bytes"/>, and their transfer buffer filled.</summary>
    std::expected<void, std::string> FillVertices(SDL_GPUCopyPass& pass, std::span<const std::byte> bytes);

    /// <summary>
    /// A picture's texture, kept by its number (a live picture's by its live number: MCUiTexture::Live), and which
    /// picture it shows, at what size.
    /// </summary>
    struct MCKept
    {
        std::weak_ptr<const MCUiTexture> Picture;
        MCGpuHandle<SDL_GPUTexture> Texture;
        uint64_t Shows = 0;
        int32_t Width = 0;
        int32_t Height = 0;
        /// <summary>A live picture's frames' transfer buffer (cycled), made at its second frame.</summary>
        MCGpuHandle<SDL_GPUTransferBuffer> Transfer;
        /// <summary>
        /// Port-only (the WIP 14 review): a movie's frames' Y, U and V planes (R8), their transfer buffer (cycled), and
        /// the scan line tables they were drawn under last (R8, a row a frame row, a byte each a byte can be) and which;
        /// their colours are <see cref="Texture"/>'s, drawn into (<see cref="MakeMovies"/>).
        /// </summary>
        std::array<MCGpuHandle<SDL_GPUTexture>, MoviePlanes> Planes;
        MCGpuHandle<SDL_GPUTransferBuffer> PlaneTransfer;
        MCGpuHandle<SDL_GPUTexture> Scan;
        std::shared_ptr<const std::vector<MCUiScanTable>> ScanTables;
    };

    /// <summary>shaders/ui_movie.pshader's uniforms (as movie.pshader's, then the scan lines' rows).</summary>
    struct MCMovieUniforms
    {
        std::array<int32_t, 4> Factors{};
        std::array<int32_t, 4> BlueFactors{};
        std::array<int32_t, 4> Sizes{};
        std::array<int32_t, 4> Scan{};
    };

    /// <summary>
    /// A movie frame uploaded, its colours to make before the draws sample them: the texture they go in, and what the
    /// shader samples (its planes, then the scan line tables: a white texel without).
    /// </summary>
    struct MCMovieMaking
    {
        SDL_GPUTexture* Colors = nullptr;
        std::array<SDL_GPUTexture*, MovieSampled> Sampled{};
        uint32_t Width = 0;
        uint32_t Height = 0;
        MCMovieUniforms Uniforms;
    };

    /// <summary>
    /// Port-only (the WIP 14 review): the movie frame <paramref name="picture"/> (MCUiTexture::Movie) put in
    /// <paramref name="kept"/> on <paramref name="pass"/>: its textures made for its size, its planes uploaded, and its
    /// scan line tables when they changed; its colours made after the pass (<see cref="MakeMovies"/>).
    /// </summary>
    std::expected<void, std::string> UploadMovie(SDL_GPUCopyPass& pass, MCKept& kept, const MCUiTexture& picture);
    /// <summary>
    /// The movie frames uploaded on the copy pass just ended made colours on <paramref name="commands"/>, each drawn
    /// whole into its texture (cycled: a frame still drawing the last keeps it), before the draws sample them.
    /// </summary>
    std::expected<void, std::string> MakeMovies(SDL_GPUCommandBuffer& commands);
    /// <summary>The movies' pipeline (quad.vshader and ui_movie.pshader, into RGBA8), made the first time.</summary>
    std::expected<std::reference_wrapper<SDL_GPUGraphicsPipeline>, std::string> MoviePipeline();
    /// <summary>A 2D texture of <paramref name="format"/> for <paramref name="usage"/>; why not.</summary>
    std::expected<MCGpuHandle<SDL_GPUTexture>, std::string> MakeTexture(SDL_GPUTextureFormat format,
                                                                        SDL_GPUTextureUsageFlags usage, uint32_t width,
                                                                        uint32_t height);
    /// <summary>
    /// <paramref name="bytes"/> copied into <paramref name="transfer"/> (cycled when <paramref name="cycle"/>); why not.
    /// </summary>
    std::expected<void, std::string> Fill(SDL_GPUTransferBuffer& transfer, std::span<const std::byte> bytes,
                                          bool cycle);

    /// <summary>
    /// <paramref name="picture"/>, the next frame of the live picture <paramref name="kept"/> holds, written over it on
    /// <paramref name="pass"/>.
    /// </summary>
    std::expected<void, std::string> UploadOver(SDL_GPUCopyPass& pass, MCKept& kept, const MCUiTexture& picture);

    std::shared_ptr<SDL_GPUDevice> _Device;
    MCGpuHandle<SDL_GPUShader> _Vertex;
    MCGpuHandle<SDL_GPUShader> _Fragment;
    MCGpuHandle<SDL_GPUSampler> _Nearest;
    MCGpuHandle<SDL_GPUSampler> _Linear;
    std::map<SDL_GPUTextureFormat, MCGpuHandle<SDL_GPUGraphicsPipeline>> _Pipelines;
    /// <summary>A white texel: an untextured draw samples it.</summary>
    MCGpuHandle<SDL_GPUTexture> _White;
    std::unordered_map<uint64_t, MCKept> _Textures;
    /// <summary>
    /// Port-only (the WIP 16 review): the pictures whose texture couldn't be made, said once each. One picture's
    /// failure leaves it blank, the rest of the menus drawn; the menus' failure (MCMenusFailure) is the whole draw's.
    /// </summary>
    std::unordered_set<uint64_t> _LeftBlank;
    void LeftBlank(uint64_t key, const std::string& error);
    /// <summary>The longest side of a texture the device holds, once a picture has needed it.</summary>
    std::optional<int32_t> _LargestSide;
    MCGpuHandle<SDL_GPUBuffer> _Vertices;
    MCGpuHandle<SDL_GPUTransferBuffer> _VertexTransfer;
    uint32_t _VertexCapacity = 0;
    MCPacked _Packed;
    uint64_t _VertexUploads = 0;
    uint64_t _DrawsPacked = 0;
    uint64_t _TexturesMade = 0;
    /// <summary>Port-only (the WIP 14 review): the movies' pipeline, and the frames uploaded whose colours are due.</summary>
    MCGpuHandle<SDL_GPUGraphicsPipeline> _MoviePipeline;
    std::vector<MCMovieMaking> _MoviesDue;
    uint64_t _MoviesMade = 0;
};

/// <summary>
/// The size a <paramref name="width"/> x <paramref name="height"/> picture is uploaded at to a GPU whose textures are at
/// most <paramref name="largest"/> a side (0: no limit): its own when it fits; else scaled down to fit, its shape kept
/// (each side rounded, at least 1).
/// </summary>
SDL_Point MCUiFittedSize(int32_t width, int32_t height, int32_t largest);
