#include "stdafx.h"
#include "platform/MCUiGpu.h"
#include "platform/MCFrameLog.h"
#include "platform/MCGpuLimits.h"
#include "platform/MCVulkanShaders.h"
#include "sprite/MCHdMovie.h"

namespace
{
    constexpr uint32_t PixelBytes = 4;
    /// <summary>Port-only, for the tests: every pipeline not made yet refused (MCUiGpu::RefusePipelinesForTests).</summary>
    std::atomic<bool> PipelinesRefused = false;
    constexpr float ByteMax = 255.0f;
    /// <summary>quad.vshader's rectangle: two triangles, six vertices.</summary>
    constexpr uint32_t QuadVertices = 6;
    /// <summary>A scan line table's bytes a row: one for each a colour's byte can be.</summary>
    constexpr uint32_t ScanValues = std::tuple_size_v<MCUiScanTable>;
    static_assert(sizeof(MCUiScanTable) == ScanValues, "a scan line table's rows lie end to end");

    /// <summary>quad.vshader's uniforms: the rectangle (left, top, width, height) and the target's size.</summary>
    struct MCQuadUniforms
    {
        std::array<float, 4> Rect;
        std::array<float, 4> TargetSize;
    };

    /// <summary>
    /// ui.vshader's uniforms: the target's size in pixels and how much of the colours shows (the frame's fade: 1 none, 0
    /// black), then the run's first vertex.
    /// </summary>
    struct MCUiUniforms
    {
        std::array<float, 4> TargetSize;
        std::array<uint32_t, 4> Batch;
    };

    std::string SdlError(std::string_view what)
    {
        return std::format("the menus' GPU drawing, {}: {}", what, SDL_GetError());
    }

    /// <summary><paramref name="rect"/> kept within a target of <paramref name="width"/> x <paramref name="height"/>.</summary>
    SDL_Rect Within(const SDL_Rect& rect, uint32_t width, uint32_t height)
    {
        const int left = std::clamp(rect.x, 0, static_cast<int>(width));
        const int top = std::clamp(rect.y, 0, static_cast<int>(height));
        const int right = std::clamp(rect.x + rect.w, left, static_cast<int>(width));
        const int bottom = std::clamp(rect.y + rect.h, top, static_cast<int>(height));
        return SDL_Rect{left, top, right - left, bottom - top};
    }
}

MCUiGpu::~MCUiGpu() = default;

std::expected<std::unique_ptr<MCUiGpu>, std::string> MCUiGpu::Create(std::shared_ptr<SDL_GPUDevice> device)
{
    auto ui = std::make_unique<MCUiGpu>(Key{});
    ui->_Device = std::move(device);
    auto vertex = MCVulkanShaders::Load(ui->_Device, MCVulkanShaders::UiVertex);

    if (!vertex)
    {
        return std::unexpected(vertex.error());
    }

    auto fragment = MCVulkanShaders::Load(ui->_Device, MCVulkanShaders::UiFragment);

    if (!fragment)
    {
        return std::unexpected(fragment.error());
    }

    ui->_Vertex = std::move(*vertex);
    ui->_Fragment = std::move(*fragment);
    SDL_GPUSamplerCreateInfo sampler{};
    sampler.min_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mag_filter = SDL_GPU_FILTER_NEAREST;
    sampler.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    sampler.address_mode_u = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_v = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    ui->_Nearest =
        MCGpuHandle<SDL_GPUSampler>(SDL_CreateGPUSampler(ui->_Device.get(), &sampler), MCGpuRelease{ui->_Device});
    sampler.min_filter = SDL_GPU_FILTER_LINEAR;
    sampler.mag_filter = SDL_GPU_FILTER_LINEAR;
    ui->_Linear =
        MCGpuHandle<SDL_GPUSampler>(SDL_CreateGPUSampler(ui->_Device.get(), &sampler), MCGpuRelease{ui->_Device});

    if (ui->_Nearest == nullptr || ui->_Linear == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUSampler"));
    }

    return ui;
}

void MCUiGpu::LeftBlank(uint64_t key, const std::string& error)
{
    if (_LeftBlank.insert(key).second)
    {
        SDL_Log("Menus: picture %llu left blank, its texture not made: %s", static_cast<unsigned long long>(key),
                error.c_str());
    }
}

void MCUiGpu::AskLargestSide()
{
    if (!_LargestSide.has_value())
    {
        _LargestSide = MCGpuLimits::LargestTextureSide(*_Device);
    }
}

