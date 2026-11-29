#pragma once

// A small HD movie for the tests: SVT-AV1 4.2.0 (preset 8, CRF 20, BT.709 limited range), three 32x24 frames of red,
// green and blue in IVF, as tools/seedvr2 writes the pack's movies; and movie frames of random planes, which the GPU's
// colours are checked on (the game's renderer's and the menus').

#include "sprite/MCHdArt.h"

#include <random>

namespace MCHdMovieFixture
{
    inline constexpr int32_t Width = 32;
    inline constexpr int32_t Height = 24;
    inline constexpr uint32_t Frames = 3;
    /// <summary>Each frame's colour as dav1d and SDL decode it (red, green, blue), within <see cref="Tolerance"/>.</summary>
    inline constexpr std::array<std::array<uint8_t, 3>, Frames> Colors{{{252, 0, 0}, {0, 254, 0}, {0, 0, 251}}};
    inline constexpr int Tolerance = 8;

    inline std::vector<uint8_t> Bytes()
    {
        const std::string_view hex =
            "444b49460000200041563031200018000f00000001000000030000000000000029000000000000000000000012000a0d02000005"
            "513f71abe4408080413216100087000000000100000bef7528c0d6bd6ef8edad803b00000001000000000000001200321b280200"
            "4000003d1c0030c1040000300015ed1f606d66044d37107d321a3002000000497aa000000200030000165f4b547b2f49bf0902a0"
            "05000000020000000000000012001a0198";
        std::vector<uint8_t> bytes;

        for (size_t i = 0; i + 1 < hex.size(); i += 2)
        {
            bytes.push_back(static_cast<uint8_t>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16)));
        }

        return bytes;
    }

    /// <summary>Writes the movie, or <paramref name="bytes"/>, to <paramref name="path"/>.</summary>
    inline void Write(const std::filesystem::path& path, std::span<const uint8_t> bytes)
    {
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary)
            .write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    /// <summary>The bytes a movie frame's random planes take: its Y's, and its U's and V's, lowest and highest.</summary>
    struct PlaneBytes
    {
        int LumaLow = 0;
        int LumaHigh = UINT8_MAX;
        int ChromaLow = 0;
        int ChromaHigh = UINT8_MAX;
    };

    /// <summary>
    /// Bytes whose sums SDL's table holds (its clampU8 takes -128 to 383 times 64) in every colour space: there its C
    /// conversion and its SSE2 one (an x86 CPU's) make the same colours. A limited range's Y keeps to 16-235, the U and
    /// V of all to 72-184 (a strong colour's); every byte is as likely otherwise, sums past SDL's table too.
    /// </summary>
    inline constexpr PlaneBytes InTableLimited{16, 235, 72, 184};
    inline constexpr PlaneBytes InTableFull{0, UINT8_MAX, 72, 184};
    inline constexpr PlaneBytes EveryByte{};

    /// <summary>
    /// A frame of a movie (<paramref name="movie"/>) of random planes of <paramref name="bytes"/> in
    /// <paramref name="colorspace"/>, <paramref name="width"/> x <paramref name="height"/> at <paramref name="scale"/>
    /// HD pixels an original's, over the original's indices <paramref name="indices"/>.
    /// </summary>
    inline std::shared_ptr<MCHdArt::Frame> RandomMovieFrame(std::mt19937& random, uint64_t movie,
                                                            SDL_Colorspace colorspace, const PlaneBytes& bytes,
                                                            int32_t width, int32_t height, int32_t scale,
                                                            uint8_t indices)
    {
        auto frame = std::make_shared<MCHdArt::Frame>();
        frame->Id = MCHdArt::NewFrameId();
        frame->Movie = movie;
        frame->Width = width;
        frame->Height = height;
        frame->Scale = scale;
        frame->Format = MCHdArt::ColorFormat::Yuv420;
        frame->Colorspace = colorspace;
        const auto luma = static_cast<size_t>(width) * height;
        const auto chroma = static_cast<size_t>((width + 1) / 2) * ((height + 1) / 2);
        frame->Colors.resize(luma + 2 * chroma);
        std::uniform_int_distribution<int> lumaBytes(bytes.LumaLow, bytes.LumaHigh);
        std::uniform_int_distribution<int> chromaBytes(bytes.ChromaLow, bytes.ChromaHigh);
        const std::span<uint8_t> planes = frame->Colors;
        std::ranges::generate(planes.first(luma), [&] { return static_cast<uint8_t>(lumaBytes(random)); });
        std::ranges::generate(planes.subspan(luma), [&] { return static_cast<uint8_t>(chromaBytes(random)); });

        for (int32_t pixel = 0; pixel < frame->OriginalWidth() * frame->OriginalHeight(); ++pixel)
        {
            frame->Indices.push_back(indices);
            frame->Indices.push_back(MCHdArt::HasIndex);
        }

        return frame;
    }
}
