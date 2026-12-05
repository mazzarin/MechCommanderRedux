#include "stdafx.h"
#include "MCScratchFolder.h"
#include "MCTest.h"
#include "MCTestArchive.h"
#include "MCTestShapes.h"
#include "TestGame.h"
#include "ai/MCMoveGeometry.h"
#include "ai/MCMoveSystem.h"
#include "ai/MCScenarioMap.h"
#include "color/MCPalette.h"
#include "lib/MCFile.h"
#include "lib/MCPacketFile.h"
#include "lib/MCZstd.h"
#include "main/MCGamePaths.h"
#include "object/MCBaseObject.h"
#include "object/MCGameObject.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCObjectType.h"
#include "platform/MCFileSystem.h"
#include "platform/MCSdlHandle.h"
#include "sprite/MCBc7.h"
#include "sprite/MCHdArt.h"
#include "terrain/MCMapBlockManager.h"
#include "terrain/MCMapPictureRaster.h"
#include "terrain/MCMapPictures.h"
#include "terrain/MCTerrain.h"
#include "platform/MCUiDraws.h"
#include "ui/MCRmlArt.h"
#include "ui/MCRmlSystem.h"
#include "zstd.h"

#include <set>

// Port-only (Redux HD, SPEC-editor.md's new-style briefing map and minimap): the map pictures' drawing
// (terrain/MCMapPictures.h), the files it writes read back by the game, the game's use of a map's own pictures
// (MCHdArt::NoteMapPicture), and mc_tests' --draw-map-pictures, which draws a loaded map's.

/// <summary>Ends the test with what is wrong when <paramref name="value"/> (a std::expected) holds none.</summary>
#define REQUIRE_VALUE(value)       \
    do                             \
    {                              \
        if (!(value).has_value())  \
        {                          \
            FAIL((value).error()); \
        }                          \
    } while (false)

namespace
{
    using MCMapPictureRaster::MCLayer;
    using MCMapPictureRaster::MCPoint;

    constexpr uint64_t FnvOffset = 0xcbf29ce484222325ull;
    constexpr uint64_t FnvPrime = 0x100000001b3ull;
    constexpr int32_t RgbBytes = 3;
    constexpr int32_t RgbaBytes = 4;
    constexpr uint8_t Opaque = 0xff;
    constexpr double ByteMost = 255.0;

    /// <summary>FNV-1a over a mask's pixels, each 0 or 1 (as the raster test's Pillow script hashes them).</summary>
    uint64_t MaskHash(const MCMapPictureRaster::MCMask& mask)
    {
        uint64_t hash = FnvOffset;

        for (const uint8_t value : mask.Values)
        {
            hash = (hash ^ (value != 0 ? 1u : 0u)) * FnvPrime;
        }

        return hash;
    }

    size_t SetPixels(const MCMapPictureRaster::MCMask& mask)
    {
        return static_cast<size_t>(std::ranges::count_if(mask.Values, [](uint8_t value) { return value != 0; }));
    }

    /// <summary>A picture of one colour (RGB), <paramref name="width"/> x <paramref name="height"/>.</summary>
    MCMapPictures::MCRgbPicture Plain(int32_t width, int32_t height, std::array<uint8_t, RgbBytes> colour)
    {
        MCMapPictures::MCRgbPicture picture{width, height, {}};
        picture.Rgb.reserve(static_cast<size_t>(width) * height * RgbBytes);

        for (int32_t i = 0; i < width * height; ++i)
        {
            picture.Rgb.insert(picture.Rgb.end(), colour.begin(), colour.end());
        }

        return picture;
    }

    /// <summary>A 1998 picture of <paramref name="indices"/> (its palette left black).</summary>
    MCMapPictures::MCIndexedPicture Indexed(int32_t width, int32_t height, std::vector<uint8_t> indices)
    {
        MCMapPictures::MCIndexedPicture picture;
        picture.Width = width;
        picture.Height = height;
        picture.Indices = std::move(indices);
        return picture;
    }

    /// <summary>The bytes a frame file packed by zstd unpacks to (its frame's own size), or what is wrong.</summary>
    std::expected<std::vector<uint8_t>, std::string> Unpacked(std::span<const uint8_t> packed)
    {
        const unsigned long long size = ZSTD_getFrameContentSize(packed.data(), packed.size());

        if (size == ZSTD_CONTENTSIZE_UNKNOWN || size == ZSTD_CONTENTSIZE_ERROR)
        {
            return std::unexpected("not one zstd frame with its size");
        }

        return MCZstd::Unpack(packed, static_cast<size_t>(size));
    }

    /// <summary>A frame's colours (BC7: its own, else the cache's) as RGBA.</summary>
    std::vector<uint8_t> ColoursOf(const MCHdArt::Frame& frame)
    {
        return MCBc7::Decode(MCHdArt::ColorsOf(frame), frame.Width, frame.Height);
    }

    /// <summary>The mean of each channel (red, green, blue) of RGBA pixels.</summary>
    std::array<double, RgbBytes> MeanColour(std::span<const uint8_t> rgba)
    {
        std::array<double, RgbBytes> sum{};
        const size_t pixels = rgba.size() / RgbaBytes;

        for (size_t i = 0; i < pixels; ++i)
        {
            for (int32_t channel = 0; channel < RgbBytes; ++channel)
            {
                sum[channel] += rgba[i * RgbaBytes + channel];
            }
        }

        for (double& channel : sum)
        {
            channel /= static_cast<double>(std::max<size_t>(pixels, 1));
        }

        return sum;
    }

    /// <summary>Saves an RGB picture as a PNG.</summary>
    std::expected<void, std::string> SaveRgbPng(const std::filesystem::path& path,
                                                const MCMapPictures::MCRgbPicture& picture)
    {
        std::vector<uint8_t> rgb = picture.Rgb;
        const MCSdlHandle<SDL_Surface> surface(SDL_CreateSurfaceFrom(
            picture.Width, picture.Height, SDL_PIXELFORMAT_RGB24, rgb.data(), picture.Width * RgbBytes));

        if (surface == nullptr || !SDL_SavePNG(surface.get(), MCFileSystem::ToUtf8(path).c_str()))
        {
            return std::unexpected(std::format("{} can't be saved: {}", MCFileSystem::ToUtf8(path), SDL_GetError()));
        }

        return {};
    }

    /// <summary>A file of the game's (loose or in an archive, as the game reads it), or what is wrong.</summary>
    std::expected<std::vector<uint8_t>, std::string> GameBytes(const std::string& path)
    {
        MCFile file;

        if (file.Open(path) != 0)
        {
            return std::unexpected(std::format("{} isn't in the game's files", path));
        }

        std::vector<uint8_t> bytes(file.FileSize());
        const int32_t read = file.Read(bytes);
        file.Close();

        if (read < 0 || static_cast<size_t>(read) != bytes.size())
        {
            return std::unexpected(std::format("{} can't be read", path));
        }

        return bytes;
    }

