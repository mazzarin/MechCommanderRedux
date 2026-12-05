#include "stdafx.h"
#include "EditorHdPictures.h"
#include "lib/packet.h"
#include "terrain/MCMapPictures.h"

#include <array>
#include <expected>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

// Port-only (Redux HD): the map's own Redux HD pictures, drawn at each save (EditorHdPictures.h).

namespace
{
    /// <summary>The map files' extensions the drawing reads.</summary>
    const char* const DAT_EXTENSION = ".dat";
    const char* const ELV_EXTENSION = ".elv";
    const char* const OBJ_EXTENSION = ".obj";
    const char* const TGA_EXTENSION = ".tga";
    const char* const LOGISTIC_TGA_EXTENSION = ".log.tga";
    /// <summary>The missions' palettes (their PaletteSystem): GTiles maps' and the rest's.</summary>
    const char* const GTILES_PALETTE = "palettex";
    const char* const TILES_PALETTE = "palette";
    /// <summary>The terrain's metres a tile, as Teditor\Template.txt gives every map's .fit.</summary>
    inline constexpr float METERS_PER_VERTEX = 128.0f;

    /// <summary>The bytes of the file at <paramref name="path"/>, or none when it can't be read.</summary>
    std::optional<std::vector<uint8_t>> fileBytes(const std::string& path)
    {
        std::ifstream file(path, std::ios::binary);

        if (!file)
        {
            return std::nullopt;
        }

        return std::vector<uint8_t>(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }

    /// <summary>Packet <paramref name="packet"/> of <paramref name="file"/>, unpacked; empty for one it can't read.</summary>
    std::vector<uint8_t> packetBytes(PacketFile& file, int32_t packet)
    {
        if (file.seekPacket(packet) != NO_ERR || file.getPacketSize() <= 0)
        {
            return {};
        }

        std::vector<uint8_t> bytes(static_cast<size_t>(file.getPacketSize()));
        return file.readPacket(packet, bytes.data()) == static_cast<int32_t>(bytes.size()) ? bytes
                                                                                           : std::vector<uint8_t>{};
    }

    /// <summary>Writes <paramref name="bytes"/> to <paramref name="path"/>; whether it was all written.</summary>
    bool writeBytes(const std::string& path, std::span<const uint8_t> bytes)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return file.good();
    }

    /// <summary>The pictures, drawn from the map's files; what went wrong otherwise.</summary>
    std::expected<MCMapPictures::MCOwnPictures, std::string> drawnPictures(const std::string& base,
                                                                           const char* objectFile,
                                                                           const char* tilesFile, bool gTiles)
    {
        constexpr size_t MAP_FILES = 5;
        const std::array<std::string, MAP_FILES> names = {
            base + DAT_EXTENSION, base + ELV_EXTENSION, base + LOGISTIC_TGA_EXTENSION, base + TGA_EXTENSION, tilesFile};
        std::array<std::vector<uint8_t>, MAP_FILES> files;

        for (size_t i = 0; i < MAP_FILES; i++)
        {
            std::optional<std::vector<uint8_t>> bytes = fileBytes(names[i]);

            if (!bytes.has_value())
            {
                return std::unexpected(std::format("{} can't be read", names[i]));
            }

            files[i] = std::move(*bytes);
        }

        const auto& [dat, elv, briefingTga, tacticalTga, tilesCsv] = files;
        const MCMapPictures::MCTileTable tiles = MCMapPictures::MCTileTable::Read(
            std::string_view(reinterpret_cast<const char*>(tilesCsv.data()), tilesCsv.size()));

        if (tiles.Empty())
        {
            return std::unexpected(std::format("{} lists no tiles", tilesFile));
        }

        const std::string objName = base + OBJ_EXTENSION;
        PacketFile objects;

        if (objects.open(objName.c_str()) != NO_ERR)
        {
            return std::unexpected(std::format("{} can't be read", objName));
        }

        std::vector<std::vector<uint8_t>> blocks;

        for (int32_t block = 0; block < objects.getNumPackets(); block++)
        {
            blocks.push_back(packetBytes(objects, block));
        }

        objects.close();
        PacketFile types;

        if (types.open(objectFile) != NO_ERR)
        {
            return std::unexpected(std::format("{} can't be read", objectFile));
        }

        std::unordered_map<int32_t, std::optional<MCMapPictures::MCObjectPlacing>> placings;
        MCMapPictures::MCMapFiles map;
        map.Dat = dat;
        map.Elv = elv;
        map.ObjectBlocks.assign(blocks.begin(), blocks.end());
        map.Palette = gTiles ? GTILES_PALETTE : TILES_PALETTE;
        map.MetersPerVertex = METERS_PER_VERTEX;
        map.ObjectType = [&](int32_t typeNum) -> std::optional<MCMapPictures::MCObjectPlacing>
        {
            if (const auto found = placings.find(typeNum); found != placings.end())
            {
                return found->second;
            }

            const std::vector<uint8_t> packet =
                typeNum >= 0 && typeNum < types.getNumPackets() ? packetBytes(types, typeNum) : std::vector<uint8_t>{};
            const std::optional<MCMapPictures::MCObjectPlacing> placing = MCMapPictures::ObjectPlacingOf(
                std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()));
            placings.emplace(typeNum, placing);
            return placing;
        };

        const std::expected<MCMapPictures::MCMapData, std::string> read = MCMapPictures::MapOfFiles(map);
        types.close();

        if (!read)
        {
            return std::unexpected(std::format("the map's files: {}", read.error()));
        }

        return MCMapPictures::DrawOwnPictures(*read, tiles, briefingTga, tacticalTga);
    }
}

std::string writeOwnPictures(const char* base, const char* objectFile, const char* tilesFile, bool gTiles)
{
    const std::string path = base;
    const std::string briefingName = MCMapPictures::OwnPictureFile(path + LOGISTIC_TGA_EXTENSION);
    const std::string minimapName = MCMapPictures::OwnPictureFile(path + TGA_EXTENSION);
    const std::expected<MCMapPictures::MCOwnPictures, std::string> pictures =
        drawnPictures(path, objectFile, tilesFile, gTiles);
    std::string problem;

    if (!pictures)
    {
        problem = pictures.error();
    }
    else if (!writeBytes(briefingName, pictures->BriefingMap) || !writeBytes(minimapName, pictures->Minimap))
    {
        problem = std::format("{} or {} can't be written", briefingName, minimapName);
    }

    if (!problem.empty())
    {
        // An earlier save's pictures would show a map that has changed since: the 1998 pictures show instead.
        DeleteFileA(briefingName.c_str());
        DeleteFileA(minimapName.c_str());
    }

    return problem;
}
