// Port-only (terrain/MCMapPictures.h): built without the precompiled header on Windows, as the map editor builds it.

#include "terrain/MCMapPictureRaster.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <exception>
#include <limits>
#include <mutex>
#include <numbers>
#include <system_error>
#include <thread>
#include <utility>

// numpy and Pillow round each step: no fused multiply-adds, so the drawing matches theirs on every compiler.
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace MCMapPictureRaster
{
    namespace
    {
        /// <summary>map_lines.blurred's reach: this many sigmas, and a pixel.</summary>
        constexpr double BlurSigmas = 3.0;
        /// <summary>The rows ForRows gives a thread at a time: few enough that the threads end together.</summary>
        constexpr int32_t RowsARun = 8;
        /// <summary>A white pixel of a layer, and a byte's most.</summary>
        constexpr uint8_t Filled = 255;
        constexpr int32_t ByteMost = 255;
        /// <summary>Pillow's resampling's fixed point: its coefficients' bits (32 less a byte and 2 to spare).</summary>
        constexpr int32_t ResampleBits = 22;
        /// <summary>The 8 neighbours, as map_lines.NEIGHBOURS orders them (row step, column step).</summary>
        constexpr std::array<MCCell, 8> Neighbours = {
            {{-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}}};
        /// <summary>A full, half and quarter turn, in degrees (Pillow's joint and pie slice angles).</summary>
        constexpr double FullTurn = 360.0;
        constexpr double HalfTurn = 180.0;
        constexpr double QuarterTurn = 90.0;
        constexpr float FullTurnF = 360.0F;
        constexpr float HalfTurnF = 180.0F;
        constexpr float QuarterTurnF = 90.0F;
        /// <summary>CPython's math.degrees and math.radians factors.</summary>
        constexpr double RadiansToDegrees = HalfTurn / std::numbers::pi;
        constexpr double DegreesToRadians = std::numbers::pi / HalfTurn;
        /// <summary>The joints Pillow rounds: lines wider than this.</summary>
        constexpr int32_t CurvedJointsPast = 4;
        /// <summary>Past this width a rounded joint's gaps beside the line are covered by a line this wide.</summary>
        constexpr int32_t JointGapsPast = 8;
        constexpr int32_t JointGapWidth = 3;

        /// <summary>Pillow's ROUND_UP and ROUND_DOWN (libImaging/Draw.c), in the type they're given (a scan line's
        /// float, a wide line's double).</summary>
        template <typename T> int32_t RoundUp(T f)
        {
            constexpr T Half = T(0.5);
            return static_cast<int32_t>(f >= T(0) ? std::floor(f + Half) : -std::floor(std::fabs(f) + Half));
        }

        template <typename T> int32_t RoundDown(T f)
        {
            constexpr T Half = T(0.5);
            return static_cast<int32_t>(f >= T(0) ? std::ceil(f - Half) : -std::ceil(std::fabs(f) - Half));
        }

        /// <summary>
        /// ROUND_DOWN of a product as Pillow's build for this Mac computes it (arm64, by clang, which fuses a product and
        /// a sum in one expression: <c>ceil(a * b - 0.5)</c> rounded once), as the tools' pictures were drawn; std::fma
        /// rounds so on every platform.
        /// </summary>
        int32_t RoundDownProduct(double a, double b)
        {
            constexpr double Half = 0.5;
            const double f = a * b;
            return static_cast<int32_t>(f >= 0.0 ? std::ceil(std::fma(a, b, -Half)) : -std::ceil(std::fabs(f) - Half));
        }

        /// <summary>Python's int() of a coordinate: towards zero.</summary>
        int32_t Truncated(double value)
        {
            return static_cast<int32_t>(value);
        }

        /// <summary>Python's float modulo: the result has the divisor's sign.</summary>
        double FloorMod(double value, double divisor)
        {
            const double result = std::fmod(value, divisor);
            return result < 0.0 ? result + divisor : result;
        }

        /// <summary>Pillow's quarter_state: a quarter of an ellipse on a grid of step 2 (Draw.c's quarter_*).</summary>
        struct Quarter
        {
            int32_t A = 0;
            int32_t B = 0;
            int32_t Cx = 0;
            int32_t Cy = 0;
            int32_t Ex = 0;
            int32_t Ey = 0;
            int64_t A2 = 0;
            int64_t B2 = 0;
            int64_t A2B2 = 0;
            bool Finished = true;

            void Init(int32_t a, int32_t b)
            {
                if (a < 0 || b < 0)
                {
                    Finished = true;
                    return;
                }

                A = a;
                B = b;
                Cx = a;
                Cy = b % 2;
                Ex = a % 2;
                Ey = b;
                A2 = static_cast<int64_t>(a) * a;
                B2 = static_cast<int64_t>(b) * b;
                A2B2 = A2 * B2;
                Finished = false;
            }

            [[nodiscard]] int64_t Delta(int64_t x, int64_t y) const
            {
                return std::llabs(A2 * y * y + B2 * x * x - A2B2);
            }

            bool Next(int32_t& x, int32_t& y)
            {
                if (Finished)
                {
                    return false;
                }

                x = Cx;
                y = Cy;

                if (Cx == Ex && Cy == Ey)
                {
                    Finished = true;
                    return true;
                }

                int32_t nx = Cx;
                int32_t ny = Cy + 2;
                int64_t nextDelta = Delta(nx, ny);

                if (nx > 1)
                {
                    int64_t delta = Delta(Cx - 2, Cy + 2);

                    if (nextDelta > delta)
                    {
                        nx = Cx - 2;
                        ny = Cy + 2;
                        nextDelta = delta;
                    }

                    delta = Delta(Cx - 2, Cy);

                    if (nextDelta > delta)
                    {
                        nx = Cx - 2;
                        ny = Cy;
                    }
                }

                Cx = nx;
                Cy = ny;
                return true;
            }
        };

        /// <summary>Pillow's ellipse_state: a whole ellipse's rows, of a thickness (Draw.c's ellipse_*).</summary>
        struct EllipseRows
        {
            static constexpr int32_t Buffered = 4;
            Quarter Outer;
            Quarter Inner;
            int32_t Py = 0;
            int32_t Pl = 0;
            int32_t Pr = 0;
            std::array<int32_t, Buffered> Cy{};
            std::array<int32_t, Buffered> Cl{};
            std::array<int32_t, Buffered> Cr{};
            int32_t Count = 0;
            bool Finished = true;
            int32_t Leftmost = 0;

            void Init(int32_t a, int32_t b, int32_t w)
            {
                Count = 0;
                Leftmost = a % 2;
                Outer.Init(a, b);

                if (w < 1 || !Outer.Next(Pr, Py))
                {
                    Finished = true;
                    return;
                }

                Finished = false;
                Inner.Init(a - 2 * (w - 1), b - 2 * (w - 1));
                Pl = Leftmost;
            }

            void Push(int32_t l, int32_t y, int32_t r)
            {
                Cl[static_cast<size_t>(Count)] = l;
                Cy[static_cast<size_t>(Count)] = y;
                Cr[static_cast<size_t>(Count)] = r;
                ++Count;
            }

            bool Next(int32_t& x0, int32_t& y, int32_t& x1)
            {
                if (Count == 0)
                {
                    if (Finished)
                    {
                        return false;
                    }

                    const int32_t rowY = Py;
                    int32_t l = Pl;
                    const int32_t r = Pr;
                    int32_t cx = 0;
                    int32_t cy = 0;
                    bool more = false;

                    while ((more = Outer.Next(cx, cy)) && cy <= rowY)
                    {
                    }

                    if (!more)
                    {
                        Finished = true;
                    }
                    else
                    {
                        Pr = cx;
                        Py = cy;
                    }

                    while ((more = Inner.Next(cx, cy)) && cy <= rowY)
                    {
                        l = cx;
                    }

                    Pl = more ? cx : Leftmost;

                    if ((l > 0 || l < r) && rowY > 0)
                    {
                        Push(l == 0 ? 2 : l, rowY, r);
                    }

                    if (rowY > 0)
                    {
                        Push(-r, rowY, -l);
                    }

                    if (l > 0 || l < r)
                    {
                        Push(l == 0 ? 2 : l, -rowY, r);
                    }

                    Push(-r, -rowY, -l);
                }

                --Count;
                x0 = Cl[static_cast<size_t>(Count)];
                y = Cy[static_cast<size_t>(Count)];
                x1 = Cr[static_cast<size_t>(Count)];
                return true;
            }
        };

        /// <summary>
        /// Pillow's clip_node: the half-plane A x + B y + C >= 0 (CT_CLIP), or two nodes' spans joined (CT_AND, CT_OR).
        /// </summary>
        struct ClipNode
        {
            enum class MCKind : uint8_t
            {
                HalfPlane,
                And,
                Or,
            };

            MCKind Kind = MCKind::HalfPlane;
            double A = 0.0;
            double B = 0.0;
            double C = 0.0;
            int32_t Left = -1;
            int32_t Right = -1;
        };

        /// <summary>A span's start (Opens) or end (Closes) at X (Draw.c's event_list).</summary>
        struct ClipEvent
        {
            static constexpr int32_t Opens = 1;
            static constexpr int32_t Closes = -1;
            int32_t X = 0;
            int32_t Type = Opens;
        };

        using ClipEvents = std::vector<ClipEvent>;

        /// <summary>clip_tree_do_clip: the spans of the row from x0 to x1 at y that the tree's node keeps, in x's
        /// order (no node: the whole row).</summary>
        ClipEvents Clipped(std::span<const ClipNode> nodes, int32_t node, int32_t x0, int32_t y, int32_t x1)
        {
            if (node < 0)
            {
                return {{x0, ClipEvent::Opens}, {x1, ClipEvent::Closes}};
            }

            const ClipNode& clip = nodes[static_cast<size_t>(node)];

            if (clip.Kind == ClipNode::MCKind::HalfPlane)
            {
                constexpr double Eps = 1e-9;
                // Each product fused with the sum after it, as Pillow's build for this Mac computes them (see
                // RoundDownProduct).
                const double rowValue = std::fma(clip.B, y, clip.C);
                const double rowProduct = clip.B * y;

                if (std::fabs(clip.A) < Eps)
                {
                    if (rowValue < -Eps)
                    {
                        x0 = 1;
                        x1 = 0;
                    }
                }
                else
                {
                    const double crossing = -rowValue / clip.A;

                    if (std::fma(clip.A, x0, rowProduct) + clip.C < Eps)
                    {
                        x0 = static_cast<int32_t>(std::lround(std::fmax(x0, crossing)));
                    }

                    if (std::fma(clip.A, x1, rowProduct) + clip.C < Eps)
                    {
                        x1 = static_cast<int32_t>(std::lround(std::fmin(x1, crossing)));
                    }
                }

                return x0 <= x1 ? ClipEvents{{x0, ClipEvent::Opens}, {x1, ClipEvent::Closes}} : ClipEvents{};
            }

            const ClipEvents left = Clipped(nodes, clip.Left, x0, y, x1);
            const ClipEvents right = Clipped(nodes, clip.Right, x0, y, x1);
            ClipEvents kept;
            int32_t inLeft = 0;
            int32_t inRight = 0;
            size_t l = 0;
            size_t r = 0;

            while (l < left.size() || r < right.size())
            {
                ClipEvent event;

                if (r == right.size() ||
                    (l < left.size() &&
                     (left[l].X < right[r].X || (left[l].X == right[r].X && left[l].Type > right[r].Type))))
                {
                    event = left[l++];
                    inLeft += event.Type;
                }
                else
                {
                    event = right[r++];
                    inRight += event.Type;
                }

                const bool open = !kept.empty() && kept.back().Type == ClipEvent::Opens;
                const bool opens = event.Type == ClipEvent::Opens;
                const bool keep = clip.Kind == ClipNode::MCKind::Or ? (opens ? !open : inLeft == 0 && inRight == 0)
                                                                    : (opens ? !open && inLeft > 0 && inRight > 0
                                                                             : open && (inLeft == 0 || inRight == 0));

                if (keep)
                {
                    kept.push_back(event);
                }
            }

            return kept;
        }

        /// <summary>normalize_angles, in its float and double steps: 0 <= start < 360, start <= end <= start + 360.</summary>
        std::pair<float, float> NormalizedAngles(float start, float end)
        {
            if (end - start >= FullTurnF)
            {
                return {0.0F, FullTurnF};
            }

            const double from = start < 0.0F ? FullTurn - std::fmod(-static_cast<double>(start), FullTurn) : start;
            start = static_cast<float>(std::fmod(from, FullTurn));
            const double sweep = end < start ? FullTurn - std::fmod(static_cast<double>(start - end), FullTurn)
                                             : static_cast<double>(end - start);
            end = static_cast<float>(start + std::fmod(sweep, FullTurn));
            return {start, end};
        }

        /// <summary>ImageDraw.line's coord_at_angle: the point a joint's edge reaches at the angle.</summary>
        MCPoint JointEdgeAt(const MCPoint& point, double angle, int32_t width)
        {
            const double turned = (angle - QuarterTurn) * DegreesToRadians;
            const double distance = width / 2.0 - 1.0;
            const auto step = [](double d) { return d > 0.0 ? std::floor(d) : std::ceil(d); };
            return {point.X + step(distance * std::cos(turned)), point.Y + step(distance * std::sin(turned))};
        }
    }

    double Smoothstep(double e0, double e1, double x)
    {
        const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    }

    double EdgeAtHalf(double soft, double width)
    {
        constexpr double Half = 0.5;
        return Smoothstep(Half - width, Half + width, soft);
    }

    void ForRows(int32_t rows, const std::function<void(int32_t from, int32_t to)>& draw)
    {
        const int32_t runs = (std::max(rows, 0) + RowsARun - 1) / RowsARun;
        std::atomic<int32_t> next = 0;
        std::mutex failing;
        std::exception_ptr failed;
        const auto work = [&]
        {
            try
            {
                for (int32_t run = next++; run < runs; run = next++)
                {
                    draw(run * RowsARun, std::min(rows, (run + 1) * RowsARun));
                }
            }
            catch (...)
            {
                const std::scoped_lock lock(failing);

                if (!failed)
                {
                    failed = std::current_exception();
                }

                next = runs;
            }
        };

        {
            const auto cores = static_cast<int32_t>(std::max(std::thread::hardware_concurrency(), 1u));
            std::vector<std::jthread> helpers;

            for (int32_t helper = 1; helper < std::min(cores, runs); ++helper)
            {
                try
                {
                    helpers.emplace_back(work);
                }
                catch (const std::system_error&)
                {
                    // No more threads: the ones started and this one take every run.
                    break;
                }
            }

            work();
        }

        if (failed)
        {
            std::rethrow_exception(failed);
        }
    }

    MCPlane Blurred(const MCPlane& plane, double sigma)
    {
        const int32_t radius = static_cast<int32_t>(BlurSigmas * sigma) + 1;
        std::vector<double> kernel(static_cast<size_t>(2 * radius + 1));
        double total = 0.0;

        for (int32_t k = -radius; k <= radius; ++k)
        {
            const double at = static_cast<double>(k) / sigma;
            kernel[static_cast<size_t>(k + radius)] = std::exp(-0.5 * at * at);
            total += kernel[static_cast<size_t>(k + radius)];
        }

        for (double& weight : kernel)
        {
            weight /= total;
        }

        const int32_t width = plane.Width;
        const int32_t height = plane.Height;
        const auto row = [](MCPlane& grid, int32_t y) { return grid.Values.data() + grid.Index(0, y); };
        MCPlane across(width, height);

        // Port: each pass adds a whole row's taps, a tap at a time, where the original added each pixel's taps in turn:
        // the same sums, in the same order (each pixel's taps from the kernel's start), read along rows, and the rows
        // on threads (ForRows).
        ForRows(height,
                [&](int32_t from, int32_t to)
                {
                    // A row with its end pixels held past its edges, as each pixel's tap reads them.
                    std::vector<double> held(static_cast<size_t>(width + 2 * radius));

                    for (int32_t y = from; y < to; ++y)
                    {
                        for (int32_t i = 0; i < width + 2 * radius; ++i)
                        {
                            held[static_cast<size_t>(i)] = plane.At(std::clamp(i - radius, 0, width - 1), y);
                        }

                        double* const sums = row(across, y);

                        for (size_t tap = 0; tap < kernel.size(); ++tap)
                        {
                            const double weight = kernel[tap];
                            const double* const reads = held.data() + tap;

                            for (int32_t x = 0; x < width; ++x)
                            {
                                sums[x] += weight * reads[x];
                            }
                        }
                    }
                });

        MCPlane out(width, height);
        ForRows(height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        double* const sums = row(out, y);

                        for (int32_t k = -radius; k <= radius; ++k)
                        {
                            const double weight = kernel[static_cast<size_t>(k + radius)];
                            const double* const reads = row(across, std::clamp(y + k, 0, height - 1));

                            for (int32_t x = 0; x < width; ++x)
                            {
                                sums[x] += weight * reads[x];
                            }
                        }
                    }
                });

        return out;
    }

    MCGradient Gradient(const MCPlane& plane)
    {
        const int32_t width = plane.Width;
        const int32_t height = plane.Height;
        MCGradient out{MCPlane(width, height), MCPlane(width, height)};

        // Port: the rows on threads.
        ForRows(height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        for (int32_t x = 0; x < width; ++x)
                        {
                            double down = 0.0;
                            double across = 0.0;

                            if (height > 1)
                            {
                                down = y == 0            ? plane.At(x, 1) - plane.At(x, 0)
                                       : y == height - 1 ? plane.At(x, y) - plane.At(x, y - 1)
                                                         : (plane.At(x, y + 1) - plane.At(x, y - 1)) / 2.0;
                            }

                            if (width > 1)
                            {
                                across = x == 0           ? plane.At(1, y) - plane.At(0, y)
                                         : x == width - 1 ? plane.At(x, y) - plane.At(x - 1, y)
                                                          : (plane.At(x + 1, y) - plane.At(x - 1, y)) / 2.0;
                            }

                            out.Down.At(x, y) = down;
                            out.Across.At(x, y) = across;
                        }
                    }
                });

        return out;
    }

    double Bilinear(const MCPlane& plane, double x, double y)
    {
        x = std::clamp(x, 0.0, static_cast<double>(plane.Width - 1));
        y = std::clamp(y, 0.0, static_cast<double>(plane.Height - 1));
        const auto x0 = static_cast<int32_t>(std::floor(x));
        const auto y0 = static_cast<int32_t>(std::floor(y));
        const int32_t x1 = std::min(x0 + 1, plane.Width - 1);
        const int32_t y1 = std::min(y0 + 1, plane.Height - 1);
        const double fx = x - x0;
        const double fy = y - y0;
        const double top = plane.At(x0, y0) * (1.0 - fx) + plane.At(x1, y0) * fx;
        const double bottom = plane.At(x0, y1) * (1.0 - fx) + plane.At(x1, y1) * fx;
        return top * (1.0 - fy) + bottom * fy;
    }

    namespace
    {
        /// <summary>A mask with each pixel's neighbours folded in: any set (grown) or all set (shrunk); past the edges,
        /// unset (map_lines.shifted brings in empty pixels).</summary>
        MCMask Neighboured(const MCMask& mask, bool grow)
        {
            MCMask out = mask;

            for (int32_t y = 0; y < mask.Height; ++y)
            {
                for (int32_t x = 0; x < mask.Width; ++x)
                {
                    for (const MCCell& step : Neighbours)
                    {
                        const int32_t nx = x - step.Column;
                        const int32_t ny = y - step.Row;
                        const bool set = mask.Inside(nx, ny) && mask.At(nx, ny) != 0;

                        if (grow && set)
                        {
                            out.At(x, y) = 1;
                            break;
                        }

                        if (!grow && !set)
                        {
                            out.At(x, y) = 0;
                            break;
                        }
                    }
                }
            }

            return out;
        }
    }

    MCMask Grown(const MCMask& mask)
    {
        return Neighboured(mask, true);
    }

    MCMask Shrunk(const MCMask& mask)
    {
        return Neighboured(mask, false);
    }

    MCMask Flooded(const MCMask& passable, std::span<const MCCell> seeds)
    {
        MCMask out(passable.Width, passable.Height);
        std::vector<MCCell> stack;

        for (const MCCell& seed : seeds)
        {
            if (passable.Inside(seed.Column, seed.Row) && passable.At(seed.Column, seed.Row) != 0)
            {
                out.At(seed.Column, seed.Row) = 1;
                stack.push_back(seed);
            }
        }

        constexpr std::array<MCCell, 4> Sides = {{{-1, 0}, {1, 0}, {0, -1}, {0, 1}}};

        while (!stack.empty())
        {
            const MCCell at = stack.back();
            stack.pop_back();

            for (const MCCell& step : Sides)
            {
                const int32_t row = at.Row + step.Row;
                const int32_t column = at.Column + step.Column;

                if (passable.Inside(column, row) && passable.At(column, row) != 0 && out.At(column, row) == 0)
                {
                    out.At(column, row) = 1;
                    stack.push_back({row, column});
                }
            }
        }

        return out;
    }

    std::vector<std::vector<MCCell>> Components(const MCMask& mask)
    {
        MCMask seen(mask.Width, mask.Height);
        std::vector<std::vector<MCCell>> out;
        std::vector<MCCell> stack;

        for (int32_t y = 0; y < mask.Height; ++y)
        {
            for (int32_t x = 0; x < mask.Width; ++x)
            {
                if (mask.At(x, y) == 0 || seen.At(x, y) != 0)
                {
                    continue;
                }

                std::vector<MCCell> part;
                stack.push_back({y, x});
                seen.At(x, y) = 1;

                while (!stack.empty())
                {
                    const MCCell at = stack.back();
                    stack.pop_back();
                    part.push_back(at);

                    for (const MCCell& step : Neighbours)
                    {
                        const int32_t row = at.Row + step.Row;
                        const int32_t column = at.Column + step.Column;

                        if (mask.Inside(column, row) && mask.At(column, row) != 0 && seen.At(column, row) == 0)
                        {
                            seen.At(column, row) = 1;
                            stack.push_back({row, column});
                        }
                    }
                }

                out.push_back(std::move(part));
            }
        }

        return out;
    }

    namespace
    {
        /// <summary>CPython's set table: its least size, the slots looked at past a slot before jumping, the hash's
        /// bits taken into each jump, and a set past which it grows by 2 rather than 4.</summary>
        constexpr size_t SetLeastSize = 8;
        constexpr size_t LinearProbes = 9;
        constexpr int32_t PerturbShift = 5;
        constexpr size_t LargeSet = 50000;
        constexpr size_t SetFullFifths = 3;
        constexpr size_t Fifths = 5;
        constexpr size_t JumpFactor = 5;
        constexpr size_t SetGrowth = 4;
        constexpr size_t LargeSetGrowth = 2;

        /// <summary>Python's hash of the tuple (row, column) (tuplehash, xxHash's lanes; an int's hash itself, -1's -2).</summary>
        uint64_t PythonHash(const MCCell& cell)
        {
            constexpr uint64_t Prime1 = 11400714785074694791ull;
            constexpr uint64_t Prime2 = 14029467366897019727ull;
            constexpr uint64_t Prime5 = 2870177450012600261ull;
            constexpr uint64_t LengthMangle = 3527539ull;
            constexpr uint64_t Items = 2;
            constexpr int32_t Rotate = 31;
            constexpr uint64_t Unhashable = ~uint64_t{0};
            constexpr uint64_t InsteadOfUnhashable = 1546275796ull;
            uint64_t acc = Prime5;

            for (const int32_t item : {cell.Row, cell.Column})
            {
                const int64_t hash = item == -1 ? -2 : item;
                acc += static_cast<uint64_t>(hash) * Prime2;
                acc = std::rotl(acc, Rotate);
                acc *= Prime1;
            }

            acc += Items ^ (Prime5 ^ LengthMangle);
            return acc == Unhashable ? InsteadOfUnhashable : acc;
        }

        /// <summary>set_insert_clean: a cell put in the first free slot of its probe, in a table with no dummies.</summary>
        template <typename Entry> void InsertClean(std::vector<Entry>& table, uint64_t hash, const MCCell& cell)
        {
            const size_t mask = table.size() - 1;
            uint64_t perturb = hash;
            size_t i = hash & mask;

            while (true)
            {
                const size_t probes = i + LinearProbes <= mask ? LinearProbes : 0;

                for (size_t j = i; j <= i + probes; ++j)
                {
                    if (!table[j].Used)
                    {
                        table[j] = {hash, cell, true};
                        return;
                    }
                }

                perturb >>= PerturbShift;
                i = (i * JumpFactor + 1 + perturb) & mask;
            }
        }
    }

    MCPythonSet::MCPythonSet() : _Table(SetLeastSize)
    {
    }

    MCPythonSet MCPythonSet::Of(std::span<const MCCell> cells)
    {
        MCPythonSet out;

        for (const MCCell& cell : cells)
        {
            out.Add(cell);
        }

        return out;
    }

    MCPythonSet MCPythonSet::Union(const MCPythonSet& a, const MCPythonSet& b)
    {
        // set_or: a copied (a merge into an empty set), then b merged.
        MCPythonSet out;
        out.Merge(a);
        out.Merge(b);
        return out;
    }

    void MCPythonSet::Add(const MCCell& cell)
    {
        Add(cell, PythonHash(cell));
    }

    void MCPythonSet::Add(const MCCell& cell, uint64_t hash)
    {
        // set_add_entry: the slots from the hash's on, a few at a time, then a jump by the hash's next bits.
        const size_t mask = _Table.size() - 1;
        uint64_t perturb = hash;
        size_t i = hash & mask;

        while (true)
        {
            const size_t probes = i + LinearProbes <= mask ? LinearProbes : 0;

            for (size_t j = i; j <= i + probes; ++j)
            {
                Entry& entry = _Table[j];

                if (!entry.Used)
                {
                    entry = {hash, cell, true};
                    ++_Fill;
                    ++_Used;

                    if (_Fill * Fifths >= mask * SetFullFifths)
                    {
                        Resize(_Used > LargeSet ? _Used * LargeSetGrowth : _Used * SetGrowth);
                    }

                    return;
                }

                if (entry.Hash == hash && entry.Cell == cell)
                {
                    return;
                }
            }

            perturb >>= PerturbShift;
            i = (i * JumpFactor + 1 + perturb) & mask;
        }
    }

    bool MCPythonSet::Contains(const MCCell& cell) const
    {
        const uint64_t hash = PythonHash(cell);
        const size_t mask = _Table.size() - 1;
        uint64_t perturb = hash;
        size_t i = hash & mask;

        while (true)
        {
            const size_t probes = i + LinearProbes <= mask ? LinearProbes : 0;

            for (size_t j = i; j <= i + probes; ++j)
            {
                if (!_Table[j].Used)
                {
                    return false;
                }

                if (_Table[j].Hash == hash && _Table[j].Cell == cell)
                {
                    return true;
                }
            }

            perturb >>= PerturbShift;
            i = (i * JumpFactor + 1 + perturb) & mask;
        }
    }

    std::vector<MCCell> MCPythonSet::Cells() const
    {
        std::vector<MCCell> out;
        out.reserve(_Used);

        for (const Entry& entry : _Table)
        {
            if (entry.Used)
            {
                out.push_back(entry.Cell);
            }
        }

        return out;
    }

    void MCPythonSet::Resize(size_t least)
    {
        // set_table_resize: the least power of two past `least`, the cells put again in the old table's order.
        size_t size = SetLeastSize;

        while (size <= least)
        {
            size <<= 1;
        }

        std::vector<Entry> old = std::exchange(_Table, std::vector<Entry>(size));

        for (const Entry& entry : old)
        {
            if (entry.Used)
            {
                InsertClean(_Table, entry.Hash, entry.Cell);
            }
        }

        _Fill = _Used;
    }

    void MCPythonSet::Merge(const MCPythonSet& other)
    {
        // set_merge: grown once for the lot; an empty set takes the other's table as it is (the same size) or its
        // cells in its order; otherwise each added.
        if (&other == this || other._Used == 0)
        {
            return;
        }

        if ((_Fill + other._Used) * Fifths >= (_Table.size() - 1) * SetFullFifths)
        {
            Resize((_Used + other._Used) * LargeSetGrowth);
        }

        if (_Fill == 0 && _Table.size() == other._Table.size())
        {
            _Table = other._Table;
            _Fill = other._Fill;
            _Used = other._Used;
            return;
        }

        if (_Fill == 0)
        {
            for (const Entry& entry : other._Table)
            {
                if (entry.Used)
                {
                    InsertClean(_Table, entry.Hash, entry.Cell);
                }
            }

            _Fill = other._Used;
            _Used = other._Used;
            return;
        }

        for (const Entry& entry : other._Table)
        {
            if (entry.Used)
            {
                Add(entry.Cell, entry.Hash);
            }
        }
    }

    void PaintPixel(MCImage& out, size_t index, const MCRgb& colour, double share)
    {
        share = std::clamp(share, 0.0, 1.0);

        for (size_t c = 0; c < colour.size(); ++c)
        {
            out.Rgb[index + c] = out.Rgb[index + c] * (1.0 - share) + colour[c] * share;
        }
    }

    void Paint(MCImage& out, const MCRgb& colour, const MCPlane& share, double strength)
    {
        for (size_t i = 0; i < share.Values.size(); ++i)
        {
            PaintPixel(out, i * 3, colour, std::clamp(share.Values[i], 0.0, 1.0) * strength);
        }
    }

    struct MCLayer::Edge
    {
        int32_t D = 0;
        int32_t X0 = 0;
        int32_t Y0 = 0;
        int32_t XMin = 0;
        int32_t YMin = 0;
        int32_t XMax = 0;
        int32_t YMax = 0;
        float Dx = 0.0f;

        Edge(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
            : X0(x0)
            , Y0(y0)
            , XMin(std::min(x0, x1))
            , YMin(std::min(y0, y1))
            , XMax(std::max(x0, x1))
            , YMax(std::max(y0, y1))
        {
            if (y0 != y1)
            {
                Dx = static_cast<float>(x1 - x0) / static_cast<float>(y1 - y0);
                D = y0 == YMin ? 1 : -1;
            }
        }

        /// <summary>
        /// Where it crosses row <paramref name="y"/> (polygon_generic's <c>(y - y0) * dx + x0</c>), fused as Pillow's
        /// build for this Mac computes it (RoundDownProduct): a crossing at a pixel's half then falls on the side it does
        /// in the tools' pictures.
        /// </summary>
        [[nodiscard]] float CrossingAt(int32_t y) const
        {
            return std::fma(static_cast<float>(y - Y0), Dx, static_cast<float>(X0));
        }
    };

    MCLayer::MCLayer(int32_t width, int32_t height)
        : _Pixels(width, height), _Drawn(static_cast<size_t>(std::max(height, 0)), {width, -1})
    {
    }

    void MCLayer::Drew(int32_t x0, int32_t y, int32_t x1)
    {
        auto& [first, last] = _Drawn[static_cast<size_t>(y)];
        first = std::min(first, x0);
        last = std::max(last, x1);
    }

    void MCLayer::HorizontalLine(int32_t x0, int32_t y, int32_t x1)
    {
        // hline8's clipping.
        if (y < 0 || y >= _Pixels.Height || x0 >= _Pixels.Width || x1 < 0)
        {
            return;
        }

        x0 = std::max(x0, 0);
        x1 = std::min(x1, _Pixels.Width - 1);

        if (x0 <= x1)
        {
            std::fill_n(_Pixels.Values.begin() + static_cast<ptrdiff_t>(_Pixels.Index(x0, y)), x1 - x0 + 1, Filled);
            Drew(x0, y, x1);
        }
    }

    void MCLayer::Point(int32_t x, int32_t y)
    {
        if (_Pixels.Inside(x, y))
        {
            _Pixels.At(x, y) = Filled;
            Drew(x, y, x);
        }
    }

    void MCLayer::FillEdges(std::span<const Edge> edges)
    {
        // polygon_generic, for a picture without alpha.
        if (edges.empty())
        {
            return;
        }

        int32_t ymin = _Pixels.Height - 1;
        int32_t ymax = 0;
        std::vector<const Edge*> table;

        for (const Edge& edge : edges)
        {
            ymin = std::min(ymin, edge.YMin);
            ymax = std::max(ymax, edge.YMax);

            if (edge.YMin == edge.YMax)
            {
                HorizontalLine(edge.XMin, edge.YMin, edge.XMax);
                continue;
            }

            table.push_back(&edge);
        }

        ymin = std::max(ymin, 0);
        ymax = std::min(ymax, _Pixels.Height);
        std::vector<float> xx(table.size() * 2);

        for (; ymin <= ymax; ++ymin)
        {
            size_t j = 0;

            for (size_t i = 0; i < table.size(); ++i)
            {
                const Edge& current = *table[i];

                if (ymin < current.YMin || ymin > current.YMax)
                {
                    continue;
                }

                xx[j++] = current.CrossingAt(ymin);

                if (ymin == current.YMax && ymin < ymax)
                {
                    // Needed to draw consistent polygons.
                    xx[j] = xx[j - 1];
                    j++;
                }
                else if ((ymin == current.YMin || ymin == current.YMax) && current.Dx != 0.0f)
                {
                    // Connect discontiguous corners.
                    for (size_t k = 0; k < i; ++k)
                    {
                        const Edge& other = *table[k];

                        if ((ymin != other.YMin && ymin != other.YMax) || other.Dx == 0.0f)
                        {
                            continue;
                        }

                        if (std::round(xx[j - 1]) != std::round(other.CrossingAt(ymin)))
                        {
                            continue;
                        }

                        const int32_t offset = ymin == current.YMax ? -1 : 1;
                        const float adjacent = current.CrossingAt(ymin + offset);

                        if (ymin + offset >= other.YMin && ymin + offset <= other.YMax)
                        {
                            const float otherAdjacent = other.CrossingAt(ymin + offset);

                            if (xx[j - 1] > adjacent + 1 && xx[j - 1] > otherAdjacent + 1)
                            {
                                xx[j - 1] = std::round(std::fmax(adjacent, otherAdjacent)) + 1;
                            }
                            else if (xx[j - 1] < adjacent - 1 && xx[j - 1] < otherAdjacent - 1)
                            {
                                xx[j - 1] = std::round(std::fmin(adjacent, otherAdjacent)) - 1;
                            }

                            break;
                        }
                    }
                }
            }

            std::sort(xx.begin(), xx.begin() + static_cast<ptrdiff_t>(j));

            for (size_t i = 1; i < j; i += 2)
            {
                HorizontalLine(RoundUp(xx[i - 1]), ymin, RoundDown(xx[i]));
            }
        }
    }

    void MCLayer::Polygon(std::span<const MCPoint> points)
    {
        // ImagingDrawPolygon's fill, its points cut to whole pixels (_draw_polygon).
        if (points.empty())
        {
            return;
        }

        std::vector<std::array<int32_t, 2>> xy;
        xy.reserve(points.size());

        for (const MCPoint& point : points)
        {
            xy.push_back({Truncated(point.X), Truncated(point.Y)});
        }

        std::vector<Edge> edges;
        edges.reserve(xy.size());
        size_t i = 0;

        for (; i + 1 < xy.size(); ++i)
        {
            const auto [x0, y0] = xy[i];
            const auto [x1, y1] = xy[i + 1];

            if (y0 == y1 && i != 0 && y0 == xy[i - 1][1] && !edges.empty())
            {
                // A horizontal line straight after another, the same way: one edge.
                Edge& last = edges.back();

                if (x1 > x0 && x0 > xy[i - 1][0])
                {
                    last.XMax = x1;
                    continue;
                }

                if (x1 < x0 && x0 < xy[i - 1][0])
                {
                    last.XMin = x1;
                    continue;
                }
            }

            edges.emplace_back(x0, y0, x1, y1);
        }

        if (xy[i] != xy[0])
        {
            edges.emplace_back(xy[i][0], xy[i][1], xy[0][0], xy[0][1]);
        }

        FillEdges(edges);
    }

    void MCLayer::WideLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t width)
    {
        const int32_t dx = x1 - x0;
        const int32_t dy = y1 - y0;

        if (dx == 0 && dy == 0)
        {
            Point(x0, y0);
            return;
        }

        const double big = std::hypot(static_cast<double>(dx), static_cast<double>(dy));
        const double small = (width - 1) / 2.0;
        const double ratioMax = RoundUp(small) / big;
        const double ratioMin = RoundDown(small) / big;
        const int32_t dxmin = RoundDownProduct(ratioMin, dy);
        const int32_t dxmax = RoundDownProduct(ratioMax, dy);
        const int32_t dymin = RoundDownProduct(ratioMin, dx);
        const int32_t dymax = RoundDownProduct(ratioMax, dx);
        const std::array<std::array<int32_t, 2>, 4> vertices = {
            {{x0 - dxmin, y0 + dymax}, {x1 - dxmin, y1 + dymax}, {x1 + dxmax, y1 - dymin}, {x0 + dxmax, y0 - dymin}}};
        std::vector<Edge> edges;

        for (size_t i = 0; i < vertices.size(); ++i)
        {
            const auto& from = vertices[i];
            const auto& to = vertices[(i + 1) % vertices.size()];
            edges.emplace_back(from[0], from[1], to[0], to[1]);
        }

        FillEdges(edges);
    }

    void MCLayer::ThinLine(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
    {
        // Draw.c's line: Bresenham, its last point left to the caller.
        int32_t dy = y1 - y0;
        int32_t ys = 1;

        if (dy < 0)
        {
            dy = -dy;
            ys = -1;
        }
        else if (dy == 0)
        {
            if (x1 > x0)
            {
                HorizontalLine(x0, y0, x1 - 1);
            }
            else if (x0 > x1)
            {
                HorizontalLine(x1 + 1, y0, x0);
            }

            return;
        }

        int32_t dx = x1 - x0;
        int32_t xs = 1;

        if (dx < 0)
        {
            dx = -dx;
            xs = -1;
        }

        if (dx == 0)
        {
            for (int32_t i = 0; i < dy; ++i)
            {
                Point(x0, y0);
                y0 += ys;
            }
        }
        else if (dx > dy)
        {
            const int32_t n = dx;
            dy += dy;
            int32_t e = dy - dx;
            dx += dx;

            for (int32_t i = 0; i < n; ++i)
            {
                Point(x0, y0);

                if (e >= 0)
                {
                    y0 += ys;
                    e -= dx;
                }

                e += dy;
                x0 += xs;
            }
        }
        else
        {
            const int32_t n = dy;
            dx += dx;
            int32_t e = dx - dy;
            dy += dy;

            for (int32_t i = 0; i < n; ++i)
            {
                Point(x0, y0);

                if (e >= 0)
                {
                    x0 += xs;
                    e -= dy;
                }

                e += dx;
                y0 += ys;
            }
        }
    }

    void MCLayer::Line(std::span<const MCPoint> points, int32_t width, bool curved)
    {
        if (points.empty())
        {
            return;
        }

        // _draw_lines: each piece, its ends cut to whole pixels.
        for (size_t i = 0; i + 1 < points.size(); ++i)
        {
            const int32_t x0 = Truncated(points[i].X);
            const int32_t y0 = Truncated(points[i].Y);
            const int32_t x1 = Truncated(points[i + 1].X);
            const int32_t y1 = Truncated(points[i + 1].Y);

            if (width == 1)
            {
                ThinLine(x0, y0, x1, y1);
            }
            else
            {
                WideLine(x0, y0, x1, y1, width);
            }
        }

        if (width == 1 && points.size() > 1)
        {
            Point(Truncated(points.back().X), Truncated(points.back().Y));
        }

        if (!curved || width <= CurvedJointsPast)
        {
            return;
        }

        // ImageDraw.line's curved joints: at each bend, the slice of the disc (width / 2 - 1) round it on the bend's
        // outside, and past JointGapsPast a thin line on its edges.
        const auto angle = [](const MCPoint& start, const MCPoint& end)
        { return FloorMod(std::atan2(end.X - start.X, start.Y - end.Y) * RadiansToDegrees, FullTurn); };
        const double half = width / 2.0;

        for (size_t i = 1; i + 1 < points.size(); ++i)
        {
            const MCPoint& point = points[i];
            const double before = angle(points[i - 1], point);
            const double after = angle(point, points[i + 1]);

            if (before == after)
            {
                continue;
            }

            const bool flipped =
                (after > before && after - HalfTurn > before) || (after < before && after + HalfTurn > before);
            const double start = flipped ? after + QuarterTurn : before - QuarterTurn;
            const double end = flipped ? before + QuarterTurn : after - QuarterTurn;
            PieSlice(point.X - half + 1.0, point.Y - half + 1.0, point.X + half - 1.0, point.Y + half - 1.0,
                     start - QuarterTurn, end - QuarterTurn);

            if (width > JointGapsPast)
            {
                const double side = flipped ? QuarterTurn : -QuarterTurn;
                const std::array<MCPoint, 3> gap = {JointEdgeAt(point, before + side, width), point,
                                                    JointEdgeAt(point, after + side, width)};
                Line(gap, JointGapWidth, false);
            }
        }
    }

    void MCLayer::PieSlice(double x0, double y0, double x1, double y1, double start, double end)
    {
        // _draw_pieslice's whole-pixel corners and float angles; ImagingDrawPieslice, filled.
        const int32_t left = Truncated(x0);
        const int32_t top = Truncated(y0);
        const int32_t right = Truncated(x1);
        const int32_t bottom = Truncated(y1);
        const auto [from, to] = NormalizedAngles(static_cast<float>(start), static_cast<float>(end));

        if (from + FullTurnF == to)
        {
            EllipseInts(left, top, right, bottom);
            return;
        }

        const int32_t a = right - left;
        const int32_t b = bottom - top;

        if (from == to || a < 0 || b < 0)
        {
            return;
        }

        // pie_init: the slice's two sides, and a third across its middle for a slice under a quarter turn.
        const double xl = a * std::cos(from * std::numbers::pi / HalfTurn);
        const double xr = a * std::cos(to * std::numbers::pi / HalfTurn);
        const double yl = b * std::sin(from * std::numbers::pi / HalfTurn);
        const double yr = b * std::sin(to * std::numbers::pi / HalfTurn);
        const bool narrow = to - from < HalfTurnF;
        const bool spiky = to - from < QuarterTurnF;
        constexpr int32_t LeftSide = 0;
        constexpr int32_t RightSide = 1;
        constexpr int32_t Sides = 2;
        constexpr int32_t Middle = 3;
        constexpr int32_t SpikeCut = 4;
        const std::array<ClipNode, 5> nodes = {{
            {ClipNode::MCKind::HalfPlane, -yl, xl, 0.0},
            {ClipNode::MCKind::HalfPlane, yr, -xr, 0.0},
            {narrow ? ClipNode::MCKind::And : ClipNode::MCKind::Or, 0.0, 0.0, 0.0, LeftSide, RightSide},
            {ClipNode::MCKind::HalfPlane, (xl + xr) / 2.0, (yl + yr) / 2.0, 0.0},
            {ClipNode::MCKind::And, 0.0, 0.0, 0.0, Sides, Middle},
        }};
        const int32_t root = spiky ? SpikeCut : Sides;
        // clipEllipseNew: the filled ellipse's rows, each cut to the slice.
        EllipseRows rows;
        rows.Init(a, b, a + b);
        int32_t rowLeft = 0;
        int32_t y = 0;
        int32_t rowRight = 0;

        while (rows.Next(rowLeft, y, rowRight))
        {
            const ClipEvents spans = Clipped(nodes, root, rowLeft, y, rowRight);

            for (size_t i = 0; i + 1 < spans.size(); i += 2)
            {
                HorizontalLine(left + (spans[i].X + a) / 2, top + (y + b) / 2, left + (spans[i + 1].X + a) / 2);
            }
        }
    }

    void MCLayer::EllipseInts(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
    {
        // ellipseNew, filled.
        const int32_t a = x1 - x0;
        const int32_t b = y1 - y0;

        if (a < 0 || b < 0)
        {
            return;
        }

        EllipseRows rows;
        rows.Init(a, b, a + b);
        int32_t left = 0;
        int32_t y = 0;
        int32_t right = 0;

        while (rows.Next(left, y, right))
        {
            HorizontalLine(x0 + (left + a) / 2, y0 + (y + b) / 2, x0 + (right + a) / 2);
        }
    }

    void MCLayer::Ellipse(double x0, double y0, double x1, double y1)
    {
        EllipseInts(Truncated(x0), Truncated(y0), Truncated(x1), Truncated(y1));
    }

    MCPlane MCLayer::Shrunk(int32_t factor) const
    {
        const int32_t width = _Pixels.Width / factor;
        const int32_t height = _Pixels.Height / factor;
        const auto weight = static_cast<int64_t>(0.5 + (1.0 / factor) * static_cast<double>(1 << ResampleBits));
        const int64_t half = int64_t{1} << (ResampleBits - 1);
        const auto pass = [&](int64_t sum)
        { return std::clamp<int64_t>((half + sum * weight) >> ResampleBits, 0, ByteMost); };
        // Across first, then down, each rounded to a byte (ImagingResampleInner). Port: the rows on threads, and each
        // row only from its first set pixel's column to its last's (_Drawn): an empty stretch sums to 0, which rounds
        // to 0, the value the grids start with.
        MCGrid<int32_t> across(width, _Pixels.Height);
        std::vector<std::pair<int32_t, int32_t>> drawn(static_cast<size_t>(_Pixels.Height), {width, 0});
        ForRows(_Pixels.Height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        const auto [first, last] = _Drawn[static_cast<size_t>(y)];

                        if (first > last || first >= width * factor)
                        {
                            continue;
                        }

                        auto& [left, right] = drawn[static_cast<size_t>(y)];
                        left = first / factor;
                        right = std::min(width, last / factor + 1);

                        for (int32_t x = left; x < right; ++x)
                        {
                            int64_t sum = 0;

                            for (int32_t k = 0; k < factor; ++k)
                            {
                                sum += _Pixels.At(x * factor + k, y);
                            }

                            across.At(x, y) = static_cast<int32_t>(pass(sum));
                        }
                    }
                });

        MCPlane out(width, height);
        ForRows(height,
                [&](int32_t from, int32_t to)
                {
                    for (int32_t y = from; y < to; ++y)
                    {
                        int32_t left = width;
                        int32_t right = 0;

                        for (int32_t k = 0; k < factor; ++k)
                        {
                            left = std::min(left, drawn[static_cast<size_t>(y * factor + k)].first);
                            right = std::max(right, drawn[static_cast<size_t>(y * factor + k)].second);
                        }

                        for (int32_t x = left; x < right; ++x)
                        {
                            int64_t sum = 0;

                            for (int32_t k = 0; k < factor; ++k)
                            {
                                sum += across.At(x, y * factor + k);
                            }

                            // As numpy reads the shrunk layer: float32 shares.
                            out.At(x, y) = static_cast<float>(pass(sum)) / static_cast<float>(ByteMost);
                        }
                    }
                });

        return out;
    }

    double CircleDistance(MCPoint p, MCPoint centre, double radius)
    {
        return std::hypot(p.X - centre.X, p.Y - centre.Y) - radius;
    }

    double PolygonDistance(MCPoint p, std::span<const MCPoint> points)
    {
        double distance = std::numeric_limits<double>::infinity();
        bool inside = false;

        for (size_t i = 0; i < points.size(); ++i)
        {
            const MCPoint& a = points[i];
            const MCPoint& b = points[(i + 1) % points.size()];
            const double ex = b.X - a.X;
            const double ey = b.Y - a.Y;
            const double wx = p.X - a.X;
            const double wy = p.Y - a.Y;
            const double t = std::clamp((wx * ex + wy * ey) / (ex * ex + ey * ey), 0.0, 1.0);
            distance = std::min(distance, std::hypot(wx - ex * t, wy - ey * t));
            const bool crosses = (a.Y > p.Y) != (b.Y > p.Y);
            const double across = a.X + (p.Y - a.Y) * ex / (ey != 0.0 ? ey : 1.0);
            inside ^= crosses && p.X < across;
        }

        return inside ? -distance : distance;
    }

    double SegmentDistance(MCPoint p, MCPoint a, MCPoint b)
    {
        const double abx = b.X - a.X;
        const double aby = b.Y - a.Y;
        const double t = std::clamp(((p.X - a.X) * abx + (p.Y - a.Y) * aby) / (abx * abx + aby * aby), 0.0, 1.0);
        return std::hypot(p.X - a.X - abx * t, p.Y - a.Y - aby * t);
    }

    double Median(std::span<double> values)
    {
        if (values.empty())
        {
            return 0.0;
        }

        std::sort(values.begin(), values.end());
        const size_t n = values.size();
        return n % 2 == 1 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2.0;
    }

    double Percentile(std::span<double> values, double percent)
    {
        if (values.empty())
        {
            return 0.0;
        }

        constexpr double Hundred = 100.0;
        constexpr double Halfway = 0.5;
        std::sort(values.begin(), values.end());
        const double at = percent / Hundred * static_cast<double>(values.size() - 1);
        const auto lower = static_cast<size_t>(std::floor(at));
        const size_t upper = std::min(lower + 1, values.size() - 1);
        const double t = at - static_cast<double>(lower);
        const double a = values[lower];
        const double b = values[upper];
        // numpy's _lerp: from the nearer end.
        return t >= Halfway ? b - (b - a) * (1.0 - t) : a + (b - a) * t;
    }

    double RoundHalfEven(double value)
    {
        return std::nearbyint(value);
    }
}