auto MCUiGpu::PipelineFor(SDL_GPUTextureFormat format)
    -> std::expected<std::reference_wrapper<SDL_GPUGraphicsPipeline>, std::string>
{
    if (const auto found = _Pipelines.find(format); found != _Pipelines.end())
    {
        return std::ref(*found->second);
    }

    if (PipelinesRefused.load(std::memory_order_relaxed))
    {
        return std::unexpected(
            std::format("the menus' pipeline (format {}) refused by the tests", static_cast<int>(format)));
    }

    SDL_GPUColorTargetDescription target{};
    target.format = format;
    SDL_GPUColorTargetBlendState& blend = target.blend_state;
    blend.enable_blend = true;
    blend.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    blend.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend.color_blend_op = SDL_GPU_BLENDOP_ADD;
    blend.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    blend.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    blend.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    SDL_GPUGraphicsPipelineCreateInfo pipeline{};
    pipeline.vertex_shader = _Vertex.get();
    pipeline.fragment_shader = _Fragment.get();
    pipeline.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pipeline.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pipeline.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pipeline.target_info.num_color_targets = 1;
    pipeline.target_info.color_target_descriptions = &target;
    MCGpuHandle<SDL_GPUGraphicsPipeline> made(SDL_CreateGPUGraphicsPipeline(_Device.get(), &pipeline),
                                              MCGpuRelease{_Device});

    if (made == nullptr)
    {
        return std::unexpected(
            SdlError(std::format("SDL_CreateGPUGraphicsPipeline(format {})", static_cast<int>(format))));
    }

    SDL_GPUGraphicsPipeline& kept = *made;
    _Pipelines.emplace(format, std::move(made));
    return std::ref(kept);
}

void MCUiGpu::RefusePipelinesForTests(bool refused)
{
    PipelinesRefused.store(refused, std::memory_order_relaxed);
}

auto MCUiGpu::Upload(SDL_GPUCopyPass& pass, std::span<const uint8_t> pixels, uint32_t width, uint32_t height)
    -> std::expected<MCGpuHandle<SDL_GPUTexture>, std::string>
{
    const size_t bytes = static_cast<size_t>(width) * height * PixelBytes;

    if (width == 0 || height == 0 || pixels.size() < bytes)
    {
        return std::unexpected(std::format("the menus' {}x{} picture has {} bytes", width, height, pixels.size()));
    }

    std::expected<MCGpuHandle<SDL_GPUTexture>, std::string> texture =
        MakeTexture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
    SDL_GPUTransferBufferCreateInfo transfer{};
    transfer.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
    transfer.size = static_cast<uint32_t>(bytes);
    MCGpuHandle<SDL_GPUTransferBuffer> buffer(SDL_CreateGPUTransferBuffer(_Device.get(), &transfer),
                                              MCGpuRelease{_Device});

    if (!texture || buffer == nullptr)
    {
        return std::unexpected(SdlError(std::format("a {}x{} picture's texture", width, height)));
    }

    // The transfer buffer is let go of on return; SDL keeps it until the upload has run.
    if (auto copied = CopyInto(pass, *buffer, **texture, pixels, width, height, false); !copied)
    {
        return std::unexpected(copied.error());
    }

    _TexturesMade++;
    return std::move(*texture);
}

auto MCUiGpu::MakeTexture(SDL_GPUTextureFormat format, SDL_GPUTextureUsageFlags usage, uint32_t width, uint32_t height)
    -> std::expected<MCGpuHandle<SDL_GPUTexture>, std::string>
{
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = format;
    info.usage = usage;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    MCGpuHandle<SDL_GPUTexture> texture(SDL_CreateGPUTexture(_Device.get(), &info), MCGpuRelease{_Device});

    if (texture == nullptr)
    {
        return std::unexpected(
            SdlError(std::format("a {}x{} texture (format {})", width, height, static_cast<int>(format))));
    }

    return texture;
}

std::expected<void, std::string> MCUiGpu::Fill(SDL_GPUTransferBuffer& transfer, std::span<const std::byte> bytes,
                                               bool cycle)
{
    void* mapped = SDL_MapGPUTransferBuffer(_Device.get(), &transfer, cycle);

    if (mapped == nullptr)
    {
        return std::unexpected(SdlError(std::format("SDL_MapGPUTransferBuffer({} bytes)", bytes.size())));
    }

    std::memcpy(mapped, bytes.data(), bytes.size());
    SDL_UnmapGPUTransferBuffer(_Device.get(), &transfer);
    return {};
}

