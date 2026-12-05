// Port-only (terrain/MCMapPictures.h's MapOfFiles): a map as the game loads it, read from the files the map editor saves,
// so the editor can draw its own pictures at a save. Built without the precompiled header, as the map editor builds it.

#include "terrain/MCMapPictures.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace MCMapPictures
{
    namespace
    {
        /// <summary>A terrain block's vertices a side (the .elv's blocks, the .obj's records' vertex numbers).</summary>
        constexpr int32_t VerticesBlockSide = 20;
        /// <summary>A tile's movement cells, and a cell's passable bit in the .dat's cells word (ai/MCScenarioMap.h's
        /// MCMapTile::GetCellPassable: bit 14 + 2 * cell).</summary>
        constexpr int32_t TileCells = CellsPerTile * CellsPerTile;
        constexpr uint32_t PassableBit = 14;
        constexpr uint32_t CellBits = 2;
        /// <summary>The .dat: its height, width and base elevation (int32s), then a tile's cells and overlay words.</summary>
        constexpr size_t DatHeaderBytes = 3 * sizeof(int32_t);
        constexpr size_t DatTileBytes = 2 * sizeof(uint32_t);
        /// <summary>The .obj's record (object/MCObjectBlockManager.h's MCObjData): type, pixel offsets, vertex, block
        /// (int16s), then its damage byte (low nibble: placed destroyed; high: a building's tile).</summary>
        constexpr size_t ObjRecordBytes = 11;
        /// <summary>The building tile at which a building keeps its record's offsets (MCBuilding::SetTerrainPosition).</summary>
        constexpr uint8_t RecordOffsetsTile = 10;
        /// <summary>The types the game never places from a map (MCObjectBlockManager::SetupObjectQueue).</summary>
        constexpr std::array<int16_t, 7> NeverPlaced = {0x3c, 0xfb, 0x209, 0x20a, 0x262, 0x263, 0x264};
        /// <summary>What starts a comment in a FIT text.</summary>
        constexpr std::string_view FitComment = "//";
        /// <summary>The game's angles as MCX.EXE stores them (object/MCMoverMath.h, object/MCVertexPlacement.cpp).</summary>
        constexpr double SixtyDegrees = 0x1.0c152382d45b2p+0;
        constexpr double DegreesToRadians = 0x1.1df46a2526c7ap-6;
        constexpr double RadiansToDegrees = 0x1.ca5dc1a6402aap+5;
        constexpr double RightAngle = 90.0;
        constexpr double SixtyDegreesInDegrees = 60.0;

        /// <summary>The game's object classes (object/MCBaseObject.h's MCObjectClass) placed from a map.</summary>
        namespace MCClass
        {
            constexpr uint32_t Elemental = 4;
            constexpr uint32_t Building = 0x10;
            constexpr uint32_t Tree = 0x15;
            constexpr uint32_t TerrainObject = 0x16;
            constexpr uint32_t MiscTerrainObject = 0x18;
            constexpr uint32_t Jet = 0x19;
            constexpr uint32_t TreeBuilding = 0x1b;
            constexpr uint32_t CameraDrone = 0x1c;
            constexpr uint32_t TrainCar = 0x1d;
            constexpr uint32_t Turret = 0x1e;
            constexpr uint32_t Gate = 0x1f;
            constexpr uint32_t Light = 0x20;
            constexpr uint32_t BattleMech = 2;
            constexpr uint32_t GroundVehicle = 3;
        }

        /// <summary>
        /// The class of the objects a type's [ObjectClass] ObjectTypeNum makes (object/MCObjectTypeManager.cpp's
        /// NewType and each type's object); none for a number that makes none the map holds.
        /// </summary>
        std::optional<uint32_t> GameClass(int32_t typeNum)
        {
            constexpr std::array<std::pair<int32_t, uint32_t>, 14> Classes = {{{0, MCClass::Tree},
                                                                               {1, MCClass::Building},
                                                                               {2, MCClass::BattleMech},
                                                                               {3, MCClass::GroundVehicle},
                                                                               {0xb, MCClass::TerrainObject},
                                                                               {0xe, MCClass::Elemental},
                                                                               {0xf, MCClass::MiscTerrainObject},
                                                                               {0x10, MCClass::Jet},
                                                                               {0x12, MCClass::TreeBuilding},
                                                                               {0x13, MCClass::CameraDrone},
                                                                               {0x14, MCClass::TrainCar},
                                                                               {0x15, MCClass::Turret},
                                                                               {0x16, MCClass::Gate},
                                                                               {0x17, MCClass::Light}}};
            const auto found = std::ranges::find(Classes, typeNum, &std::pair<int32_t, uint32_t>::first);
            return found != Classes.end() ? std::optional(found->second) : std::nullopt;
        }

        /// <summary>The block whose offsets a class's type reads (its data block); empty for one that reads none.</summary>
        std::string_view DataBlockOf(uint32_t objectClass)
        {
            switch (objectClass)
            {
                case MCClass::Building:
                    return "BuildingData";
                case MCClass::TerrainObject:
                    return "TerrainObjectData";
                case MCClass::Gate:
                    return "GateData";
                default:
                    return {};
            }
        }

        std::string_view Trimmed(std::string_view text)
        {
            const size_t first = text.find_first_not_of(" \t\r\n");
            const size_t last = text.find_last_not_of(" \t\r\n");
            return first == std::string_view::npos ? std::string_view{} : text.substr(first, last - first + 1);
        }

        bool SameWord(std::string_view a, std::string_view b)
        {
            return std::ranges::equal(a, b, [](unsigned char x, unsigned char y)
                                      { return std::tolower(x) == std::tolower(y); });
        }

        /// <summary>A FIT text's integers by block and key, as the game's reader finds them (first of each).</summary>
        class MCFitIntegers
        {
        public:
            explicit MCFitIntegers(std::string_view text)
            {
                std::string_view block;
                size_t at = 0;

                while (at < text.size())
                {
                    const size_t end = std::min(text.find('\n', at), text.size());
                    // A line's comment ("//", a whole line or after its value) is no part of it.
                    const std::string_view whole = text.substr(at, end - at);
                    const std::string_view line = Trimmed(whole.substr(0, whole.find(FitComment)));
                    at = end + 1;

                    if (line.starts_with('[') && line.ends_with(']'))
                    {
                        block = line.substr(1, line.size() - 2);
                        continue;
                    }

                    // "<type> <key> = <value>"
                    const size_t equals = line.find('=');
                    const size_t space = line.find_first_of(" \t");

                    if (equals == std::string_view::npos || space == std::string_view::npos || space > equals)
                    {
                        continue;
                    }

                    const std::string_view key = Trimmed(line.substr(space, equals - space));
                    const std::string_view value = Trimmed(line.substr(equals + 1));
                    int32_t number = 0;
                    const auto [end2, error] = std::from_chars(value.data(), value.data() + value.size(), number);

                    if (error == std::errc{})
                    {
                        _Values.push_back({std::string(block), std::string(key), number});
                    }
                }
            }

            [[nodiscard]] std::optional<int32_t> Find(std::string_view block, std::string_view key) const
            {
                const auto found =
                    std::ranges::find_if(_Values, [&](const MCValue& value)
                                         { return SameWord(value.Block, block) && SameWord(value.Key, key); });
                return found != _Values.end() ? std::optional(found->Number) : std::nullopt;
            }

        private:
            struct MCValue
            {
                std::string Block;
                std::string Key;
                int32_t Number = 0;
            };

            std::vector<MCValue> _Values;
        };

        uint32_t Little32(std::span<const uint8_t> bytes, size_t at)
        {
            uint32_t value = 0;
            std::memcpy(&value, bytes.data() + at, sizeof(value));
            return value;
        }

        int16_t Little16(std::span<const uint8_t> bytes, size_t at)
        {
            int16_t value = 0;
            std::memcpy(&value, bytes.data() + at, sizeof(value));
            return value;
        }

        /// <summary>A map's geometry, as MCTerrain::SetGeometry works it out.</summary>
        struct MCGeometry
        {
            int32_t BlocksMapSide = 0;
            float MetersPerVertex = 0.0f;
            float MetersBlockSide = 0.0f;
            float HalfMap = 0.0f;
        };

        /// <summary>
        /// Where an object set on <paramref name="vertex"/> of <paramref name="block"/> stands, x and y in metres:
        /// object/MCVertexPlacement.cpp's PlaceOnVertex (and MCTurret::Update's copy of it), its float and double steps
        /// kept.
        /// </summary>
        std::pair<float, float> PlacedOn(const MCGeometry& map, int32_t block, int32_t vertex, int32_t pixelOffsetX,
                                         int32_t pixelOffsetY)
        {
            const int32_t blocks = map.BlocksMapSide;
            float blockX = static_cast<float>(block % blocks - blocks / 2) * map.MetersBlockSide;
            float blockY = static_cast<float>(blocks / 2 - block / blocks) * map.MetersBlockSide;

            if ((blocks & 1) != 0)
            {
                blockX = blockX - map.MetersBlockSide * 0.5f;
                blockY = map.MetersBlockSide * 0.5f + blockY;
            }

            const float vertexX = static_cast<float>(vertex % VerticesBlockSide) * map.MetersPerVertex;
            const auto offsetY = static_cast<double>(pixelOffsetY);
            const auto offsetX = static_cast<double>(pixelOffsetX);
            const double offsetAngle = offsetY == 0.0 ? RightAngle : std::atan(offsetX / offsetY) * RadiansToDegrees;
            float y = blockY - static_cast<float>(vertex / VerticesBlockSide) * map.MetersPerVertex;
            const auto offsetDistance = static_cast<float>(std::sqrt(offsetY * offsetY + offsetX * offsetX));
            const double axisAngle = (SixtyDegreesInDegrees - offsetAngle) * DegreesToRadians;
            const auto alongAxis = static_cast<float>(std::sin(axisAngle) * offsetDistance / std::sin(SixtyDegrees));
            float x = vertexX + blockX;
            x = static_cast<float>(std::cos(SixtyDegrees) * alongAxis + std::cos(axisAngle) * offsetDistance + x);
            y = y - alongAxis;
            return {x, y};
        }

        /// <summary>
        /// The offsets an object of <paramref name="type"/> stands at, from its record's (<paramref name="recordX"/>,
        /// <paramref name="recordY"/>, <paramref name="tile"/>), as its class's SetTerrainPosition and first Update
        /// take them.
        /// </summary>
        std::pair<int32_t, int32_t> OffsetsOf(const MCObjectPlacing& type, int32_t recordX, int32_t recordY,
                                              uint8_t tile)
        {
            switch (type.Class)
            {
                case MCClass::Building:
                {
                    // The base offsets replace the record's (but on tile 10), the collision offsets both.
                    const bool base = tile != RecordOffsetsTile;
                    const int32_t x = base && type.BaseX != 0 ? type.BaseX : recordX;
                    const int32_t y = base && type.BaseY != 0 ? type.BaseY : recordY;
                    return {type.CollisionX != 0 ? type.CollisionX : x, type.CollisionY != 0 ? type.CollisionY : y};
                }
                case MCClass::TerrainObject:
                {
                    const int32_t x = type.BaseX != 0 ? type.BaseX : recordX;
                    const int32_t y = type.BaseY != 0 ? type.BaseY : recordY;
                    return {type.CollisionX != 0 ? type.CollisionX : x, type.CollisionY != 0 ? type.CollisionY : y};
                }
                case MCClass::Gate:
                    return type.BaseX != 0 || type.BaseY != 0 ? std::pair{type.BaseX, type.BaseY}
                                                              : std::pair{recordX, recordY};
                default:
                    return {recordX, recordY};
            }
        }

        /// <summary>An object of the .obj, placed: its class and point, and for a standing gate its vertex's tile.</summary>
        struct MCPlaced
        {
            MCMapObject Object;
            bool StandingGate = false;
            int32_t Row = 0;
            int32_t Column = 0;
        };
    }

    std::optional<MCObjectPlacing> ObjectPlacingOf(std::string_view typeFit)
    {
        const MCFitIntegers fit(typeFit);
        const std::optional<int32_t> typeNum = fit.Find("ObjectClass", "ObjectTypeNum");
        const std::optional<uint32_t> objectClass = typeNum ? GameClass(*typeNum) : std::nullopt;

        if (!objectClass)
        {
            return std::nullopt;
        }

        MCObjectPlacing placing;
        placing.Class = *objectClass;

        if (const std::string_view block = DataBlockOf(placing.Class); !block.empty())
        {
            placing.BaseX = fit.Find(block, "BasePixelOffsetX").value_or(0);
            placing.BaseY = fit.Find(block, "BasePixelOffsetY").value_or(0);

            if (placing.Class != MCClass::Gate)
            {
                placing.CollisionX = fit.Find(block, "CollisionOffsetX").value_or(0);
                placing.CollisionY = fit.Find(block, "CollisionOffsetY").value_or(0);
            }
        }

        return placing;
    }

    std::expected<MCMapData, std::string> MapOfFiles(const MCMapFiles& files)
    {
        if (files.Dat.size() < DatHeaderBytes)
        {
            return std::unexpected(std::format("a .dat of {} bytes", files.Dat.size()));
        }

        const auto height = static_cast<int32_t>(Little32(files.Dat, 0));
        const auto width = static_cast<int32_t>(Little32(files.Dat, sizeof(int32_t)));
        const auto base = static_cast<int32_t>(Little32(files.Dat, 2 * sizeof(int32_t)));

        if (width != height || width <= 0 || width % VerticesBlockSide != 0 ||
            files.Dat.size() < DatHeaderBytes + static_cast<size_t>(width) * static_cast<size_t>(height) * DatTileBytes)
        {
            return std::unexpected(
                std::format("a .dat of {} bytes for a map of {} x {} tiles", files.Dat.size(), width, height));
        }

        MCMapData map;
        map.Tiles = width;
        map.Palette = files.Palette;
        // The off-map ground, raised on the first turn (MCMapBlockManager::RaisedOffMapElevation).
        const auto offMap = static_cast<uint8_t>(static_cast<uint8_t>(base) + 1);

        if (std::expected<void, std::string> read = ReadElvHeights(files.Elv, offMap, map); !read)
        {
            return std::unexpected(read.error());
        }

        if (std::expected<void, std::string> read = ReadElv(files.Elv, map); !read)
        {
            return std::unexpected(read.error());
        }

        const int32_t cells = map.Tiles * CellsPerTile;
        map.Passable.resize(static_cast<size_t>(cells) * static_cast<size_t>(cells));

        for (int32_t r = 0; r < map.Tiles; ++r)
        {
            for (int32_t c = 0; c < map.Tiles; ++c)
            {
                const uint32_t word =
                    Little32(files.Dat, DatHeaderBytes + (static_cast<size_t>(r) * map.Tiles + c) * DatTileBytes);

                for (int32_t cell = 0; cell < TileCells; ++cell)
                {
                    const int32_t cellR = r * CellsPerTile + cell / CellsPerTile;
                    const int32_t cellC = c * CellsPerTile + cell % CellsPerTile;
                    map.Passable[static_cast<size_t>(cellR) * cells + cellC] =
                        static_cast<uint8_t>((word >> (PassableBit + CellBits * static_cast<uint32_t>(cell))) & 1u);
                }
            }
        }

        // The objects, in the game's lists' order: the default list's turrets and gates first, then each block's TBlk
        // (its trees) and RBlk (the rest).
        MCGeometry geometry;
        geometry.BlocksMapSide = map.Tiles / VerticesBlockSide;
        geometry.MetersPerVertex = files.MetersPerVertex;
        geometry.MetersBlockSide = static_cast<float>(VerticesBlockSide) * files.MetersPerVertex;
        geometry.HalfMap = static_cast<float>(geometry.BlocksMapSide) * geometry.MetersBlockSide * 0.5f;
        const int32_t blocks = geometry.BlocksMapSide * geometry.BlocksMapSide;
        constexpr int32_t BlockVertices = VerticesBlockSide * VerticesBlockSide;
        std::vector<MCPlaced> first;
        std::vector<std::vector<MCPlaced>> trees(files.ObjectBlocks.size());
        std::vector<std::vector<MCPlaced>> rest(files.ObjectBlocks.size());

        for (size_t b = 0; b < files.ObjectBlocks.size(); ++b)
        {
            const std::span<const uint8_t> packet = files.ObjectBlocks[b];

            for (size_t at = 0; at + ObjRecordBytes <= packet.size(); at += ObjRecordBytes)
            {
                const int16_t typeNum = Little16(packet, at);

                if (std::ranges::contains(NeverPlaced, typeNum))
                {
                    continue;
                }

                const auto vertex = static_cast<uint16_t>(Little16(packet, at + 3 * sizeof(int16_t)));
                const auto block = static_cast<uint16_t>(Little16(packet, at + 4 * sizeof(int16_t)));
                const uint8_t damage = packet[at + 5 * sizeof(int16_t)];

                if (block >= blocks || vertex >= BlockVertices)
                {
                    return std::unexpected(std::format("object block {}: an object at block {}, vertex {}, off the map",
                                                       b, block, vertex));
                }

                const std::optional<MCObjectPlacing> type = files.ObjectType ? files.ObjectType(typeNum) : std::nullopt;

                if (!type)
                {
                    return std::unexpected(std::format("object block {}: object type {} doesn't exist", b, typeNum));
                }

                const auto [offsetX, offsetY] =
                    OffsetsOf(*type, Little16(packet, at + sizeof(int16_t)), Little16(packet, at + 2 * sizeof(int16_t)),
                              static_cast<uint8_t>(damage >> 4));
                const auto [x, y] = PlacedOn(geometry, block, vertex, offsetX, offsetY);
                MCPlaced placed;
                placed.Object = {type->Class,
                                 (static_cast<double>(x) + static_cast<double>(geometry.HalfMap)) /
                                     static_cast<double>(geometry.MetersPerVertex),
                                 (static_cast<double>(geometry.HalfMap) - static_cast<double>(y)) /
                                     static_cast<double>(geometry.MetersPerVertex)};
                // A gate left standing opens its tile on its first update (MCGate::OpenGate); a destroyed one doesn't.
                placed.StandingGate = type->Class == MCClass::Gate && (damage & 0xf) == 0;
                placed.Row = vertex / VerticesBlockSide + (block / geometry.BlocksMapSide) * VerticesBlockSide;
                placed.Column = (block % geometry.BlocksMapSide) * VerticesBlockSide + vertex % VerticesBlockSide;

                if (type->Class == MCClass::Turret || type->Class == MCClass::Gate)
                {
                    first.push_back(placed);
                }
                else
                {
                    (type->Class == MCClass::Tree ? trees : rest)[b].push_back(placed);
                }
            }
        }

        const auto take = [&](const std::vector<MCPlaced>& placed)
        {
            for (const MCPlaced& object : placed)
            {
                map.Objects.push_back(object.Object);

                if (object.StandingGate && object.Row < map.Tiles && object.Column < map.Tiles)
                {
                    for (int32_t cell = 0; cell < TileCells; ++cell)
                    {
                        map.Passable[static_cast<size_t>(object.Row * CellsPerTile + cell / CellsPerTile) * cells +
                                     object.Column * CellsPerTile + cell % CellsPerTile] = 1;
                    }
                }
            }
        };

        take(first);

        for (size_t b = 0; b < files.ObjectBlocks.size(); ++b)
        {
            take(trees[b]);
            take(rest[b]);
        }

        return map;
    }
}
