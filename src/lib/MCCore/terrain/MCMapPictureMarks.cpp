// Port-only (terrain/MCMapPictures.h): the 1998 briefing picture's marks read and drawn again, as the workspace's tools
// draw them (render.original_marks with tools/upscale's map_marks.py, map_lines.py, distance_shapes.py and
// word_letters.py; their names in the comments): the objective zone, the route arrows, the drop zones' tags and the
// objectives' pins with their letters. Built without the precompiled header, as the editor builds it.

#include "terrain/MCMapPictureParts.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <optional>
#include <queue>
#include <tuple>

// numpy rounds each step: no fused multiply-adds (MCMapPictureRaster.cpp).
#if defined(__clang__)
#pragma clang fp contract(off)
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace MCMapPictureParts
{
    using namespace MCMapPictureRaster;
    using MCMapPictureData::MCMarkKind;
    using MCMapPictures::Scale;

    namespace
    {
        using MCByteRgb = std::array<uint8_t, 3>;
        constexpr int32_t Channels = 3;

        // map_marks.py's colours of the 1998 art: the tag's star and body, the pin's ring and face, the outline.
        constexpr MCByteRgb Star = {252, 252, 140};
        constexpr MCByteRgb Grey = {184, 184, 184};
        constexpr MCByteRgb Gold = {244, 188, 100};
        constexpr std::array<MCByteRgb, 2> Reds = {{{204, 0, 0}, {168, 0, 0}}};
        constexpr MCByteRgb Black = {0, 0, 0};
        // map_lines.py's: the route arrows' yellow, the objective zone's red dots.
        constexpr MCByteRgb RouteYellow = {228, 244, 0};
        constexpr MCByteRgb ScreenRed = {168, 0, 0};

        // A tag: its letters' window from its star's middle; its body (TAG_LETTERS, BADGE_LEFT, BODY_TOP,
        // BODY_BOTTOM, BODY_ROW, BADGE_WIDTH).
        constexpr std::array<int32_t, 4> TagLetters = {7, -4, 21, 5};
        constexpr int32_t BadgeLeft = 7;
        constexpr int32_t BodyTop = 6;
        constexpr int32_t BodyBottom = 7;
        constexpr int32_t BodyRow = 5;
        constexpr int32_t BadgeWidth = 5;
        // A pin: its ring's size, its red, its number's white (PIN_SIZES, PIN_RED_LEAST, WHITE_LEAST).
        constexpr int32_t PinLeast = 11;
        constexpr int32_t PinMost = 16;
        constexpr int32_t PinRedLeast = 20;
        constexpr uint8_t WhiteLeast = 180;

        // The 1998 stamps' outlines (map_marks.PIN_*, STAMP_*, TAG_*) and their flips: (sx, sy, dx, dy).
        constexpr MCPoint PinCentre = {7.0, 7.0};
        constexpr MCPoint PinTip = {21.0, 21.0};
        constexpr double StampPinRadius = 8.0;
        struct MCFlip
        {
            double Sx = 1.0;
            double Sy = 1.0;
            double Dx = 0.0;
            double Dy = 0.0;
        };

        constexpr std::array<std::pair<MCFlip, bool>, 3> PinFlips = {
            {{{1, 1, 0.0, 0.0}, true}, {{-1, 1, 14.0, 0.0}, true}, {{1, 1, 0.0, 0.0}, false}}};
        constexpr double StampTagTop = -6.0;
        constexpr double StampTagBottom = 7.0;
        constexpr double StampTagEnd = 1.0;
        constexpr double StampTagEndRadius = 6.75;
        constexpr double StampTagTopRight = 25.5;
        constexpr MCPoint StampTagBend = {29.0, 6.0};
        constexpr MCPoint TagTip = {31.0, 11.0};
        constexpr double StampTagTailStart = 20.0;
        constexpr std::array<MCFlip, 4> TagFlips = {
            {{1, 1, 0.0, 0.0}, {-1, 1, 22.0, 0.0}, {1, -1, 0.0, 1.0}, {-1, -1, 22.0, 1.0}}};
        // Where a mark is looked for and drawn round its anchor (left, top, right, bottom), and its inside's seed.
        constexpr std::array<int32_t, 4> TagWindow = {-14, -14, 44, 16};
        constexpr std::array<int32_t, 2> TagSeed = {18, -5};
        constexpr std::array<int32_t, 4> PinWindow = {-12, -12, 28, 28};
        constexpr std::array<int32_t, 2> PinSeed = {7, 7};
        constexpr double FitLeast = 0.95;
        constexpr int32_t RasterSamples = 4;

        // The new marks (design A): colours, rims, shadow, shapes (map_marks.py).
        constexpr MCRgb Dark = {22, 20, 22};
        constexpr MCRgb GreyTop = {198, 198, 198};
        constexpr MCRgb GreyBottom = {170, 170, 171};
        constexpr MCRgb Navy = {12, 52, 108};
        constexpr MCRgb StarGold = {250, 204, 92};
        constexpr MCRgb RedTop = {214, 26, 30};
        constexpr MCRgb RedBottom = {176, 8, 14};
        constexpr MCRgb RingGold = {244, 188, 100};
        constexpr MCRgb Route = {232, 246, 24};
        constexpr MCRgb ZoneRed = {200, 24, 28};
        constexpr double Rim = 0.45;
        constexpr double ShadowX = 0.45;
        constexpr double ShadowY = 0.65;
        constexpr double ShadowSigma = 0.55;
        constexpr double ShadowStrength = 0.5;
        constexpr int32_t ShadowMargin = 3;
        constexpr double PinHeadRadius = 7.4;
        constexpr double PinTailRoot = 0.93;
        constexpr double PinTailTip = 0.22;
        constexpr double PinTailPower = 1.25;
        constexpr double PinFillet = 1.2;
        constexpr double PinRingOuter = 0.55;
        constexpr double PinRingInner = 1.35;
        constexpr std::array<double, 4> TagPlate = {-5.6, -5.9, 27.0, 6.9};
        constexpr double TagPlateRound = 4.2;
        constexpr MCPoint TagPointerStart = {22.5, 3.0};
        constexpr double TagPointerRoot = 3.6;
        constexpr double TagPointerTip = 0.15;
        constexpr double TagPointerPower = 1.6;
        constexpr double TagFillet = 1.2;
        constexpr MCPoint BadgeCentre = {1.5, 0.5};
        constexpr double BadgeRadius = 4.85;
        constexpr MCPoint BadgeStarOffset = {0.0, 0.25};
        constexpr double BadgeStarRadius = 3.55;
        constexpr double BadgeStarInner = 0.44;
        constexpr int32_t StarPoints = 5;
        constexpr double PinShadowShare = 0.5;

        // map_lines.py: the routes and the zone.
        constexpr size_t RouteLeast = 6;
        constexpr double RouteJoin = 4.0;
        constexpr double RouteSmooth = 2.0;
        constexpr double HeadHalfBase = 2.5;
        constexpr double HeadLength = 2.1;
        constexpr size_t Aim = 6;
        constexpr size_t Ease = 4;
        constexpr double LineShare = 0.62;
        constexpr double LineHalfLeast = 0.55;
        constexpr double LineHalfMost = 1.1;
        constexpr double RouteRim = 0.35;
        constexpr double RouteRimStrength = 0.75;
        constexpr double Diagonal = 1.4142;
        constexpr int32_t ScreenReach = 2;
        constexpr size_t ZoneLeast = 200;
        constexpr size_t ZoneDotSpacing = 3;
        constexpr double ZoneSmooth = 1.6;
        constexpr double ZoneDarken = 0.22;
        constexpr double ZoneTint = 0.30;
        constexpr double ZoneHatchPeriod = 3.0;
        constexpr double ZoneHatchHalf = 0.28;
        constexpr double ZoneHatchStrength = 0.55;
        constexpr double ZoneEdgeHalf = 0.55;
        constexpr double ZoneEdgeRim = 0.35;
        constexpr double ZoneEdgeRimStrength = 0.7;
        constexpr double ZoneFarSlope = 0.02;
        constexpr double ZoneFarDistance = 10.0;
        constexpr double SlopeFloor = 1e-3;

        // word_letters.py: the letters' reading.
        constexpr int32_t BackgroundReach = 3;
        constexpr double LetterShare = 0.5;
        constexpr double EraseShare = 0.12;
        constexpr double InkShare = 0.85;
        constexpr double ShadowInkShare = 0.6;
        constexpr double BandShare = 0.12;
        constexpr double RowGround = 50.0;
        constexpr int32_t ShadowReach = 2;
        constexpr double ShadowDarker = 60.0;
        constexpr double ShadowLeast = 0.5;
        constexpr double ShadowGround = 90.0;
        constexpr int32_t ShadowOffsetSteps = 9;
        constexpr double ShadowOffsetStep = 0.25;

        /// <summary>map_lines.cover: how much of a 4x pixel a shape covers, by its signed distance in the 1998
        /// picture's pixels.</summary>
        double Cover(double distance)
        {
            return std::clamp(0.5 - distance * Scale, 0.0, 1.0);
        }

        /// <summary>A 4x pixel's middle in the 1998 picture's pixels (map_lines.points_hd).</summary>
        double Middle(int32_t at)
        {
            return (at + 0.5) / Scale;
        }

        void PaintAt(MCImage& out, int32_t x, int32_t y, const MCRgb& colour, double share)
        {
            const size_t i = out.Index(x, y);

            for (int32_t c = 0; c < Channels; ++c)
            {
                out.Rgb[i + c] = out.Rgb[i + c] * (1.0 - share) + colour[static_cast<size_t>(c)] * share;
            }
        }

        double FloorMod(double value, double divisor)
        {
            const double result = std::fmod(value, divisor);
            return result < 0.0 ? result + divisor : result;
        }

        /// <summary>The 1998 picture as the marks read it.</summary>
        class MCArt
        {
        public:
            explicit MCArt(const MCRgbPicture& picture) : _Picture(picture) {}

            [[nodiscard]] int32_t Width() const { return _Picture.Width; }
            [[nodiscard]] int32_t Height() const { return _Picture.Height; }

            [[nodiscard]] uint8_t At(int32_t x, int32_t y, int32_t c) const
            {
                return _Picture.Rgb[(static_cast<size_t>(y) * _Picture.Width + x) * Channels + c];
            }

            [[nodiscard]] bool Is(int32_t x, int32_t y, const MCByteRgb& colour) const
            {
                return At(x, y, 0) == colour[0] && At(x, y, 1) == colour[1] && At(x, y, 2) == colour[2];
            }

            [[nodiscard]] MCMask Where(const MCByteRgb& colour) const
            {
                MCMask out(Width(), Height());

                for (int32_t y = 0; y < Height(); ++y)
                {
                    for (int32_t x = 0; x < Width(); ++x)
                    {
                        out.At(x, y) = Is(x, y, colour) ? 1 : 0;
                    }
                }

                return out;
            }

        private:
            const MCRgbPicture& _Picture;
        };

        /// <summary>A box (x0, y0, x1, y1: past the end).</summary>
        using MCBox = std::array<int32_t, 4>;

        /// <summary>A 1998 mark (map_marks.Mark): its kind, its body's and letters' boxes, the pixels it's read by.</summary>
        struct MCMark
        {
            MCMarkKind Kind = MCMarkKind::Tag;
            MCBox Body{};
            MCBox Letters{};
            std::vector<uint8_t> Key;
            std::string_view Text;

            /// <summary>Its shapes' anchor: a tag's star's pixel, a pin's ring's top left corner.</summary>
            [[nodiscard]] std::array<int32_t, 2> Anchor() const
            {
                return Kind == MCMarkKind::Tag ? std::array<int32_t, 2>{Body[0] + BadgeLeft, Body[1] + BodyTop}
                                               : std::array<int32_t, 2>{Body[0], Body[1]};
            }

            /// <summary>Where its letters are read and drawn (map_marks.region).</summary>
            [[nodiscard]] MCBox Region() const
            {
                const auto [x0, y0, x1, y1] = Letters;
                return Kind == MCMarkKind::Tag ? MCBox{x0 - 1, y0, x1, y1} : MCBox{x0 - 1, y0 - 1, x1 + 2, y1 + 1};
            }
        };

        /// <summary>A part's box (x0, y0, x1, y1 past the end).</summary>
        MCBox BoxOf(const std::vector<MCCell>& part)
        {
            MCBox box{std::numeric_limits<int32_t>::max(), std::numeric_limits<int32_t>::max(), 0, 0};

            for (const MCCell& cell : part)
            {
                box[0] = std::min(box[0], cell.Column);
                box[1] = std::min(box[1], cell.Row);
                box[2] = std::max(box[2], cell.Column + 1);
                box[3] = std::max(box[3], cell.Row + 1);
            }

            return box;
        }

        /// <summary>A map's marks, unread (map_marks.found): the tags by their stars, then the pins by their rings.</summary>
        std::vector<MCMark> Found(const MCArt& art)
        {
            std::vector<MCMark> out;
            const int32_t width = art.Width();
            const int32_t height = art.Height();

            for (const std::vector<MCCell>& part : Components(art.Where(Star)))
            {
                double rows = 0.0;
                double columns = 0.0;

                for (const MCCell& cell : part)
                {
                    rows += cell.Row;
                    columns += cell.Column;
                }

                const auto cy = static_cast<int32_t>(RoundHalfEven(rows / static_cast<double>(part.size())));
                const auto cx = static_cast<int32_t>(RoundHalfEven(columns / static_cast<double>(part.size())));
                const MCBox letters{cx + TagLetters[0], cy + TagLetters[1], cx + TagLetters[2], cy + TagLetters[3]};

                if (letters[1] < 0 || letters[0] < 0 || letters[2] > width || letters[3] > height)
                {
                    continue;
                }

                // The tag's body: its grey row above the letters, from the badge to its end.
                const int32_t row = cy - BodyRow;
                int32_t end = cx;

                while (end < width && (end < cx + BadgeWidth || (row >= 0 && art.Is(end, row, Grey))))
                {
                    ++end;
                }

                MCMark mark{MCMarkKind::Tag, {cx - BadgeLeft, cy - BodyTop, end + 1, cy + BodyBottom}, letters, {}, {}};

                for (int32_t y = letters[1]; y < letters[3]; ++y)
                {
                    for (int32_t x = letters[0]; x < letters[2]; ++x)
                    {
                        for (int32_t c = 0; c < Channels; ++c)
                        {
                            mark.Key.push_back(art.At(x, y, c));
                        }
                    }
                }

                out.push_back(std::move(mark));
            }

            for (const std::vector<MCCell>& part : Components(art.Where(Gold)))
            {
                const auto [x0, y0, x1, y1] = BoxOf(part);
                const int32_t w = x1 - x0;
                const int32_t h = y1 - y0;

                if (w < PinLeast || w > PinMost || h < PinLeast || h > PinMost)
                {
                    continue;
                }

                int32_t reds = 0;
                MCMask white(w, h);
                bool anyWhite = false;

                for (int32_t y = y0; y < y1; ++y)
                {
                    for (int32_t x = x0; x < x1; ++x)
                    {
                        reds += art.Is(x, y, Reds[0]) || art.Is(x, y, Reds[1]) ? 1 : 0;
                        const bool bright = std::min({art.At(x, y, 0), art.At(x, y, 1), art.At(x, y, 2)}) >= WhiteLeast;
                        const bool on = bright && !art.Is(x, y, Gold);
                        white.At(x - x0, y - y0) = on ? 1 : 0;
                        anyWhite |= on;
                    }
                }

                if (reds < PinRedLeast || !anyWhite)
                {
                    continue;
                }

                MCBox glyph{w, h, 0, 0};

                for (int32_t y = 0; y < h; ++y)
                {
                    for (int32_t x = 0; x < w; ++x)
                    {
                        if (white.At(x, y) != 0)
                        {
                            glyph = {std::min(glyph[0], x), std::min(glyph[1], y), std::max(glyph[2], x + 1),
                                     std::max(glyph[3], y + 1)};
                        }
                    }
                }

                MCMark mark{MCMarkKind::Pin,
                            {x0, y0, x1, y1},
                            {x0 + glyph[0], y0 + glyph[1], x0 + glyph[2], y0 + glyph[3]},
                            {static_cast<uint8_t>(glyph[3] - glyph[1]), static_cast<uint8_t>(glyph[2] - glyph[0])},
                            {}};

                for (int32_t y = glyph[1]; y < glyph[3]; ++y)
                {
                    for (int32_t x = glyph[0]; x < glyph[2]; ++x)
                    {
                        mark.Key.push_back(white.At(x, y));
                    }
                }

                out.push_back(std::move(mark));
            }

            return out;
        }

        // Shapes as signed distances (distance_shapes.py, map_marks.py's design A).

        double SmoothUnion(double a, double b, double k)
        {
            const double h = std::clamp(0.5 + 0.5 * (b - a) / k, 0.0, 1.0);
            return b * (1.0 - h) + a * h - k * h * (1.0 - h);
        }

        double Taper(MCPoint p, MCPoint start, MCPoint end, double w0, double w1, double power)
        {
            const double ax = end.X - start.X;
            const double ay = end.Y - start.Y;
            const double length = std::hypot(ax, ay);
            const double ux = ax / length;
            const double uy = ay / length;
            const double rx = p.X - start.X;
            const double ry = p.Y - start.Y;
            const double along = rx * ux + ry * uy;
            const double across = std::fabs(rx * uy - ry * ux);
            const double t = std::clamp(along / length, 0.0, 1.0);
            const double w = w1 + (w0 - w1) * std::pow(1.0 - t, power);
            const double slope = (w0 - w1) * power * std::pow(1.0 - t, std::max(power - 1.0, 0.0)) / length;
            return std::max((across - w) / std::sqrt(1.0 + slope * slope), std::max(along - length, -along));
        }

        double RoundedBox(MCPoint p, double x0, double y0, double x1, double y1, double r)
        {
            const double cx = (x0 + x1) / 2.0;
            const double cy = (y0 + y1) / 2.0;
            const double qx = std::fabs(p.X - cx) - ((x1 - x0) / 2.0 - r);
            const double qy = std::fabs(p.Y - cy) - ((y1 - y0) / 2.0 - r);
            return std::hypot(std::max(qx, 0.0), std::max(qy, 0.0)) + std::min(std::max(qx, qy), 0.0) - r;
        }

        MCRgb Gradient(MCPoint p, const MCRgb& top, const MCRgb& bottom, double y0, double y1)
        {
            const double t = std::clamp((p.Y - y0) / (y1 - y0), 0.0, 1.0);
            return {top[0] * (1.0 - t) + bottom[0] * t, top[1] * (1.0 - t) + bottom[1] * t,
                    top[2] * (1.0 - t) + bottom[2] * t};
        }

        std::vector<MCPoint> StarPolygon(MCPoint centre, double radius, double inner)
        {
            std::vector<MCPoint> points;

            for (int32_t i = 0; i < 2 * StarPoints; ++i)
            {
                const double angle = -std::numbers::pi / 2.0 + i * std::numbers::pi / StarPoints;
                const double r = i % 2 == 0 ? radius : radius * inner;
                points.push_back({centre.X + r * std::cos(angle), centre.Y + r * std::sin(angle)});
            }

            return points;
        }

        MCPoint Flipped(MCPoint p, const MCFlip& flip)
        {
            return {flip.Sx * (p.X - flip.Dx), flip.Sy * (p.Y - flip.Dy)};
        }

        /// <summary>The 1998 pin's outline's signed distance (map_marks.stamp_pin_distance).</summary>
        double StampPin(MCPoint p, bool tailed)
        {
            const double disc = CircleDistance(p, PinCentre, StampPinRadius);

            if (!tailed)
            {
                return disc;
            }

            const double reach = std::hypot(PinTip.X - PinCentre.X, PinTip.Y - PinCentre.Y);
            const double towards = std::atan2(PinTip.Y - PinCentre.Y, PinTip.X - PinCentre.X);
            const double spread = std::acos(StampPinRadius / reach);
            const auto tangent = [&](double side)
            {
                return MCPoint{PinCentre.X + StampPinRadius * std::cos(towards + side * spread),
                               PinCentre.Y + StampPinRadius * std::sin(towards + side * spread)};
            };

            const std::array<MCPoint, 4> tail = {tangent(1.0), PinTip, tangent(-1.0), PinCentre};
            return std::min(disc, PolygonDistance(p, tail));
        }

        /// <summary>The 1998 tag's bubble's signed distance (map_marks.stamp_tag_distance).</summary>
        double StampTag(MCPoint p)
        {
            const double end =
                CircleDistance(p, {StampTagEnd, (StampTagTop + StampTagBottom) / 2.0}, StampTagEndRadius);
            const std::array<MCPoint, 6> body = {{{StampTagEnd, StampTagTop},
                                                  {StampTagTopRight, StampTagTop},
                                                  StampTagBend,
                                                  TagTip,
                                                  {StampTagTailStart, StampTagBottom},
                                                  {StampTagEnd, StampTagBottom}}};
            return std::min(end, PolygonDistance(p, body));
        }

        /// <summary>A mark's own pixels (map_marks.footprint): flooded inside its black outline, in a box round it;
        /// none when the outline isn't closed.</summary>
        struct MCFootprint
        {
            MCMask Shape;
            int32_t X0 = 0;
            int32_t Y0 = 0;
        };

        std::optional<MCFootprint> Footprint(const MCArt& art, const MCMark& mark)
        {
            const auto [ax, ay] = mark.Anchor();
            const std::array<int32_t, 4>& reach = mark.Kind == MCMarkKind::Tag ? TagWindow : PinWindow;
            const std::array<int32_t, 2>& seed = mark.Kind == MCMarkKind::Tag ? TagSeed : PinSeed;
            const int32_t x0 = std::max(ax + reach[0], 0);
            const int32_t y0 = std::max(ay + reach[1], 0);
            const int32_t x1 = std::min(ax + reach[2], art.Width());
            const int32_t y1 = std::min(ay + reach[3], art.Height());

            if (x1 <= x0 || y1 <= y0)
            {
                return std::nullopt;
            }

            const int32_t w = x1 - x0;
            const int32_t h = y1 - y0;
            MCMask black(w, h);
            MCMask open(w, h);

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    black.At(x, y) = art.Is(x0 + x, y0 + y, Black) ? 1 : 0;
                    open.At(x, y) = black.At(x, y) == 0 ? 1 : 0;
                }
            }

            const std::array<MCCell, 1> seeds = {{{ay + seed[1] - y0, ax + seed[0] - x0}}};
            MCMask inside = Flooded(open, seeds);
            // Its holes filled: what the box's edges don't reach.
            MCMask outside(w, h);
            std::vector<MCCell> edges;

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    outside.At(x, y) = inside.At(x, y) == 0 ? 1 : 0;

                    if (x == 0 || y == 0 || x == w - 1 || y == h - 1)
                    {
                        edges.push_back({y, x});
                    }
                }
            }

            const MCMask reached = Flooded(outside, edges);
            bool openLeft = false;
            bool openRight = false;
            bool openTop = false;
            bool openBottom = false;

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    inside.At(x, y) = reached.At(x, y) == 0 ? 1 : 0;

                    if (inside.At(x, y) != 0)
                    {
                        openLeft |= x == 0 && x0 > 0;
                        openRight |= x == w - 1 && x1 < art.Width();
                        openTop |= y == 0 && y0 > 0;
                        openBottom |= y == h - 1 && y1 < art.Height();
                    }
                }
            }

            if (openLeft || openRight || openTop || openBottom)
            {
                return std::nullopt;
            }

            const MCMask grown = Grown(inside);
            MCFootprint out{MCMask(w, h), x0, y0};

            for (size_t i = 0; i < out.Shape.Values.size(); ++i)
            {
                out.Shape.Values[i] = grown.Values[i] != 0 && (black.Values[i] != 0 || inside.Values[i] != 0) ? 1 : 0;
            }

            return out;
        }

        /// <summary>A mark fitted to its stamp's outline (map_marks.outline): its flip, whether tailed, its pixels.</summary>
        struct MCFitted
        {
            MCMark Mark;
            MCFlip Flip;
            bool Tailed = true;
            MCFootprint Pixels;
        };

        /// <summary>The share of the footprint the flip's outline covers (intersection over union), the outline
        /// rastered at 4 x 4 points a pixel (distance_shapes.rastered).</summary>
        template <typename F> double Fit(const MCFootprint& footprint, std::array<int32_t, 2> anchor, F&& distance)
        {
            const int32_t w = footprint.Shape.Width;
            const int32_t h = footprint.Shape.Height;
            const double left = footprint.X0 - anchor[0];
            const double top = footprint.Y0 - anchor[1];
            size_t both = 0;
            size_t either = 0;

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    int32_t in = 0;

                    for (int32_t sy = 0; sy < RasterSamples; ++sy)
                    {
                        for (int32_t sx = 0; sx < RasterSamples; ++sx)
                        {
                            const MCPoint p{left + (x * RasterSamples + sx + 0.5) / RasterSamples,
                                            top + (y * RasterSamples + sy + 0.5) / RasterSamples};
                            in += distance(p) < 0.0 ? 1 : 0;
                        }
                    }

                    const bool covered = static_cast<double>(in) / (RasterSamples * RasterSamples) >= 0.5;
                    const bool shape = footprint.Shape.At(x, y) != 0;
                    both += covered && shape ? 1 : 0;
                    either += covered || shape ? 1 : 0;
                }
            }

            return static_cast<double>(both) / static_cast<double>(std::max<size_t>(either, 1));
        }

        std::optional<MCFitted> Outline(const MCArt& art, const MCMark& mark)
        {
            std::optional<MCFootprint> footprint = Footprint(art, mark);

            if (!footprint.has_value())
            {
                return std::nullopt;
            }

            const std::array<int32_t, 2> anchor = mark.Anchor();
            double best = -1.0;
            MCFitted out{mark, {}, true, *footprint};

            if (mark.Kind == MCMarkKind::Tag)
            {
                for (const MCFlip& flip : TagFlips)
                {
                    const double fit = Fit(*footprint, anchor, [&](MCPoint p) { return StampTag(Flipped(p, flip)); });

                    if (fit > best)
                    {
                        best = fit;
                        out.Flip = flip;
                    }
                }
            }
            else
            {
                for (const auto& [flip, tailed] : PinFlips)
                {
                    const double fit =
                        Fit(*footprint, anchor, [&](MCPoint p) { return StampPin(Flipped(p, flip), tailed); });

                    if (fit > best)
                    {
                        best = fit;
                        out.Flip = flip;
                        out.Tailed = tailed;
                    }
                }
            }

            if (best < FitLeast)
            {
                return std::nullopt;
            }

            return out;
        }

        /// <summary>A mask grown by a pixel <paramref name="times"/> times.</summary>
        MCMask GrownBy(MCMask mask, int32_t times)
        {
            for (int32_t i = 0; i < times; ++i)
            {
                mask = Grown(mask);
            }

            return mask;
        }

        /// <summary>The map's objective zones as one mask at 1x (map_lines.zone): each closed over its dots, its holes
        /// filled; none without one.</summary>
        std::optional<MCMask> Zone(const MCArt& art, const MCMask& stamps)
        {
            const int32_t w = art.Width();
            const int32_t h = art.Height();
            const MCMask clear = GrownBy(stamps, 2);
            MCMask dots = art.Where(ScreenRed);

            for (size_t i = 0; i < dots.Values.size(); ++i)
            {
                dots.Values[i] = dots.Values[i] != 0 && clear.Values[i] == 0 ? 1 : 0;
            }

            const MCMask near = GrownBy(dots, ScreenReach);
            MCMask out(w, h);
            bool any = false;

            for (const std::vector<MCCell>& part : Components(near))
            {
                size_t onDots = 0;

                for (const MCCell& cell : part)
                {
                    onDots += dots.At(cell.Column, cell.Row);
                }

                if (onDots * ZoneDotSpacing < ZoneLeast)
                {
                    continue;
                }

                // Closed: shrunk by one less than it was grown (within its box and a pixel round it: past it, empty).
                const auto [bx0, by0, bx1, by1] = BoxOf(part);
                const int32_t left = std::max(bx0 - 1, 0);
                const int32_t top = std::max(by0 - 1, 0);
                MCMask box(std::min(bx1 + 1, w) - left, std::min(by1 + 1, h) - top);

                for (const MCCell& cell : part)
                {
                    box.At(cell.Column - left, cell.Row - top) = 1;
                }

                for (int32_t i = 0; i < ScreenReach - 1; ++i)
                {
                    box = Shrunk(box);
                }

                // The whole picture's edge counts as outside the part: a box at the picture's edge keeps its rows.
                for (int32_t y = 0; y < box.Height; ++y)
                {
                    for (int32_t x = 0; x < box.Width; ++x)
                    {
                        if (box.At(x, y) != 0)
                        {
                            out.At(left + x, top + y) = 1;
                            any = true;
                        }
                    }
                }
            }

            if (!any)
            {
                return std::nullopt;
            }

            MCMask open(w, h);
            std::vector<MCCell> edges;

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    open.At(x, y) = out.At(x, y) == 0 ? 1 : 0;

                    if ((x == 0 || y == 0 || x == w - 1 || y == h - 1) && out.At(x, y) == 0)
                    {
                        edges.push_back({y, x});
                    }
                }
            }

            const MCMask outside = Flooded(open, edges);

            for (size_t i = 0; i < out.Values.size(); ++i)
            {
                out.Values[i] = outside.Values[i] == 0 ? 1 : 0;
            }

            return out;
        }

        /// <summary>The zone's signed distance at 4x, in the 1998 pixels (map_lines.zone_distance).</summary>
        MCPlane ZoneDistance(const MCMask& zone)
        {
            MCPlane big(zone.Width * Scale, zone.Height * Scale);

            for (int32_t y = 0; y < big.Height; ++y)
            {
                for (int32_t x = 0; x < big.Width; ++x)
                {
                    big.At(x, y) = zone.At(x / Scale, y / Scale);
                }
            }

            const MCPlane f = Blurred(big, ZoneSmooth * Scale);
            const MCGradient slopes = MCMapPictureRaster::Gradient(f);
            MCPlane out(big.Width, big.Height);

            for (size_t i = 0; i < out.Values.size(); ++i)
            {
                const double slope = std::hypot(slopes.Across.Values[i], slopes.Down.Values[i]) * Scale;
                const double value = f.Values[i];
                // float32, as the tools keep it.
                out.Values[i] =
                    static_cast<float>(slope < ZoneFarSlope ? (value > 0.5 ? -ZoneFarDistance : ZoneFarDistance)
                                                            : (0.5 - value) / std::max(slope, SlopeFloor));
            }

            return out;
        }

        /// <summary>The zone over the drawing (map_lines.drawn_zone): darkened, tinted, hatched, outlined.</summary>
        void DrawnZone(MCImage& out, const MCPlane& distance)
        {
            for (int32_t y = 0; y < out.Height; ++y)
            {
                for (int32_t x = 0; x < out.Width; ++x)
                {
                    const double d = distance.At(x, y);
                    const double inside = Cover(d);
                    const size_t i = out.Index(x, y);

                    for (int32_t c = 0; c < Channels; ++c)
                    {
                        out.Rgb[i + c] *= 1.0 - ZoneDarken * inside;
                    }

                    PaintAt(out, x, y, ZoneRed, inside * ZoneTint);
                    const double along = (Middle(x) - Middle(y)) / std::numbers::sqrt2;
                    const double hatch =
                        std::fabs(FloorMod(along / ZoneHatchPeriod + 0.5, 1.0) - 0.5) * ZoneHatchPeriod - ZoneHatchHalf;
                    PaintAt(out, x, y, ZoneRed, Cover(hatch) * inside * ZoneHatchStrength);
                    const double edge = std::fabs(d + ZoneEdgeHalf) - ZoneEdgeHalf;
                    PaintAt(out, x, y, Dark, Cover(edge - ZoneEdgeRim) * ZoneEdgeRimStrength);
                    PaintAt(out, x, y, ZoneRed, Cover(edge));
                }
            }
        }

        /// <summary>A route arrow (map_lines.arrows): its line from its tail to its head's base, its head (base, tip,
        /// half base) if it has one, its line's width at 1x.</summary>
        struct MCArrow
        {
            std::vector<MCPoint> Line;
            std::optional<MCPoint> Base;
            MCPoint Tip;
            double HalfBase = 0.0;
            double Width = 0.0;
        };

        /// <summary>A run of yellow: its pixels as the tools' set of them holds them (the order its path starts by).</summary>
        using MCPixels = MCMapPictureRaster::MCPythonSet;

        /// <summary>Runs of yellow whose nearest pixels lie within ROUTE_JOIN made one, bridged; two runs with heads
        /// stay apart (map_lines.joined).</summary>
        std::vector<MCPixels> Joined(std::vector<MCPixels> parts, const MCMask& heads)
        {
            const auto hasHead = [&](const std::vector<MCCell>& part)
            { return std::ranges::any_of(part, [&](const MCCell& p) { return heads.At(p.Column, p.Row) != 0; }); };

            while (true)
            {
                // Each run's pixels as numpy's sorted() of them: the first nearest pair found row by row.
                std::vector<std::vector<MCCell>> sorted;

                for (const MCPixels& part : parts)
                {
                    sorted.push_back(part.Cells());
                    std::ranges::sort(sorted.back());
                }

                struct Pair
                {
                    double Gap;
                    size_t I;
                    size_t J;
                    MCCell P;
                    MCCell Q;
                };

                std::optional<Pair> pair;

                for (size_t i = 0; i < parts.size(); ++i)
                {
                    for (size_t j = i + 1; j < parts.size(); ++j)
                    {
                        if (hasHead(sorted[i]) && hasHead(sorted[j]))
                        {
                            continue;
                        }

                        std::optional<Pair> nearest;

                        for (const MCCell& a : sorted[i])
                        {
                            for (const MCCell& b : sorted[j])
                            {
                                const double gap = std::hypot(a.Row - b.Row, a.Column - b.Column);

                                if (!nearest.has_value() || gap < nearest->Gap)
                                {
                                    nearest = Pair{gap, i, j, a, b};
                                }
                            }
                        }

                        if (nearest.has_value() && nearest->Gap <= RouteJoin &&
                            (!pair.has_value() || nearest->Gap < pair->Gap))
                        {
                            pair = nearest;
                        }
                    }
                }

                if (!pair.has_value())
                {
                    return parts;
                }

                const auto steps = static_cast<int32_t>(std::ceil(pair->Gap * 2.0)) + 1;
                // The bridge's pixels along the gap, numpy's linspace(0, 1, steps): k times its step, the last 1.
                const double step = steps > 1 ? 1.0 / (steps - 1) : 0.0;
                MCPixels bridge;

                for (int32_t k = 0; k < steps; ++k)
                {
                    const double t = k == steps - 1 && steps > 1 ? 1.0 : static_cast<double>(k) * step;
                    bridge.Add(
                        {static_cast<int32_t>(RoundHalfEven(pair->P.Row + (pair->Q.Row - pair->P.Row) * t)),
                         static_cast<int32_t>(RoundHalfEven(pair->P.Column + (pair->Q.Column - pair->P.Column) * t))});
                }

                // parts[i] | parts[j] | bridge, as Python joins them.
                parts[pair->I] = MCPixels::Union(MCPixels::Union(parts[pair->I], parts[pair->J]), bridge);
                parts.erase(parts.begin() + static_cast<ptrdiff_t>(pair->J));
            }
        }

        /// <summary>The geometric shortest path between the two pixels of a run farthest apart along it
        /// (map_lines.chain), started from its first pixel.</summary>
        std::vector<MCCell> Chain(const MCPixels& pixels)
        {
            constexpr std::array<MCCell, 8> Neighbours = {
                {{-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}}};
            struct Searched
            {
                std::map<MCCell, double> Distance;
                std::map<MCCell, std::optional<MCCell>> Parent;
                std::vector<MCCell> Order;
            };

            const auto dijkstra = [&](const MCCell& source)
            {
                Searched out;
                out.Distance[source] = 0.0;
                out.Parent[source] = std::nullopt;
                out.Order.push_back(source);
                using Entry = std::tuple<double, int32_t, int32_t>;
                std::priority_queue<Entry, std::vector<Entry>, std::greater<>> heap;
                heap.emplace(0.0, source.Row, source.Column);

                while (!heap.empty())
                {
                    const auto [d, row, column] = heap.top();
                    heap.pop();
                    const MCCell p{row, column};

                    if (d > out.Distance[p])
                    {
                        continue;
                    }

                    for (const MCCell& step : Neighbours)
                    {
                        const MCCell n{p.Row + step.Row, p.Column + step.Column};

                        if (!pixels.Contains(n))
                        {
                            continue;
                        }

                        const double nd = d + (step.Row != 0 && step.Column != 0 ? Diagonal : 1.0);
                        const auto known = out.Distance.find(n);

                        if (known == out.Distance.end() || nd < known->second)
                        {
                            if (known == out.Distance.end())
                            {
                                out.Order.push_back(n);
                            }

                            out.Distance[n] = nd;
                            out.Parent[n] = p;
                            heap.emplace(nd, n.Row, n.Column);
                        }
                    }
                }

                return out;
            };

            const auto farthest = [](const Searched& searched)
            {
                MCCell best = searched.Order.front();

                for (const MCCell& p : searched.Order)
                {
                    if (searched.Distance.at(p) > searched.Distance.at(best))
                    {
                        best = p;
                    }
                }

                return best;
            };

            // From the set's first pixel, as the tools' (where paths tie, it picks one).
            const MCCell a = farthest(dijkstra(pixels.Cells().front()));
            const Searched fromA = dijkstra(a);
            std::vector<MCCell> path = {farthest(fromA)};

            while (fromA.Parent.at(path.back()).has_value())
            {
                path.push_back(*fromA.Parent.at(path.back()));
            }

            std::ranges::reverse(path);
            return path;
        }

        /// <summary>A path's points smoothed along it, its ends kept (map_lines.smoothed).</summary>
        std::vector<MCPoint> Smoothed(const std::vector<MCPoint>& points, double sigma)
        {
            constexpr size_t Fewest = 4;

            if (points.size() < Fewest)
            {
                return points;
            }

            const size_t n = points.size();
            const auto reach = static_cast<size_t>(3.0 * sigma);
            std::vector<MCPoint> out = points;

            for (size_t i = 1; i + 1 < n; ++i)
            {
                const size_t half = std::min({i, n - 1 - i, reach});
                double x = 0.0;
                double y = 0.0;
                double total = 0.0;

                for (size_t k = 0; k <= 2 * half; ++k)
                {
                    const double at = (static_cast<double>(k) - static_cast<double>(half)) / sigma;
                    const double weight = std::exp(-0.5 * at * at);
                    x += points[i - half + k].X * weight;
                    y += points[i - half + k].Y * weight;
                    total += weight;
                }

                out[i] = {x / total, y / total};
            }

            return out;
        }

        double Dot(MCPoint a, MCPoint b)
        {
            return a.X * b.X + a.Y * b.Y;
        }

        MCPoint Minus(MCPoint a, MCPoint b)
        {
            return {a.X - b.X, a.Y - b.Y};
        }

        MCPoint Plus(MCPoint a, MCPoint b, double times = 1.0)
        {
            return {a.X + b.X * times, a.Y + b.Y * times};
        }

        /// <summary>The direction points lie along most (numpy's SVD's first right singular vector: the covariance's
        /// leading eigenvector), its sign numpy's to be decided by the caller.</summary>
        MCPoint Principal(const std::vector<MCPoint>& points, MCPoint centre)
        {
            double a = 0.0;
            double b = 0.0;
            double c = 0.0;

            for (const MCPoint& p : points)
            {
                const MCPoint d = Minus(p, centre);
                a += d.X * d.X;
                b += d.X * d.Y;
                c += d.Y * d.Y;
            }

            if (b == 0.0)
            {
                return a >= c ? MCPoint{1.0, 0.0} : MCPoint{0.0, 1.0};
            }

            const double largest = (a + c) / 2.0 + std::sqrt(((a - c) / 2.0) * ((a - c) / 2.0) + b * b);
            const MCPoint v{largest - c, b};
            const double length = std::hypot(v.X, v.Y);
            return {v.X / length, v.Y / length};
        }

        std::vector<MCArrow> Arrows(const MCArt& art)
        {
            const MCMask route = art.Where(RouteYellow);
            MCMask heads = Grown(Grown(Shrunk(route)));

            for (size_t i = 0; i < heads.Values.size(); ++i)
            {
                heads.Values[i] = heads.Values[i] != 0 && route.Values[i] != 0 ? 1 : 0;
            }

            std::vector<MCPixels> parts;

            for (const std::vector<MCCell>& part : Components(route))
            {
                parts.push_back(MCPixels::Of(part));
            }

            std::vector<MCArrow> out;

            for (const MCPixels& pixels : Joined(std::move(parts), heads))
            {
                if (pixels.Size() < RouteLeast)
                {
                    continue;
                }

                const std::vector<MCCell> path = Chain(pixels);
                std::vector<MCPoint> points;
                std::vector<bool> head;

                for (const MCCell& p : path)
                {
                    points.push_back({p.Column + 0.5, p.Row + 0.5});
                    head.push_back(heads.At(p.Column, p.Row) != 0);
                }

                std::vector<size_t> headAt;

                for (size_t i = 0; i < head.size(); ++i)
                {
                    if (head[i])
                    {
                        headAt.push_back(i);
                    }
                }

                if (!headAt.empty())
                {
                    double mean = 0.0;

                    for (const size_t i : headAt)
                    {
                        mean += static_cast<double>(i);
                    }

                    mean /= static_cast<double>(headAt.size());

                    if (std::fabs(mean - static_cast<double>(path.size() - 1)) > std::fabs(mean))
                    {
                        std::ranges::reverse(points);
                        std::ranges::reverse(head);
                    }
                }

                std::vector<MCPoint> runHead;

                for (const MCCell& p : pixels.Cells())
                {
                    if (heads.At(p.Column, p.Row) != 0)
                    {
                        runHead.push_back({p.Column + 0.5, p.Row + 0.5});
                    }
                }

                const auto firstHead = std::ranges::find(head, true);
                const size_t first =
                    firstHead != head.end() ? static_cast<size_t>(firstHead - head.begin()) : points.size() - 1;
                double arc = 0.0;

                for (size_t i = 0; i < first; ++i)
                {
                    arc += std::hypot(points[i + 1].X - points[i].X, points[i + 1].Y - points[i].Y);
                }

                const double width = static_cast<double>(pixels.Size() - runHead.size()) / std::max(arc, 1.0);

                if (headAt.empty())
                {
                    out.push_back({Smoothed(points, RouteSmooth), std::nullopt, {}, 0.0, width});
                    continue;
                }

                // The head aimed along the line behind it and centred on the line's end; the points before the end
                // eased onto the aimed line.
                std::vector<MCPoint> line(points.begin(), points.begin() + static_cast<ptrdiff_t>(first));

                if (line.size() < 3)
                {
                    const size_t keep = std::max<size_t>(points.size() >= 3 ? points.size() - 3 : 0, 2);
                    line.assign(points.begin(), points.begin() + static_cast<ptrdiff_t>(std::min(keep, points.size())));
                }

                const std::vector<MCPoint> last(line.end() - static_cast<ptrdiff_t>(std::min(Aim, line.size())),
                                                line.end());
                MCPoint centre{0.0, 0.0};

                for (const MCPoint& p : last)
                {
                    centre = Plus(centre, p);
                }

                centre = {centre.X / static_cast<double>(last.size()), centre.Y / static_cast<double>(last.size())};
                MCPoint u = Principal(last, centre);

                if (Dot(u, Minus(last.back(), last.front())) < 0.0)
                {
                    u = {-u.X, -u.Y};
                }

                const MCPoint v{-u.Y, u.X};
                std::vector<MCPoint> stroke = Smoothed(line, RouteSmooth);
                const MCPoint end = Plus(centre, u, Dot(Minus(line.back(), centre), u));
                const size_t ease = std::min(Ease, stroke.size() - 1);

                for (size_t k = 1; k <= ease; ++k)
                {
                    const double share = static_cast<double>(k) / static_cast<double>(ease + 1);
                    MCPoint& p = stroke[stroke.size() - 1 - ease + k];
                    const MCPoint onLine = Plus(centre, u, Dot(Minus(p, centre), u));
                    p = {p.X * (1.0 - share) + onLine.X * share, p.Y * (1.0 - share) + onLine.Y * share};
                }

                stroke.back() = end;
                double acrossLow = std::numeric_limits<double>::infinity();
                double acrossHigh = -std::numeric_limits<double>::infinity();
                double alongMost = -std::numeric_limits<double>::infinity();

                for (const MCPoint& p : runHead)
                {
                    const MCPoint d = Minus(p, end);
                    acrossLow = std::min(acrossLow, Dot(d, v));
                    acrossHigh = std::max(acrossHigh, Dot(d, v));
                    alongMost = std::max(alongMost, Dot(d, u));
                }

                const double halfBase = std::max((acrossHigh - acrossLow) / 2.0 + 0.5, HeadHalfBase);
                const double reach = std::max(alongMost + 0.5, 0.0);
                const MCPoint base = Plus(end, u, 0.5);
                const MCPoint tip = Plus(base, u, std::max(reach, HeadLength * halfBase));
                constexpr double PastBase = 0.6;
                stroke.push_back(Plus(base, u, PastBase));
                out.push_back({std::move(stroke), base, tip, halfBase, width});
            }

            return out;
        }

        /// <summary>The arrows drawn over the drawing (map_lines.drawn_routes): each line and head, a dark rim round
        /// both.</summary>
        void DrawnRoutes(MCImage& out, const std::vector<MCArrow>& arrows)
        {
            if (arrows.empty())
            {
                return;
            }

            std::vector<double> widths;

            for (const MCArrow& arrow : arrows)
            {
                widths.push_back(arrow.Width);
            }

            const double half = std::clamp(Median(widths) * LineShare, LineHalfLeast, LineHalfMost);
            MCPlane d(out.Width, out.Height, std::numeric_limits<double>::infinity());
            const double reach = half + 2.0;

            // map_lines.polyline_distance, over each piece's box.
            for (const MCArrow& arrow : arrows)
            {
                for (size_t k = 0; k + 1 < arrow.Line.size(); ++k)
                {
                    const MCPoint a = arrow.Line[k];
                    const MCPoint b = arrow.Line[k + 1];
                    const auto x0 = static_cast<int32_t>(std::max((std::min(a.X, b.X) - reach) * Scale, 0.0));
                    const auto x1 = static_cast<int32_t>(
                        std::min((std::max(a.X, b.X) + reach) * Scale + 1.0, static_cast<double>(out.Width)));
                    const auto y0 = static_cast<int32_t>(std::max((std::min(a.Y, b.Y) - reach) * Scale, 0.0));
                    const auto y1 = static_cast<int32_t>(
                        std::min((std::max(a.Y, b.Y) + reach) * Scale + 1.0, static_cast<double>(out.Height)));
                    constexpr double Relative = 1e-5;
                    constexpr double Absolute = 1e-8;
                    const bool same = std::fabs(a.X - b.X) <= Absolute + Relative * std::fabs(b.X) &&
                                      std::fabs(a.Y - b.Y) <= Absolute + Relative * std::fabs(b.Y);

                    for (int32_t y = y0; y < y1; ++y)
                    {
                        for (int32_t x = x0; x < x1; ++x)
                        {
                            const MCPoint p{Middle(x), Middle(y)};
                            const double s = same ? std::hypot(p.X - a.X, p.Y - a.Y) : SegmentDistance(p, a, b);
                            d.At(x, y) = std::min(d.At(x, y), s);
                        }
                    }
                }
            }

            for (double& value : d.Values)
            {
                value -= half;
            }

            for (const MCArrow& arrow : arrows)
            {
                if (!arrow.Base.has_value())
                {
                    continue;
                }

                const MCPoint base = *arrow.Base;
                const MCPoint tip = arrow.Tip;
                const double length = std::hypot(tip.X - base.X, tip.Y - base.Y);
                const MCPoint u{(tip.X - base.X) / length, (tip.Y - base.Y) / length};
                const MCPoint v{-u.Y, u.X};
                const double hb = arrow.HalfBase;
                const auto x0 = static_cast<int32_t>(std::max((std::min(base.X, tip.X) - hb - 2.0) * Scale, 0.0));
                const auto x1 = static_cast<int32_t>(
                    std::min((std::max(base.X, tip.X) + hb + 2.0) * Scale, static_cast<double>(out.Width)));
                const auto y0 = static_cast<int32_t>(std::max((std::min(base.Y, tip.Y) - hb - 2.0) * Scale, 0.0));
                const auto y1 = static_cast<int32_t>(
                    std::min((std::max(base.Y, tip.Y) + hb + 2.0) * Scale, static_cast<double>(out.Height)));
                const std::array<MCPoint, 3> triangle = {tip, Plus(base, v, hb), Plus(base, v, -hb)};

                for (int32_t y = y0; y < y1; ++y)
                {
                    for (int32_t x = x0; x < x1; ++x)
                    {
                        d.At(x, y) = std::min(d.At(x, y), PolygonDistance({Middle(x), Middle(y)}, triangle));
                    }
                }
            }

            for (int32_t y = 0; y < out.Height; ++y)
            {
                for (int32_t x = 0; x < out.Width; ++x)
                {
                    const double value = d.At(x, y);

                    if (std::isinf(value))
                    {
                        continue;
                    }

                    PaintAt(out, x, y, Dark, Cover(value - RouteRim) * RouteRimStrength);
                    PaintAt(out, x, y, Route, Cover(value));
                }
            }
        }

        /// <summary>A window of the drawing round a mark (map_marks.drawn_mark's), its pixels' points from the anchor
        /// as drawn (p) and canonical (q: the tail at the bottom right).</summary>
        struct MCWindow
        {
            int32_t X0 = 0;
            int32_t Y0 = 0;
            int32_t X1 = 0;
            int32_t Y1 = 0;
        };

        /// <summary>A shape's shadow, dark edge and face over a window (map_marks.faced, shadowed).</summary>
        template <typename D, typename F>
        void Faced(MCImage& out, const MCWindow& window, std::array<int32_t, 2> anchor, const MCFlip& flip,
                   D&& distance, F&& face)
        {
            const int32_t w = window.X1 - window.X0;
            const int32_t h = window.Y1 - window.Y0;

            if (w <= 0 || h <= 0)
            {
                return;
            }

            MCPlane shape(w, h);

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    const MCPoint p{Middle(window.X0 + x) - anchor[0], Middle(window.Y0 + y) - anchor[1]};
                    shape.At(x, y) = distance(Flipped(p, flip));
                }
            }

            // The shadow: the shape's cover moved down and right within the window (numpy's roll wraps), blurred.
            const auto dy = static_cast<int32_t>(RoundHalfEven(ShadowY * Scale));
            const auto dx = static_cast<int32_t>(RoundHalfEven(ShadowX * Scale));
            MCPlane moved(w, h);

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    moved.At(((x + dx) % w + w) % w, ((y + dy) % h + h) % h) = Cover(shape.At(x, y));
                }
            }

            const MCPlane shadow = Blurred(moved, ShadowSigma * Scale);

            for (int32_t y = 0; y < h; ++y)
            {
                for (int32_t x = 0; x < w; ++x)
                {
                    const size_t i = out.Index(window.X0 + x, window.Y0 + y);
                    const double keep = 1.0 - ShadowStrength * shadow.At(x, y);

                    for (int32_t c = 0; c < Channels; ++c)
                    {
                        out.Rgb[i + c] *= keep;
                    }

                    const double d = shape.At(x, y);
                    PaintAt(out, window.X0 + x, window.Y0 + y, Dark, Cover(d));
                    const MCPoint p{Middle(window.X0 + x) - anchor[0], Middle(window.Y0 + y) - anchor[1]};
                    PaintAt(out, window.X0 + x, window.Y0 + y, face(p), Cover(d + Rim));
                }
            }
        }

        /// <summary>A mark drawn again over the drawing in its window round its anchor (map_marks.drawn_mark,
        /// drawn_pin, drawn_tag).</summary>
        void DrawnMark(MCImage& out, const MCFitted& fitted)
        {
            const std::array<int32_t, 2> anchor = fitted.Mark.Anchor();
            const std::array<int32_t, 4>& reach = fitted.Mark.Kind == MCMarkKind::Tag ? TagWindow : PinWindow;
            const MCWindow window{std::max((anchor[0] + reach[0] - ShadowMargin) * Scale, 0),
                                  std::max((anchor[1] + reach[1] - ShadowMargin) * Scale, 0),
                                  std::min((anchor[0] + reach[2] + ShadowMargin) * Scale, out.Width),
                                  std::min((anchor[1] + reach[3] + ShadowMargin) * Scale, out.Height)};
            const auto each = [&](auto&& paint)
            {
                for (int32_t y = window.Y0; y < window.Y1; ++y)
                {
                    for (int32_t x = window.X0; x < window.X1; ++x)
                    {
                        const MCPoint p{Middle(x) - anchor[0], Middle(y) - anchor[1]};
                        paint(x, y, p, Flipped(p, fitted.Flip));
                    }
                }
            };

            if (fitted.Mark.Kind == MCMarkKind::Pin)
            {
                const bool tailed = fitted.Tailed;
                Faced(
                    out, window, anchor, fitted.Flip,
                    [&](MCPoint q)
                    {
                        const double head = CircleDistance(q, PinCentre, PinHeadRadius);
                        return tailed ? SmoothUnion(head,
                                                    Taper(q, PinCentre, PinTip, PinHeadRadius * PinTailRoot, PinTailTip,
                                                          PinTailPower),
                                                    PinFillet)
                                      : head;
                    },
                    [](MCPoint p)
                    {
                        return Gradient(p, RedTop, RedBottom, PinCentre.Y - PinHeadRadius, PinCentre.Y + PinHeadRadius);
                    });
                const double edge = PinHeadRadius - Rim;
                each(
                    [&](int32_t x, int32_t y, MCPoint, MCPoint q)
                    {
                        const double ring = Cover(CircleDistance(q, PinCentre, edge - PinRingOuter)) -
                                            Cover(CircleDistance(q, PinCentre, edge - PinRingInner));
                        PaintAt(out, x, y, RingGold, std::clamp(ring, 0.0, 1.0));
                    });
                return;
            }

            const auto [left, top, right, bottom] = TagPlate;
            Faced(
                out, window, anchor, fitted.Flip,
                [&](MCPoint q)
                {
                    return SmoothUnion(
                        RoundedBox(q, left, top, right, bottom, TagPlateRound),
                        Taper(q, TagPointerStart, TagTip, TagPointerRoot, TagPointerTip, TagPointerPower), TagFillet);
                },
                [&](MCPoint p) { return Gradient(p, GreyTop, GreyBottom, top, bottom); });
            const std::vector<MCPoint> star =
                StarPolygon({BadgeCentre.X + BadgeStarOffset.X, BadgeCentre.Y + BadgeStarOffset.Y}, BadgeStarRadius,
                            BadgeStarInner);
            each(
                [&](int32_t x, int32_t y, MCPoint p, MCPoint)
                {
                    PaintAt(out, x, y, Dark, Cover(CircleDistance(p, BadgeCentre, BadgeRadius)));
                    PaintAt(out, x, y, Navy, Cover(CircleDistance(p, BadgeCentre, BadgeRadius - Rim)));
                    PaintAt(out, x, y, StarGold, Cover(PolygonDistance(p, star)));
                });
        }

        /// <summary>A region's letters as read (word_letters.Letters): their colour, drop shadow's colour and offset,
        /// their word's box (inclusive, in the region).</summary>
        struct MCLetters
        {
            MCRgb Ink{};
            std::optional<MCRgb> ShadowInk;
            std::optional<std::array<double, 2>> Offset;
            MCBox Box{};
        };

        /// <summary>A region's pixels as rows of colours.</summary>
        struct MCPart
        {
            int32_t Width = 0;
            int32_t Height = 0;
            std::vector<MCRgb> Pixels;

            [[nodiscard]] const MCRgb& At(int32_t x, int32_t y) const
            {
                return Pixels[static_cast<size_t>(y) * Width + x];
            }

            MCRgb& At(int32_t x, int32_t y) { return Pixels[static_cast<size_t>(y) * Width + x]; }
        };

        MCPart PartOf(const MCArt& art, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
        {
            MCPart out{x1 - x0, y1 - y0, {}};

            for (int32_t y = y0; y < y1; ++y)
            {
                for (int32_t x = x0; x < x1; ++x)
                {
                    out.Pixels.push_back({static_cast<double>(art.At(x, y, 0)), static_cast<double>(art.At(x, y, 1)),
                                          static_cast<double>(art.At(x, y, 2))});
                }
            }

            return out;
        }

        /// <summary>A plane through a square window's min or max, its edges repeated (word_letters.filtered).</summary>
        MCPlane Filtered(const MCPlane& plane, int32_t reach, bool most)
        {
            MCPlane out(plane.Width, plane.Height);

            for (int32_t y = 0; y < plane.Height; ++y)
            {
                for (int32_t x = 0; x < plane.Width; ++x)
                {
                    double value =
                        most ? -std::numeric_limits<double>::infinity() : std::numeric_limits<double>::infinity();

                    for (int32_t dy = -reach; dy <= reach; ++dy)
                    {
                        for (int32_t dx = -reach; dx <= reach; ++dx)
                        {
                            const double at = plane.At(std::clamp(x + dx, 0, plane.Width - 1),
                                                       std::clamp(y + dy, 0, plane.Height - 1));
                            value = most ? std::max(value, at) : std::min(value, at);
                        }
                    }

                    out.At(x, y) = value;
                }
            }

            return out;
        }

        /// <summary>Each pixel's background (word_letters.background): an opening under light letters, a closing
        /// under dark ones, channel by channel.</summary>
        MCPart Background(const MCPart& big, bool bright)
        {
            MCPart out{big.Width, big.Height, std::vector<MCRgb>(big.Pixels.size())};

            for (size_t c = 0; c < Channels; ++c)
            {
                MCPlane plane(big.Width, big.Height);

                for (size_t i = 0; i < big.Pixels.size(); ++i)
                {
                    plane.Values[i] = big.Pixels[i][c];
                }

                const MCPlane done = Filtered(Filtered(plane, BackgroundReach, !bright), BackgroundReach, bright);

                for (size_t i = 0; i < big.Pixels.size(); ++i)
                {
                    out.Pixels[i][c] = done.Values[i];
                }
            }

            return out;
        }

        MCRgb MedianOf(const std::vector<MCRgb>& colours)
        {
            MCRgb out{};

            for (size_t c = 0; c < Channels; ++c)
            {
                std::vector<double> values;

                for (const MCRgb& colour : colours)
                {
                    values.push_back(colour[c]);
                }

                out[c] = Median(values);
            }

            return out;
        }

        double SumOf(const MCRgb& colour)
        {
            return colour[0] + colour[1] + colour[2];
        }

        /// <summary>How far a pixel is from its background toward the ink (word_letters.share_of).</summary>
        double ShareOf(const MCRgb& pixel, const MCRgb& background, const MCRgb& ink)
        {
            double along = 0.0;
            double way = 0.0;

            for (size_t c = 0; c < Channels; ++c)
            {
                along += (pixel[c] - background[c]) * (ink[c] - background[c]);
                way += (ink[c] - background[c]) * (ink[c] - background[c]);
            }

            return std::clamp(along / std::max(way, 1.0), 0.0, 1.0);
        }

        /// <summary>A plane moved right and down by fractions (word_letters.moved_by), zero where nothing comes in.</summary>
        MCPlane MovedBy(const MCPlane& plane, double dx, double dy)
        {
            constexpr int32_t Pad = 2;
            const auto at = [&](int32_t x, int32_t y)
            {
                x -= Pad;
                y -= Pad;
                return plane.Inside(x, y) ? plane.At(x, y) : 0.0;
            };

            MCPlane out(plane.Width, plane.Height);

            for (int32_t y = 0; y < plane.Height; ++y)
            {
                for (int32_t x = 0; x < plane.Width; ++x)
                {
                    const double sy = y - dy + Pad;
                    const double sx = x - dx + Pad;
                    const auto ty = static_cast<int32_t>(std::floor(sy));
                    const auto tx = static_cast<int32_t>(std::floor(sx));
                    const double fy = sy - ty;
                    const double fx = sx - tx;
                    out.At(x, y) = (at(tx, ty) * (1 - fx) + at(tx + 1, ty) * fx) * (1 - fy) +
                                   (at(tx, ty + 1) * (1 - fx) + at(tx + 1, ty + 1) * fx) * fy;
                }
            }

            return out;
        }

        /// <summary>The rows a line of letters fills (word_letters.letter_band): the longest run of rows holding enough
        /// letter pixels (the later of equal runs).</summary>
        std::vector<bool> LetterBand(const MCPlane& cover)
        {
            std::vector<int32_t> profile(static_cast<size_t>(cover.Height));

            for (int32_t y = 0; y < cover.Height; ++y)
            {
                for (int32_t x = 0; x < cover.Width; ++x)
                {
                    profile[static_cast<size_t>(y)] += cover.At(x, y) >= LetterShare ? 1 : 0;
                }
            }

            const int32_t most = std::max(*std::ranges::max_element(profile), 1);
            std::pair<int32_t, int32_t> best{0, 0};
            std::optional<int32_t> start;

            for (int32_t row = 0; row <= cover.Height; ++row)
            {
                const bool on = row < cover.Height && profile[static_cast<size_t>(row)] >= BandShare * most;

                if (on && !start.has_value())
                {
                    start = row;
                }
                else if (!on && start.has_value())
                {
                    best = std::max(best, std::pair<int32_t, int32_t>{row - *start, *start});
                    start.reset();
                }
            }

            std::vector<bool> band(static_cast<size_t>(cover.Height));

            for (int32_t row = best.second; row < best.second + best.first; ++row)
            {
                band[static_cast<size_t>(row)] = true;
            }

            return band;
        }

        /// <summary>A mark's letters (word_letters.find_letters, one word, read left to right); none without any.</summary>
        std::optional<MCLetters> FindLetters(const MCArt& art, MCMarkKind kind, const MCBox& region)
        {
            const auto [x0, y0, x1, y1] = region;
            const int32_t reach = BackgroundReach + 1;
            const int32_t bigX0 = std::max(x0 - reach, 0);
            const int32_t bigY0 = std::max(y0 - reach, 0);
            const int32_t bigX1 = std::min(x1 + reach, art.Width());
            const int32_t bigY1 = std::min(y1 + reach, art.Height());

            if (x0 < 0 || y0 < 0 || x1 > art.Width() || y1 > art.Height() || x1 <= x0 || y1 <= y0)
            {
                return std::nullopt;
            }

            const MCPart big = PartOf(art, bigX0, bigY0, bigX1, bigY1);
            const MCPart part = PartOf(art, x0, y0, x1, y1);
            const int32_t left = x0 - bigX0;
            const int32_t top = y0 - bigY0;
            const auto inside = [&](const MCPart& whole)
            {
                MCPart out{part.Width, part.Height, {}};

                for (int32_t y = 0; y < part.Height; ++y)
                {
                    for (int32_t x = 0; x < part.Width; ++x)
                    {
                        out.Pixels.push_back(whole.At(left + x, top + y));
                    }
                }

                return out;
            };

            MCPart background{part.Width, part.Height, std::vector<MCRgb>(part.Pixels.size())};

            if (kind == MCMarkKind::Tag)
            {
                // word_letters.row_background: each row's median past its 50th percentile, away from the dark letters.
                for (int32_t y = 0; y < part.Height; ++y)
                {
                    std::vector<double> lum;

                    for (int32_t x = 0; x < part.Width; ++x)
                    {
                        lum.push_back(SumOf(part.At(x, y)));
                    }

                    std::vector<double> sorted = lum;
                    const double edge = Percentile(sorted, RowGround);
                    std::vector<MCRgb> side;

                    for (int32_t x = 0; x < part.Width; ++x)
                    {
                        if (lum[static_cast<size_t>(x)] >= edge)
                        {
                            side.push_back(part.At(x, y));
                        }
                    }

                    const MCRgb row = MedianOf(side);

                    for (int32_t x = 0; x < part.Width; ++x)
                    {
                        background.At(x, y) = row;
                    }
                }
            }
            else
            {
                background = inside(Background(big, true));
            }

            std::vector<double> contrast(part.Pixels.size());

            for (size_t i = 0; i < part.Pixels.size(); ++i)
            {
                for (size_t c = 0; c < Channels; ++c)
                {
                    contrast[i] += std::fabs(part.Pixels[i][c] - background.Pixels[i][c]);
                }
            }

            const double most = *std::ranges::max_element(contrast);
            std::vector<MCRgb> farthest;

            for (size_t i = 0; i < part.Pixels.size(); ++i)
            {
                if (contrast[i] >= InkShare * most)
                {
                    farthest.push_back(part.Pixels[i]);
                }
            }

            MCLetters out;
            out.Ink = MedianOf(farthest);
            MCPlane cover(part.Width, part.Height);

            for (size_t i = 0; i < part.Pixels.size(); ++i)
            {
                cover.Values[i] = ShareOf(part.Pixels[i], background.Pixels[i], out.Ink);
            }

            if (kind == MCMarkKind::Pin)
            {
                // The drop shadow: the darkest pixels round the letters, against their ground with the strokes taken
                // away.
                const MCPart dark = inside(Background(big, false));
                const MCPlane near = Filtered(cover, ShadowReach, true);
                double darkest = -std::numeric_limits<double>::infinity();

                for (size_t i = 0; i < part.Pixels.size(); ++i)
                {
                    if (near.Values[i] > LetterShare)
                    {
                        darkest = std::max(darkest, SumOf(dark.Pixels[i]) - SumOf(part.Pixels[i]));
                    }
                }

                std::vector<MCRgb> shade;
                std::vector<double> others;

                for (size_t i = 0; i < part.Pixels.size(); ++i)
                {
                    const double darker = SumOf(dark.Pixels[i]) - SumOf(part.Pixels[i]);

                    if (near.Values[i] > LetterShare && cover.Values[i] < EraseShare &&
                        darker >= ShadowInkShare * darkest)
                    {
                        shade.push_back(part.Pixels[i]);
                    }

                    if (cover.Values[i] < EraseShare)
                    {
                        others.push_back(SumOf(part.Pixels[i]));
                    }
                }

                if (!shade.empty())
                {
                    out.ShadowInk = MedianOf(shade);
                }

                if (out.ShadowInk.has_value() &&
                    Percentile(others, ShadowGround) - SumOf(*out.ShadowInk) < ShadowDarker)
                {
                    out.ShadowInk.reset();
                }

                if (out.ShadowInk.has_value())
                {
                    MCPlane shadow(part.Width, part.Height);

                    for (size_t i = 0; i < part.Pixels.size(); ++i)
                    {
                        shadow.Values[i] = cover.Values[i] < LetterShare && near.Values[i] > LetterShare
                                               ? ShareOf(part.Pixels[i], dark.Pixels[i], *out.ShadowInk)
                                               : 0.0;
                    }

                    // word_letters.shadow_offset: where the letters leave it seen, the shadow most like them moved.
                    std::optional<std::tuple<double, double, double>> best;

                    for (int32_t i = 0; i < ShadowOffsetSteps; ++i)
                    {
                        for (int32_t j = 0; j < ShadowOffsetSteps; ++j)
                        {
                            const double dx = i * ShadowOffsetStep;
                            const double dy = j * ShadowOffsetStep;
                            const MCPlane moved = MovedBy(cover, dx, dy);
                            double error = 0.0;

                            for (size_t k = 0; k < moved.Values.size(); ++k)
                            {
                                const double miss = moved.Values[k] - shadow.Values[k];
                                error += cover.Values[k] < LetterShare ? miss * miss : 0.0;
                            }

                            if (!best.has_value() || error < std::get<0>(*best))
                            {
                                best = {error, dx, dy};
                            }
                        }
                    }

                    out.Offset = {std::get<1>(*best), std::get<2>(*best)};

                    if (std::max((*out.Offset)[0], (*out.Offset)[1]) < ShadowLeast)
                    {
                        out.ShadowInk.reset();
                        out.Offset.reset();
                    }
                }
            }

            const std::vector<bool> band = LetterBand(cover);
            bool any = false;
            MCBox box{part.Width, part.Height, -1, -1};

            for (int32_t y = 0; y < part.Height; ++y)
            {
                for (int32_t x = 0; x < part.Width; ++x)
                {
                    if (band[static_cast<size_t>(y)] && cover.At(x, y) >= LetterShare)
                    {
                        box = {std::min(box[0], x), std::min(box[1], y), std::max(box[2], x), std::max(box[3], y)};
                        any = true;
                    }
                }
            }

            if (!any)
            {
                return std::nullopt;
            }

            out.Box = box;
            return out;
        }

        /// <summary>A mark's letters' coverage at a size (the tools' word_cover, as MCMapPictureData holds them): the
        /// size's own, else the nearest size's stretched to it (bilinear); none for a text it lacks.</summary>
        std::optional<MCPlane> LetterCover(MCMarkKind kind, std::string_view text, int32_t width, int32_t height)
        {
            const MCMapPictureData::MCLetterCover* nearest = nullptr;
            int32_t nearestMiss = std::numeric_limits<int32_t>::max();
            constexpr double Most = 255.0;

            for (const MCMapPictureData::MCLetterCover& cover : MCMapPictureData::LetterCovers)
            {
                if (cover.Kind != kind || cover.Text != text)
                {
                    continue;
                }

                const int32_t miss = std::abs(cover.Width - width) + std::abs(cover.Height - height);

                if (miss < nearestMiss)
                {
                    nearest = &cover;
                    nearestMiss = miss;
                }
            }

            if (nearest == nullptr)
            {
                return std::nullopt;
            }

            MCPlane levels(nearest->Width, nearest->Height);

            for (size_t i = 0; i < levels.Values.size(); ++i)
            {
                // As the tools read Pillow's picture: float32.
                levels.Values[i] = static_cast<float>(nearest->Levels[i] / Most);
            }

            if (nearestMiss == 0)
            {
                return levels;
            }

            MCPlane out(width, height);

            for (int32_t y = 0; y < height; ++y)
            {
                for (int32_t x = 0; x < width; ++x)
                {
                    out.At(x, y) = Bilinear(levels, (x + 0.5) * nearest->Width / width - 0.5,
                                            (y + 0.5) * nearest->Height / height - 0.5);
                }
            }

            return out;
        }

        /// <summary>A mark's word drawn again over its letters' box (word_letters.draw_words): the drop shadow, then
        /// the letters.</summary>
        bool DrawnWord(MCImage& out, MCMarkKind kind, std::string_view text, const MCBox& region,
                       const MCLetters& letters)
        {
            const auto [bx0, by0, bx1, by1] = letters.Box;
            const int32_t width = (bx1 - bx0 + 1) * Scale;
            const int32_t height = (by1 - by0 + 1) * Scale;
            const std::optional<MCPlane> cover = LetterCover(kind, text, width, height);

            if (!cover.has_value())
            {
                return false;
            }

            const int32_t areaX = region[0] * Scale;
            const int32_t areaY = region[1] * Scale;
            const int32_t areaWidth = (region[2] - region[0]) * Scale;
            const int32_t areaHeight = (region[3] - region[1]) * Scale;
            const int32_t top = by0 * Scale;
            const int32_t left = bx0 * Scale;
            const auto inArea = [&](int32_t x, int32_t y)
            {
                return x >= 0 && y >= 0 && x < areaWidth && y < areaHeight && areaX + x < out.Width &&
                       areaY + y < out.Height && areaX + x >= 0 && areaY + y >= 0;
            };

            if (letters.Offset.has_value() && letters.ShadowInk.has_value())
            {
                const auto dx = static_cast<int32_t>(RoundHalfEven((*letters.Offset)[0] * Scale));
                const auto dy = static_cast<int32_t>(RoundHalfEven((*letters.Offset)[1] * Scale));
                MCPlane shade(areaWidth, areaHeight);

                for (int32_t y = 0; y < height && top + y < areaHeight; ++y)
                {
                    for (int32_t x = 0; x < width && left + x < areaWidth; ++x)
                    {
                        // Moved within the area as numpy's roll moves it: what leaves one side comes in the other.
                        shade.At(((left + x + dx) % areaWidth + areaWidth) % areaWidth,
                                 ((top + y + dy) % areaHeight + areaHeight) % areaHeight) = cover->At(x, y);
                    }
                }

                for (int32_t y = 0; y < areaHeight; ++y)
                {
                    for (int32_t x = 0; x < areaWidth; ++x)
                    {
                        if (inArea(x, y))
                        {
                            PaintAt(out, areaX + x, areaY + y, *letters.ShadowInk, shade.At(x, y));
                        }
                    }
                }
            }

            for (int32_t y = 0; y < height; ++y)
            {
                for (int32_t x = 0; x < width; ++x)
                {
                    if (inArea(left + x, top + y))
                    {
                        PaintAt(out, areaX + left + x, areaY + top + y, letters.Ink, cover->At(x, y));
                    }
                }
            }

            return true;
        }

        std::string_view KindName(MCMarkKind kind)
        {
            return kind == MCMarkKind::Tag ? "tag" : "pin";
        }
    }

    void Marked(MCImage& out, const MCRgbPicture& briefing, std::vector<std::string>& notes)
    {
        const MCArt art(briefing);
        std::vector<MCFitted> fits;
        MCMask stamps(art.Width(), art.Height());

        for (MCMark& mark : Found(art))
        {
            const auto known =
                std::ranges::find_if(MCMapPictureData::KnownMarks, [&](const MCMapPictureData::MCKnownMark& entry)
                                     { return entry.Kind == mark.Kind && entry.Key == mark.Key; });

            if (known == MCMapPictureData::KnownMarks.end())
            {
                notes.push_back(std::format("a {} at {}, {} reads as none of the 1998 marks: left out",
                                            KindName(mark.Kind), mark.Letters[0], mark.Letters[1]));
                continue;
            }

            mark.Text = known->Text;
            std::optional<MCFitted> fitted = Outline(art, mark);

            if (!fitted.has_value())
            {
                notes.push_back(std::format("{} {} at {}, {} fits no 1998 stamp: left out", KindName(mark.Kind),
                                            mark.Text, mark.Anchor()[0], mark.Anchor()[1]));
                continue;
            }

            const MCFootprint& pixels = fitted->Pixels;

            for (int32_t y = 0; y < pixels.Shape.Height; ++y)
            {
                for (int32_t x = 0; x < pixels.Shape.Width; ++x)
                {
                    if (pixels.Shape.At(x, y) != 0)
                    {
                        stamps.At(pixels.X0 + x, pixels.Y0 + y) = 1;
                    }
                }
            }

            fits.push_back(std::move(*fitted));
        }

        if (const std::optional<MCMask> zone = Zone(art, stamps); zone.has_value())
        {
            DrawnZone(out, ZoneDistance(*zone));
        }

        DrawnRoutes(out, Arrows(art));

        for (const MCFitted& fitted : fits)
        {
            DrawnMark(out, fitted);
            const MCBox region = fitted.Mark.Region();
            std::optional<MCLetters> letters = FindLetters(art, fitted.Mark.Kind, region);

            if (!letters.has_value())
            {
                notes.push_back(std::format("{} {}'s letters not found: drawn without them", KindName(fitted.Mark.Kind),
                                            fitted.Mark.Text));
                continue;
            }

            if (fitted.Mark.Kind == MCMarkKind::Pin && letters->Offset.has_value())
            {
                *letters->Offset = {(*letters->Offset)[0] * PinShadowShare, (*letters->Offset)[1] * PinShadowShare};
            }

            if (!DrawnWord(out, fitted.Mark.Kind, fitted.Mark.Text, region, *letters))
            {
                notes.push_back(std::format("{} {}'s letters have no drawing: drawn without them",
                                            KindName(fitted.Mark.Kind), fitted.Mark.Text));
            }
        }
    }
}
