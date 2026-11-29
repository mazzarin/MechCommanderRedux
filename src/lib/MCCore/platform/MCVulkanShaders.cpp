#include "stdafx.h"
#include "platform/MCVulkanShaders.h"
#include "platform/MCFileSystem.h"
#if defined(__APPLE__)
#include "shaders/composite.msl.h"
#include "shaders/composite_bright.msl.h"
#include "shaders/composite_crowns.msl.h"
#include "shaders/composite_dry.msl.h"
#include "shaders/composite_field.msl.h"
#include "shaders/composite_puddle.msl.h"
#include "shaders/composite_unspecked.msl.h"
#include "shaders/draw.msl.h"
#include "shaders/draw_basic.msl.h"
#include "shaders/draw_basic_stands.msl.h"
#include "shaders/draw_hd.msl.h"
#include "shaders/draw_hd_stands.msl.h"
#include "shaders/draw_stands.msl.h"
#include "shaders/draw_terrain.msl.h"
#include "shaders/draw_terrain_stands.msl.h"
#include "shaders/draw_trees.msl.h"
#include "shaders/draw_trees_stands.msl.h"
#include "shaders/ground.msl.h"
#include "shaders/ground_stands.msl.h"
#include "shaders/hdcoverage.msl.h"
#include "shaders/instance.msl.h"
#include "shaders/movie.msl.h"
#include "shaders/quad.msl.h"
#include "shaders/terrain.msl.h"
#include "shaders/ui.msl.h"
#include "shaders/ui_movie.msl.h"
#include "shaders/ui_picture.msl.h"
// A built-in shader's code in Format: the Mac build's MSL.
#define MC_BUILT_IN_SHADER(name) MC_##name##_msl
#else
#include "shaders/composite.spv.h"
#include "shaders/composite_bright.spv.h"
#include "shaders/composite_crowns.spv.h"
#include "shaders/composite_dry.spv.h"
#include "shaders/composite_field.spv.h"
#include "shaders/composite_puddle.spv.h"
#include "shaders/composite_unspecked.spv.h"
#include "shaders/draw.spv.h"
#include "shaders/draw_basic.spv.h"
#include "shaders/draw_basic_stands.spv.h"
#include "shaders/draw_hd.spv.h"
#include "shaders/draw_hd_stands.spv.h"
#include "shaders/draw_stands.spv.h"
#include "shaders/draw_terrain.spv.h"
#include "shaders/draw_terrain_stands.spv.h"
#include "shaders/draw_trees.spv.h"
#include "shaders/draw_trees_stands.spv.h"
#include "shaders/ground.spv.h"
#include "shaders/ground_stands.spv.h"
#include "shaders/hdcoverage.spv.h"
#include "shaders/instance.spv.h"
#include "shaders/movie.spv.h"
#include "shaders/quad.spv.h"
#include "shaders/terrain.spv.h"
#include "shaders/ui.spv.h"
#include "shaders/ui_movie.spv.h"
#include "shaders/ui_picture.spv.h"
// A built-in shader's code in Format: dxc's SPIR-V.
#define MC_BUILT_IN_SHADER(name) MC_##name##_spirv
#endif

