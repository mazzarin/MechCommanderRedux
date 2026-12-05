// Port-only (terrain/MCMapPictures.h): a map's own briefing map and minimap, read from its files and packed as the HD
// pack holds a picture. Built without the precompiled header, as the map editor builds it.

#include "terrain/MCMapPictures.h"

#include "terrain/MCMapPictureParts.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <future>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "shaders/channels.hlsli"
#include "sprite/MCBc7.h"
#include "../../../apps/MCEditor/EditorTimes.h"
#include "sprite/MCHdfFile.h"
#include "zstd.h"

namespace MCMapPictures
{
    namespace
    {
        /// <summary>A TGA as the game reads its art (logistics/MCLogPort.h's ReadLogTga): its width and height at
        /// +0x0c and +0x0e, its palette (blue, green, red) after the 18-byte header, its pixels after that.</summary>
        constexpr size_t TgaImageType = 2;
        constexpr size_t TgaDepthAt = 16;
        constexpr size_t TgaWidthAt = 0x0c;
        constexpr size_t TgaHeightAt = 0x0e;
        constexpr size_t TgaPaletteAt = 18;
        constexpr size_t TgaPixelsAt = 0x312;
        constexpr uint8_t TgaColourMapped = 1;
        constexpr uint8_t TgaDepth = 8;
        constexpr size_t PaletteColours = 256;
        constexpr size_t Channels = 3;
        /// <summary>An .elv: where its tiles start (an int32 at +4), its blocks of tiles a side, a tile's bytes, its
        /// elevation level's byte (terrain/MCVertex.h's MCPrecompVertex) and its texture's and overlay's int16s
        /// (roads.ELV_*).</summary>
        constexpr size_t ElvStartAt = 4;
        constexpr int32_t ElvBlockSide = 20;
        constexpr size_t ElvTileBytes = 8;
        constexpr size_t ElvElevationAt = 0;
        /// <summary>A picture drawn and packed: its file's bytes and what the drawing left out.</summary>
        struct MCDrawnFile
        {
            std::vector<uint8_t> File;
            std::vector<std::string> Notes;
        };

        constexpr size_t ElvTextureAt = 4;
        constexpr size_t ElvOverlayAt = 6;
        /// <summary>The tile table's fields (teditor/Tiles.csv): a row's least, a mixed overlay's sides' first and how
        /// many.</summary>
        constexpr size_t TileFields = 9;
        constexpr size_t MixedFields = 13;
        constexpr size_t MixedSidesAt = 9;
        /// <summary>expandTransition's corners (textures.TRANSITION_CORNERS): the corners each transition ('a'-'n') gives
        /// the second kind, bits 0-3.</summary>
        constexpr std::array<uint8_t, 14> TransitionCorners = {0xe, 0xc, 0xd, 0x5, 0x7, 0x3, 0xb,
                                                               0xa, 0x1, 0x2, 0x8, 0x4, 0x9, 0x6};
        /// <summary>The editor's overlay layouts ('a'-'d' 0-3, 'p'-'z' 4-14, "null" 4) and the sides each covers
        /// (roads.LAYOUT_SIDES).</summary>
        constexpr std::array<uint8_t, 15> LayoutSides = {0xb, 0x7, 0xe, 0xd, 0xf, 0x9, 0x3, 0x6,
                                                         0xc, 0xa, 0x5, 0x8, 0x1, 0x2, 0x4};
        constexpr int32_t LayoutAll = 4;
        constexpr int32_t LetterP = 15;
        constexpr int32_t LetterZ = 25;
        constexpr int32_t LetterOffset = 11;
        constexpr int32_t Corners = 4;
        constexpr std::string_view Null = "null";
        /// <summary>The briefing map's darkened corners (render.combined: vignette 0.25).</summary>
        constexpr double BriefingVignette = 0.25;
        /// <summary>The stripes a picture is packed in, each on a thread: a fixed count, so the files are the same on
        /// every machine.</summary>
        constexpr int32_t PackedStripes = 16;
        /// <summary>The bytes the entropy reduction looks back through: a quarter of bc7enc_rdo's own, a third of its
        /// time for a file a few percent larger.</summary>
        constexpr uint32_t PackedRdoWindow = 64;
        /// <summary>The pack's BC7 (--hd-compress: the most effort, entropy reduction 0.5) in stripes, with a shorter
        /// look back, and zstd level (the pack's streams').</summary>
        constexpr MCBc7::MCBc7Options PackedBc7 = {MCBc7::MaxEffort, 0.5f, PackedStripes, PackedRdoWindow};
        constexpr int32_t PackedLevel = 19;
        constexpr uint8_t Opaque = 255;
        /// <summary>A drawn picture's index picture: R the original's index, G that it has one (R8G8).</summary>
        constexpr size_t IndexBytes = 2;

