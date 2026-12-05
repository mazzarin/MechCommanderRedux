#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/// <summary>
/// Port-only (Redux HD, SPEC-editor.md's "The new-style briefing map and minimap"): a map's briefing map and minimap
/// drawn in Redux HD's look from the map itself, as the workspace's briefing-map tools draw the maps the release ships
/// (tools/briefing-maps: render.combined, the look picked 14 Nov, and the minimap as minimap_maps.py draws it), at the HD
/// pack's 4x of the 1998 pictures: the heights' relief and contours, the ground and water the tiles' textures lay, the
/// roads, walls, bridges, railroads, runways and forests their overlays lay, the buildings and cliffs the game's objects
/// and movement map make, each map in its missions' palette's colours, and on the briefing map the 1998 picture's marks
/// (drop zones' tags, objectives' pins, route arrows, the objective zone) read from it and drawn again. Then each kept
/// as the pack keeps a picture, in the map's own files beside the 1998 ones (<c>NAME.log.hd</c>, <c>NAME.tga.hd</c>),
/// which the game shows where its HD pack has no picture of the map (sprite/MCHdArt.h's NoteMapPicture).
/// </summary>
/// <remarks>
/// <para>Plain C++ (no SDL, no MFC, nothing of the game's state): the map editor draws them at each save and mc_tests'
/// <c>--draw-map-pictures</c> from a mission it loads. The caller gives the map as the game loads it
/// (<see cref="MCMapData"/>), the editor's tile table (teditor/Tiles.csv) and the 1998 pictures.</para>
/// <para>What is a library's and what is ours: the frames' BC7 is bc7enc_rdo's (sprite/MCBc7.h), their packing zstd's;
/// the palettes' colours (worked out in Lab and LCh) and the marks' letters (Helvetica Bold) are the tools', written as
/// data (MCMapPictureData.h); the drawing's arithmetic (Gaussian blurs, bilinear sampling, gradients) and its
/// rasterizing, which follows Pillow's rules (a 4x supersample, then a box filter) so it draws what the tools draw, are
/// ours.</para>
/// </remarks>
namespace MCMapPictures
{
    /// <summary>The HD pack's pictures' scale: HD pixels a 1998 pixel, a side.</summary>
    inline constexpr int32_t Scale = 4;
    /// <summary>A tile's movement cells a side.</summary>
    inline constexpr int32_t CellsPerTile = 3;
    /// <summary>The overlay number of a tile without one (the .elv's).</summary>
    inline constexpr int16_t NoOverlay = 0x29;
    /// <summary>What the map's own briefing map's and minimap's files add to the map's name (beside NAME.log.tga and
    /// NAME.tga).</summary>
    inline constexpr std::string_view BriefingMapSuffix = ".log.hd";
    inline constexpr std::string_view MinimapSuffix = ".tga.hd";

    /// <summary>A picture's colours: RGB, three bytes a pixel, row by row.</summary>
    struct MCRgbPicture
    {
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<uint8_t> Rgb;
    };

    /// <summary>A 1998 picture as its TGA holds it: a palette index a pixel, row by row, and its own palette.</summary>
    struct MCIndexedPicture
    {
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<uint8_t> Indices;
        /// <summary>Its colours: red, green and blue for each of the 256 indices.</summary>
        std::array<uint8_t, 768> Palette{};
    };

    /// <summary>The 1998 TGA's picture (colour-mapped, 8 bits, as the game's art is), or what is wrong with it.</summary>
    std::expected<MCIndexedPicture, std::string> ReadTga(std::span<const uint8_t> bytes);

    /// <summary>A 1998 picture in its own colours (as the game shows it, and as the tools read it).</summary>
    MCRgbPicture ColoursOf(const MCIndexedPicture& picture);

    /// <summary>An object on the map: its class (MCObjectClass) and its point, in tiles across and down.</summary>
    struct MCMapObject
    {
        uint32_t Class = 0;
        double U = 0.0;
        double V = 0.0;
    };

    /// <summary>A map as the game loads it.</summary>
    struct MCMapData
    {
        /// <summary>Its side, in tiles.</summary>
        int32_t Tiles = 0;
        /// <summary>
        /// Each tile corner's elevation level ((Tiles + 1) a side, row by row): its vertex's; past the last row and
        /// column, the off-map ground's (the map's base elevation and one, as the game raises it on its first turn).
        /// </summary>
        std::vector<float> Heights;
        /// <summary>Each tile's texture and overlay numbers (Tiles a side, row by row), as its .elv holds them.</summary>
        std::vector<int16_t> Textures;
        std::vector<int16_t> Overlays;
        /// <summary>Its objects, in the game's order.</summary>
        std::vector<MCMapObject> Objects;
        /// <summary>Its movement map: whether each cell is passable ((Tiles * CellsPerTile) a side, row by row).</summary>
        std::vector<uint8_t> Passable;
        /// <summary>Its missions' palette (PaletteSystem: "palette", "palettex"); another draws in the first's.</summary>
        std::string Palette;
    };