std::expected<void, std::string> MCUiGpu::CopyInto(SDL_GPUCopyPass& pass, SDL_GPUTransferBuffer& transfer,
                                                   SDL_GPUTexture& texture, std::span<const uint8_t> pixels,
                                                   uint32_t width, uint32_t height, bool cycle)
{
    if (auto filled =
            Fill(transfer, std::as_bytes(pixels.first(static_cast<size_t>(width) * height * PixelBytes)), cycle);
        !filled)
    {
        return std::unexpected(std::format("a {}x{} picture: {}", width, height, filled.error()));
    }

    SDL_GPUTextureTransferInfo source{};
    source.transfer_buffer = &transfer;
    source.pixels_per_row = width;
    source.rows_per_layer = height;
    SDL_GPUTextureRegion region{};
    region.texture = &texture;
    region.w = width;
    region.h = height;
    region.d = 1;
    SDL_UploadToGPUTexture(&pass, &source, &region, cycle);
    return {};
}

std::expected<void, std::string> MCUiGpu::UploadOver(SDL_GPUCopyPass& pass, MCKept& kept, const MCUiTexture& picture)
{
    const auto width = static_cast<uint32_t>(picture.Width);
    const auto height = static_cast<uint32_t>(picture.Height);
    const size_t bytes = static_cast<size_t>(width) * height * PixelBytes;

    if (picture.Pixels.size() < bytes)
    {
        return std::unexpected(std::format("the menus' live picture {} ({}x{}) has {} bytes", picture.Live, width,
                                           height, picture.Pixels.size()));
    }

    if (kept.Transfer == nullptr)
    {
        SDL_GPUTransferBufferCreateInfo transfer{};
        transfer.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transfer.size = static_cast<uint32_t>(bytes);
        kept.Transfer = MCGpuHandle<SDL_GPUTransferBuffer>(SDL_CreateGPUTransferBuffer(_Device.get(), &transfer),
                                                           MCGpuRelease{_Device});

        if (kept.Transfer == nullptr)
        {
            return std::unexpected(SdlError(std::format("live picture {}'s transfer buffer", picture.Live)));
        }
    }

    // Both cycled: a frame still drawing the last one keeps it.
    if (auto copied = CopyInto(pass, *kept.Transfer, *kept.Texture, picture.Pixels, width, height, true); !copied)
    {
        return copied;
    }

    kept.Shows = picture.Id;
    return {};
}

auto MCUiGpu::UploadPicture(SDL_GPUCopyPass& pass, const MCUiTexture& picture)
    -> std::expected<MCGpuHandle<SDL_GPUTexture>, std::string>
{
    const auto width = static_cast<uint32_t>(std::max(picture.Width, 0));
    const auto height = static_cast<uint32_t>(std::max(picture.Height, 0));

    // Every GPU holds a picture this size; a larger one is measured against this one's largest texture.
    if (std::max(picture.Width, picture.Height) <= MCGpuLimits::VulkanLeast)
    {
        return Upload(pass, picture.Pixels, width, height);
    }

    AskLargestSide();
    const SDL_Point fitted = MCUiFittedSize(picture.Width, picture.Height, *_LargestSide);

    if (fitted.x == picture.Width && fitted.y == picture.Height)
    {
        return Upload(pass, picture.Pixels, width, height);
    }

    const std::expected<MCSdlHandle<SDL_Surface>, std::string> scaled =
        MCUiScaled(picture, SDL_Rect{0, 0, picture.Width, picture.Height}, fitted.x, fitted.y);

    if (!scaled)
    {
        return std::unexpected(std::format("the menus' GPU drawing, {}", scaled.error()));
    }

    const SDL_Surface& copy = **scaled;

    if (copy.pitch != fitted.x * static_cast<int>(PixelBytes))
    {
        return std::unexpected(std::format("the menus' GPU drawing, picture {}'s {}x{} copy has rows of {} bytes",
                                           picture.Id, fitted.x, fitted.y, copy.pitch));
    }

    SDL_Log("Menus: picture %llu (%dx%d) is over the GPU's %d a side: drawn from a %dx%d copy",
            static_cast<unsigned long long>(picture.Id), picture.Width, picture.Height, *_LargestSide, fitted.x,
            fitted.y);
    return Upload(pass, std::span(static_cast<const uint8_t*>(copy.pixels), static_cast<size_t>(copy.pitch) * copy.h),
                  static_cast<uint32_t>(fitted.x), static_cast<uint32_t>(fitted.y));
}

