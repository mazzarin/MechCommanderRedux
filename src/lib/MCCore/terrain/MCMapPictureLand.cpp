// Port-only (terrain/MCMapPictures.h): the map's ground in Redux HD's look, as the workspace's briefing-map tools draw
// it (tools/briefing-maps: render.combined_land and what it draws with, from render.py, roads.py, textures.py,
// structures.py and grid.py; their names in the comments). Built without the precompiled header, as the editor builds it.

#include "terrain/MCMapPictureParts.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <deque>
#include <format>
#include <string>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <utility>

// numpy rounds each step: no fused multiply-adds (MCMapPictureRaster.cpp).
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace MCMapPictureParts
{
    using namespace MCMapPictureRaster;
    using MCMapPictureData::MCPalette;
    using MCKey = MCMapPictureData::MCColour;
    using MCOverlay = MCTileTable::MCOverlay;
    using MCGround = MCTileTable::MCGround;
    using MCMapPictures::CellsPerTile;
    using MCMapPictures::Scale;

    namespace
    {
        // map_marks.registered: the tactical picture's offset searched this far each way, in steps of.
        constexpr double RegisterReach = 1.0;
        constexpr double RegisterStep = 0.125;
        constexpr int32_t Channels = 3;
        /// <summary>render.Map: the heights smoothed by this share of a tile.</summary>
        constexpr double HeightSoftness = 0.6;
        /// <summary>render.edge_at_half's default edge width.</summary>
        constexpr double EdgeWidth = 0.12;
        /// <summary>The ground's edges' blurs (render.ground), the water's (render.relief, lake_water).</summary>
        constexpr double DirtSoftness = 2.5;
        constexpr double RockSoftness = 2.0;
        constexpr double ConcreteSoftness = 1.2;
        constexpr double WaterSoftness = 3.5;
        /// <summary>render.lit and hachures: the heights blurred this much first.</summary>
        constexpr double FaceSoftness = 4.0;
        constexpr double HachurePeriod = 4.0;
        constexpr double HachureWidth = 1.0;
        constexpr double CliffBlend = 0.85;
        constexpr double HachureShare = 0.55;
        constexpr double FacingFloor = 1e-6;
        /// <summary>render.relief: the light's exaggeration and how the shade scales the land.</summary>
        constexpr double ReliefExaggeration = 1.6;
        constexpr double ReliefBase = 0.55;
        constexpr double ReliefGain = 0.9;
        /// <summary>render.Map.shading's lights (azimuth, weight) and altitude, in degrees.</summary>
        constexpr std::array<std::pair<double, double>, 3> Lights = {{{315.0, 0.6}, {270.0, 0.2}, {0.0, 0.2}}};
        constexpr double LightAltitude = 40.0;
        /// <summary>render.Map.contours: a line every level, its width and how much an index line (every third) and
        /// another show (HOLO_CONTOUR_WIDTH, HOLO_CONTOUR_SHARES).</summary>
        constexpr double ContourWidth = 0.9;
        constexpr double IndexShare = 0.65;
        constexpr double ContourShare = 0.28;
        constexpr double ContourSlopeFloor = 1e-4;
        constexpr double ContourSlopeLeast = 0.003;
        constexpr int32_t IndexEvery = 3;
        /// <summary>render.FOREST_SOFTNESS, FOREST_EDGE and forest_screen's dots: their step, radius and edge.</summary>
        constexpr double ForestSoftness = 3.0;
        constexpr double ForestEdge = 0.18;
        constexpr double DotStep = 6.0;
        constexpr double DotRadius = 1.15;
        constexpr double ForestRimWidth = 0.06;
        constexpr double ForestRimShare = 0.35;
        /// <summary>render.lake_water: its depth's blurs, its two water lines (level, strength), the shore.</summary>
        constexpr double WaterDepthSoftness = 1.0;
        constexpr double WaterDepthReach = 10.0;
        constexpr double WaterLineSoftness = 6.0;
        constexpr std::array<std::pair<double, double>, 2> WaterLines = {{{0.62, 0.35}, {0.78, 0.2}}};
        constexpr double WaterLineWidth = 0.03;
        constexpr double ShoreWidth = 0.09;
        constexpr double ShoreShare = 0.8;
        /// <summary>render.grid_lines: every 10 tiles, 0.7 pixels, at 0.18.</summary>
        constexpr double GridEvery = 10.0;
        constexpr double GridWidth = 0.7;
        constexpr double GridShare = 0.18;
        /// <summary>render.ROAD_SUPERSAMPLE and BEND_POINTS.</summary>
        constexpr int32_t Supersample = 4;
        constexpr int32_t BendPoints = 9;
        /// <summary>render.ROAD_WIDTHS, WALL_WIDTHS, LOW_WALL_WIDTH (tiles); the dirt roads' casing's share.</summary>
        constexpr std::array<double, 2> PavedWidths = {0.5, 0.3};
        constexpr std::array<double, 2> DirtRoadWidths = {0.44, 0.28};
        constexpr double DirtCasingShare = 0.8;
        constexpr std::array<double, 2> WallWidths = {0.56, 0.36};
        constexpr double LowWallWidth = 0.18;
        /// <summary>render's bridges: PARAPET_OFFSET, WING, PARAPET_PX, DASH, GAP_REACH.</summary>
        constexpr double ParapetOffset = 0.4;
        constexpr double Wing = 0.3;
        constexpr double ParapetPixels = 1.4;
        constexpr double Dash = 0.25;
        constexpr int32_t GapReach = 8;
        /// <summary>render's railroads and runways: RAIL_WIDTH, TIE_LENGTH, TIE_STEP, TIE_PX, RUNWAY_WIDTH, RUNWAY_LINE.</summary>
        constexpr double RailWidth = 0.1;
        constexpr double TieLength = 0.4;
        constexpr double TieStep = 0.25;
        constexpr double TiePixels = 1.6;
        constexpr double RunwayWidth = 0.85;
        constexpr double RunwayLine = 0.05;
        /// <summary>render's structures: STRUCTURE_DOT, OUTLINE_PX, DOT_TILES, DOT_SHARE.</summary>
        constexpr double StructureDot = 0.5;
        constexpr double OutlinePixels = 1.6;
        constexpr double DotTiles = 0.24;
        constexpr double DotShare = 0.7;
        /// <summary>render's cliffs: CLIFF_SLOPE, CLIFF_LEAST_CELLS, MAP_BORDER_TILES, CLIFF_WATER_SHARE,
        /// CLIFF_SOFTNESS, DOTTED_REACH; the shore's blur and reach.</summary>
        constexpr double CliffSlope = 1.0;
        constexpr size_t CliffLeastCells = 18;
        constexpr int32_t MapBorderTiles = 8;
        constexpr double CliffWaterShare = 0.02;
        constexpr double CliffSoftness = 0.6;
        constexpr double DottedReach = 1.5;
        constexpr double ShoreSoftness = 1.0;
        constexpr double ShoreReach = 0.05;
        constexpr double CliffHeightSoftness = 1.0;
        /// <summary>A cell water when its corners' water share is past this (render.not_structures_cells).</summary>
        constexpr double WaterCell = 0.5;
        /// <summary>structures.py: REACH, SEED_REACH, the lone tree's class.</summary>
        constexpr int32_t FootprintReach = 5;
        constexpr int32_t SeedReach = 1;
        constexpr uint32_t TreeClass = 0x15;
        /// <summary>The .elv's blocks of tiles a side (roads.ELV_BLOCK_SIDE).</summary>
        constexpr int32_t ElvBlockSide = 20;
        /// <summary>The share's least range (render.palette_colours: max(hi - lo, 1)).</summary>
        constexpr double LeastRange = 1.0;

        /// <summary>A structure's kind (structures.STRUCTURES), the classes it's read from.</summary>
        enum class MCStructure : uint8_t
        {
            Building,
            SmallBuilding,
            TerrainObject,
            Turret,
            Gate,
        };

        constexpr std::array<std::pair<uint32_t, MCStructure>, 5> StructureClasses = {
            {{0x10, MCStructure::Building},
             {0x1b, MCStructure::SmallBuilding},
             {0x16, MCStructure::TerrainObject},
             {0x1e, MCStructure::Turret},
             {0x1f, MCStructure::Gate}}};

        /// <summary>A small building as big as a tile's cells or more is drawn as a building (SMALL_AS_BUILDING_CELLS).</summary>
        constexpr size_t SmallAsBuildingCells = static_cast<size_t>(CellsPerTile) * CellsPerTile;

        /// <summary>A tile side's middle (u, v within the tile), sides 0-3 (render.SIDE_MIDDLES).</summary>
        constexpr std::array<std::array<double, 2>, 4> SideMiddles = {{{0.5, 0.0}, {1.0, 0.5}, {0.5, 1.0}, {0.0, 0.5}}};
        constexpr int32_t Sides = 4;

        double FloorMod(double value, double divisor)
        {
            const double result = std::fmod(value, divisor);
            return result < 0.0 ? result + divisor : result;
        }

        /// <summary>
        /// Port-only: <paramref name="paint"/> for each pixel of a picture the size of <paramref name="plane"/>, by its
        /// index, its rows on threads (ForRows): for passes in which a pixel's value is worked out from what earlier
        /// passes made and written to that pixel alone.
        /// </summary>
        template <typename P, typename F> void EveryPixel(const MCGrid<P>& plane, F&& paint)
        {
            const auto width = static_cast<size_t>(plane.Width);
            ForRows(plane.Height,
                    [&](int32_t from, int32_t to)
                    {
                        for (size_t i = static_cast<size_t>(from) * width; i < static_cast<size_t>(to) * width; ++i)
                        {
                            paint(i);
                        }
                    });
        }

        double Clip01(double value)
        {
            return std::clamp(value, 0.0, 1.0);
        }

        /// <summary>render.cover: how much of a pixel a shape covers by its signed distance in pixels.</summary>
        double Cover(double distance)
        {
            return Clip01(0.5 - distance);
        }

        MCRgb ColourOf(const std::array<uint8_t, 3>& bytes)
        {
            return {static_cast<double>(bytes[0]), static_cast<double>(bytes[1]), static_cast<double>(bytes[2])};
        }

        /// <summary>A palette's colours at each pixel (render.palette_colours): a pair mixed by the height's share of the
        /// map's range.</summary>
        class MCShades
        {
        public:
            MCShades(const MCPalette& palette, const MCFrame& frame)
                : _Palette(palette), _Share(frame.Width, frame.Height)
            {
                const double range = std::max(frame.High - frame.Low, LeastRange);

                EveryPixel(_Share,
                           [&](size_t i) { _Share.Values[i] = Clip01((frame.Heights.Values[i] - frame.Low) / range); });
            }

            [[nodiscard]] MCRgb At(MCKey key, size_t pixel) const
            {
                const MCMapPictureData::MCColourPair& pair = _Palette.Colours[static_cast<size_t>(key)];

                if (pair.Low == pair.High)
                {
                    return ColourOf(pair.Low);
                }

                const double t = _Share.Values[pixel];
                const MCRgb low = ColourOf(pair.Low);
                const MCRgb high = ColourOf(pair.High);
                return {low[0] * (1.0 - t) + high[0] * t, low[1] * (1.0 - t) + high[1] * t,
                        low[2] * (1.0 - t) + high[2] * t};
            }

        private:
            const MCPalette& _Palette;
            MCPlane _Share;
        };

        /// <summary><paramref name="out"/> with a palette colour laid over it by <paramref name="share"/> (clipped)
        /// times <paramref name="strength"/> (render.paint).</summary>
        void PaintShade(MCImage& out, const MCShades& shades, MCKey key, const MCPlane& share, double strength = 1.0)
        {
            EveryPixel(share, [&](size_t i)
                       { PaintPixel(out, i * Channels, shades.At(key, i), Clip01(share.Values[i]) * strength); });
        }

        /// <summary>A plane made pixel by pixel from its index.</summary>
        template <typename F> MCPlane Made(const MCFrame& frame, F&& value)
        {
            MCPlane out(frame.Width, frame.Height);

            ForRows(frame.Height,
                    [&](int32_t from, int32_t to)
                    {
                        for (int32_t y = from; y < to; ++y)
                        {
                            for (int32_t x = 0; x < frame.Width; ++x)
                            {
                                out.At(x, y) = value(x, y, out.Index(x, y));
                            }
                        }
                    });

            return out;
        }

        MCPlane Edged(const MCPlane& soft, double width = EdgeWidth)
        {
            MCPlane out = soft;

            EveryPixel(out, [&](size_t i) { out.Values[i] = EdgeAtHalf(out.Values[i], width); });

            return out;
        }

        /// <summary>The tile corners' plane of a map ((Tiles + 1) a side).</summary>
        MCPlane Corners(const MCMapData& map)
        {
            MCPlane out(map.Tiles + 1, map.Tiles + 1);

            for (size_t i = 0; i < out.Values.size(); ++i)
            {
                out.Values[i] = map.Heights[i];
            }

            return out;
        }

        /// <summary>
        /// The share of the tiles meeting at each tile corner whose texture lays <paramref name="ground"/> there
        /// (textures.corner_share: (Tiles + 1) a side; a texture the table lacks lays none).
        /// </summary>
        MCPlane CornerShare(const MCMapData& map, const MCTileTable& tiles, MCGround ground)
        {
            // The editor's corners 0 and 1 on the row above, 2 and 3 below (textures.CORNER_STEPS: row, column).
            constexpr std::array<std::array<int32_t, 2>, 4> CornerSteps = {{{0, 0}, {0, 1}, {1, 0}, {1, 1}}};
            const int32_t side = map.Tiles + 1;
            MCPlane hits(side, side);
            MCPlane seen(side, side);

            for (int32_t r = 0; r < map.Tiles; ++r)
            {
                for (int32_t c = 0; c < map.Tiles; ++c)
                {
                    const MCTileTable::MCTexture texture =
                        tiles.Texture(map.Textures[static_cast<size_t>(r) * map.Tiles + c]);

                    for (size_t i = 0; i < CornerSteps.size(); ++i)
                    {
                        const int32_t row = r + CornerSteps[i][0];
                        const int32_t column = c + CornerSteps[i][1];
                        seen.At(column, row) += 1.0;

                        if (texture.Known && texture.Corners[i] == ground)
                        {
                            hits.At(column, row) += 1.0;
                        }
                    }
                }
            }

            for (size_t i = 0; i < hits.Values.size(); ++i)
            {
                hits.Values[i] /= std::max(seen.Values[i], 1.0);
            }

            return hits;
        }

        /// <summary>A plane of the tile corners at the drawing's pixels (grid.bilinear at each pixel's tile point).</summary>
        MCPlane AtPixels(const MCFrame& frame, const MCPlane& corners)
        {
            return Made(frame, [&](int32_t, int32_t, size_t i)
                        { return Bilinear(corners, frame.U.Values[i], frame.V.Values[i]); });
        }

        /// <summary>The map's tiles in the order its .elv stores them (roads.tile_words: blocks of 20 a side, row by
        /// row), as rows and columns.</summary>
        std::vector<std::pair<int32_t, int32_t>> StoredOrder(int32_t tiles)
        {
            const int32_t perSide = tiles / ElvBlockSide;
            std::vector<std::pair<int32_t, int32_t>> out;
            out.reserve(static_cast<size_t>(tiles) * tiles);

            for (int32_t b = 0; b < perSide * perSide; ++b)
            {
                for (int32_t r = 0; r < ElvBlockSide; ++r)
                {
                    for (int32_t c = 0; c < ElvBlockSide; ++c)
                    {
                        out.emplace_back((b / perSide) * ElvBlockSide + r, (b % perSide) * ElvBlockSide + c);
                    }
                }
            }

            return out;
        }

        /// <summary>The map's overlays (roads.tile_overlays): each tile's kinds on its four sides, as read.</summary>
        class MCOverlays
        {
        public:
            MCOverlays(const MCMapData& map, const MCTileTable& tiles) : _Tiles(map.Tiles)
            {
                _Grid.resize(static_cast<size_t>(map.Tiles) * map.Tiles);

                for (size_t i = 0; i < _Grid.size(); ++i)
                {
                    if (map.Overlays[i] != MCMapPictures::NoOverlay)
                    {
                        _Grid[i] = tiles.Overlay(map.Overlays[i]);
                    }
                }
            }

            [[nodiscard]] int32_t Tiles() const { return _Tiles; }

            [[nodiscard]] bool Inside(int32_t r, int32_t c) const
            {
                return r >= 0 && c >= 0 && r < _Tiles && c < _Tiles;
            }

            /// <summary>A tile's kind on side <paramref name="i"/>; a bridge drawn as a paved road when
            /// <paramref name="drawn"/> (render.DRAWN_AS); none off the map.</summary>
            [[nodiscard]] MCOverlay Side(int32_t r, int32_t c, int32_t i, bool drawn = true) const
            {
                if (!Inside(r, c))
                {
                    return MCOverlay::None;
                }

                const MCOverlay kind = _Grid[Index(r, c)].Sides[static_cast<size_t>(i)];
                return drawn && kind == MCOverlay::Bridge ? MCOverlay::PavedRoad : kind;
            }

            /// <summary>Whether a tile lays a kind the drawing reads (it's in roads.tile_overlays).</summary>
            [[nodiscard]] bool Known(int32_t r, int32_t c) const
            {
                if (!Inside(r, c))
                {
                    return false;
                }

                const MCTileTable::MCOverlayTile& tile = _Grid[Index(r, c)];
                return std::ranges::any_of(tile.Sides, [](MCOverlay kind) { return kind != MCOverlay::None; });
            }

            [[nodiscard]] bool Has(int32_t r, int32_t c, MCOverlay kind, bool drawn = true) const
            {
                for (int32_t i = 0; i < Sides; ++i)
                {
                    if (Side(r, c, i, drawn) == kind)
                    {
                        return true;
                    }
                }

                return false;
            }

            [[nodiscard]] bool BlocksItself(int32_t r, int32_t c) const { return _Grid[Index(r, c)].BlocksItself; }

        private:
            [[nodiscard]] size_t Index(int32_t r, int32_t c) const
            {
                return static_cast<size_t>(r) * static_cast<size_t>(_Tiles) + static_cast<size_t>(c);
            }

            int32_t _Tiles = 0;
            std::vector<MCTileTable::MCOverlayTile> _Grid;
        };

        /// <summary>Strokes (paths of tile points) and areas (their corners) of a kind of overlay.</summary>
        struct MCPieces
        {
            std::vector<std::vector<MCPoint>> Strokes;
            std::vector<std::vector<MCPoint>> Areas;
        };

        /// <summary>
        /// The map's overlays of these kinds as tile points (render.overlay_pieces): a tile's overlay from its middle to
        /// each side it leaves by, one bending (two sides next to each other) as a curve; with areas, a tile corner the
        /// overlay closes round on all four sides an area.
        /// </summary>
        std::map<MCOverlay, MCPieces> OverlayPieces(const MCOverlays& overlays, std::initializer_list<MCOverlay> kinds,
                                                    bool withAreas)
        {
            std::map<MCOverlay, MCPieces> out;

            for (const MCOverlay kind : kinds)
            {
                out[kind];
            }

            const int32_t tiles = overlays.Tiles();

            for (int32_t r = 0; r < tiles; ++r)
            {
                for (int32_t c = 0; c < tiles; ++c)
                {
                    const MCPoint middle{c + 0.5, r + 0.5};

                    for (auto& [kind, pieces] : out)
                    {
                        std::vector<int32_t> mine;

                        for (int32_t i = 0; i < Sides; ++i)
                        {
                            if (overlays.Side(r, c, i) == kind)
                            {
                                mine.push_back(i);
                            }
                        }

                        const auto end = [&](int32_t i)
                        {
                            const auto& step = SideMiddles[static_cast<size_t>(i)];
                            return MCPoint{c + step[0], r + step[1]};
                        };

                        if (mine.size() == 2 && (mine[1] - mine[0]) % 2 != 0)
                        {
                            const MCPoint a = end(mine[0]);
                            const MCPoint b = end(mine[1]);
                            std::vector<MCPoint> bend;

                            for (int32_t k = 0; k < BendPoints; ++k)
                            {
                                const double t = static_cast<double>(k) / (BendPoints - 1);
                                const double s = 1.0 - t;
                                bend.push_back({s * s * a.X + 2.0 * t * s * middle.X + t * t * b.X,
                                                s * s * a.Y + 2.0 * t * s * middle.Y + t * t * b.Y});
                            }

                            pieces.Strokes.push_back(std::move(bend));
                            continue;
                        }

                        for (const int32_t i : mine)
                        {
                            pieces.Strokes.push_back({middle, end(i)});
                        }
                    }
                }
            }

            if (!withAreas)
            {
                return out;
            }

            for (int32_t r = 0; r <= tiles; ++r)
            {
                for (int32_t c = 0; c <= tiles; ++c)
                {
                    // The corner at (r, c): the tiles round it, each with the two sides that face the others.
                    const std::array<MCOverlay, 8> ring = {
                        overlays.Side(r - 1, c - 1, 1), overlays.Side(r - 1, c - 1, 2), overlays.Side(r - 1, c, 3),
                        overlays.Side(r - 1, c, 2),     overlays.Side(r, c - 1, 0),     overlays.Side(r, c - 1, 1),
                        overlays.Side(r, c, 0),         overlays.Side(r, c, 3)};
                    const auto found = out.find(ring[0]);

                    if (found == out.end() ||
                        !std::ranges::all_of(ring, [&](MCOverlay kind) { return kind == ring[0]; }))
                    {
                        continue;
                    }

                    found->second.Areas.push_back(
                        {{c - 0.5, r - 0.5}, {c + 0.5, r - 0.5}, {c + 0.5, r + 0.5}, {c - 0.5, r + 0.5}});
                }
            }

            return out;
        }

        /// <summary>A layer drawn 4 times finer than the drawing (render.drawn_cover), its points the map's.</summary>
        class MCCoverLayer
        {
        public:
            explicit MCCoverLayer(const MCFrame& frame)
                : _Frame(frame), _Layer(frame.Width * Supersample, frame.Height * Supersample)
            {
            }

            [[nodiscard]] std::vector<MCPoint> Points(std::span<const MCPoint> path) const
            {
                std::vector<MCPoint> out;
                out.reserve(path.size());

                for (const MCPoint& point : path)
                {
                    const MCPoint at = _Frame.OutputPoint(point.X, point.Y);
                    out.push_back({at.X * Supersample, at.Y * Supersample});
                }

                return out;
            }

            MCLayer& Layer() { return _Layer; }

            [[nodiscard]] MCPlane Shrunk() const { return _Layer.Shrunk(Supersample); }

        private:
            const MCFrame& _Frame;
            MCLayer _Layer;
        };

        /// <summary>How much of each pixel the strokes (round-ended) and areas cover at a width in tiles
        /// (render.road_cover).</summary>
        MCPlane RoadCover(const MCFrame& frame, const MCPieces& pieces, double width)
        {
            MCCoverLayer layer(frame);
            const double radius = width * frame.TilePixels * Supersample / 2.0;
            const auto lineWidth = std::max<int32_t>(1, static_cast<int32_t>(RoundHalfEven(2.0 * radius)));
            const auto stroke = [&](std::span<const MCPoint> points)
            {
                layer.Layer().Line(points, lineWidth, true);

                for (const MCPoint& end : {points.front(), points.back()})
                {
                    layer.Layer().Ellipse(end.X - radius, end.Y - radius, end.X + radius, end.Y + radius);
                }
            };

            for (const std::vector<MCPoint>& path : pieces.Strokes)
            {
                stroke(layer.Points(path));
            }

            for (const std::vector<MCPoint>& corners : pieces.Areas)
            {
                std::vector<MCPoint> points = layer.Points(corners);
                layer.Layer().Polygon(points);
                points.push_back(points.front());
                stroke(points);
            }

            return layer.Shrunk();
        }

        /// <summary>How much of each pixel the polygons (tile points) cover (render.polygons_cover).</summary>
        MCPlane PolygonsCover(const MCFrame& frame, const std::vector<std::vector<MCPoint>>& polygons)
        {
            MCCoverLayer layer(frame);

            for (const std::vector<MCPoint>& polygon : polygons)
            {
                layer.Layer().Polygon(layer.Points(polygon));
            }

            return layer.Shrunk();
        }

        /// <summary>How much of each pixel the segments cover as square-cut lines this many pixels wide
        /// (render.lines_cover).</summary>
        MCPlane LinesCover(const MCFrame& frame, const std::vector<std::vector<MCPoint>>& segments, double widthPixels)
        {
            MCCoverLayer layer(frame);
            const auto lineWidth = std::max<int32_t>(1, static_cast<int32_t>(RoundHalfEven(widthPixels * Supersample)));

            for (const std::vector<MCPoint>& path : segments)
            {
                layer.Layer().Line(layer.Points(path), lineWidth, false);
            }

            return layer.Shrunk();
        }

        MCPlane Maximum(MCPlane a, const MCPlane& b)
        {
            EveryPixel(a, [&](size_t i) { a.Values[i] = std::max(a.Values[i], b.Values[i]); });

            return a;
        }

        MCPlane Times(MCPlane plane, double factor)
        {
            for (double& value : plane.Values)
            {
                value *= factor;
            }

            return plane;
        }

        /// <summary>The map's cells (Tiles * CellsPerTile a side) as tile points of their middles.</summary>
        template <typename F> MCMask CellMask(int32_t tiles, F&& value)
        {
            const int32_t side = tiles * CellsPerTile;
            MCMask out(side, side);

            for (int32_t row = 0; row < side; ++row)
            {
                for (int32_t column = 0; column < side; ++column)
                {
                    out.At(column, row) = value(row, column, (column + 0.5) / CellsPerTile, (row + 0.5) / CellsPerTile);
                }
            }

            return out;
        }

        /// <summary>
        /// An object's point (tiles) as the tools read it: written to 4 places (mc_tests' --hd-map-objects) and read
        /// back. Structures placed alike tie for the cells between them, and the tools' rounding settles the tie
        /// (hvrdmmt's base: a small building drawn as a building, its 9 cells; at full precision its neighbour took one).
        /// </summary>
        double AsTheToolsRead(double at)
        {
            constexpr int32_t Places = 4;
            constexpr double PlacesScale = 1e4;
            // Its digits as a whole number over 10^4: both roundings correct, as Python's format and float() are.
            std::string written = std::format("{:.{}f}", at, Places);
            std::erase(written, '.');
            int64_t digits = 0;
            const std::from_chars_result read =
                std::from_chars(written.data(), written.data() + written.size(), digits);
            return read.ec == std::errc{} ? static_cast<double>(digits) / PlacesScale : at;
        }

        /// <summary>A structure on the map and the movement map's cells that are its (structures.footprints).</summary>
        struct MCFootprint
        {
            MCStructure Kind = MCStructure::Building;
            double U = 0.0;
            double V = 0.0;
            std::vector<MCCell> Cells;
        };

        /// <summary>The map's structures and cliffs, read from its objects and movement map.</summary>
        struct MCStructures
        {
            std::vector<MCFootprint> Footprints;
            /// <summary>The cliffs' cells (render.cliff_cells) and the cells of the overlay tiles that block for
            /// themselves (render.explained_cells).</summary>
            MCMask Cliffs;
            MCMask Explained;
        };

        MCStructures StructuresOf(const MCMapData& map, const MCOverlays& overlays, const MCPlane& waterCorners,
                                  const MCPlane& corners)
        {
            const int32_t tiles = map.Tiles;
            const int32_t side = tiles * CellsPerTile;
            MCStructures out;
            // render.not_structures_cells: the forest tiles' cells and the water's, which no structure blocks.
            MCMask other = CellMask(tiles,
                                    [&](int32_t row, int32_t column, double u, double v) -> uint8_t
                                    {
                                        const bool forest =
                                            overlays.Has(row / CellsPerTile, column / CellsPerTile, MCOverlay::Forest);
                                        return forest || Bilinear(waterCorners, u, v) > WaterCell ? 1 : 0;
                                    });
            std::vector<std::pair<MCStructure, MCPoint>> found;

            // structures.read: the structures, and the lone trees' cells, which block for themselves.
            for (const MCMapPictures::MCMapObject& given : map.Objects)
            {
                const MCMapPictures::MCMapObject object{given.Class, AsTheToolsRead(given.U), AsTheToolsRead(given.V)};
                const auto kind = std::ranges::find_if(StructureClasses,
                                                       [&](const auto& entry) { return entry.first == object.Class; });

                if (kind != StructureClasses.end())
                {
                    found.emplace_back(kind->second, MCPoint{object.U, object.V});
                }
                else if (object.Class == TreeClass)
                {
                    // As numpy indexes: a negative cell counts from the far edge.
                    const auto cell = [&](double at)
                    {
                        const int32_t index = std::min(static_cast<int32_t>(at * CellsPerTile), side - 1);
                        return index < 0 ? index + side : index;
                    };

                    const int32_t row = cell(object.V);
                    const int32_t column = cell(object.U);

                    if (other.Inside(column, row))
                    {
                        other.At(column, row) = 1;
                    }
                }
            }

            MCMask blocked(side, side);

            for (size_t i = 0; i < blocked.Values.size(); ++i)
            {
                blocked.Values[i] = map.Passable[i] == 0 && other.Values[i] == 0 ? 1 : 0;
            }

            // structures.footprints: each structure's blocked cells joined (4 ways) to its own within REACH, each cell
            // the nearest structure's.
            MCPlane distance(side, side, std::numeric_limits<double>::infinity());
            MCGrid<int32_t> owner(side, side, -1);
            std::vector<std::vector<MCCell>> reached(found.size());

            for (size_t i = 0; i < found.size(); ++i)
            {
                const auto [kind, at] = found[i];
                const auto row = static_cast<int32_t>(at.Y * CellsPerTile);
                const auto column = static_cast<int32_t>(at.X * CellsPerTile);
                std::set<MCCell> seen;
                std::deque<MCCell> queue;

                for (int32_t dr = -SeedReach; dr <= SeedReach; ++dr)
                {
                    for (int32_t dc = -SeedReach; dc <= SeedReach; ++dc)
                    {
                        if (blocked.Inside(column + dc, row + dr) && blocked.At(column + dc, row + dr) != 0)
                        {
                            seen.insert({row + dr, column + dc});
                            queue.push_back({row + dr, column + dc});
                        }
                    }
                }

                while (!queue.empty())
                {
                    const MCCell cell = queue.front();
                    queue.pop_front();

                    for (const MCCell& next : {MCCell{cell.Row - 1, cell.Column}, MCCell{cell.Row + 1, cell.Column},
                                               MCCell{cell.Row, cell.Column - 1}, MCCell{cell.Row, cell.Column + 1}})
                    {
                        if (!seen.contains(next) && blocked.Inside(next.Column, next.Row) &&
                            blocked.At(next.Column, next.Row) != 0 &&
                            std::max(std::abs(next.Row - row), std::abs(next.Column - column)) <= FootprintReach)
                        {
                            seen.insert(next);
                            queue.push_back(next);
                        }
                    }
                }

                for (const MCCell& cell : seen)
                {
                    const double d =
                        std::hypot(cell.Row + 0.5 - at.Y * CellsPerTile, cell.Column + 0.5 - at.X * CellsPerTile);

                    if (d < distance.At(cell.Column, cell.Row))
                    {
                        distance.At(cell.Column, cell.Row) = d;
                        owner.At(cell.Column, cell.Row) = static_cast<int32_t>(i);
                    }
                }

                reached[i].assign(seen.begin(), seen.end());
            }

            for (size_t i = 0; i < found.size(); ++i)
            {
                MCFootprint footprint{found[i].first, found[i].second.X, found[i].second.Y, {}};

                for (const MCCell& cell : reached[i])
                {
                    if (owner.At(cell.Column, cell.Row) == static_cast<int32_t>(i))
                    {
                        footprint.Cells.push_back(cell);
                    }
                }

                out.Footprints.push_back(std::move(footprint));
            }

            // render.cliff_cells: the impassable cells nothing else explains, on steep ground, inside the border.
            MCMask taken(side, side);

            for (const MCFootprint& footprint : out.Footprints)
            {
                const double row = footprint.V * CellsPerTile;
                const double column = footprint.U * CellsPerTile;

                for (const MCCell& cell : footprint.Cells)
                {
                    if (footprint.Kind == MCStructure::Building ||
                        std::max(std::abs(cell.Row + 0.5 - row), std::abs(cell.Column + 0.5 - column)) <= DottedReach)
                    {
                        taken.At(cell.Column, cell.Row) = 1;
                    }
                }
            }

            out.Explained =
                CellMask(tiles, [&](int32_t row, int32_t column, double, double) -> uint8_t
                         { return overlays.BlocksItself(row / CellsPerTile, column / CellsPerTile) ? 1 : 0; });
            MCPlane heights(side, side);
            MCPlane water(side, side);

            for (int32_t row = 0; row < side; ++row)
            {
                for (int32_t column = 0; column < side; ++column)
                {
                    const double u = (column + 0.5) / CellsPerTile;
                    const double v = (row + 0.5) / CellsPerTile;
                    // As the tools take them: float32.
                    heights.At(column, row) = static_cast<float>(Bilinear(corners, u, v));
                    water.At(column, row) = Bilinear(waterCorners, u, v) > CliffWaterShare ? 1.0 : 0.0;
                }
            }

            const MCGradient slopes = Gradient(Blurred(heights, CliffHeightSoftness));
            const MCPlane shore = Blurred(water, ShoreSoftness);
            MCMask steep(side, side);

            for (int32_t row = 0; row < side; ++row)
            {
                for (int32_t column = 0; column < side; ++column)
                {
                    const size_t i = steep.Index(column, row);
                    const int32_t fromEdge = std::min({row, column, side - 1 - row, side - 1 - column});
                    const double slope = std::hypot(slopes.Across.Values[i], slopes.Down.Values[i]) * CellsPerTile;
                    steep.Values[i] = blocked.Values[i] != 0 && taken.Values[i] == 0 && out.Explained.Values[i] == 0 &&
                                              !(shore.Values[i] > ShoreReach) &&
                                              fromEdge >= MapBorderTiles * CellsPerTile && slope >= CliffSlope
                                          ? 1
                                          : 0;
                }
            }

            out.Cliffs = MCMask(side, side);

            for (const std::vector<MCCell>& part : Components(steep))
            {
                if (part.size() < CliffLeastCells)
                {
                    continue;
                }

                for (const MCCell& cell : part)
                {
                    out.Cliffs.At(cell.Column, cell.Row) = 1;
                }
            }

            return out;
        }

        /// <summary>The map's cliffs at the drawing's pixels with a smooth edge (render.map_cliffs).</summary>
        MCPlane MapCliffs(const MCFrame& frame, const MCMask& cliffs)
        {
            MCPlane plane(cliffs.Width, cliffs.Height);

            for (size_t i = 0; i < plane.Values.size(); ++i)
            {
                plane.Values[i] = cliffs.Values[i];
            }

            const MCPlane soft =
                Made(frame,
                     [&](int32_t, int32_t, size_t i)
                     {
                         const double u = frame.U.Values[i];
                         const double v = frame.V.Values[i];
                         const bool inside = u >= 0.0 && v >= 0.0 && u < frame.Tiles && v < frame.Tiles;
                         return inside ? Bilinear(plane, u * CellsPerTile - 0.5, v * CellsPerTile - 0.5) : 0.0;
                     });
            return Edged(Blurred(soft, CliffSoftness * frame.TilePixels / CellsPerTile));
        }

        /// <summary>The map's forests' soft area (render.map_forest): each side a tile's forest lies on, the quarter
        /// of the tile toward it.</summary>
        MCPlane MapForest(const MCFrame& frame, const MCOverlays& overlays)
        {
            std::vector<std::vector<MCPoint>> triangles;

            for (int32_t r = 0; r < overlays.Tiles(); ++r)
            {
                for (int32_t c = 0; c < overlays.Tiles(); ++c)
                {
                    const std::array<MCPoint, 4> corners = {{{static_cast<double>(c), static_cast<double>(r)},
                                                             {c + 1.0, static_cast<double>(r)},
                                                             {c + 1.0, r + 1.0},
                                                             {static_cast<double>(c), r + 1.0}}};

                    for (int32_t i = 0; i < Sides; ++i)
                    {
                        if (overlays.Side(r, c, i) == MCOverlay::Forest)
                        {
                            triangles.push_back({{c + 0.5, r + 0.5},
                                                 corners[static_cast<size_t>(i)],
                                                 corners[static_cast<size_t>((i + 1) % Sides)]});
                        }
                    }
                }
            }

            return Blurred(PolygonsCover(frame, triangles), ForestSoftness);
        }

        /// <summary>The bridges' tiles: each one's run (across the columns or down the rows) and whether it is lost
        /// (render.bridge_tiles: a broken one, and the open water between it and the bridge's other end).</summary>
        struct MCBridgeTile
        {
            bool Across = false;
            bool Lost = false;
        };

        std::map<std::pair<int32_t, int32_t>, MCBridgeTile> BridgeTiles(const MCOverlays& overlays)
        {
            std::map<std::pair<int32_t, int32_t>, MCBridgeTile> out;
            std::vector<std::pair<int32_t, int32_t>> order;

            for (const auto& [r, c] : StoredOrder(overlays.Tiles()))
            {
                if (!overlays.Known(r, c))
                {
                    continue;
                }

                for (const MCOverlay kind : {MCOverlay::Bridge, MCOverlay::BrokenBridge})
                {
                    for (int32_t i = 0; i < Sides; ++i)
                    {
                        if (overlays.Side(r, c, i, false) == kind)
                        {
                            if (!out.contains({r, c}))
                            {
                                order.emplace_back(r, c);
                            }

                            out[{r, c}] = {i % 2 != 0, kind == MCOverlay::BrokenBridge};
                            break;
                        }
                    }
                }
            }

            // The lost spans, from the bridge tiles as they were first read (their order the .elv's).
            const std::vector<std::pair<std::pair<int32_t, int32_t>, MCBridgeTile>> first = [&]
            {
                std::vector<std::pair<std::pair<int32_t, int32_t>, MCBridgeTile>> list;

                for (const auto& at : order)
                {
                    list.emplace_back(at, out[at]);
                }

                return list;
            }();

            for (const auto& [at, tile] : first)
            {
                if (!tile.Lost)
                {
                    continue;
                }

                const int32_t dr = tile.Across ? 0 : 1;
                const int32_t dc = tile.Across ? 1 : 0;

                for (const int32_t sign : {1, -1})
                {
                    std::vector<std::pair<int32_t, int32_t>> between;

                    for (int32_t k = 1; k <= GapReach; ++k)
                    {
                        const std::pair<int32_t, int32_t> next{at.first + sign * k * dr, at.second + sign * k * dc};

                        if (out.contains(next))
                        {
                            for (const auto& gap : between)
                            {
                                out[gap] = {tile.Across, true};
                            }

                            break;
                        }

                        if (overlays.Known(next.first, next.second))
                        {
                            break;
                        }

                        between.push_back(next);
                    }
                }
            }

            return out;
        }

        /// <summary>The parapets in tile points (render.bridge_lines): solid and dashed segments, the wings solid.</summary>
        std::pair<std::vector<std::vector<MCPoint>>, std::vector<std::vector<MCPoint>>> BridgeLines(
            const MCOverlays& overlays)
        {
            const std::map<std::pair<int32_t, int32_t>, MCBridgeTile> run = BridgeTiles(overlays);
            std::vector<std::vector<MCPoint>> solid;
            std::vector<std::vector<MCPoint>> dashed;
            const double wingReach = Wing / std::numbers::sqrt2;

            for (const auto& [at, tile] : run)
            {
                const auto [r, c] = at;
                const int32_t dr = tile.Across ? 0 : 1;
                const int32_t dc = tile.Across ? 1 : 0;
                const MCPoint middle{c + 0.5, r + 0.5};
                const MCPoint along{static_cast<double>(dc), static_cast<double>(dr)};
                const MCPoint across{static_cast<double>(dr), static_cast<double>(dc)};

                for (const int32_t side : {1, -1})
                {
                    const MCPoint start{middle.X - along.X / 2.0 + side * ParapetOffset * across.X,
                                        middle.Y - along.Y / 2.0 + side * ParapetOffset * across.Y};

                    if (tile.Lost)
                    {
                        for (double a = 0.0; a < 1.0; a += 2.0 * Dash)
                        {
                            dashed.push_back({{start.X + along.X * a, start.Y + along.Y * a},
                                              {start.X + along.X * (a + Dash), start.Y + along.Y * (a + Dash)}});
                        }
                    }
                    else
                    {
                        solid.push_back({start, {start.X + along.X, start.Y + along.Y}});
                    }

                    for (const int32_t end : {-1, 1})
                    {
                        if (run.contains({r + end * dr, c + end * dc}))
                        {
                            continue;
                        }

                        const MCPoint tip{middle.X + end * along.X / 2.0 + side * ParapetOffset * across.X,
                                          middle.Y + end * along.Y / 2.0 + side * ParapetOffset * across.Y};
                        const MCPoint wing{tip.X + (end * along.X + side * across.X) * wingReach,
                                           tip.Y + (end * along.Y + side * across.Y) * wingReach};
                        solid.push_back({tip, wing});
                    }
                }
            }

            return {solid, dashed};
        }

        /// <summary>Ties across railroad strokes (render.rail_ties), TIE_STEP apart, half a step in from the ends.</summary>
        std::vector<std::vector<MCPoint>> RailTies(const std::vector<std::vector<MCPoint>>& strokes)
        {
            std::vector<std::vector<MCPoint>> ties;

            for (const std::vector<MCPoint>& path : strokes)
            {
                std::vector<MCPoint> steps;
                std::vector<double> lengths;
                std::vector<double> ends;
                double total = 0.0;

                for (size_t i = 0; i + 1 < path.size(); ++i)
                {
                    steps.push_back({path[i + 1].X - path[i].X, path[i + 1].Y - path[i].Y});
                    lengths.push_back(std::hypot(steps.back().X, steps.back().Y));
                    total += lengths.back();
                    ends.push_back(total);
                }

                if (steps.empty())
                {
                    continue;
                }

                // numpy's arange(TIE_STEP / 2, total, TIE_STEP).
                const double first = TieStep / 2.0;
                const auto count = static_cast<int64_t>(std::ceil((total - first) / TieStep));

                for (int64_t k = 0; k < count; ++k)
                {
                    const double along = first + static_cast<double>(k) * TieStep;
                    const auto found = std::ranges::lower_bound(ends, along);
                    const size_t i = std::min(static_cast<size_t>(found - ends.begin()), lengths.size() - 1);
                    const double length = std::max(lengths[i], 1e-9);
                    const MCPoint direction{steps[i].X / length, steps[i].Y / length};
                    const MCPoint at{path[i + 1].X - direction.X * (ends[i] - along),
                                     path[i + 1].Y - direction.Y * (ends[i] - along)};
                    const MCPoint across{-direction.Y * TieLength / 2.0, direction.X * TieLength / 2.0};
                    ties.push_back({{at.X - across.X, at.Y - across.Y}, {at.X + across.X, at.Y + across.Y}});
                }
            }

            return ties;
        }

        /// <summary>The structures in tile points (render.structure_shapes): the outlined ones' cell squares and outline
        /// edges, the dotted ones' points.</summary>
        struct MCStructureShapes
        {
            std::vector<std::vector<MCPoint>> Squares;
            MCPieces Edges;
            MCPieces Dots;
        };

        MCStructureShapes StructureShapes(const MCStructures& structures)
        {
            MCStructureShapes out;
            constexpr double Third = 1.0 / CellsPerTile;

            for (const MCFootprint& footprint : structures.Footprints)
            {
                MCStructure kind = footprint.Kind;
                std::vector<MCCell> cells = footprint.Cells;

                if (kind == MCStructure::SmallBuilding || kind == MCStructure::Turret)
                {
                    std::erase_if(cells,
                                  [&](const MCCell& cell)
                                  {
                                      return structures.Cliffs.At(cell.Column, cell.Row) != 0 ||
                                             structures.Explained.At(cell.Column, cell.Row) != 0;
                                  });
                }

                if (kind == MCStructure::SmallBuilding && cells.size() >= SmallAsBuildingCells)
                {
                    kind = MCStructure::Building;
                }

                if (kind == MCStructure::SmallBuilding || kind == MCStructure::TerrainObject)
                {
                    out.Dots.Strokes.push_back({{footprint.U, footprint.V}, {footprint.U, footprint.V}});
                }

                if (kind != MCStructure::Building && kind != MCStructure::Turret)
                {
                    continue;
                }

                const auto addSquare = [&](const std::array<MCPoint, 4>& corners, const std::array<bool, 4>& outlined)
                {
                    out.Squares.emplace_back(corners.begin(), corners.end());

                    for (size_t i = 0; i < corners.size(); ++i)
                    {
                        if (outlined[i])
                        {
                            out.Edges.Strokes.push_back({corners[i], corners[(i + 1) % corners.size()]});
                        }
                    }
                };

                if (cells.empty())
                {
                    const double h = StructureDot / 2.0;
                    const double u = footprint.U;
                    const double v = footprint.V;
                    addSquare({{{u - h, v - h}, {u + h, v - h}, {u + h, v + h}, {u - h, v + h}}},
                              {true, true, true, true});
                    continue;
                }

                const std::set<MCCell> mine(cells.begin(), cells.end());

                for (const MCCell& cell : cells)
                {
                    const double r = cell.Row;
                    const double c = cell.Column;
                    // Past side i lie corners i and i + 1.
                    const std::array<MCCell, 4> beyond = {{{cell.Row - 1, cell.Column},
                                                           {cell.Row, cell.Column + 1},
                                                           {cell.Row + 1, cell.Column},
                                                           {cell.Row, cell.Column - 1}}};
                    std::array<bool, 4> outlined{};

                    for (size_t i = 0; i < beyond.size(); ++i)
                    {
                        outlined[i] = !mine.contains(beyond[i]);
                    }

                    addSquare({{{c * Third, r * Third},
                                {(c + 1) * Third, r * Third},
                                {(c + 1) * Third, (r + 1) * Third},
                                {c * Third, (r + 1) * Third}}},
                              outlined);
                }
            }

            return out;
        }
    }

    MCPoint MCFrame::OutputPoint(double u, double v) const
    {
        const double span = static_cast<double>(Tiles) * CellsPerTile;
        const double x = CellsPerTile * (u - v) + span - (2.0 * span - TacticalWidth) / 2.0;
        const double y = CellsPerTile * (u + v) - (2.0 * span - TacticalHeight) / 2.0;
        return {(x - Registration.Offset[0]) / Registration.Scale[0] * Scale,
                (y - Registration.Offset[1]) / Registration.Scale[1] * Scale};
    }

    MCRegistration Registered(const MCRgbPicture& picture, const MCRgbPicture& tactical)
    {
        MCRegistration out;
        out.Scale = {static_cast<double>(tactical.Width) / picture.Width,
                     static_cast<double>(tactical.Height) / picture.Height};
        // numpy's arange(-REACH, REACH + STEP / 2, STEP).
        const auto count = static_cast<int32_t>(std::ceil((2.0 * RegisterReach + RegisterStep / 2.0) / RegisterStep));
        std::optional<double> best;
        // Each picture column's and row's samples of the tactical picture (map_marks.sample), for an offset.
        struct Sample
        {
            int32_t Low = 0;
            int32_t High = 0;
            double Share = 0.0;
        };

        const auto samples = [](int32_t count, double scale, double offset, int32_t size)
        {
            std::vector<Sample> out(static_cast<size_t>(count));

            for (int32_t i = 0; i < count; ++i)
            {
                const double at = std::clamp((i + 0.5) * scale + offset - 0.5, 0.0, static_cast<double>(size - 1));
                const auto low = static_cast<int32_t>(std::floor(at));
                out[static_cast<size_t>(i)] = {low, std::min(low + 1, size - 1), at - low};
            }

            return out;
        };

        const size_t values = static_cast<size_t>(picture.Width) * picture.Height * Channels;
        // Port: each offset's error worked out on its own, the offsets on threads (ForRows), each with its sum in the
        // original's order; the best then picked in the original's order.
        std::vector<double> errors(static_cast<size_t>(count) * count);
        ForRows(count * count,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t offset = from; offset < to; ++offset)
                    {
                        const double dx = -RegisterReach + offset / count * RegisterStep;
                        const double dy = -RegisterReach + offset % count * RegisterStep;
                        const std::vector<Sample> columns = samples(picture.Width, out.Scale[0], dx, tactical.Width);
                        const std::vector<Sample> rows = samples(picture.Height, out.Scale[1], dy, tactical.Height);
                        double total = 0.0;

                        for (int32_t y = 0; y < picture.Height; ++y)
                        {
                            const Sample& row = rows[static_cast<size_t>(y)];

                            for (int32_t x = 0; x < picture.Width; ++x)
                            {
                                const Sample& column = columns[static_cast<size_t>(x)];
                                const auto at = [&](int32_t ty, int32_t tx, int32_t c)
                                {
                                    return static_cast<double>(
                                        tactical.Rgb[(static_cast<size_t>(ty) * tactical.Width + tx) * Channels + c]);
                                };

                                for (int32_t c = 0; c < Channels; ++c)
                                {
                                    const double fx = column.Share;
                                    const double fy = row.Share;
                                    const double value = at(row.Low, column.Low, c) * (1 - fx) * (1 - fy) +
                                                         at(row.Low, column.High, c) * fx * (1 - fy) +
                                                         at(row.High, column.Low, c) * (1 - fx) * fy +
                                                         at(row.High, column.High, c) * fx * fy;
                                    total += std::fabs(
                                        value -
                                        picture.Rgb[(static_cast<size_t>(y) * picture.Width + x) * Channels + c]);
                                }
                            }
                        }

                        errors[static_cast<size_t>(offset)] = total / static_cast<double>(values);
                    }
                });

        for (int32_t i = 0; i < count; ++i)
        {
            for (int32_t j = 0; j < count; ++j)
            {
                const double error = errors[static_cast<size_t>(i) * count + j];

                if (!best.has_value() || error < *best)
                {
                    best = error;
                    out.Offset = {-RegisterReach + i * RegisterStep, -RegisterReach + j * RegisterStep};
                    out.Error = error;
                }
            }
        }

        return out;
    }

    MCFrame Framed(const MCMapData& map, const MCRgbPicture& picture, const MCRgbPicture& tactical)
    {
        MCFrame frame;
        frame.Registration = Registered(picture, tactical);
        frame.Width = picture.Width * Scale;
        frame.Height = picture.Height * Scale;
        frame.Tiles = map.Tiles;
        frame.TacticalWidth = tactical.Width;
        frame.TacticalHeight = tactical.Height;
        const std::array<double, 2>& s = frame.Registration.Scale;
        const std::array<double, 2>& d = frame.Registration.Offset;
        frame.TilePixels = Scale * CellsPerTile * std::numbers::sqrt2 / ((s[0] + s[1]) / 2.0);
        frame.U = MCPlane(frame.Width, frame.Height);
        frame.V = MCPlane(frame.Width, frame.Height);
        const double span = static_cast<double>(map.Tiles) * CellsPerTile;

        ForRows(frame.Height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        for (int32_t x = 0; x < frame.Width; ++x)
                        {
                            // grid.from_tactical at each pixel's point on the tactical picture.
                            const double tx = (x + 0.5) / Scale * s[0] + d[0];
                            const double ty = (y + 0.5) / Scale * s[1] + d[1];
                            const double a = (tx - span + (2.0 * span - tactical.Width) / 2.0) / CellsPerTile;
                            const double b = (ty + (2.0 * span - tactical.Height) / 2.0) / CellsPerTile;
                            const size_t i = frame.U.Index(x, y);
                            frame.U.Values[i] = (a + b) / 2.0;
                            frame.V.Values[i] = (b - a) / 2.0;
                        }
                    }
                });

        const MCPlane corners = Corners(map);
        frame.Heights = Blurred(AtPixels(frame, corners), HeightSoftness * frame.TilePixels);
        const auto [low, high] = std::ranges::minmax(map.Heights);
        frame.Low = low;
        frame.High = high;
        return frame;
    }

    MCImage Land(const MCMapData& map, const MCTileTable& tiles, const MCFrame& frame, const MCPalette& palette,
                 double forestDots)
    {
        const MCShades shades(palette, frame);
        const MCOverlays overlays(map, tiles);
        const MCPlane waterCorners = CornerShare(map, tiles, MCGround::Water);
        const MCPlane water = AtPixels(frame, waterCorners);
        MCImage out(frame.Width, frame.Height);

        // render.ground: grass, with dirt, rock and concrete where the tiles' textures lay them.
        {
            const MCPlane dirt = Edged(Blurred(AtPixels(frame, CornerShare(map, tiles, MCGround::Dirt)), DirtSoftness));

            EveryPixel(dirt,
                       [&](size_t i)
                       {
                           const MCRgb grass = shades.At(MCKey::Grass, i);
                           const MCRgb ground = shades.At(MCKey::Dirt, i);
                           const double t = dirt.Values[i];

                           for (size_t c = 0; c < grass.size(); ++c)
                           {
                               out.Rgb[i * Channels + c] = grass[c] * (1.0 - t) + ground[c] * t;
                           }
                       });

            PaintShade(out, shades, MCKey::Rock,
                       Edged(Blurred(AtPixels(frame, CornerShare(map, tiles, MCGround::Rock)), RockSoftness)));
            PaintShade(out, shades, MCKey::Concrete,
                       Edged(Blurred(AtPixels(frame, CornerShare(map, tiles, MCGround::Concrete)), ConcreteSoftness)));
        }

        // render.rock_faces: the cliffs' rock lit by the way each face turns, hachures down the slope.
        const MCStructures structures = StructuresOf(map, overlays, waterCorners, Corners(map));
        {
            const MCPlane cliff = MapCliffs(frame, structures.Cliffs);
            const MCGradient slopes = Gradient(Blurred(frame.Heights, FaceSoftness));

            ForRows(frame.Height,
                    [&](int32_t from, int32_t to)
                    {
                        for (int32_t y = from; y < to; ++y)
                        {
                            for (int32_t x = 0; x < frame.Width; ++x)
                            {
                                const size_t i = cliff.Index(x, y);
                                const double gy = slopes.Down.Values[i];
                                const double gx = slopes.Across.Values[i];
                                const double n = std::max(std::hypot(gx, gy), FacingFloor);
                                const double face = (gx + gy) / n / std::numbers::sqrt2;
                                const double t = Clip01(0.5 + 0.5 * face);
                                const MCRgb shade = shades.At(MCKey::CliffShade, i);
                                const MCRgb lit = shades.At(MCKey::CliffLit, i);
                                const double share = cliff.Values[i] * CliffBlend;

                                for (size_t c = 0; c < shade.size(); ++c)
                                {
                                    const double rock = shade[c] * (1.0 - t) + lit[c] * t;
                                    out.Rgb[i * Channels + c] =
                                        out.Rgb[i * Channels + c] * (1.0 - share) + rock * share;
                                }

                                const double phase = ((x + 0.5) * (-gy / n) + (y + 0.5) * (gx / n)) / HachurePeriod;
                                const double hachure =
                                    Clip01(HachureWidth - std::fabs(FloorMod(phase, 1.0) - 0.5) * HachurePeriod);
                                PaintPixel(out, i * Channels, shades.At(MCKey::Hachure, i),
                                           Clip01(hachure * cliff.Values[i] * HachureShare));
                            }
                        }
                    });
        }

        const MCPlane forest = MapForest(frame, overlays);
        PaintShade(out, shades, MCKey::Forest, Edged(forest, ForestEdge));

        // render.relief: the Swiss relief shading on the land.
        // Port: the water's blur and edge made once, where the original made the same three times.
        const MCPlane waterSoft = Blurred(water, WaterSoftness);
        const MCPlane waterEdge = Edged(waterSoft);
        MCPlane landShare = waterEdge;

        for (double& value : landShare.Values)
        {
            value = 1.0 - value;
        }

        {
            MCPlane exaggerated = frame.Heights;

            for (double& value : exaggerated.Values)
            {
                value *= ReliefExaggeration;
            }

            const MCGradient slopes = Gradient(exaggerated);
            const double altitude = LightAltitude * std::numbers::pi / 180.0;
            // Port: each light's direction and the altitude's sine and cosine worked out once, where the original worked
            // them out at each pixel: the same values.
            const double altitudeSin = std::sin(altitude);
            const double altitudeCos = std::cos(altitude);
            std::array<std::array<double, 3>, Lights.size()> lights{};

            for (size_t light = 0; light < Lights.size(); ++light)
            {
                const auto& [azimuth, weight] = Lights[light];
                const double a = azimuth * std::numbers::pi / 180.0;
                lights[light] = {weight, std::cos(a), -std::sin(a)};
            }

            EveryPixel(landShare,
                       [&](size_t i)
                       {
                           const double gy = slopes.Down.Values[i];
                           const double gx = slopes.Across.Values[i];
                           const double slope = std::atan(std::hypot(gx, gy));
                           double shade = 0.0;

                           for (const auto& [weight, lx, ly] : lights)
                           {
                               shade += weight * (altitudeSin * std::cos(slope) +
                                                  altitudeCos * std::sin(slope) * (-gx * lx - gy * ly) /
                                                      std::max(std::hypot(gx, gy), FacingFloor));
                           }

                           shade = Clip01(shade);
                           const double share = landShare.Values[i];

                           for (int32_t c = 0; c < Channels; ++c)
                           {
                               double& value = out.Rgb[i * Channels + c];
                               value = value * (ReliefBase + ReliefGain * shade * 1.0) * share + value * (1.0 - share);
                           }
                       });
        }

        // render.contoured: a line every level, every third an index line.
        {
            const MCGradient slopes = Gradient(frame.Heights);

            EveryPixel(landShare,
                       [&](size_t i)
                       {
                           const double e = frame.Heights.Values[i];
                           const double slope =
                               std::max(std::hypot(slopes.Across.Values[i], slopes.Down.Values[i]), ContourSlopeFloor);
                           const double distance = std::fabs(FloorMod(e + 0.5, 1.0) - 0.5) / slope;
                           const double line =
                               Clip01(ContourWidth - distance) * (slope > ContourSlopeLeast ? 1.0 : 0.0);
                           const bool index = FloorMod(RoundHalfEven(e), IndexEvery) == 0.0;
                           PaintPixel(out, i * Channels, shades.At(MCKey::Contour, i),
                                      Clip01(line * landShare.Values[i] * (index ? IndexShare : ContourShare)));
                       });
        }

        // render.forest_screen: the forests' dot screen and their edge.
        ForRows(frame.Height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        for (int32_t x = 0; x < frame.Width; ++x)
                        {
                            const size_t i = forest.Index(x, y);
                            const double soft = forest.Values[i];
                            const double xs = x + 0.5;
                            const double ys = y + 0.5;
                            const double dot = Cover(std::hypot((FloorMod(xs / DotStep, 1.0) - 0.5) * DotStep,
                                                                (FloorMod(ys / DotStep, 1.0) - 0.5) * DotStep) -
                                                     DotRadius);
                            const MCRgb colour = shades.At(MCKey::ForestDots, i);
                            PaintPixel(out, i * Channels, colour,
                                       Clip01(dot * EdgeAtHalf(soft, ForestEdge) * forestDots));
                            PaintPixel(out, i * Channels, colour,
                                       Clip01(Clip01(1.0 - std::fabs(soft - 0.5) / ForestRimWidth) * ForestRimShare));
                        }
                    }
                });

        // render.lake_water: deeper away from the shore, two water lines, the shore drawn.
        {
            const MCPlane depth = Blurred(Blurred(water, WaterDepthSoftness), WaterDepthReach);
            const MCPlane& wsoft = waterSoft;
            const MCPlane lines = Blurred(water, WaterLineSoftness);

            EveryPixel(waterEdge,
                       [&](size_t i)
                       {
                           const MCRgb shallow = shades.At(MCKey::WaterShallow, i);
                           const MCRgb deep = shades.At(MCKey::WaterDeep, i);
                           const double t = Smoothstep(0.5, 1.0, depth.Values[i]);
                           const double share = waterEdge.Values[i];

                           for (size_t c = 0; c < shallow.size(); ++c)
                           {
                               const double sea = shallow[c] * (1.0 - t) + deep[c] * t;
                               out.Rgb[i * Channels + c] = out.Rgb[i * Channels + c] * (1.0 - share) + sea * share;
                           }

                           for (const auto& [level, alpha] : WaterLines)
                           {
                               const double d = std::fabs(lines.Values[i] - level);
                               PaintPixel(out, i * Channels, shades.At(MCKey::WaterLine, i),
                                          Clip01(Clip01(1.0 - d / WaterLineWidth) * share * alpha));
                           }

                           const double shore = Clip01(1.0 - std::fabs(wsoft.Values[i] - 0.5) / ShoreWidth);
                           PaintPixel(out, i * Channels, shades.At(MCKey::Shore, i), Clip01(shore * ShoreShare));
                       });
        }

        // render.map_rails: the runways, then the railroads with their ties.
        {
            const std::map<MCOverlay, MCPieces> pieces =
                OverlayPieces(overlays, {MCOverlay::Railroad, MCOverlay::Runway}, false);
            const MCPieces& runway = pieces.at(MCOverlay::Runway);
            const MCPieces& rails = pieces.at(MCOverlay::Railroad);
            PaintShade(out, shades, MCKey::Runway, RoadCover(frame, runway, RunwayWidth));
            PaintShade(out, shades, MCKey::RunwayLine, RoadCover(frame, runway, RunwayLine));
            PaintShade(
                out, shades, MCKey::Railroad,
                Maximum(RoadCover(frame, rails, RailWidth), LinesCover(frame, RailTies(rails.Strokes), TiePixels)));
        }

        // render.map_roads: every casing first so that roads meeting join, then the fills.
        {
            const std::map<MCOverlay, MCPieces> pieces =
                OverlayPieces(overlays, {MCOverlay::PavedRoad, MCOverlay::DirtRoad}, true);
            const MCPieces& paved = pieces.at(MCOverlay::PavedRoad);
            const MCPieces& dirt = pieces.at(MCOverlay::DirtRoad);
            PaintShade(out, shades, MCKey::DirtRoadCasing, RoadCover(frame, dirt, DirtRoadWidths[0]), DirtCasingShare);
            PaintShade(out, shades, MCKey::PavedCasing, RoadCover(frame, paved, PavedWidths[0]));
            PaintShade(out, shades, MCKey::DirtRoad, RoadCover(frame, dirt, DirtRoadWidths[1]));
            PaintShade(out, shades, MCKey::Paved, RoadCover(frame, paved, PavedWidths[1]));
        }

        // render.map_bridges: a parapet either side, winged at the land; a lost span's dashed.
        {
            const auto [solid, dashed] = BridgeLines(overlays);
            PaintShade(out, shades, MCKey::Bridge,
                       Maximum(LinesCover(frame, solid, ParapetPixels), LinesCover(frame, dashed, ParapetPixels)));
        }

        // render.map_walls: the low walls a thin line, the rest cased.
        {
            const std::map<MCOverlay, MCPieces> pieces =
                OverlayPieces(overlays, {MCOverlay::Wall, MCOverlay::LowWall}, false);
            PaintShade(out, shades, MCKey::LowWall, RoadCover(frame, pieces.at(MCOverlay::LowWall), LowWallWidth));
            PaintShade(out, shades, MCKey::WallCasing, RoadCover(frame, pieces.at(MCOverlay::Wall), WallWidths[0]));
            PaintShade(out, shades, MCKey::Wall, RoadCover(frame, pieces.at(MCOverlay::Wall), WallWidths[1]));
        }

        // render.map_structures: footprints filled and outlined, the small ones dots.
        {
            const MCStructureShapes shapes = StructureShapes(structures);
            PaintShade(out, shades, MCKey::BuildingFill, PolygonsCover(frame, shapes.Squares));
            PaintShade(out, shades, MCKey::BuildingDot, Times(RoadCover(frame, shapes.Dots, DotTiles), DotShare));
            PaintShade(out, shades, MCKey::BuildingEdge,
                       RoadCover(frame, shapes.Edges, OutlinePixels / frame.TilePixels));
        }

        // render.grid_lines: every ten tiles.
        EveryPixel(landShare,
                   [&](size_t i)
                   {
                       const double du = std::fabs(FloorMod(frame.U.Values[i] / GridEvery + 0.5, 1.0) - 0.5) *
                                         GridEvery * frame.TilePixels;
                       const double dv = std::fabs(FloorMod(frame.V.Values[i] / GridEvery + 0.5, 1.0) - 0.5) *
                                         GridEvery * frame.TilePixels;
                       PaintPixel(out, i * Channels, shades.At(MCKey::Grid, i),
                                  Clip01(Clip01(GridWidth - std::min(du, dv)) * GridShare));
                   });

        return out;
    }

    void Vignetted(MCImage& out, double strength)
    {
        constexpr double Inner = 0.75;
        constexpr double Outer = 1.45;
        const double halfWidth = out.Width / 2.0;
        const double halfHeight = out.Height / 2.0;

        ForRows(out.Height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        for (int32_t x = 0; x < out.Width; ++x)
                        {
                            const double r = std::hypot((x - halfWidth) / halfWidth, (y - halfHeight) / halfHeight);
                            const double keep = 1.0 - strength * Smoothstep(Inner, Outer, r);
                            const size_t i = out.Index(x, y);

                            for (int32_t c = 0; c < Channels; ++c)
                            {
                                out.Rgb[i + c] *= keep;
                            }
                        }
                    }
                });
    }

    MCRgbPicture Rounded(const MCImage& image)
    {
        constexpr double Most = 255.0;
        MCRgbPicture out{image.Width, image.Height, std::vector<uint8_t>(image.Rgb.size())};

        for (size_t i = 0; i < image.Rgb.size(); ++i)
        {
            out.Rgb[i] = static_cast<uint8_t>(std::clamp(image.Rgb[i] + 0.5, 0.0, Most));
        }

        return out;
    }
}