        std::string Lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](char c)
                                   { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); });
            return out;
        }

        std::string_view Trimmed(std::string_view text)
        {
            constexpr std::string_view Space = " \t\r\n\v\f";
            const size_t first = text.find_first_not_of(Space);

            if (first == std::string_view::npos)
            {
                return {};
            }

            return text.substr(first, text.find_last_not_of(Space) - first + 1);
        }

        bool EndsWithIgnoringCase(std::string_view text, std::string_view end)
        {
            return text.size() >= end.size() && Lower(text.substr(text.size() - end.size())) == Lower(end);
        }

        uint16_t Little16(std::span<const uint8_t> bytes, size_t at)
        {
            return static_cast<uint16_t>(bytes[at] | bytes[at + 1] << 8);
        }

        MCTileTable::MCGround GroundOf(std::string_view kind)
        {
            using MCGround = MCTileTable::MCGround;

            if (kind == "water")
            {
                return MCGround::Water;
            }

            if (kind == "dirt")
            {
                return MCGround::Dirt;
            }

            if (kind == "moun")
            {
                return MCGround::Rock;
            }

            return kind == "conc" ? MCGround::Concrete : MCGround::Other;
        }

        /// <summary>A Tiles.csv overlay kind as the drawing reads it (roads.KINDS): a destroyed bridge is broken, the
        /// walls a mech steps over low walls; the rest none.</summary>
        MCTileTable::MCOverlay OverlayOf(std::string_view kind)
        {
            using MCOverlay = MCTileTable::MCOverlay;
            static const std::array<std::pair<std::string_view, MCOverlay>, 14> Kinds = {
                {{"droad", MCOverlay::DirtRoad},
                 {"proad", MCOverlay::PavedRoad},
                 {"bridge", MCOverlay::Bridge},
                 {"dbridge", MCOverlay::BrokenBridge},
                 {"railroad", MCOverlay::Railroad},
                 {"rbridge", MCOverlay::Railroad},
                 {"wall", MCOverlay::Wall},
                 {"hwall", MCOverlay::Wall},
                 {"lwall", MCOverlay::LowWall},
                 {"dwall", MCOverlay::LowWall},
                 {"dhwall", MCOverlay::LowWall},
                 {"dlwall", MCOverlay::LowWall},
                 {"forest", MCOverlay::Forest},
                 {"runway", MCOverlay::Runway}}};
            const auto found = std::ranges::find_if(Kinds, [&](const auto& entry) { return entry.first == kind; });
            return found != Kinds.end() ? found->second : MCOverlay::None;
        }

        /// <summary>The overlay kinds whose tiles block movement for themselves (render.EXPLAINED_KINDS: forests, walls,
        /// bridges; not rough ground, low walls or burnt forest).</summary>
        bool BlocksItself(std::string_view kind)
        {
            static const std::array<std::string_view, 7> Kinds = {"forest", "wall",    "hwall",  "dhwall",
                                                                  "bridge", "dbridge", "rbridge"};
            return std::ranges::find(Kinds, kind) != Kinds.end();
        }

        /// <summary>A field of digits as its number; none for another field, or one too large.</summary>
        std::optional<int32_t> Number(std::string_view text)
        {
            const char* end = text.data() + text.size();
            int32_t value = 0;

            // from_chars takes a minus too; the table's numbers have none.
            if (text.empty() || text.front() == '-')
            {
                return std::nullopt;
            }

            const std::from_chars_result read = std::from_chars(text.data(), end, value);
            return read.ec == std::errc{} && read.ptr == end ? std::optional<int32_t>(value) : std::nullopt;
        }

        /// <summary>What is wrong with a map's data for drawing, if anything.</summary>
        std::optional<std::string> Unfit(const MCMapData& map)
        {
            const auto tiles = static_cast<size_t>(std::max(map.Tiles, 0));
            const size_t cells = tiles * CellsPerTile;

            if (map.Tiles <= 0 || map.Heights.size() != (tiles + 1) * (tiles + 1) ||
                map.Textures.size() != tiles * tiles || map.Overlays.size() != tiles * tiles ||
                map.Passable.size() != cells * cells)
            {
                return std::format("a map of {} tiles a side with {} heights, {} textures, {} overlays and {} cells",
                                   map.Tiles, map.Heights.size(), map.Textures.size(), map.Overlays.size(),
                                   map.Passable.size());
            }

            // No object of a map lies a map's side past its edges: one that does (or isn't a number) is bad data, whose
            // cells the drawing couldn't count.
            const double low = -static_cast<double>(map.Tiles);
            const double high = 2.0 * map.Tiles;
            const auto far = [&](double at) { return !std::isfinite(at) || at < low || at > high; };

            if (const auto object =
                    std::ranges::find_if(map.Objects, [&](const MCMapObject& o) { return far(o.U) || far(o.V); });
                object != map.Objects.end())
            {
                return std::format("an object (class {}) at {}, {} tiles, off a map of {} tiles a side", object->Class,
                                   object->U, object->V, map.Tiles);
            }

            return std::nullopt;
        }

        const MCMapPictureData::MCPalette& PaletteOf(const MCMapData& map)
        {
            const std::string name = Lower(map.Palette);
            const auto found =
                std::ranges::find_if(MCMapPictureData::Palettes,
                                     [&](const MCMapPictureData::MCPalette& palette) { return palette.Name == name; });
            return found != MCMapPictureData::Palettes.end() ? *found : MCMapPictureData::Palettes.front();
        }

        bool Empty(const MCRgbPicture& picture)
        {
            return picture.Width <= 0 || picture.Height <= 0 ||
                   picture.Rgb.size() != static_cast<size_t>(picture.Width) * picture.Height * Channels;
        }
    }

    std::expected<MCIndexedPicture, std::string> ReadTga(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < TgaPixelsAt || bytes[TgaImageType] != TgaColourMapped || bytes[TgaDepthAt] != TgaDepth)
        {
            return std::unexpected(std::format("not an 8-bit colour-mapped TGA ({} bytes)", bytes.size()));
        }

        MCIndexedPicture out;
        out.Width = static_cast<int16_t>(Little16(bytes, TgaWidthAt));
        out.Height = static_cast<int16_t>(Little16(bytes, TgaHeightAt));
        const size_t pixels =
            static_cast<size_t>(std::max(out.Width, 0)) * static_cast<size_t>(std::max(out.Height, 0));

        if (pixels == 0 || bytes.size() < TgaPixelsAt + pixels)
        {
            return std::unexpected(
                std::format("a {}x{} TGA cut short at {} bytes", out.Width, out.Height, bytes.size()));
        }

        for (size_t c = 0; c < PaletteColours; ++c)
        {
            for (size_t channel = 0; channel < Channels; ++channel)
            {
                // Blue, green, red in the file.
                out.Palette[c * Channels + channel] = bytes[TgaPaletteAt + c * Channels + (Channels - 1 - channel)];
            }
        }

        out.Indices.assign(bytes.begin() + TgaPixelsAt, bytes.begin() + static_cast<ptrdiff_t>(TgaPixelsAt + pixels));
        return out;
    }

    MCRgbPicture ColoursOf(const MCIndexedPicture& picture)
    {
        MCRgbPicture out{picture.Width, picture.Height, std::vector<uint8_t>(picture.Indices.size() * Channels)};

        for (size_t i = 0; i < picture.Indices.size(); ++i)
        {
            for (size_t c = 0; c < Channels; ++c)
            {
                out.Rgb[i * Channels + c] = picture.Palette[picture.Indices[i] * Channels + c];
            }
        }

        return out;
    }

    namespace
    {
        /// <summary>
        /// Calls <paramref name="each"/> with every tile's index in a map of <paramref name="tiles"/> a side (row by
        /// row) and where its 8 bytes lie in the .elv's <paramref name="bytes"/> (its tiles in blocks of 20 a side);
        /// what is wrong with them otherwise.
        /// </summary>
        template <typename Each>
        std::expected<void, std::string> ForEachElvTile(std::span<const uint8_t> bytes, int32_t tiles, Each each)
        {
            if (tiles <= 0 || tiles % ElvBlockSide != 0 || bytes.size() < ElvStartAt + sizeof(int32_t))
            {
                return std::unexpected(std::format("an .elv of {} bytes for a map of {} tiles", bytes.size(), tiles));
            }

            int32_t start = 0;
            std::memcpy(&start, bytes.data() + ElvStartAt, sizeof(start));
            const int32_t perSide = tiles / ElvBlockSide;
            const size_t count = static_cast<size_t>(tiles) * static_cast<size_t>(tiles);

            if (start < 0 || bytes.size() < static_cast<size_t>(start) + count * ElvTileBytes)
            {
                return std::unexpected(
                    std::format("an .elv of {} bytes whose {} tiles start at {}", bytes.size(), count, start));
            }

            constexpr size_t BlockTiles = static_cast<size_t>(ElvBlockSide) * ElvBlockSide;

            for (int32_t b = 0; b < perSide * perSide; ++b)
            {
                const size_t block = static_cast<size_t>(start) + static_cast<size_t>(b) * BlockTiles * ElvTileBytes;

                for (int32_t r = 0; r < ElvBlockSide; ++r)
                {
                    for (int32_t c = 0; c < ElvBlockSide; ++c)
                    {
                        const size_t at = block + static_cast<size_t>(r * ElvBlockSide + c) * ElvTileBytes;
                        const size_t tile = static_cast<size_t>((b / perSide) * ElvBlockSide + r) * tiles +
                                            static_cast<size_t>((b % perSide) * ElvBlockSide + c);
                        each(tile, at);
                    }
                }
            }

            return {};
        }
    }

    std::expected<void, std::string> ReadElv(std::span<const uint8_t> bytes, MCMapData& map)
    {
        const size_t tiles = static_cast<size_t>(std::max(map.Tiles, 0)) * static_cast<size_t>(std::max(map.Tiles, 0));
        std::vector<int16_t> textures(tiles, 0);
        std::vector<int16_t> overlays(tiles, NoOverlay);
        std::expected<void, std::string> read =
            ForEachElvTile(bytes, map.Tiles,
                           [&](size_t tile, size_t at)
                           {
                               textures[tile] = static_cast<int16_t>(Little16(bytes, at + ElvTextureAt));
                               overlays[tile] = static_cast<int16_t>(Little16(bytes, at + ElvOverlayAt));
                           });

        if (read)
        {
            map.Textures = std::move(textures);
            map.Overlays = std::move(overlays);
        }

        return read;
    }

    std::expected<void, std::string> ReadElvHeights(std::span<const uint8_t> bytes, uint8_t offMap, MCMapData& map)
    {
        const auto corners = static_cast<size_t>(std::max(map.Tiles, 0)) + 1;
        std::vector<float> heights(corners * corners, static_cast<float>(offMap));
        std::expected<void, std::string> read = ForEachElvTile(bytes, map.Tiles,
                                                               [&](size_t tile, size_t at)
                                                               {
                                                                   const size_t tiles = corners - 1;
                                                                   heights[(tile / tiles) * corners + tile % tiles] =
                                                                       static_cast<float>(bytes[at + ElvElevationAt]);
                                                               });

        if (read)
        {
            map.Heights = std::move(heights);
        }

        return read;
    }

    MCTileTable MCTileTable::Read(std::string_view csv)
    {
        MCTileTable out;
        size_t at = 0;

        while (at < csv.size())
        {
            const size_t end = std::min(csv.find_first_of("\r\n", at), csv.size());
            const std::string_view line = csv.substr(at, end - at);
            at = csv.find_first_not_of("\r\n", end);
            at = at == std::string_view::npos ? csv.size() : at;
            std::vector<std::string> fields;
            size_t from = 0;

            while (true)
            {
                const size_t comma = line.find(',', from);
                fields.emplace_back(
                    Trimmed(line.substr(from, comma == std::string_view::npos ? line.npos : comma - from)));

                if (comma == std::string_view::npos)
                {
                    break;
                }

                from = comma + 1;
            }

            const std::optional<int32_t> read = fields.size() < TileFields ? std::nullopt : Number(fields[1]);

            if (!read.has_value())
            {
                continue;
            }

            const int32_t number = *read;
            const std::string first = Lower(fields[2]);
            const std::string second = Lower(fields[3]);
            const std::string letter = Lower(fields[4]);

            // A texture (textures.texture_kinds): its two kinds, which corners take the second by its transition.
            if (Lower(fields[0]) == "tile" && !letter.empty())
            {
                const int32_t transition = letter != Null ? letter[0] - 'a' : -1;
                MCTexture texture{true, {}};

                for (int32_t i = 0; i < Corners; ++i)
                {
                    const bool takesSecond = transition >= 0 &&
                                             transition < static_cast<int32_t>(TransitionCorners.size()) &&
                                             ((TransitionCorners[static_cast<size_t>(transition)] >> i) & 1) != 0;
                    texture.Corners[static_cast<size_t>(i)] = GroundOf(takesSecond ? second : first);
                }

                out._Textures[number] = texture;
            }

            // An overlay (roads.overlay_sides): its kind on each side, by its layout, or each side's own when mixed.
            if (first == Null)
            {
                continue;
            }

            std::array<std::string, 4> sides;

            if (first != second && fields.size() >= MixedFields && !fields[MixedSidesAt].empty())
            {
                for (size_t i = 0; i < sides.size(); ++i)
                {
                    const std::string side = Lower(fields[MixedSidesAt + i]);
                    sides[i] = side.starts_with('b') ? first : side.starts_with('t') ? second : std::string();
                }
            }
            else
            {
                int32_t layout = -1;

                if (letter == Null)
                {
                    layout = LayoutAll;
                }
                else if (!letter.empty())
                {
                    const int32_t t = letter[0] - 'a';
                    layout = t >= 0 && t <= 3 ? t : t >= LetterP && t <= LetterZ ? t - LetterOffset : -1;
                }

                if (layout < 0)
                {
                    continue;
                }

                for (size_t i = 0; i < sides.size(); ++i)
                {
                    sides[i] = ((LayoutSides[static_cast<size_t>(layout)] >> i) & 1) != 0 ? first : std::string();
                }
            }

            MCOverlayTile tile;

            for (size_t i = 0; i < sides.size(); ++i)
            {
                tile.Sides[i] = OverlayOf(sides[i]);
                tile.BlocksItself |= BlocksItself(sides[i]);
            }

            out._Overlays[number] = tile;
        }

        return out;
    }

    auto MCTileTable::Texture(int32_t number) const -> MCTexture
    {
        const auto found = _Textures.find(number);
        return found != _Textures.end() ? found->second : MCTexture{};
    }

    auto MCTileTable::Overlay(int32_t number) const -> MCOverlayTile
    {
        const auto found = _Overlays.find(number);
        return found != _Overlays.end() ? found->second : MCOverlayTile{};
    }

    std::expected<MCDrawn, std::string> DrawBriefingMap(const MCMapData& map, const MCTileTable& tiles,
                                                        const MCRgbPicture& briefing, const MCRgbPicture& tactical)
    {
        if (const std::optional<std::string> unfit = Unfit(map); unfit.has_value())
        {
            return std::unexpected(*unfit);
        }

        if (Empty(briefing) || Empty(tactical))
        {
            return std::unexpected(std::format("a {}x{} briefing picture over a {}x{} tactical one", briefing.Width,
                                               briefing.Height, tactical.Width, tactical.Height));
        }

        const MCMapPictureParts::MCFrame frame = MCMapPictureParts::Framed(map, briefing, tactical);
        MCMapPictureRaster::MCImage out =
            MCMapPictureParts::Land(map, tiles, frame, PaletteOf(map), MCMapPictureParts::BriefingForestDots);
        MCMapPictureParts::Vignetted(out, BriefingVignette);
        MCDrawn drawn;
        MCMapPictureParts::Marked(out, briefing, drawn.Notes);
        drawn.Picture = MCMapPictureParts::Rounded(out);
        return drawn;
    }

    std::expected<MCDrawn, std::string> DrawMinimap(const MCMapData& map, const MCTileTable& tiles,
                                                    const MCRgbPicture& tactical)
    {
        if (const std::optional<std::string> unfit = Unfit(map); unfit.has_value())
        {
            return std::unexpected(*unfit);
        }

        if (Empty(tactical))
        {
            return std::unexpected(std::format("a {}x{} tactical picture", tactical.Width, tactical.Height));
        }

        const MCMapPictureParts::MCFrame frame = MCMapPictureParts::Framed(map, tactical, tactical);
        MCDrawn drawn;
        drawn.Picture = MCMapPictureParts::Rounded(
            MCMapPictureParts::Land(map, tiles, frame, PaletteOf(map), MCMapPictureParts::MinimapForestDots));
        return drawn;
    }

    std::expected<std::vector<uint8_t>, std::string> PackedPicture(const MCRgbPicture& drawn,
                                                                   const MCIndexedPicture& original)
    {
        if (drawn.Width != original.Width * Scale || drawn.Height != original.Height * Scale || Empty(drawn) ||
            original.Indices.size() != static_cast<size_t>(original.Width) * original.Height)
        {
            return std::unexpected(std::format("a {}x{} drawing of a {}x{} picture (not {} times it)", drawn.Width,
                                               drawn.Height, original.Width, original.Height, Scale));
        }

        constexpr size_t Rgba = 4;
        std::vector<uint8_t> rgba(static_cast<size_t>(drawn.Width) * drawn.Height * Rgba);

        for (size_t i = 0; i < rgba.size() / Rgba; ++i)
        {
            std::copy_n(drawn.Rgb.begin() + static_cast<ptrdiff_t>(i * Channels), Channels,
                        rgba.begin() + static_cast<ptrdiff_t>(i * Rgba));
            rgba[i * Rgba + Channels] = Opaque;
        }

        std::vector<uint8_t> indices(original.Indices.size() * IndexBytes);

        for (size_t i = 0; i < original.Indices.size(); ++i)
        {
            indices[i * IndexBytes] = original.Indices[i];
            indices[i * IndexBytes + 1] = static_cast<uint8_t>(MCGpuChannels::HasIndex);
        }

        const std::vector<uint8_t> blocks = MCBc7::Encode(rgba, drawn.Width, drawn.Height, PackedBc7);
        const std::vector<uint8_t> frame =
            MCHdfFile::Bytes({MCHdfFile::Version, MCHdfFile::Bc7, static_cast<uint32_t>(Scale),
                              static_cast<uint32_t>(original.Width), static_cast<uint32_t>(original.Height)},
                             blocks, indices);
        std::vector<uint8_t> packed(ZSTD_compressBound(frame.size()));
        const std::unique_ptr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> context(ZSTD_createCCtx(), &ZSTD_freeCCtx);

        if (context == nullptr)
        {
            return std::unexpected(std::format("no memory to pack a {}-byte picture", frame.size()));
        }

        // The pack's frames carry their checksum (lib/MCZstd.h's Unpack wants it) and their size.
        for (const size_t set : {ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, PackedLevel),
                                 ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1)})
        {
            if (ZSTD_isError(set) != 0)
            {
                return std::unexpected(
                    std::format("setting up zstd to pack a {}-byte picture: {}", frame.size(), ZSTD_getErrorName(set)));
            }
        }

        const size_t size = ZSTD_compress2(context.get(), packed.data(), packed.size(), frame.data(), frame.size());

        if (ZSTD_isError(size) != 0)
        {
            return std::unexpected(std::format("packing a {}-byte picture: {}", frame.size(), ZSTD_getErrorName(size)));
        }

        packed.resize(size);
        return packed;
    }

    std::expected<MCOwnPictures, std::string> DrawOwnPictures(const MCMapData& map, const MCTileTable& tiles,
                                                              std::span<const uint8_t> briefingTga,
                                                              std::span<const uint8_t> tacticalTga)
    {
        const std::expected<MCIndexedPicture, std::string> briefing = ReadTga(briefingTga);
        const std::expected<MCIndexedPicture, std::string> tactical = ReadTga(tacticalTga);

        if (!briefing)
        {
            return std::unexpected(std::format("the 1998 briefing picture: {}", briefing.error()));
        }

        if (!tactical)
        {
            return std::unexpected(std::format("the 1998 tactical picture: {}", tactical.error()));
        }

        // Each picture drawn and packed on a thread of its own (the drawing reads only what it's given; the BC7
        // encoder's tables are made once, behind a once flag): the save waits for the longer, not both.
        const MCRgbPicture tacticalColours = ColoursOf(*tactical);
        const auto drawnAndPacked = [](std::expected<MCDrawn, std::string> drawn, const MCIndexedPicture& original,
                                       std::string_view name) -> std::expected<MCDrawnFile, std::string>
        {
            if (!drawn)
            {
                return std::unexpected(std::format("the {}: {}", name, drawn.error()));
            }

            std::expected<std::vector<uint8_t>, std::string> file = PackedPicture(drawn->Picture, original);

            if (!file)
            {
                return std::unexpected(std::format("the {}: {}", name, file.error()));
            }

            return MCDrawnFile{.File = std::move(*file), .Notes = std::move(drawn->Notes)};
        };

        std::future<std::expected<MCDrawnFile, std::string>> minimapDrawing = std::async(
            std::launch::async,
            [&]
            {
                const auto start = std::chrono::steady_clock::now();
                std::expected<MCDrawn, std::string> drawn = DrawMinimap(map, tiles, tacticalColours);
                const double drawMs = EditorTimes::MsSince(start);
                const auto packStart = std::chrono::steady_clock::now();
                std::expected<MCDrawnFile, std::string> file = drawnAndPacked(std::move(drawn), *tactical, "minimap");
                EditorTimes::Note(std::format("minimap {}x{}: draw {:.0f} ms, pack {:.0f} ms", tactical->Width * Scale,
                                              tactical->Height * Scale, drawMs, EditorTimes::MsSince(packStart)));
                return file;
            });
        const auto briefingStart = std::chrono::steady_clock::now();
        std::expected<MCDrawn, std::string> briefingDrawn =
            DrawBriefingMap(map, tiles, ColoursOf(*briefing), tacticalColours);
        const double briefingDrawMs = EditorTimes::MsSince(briefingStart);
        const auto briefingPackStart = std::chrono::steady_clock::now();
        std::expected<MCDrawnFile, std::string> briefingFile =
            drawnAndPacked(std::move(briefingDrawn), *briefing, "briefing map");
        EditorTimes::Note(std::format("briefing map {}x{}: draw {:.0f} ms, pack {:.0f} ms", briefing->Width * Scale,
                                      briefing->Height * Scale, briefingDrawMs,
                                      EditorTimes::MsSince(briefingPackStart)));
        std::expected<MCDrawnFile, std::string> minimapFile = minimapDrawing.get();

        if (!briefingFile)
        {
            return std::unexpected(briefingFile.error());
        }

        if (!minimapFile)
        {
            return std::unexpected(minimapFile.error());
        }

        MCOwnPictures pictures{.BriefingMap = std::move(briefingFile->File), .Minimap = std::move(minimapFile->File)};
        pictures.Notes = std::move(briefingFile->Notes);
        pictures.Notes.insert(pictures.Notes.end(), minimapFile->Notes.begin(), minimapFile->Notes.end());
        return pictures;
    }

    std::string OwnPictureFile(std::string_view picture)
    {
        constexpr std::string_view Briefing = ".log.tga";
        constexpr std::string_view Tactical = ".tga";

        if (EndsWithIgnoringCase(picture, Briefing))
        {
            return std::string(picture.substr(0, picture.size() - Briefing.size())) + std::string(BriefingMapSuffix);
        }

        if (EndsWithIgnoringCase(picture, Tactical))
        {
            return std::string(picture.substr(0, picture.size() - Tactical.size())) + std::string(MinimapSuffix);
        }

        return {};
    }
}