std::expected<void, std::string> MCUiGpu::FillVertices(SDL_GPUCopyPass& pass, std::span<const std::byte> bytes)
{
    const auto size = static_cast<uint32_t>(bytes.size());

    if (size > _VertexCapacity)
    {
        // The first buffer holds a screen's worth (a few hundred boxes and letters); it doubles from there.
        constexpr uint32_t FirstVertices = 4096;
        uint32_t capacity = std::max<uint32_t>(_VertexCapacity, sizeof(MCGpuVertex) * FirstVertices);

        while (capacity < size)
        {
            capacity *= 2;
        }

        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_GRAPHICS_STORAGE_READ;
        info.size = capacity;
        _Vertices = MCGpuHandle<SDL_GPUBuffer>(SDL_CreateGPUBuffer(_Device.get(), &info), MCGpuRelease{_Device});
        SDL_GPUTransferBufferCreateInfo transfer{};
        transfer.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        transfer.size = capacity;
        _VertexTransfer = MCGpuHandle<SDL_GPUTransferBuffer>(SDL_CreateGPUTransferBuffer(_Device.get(), &transfer),
                                                             MCGpuRelease{_Device});

        if (_Vertices == nullptr || _VertexTransfer == nullptr)
        {
            _VertexCapacity = 0;
            return std::unexpected(SdlError(std::format("a {}-byte vertex buffer", capacity)));
        }

        _VertexCapacity = capacity;
    }

    // Cycled: a frame still drawing from the last fill keeps its own.
    void* mapped = SDL_MapGPUTransferBuffer(_Device.get(), _VertexTransfer.get(), true);

    if (mapped == nullptr)
    {
        return std::unexpected(SdlError("SDL_MapGPUTransferBuffer(the vertices)"));
    }

    std::memcpy(mapped, bytes.data(), bytes.size());
    SDL_UnmapGPUTransferBuffer(_Device.get(), _VertexTransfer.get());
    const SDL_GPUTransferBufferLocation source{.transfer_buffer = _VertexTransfer.get(), .offset = 0};
    const SDL_GPUBufferRegion region{.buffer = _Vertices.get(), .offset = 0, .size = size};
    SDL_UploadToGPUBuffer(&pass, &source, &region, true);
    _VertexUploads++;
    return {};
}

std::expected<void, std::string> MCUiGpu::Draw(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                               SDL_GPUTextureFormat format, uint32_t width, uint32_t height,
                                               const MCUiDraws& draws, bool clear, float shown)
{
    auto pipeline = PipelineFor(format);

    if (!pipeline)
    {
        return std::unexpected(pipeline.error());
    }

    // Packed whole: the buffer then holds no draws kept.
    _Packed.Draws.reset();

    if (auto packed = Pack(commands, width, height, draws, 0); !packed)
    {
        return packed;
    }

    return DrawRuns(commands, target, *pipeline, width, height, clear, shown);
}

std::expected<void, std::string> MCUiGpu::DrawKept(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                                   SDL_GPUTextureFormat format, uint32_t width, uint32_t height,
                                                   const std::shared_ptr<const MCUiDraws>& draws, bool clear,
                                                   float shown)
{
    auto pipeline = PipelineFor(format);

    if (!pipeline)
    {
        return std::unexpected(pipeline.error());
    }

    // The draws the buffer holds that these begin with: all of them when they're the same ones. Port-only (the WIP 14
    // review): a fade's level is the shader's, so a fade draws from them too.
    const std::shared_ptr<const MCUiDraws>& before = _Packed.Draws;
    const bool comparable = before != nullptr && _Packed.Width == width && _Packed.Height == height;
    size_t same = 0;

    if (comparable)
    {
        const std::vector<MCUiDraw>& was = before->Draws;
        const std::vector<MCUiDraw>& now = draws->Draws;
        same = before == draws ? now.size() : 0;

        while (same < was.size() && same < now.size() && MCUiSameDraw(was[same], now[same]))
        {
            same++;
        }
    }

    if (!comparable || same != draws->Draws.size() || same != before->Draws.size())
    {
        if (auto packed = Pack(commands, width, height, *draws, same); !packed)
        {
            return packed;
        }
    }

    _Packed.Draws = draws;
    return DrawRuns(commands, target, *pipeline, width, height, clear, shown);
}

