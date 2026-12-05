#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

/// <summary>
/// Port-only: the HD art pack's frame file (<c>.hdf</c>) as written, shared by the game's HD art (sprite/MCHdArt.h's
/// EncodeHdf and DecodeHdf) and the map pictures the map editor draws (terrain/MCMapPictures.h). Plain C++.
/// </summary>
namespace MCHdfFile
{
    inline constexpr std::array<uint8_t, 4> Magic = {'M', 'C', 'H', 'D'};
    inline constexpr uint32_t Version = 1;
    /// <summary>A version 2 pack's frame (MCHdArt::Frame::Marked): the same layout, its green saying what each pixel
    /// is.</summary>
    inline constexpr uint32_t MarkedVersion = 2;
    inline constexpr uint32_t Bc7 = 1;
    /// <summary>The colour format of a frame holding its blended pixels (MCHdArt::Frame::Blended).</summary>
    inline constexpr uint32_t Bc7Blended = 2;
    /// <summary>The colour format of a frame of BC5 blocks (MCHdArt::ColorFormat::Bc5: a relief map).</summary>
    inline constexpr uint32_t Bc5 = 3;
    inline constexpr size_t HeaderBytes = 16;

    /// <summary>A frame file's header: its version, colour format, scale, and the original's width and height.</summary>
    struct MCHeader
    {
        uint32_t Version = MCHdfFile::Version;
        uint32_t Format = Bc7;
        uint32_t Scale = 1;
        uint32_t Width = 0;
        uint32_t Height = 0;
    };

    /// <summary>
    /// A frame file: <c>MCHD</c>, version (u16), colour format (u8), scale (u8), the original's width and height (u16
    /// each), the colours' bytes (u32), the colours, then the indices. Little-endian.
    /// </summary>
    inline std::vector<uint8_t> Bytes(const MCHeader& header, std::span<const uint8_t> colours,
                                      std::span<const uint8_t> indices)
    {
        constexpr uint32_t BitsPerByte = 8;
        std::vector<uint8_t> bytes(Magic.begin(), Magic.end());
        bytes.reserve(HeaderBytes + colours.size() + indices.size());
        const auto little = [&](uint32_t value, uint32_t size)
        {
            for (uint32_t i = 0; i < size; ++i)
            {
                bytes.push_back(static_cast<uint8_t>(value >> (BitsPerByte * i)));
            }
        };

        little(header.Version, 2);
        little(header.Format, 1);
        little(header.Scale, 1);
        little(header.Width, 2);
        little(header.Height, 2);
        little(static_cast<uint32_t>(colours.size()), 4);
        bytes.insert(bytes.end(), colours.begin(), colours.end());
        bytes.insert(bytes.end(), indices.begin(), indices.end());
        return bytes;
    }
}
