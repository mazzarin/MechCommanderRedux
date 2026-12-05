#pragma once

// Port-only (Redux HD, SPEC-editor.md: a map's own briefing map and minimap): the fixed data of the drawing
// (terrain/MCMapPictures.h), generated from the workspace's briefing-map tools (tools/briefing-maps/export_cpp.py) into
// MCMapPictureData.cpp. Plain C++, so the map editor builds it too.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace MCMapPictureData
{
    /// <summary>A 1998 briefing map's marks: a drop zone's tag (F1-F3) or an objective's pin (1-6).</summary>
    enum class MCMarkKind : uint8_t
    {
        Tag,
        Pin,
    };

    /// <summary>The colours a palette gives the drawing, in the generator's order (export_cpp.py's KEYS).</summary>
    enum class MCColour : uint8_t
    {
        Grass,
        Dirt,
        Rock,
        Concrete,
        CliffShade,
        CliffLit,
        Hachure,
        Forest,
        ForestDots,
        Contour,
        WaterShallow,
        WaterDeep,
        WaterLine,
        Shore,
        PavedCasing,
        Paved,
        DirtRoadCasing,
        DirtRoad,
        WallCasing,
        Wall,
        LowWall,
        Bridge,
        BuildingFill,
        BuildingDot,
        BuildingEdge,
        Railroad,
        Runway,
        RunwayLine,
        Grid,
        Count,
    };

    inline constexpr size_t ColourCount = static_cast<size_t>(MCColour::Count);

    /// <summary>
    /// A colour of the drawing: the low ground's and the high ground's (the drawing mixes them by the height's share of the
    /// map's range, as the 1998 editor shades its ground); the same twice for a colour that doesn't change with height.
    /// </summary>
    struct MCColourPair
    {
        std::array<uint8_t, 3> Low{};
        std::array<uint8_t, 3> High{};
    };

    /// <summary>A mission palette's colours (its missions' PaletteSystem: the main campaign's, the expansion's).</summary>
    struct MCPalette
    {
        std::string_view Name;
        std::array<MCColourPair, ColourCount> Colours{};
    };

    inline constexpr size_t PaletteCount = 2;
    /// <summary>The palettes the drawing knows, the main campaign's first (the one a map of another takes).</summary>
    extern const std::array<MCPalette, PaletteCount> Palettes;

    /// <summary>
    /// A mark the 1998 art stamps, by the pixels its text is read by: a tag's letters' window (14 x 9 RGB) or a pin's
    /// number's white pixels (its height and width, then a byte a pixel).
    /// </summary>
    struct MCKnownMark
    {
        MCMarkKind Kind = MCMarkKind::Tag;
        std::string_view Text;
        std::vector<uint8_t> Key;
    };

    extern const std::vector<MCKnownMark> KnownMarks;

    /// <summary>
    /// A mark's letters as the drawing sets them again (Helvetica Bold, slanted as the 1998 art's): their coverage
    /// (0-255, rows of Width) over their box at 4x.
    /// </summary>
    struct MCLetterCover
    {
        MCMarkKind Kind = MCMarkKind::Tag;
        std::string_view Text;
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<uint8_t> Levels;
    };

    extern const std::vector<MCLetterCover> LetterCovers;
}