std::expected<void, std::string> MCUiGpu::Pack(SDL_GPUCommandBuffer& commands, uint32_t width, uint32_t height,
                                               const MCUiDraws& draws, size_t from)
{
    MCPacked& packed = _Packed;

    // The first draws' vertices and runs kept as they are; the rest packed again.
    if (const size_t kept = std::min(from, packed.DrawVertices.size()); kept < packed.DrawVertices.size())
    {
        packed.Vertices.resize(packed.DrawVertices[kept]);
        packed.Runs.resize(packed.DrawRuns[kept]);
        packed.DrawVertices.resize(kept);
        packed.DrawRuns.resize(kept);
    }

    packed.Width = width;
    packed.Height = height;
    SDL_GPUCopyPass* const pass = SDL_BeginGPUCopyPass(&commands);

    if (pass == nullptr)
    {
        packed = MCPacked{};
        return std::unexpected(SdlError("SDL_BeginGPUCopyPass"));
    }

    const auto upload = [&]() -> std::expected<void, std::string>
    {
        if (_White == nullptr)
        {
            constexpr std::array<uint8_t, PixelBytes> White = {255, 255, 255, 255};
            auto white = Upload(*pass, White, 1, 1);

            if (!white)
            {
                return std::unexpected(white.error());
            }

            _White = std::move(*white);
        }

        for (size_t at = packed.DrawVertices.size(); at < draws.Draws.size(); at++)
        {
            const MCUiDraw& draw = draws.Draws[at];
            SDL_GPUTexture* texture = _White.get();

            if (draw.Texture != nullptr)
            {
                const MCUiTexture& picture = *draw.Texture;
                // Port-only (the WIP 13 review): a live picture's frames share one texture, each written over the
                // last's when it's the same size (one that fits every GPU: not scaled); the video made a new one for
                // each.
                const uint64_t key = picture.Live != 0 ? picture.Live : picture.Id;
                auto found = _Textures.find(key);

                // Port-only (the WIP 14 review): a movie's frame, its planes uploaded and its colours made here.
                if (picture.Movie != nullptr && (found == _Textures.end() || found->second.Shows != picture.Id))
                {
                    MCFrameLog::Scope part("present.menus.upload");
                    found = _Textures.try_emplace(key).first;

                    if (auto movie = UploadMovie(*pass, found->second, picture); !movie)
                    {
                        _Textures.erase(found);
                        LeftBlank(key, movie.error());
                        continue;
                    }
                }

                if (found != _Textures.end() && found->second.Shows != picture.Id)
                {
                    MCFrameLog::Scope part("present.menus.upload");

                    if (found->second.Width == picture.Width && found->second.Height == picture.Height &&
                        std::max(picture.Width, picture.Height) <= MCGpuLimits::VulkanLeast)
                    {
                        if (auto over = UploadOver(*pass, found->second, picture); !over)
                        {
                            LeftBlank(key, over.error());
                            continue;
                        }
                    }
                    else
                    {
                        _Textures.erase(found);
                        found = _Textures.end();
                    }
                }

                if (found == _Textures.end())
                {
                    MCFrameLog::Scope part("present.menus.upload");
                    auto made = UploadPicture(*pass, picture);

                    if (!made)
                    {
                        LeftBlank(key, made.error());
                        continue;
                    }

                    found = _Textures
                                .emplace(key, MCKept{.Picture = {},
                                                     .Texture = std::move(*made),
                                                     .Shows = picture.Id,
                                                     .Width = picture.Width,
                                                     .Height = picture.Height})
                                .first;
                }

                found->second.Picture = draw.Texture;
                texture = found->second.Texture.get();
            }

            const MCUiGeometry& geometry = *draw.Geometry;
            const MCRun run{.First = static_cast<uint32_t>(packed.Vertices.size()),
                            .Count = static_cast<uint32_t>(geometry.Indices.size()),
                            .Texture = texture,
                            .Sampler = draw.Texture != nullptr && draw.Texture->Smooth ? _Linear.get() : _Nearest.get(),
                            .Scissor = Within(draw.Scissor.value_or(
                                                  SDL_Rect{0, 0, static_cast<int>(width), static_cast<int>(height)}),
                                              width, height)};
            packed.DrawVertices.push_back(packed.Vertices.size());
            packed.DrawRuns.push_back(packed.Runs.size());

            for (const int32_t index : geometry.Indices)
            {
                if (index < 0 || static_cast<size_t>(index) >= geometry.Vertices.size())
                {
                    return std::unexpected(
                        std::format("a menus' draw names vertex {} of {}", index, geometry.Vertices.size()));
                }

                const MCUiVertex& vertex = geometry.Vertices[static_cast<size_t>(index)];
                packed.Vertices.push_back(MCGpuVertex{
                    .Place = {static_cast<float>(MCUiPlace(vertex.X, draw.X)),
                              static_cast<float>(MCUiPlace(vertex.Y, draw.Y)), vertex.U, vertex.V},
                    .Color = {vertex.Color[0] / ByteMax, vertex.Color[1] / ByteMax, vertex.Color[2] / ByteMax,
                              vertex.Color[3] / ByteMax},
                });
            }

            if (run.Count > 0 && run.Scissor.w > 0 && run.Scissor.h > 0)
            {
                packed.Runs.push_back(run);
            }

            _DrawsPacked++;
        }

        return packed.Vertices.empty() ? std::expected<void, std::string>{}
                                       : FillVertices(*pass, std::as_bytes(std::span(packed.Vertices)));
    };

    auto uploaded = upload();
    SDL_EndGPUCopyPass(pass);

    // Port-only (the WIP 14 review): the movie frames just uploaded made colours, before the draws sample them.
    if (uploaded)
    {
        uploaded = MakeMovies(commands);
    }

    _MoviesDue.clear();

    // Half packed, or not uploaded: nothing kept.
    if (!uploaded)
    {
        packed = MCPacked{};
    }

    return uploaded;
}