    /// <summary>
    /// Fills <paramref name="map"/>'s textures and overlays from its .elv's <paramref name="bytes"/> (its tiles in blocks of
    /// 20 a side, as the editor writes them), for a map of map.Tiles a side; what is wrong with them otherwise.
    /// </summary>
    std::expected<void, std::string> ReadElv(std::span<const uint8_t> bytes, MCMapData& map);

    /// <summary>
    /// The editor's tile table (teditor/Tiles.csv, as its TileLibrary reads it): what ground each texture lays at its
    /// corners and what each overlay lays on its sides.
    /// </summary>
    class MCTileTable
    {
    public:
        /// <summary>A texture's ground at a corner, as the drawing tells them apart.</summary>
        enum class MCGround : uint8_t
        {
            Other,
            Water,
            Dirt,
            Rock,
            Concrete,
        };

        /// <summary>An overlay's kind on a side, as the drawing tells them apart (a destroyed wall is a low wall).</summary>
        enum class MCOverlay : uint8_t
        {
            None,
            DirtRoad,
            PavedRoad,
            Bridge,
            BrokenBridge,
            Railroad,
            Wall,
            LowWall,
            Forest,
            Runway,
        };

        /// <summary>A texture's ground at its corners (the editor's corners 0-3), none for one the table lacks.</summary>
        struct MCTexture
        {
            bool Known = false;
            std::array<MCGround, 4> Corners{};
        };

        /// <summary>
        /// An overlay's kinds on its four sides (0 toward the row above, 1 the next column, 2 the next row, 3 the column
        /// before), and whether its tile blocks movement for itself (a forest, a wall, a bridge).
        /// </summary>
        struct MCOverlayTile
        {
            std::array<MCOverlay, 4> Sides{};
            bool BlocksItself = false;
        };

        /// <summary>The table <paramref name="csv"/> holds (its text, Latin-1).</summary>
        static MCTileTable Read(std::string_view csv);

        [[nodiscard]] MCTexture Texture(int32_t number) const;
        [[nodiscard]] MCOverlayTile Overlay(int32_t number) const;
        [[nodiscard]] bool Empty() const { return _Textures.empty() && _Overlays.empty(); }

    private:
        std::unordered_map<int32_t, MCTexture> _Textures;
        std::unordered_map<int32_t, MCOverlayTile> _Overlays;
    };

    /// <summary>What a drawing did, past its picture: the marks it left out, each a line.</summary>
    struct MCDrawn
    {
        MCRgbPicture Picture;
        std::vector<std::string> Notes;
    };

    /// <summary>
    /// The map's briefing map in Redux HD's look, at Scale times its 1998 briefing picture <paramref name="briefing"/>
    /// (whose marks it draws again), registered against its 1998 tactical picture <paramref name="tactical"/>; what is
    /// wrong with the map otherwise.
    /// </summary>
    std::expected<MCDrawn, std::string> DrawBriefingMap(const MCMapData& map, const MCTileTable& tiles,
                                                        const MCRgbPicture& briefing, const MCRgbPicture& tactical);

    /// <summary>
    /// The map's minimap in Redux HD's look (the briefing map's drawing without its marks or vignette, its forests' dots
    /// fainter), at Scale times its 1998 tactical picture <paramref name="tactical"/>.
    /// </summary>
    std::expected<MCDrawn, std::string> DrawMinimap(const MCMapData& map, const MCTileTable& tiles,
                                                    const MCRgbPicture& tactical);

    /// <summary>
    /// The file a drawn picture is kept in (<c>NAME.log.hd</c>, <c>NAME.tga.hd</c>): <paramref name="drawn"/> (Scale times
    /// the 1998 picture) as the HD pack holds a map's picture, a frame file (sprite/MCHdArt.h's EncodeHdf: BC7 colours
    /// and <paramref name="original"/>'s indices), packed by zstd with no dictionary; what is wrong otherwise.
    /// </summary>
    std::expected<std::vector<uint8_t>, std::string> PackedPicture(const MCRgbPicture& drawn,
                                                                   const MCIndexedPicture& original);

    /// <summary>
    /// The path of the map's own HD picture of the 1998 terrain picture at <paramref name="picture"/>
    /// (<c>...\NAME.log.tga</c>: <c>NAME.log.hd</c>; <c>...\NAME.tga</c>: <c>NAME.tga.hd</c>); empty for another file.
    /// </summary>
    std::string OwnPictureFile(std::string_view picture);
}