    /// <summary>The map in play as the drawing takes it (MCMapPictures::MCMapData): read once its first frame has run
    /// (the off-map ground is raised on the first turn).</summary>
    std::expected<MCMapPictures::MCMapData, std::string> MapInPlay()
    {
        const MCScenarioMap& game = GameMap();

        if (game.Width != game.Height || game.Width <= 0)
        {
            return std::unexpected(std::format("the map isn't square ({} x {} tiles)", game.Width, game.Height));
        }

        MCMapPictures::MCMapData map;
        map.Tiles = game.Width;
        const int32_t corners = map.Tiles + 1;
        map.Heights.resize(static_cast<size_t>(corners) * corners);
        const MCMapBlockManager& blocks = *Terrain()->MapBlocks;

        for (int32_t r = 0; r < corners; ++r)
        {
            for (int32_t c = 0; c < corners; ++c)
            {
                map.Heights[static_cast<size_t>(r) * corners + c] = MCMapBlockManager::OnMap(r, c)
                                                                        ? blocks.MapVertexAt(r, c).Elevation
                                                                        : MCMapBlockManager::RaisedOffMapElevation();
            }
        }

        const std::expected<std::vector<uint8_t>, std::string> elv =
            GameBytes(GamePath(TerrainPath, Terrain()->Name, ".elv"));

        if (!elv)
        {
            return std::unexpected(elv.error());
        }

        if (const std::expected<void, std::string> read = MCMapPictures::ReadElv(*elv, map); !read)
        {
            return std::unexpected(read.error());
        }

        // The objects as --hd-map-objects writes them: their class and point in tiles.
        const double half = MetersMapSideDivTwo();
        const double perTile = MCTerrain::MetersPerVertex;

        for (const std::shared_ptr<MCObjectList>& list : ObjectList()->Lists())
        {
            for (const std::shared_ptr<MCBaseObject>& object : *list)
            {
                if (const std::shared_ptr<MCGameObject> placed = std::dynamic_pointer_cast<MCGameObject>(object);
                    placed != nullptr)
                {
                    const MCVector3D at = placed->GetPosition();
                    map.Objects.push_back(
                        {static_cast<uint32_t>(placed->ObjectClass), (at.X + half) / perTile, (half - at.Y) / perTile});
                }
            }
        }

        const int32_t cells = map.Tiles * MapCellDim;
        map.Passable.resize(static_cast<size_t>(cells) * cells);

        for (int32_t r = 0; r < map.Tiles; ++r)
        {
            for (int32_t c = 0; c < map.Tiles; ++c)
            {
                const MCMapTile& tile = game.Map[static_cast<size_t>(r) * game.Width + c];

                for (int32_t cellR = 0; cellR < MapCellDim; ++cellR)
                {
                    for (int32_t cellC = 0; cellC < MapCellDim; ++cellC)
                    {
                        map.Passable[static_cast<size_t>(r * MapCellDim + cellR) * cells + c * MapCellDim + cellC] =
                            tile.GetCellPassable(cellR, cellC) != 0 ? 1 : 0;
                    }
                }
            }
        }

        map.Palette = GamePalette().Name;
        std::ranges::transform(map.Palette, map.Palette.begin(),
                               [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
        return map;
    }

    /// <summary>The map editor's tile table (teditor/Tiles.csv in the game's folder), or what is wrong.</summary>
    std::expected<MCMapPictures::MCTileTable, std::string> GameTileTable()
    {
        const std::filesystem::path path = MCFileSystem::GameRoot() / "teditor" / "Tiles.csv";
        std::ifstream file(path, std::ios::binary);

        if (!file)
        {
            return std::unexpected(std::format("{} can't be read", MCFileSystem::ToUtf8(path)));
        }

        const std::string csv((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        MCMapPictures::MCTileTable table = MCMapPictures::MCTileTable::Read(csv);

        if (table.Empty())
        {
            return std::unexpected(std::format("{} lists no tiles", MCFileSystem::ToUtf8(path)));
        }

        return table;
    }

    /// <summary>One of the map in play's 1998 pictures (its <paramref name="extension"/>), or what is wrong.</summary>
    std::expected<MCMapPictures::MCIndexedPicture, std::string> MapTga(std::string_view extension)
    {
        const std::string path = GamePath(TerrainPath, Terrain()->Name, extension);
        const std::expected<std::vector<uint8_t>, std::string> bytes = GameBytes(path);

        if (!bytes)
        {
            return std::unexpected(bytes.error());
        }

        std::expected<MCMapPictures::MCIndexedPicture, std::string> picture = MCMapPictures::ReadTga(*bytes);
        return picture ? std::move(picture) : std::unexpected(std::format("{}: {}", path, picture.error()));
    }

    /// <summary>The map in play's briefing map and minimap, drawn, with what the drawing left out.</summary>
    struct MCDrawnMap
    {
        std::string Stem;
        MCMapPictures::MCIndexedPicture Briefing;
        MCMapPictures::MCIndexedPicture Tactical;
        MCMapPictures::MCDrawn BriefingMap;
        MCMapPictures::MCDrawn Minimap;
        std::chrono::milliseconds BriefingTime{};
        std::chrono::milliseconds MinimapTime{};
    };

    /// <summary>The map in play's pictures drawn (as the map editor draws them at a save), or what is wrong.</summary>
    std::expected<MCDrawnMap, std::string> DrawMapInPlay()
    {
        const std::expected<MCMapPictures::MCMapData, std::string> map = MapInPlay();
        const std::expected<MCMapPictures::MCTileTable, std::string> tiles = GameTileTable();
        std::expected<MCMapPictures::MCIndexedPicture, std::string> briefing = MapTga(".log.tga");
        std::expected<MCMapPictures::MCIndexedPicture, std::string> tactical = MapTga(".tga");

        const std::array<const std::string*, 4> problems = {
            map ? nullptr : &map.error(), tiles ? nullptr : &tiles.error(), briefing ? nullptr : &briefing.error(),
            tactical ? nullptr : &tactical.error()};

        for (const std::string* problem : problems)
        {
            if (problem != nullptr)
            {
                return std::unexpected(*problem);
            }
        }

        MCDrawnMap drawn;
        drawn.Stem = Terrain()->Name;
        std::ranges::transform(drawn.Stem, drawn.Stem.begin(),
                               [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
        drawn.Briefing = std::move(*briefing);
        drawn.Tactical = std::move(*tactical);
        const MCMapPictures::MCRgbPicture tacticalColours = MCMapPictures::ColoursOf(drawn.Tactical);
        auto started = std::chrono::steady_clock::now();
        std::expected<MCMapPictures::MCDrawn, std::string> briefingMap =
            MCMapPictures::DrawBriefingMap(*map, *tiles, MCMapPictures::ColoursOf(drawn.Briefing), tacticalColours);
        drawn.BriefingTime =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
        started = std::chrono::steady_clock::now();
        std::expected<MCMapPictures::MCDrawn, std::string> minimap =
            MCMapPictures::DrawMinimap(*map, *tiles, tacticalColours);
        drawn.MinimapTime =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);

        if (!briefingMap)
        {
            return std::unexpected(std::format("{}'s briefing map: {}", drawn.Stem, briefingMap.error()));
        }

        if (!minimap)
        {
            return std::unexpected(std::format("{}'s minimap: {}", drawn.Stem, minimap.error()));
        }

        drawn.BriefingMap = std::move(*briefingMap);
        drawn.Minimap = std::move(*minimap);
        return drawn;
    }

    /// <summary>The mission number --mission gives (default 1).</summary>
    int32_t MissionOption()
    {
        int32_t mission = 1;

        if (const std::optional<std::string_view> given = MCTest::Option("mission"); given.has_value())
        {
            std::from_chars(given->data(), given->data() + given->size(), mission);
        }

        return mission;
    }

    /// <summary>The blocks a side of a picture's signature (tools/briefing-maps/compare_cpp.py's BLOCKS).</summary>
    constexpr int32_t SignatureBlocks = 8;

    /// <summary>
    /// A picture's signature as compare_cpp.py --signatures takes it: each of SignatureBlocks x SignatureBlocks blocks'
    /// mean red, green and blue (row by row; a block's edges at i * size / SignatureBlocks).
    /// </summary>
    std::vector<double> BlockMeans(const MCMapPictures::MCRgbPicture& picture)
    {
        std::vector<double> means;
        means.reserve(static_cast<size_t>(SignatureBlocks) * SignatureBlocks * RgbBytes);

        for (int32_t r = 0; r < SignatureBlocks; ++r)
        {
            const int32_t top = picture.Height * r / SignatureBlocks;
            const int32_t bottom = picture.Height * (r + 1) / SignatureBlocks;

            for (int32_t c = 0; c < SignatureBlocks; ++c)
            {
                const int32_t left = picture.Width * c / SignatureBlocks;
                const int32_t right = picture.Width * (c + 1) / SignatureBlocks;
                std::array<double, RgbBytes> sum{};

                for (int32_t y = top; y < bottom; ++y)
                {
                    for (int32_t x = left; x < right; ++x)
                    {
                        const size_t at = (static_cast<size_t>(y) * picture.Width + x) * RgbBytes;

                        for (int32_t channel = 0; channel < RgbBytes; ++channel)
                        {
                            sum[channel] += picture.Rgb[at + channel];
                        }
                    }
                }

                const double pixels = std::max(1, (bottom - top) * (right - left));

                for (const double channel : sum)
                {
                    means.push_back(channel / pixels);
                }
            }
        }

        return means;
    }

    /// <summary>The bytes a hex string spells (two digits a byte), or none for another string.</summary>
    std::optional<std::vector<uint8_t>> HexBytes(std::string_view hex)
    {
        constexpr int32_t HexBase = 16;
        constexpr size_t DigitsAByte = 2;

        if (hex.size() % DigitsAByte != 0)
        {
            return std::nullopt;
        }

        std::vector<uint8_t> bytes(hex.size() / DigitsAByte);

        for (size_t i = 0; i < bytes.size(); ++i)
        {
            const char* first = hex.data() + i * DigitsAByte;
            const std::from_chars_result read = std::from_chars(first, first + DigitsAByte, bytes[i], HexBase);

            if (read.ec != std::errc{} || read.ptr != first + DigitsAByte)
            {
                return std::nullopt;
            }
        }

        return bytes;
    }

    /// <summary>A tests' frame: the game's 15 a second.</summary>
    constexpr float FrameSeconds = 1.0f / 15.0f;
}

/// <summary>
/// The drawing's rasterizing follows Pillow's (the briefing-map tools draw with it): a polygon, a wide line with square
/// and with curved joints (narrow, and past 8 pixels, whose joints' gaps get thin lines), an ellipse and a thin line,
/// each set exactly where Pillow 13 sets it (as built for this Mac, whose fused sums the drawing repeats on every
/// platform), and their layer shrunk 4 times as Pillow's BOX filter shrinks it. Pillow's figures: the workspace's
/// tools/scratch-archive/map-pictures-4dec/pillow_shapes.py.
/// </summary>
TEST_CASE("map pictures: shapes are rasterized as Pillow rasterizes them")
{
    constexpr int32_t Width = 32;
    constexpr int32_t Height = 24;
    constexpr int32_t Shrink = 4;
    const std::array<MCPoint, 3> triangle = {{{2.3, 3.7}, {27.6, 5.2}, {14.8, 21.9}}};
    const std::array<MCPoint, 3> bend = {{{1.2, 1.9}, {28.4, 13.1}, {6.7, 22.3}}};
    const std::array<MCPoint, 3> vee = {{{3.4, 18.6}, {16.2, 4.1}, {29.5, 19.8}}};
    const std::array<MCPoint, 2> diagonal = {{{0.5, 20.2}, {30.9, 2.4}}};

    struct MCShape
    {
        std::string_view Name;
        std::function<void(MCLayer&)> Draw;
        size_t Set;
        uint64_t Hash;
    };

    const std::array<MCShape, 6> shapes = {{
        {"polygon", [&](MCLayer& layer) { layer.Polygon(triangle); }, 231, 0x2f7a696d83c947d8ull},
        {"wide, curved", [&](MCLayer& layer) { layer.Line(bend, 5, true); }, 248, 0x338424460ff7be01ull},
        {"wide, square", [&](MCLayer& layer) { layer.Line(bend, 4, false); }, 182, 0x7e906316e02c8d93ull},
        {"wider, curved", [&](MCLayer& layer) { layer.Line(vee, 11, true); }, 404, 0x5780c848d497177bull},
        {"ellipse", [](MCLayer& layer) { layer.Ellipse(3.5, 4.2, 20.1, 17.9); }, 196, 0x8aea9e3daacae141ull},
        {"thin", [&](MCLayer& layer) { layer.Line(diagonal, 1, false); }, 31, 0x13674bf8387f1942ull},
    }};
    MCLayer all(Width, Height);

    for (const MCShape& shape : shapes)
    {
        MCTest::Scope scope(shape.Name);
        MCLayer layer(Width, Height);
        shape.Draw(layer);
        shape.Draw(all);
        CHECK_EQ(SetPixels(layer.Pixels()), shape.Set);
        CHECK_EQ(MaskHash(layer.Pixels()), shape.Hash);
    }

    constexpr std::array<uint8_t, (Width / Shrink) * (Height / Shrink)> PillowShrunk = {
        191, 191, 112, 223, 207, 96,  0,   48,  48,  255, 255, 255, 255, 255, 176, 0,
        48,  255, 255, 255, 255, 255, 239, 48,  207, 255, 255, 255, 255, 255, 255, 223,
        144, 255, 255, 255, 255, 223, 255, 207, 16,  128, 223, 128, 32,  16,  128, 16};
    const MCMapPictureRaster::MCPlane shrunk = all.Shrunk(Shrink);
    REQUIRE_EQ(shrunk.Values.size(), PillowShrunk.size());

    for (size_t i = 0; i < PillowShrunk.size(); ++i)
    {
        MCTest::Scope scope(std::format("shrunk pixel {}", i));
        CHECK_EQ(static_cast<int32_t>(std::lround(shrunk.Values[i] * ByteMost)), PillowShrunk[i]);
    }
}

/// <summary>
/// A drawn picture is kept as the HD pack keeps a map's (a frame file: BC7 colours at 4x, the 1998 picture's indices
/// marked as having one), packed by zstd in one frame with its size and checksum and no dictionary: the game's own
/// readers (MCZstd::Unpack, MCHdArt::DecodeHdf) read it back, its colours within BC7's loss.
/// </summary>
TEST_CASE("map pictures: a packed picture reads back through the game's readers")
{
    constexpr int32_t Width = 6;
    constexpr int32_t Height = 5;
    constexpr int32_t Scale = MCMapPictures::Scale;
    constexpr std::array<uint8_t, RgbBytes> Colour = {120, 96, 64};
    constexpr double MostColourError = 2.0;
    std::vector<uint8_t> indices(static_cast<size_t>(Width) * Height);
    std::ranges::generate(indices, [at = 0]() mutable { return static_cast<uint8_t>(at++ * 7); });

    const std::expected<std::vector<uint8_t>, std::string> packed =
        MCMapPictures::PackedPicture(Plain(Width * Scale, Height * Scale, Colour), Indexed(Width, Height, indices));
    REQUIRE_VALUE(packed);
    CHECK_EQ(ZSTD_getDictID_fromFrame(packed->data(), packed->size()), 0u);
    const std::expected<std::vector<uint8_t>, std::string> bytes = Unpacked(*packed);
    REQUIRE_VALUE(bytes);
    const std::expected<MCHdArt::Frame, std::string> frame = MCHdArt::DecodeHdf(*bytes, Width, Height);
    REQUIRE_VALUE(frame);
    CHECK(frame->Format == MCHdArt::ColorFormat::Bc7);
    CHECK_EQ(frame->Scale, Scale);
    CHECK_EQ(frame->OriginalWidth(), Width);
    CHECK_EQ(frame->OriginalHeight(), Height);
    REQUIRE_EQ(frame->Indices.size(), indices.size() * MCHdArt::IndexBytes);

    for (size_t i = 0; i < indices.size(); ++i)
    {
        CHECK_EQ(frame->Indices[i * MCHdArt::IndexBytes], indices[i]);
        CHECK_EQ(frame->Indices[i * MCHdArt::IndexBytes + 1], MCHdArt::HasIndex);
    }

    const std::array<double, RgbBytes> mean = MeanColour(ColoursOf(*frame));

    for (int32_t channel = 0; channel < RgbBytes; ++channel)
    {
        CHECK(std::abs(mean[channel] - Colour[channel]) <= MostColourError);
    }

    // A picture of another size than its 1998 one's 4x isn't packed.
    CHECK(!MCMapPictures::PackedPicture(Plain(Width * Scale, Height, Colour), Indexed(Width, Height, indices))
               .has_value());
}

/// <summary>A map picture's own HD file is named after it: NAME.log.tga's NAME.log.hd, NAME.tga's NAME.tga.hd.</summary>
TEST_CASE("map pictures: a 1998 map picture's own HD file is named after it")
{
    CHECK_EQ(MCMapPictures::OwnPictureFile("data\\terrain\\mp0703.log.tga"), "data\\terrain\\mp0703.log.hd");
    CHECK_EQ(MCMapPictures::OwnPictureFile("data\\terrain\\Achilles.LOG.TGA"), "data\\terrain\\Achilles.log.hd");
    CHECK_EQ(MCMapPictures::OwnPictureFile("data\\terrain\\mp0703.tga"), "data\\terrain\\mp0703.tga.hd");
    CHECK(MCMapPictures::OwnPictureFile("data\\terrain\\mp0703.elv").empty());
}

namespace
{
    constexpr int32_t OwnWidth = 6;
    constexpr int32_t OwnHeight = 4;

    /// <summary>A 1998 picture's pixels, each from <paramref name="first"/> on.</summary>
    std::vector<uint8_t> PicturePixels(uint8_t first)
    {
        std::vector<uint8_t> pixels(static_cast<size_t>(OwnWidth) * OwnHeight);
        std::ranges::generate(pixels, [at = first]() mutable { return at++; });
        return pixels;
    }

    /// <summary>A map's own HD picture of <paramref name="pixels"/> in one colour, written to <paramref name="file"/>.</summary>
    void WriteOwnPicture(const std::filesystem::path& file, const std::vector<uint8_t>& pixels,
                         std::array<uint8_t, RgbBytes> colour)
    {
        const std::expected<std::vector<uint8_t>, std::string> packed = MCMapPictures::PackedPicture(
            Plain(OwnWidth * MCMapPictures::Scale, OwnHeight * MCMapPictures::Scale, colour),
            Indexed(OwnWidth, OwnHeight, pixels));
        REQUIRE_VALUE(packed);
        MCTestArchive::WriteBytes(file, *packed);
    }

    /// <summary>Whether RGBA <paramref name="pixels"/> are <paramref name="colour"/>, within BC7's loss.</summary>
    bool ShowsColour(std::span<const uint8_t> pixels, std::array<uint8_t, RgbBytes> colour)
    {
        constexpr double MostError = 2.0;
        const std::array<double, RgbBytes> mean = MeanColour(pixels);
        return std::ranges::all_of(std::views::iota(0, RgbBytes), [&](int32_t channel)
                                   { return std::abs(mean[channel] - colour[channel]) <= MostError; });
    }

    bool ShowsColour(const MCHdArt::Frame& frame, std::array<uint8_t, RgbBytes> colour)
    {
        return ShowsColour(ColoursOf(frame), colour);
    }

    /// <summary>
    /// A scratch HD pack in <paramref name="pack"/> holding one map picture, of <paramref name="pixels"/> in one colour
    /// (as the briefing-map tools put one in maps.hda).
    /// </summary>
    void WritePack(const std::filesystem::path& pack, const std::vector<uint8_t>& pixels,
                   std::array<uint8_t, RgbBytes> colour)
    {
        MCHdArt::Frame frame;
        frame.Width = OwnWidth * MCMapPictures::Scale;
        frame.Height = OwnHeight * MCMapPictures::Scale;
        frame.Scale = MCMapPictures::Scale;
        frame.Format = MCHdArt::ColorFormat::Rgba8;

        for (int32_t i = 0; i < frame.Width * frame.Height; ++i)
        {
            frame.Colors.insert(frame.Colors.end(), colour.begin(), colour.end());
            frame.Colors.push_back(Opaque);
        }

        for (const uint8_t index : pixels)
        {
            frame.Indices.push_back(index);
            frame.Indices.push_back(MCHdArt::HasIndex);
        }

        const std::string name = MCHdArt::PictureName(MCHdArt::PictureHash(pixels, OwnWidth, OwnHeight)) + ".hdf";
        std::filesystem::create_directories(pack);
        MCTestArchive::WriteBytes(pack / "maps.hda",
                                  MCTestArchive::BuildArchive({MCTestArchive::Raw(name, MCHdArt::EncodeHdf(frame))}));
    }

    constexpr std::array<uint8_t, RgbBytes> OwnColour = {200, 40, 40};
    constexpr std::array<uint8_t, RgbBytes> PackColour = {40, 40, 200};
}

/// <summary>
/// A map picture the pack has no HD copy of shows the map's own (MCHdArt::NoteMapPicture: NAME.log.hd for a briefing
/// map, NAME.tga.hd for a minimap), read off the game's thread as it is noted; one the pack has shows the pack's. A
/// picture with no own file, or a bad one, has none; with HD art off, none; a pack set again reads the own one again at
/// its draw.
/// </summary>
TEST_CASE("map pictures: the game shows a map's own HD pictures where the pack has none")
{
    const MCScratchFolder scratch("mc_map_pictures", "own");
    const std::filesystem::path pack = scratch.Path() / "pack";
    const std::filesystem::path terrain = scratch.Path() / "terrain";
    std::filesystem::create_directories(pack);
    std::filesystem::create_directories(terrain);
    const std::vector<uint8_t> briefing = PicturePixels(1);
    const std::vector<uint8_t> minimap = PicturePixels(41);
    const std::vector<uint8_t> inPack = PicturePixels(81);
    const std::vector<uint8_t> noOwn = PicturePixels(121);
    const std::vector<uint8_t> bad = PicturePixels(161);
    WriteOwnPicture(terrain / "own.log.hd", briefing, OwnColour);
    WriteOwnPicture(terrain / "small.tga.hd", minimap, OwnColour);
    WriteOwnPicture(terrain / "packed.log.hd", inPack, OwnColour);
    MCTestArchive::WriteBytes(terrain / "bad.log.hd", std::vector<uint8_t>{1, 2, 3, 4});

    // The pack's copy of one of them.
    WritePack(pack, inPack, PackColour);

    const int previous = GHdArt;
    GHdArt = 1;
    MCHdArt::SetPackFolder(pack);
    const auto note = [&](std::string_view file, const std::vector<uint8_t>& pixels)
    { MCHdArt::NoteMapPicture(MCFileSystem::ToUtf8(terrain / file), pixels, OwnWidth, OwnHeight); };

    note("own.log.tga", briefing);
    note("small.tga", minimap);
    note("packed.log.tga", inPack);
    note("none.log.tga", noOwn);
    note("bad.log.tga", bad);

    for (const auto& [name, pixels] : {std::pair{"briefing map", &briefing}, std::pair{"minimap", &minimap}})
    {
        MCTest::Scope scope(name);
        const std::shared_ptr<const MCHdArt::Frame> own = MCHdArt::FindPicture(*pixels, OwnWidth, OwnHeight);
        REQUIRE(own != nullptr);
        CHECK(own->Id != 0);
        CHECK_EQ(own->OriginalWidth(), OwnWidth);
        CHECK(ShowsColour(*own, OwnColour));
    }

    {
        MCTest::Scope scope("the pack's");
        const std::shared_ptr<const MCHdArt::Frame> packed = MCHdArt::FindPicture(inPack, OwnWidth, OwnHeight);
        REQUIRE(packed != nullptr);
        CHECK(ShowsColour(*packed, PackColour));
    }

    CHECK(MCHdArt::FindPicture(noOwn, OwnWidth, OwnHeight) == nullptr);
    CHECK(MCHdArt::FindPicture(bad, OwnWidth, OwnHeight) == nullptr);

    // HD art off: none; on again with the pack set again, the own one is read at its draw.
    GHdArt = 0;
    CHECK(MCHdArt::FindPicture(briefing, OwnWidth, OwnHeight) == nullptr);
    GHdArt = 1;
    MCHdArt::SetPackFolder(pack);
    const std::shared_ptr<const MCHdArt::Frame> again = MCHdArt::FindPicture(briefing, OwnWidth, OwnHeight);
    REQUIRE(again != nullptr);
    CHECK(ShowsColour(*again, OwnColour));

    GHdArt = previous;
    MCHdArt::SetPackFolder({});
}

/// <summary>
/// A map's own HD picture is read off the game's thread from its note (MCHdArt::NoteMapPicture), said to be being read
/// until then (MCHdArt::PictureBeingRead, which the menus' read-ahead waits on), and kept by the next keep of what was
/// read ahead: its draw reads nothing, so it shows with its file gone.
/// </summary>
TEST_CASE("map pictures: a map's own HD picture is read ahead from its note, before its draw")
{
    constexpr std::chrono::seconds MostWait{10};
    constexpr uint8_t FirstIndex = 211;
    const MCScratchFolder scratch("mc_map_pictures", "read ahead");
    const std::filesystem::path terrain = scratch.Path() / "terrain";
    std::filesystem::create_directories(terrain);
    const std::vector<uint8_t> briefing = PicturePixels(FirstIndex);
    WriteOwnPicture(terrain / "own.log.hd", briefing, OwnColour);
    // A pack without the map's picture.
    WritePack(scratch.Path() / "pack", PicturePixels(1), PackColour);

    const int previous = GHdArt;
    GHdArt = 1;
    MCHdArt::SetPackFolder(scratch.Path() / "pack");
    const uint64_t hash = MCHdArt::PictureHash(briefing, OwnWidth, OwnHeight);
    MCHdArt::NoteMapPicture(MCFileSystem::ToUtf8(terrain / "own.log.tga"), briefing, OwnWidth, OwnHeight);
    const auto until = std::chrono::steady_clock::now() + MostWait;

    while (MCHdArt::PictureBeingRead(hash) && std::chrono::steady_clock::now() < until)
    {
        SDL_Delay(1);
    }

    CHECK(!MCHdArt::PictureBeingRead(hash));
    MCHdArt::KeepReadAhead();
    std::filesystem::remove(terrain / "own.log.hd");
    const std::shared_ptr<const MCHdArt::Frame> own = MCHdArt::FindPicture(briefing, OwnWidth, OwnHeight);
    CHECK(own != nullptr);

    if (own != nullptr)
    {
        CHECK(ShowsColour(*own, OwnColour));
    }

    GHdArt = previous;
    MCHdArt::SetPackFolder({});
}

/// <summary>
/// A map's picture the menus read ahead (MCRmlArt::ReadAhead: the briefing's, CHOOSE MAP's, read on the menus' readers)
/// shows the map's own HD copy too where the pack has none, noted on the game's thread as its HD copy is looked for.
/// </summary>
TEST_CASE("map pictures: a map's picture the menus read ahead shows the map's own HD picture")
{
    constexpr std::chrono::seconds MostWait{10};
    constexpr uint8_t FirstIndex = 201;
    const MCScratchFolder scratch("mc_map_pictures", "ahead");
    const std::filesystem::path terrain = scratch.Path() / "terrain";
    std::filesystem::create_directories(terrain);
    const std::vector<uint8_t> briefing = PicturePixels(FirstIndex);
    MCTestArchive::WriteBytes(terrain / "own.log.tga", MCTestShapes::PictureTga(OwnWidth, OwnHeight, briefing));
    WriteOwnPicture(terrain / "own.log.hd", briefing, OwnColour);
    // A pack without the map's picture.
    WritePack(scratch.Path() / "pack", PicturePixels(1), PackColour);

    const int previous = GHdArt;
    GHdArt = 1;
    MCHdArt::SetPackFolder(scratch.Path() / "pack");
    const std::string terrainPath = std::exchange(TerrainPath, MCFileSystem::ToUtf8(terrain / ""));
    MCRmlArt::Forget();
    const bool atOnce = MCRmlArt::ReadsAtOnce();
    MCRmlArt::SetReadsAtOnce(false);
    const MCRmlFiles files(scratch.Path());
    const std::vector<std::string> sources{"terrain:own"};

    const std::shared_ptr<MCRmlArt::MCPicturesAhead> ahead = MCRmlArt::ReadAhead(sources, true, files);
    const auto until = std::chrono::steady_clock::now() + MostWait;

    while (!ahead->Advance() && std::chrono::steady_clock::now() < until)
    {
        SDL_Delay(1);
    }

    CHECK(ahead->Advance());
    const auto loaded = MCRmlArt::Load(sources.front(), true, files);
    CHECK(loaded.has_value());

    if (loaded.has_value())
    {
        CHECK_EQ(loaded->Texture->Width, OwnWidth * MCMapPictures::Scale);
        CHECK(ShowsColour(loaded->Texture->Pixels, OwnColour));
    }

    MCRmlArt::Forget();
    MCRmlArt::SetReadsAtOnce(atOnce);
    TerrainPath = terrainPath;
    GHdArt = previous;
    MCHdArt::SetPackFolder({});
}

/// <summary>
/// Tool: <c>--draw-map-pictures &lt;folder&gt;</c> draws mission <c>--mission</c>'s (default 1) map's Redux HD briefing
/// map and minimap as the map editor draws them at a save (terrain/MCMapPictures.h), from the map as the game loads it:
/// <c>&lt;map&gt;.log.hd</c> and <c>&lt;map&gt;.tga.hd</c> (the map's own files, which the game shows where the HD pack
/// has none of the map), and <c>&lt;map&gt;-combined.png</c> and <c>&lt;map&gt;-minimap.png</c> (as tools/briefing-maps
/// names its drawings), the map's name in lower case. For the fan maps' tools and the map editor's preview.
/// </summary>
TEST_CASE_ISOLATED("tool: --draw-map-pictures draws a map's Redux HD briefing map and minimap")
{
    const std::optional<std::string_view> out = MCTest::Option("draw-map-pictures");

    if (!out.has_value() || !MCTestGame::Available())
    {
        return;
    }

    const int32_t mission = MissionOption();
    REQUIRE(MCTestGame::StartMission(mission));
    MCTestGame::RunFrame(FrameSeconds);
    const std::expected<MCDrawnMap, std::string> drawn = DrawMapInPlay();
    REQUIRE_VALUE(drawn);
    const std::filesystem::path folder = MCFileSystem::FromUtf8(*out);
    std::filesystem::create_directories(folder);
    const std::expected<std::vector<uint8_t>, std::string> briefing =
        MCMapPictures::PackedPicture(drawn->BriefingMap.Picture, drawn->Briefing);
    const std::expected<std::vector<uint8_t>, std::string> minimap =
        MCMapPictures::PackedPicture(drawn->Minimap.Picture, drawn->Tactical);
    REQUIRE_VALUE(briefing);
    REQUIRE_VALUE(minimap);
    MCTestArchive::WriteBytes(folder / (drawn->Stem + std::string(MCMapPictures::BriefingMapSuffix)), *briefing);
    MCTestArchive::WriteBytes(folder / (drawn->Stem + std::string(MCMapPictures::MinimapSuffix)), *minimap);

    for (const auto& [suffix, picture] :
         {std::pair{"-combined.png", &drawn->BriefingMap.Picture}, std::pair{"-minimap.png", &drawn->Minimap.Picture}})
    {
        const std::expected<void, std::string> saved = SaveRgbPng(folder / (drawn->Stem + suffix), *picture);
        REQUIRE_VALUE(saved);
    }

    for (const std::string& note : drawn->BriefingMap.Notes)
    {
        std::cout << std::format("  {}: {}\n", drawn->Stem, note);
    }

    std::cout << std::format(
        "  mission {}: {} ({}), briefing map {} x {} in {} ms ({} bytes), minimap {} x {} in {} ms "
        "({} bytes)\n",
        mission, drawn->Stem, GamePalette().Name, drawn->BriefingMap.Picture.Width, drawn->BriefingMap.Picture.Height,
        drawn->BriefingTime.count(), briefing->size(), drawn->Minimap.Picture.Width, drawn->Minimap.Picture.Height,
        drawn->MinimapTime.count(), minimap->size());
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md's "The new-style briefing map and minimap"): the map editor's call at a save
/// (MCMapPictures::DrawOwnPictures), from the map and its 1998 pictures' TGA files as the save wrote them, gives the
/// files the drawing gives the map in play, byte for byte, each read back by the game's reader of a map's own picture.
/// A TGA that isn't one is named.
/// </summary>
TEST_CASE_ISOLATED("game: the map editor's save draws a map's own pictures from its 1998 pictures' files")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartMission(1));
    MCTestGame::RunFrame(FrameSeconds);
    const std::expected<MCMapPictures::MCMapData, std::string> map = MapInPlay();
    const std::expected<MCMapPictures::MCTileTable, std::string> tiles = GameTileTable();
    const std::expected<std::vector<uint8_t>, std::string> briefingTga =
        GameBytes(GamePath(TerrainPath, Terrain()->Name, ".log.tga"));
    const std::expected<std::vector<uint8_t>, std::string> tacticalTga =
        GameBytes(GamePath(TerrainPath, Terrain()->Name, ".tga"));
    REQUIRE_VALUE(map);
    REQUIRE_VALUE(tiles);
    REQUIRE_VALUE(briefingTga);
    REQUIRE_VALUE(tacticalTga);
    const std::expected<MCMapPictures::MCOwnPictures, std::string> own =
        MCMapPictures::DrawOwnPictures(*map, *tiles, *briefingTga, *tacticalTga);
    REQUIRE_VALUE(own);

    const std::expected<MCDrawnMap, std::string> drawn = DrawMapInPlay();
    REQUIRE_VALUE(drawn);
    const std::expected<std::vector<uint8_t>, std::string> briefing =
        MCMapPictures::PackedPicture(drawn->BriefingMap.Picture, drawn->Briefing);
    const std::expected<std::vector<uint8_t>, std::string> minimap =
        MCMapPictures::PackedPicture(drawn->Minimap.Picture, drawn->Tactical);
    REQUIRE_VALUE(briefing);
    REQUIRE_VALUE(minimap);
    CHECK(own->BriefingMap == *briefing);
    CHECK(own->Minimap == *minimap);

    for (const auto& [file, original] :
         {std::pair{&own->BriefingMap, &drawn->Briefing}, std::pair{&own->Minimap, &drawn->Tactical}})
    {
        const std::expected<std::vector<uint8_t>, std::string> bytes = Unpacked(*file);
        REQUIRE_VALUE(bytes);
        const std::expected<MCHdArt::Frame, std::string> read =
            MCHdArt::DecodeHdf(*bytes, original->Width, original->Height);
        REQUIRE_VALUE(read);
        CHECK_EQ(read->Scale, MCMapPictures::Scale);
        CHECK_EQ(read->OriginalWidth(), original->Width);
        CHECK_EQ(read->OriginalHeight(), original->Height);
    }

    const std::vector<uint8_t> notATga = {1, 2, 3};
    const std::expected<MCMapPictures::MCOwnPictures, std::string> bad =
        MCMapPictures::DrawOwnPictures(*map, *tiles, notATga, *tacticalTga);
    REQUIRE(!bad.has_value());
    CHECK(bad.error().starts_with("the 1998 briefing picture: "));
}

namespace
{
    /// <summary>A packet file's packets, unpacked (an empty one for a packet it can't seek), or what is wrong.</summary>
    std::expected<std::vector<std::vector<uint8_t>>, std::string> GamePackets(const std::string& path)
    {
        MCPacketFile file;

        if (file.Open(path) != 0)
        {
            return std::unexpected(std::format("{} isn't in the game's files", path));
        }

        std::vector<std::vector<uint8_t>> packets(static_cast<size_t>(file.GetNumPackets()));

        for (int32_t i = 0; i < file.GetNumPackets(); ++i)
        {
            if (file.SeekPacket(i) == 0)
            {
                packets[i].resize(static_cast<size_t>(file.GetPacketSize()));
                file.ReadPacket(i, packets[i]);
            }
        }

        return packets;
    }

    /// <summary>The classes the drawing reads of a map's objects: its structures and its lone trees.</summary>
    bool DrawnClass(uint32_t objectClass)
    {
        constexpr std::array<MCObjectClass, 6> Drawn = {MCObjectClass::Building,      MCObjectClass::TreeBuilding,
                                                        MCObjectClass::TerrainObject, MCObjectClass::Turret,
                                                        MCObjectClass::Gate,          MCObjectClass::Tree};
        return std::ranges::contains(Drawn, static_cast<MCObjectClass>(objectClass));
    }

    /// <summary>
    /// Reads the mission's map from its files as the map editor does at a save (MapOfFiles: the .dat, .elv and .obj, the
    /// object types from object2.pak) and checks it against the map the game loaded: the heights and tiles the same, the
    /// movement cells but on the tiles of <paramref name="lockedGates"/> gates the mission's script locks shut, and the
    /// objects the drawing reads at the same points, in the same order.
    /// </summary>
    void CheckMapOfFiles(int32_t mission, size_t lockedGates)
    {
        REQUIRE(MCTestGame::StartMission(mission));
        MCTestGame::RunFrame(FrameSeconds);
        const std::expected<MCMapPictures::MCMapData, std::string> inPlay = MapInPlay();
        REQUIRE_VALUE(inPlay);
        const std::expected<std::vector<uint8_t>, std::string> dat =
            GameBytes(GamePath(TerrainPath, Terrain()->Name, ".dat"));
        const std::expected<std::vector<uint8_t>, std::string> elv =
            GameBytes(GamePath(TerrainPath, Terrain()->Name, ".elv"));
        const std::expected<std::vector<std::vector<uint8_t>>, std::string> blocks =
            GamePackets(GamePath(TerrainPath, Terrain()->Name, ".obj"));
        const std::expected<std::vector<std::vector<uint8_t>>, std::string> types =
            GamePackets(GamePath(ObjectPath, "object2", ".pak"));
        REQUIRE_VALUE(dat);
        REQUIRE_VALUE(elv);
        REQUIRE_VALUE(blocks);
        REQUIRE_VALUE(types);

        MCMapPictures::MCMapFiles files;
        files.Dat = *dat;
        files.Elv = *elv;
        files.ObjectBlocks.assign(blocks->begin(), blocks->end());
        files.Palette = inPlay->Palette;
        files.MetersPerVertex = MCTerrain::MetersPerVertex;
        files.ObjectType = [&](int32_t typeNum) -> std::optional<MCMapPictures::MCObjectPlacing>
        {
            if (typeNum < 0 || static_cast<size_t>(typeNum) >= types->size())
            {
                return std::nullopt;
            }

            const std::vector<uint8_t>& packet = (*types)[static_cast<size_t>(typeNum)];
            return MCMapPictures::ObjectPlacingOf(
                std::string_view(reinterpret_cast<const char*>(packet.data()), packet.size()));
        };

        const std::expected<MCMapPictures::MCMapData, std::string> read = MCMapPictures::MapOfFiles(files);
        REQUIRE_VALUE(read);
        CHECK_EQ(read->Tiles, inPlay->Tiles);
        CHECK(read->Heights == inPlay->Heights);
        CHECK(read->Textures == inPlay->Textures);
        CHECK(read->Overlays == inPlay->Overlays);
        REQUIRE_EQ(read->Passable.size(), inPlay->Passable.size());
        // Cells apart only on a gate's tile the mission's script locks shut (ABL's setGateLocked, mission 9's): the map's
        // files have it standing open, as every gate stands until a script says otherwise.
        const int32_t cells = read->Tiles * MCMapPictures::CellsPerTile;
        std::set<std::pair<int32_t, int32_t>> tilesOff;

        for (size_t i = 0; i < read->Passable.size(); ++i)
        {
            if (read->Passable[i] != inPlay->Passable[i])
            {
                CHECK_EQ(read->Passable[i], 1);
                tilesOff.emplace(static_cast<int32_t>(i) / cells / MCMapPictures::CellsPerTile,
                                 static_cast<int32_t>(i) % cells / MCMapPictures::CellsPerTile);
            }
        }

        CHECK_EQ(tilesOff.size(), lockedGates);

        const auto drawn = [](const MCMapPictures::MCMapData& map)
        {
            std::vector<MCMapPictures::MCMapObject> out;
            std::ranges::copy_if(map.Objects, std::back_inserter(out),
                                 [](const MCMapPictures::MCMapObject& object) { return DrawnClass(object.Class); });
            return out;
        };

        const std::vector<MCMapPictures::MCMapObject> fromFiles = drawn(*read);
        const std::vector<MCMapPictures::MCMapObject> fromGame = drawn(*inPlay);
        REQUIRE_EQ(fromFiles.size(), fromGame.size());
        CHECK(!fromGame.empty());

        for (size_t i = 0; i < fromGame.size(); ++i)
        {
            if (fromFiles[i].Class != fromGame[i].Class || fromFiles[i].U != fromGame[i].U ||
                fromFiles[i].V != fromGame[i].V)
            {
                FAIL_CHECK(std::format("object {}: class {:#x} at {}, {} read; the game's class {:#x} at {}, {}", i,
                                       fromFiles[i].Class, fromFiles[i].U, fromFiles[i].V, fromGame[i].Class,
                                       fromGame[i].U, fromGame[i].V));
                break;
            }
        }
    }
}

/// <summary>
/// The map editor draws a map's own pictures from the files it has just saved (terrain/MCMapPictures.h's MapOfFiles):
/// read from them, mission 1's map, and mission 9's (gates, turrets, buildings with base and collision offsets), are the
/// maps the game loads.
/// </summary>
TEST_CASE_ISOLATED("game: the map editor reads mission 1's map from its files as the game loads it")
{
    if (MCTestGame::Available())
    {
        CheckMapOfFiles(1, 0);
    }
}

TEST_CASE_ISOLATED("game: the map editor reads mission 9's map from its files as the game loads it")
{
    if (MCTestGame::Available())
    {
        CheckMapOfFiles(9, 1);
    }
}

namespace
{
    /// <summary>
    /// The briefing-map tools' drawing of one of TestInstall's missions' maps, as the test keeps it: its briefing map's
    /// and minimap's signatures (tools/briefing-maps/compare_cpp.py --signatures over the tools' drawings, 4 Dec).
    /// </summary>
    struct MCToolsDrawing
    {
        int32_t Mission = 0;
        std::string_view Stem;
        std::string_view BriefingMap;
        std::string_view Minimap;
    };

    /// <summary>
    /// How far a block's mean colour may lie from the tools' (a channel, of 255): the signature's rounding to a byte
    /// (0.5) and 0.1 for another platform's maths. Drawn on this Mac, the 1998 and fan maps' 260 pictures lie within
    /// 0.0001 of the tools' (4,773 of 571 million pixels a level off, 4 Dec); a building or route arrow drawn otherwise
    /// had moved a block 0.5 to 1.5 (hvrdmmt's building, mx0202's and m0302's arrows before the drawing read objects and
    /// runs as the tools do).
    /// </summary>
    constexpr double MostBlockDifference = 0.6;

    /// <summary>Draws the mission's map as the map editor does at a save, and checks it against the tools'.</summary>
    void CheckDrawnAsTheTools(const MCToolsDrawing& tools)
    {
        REQUIRE(MCTestGame::StartMission(tools.Mission));
        MCTestGame::RunFrame(FrameSeconds);
        const std::expected<MCDrawnMap, std::string> drawn = DrawMapInPlay();
        REQUIRE_VALUE(drawn);
        CHECK_EQ(drawn->Stem, std::string(tools.Stem));

        for (const auto& [name, picture, signature] :
             {std::tuple{"briefing map", &drawn->BriefingMap.Picture, tools.BriefingMap},
              std::tuple{"minimap", &drawn->Minimap.Picture, tools.Minimap}})
        {
            MCTest::Scope scope(name);
            const std::optional<std::vector<uint8_t>> expected = HexBytes(signature);
            REQUIRE(expected.has_value());
            const std::vector<double> means = BlockMeans(*picture);
            REQUIRE_EQ(means.size(), expected->size());

            for (size_t i = 0; i < means.size(); ++i)
            {
                if (const double off = std::fabs(means[i] - (*expected)[i]); off > MostBlockDifference)
                {
                    FAIL_CHECK(std::format("block {}, channel {}: {:.2f}, the tools' {} ({:.2f} off)", i / RgbBytes,
                                           i % RgbBytes, means[i], (*expected)[i], off));
                }
            }
        }
    }

    constexpr MCToolsDrawing FirstMission = {
        1, "m0101",
        "323f201d2b2e202f313c42223c49263b4522303a1e29311b23312b1b2b331c2c3434432b3f4c2838432336422140502a"
        "1b2a311c2c34203035535945565c333c4a27424c2a4c5d311c2b3326363039472e3b47246853325a512c6f492c54542d"
        "1f2f322131343d4b2c5764375763374145255e4823504e2829372f1f2f353b422847552c615431504e2c514f29464f29"
        "303d2526353227373243462145502c53542f434b2a3342292834231e2c2e1c2b322432302d3b2c323e2d363d2e1b282a",
        "3d4d272030332232343e44233c4a263d4722333e1e2d371c2737301c2c341c2c3434432b3d4a2636401f36422048592e"
        "1c2c341c2c342030343b4423565c333948243f4a275061331c2c3426363039472d394623585a32584f2a5f4b2a55562e"
        "2030342130333c4b2b5764375561363e43235e48225150282b3a311f2f353b422746542c53562f4f4e2b514f2949542b"
        "364529273733273731434521434e2a51532e444c2a3a4a2e31402b2131341d2d342433312d3c2d34412f3b4433213133"};
    constexpr MCToolsDrawing RouteMission = {
        9, "m0203",
        "313b202c361d3c49233a472b3f482b3e4a2c3f4a2737422537432d565f493d4431444b284e4a26424d3258522e374226"
        "3e4d284b563a3a442545512a313c2d48532b404d2c374323343f223e4c283d4c284f582e3643313e49283b48263b4926"
        "39472544552d41502959593a5250412f3d314b58283743253743263947273e49296e6041534d2d3741303a4631434d28"
        "3b492743542c374426384527505230343e2a2f3c2a404b243542213f4f2841522b42532c3541252f3c2c2e3a29363b1f",
        "303c252c371b38452334422c3a432c3a472d3e4c28404d2a34432933412b3c43304047254b47233e4a3044522c384525"
        "3f4f28384624353f20424e272f3a2b414c2b3b4827354221303c1e3b4a253b4a254d572d33402f3540263745233a4824"
        "38462342532b3e4e275354354e4c3d2d3c303d4b27344021354323354222394423645736504a2b353f2d3845303e4928"
        "40502944552c323f213441224b4d2a323c292e3c293e4a2640502846582c43552b43542b313d202e3d2c313f2c3b4022"};
}

/// <summary>
/// The drawing draws a map as the briefing-map tools drew the release's (render.combined and minimap_maps.py): its
/// briefing map and minimap within MostBlockDifference of the tools', block by block (8 x 8 blocks' mean colours), the
/// 1998 picture's marks drawn again, its buildings, roads and forests from the map's data. Mission 1's map, and mission
/// 9's, whose route arrow's path ties.
/// </summary>
TEST_CASE_ISOLATED("game: mission 1's map pictures are drawn as the briefing-map tools draw them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    CheckDrawnAsTheTools(FirstMission);
}

TEST_CASE_ISOLATED("game: mission 9's map pictures, with a route arrow, are drawn as the briefing-map tools draw them")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    CheckDrawnAsTheTools(RouteMission);
}