std::expected<void, std::string> MCUiGpu::DrawRuns(SDL_GPUCommandBuffer& commands, SDL_GPUTexture& target,
                                                   SDL_GPUGraphicsPipeline& pipeline, uint32_t width, uint32_t height,
                                                   bool clear, float shown)
{
    SDL_GPUColorTargetInfo color{};
    color.texture = &target;
    color.load_op = clear ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_LOAD;
    color.store_op = SDL_GPU_STOREOP_STORE;
    color.clear_color = SDL_FColor{0.0f, 0.0f, 0.0f, 0.0f};
    SDL_GPURenderPass* const render = SDL_BeginGPURenderPass(&commands, &color, 1, nullptr);

    if (render == nullptr)
    {
        return std::unexpected(SdlError("SDL_BeginGPURenderPass"));
    }

    const std::vector<MCRun>& runs = _Packed.Runs;

    if (!runs.empty())
    {
        SDL_BindGPUGraphicsPipeline(render, &pipeline);
        SDL_GPUBuffer* const buffer = _Vertices.get();
        SDL_BindGPUVertexStorageBuffers(render, 0, &buffer, 1);
        const SDL_GPUViewport viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        SDL_SetGPUViewport(render, &viewport);
    }

    for (const MCRun& run : runs)
    {
        SDL_SetGPUScissor(render, &run.Scissor);
        const SDL_GPUTextureSamplerBinding binding{.texture = run.Texture, .sampler = run.Sampler};
        SDL_BindGPUFragmentSamplers(render, 0, &binding, 1);
        const MCUiUniforms uniforms{
            .TargetSize = {static_cast<float>(width), static_cast<float>(height), shown, 0.0f},
            .Batch = {run.First, 0, 0, 0},
        };

        SDL_PushGPUVertexUniformData(&commands, 0, &uniforms, sizeof(uniforms));
        SDL_DrawGPUPrimitives(render, run.Count, 1, 0, 0);
    }

    SDL_EndGPURenderPass(render);
    // The textures of pictures nothing holds any more are let go of (SDL keeps them until the GPU is done with them);
    // the draws kept hold theirs.
    std::erase_if(_Textures, [](const auto& entry) { return entry.second.Picture.expired(); });
    return {};
}