namespace MCVulkanShaders
{
    const MCShaderInfo Quad{MCShader::Quad, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1};
    const MCShaderInfo Composite{MCShader::Composite, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositeBright{MCShader::CompositeBright, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositeField{MCShader::CompositeField, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositeCrowns{MCShader::CompositeCrowns, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositeDry{MCShader::CompositeDry, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositePuddle{MCShader::CompositePuddle, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers, 1};
    const MCShaderInfo CompositeUnspecked{MCShader::CompositeUnspecked, SDL_GPU_SHADERSTAGE_FRAGMENT, CompositeSamplers,
                                          1};
    const MCShaderInfo DrawVertex{MCShader::Instance, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1, 1};
    const MCShaderInfo DrawFragment{MCShader::Draw, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawBasicFragment{MCShader::DrawBasic, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawTerrainFragment{MCShader::DrawTerrain, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawHdFragment{MCShader::DrawHd, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo GroundFragment{MCShader::Ground, SDL_GPU_SHADERSTAGE_FRAGMENT, GroundSamplers, 1};
    const MCShaderInfo DrawStandsFragment{MCShader::DrawStands, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawBasicStandsFragment{MCShader::DrawBasicStands, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawTerrainStandsFragment{MCShader::DrawTerrainStands, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawHdStandsFragment{MCShader::DrawHdStands, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawTreesFragment{MCShader::DrawTrees, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo DrawTreesStandsFragment{MCShader::DrawTreesStands, SDL_GPU_SHADERSTAGE_FRAGMENT, 9, 1};
    const MCShaderInfo GroundStandsFragment{MCShader::GroundStands, SDL_GPU_SHADERSTAGE_FRAGMENT, GroundSamplers, 1};
    const MCShaderInfo MovieFragment{MCShader::Movie, SDL_GPU_SHADERSTAGE_FRAGMENT, 3, 1};
    const MCShaderInfo UiMovieFragment{MCShader::UiMovie, SDL_GPU_SHADERSTAGE_FRAGMENT, 4, 1};
    const MCShaderInfo HdCoverageFragment{MCShader::HdCoverage, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1};
    const MCShaderInfo TerrainVertex{MCShader::Terrain, SDL_GPU_SHADERSTAGE_VERTEX, 1, 1, 2};
    const MCShaderInfo UiVertex{MCShader::Ui, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1, 1};
    const MCShaderInfo UiFragment{MCShader::UiPicture, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 0};

    std::string_view Name(MCShader shader)
    {
        switch (shader)
        {
            case MCShader::Quad:
                return "quad";
            case MCShader::Composite:
                return "composite";
            case MCShader::Instance:
                return "instance";
            case MCShader::Draw:
                return "draw";
            case MCShader::Terrain:
                return "terrain";
            case MCShader::DrawBasic:
                return "draw_basic";
            case MCShader::DrawTerrain:
                return "draw_terrain";
            case MCShader::DrawHd:
                return "draw_hd";
            case MCShader::Ground:
                return "ground";
            case MCShader::CompositeBright:
                return "composite_bright";
            case MCShader::CompositeField:
                return "composite_field";
            case MCShader::CompositeDry:
                return "composite_dry";
            case MCShader::CompositePuddle:
                return "composite_puddle";
            case MCShader::CompositeUnspecked:
                return "composite_unspecked";
            case MCShader::Movie:
                return "movie";
            case MCShader::UiMovie:
                return "ui_movie";
            case MCShader::HdCoverage:
                return "hdcoverage";
            case MCShader::DrawStands:
                return "draw_stands";
            case MCShader::DrawBasicStands:
                return "draw_basic_stands";
            case MCShader::DrawTerrainStands:
                return "draw_terrain_stands";
            case MCShader::DrawHdStands:
                return "draw_hd_stands";
            case MCShader::GroundStands:
                return "ground_stands";
            case MCShader::DrawTrees:
                return "draw_trees";
            case MCShader::DrawTreesStands:
                return "draw_trees_stands";
            case MCShader::CompositeCrowns:
                return "composite_crowns";
            case MCShader::Ui:
                return "ui";
            case MCShader::UiPicture:
                return "ui_picture";
        }

        return {};
    }

    std::span<const unsigned char> BuiltInCode(MCShader shader)
    {
        switch (shader)
        {
            case MCShader::Quad:
                return MC_BUILT_IN_SHADER(quad);
            case MCShader::Composite:
                return MC_BUILT_IN_SHADER(composite);
            case MCShader::Instance:
                return MC_BUILT_IN_SHADER(instance);
            case MCShader::Draw:
                return MC_BUILT_IN_SHADER(draw);
            case MCShader::Terrain:
                return MC_BUILT_IN_SHADER(terrain);
            case MCShader::DrawBasic:
                return MC_BUILT_IN_SHADER(draw_basic);
            case MCShader::DrawTerrain:
                return MC_BUILT_IN_SHADER(draw_terrain);
            case MCShader::DrawHd:
                return MC_BUILT_IN_SHADER(draw_hd);
            case MCShader::Ground:
                return MC_BUILT_IN_SHADER(ground);
            case MCShader::CompositeBright:
                return MC_BUILT_IN_SHADER(composite_bright);
            case MCShader::CompositeField:
                return MC_BUILT_IN_SHADER(composite_field);
            case MCShader::CompositeDry:
                return MC_BUILT_IN_SHADER(composite_dry);
            case MCShader::CompositePuddle:
                return MC_BUILT_IN_SHADER(composite_puddle);
            case MCShader::CompositeUnspecked:
                return MC_BUILT_IN_SHADER(composite_unspecked);
            case MCShader::Movie:
                return MC_BUILT_IN_SHADER(movie);
            case MCShader::UiMovie:
                return MC_BUILT_IN_SHADER(ui_movie);
            case MCShader::HdCoverage:
                return MC_BUILT_IN_SHADER(hdcoverage);
            case MCShader::DrawStands:
                return MC_BUILT_IN_SHADER(draw_stands);
            case MCShader::DrawBasicStands:
                return MC_BUILT_IN_SHADER(draw_basic_stands);
            case MCShader::DrawTerrainStands:
                return MC_BUILT_IN_SHADER(draw_terrain_stands);
            case MCShader::DrawHdStands:
                return MC_BUILT_IN_SHADER(draw_hd_stands);
            case MCShader::GroundStands:
                return MC_BUILT_IN_SHADER(ground_stands);
            case MCShader::DrawTrees:
                return MC_BUILT_IN_SHADER(draw_trees);
            case MCShader::DrawTreesStands:
                return MC_BUILT_IN_SHADER(draw_trees_stands);
            case MCShader::CompositeCrowns:
                return MC_BUILT_IN_SHADER(composite_crowns);
            case MCShader::Ui:
                return MC_BUILT_IN_SHADER(ui);
            case MCShader::UiPicture:
                return MC_BUILT_IN_SHADER(ui_picture);
        }

        return {};
    }

    std::vector<std::filesystem::path> SearchFolders()
    {
        std::vector<std::filesystem::path> folders;

        // SDL keeps the base path (null when it can't tell).
        if (SDL_GetBasePath() != nullptr)
        {
            folders.push_back(MCFileSystem::FromUtf8(SDL_GetBasePath()) / "shaders");
        }

        if (const std::filesystem::path& data = MCFileSystem::GameRoot(); !data.empty())
        {
            folders.push_back(data / "shaders");
        }

        return folders;
    }

    namespace
    {
        /// <summary>The first replacement for <paramref name="name"/>, or empty.</summary>
        std::filesystem::path FindReplacement(std::string_view name)
        {
            // Replacements are SPIR-V, so only a SPIR-V build takes one.
            if (Format != SDL_GPU_SHADERFORMAT_SPIRV)
            {
                return {};
            }

            const std::string file = std::format("{}.spv", name);

            for (const std::filesystem::path& folder : SearchFolders())
            {
                std::error_code error;
                const std::filesystem::path path = folder / file;

                if (std::filesystem::is_regular_file(path, error))
                {
                    return path;
                }
            }

            return {};
        }

        std::vector<unsigned char> ReadFile(const std::filesystem::path& path)
        {
            std::ifstream stream(path, std::ios::binary);
            return std::vector<unsigned char>(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }
    }

    std::expected<MCGpuHandle<SDL_GPUShader>, std::string> Load(std::shared_ptr<SDL_GPUDevice> device,
                                                                const MCShaderInfo& info)
    {
        const std::string name(Name(info.Shader));
        const std::span<const unsigned char> builtIn = BuiltInCode(info.Shader);
        SDL_GPUShaderCreateInfo create{};
        create.code = builtIn.data();
        create.code_size = builtIn.size();
        create.entrypoint = EntryPoint;
        create.format = Format;
        create.stage = info.Stage;
        create.num_samplers = info.Samplers;
        create.num_uniform_buffers = info.UniformBuffers;
        create.num_storage_buffers = info.StorageBuffers;
        std::vector<unsigned char> replacement;

        if (const std::filesystem::path path = FindReplacement(name); !path.empty())
        {
            replacement = ReadFile(path);

            if (replacement.empty() || replacement.size() % 4 != 0)
            {
                SDL_Log("MCVulkanShaders: %s isn't SPIR-V; using the built-in %s", MCFileSystem::ToUtf8(path).c_str(),
                        name.c_str());
            }
            else
            {
                create.code = replacement.data();
                create.code_size = replacement.size();
                SDL_Log("MCVulkanShaders: %s replaced by %s", name.c_str(), MCFileSystem::ToUtf8(path).c_str());
            }
        }

        MCGpuHandle<SDL_GPUShader> shader(SDL_CreateGPUShader(device.get(), &create), MCGpuRelease{device});

        if (shader == nullptr && create.code != builtIn.data())
        {
            SDL_Log("MCVulkanShaders: the replacement for %s failed (%s); using the built-in", name.c_str(),
                    SDL_GetError());
            create.code = builtIn.data();
            create.code_size = builtIn.size();
            shader.reset(SDL_CreateGPUShader(device.get(), &create));
        }

        if (shader == nullptr)
        {
            return std::unexpected(std::format("SDL_CreateGPUShader({}): {}", name, SDL_GetError()));
        }

        return shader;
    }
}
