#pragma once

// Port-only (terrain/MCMapPictures.h): the drawing's parts, shared by its sources (MCMapPictures.cpp reads the files and
// packs the pictures, MCMapPictureLand.cpp draws the ground, MCMapPictureMarks.cpp the 1998 marks). Plain C++.

#include "terrain/MCMapPictureData.h"
#include "terrain/MCMapPictureRaster.h"
#include "terrain/MCMapPictures.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace MCMapPictureParts
{
    using MCMapPictureRaster::MCImage;
    using MCMapPictureRaster::MCPlane;
    using MCMapPictureRaster::MCPoint;
    using MCMapPictures::MCMapData;
    using MCMapPictures::MCRgbPicture;
    using MCMapPictures::MCTileTable;

    /// <summary>
    /// How a picture of the map lies on its tactical picture (map_marks.registered: the tactical picture's point is the
    /// picture's times <see cref="Scale"/> plus <see cref="Offset"/>, in pixels) and the mean difference there.
    /// </summary>
    struct MCRegistration
    {
        std::array<double, 2> Scale{};
        std::array<double, 2> Offset{};
        double Error = 0.0;
    };

    /// <summary>The offset that best lays <paramref name="tactical"/> on <paramref name="picture"/> (its scale their
    /// sizes' ratio), searched as the tools search it.</summary>
    MCRegistration Registered(const MCRgbPicture& picture, const MCRgbPicture& tactical);

    /// <summary>
    /// A map at a drawing's pixels (render.Map): where each pixel lies on the map, in tiles (corners at whole numbers),
    /// and the map's heights there, smoothed; the map's tiles a side and a tile's side in the drawing's pixels.
    /// </summary>
    struct MCFrame
    {
        int32_t Width = 0;
        int32_t Height = 0;
        int32_t Tiles = 0;
        int32_t TacticalWidth = 0;
        int32_t TacticalHeight = 0;
        MCRegistration Registration;
        double TilePixels = 0.0;
        MCPlane U;
        MCPlane V;
        MCPlane Heights;
        /// <summary>The map's lowest and highest corners' levels.</summary>
        double Low = 0.0;
        double High = 0.0;

        /// <summary>A tile point (u across, v down) in the drawing's pixels.</summary>
        [[nodiscard]] MCPoint OutputPoint(double u, double v) const;
    };

    /// <summary>
    /// <paramref name="map"/> at <see cref="MCMapPictures::Scale"/> times <paramref name="picture"/> (the 1998 briefing
    /// picture, or the tactical picture itself for the minimap), registered against its tactical picture.
    /// </summary>
    MCFrame Framed(const MCMapData& map, const MCRgbPicture& picture, const MCRgbPicture& tactical);

    /// <summary>The forests' dot screen's share of its colour on the briefing map (render.FOREST_DOTS) and on the
    /// minimap (minimap_maps.MINIMAP_FOREST_DOTS).</summary>
    inline constexpr double BriefingForestDots = 0.55;
    inline constexpr double MinimapForestDots = 0.12;

    /// <summary>The map drawn in a palette's colours without marks or vignette (render.combined_land).</summary>
    MCImage Land(const MCMapData& map, const MCTileTable& tiles, const MCFrame& frame,
                 const MCMapPictureData::MCPalette& palette, double forestDots);

    /// <summary>The briefing map's darkened corners (render.vignette).</summary>
    void Vignetted(MCImage& out, double strength);

    /// <summary>
    /// The 1998 briefing picture's marks (<paramref name="briefing"/>: its colours at 1x) drawn again over
    /// <paramref name="out"/> (render.original_marks: the objective zone, the route arrows, the tags and pins with their
    /// letters); each mark that can't be read or fitted is left out with a line in <paramref name="notes"/>.
    /// </summary>
    void Marked(MCImage& out, const MCRgbPicture& briefing, std::vector<std::string>& notes);

    /// <summary>A drawing as bytes (rounded, clipped: the tools' saving of their float pictures).</summary>
    MCRgbPicture Rounded(const MCImage& image);
}