std::expected<void, std::string> MCUiGpu::UploadMovie(SDL_GPUCopyPass& pass, MCKept& kept, const MCUiTexture& picture)
{
    const MCHdArt::Frame& frame = *picture.Movie;
    const auto width = static_cast<uint32_t>(std::max(frame.Width, 0));
    const auto height = static_cast<uint32_t>(std::max(frame.Height, 0));
    const uint32_t chromaWidth = (width + 1) / 2;
    const uint32_t chromaHeight = (height + 1) / 2;
    const size_t lumaBytes = static_cast<size_t>(width) * height;
    const size_t chromaBytes = static_cast<size_t>(chromaWidth) * chromaHeight;
    const std::optional<MCYuvFactors> factors = MCHdMovie::Factors(frame.Colorspace);
    const std::vector<MCUiScanTable>* const tables = picture.ScanTables.get();
    const bool scanned = tables != nullptr && !tables->empty();

    if (frame.Format != MCHdArt::ColorFormat::Yuv420 || width == 0 || height == 0 || !factors.has_value() ||
        frame.Colors.size() != lumaBytes + 2 * chromaBytes || (scanned && tables->size() != height))
    {
        return std::unexpected(std::format(
            "the menus' movie picture {} ({}x{}, colour space {:#x}) has {} bytes of planes and {} scan line rows",
            picture.Id, frame.Width, frame.Height, static_cast<uint32_t>(frame.Colorspace), frame.Colors.size(),
            tables != nullptr ? tables->size() : 0));
    }

    // Its textures made for its size (its first frame, or one of another size), its planes' transfer buffer with them.
    if (kept.Planes[0] == nullptr || kept.Width != frame.Width || kept.Height != frame.Height)
    {
        constexpr SDL_GPUTextureUsageFlags DrawnInto = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
        auto colors = MakeTexture(SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, DrawnInto, width, height);
        auto luma = MakeTexture(SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, width, height);
        auto blue =
            MakeTexture(SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, chromaWidth, chromaHeight);
        auto red = MakeTexture(SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, chromaWidth, chromaHeight);
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        info.size = static_cast<uint32_t>(frame.Colors.size());
        MCGpuHandle<SDL_GPUTransferBuffer> transfer(SDL_CreateGPUTransferBuffer(_Device.get(), &info),
                                                    MCGpuRelease{_Device});

        for (const auto* made : {&colors, &luma, &blue, &red})
        {
            if (!*made)
            {
                return std::unexpected(std::format("the menus' movie picture {}: {}", picture.Id, made->error()));
            }
        }

        if (transfer == nullptr)
        {
            return std::unexpected(SdlError(std::format("movie picture {}'s transfer buffer", picture.Id)));
        }

        kept.Texture = std::move(*colors);
        kept.Planes = {std::move(*luma), std::move(*blue), std::move(*red)};
        kept.PlaneTransfer = std::move(transfer);
        kept.Transfer.reset();
        kept.Scan.reset();
        kept.ScanTables.reset();
        kept.Width = frame.Width;
        kept.Height = frame.Height;
        _TexturesMade++;
    }

    // Its scan lines' tables, uploaded when they change (a video's are its own, made at its first HD frame).
    if (scanned && kept.ScanTables != picture.ScanTables)
    {
        auto scan = MakeTexture(SDL_GPU_TEXTUREFORMAT_R8_UNORM, SDL_GPU_TEXTUREUSAGE_SAMPLER, ScanValues, height);
        SDL_GPUTransferBufferCreateInfo info{};
        info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        info.size = ScanValues * height;
        // Let go of on return; SDL keeps it until the upload has run.
        const MCGpuHandle<SDL_GPUTransferBuffer> transfer(SDL_CreateGPUTransferBuffer(_Device.get(), &info),
                                                          MCGpuRelease{_Device});

        if (!scan || transfer == nullptr)
        {
            return std::unexpected(std::format("the menus' movie picture {}'s scan lines: {}", picture.Id,
                                               !scan ? scan.error() : SdlError("its transfer buffer")));
        }

        if (auto filled = Fill(*transfer, std::as_bytes(std::span(*tables)), false); !filled)
        {
            return std::unexpected(
                std::format("the menus' movie picture {}'s scan lines: {}", picture.Id, filled.error()));
        }

        const SDL_GPUTextureTransferInfo source{
            .transfer_buffer = transfer.get(), .offset = 0, .pixels_per_row = ScanValues, .rows_per_layer = height};
        const SDL_GPUTextureRegion region{.texture = scan->get(), .w = ScanValues, .h = height, .d = 1};
        SDL_UploadToGPUTexture(&pass, &source, &region, false);
        kept.Scan = std::move(*scan);
        kept.ScanTables = picture.ScanTables;
    }

    // Its planes, the transfer buffer and the textures cycled: a frame still drawing the last keeps them.
    if (auto filled = Fill(*kept.PlaneTransfer, std::as_bytes(std::span(frame.Colors)), true); !filled)
    {
        return std::unexpected(std::format("the menus' movie picture {}: {}", picture.Id, filled.error()));
    }

    const std::array<SDL_Point, MoviePlanes> sizes = {
        SDL_Point{static_cast<int>(width), static_cast<int>(height)},
        SDL_Point{static_cast<int>(chromaWidth), static_cast<int>(chromaHeight)},
        SDL_Point{static_cast<int>(chromaWidth), static_cast<int>(chromaHeight)}};
    uint32_t offset = 0;

    for (size_t plane = 0; plane < MoviePlanes; ++plane)
    {
        const auto planeWidth = static_cast<uint32_t>(sizes[plane].x);
        const auto planeHeight = static_cast<uint32_t>(sizes[plane].y);
        const SDL_GPUTextureTransferInfo source{.transfer_buffer = kept.PlaneTransfer.get(),
                                                .offset = offset,
                                                .pixels_per_row = planeWidth,
                                                .rows_per_layer = planeHeight};
        const SDL_GPUTextureRegion region{
            .texture = kept.Planes[plane].get(), .w = planeWidth, .h = planeHeight, .d = 1};
        SDL_UploadToGPUTexture(&pass, &source, &region, true);
        offset += planeWidth * planeHeight;
    }

    _MoviesDue.push_back(
        MCMovieMaking{.Colors = kept.Texture.get(),
                      .Sampled = {kept.Planes[0].get(), kept.Planes[1].get(), kept.Planes[2].get(),
                                  scanned ? kept.Scan.get() : _White.get()},
                      .Width = width,
                      .Height = height,
                      .Uniforms = {.Factors = {factors->YShift, factors->YFactor, factors->VRed, factors->UGreen},
                                   .BlueFactors = {factors->VGreen, factors->UBlue, 0, 0},
                                   .Sizes = {static_cast<int32_t>(width), static_cast<int32_t>(height),
                                             static_cast<int32_t>(chromaWidth), static_cast<int32_t>(chromaHeight)},
                                   .Scan = {scanned ? static_cast<int32_t>(height) : 0, 0, 0, 0}}});
    kept.Shows = picture.Id;
    return {};
}

