#pragma once

// Port-only (terrain/MCMapPictures.h): the drawing's raster arithmetic, as the briefing-map tools compute it with numpy
// and Pillow (tools/briefing-maps, tools/upscale/map_lines.py): planes, masks, blurs, gradients, and shapes filled by
// Pillow's own rules. Plain C++, inside the drawing only.

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace MCMapPictureRaster
{
    /// <summary>A picture's worth of values, row by row.</summary>
    template <typename T> struct MCGrid
    {
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<T> Values;

        MCGrid() = default;

        MCGrid(int32_t width, int32_t height, T value = T{})
            : Width(width), Height(height), Values(static_cast<size_t>(width) * static_cast<size_t>(height), value)
        {
        }

        [[nodiscard]] size_t Index(int32_t x, int32_t y) const
        {
            return static_cast<size_t>(y) * static_cast<size_t>(Width) + static_cast<size_t>(x);
        }

        T& At(int32_t x, int32_t y) { return Values[Index(x, y)]; }

        [[nodiscard]] const T& At(int32_t x, int32_t y) const { return Values[Index(x, y)]; }

        [[nodiscard]] bool Inside(int32_t x, int32_t y) const { return x >= 0 && y >= 0 && x < Width && y < Height; }
    };

    /// <summary>A plane of shares, heights or distances.</summary>
    using MCPlane = MCGrid<double>;
    /// <summary>A mask: 1 where set.</summary>
    using MCMask = MCGrid<uint8_t>;

    /// <summary>A colour as the drawing mixes them (0-255 a channel, unrounded; doubles, as numpy mixes them).</summary>
    using MCRgb = std::array<double, 3>;

    /// <summary>A picture being drawn: unrounded RGB, three values a pixel.</summary>
    struct MCImage
    {
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<double> Rgb;

        MCImage() = default;
        MCImage(int32_t width, int32_t height)
            : Width(width), Height(height), Rgb(static_cast<size_t>(width) * static_cast<size_t>(height) * 3, 0.0)
        {
        }

        [[nodiscard]] size_t Index(int32_t x, int32_t y) const
        {
            return (static_cast<size_t>(y) * static_cast<size_t>(Width) + static_cast<size_t>(x)) * 3;
        }
    };

    /// <summary>A point (x across, y down).</summary>
    struct MCPoint
    {
        double X = 0.0;
        double Y = 0.0;
    };

    /// <summary>A cell of a grid (its row and column).</summary>
    struct MCCell
    {
        int32_t Row = 0;
        int32_t Column = 0;

        bool operator==(const MCCell&) const = default;
        auto operator<=>(const MCCell&) const = default;
    };

    /// <summary>Hermite's smooth step from e0 to e1 (numpy's, as render.smoothstep).</summary>
    double Smoothstep(double e0, double e1, double x);

    /// <summary>A soft area with a smooth edge at its half (render.edge_at_half).</summary>
    double EdgeAtHalf(double soft, double width);

    /// <summary>
    /// Port-only: <paramref name="draw"/> over rows 0 to <paramref name="rows"/>, a run of rows at a time, on as many
    /// threads as the machine has, for a pass in which each row's pixels are worked out from what earlier passes made
    /// and written by that row's run alone: the picture is the same on any machine. A run's exception is thrown again
    /// here, once every thread has stopped.
    /// </summary>
    void ForRows(int32_t rows, const std::function<void(int32_t from, int32_t to)>& draw);

    /// <summary>
    /// A plane blurred by a Gaussian of <paramref name="sigma"/> pixels, its edges held (map_lines.blurred: 3 sigmas and
    /// a pixel each way, rows then columns).
    /// </summary>
    MCPlane Blurred(const MCPlane& plane, double sigma);

    /// <summary>A plane's slope down its rows and across its columns (numpy's gradient: central inside, one-sided at the
    /// edges).</summary>
    struct MCGradient
    {
        MCPlane Down;
        MCPlane Across;
    };

    MCGradient Gradient(const MCPlane& plane);

    /// <summary>A plane at a point (pixel centres at whole numbers), bilinear, held at its edges (grid.bilinear).</summary>
    double Bilinear(const MCPlane& plane, double x, double y);

    /// <summary>A mask grown or shrunk by a pixel every way, 8-connected (map_lines.grown, shrunk).</summary>
    MCMask Grown(const MCMask& mask);
    MCMask Shrunk(const MCMask& mask);

    /// <summary>The 4-connected part of <paramref name="passable"/> reached from <paramref name="seeds"/>
    /// (map_lines.flooded).</summary>
    MCMask Flooded(const MCMask& passable, std::span<const MCCell> seeds);

    /// <summary>A mask's 8-connected parts, each its cells (map_lines.components: found row by row).</summary>
    std::vector<std::vector<MCCell>> Components(const MCMask& mask);

    /// <summary>
    /// Cells held as CPython 3 holds a set of (row, column) tuples (Objects/setobject.c, with its tuples' and ints'
    /// hashes): what it holds, and the order Python goes through it in. The tools' route runs are such sets and a run's
    /// path starts at its first cell (map_lines.chain), so the drawing keeps its runs alike: where paths tie, the same
    /// one is picked.
    /// </summary>
    class MCPythonSet
    {
    public:
        MCPythonSet();

        /// <summary>The set of <paramref name="cells"/>, added in their order (Python's set() of them).</summary>
        static MCPythonSet Of(std::span<const MCCell> cells);
        /// <summary>Python's <c>a | b</c>.</summary>
        static MCPythonSet Union(const MCPythonSet& a, const MCPythonSet& b);

        void Add(const MCCell& cell);
        [[nodiscard]] bool Contains(const MCCell& cell) const;
        [[nodiscard]] size_t Size() const { return _Used; }
        /// <summary>Its cells in Python's order (empty: none).</summary>
        [[nodiscard]] std::vector<MCCell> Cells() const;

    private:
        struct Entry
        {
            uint64_t Hash = 0;
            MCCell Cell;
            bool Used = false;
        };

        void Add(const MCCell& cell, uint64_t hash);
        void Resize(size_t least);
        void Merge(const MCPythonSet& other);

        std::vector<Entry> _Table;
        size_t _Fill = 0;
        size_t _Used = 0;
    };

    /// <summary>
    /// <paramref name="out"/> with <paramref name="colour"/> laid over it by <paramref name="share"/> (clipped to 0-1)
    /// times <paramref name="strength"/>.
    /// </summary>
    void Paint(MCImage& out, const MCRgb& colour, const MCPlane& share, double strength = 1.0);

    /// <summary>One pixel of <paramref name="out"/> with <paramref name="colour"/> laid over it by a share.</summary>
    void PaintPixel(MCImage& out, size_t index, const MCRgb& colour, double share);

    /// <summary>
    /// An 8-bit layer drawn on as Pillow's ImageDraw draws on an "L" picture in white (tools/briefing-maps draws its
    /// roads, walls, footprints and forests so, at 4x, then shrinks them): its coordinates cut to whole pixels, a pixel
    /// whole numbers at its middle, its fills from its scan-line rules (libImaging/Draw.c, Pillow 13: polygon_generic,
    /// ImagingDrawWideLine, ellipseNew, line).
    /// </summary>
    class MCLayer
    {
    public:
        MCLayer(int32_t width, int32_t height);

        /// <summary>A filled polygon (ImageDraw.polygon).</summary>
        void Polygon(std::span<const MCPoint> points);

        /// <summary>
        /// A line through <paramref name="points"/> <paramref name="width"/> pixels wide (ImageDraw.line); with
        /// <paramref name="curved"/> joints (joint="curve"), each bend's outside filled round (Pillow's pie slice, and its
        /// thin lines over the gaps beside it).
        /// </summary>
        void Line(std::span<const MCPoint> points, int32_t width, bool curved);

        /// <summary>A filled ellipse in a box (ImageDraw.ellipse).</summary>
        void Ellipse(double x0, double y0, double x1, double y1);

        /// <summary>
        /// The layer shrunk by <paramref name="factor"/> each way as Pillow's resize with its BOX filter shrinks an "L"
        /// picture (each pass rounded to a byte), as shares (0-1).
        /// </summary>
        [[nodiscard]] MCPlane Shrunk(int32_t factor) const;

        [[nodiscard]] const MCMask& Pixels() const { return _Pixels; }

    private:
        struct Edge;

        void HorizontalLine(int32_t x0, int32_t y, int32_t x1);
        void Point(int32_t x, int32_t y);
        void FillEdges(std::span<const Edge> edges);
        void WideLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t width);
        void ThinLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
        void EllipseInts(int32_t x0, int32_t y0, int32_t x1, int32_t y1);
        /// <summary>A filled slice of the ellipse in a box, from one angle to another (ImageDraw.pieslice).</summary>
        void PieSlice(double x0, double y0, double x1, double y1, double start, double end);
        /// <summary>Notes pixels <paramref name="x0"/> to <paramref name="x1"/> of row <paramref name="y"/> set.</summary>
        void Drew(int32_t x0, int32_t y, int32_t x1);

        MCMask _Pixels;
        /// <summary>
        /// Port-only: each row's first and last set pixel (an empty row's first past its last), so that
        /// <see cref="Shrunk"/> reads only the part of a row drawn on.
        /// </summary>
        std::vector<std::pair<int32_t, int32_t>> _Drawn;
    };

    /// <summary>Shape distances (tools/upscale/distance_shapes.py), negative inside, in any units.</summary>
    double CircleDistance(MCPoint p, MCPoint centre, double radius);

    /// <summary>The exact signed distance to a simple polygon (its points in order; inside by crossings).</summary>
    double PolygonDistance(MCPoint p, std::span<const MCPoint> points);

    /// <summary>The distance from <paramref name="p"/> to the segment from <paramref name="a"/> to <paramref name="b"/>
    /// (map_lines.segment_distance).</summary>
    double SegmentDistance(MCPoint p, MCPoint a, MCPoint b);

    /// <summary>NumPy's median of values (the middle two's mean when even), the values reordered.</summary>
    double Median(std::span<double> values);

    /// <summary>NumPy's percentile (linear between the nearest ranks) of values, the values reordered.</summary>
    double Percentile(std::span<double> values, double percent);

    /// <summary>Python's and NumPy's round: to the nearest whole number, halves to the even one.</summary>
    double RoundHalfEven(double value);
}