auto MCUiGpu::MoviePipeline() -> std::expected<std::reference_wrapper<SDL_GPUGraphicsPipeline>, std::string>
{
    if (_MoviePipeline != nullptr)
    {
        return std::ref(*_MoviePipeline);
    }

    auto vertex = MCVulkanShaders::Load(_Device, MCVulkanShaders::Quad);

    if (!vertex)
    {
        return std::unexpected(vertex.error());
    }

    auto fragment = MCVulkanShaders::Load(_Device, MCVulkanShaders::UiMovieFragment);

    if (!fragment)
    {
        return std::unexpected(fragment.error());
    }

    // Every pixel drawn whole: no blend.
    SDL_GPUColorTargetDescription target{};
    target.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo pipeline{};
    pipeline.vertex_shader = vertex->get();
    pipeline.fragment_shader = fragment->get();
    pipeline.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    pipeline.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    pipeline.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    pipeline.target_info.num_color_targets = 1;
    pipeline.target_info.color_target_descriptions = &target;
    _MoviePipeline = MCGpuHandle<SDL_GPUGraphicsPipeline>(SDL_CreateGPUGraphicsPipeline(_Device.get(), &pipeline),
                                                          MCGpuRelease{_Device});

    if (_MoviePipeline == nullptr)
    {
        return std::unexpected(SdlError("SDL_CreateGPUGraphicsPipeline(the movies' colours)"));
    }

    return std::ref(*_MoviePipeline);
}

std::expected<void, std::string> MCUiGpu::MakeMovies(SDL_GPUCommandBuffer& commands)
{
    if (_MoviesDue.empty())
    {
        return {};
    }

    auto pipeline = MoviePipeline();

    if (!pipeline)
    {
        return std::unexpected(pipeline.error());
    }

    for (const MCMovieMaking& movie : _MoviesDue)
    {
        const auto width = static_cast<float>(movie.Width);
        const auto height = static_cast<float>(movie.Height);
        const MCQuadUniforms quad{.Rect = {0.0f, 0.0f, width, height}, .TargetSize = {width, height, 0.0f, 0.0f}};
        // Every pixel is drawn: what the colours held needn't be kept.
        SDL_GPUColorTargetInfo target{};
        target.texture = movie.Colors;
        target.load_op = SDL_GPU_LOADOP_DONT_CARE;
        target.store_op = SDL_GPU_STOREOP_STORE;
        target.cycle = true;
        SDL_GPURenderPass* const render = SDL_BeginGPURenderPass(&commands, &target, 1, nullptr);

        if (render == nullptr)
        {
            return std::unexpected(SdlError(
                std::format("SDL_BeginGPURenderPass(a {}x{} movie frame's colours)", movie.Width, movie.Height)));
        }

        std::array<SDL_GPUTextureSamplerBinding, MovieSampled> bindings{};

        for (size_t at = 0; at < MovieSampled; ++at)
        {
            bindings[at] = SDL_GPUTextureSamplerBinding{.texture = movie.Sampled[at], .sampler = _Nearest.get()};
        }

        SDL_BindGPUGraphicsPipeline(render, &pipeline->get());
        SDL_BindGPUFragmentSamplers(render, 0, bindings.data(), static_cast<uint32_t>(bindings.size()));
        SDL_PushGPUVertexUniformData(&commands, 0, &quad, sizeof(quad));
        SDL_PushGPUFragmentUniformData(&commands, 0, &movie.Uniforms, sizeof(movie.Uniforms));
        SDL_DrawGPUPrimitives(render, QuadVertices, 1, 0, 0);
        SDL_EndGPURenderPass(render);
        _MoviesMade++;
    }

    return {};
}

SDL_Point MCUiFittedSize(int32_t width, int32_t height, int32_t largest)
{
    const int32_t longest = std::max(width, height);

    if (largest <= 0 || longest <= largest)
    {
        return SDL_Point{width, height};
    }

    const double scale = static_cast<double>(largest) / static_cast<double>(longest);
    const auto fit = [&](int32_t side)
    { return std::clamp(static_cast<int32_t>(std::lround(static_cast<double>(side) * scale)), 1, largest); };
    return SDL_Point{fit(width), fit(height)};
}
