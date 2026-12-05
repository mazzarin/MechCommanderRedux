#include "stdafx.h"
#include "ui/MCRmlArt.h"
#include "lib/MCFile.h"
#include "lib/MCFilesAhead.h"
#include "lib/MCFirstUse.h"
#include "logistics/MCLogPort.h"
#include "main/MCLogMech.h"
#include "main/MCLogVehicle.h"
#include "lib/MCFitIniFile.h"
#include "main/MCFanCampaign.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCLogistics.h"
#include "main/MCLogisticsShared.h"
#include "mission/MCMission.h"
#include "platform/MCSdlHandle.h"
#include "sprite/MCBc7.h"
#include "sprite/MCHdArt.h"
#include "sprite/MCShapeFile.h"
#include "sprite/MCSpriteMath.h"
#include "ui/MCRmlSystem.h"
#include "vfx/MCAgShape.h"
#include "vfx/MCVfxFunctions.h"

#include <RmlUi/Core/ComputedValues.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Property.h>
#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/Spritesheet.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/StyleSheet.h>
#include <RmlUi/Core/StyleSheetTypes.h>
#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/URL.h>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <set>
#include <thread>

namespace
{
    /// <summary>A TGA's colour map: at +0x12, 256 colours of blue, green and red (MCGuiPort::Init reads it so).</summary>
    constexpr size_t ColorMapAt = 0x12;
    constexpr size_t ColorBytes = 3;
    constexpr size_t ColorCount = 256;

    /// <summary>The key colour (the palette's 63,0,63): its red and blue at least this, without green.</summary>
    constexpr uint8_t KeyLeast = 0xf8;

    constexpr size_t PixelBytes = 4;
    constexpr uint8_t Opaque = 255;

    /// <summary>A decorator that draws nothing (a box with no picture).</summary>
    constexpr std::string_view NoPicture = "none";
    /// <summary>A map's briefing picture in its box: at its own shape (fit, not fill), at the box's top left.</summary>
    constexpr std::string_view TerrainPictureFormat = "image({}{} contain left top)";

    /// <summary>A TGA as the logistics screens read it, with its colour map.</summary>
    struct MCArtPicture
    {
        int32_t Width = 0;
        int32_t Height = 0;
        std::vector<uint8_t> Pixels;
        std::array<SDL_Color, ColorCount> Colors{};
    };

    bool IsKey(const SDL_Color& color)
    {
        return color.r >= KeyLeast && color.b >= KeyLeast && color.g == 0;
    }

    /// <summary>The art file a picture's name stands for (under ArtPath, its folders apart by backslashes).</summary>
    std::expected<std::string, std::string> ArtFile(std::string_view name)
    {
        if (name.empty() || name.find("..") != std::string_view::npos || name.find(':') != std::string_view::npos ||
            name.front() == '/' || name.front() == '\\')
        {
            return std::unexpected(std::format("'{}' isn't the name of a picture in the game's art", name));
        }

        std::string file = std::format("{}{}.tga", std::string_view(ArtPath), name);
        std::ranges::replace(file, '/', '\\');
        return file;
    }

    /// <summary>
    /// The missions' briefing maps' files found (MapFile's), until the menus stop (MCRmlArt::Forget).
    /// </summary>
    std::map<std::string, std::string, std::less<>>& MapFiles()
    {
        static std::map<std::string, std::string, std::less<>> files;
        return files;
    }

    /// <summary>
    /// Port-only (SPEC-campaigns.md): between a <c>map:</c> source's mission and the package whose data it's read from
    /// (MCRmlArt::MapSource), and between that package and a game path read from its data.
    /// </summary>
    constexpr char CampaignMark = '@';
    /// <summary>The longest map name a mission file gives (GetCurrentMission's, MCLogistics::BriefingMapFile's).</summary>
    constexpr size_t MapFileChars = 0xff;

    /// <summary>
    /// The readers of the campaigns' data not in play the pictures are read from, by package ("" the release's own),
    /// while a picture reads through one (the game's thread's).
    /// </summary>
    std::map<std::string, std::weak_ptr<MCFanCampaign::MCReader>, std::less<>>& CampaignReaders()
    {
        static std::map<std::string, std::weak_ptr<MCFanCampaign::MCReader>, std::less<>> readers;
        return readers;
    }

    /// <summary>The reader of package <paramref name="package"/>'s data ("" the release's own), made if none reads now.</summary>
    std::shared_ptr<MCFanCampaign::MCReader> CampaignReader(std::string_view package)
    {
        std::weak_ptr<MCFanCampaign::MCReader>& kept = CampaignReaders()[std::string(package)];

        if (std::shared_ptr<MCFanCampaign::MCReader> reader = kept.lock(); reader != nullptr)
        {
            return reader;
        }

        auto reader = std::make_shared<MCFanCampaign::MCReader>(package.empty() ? std::nullopt
                                                                                : std::optional(std::string(package)));
        kept = reader;
        return reader;
    }

    /// <summary>
    /// A game path read from a campaign's data not in play (MapFile's): its package ("" the release's own) and the
    /// path; none for one of the data in play.
    /// </summary>
    std::optional<std::pair<std::string_view, std::string_view>> InCampaign(std::string_view path)
    {
        const size_t mark = path.find(CampaignMark);
        return mark != std::string_view::npos ? std::optional(std::pair{path.substr(0, mark), path.substr(mark + 1)})
                                              : std::nullopt;
    }

    /// <summary>The map a mission file names (its Campaign block's MapFile), read through <paramref name="reader"/>.</summary>
    std::optional<std::string> MapNameIn(MCFanCampaign::MCReader& reader, std::string_view scenario)
    {
        const std::string path = GamePath(MissionPath, scenario, ".fit");
        std::optional<std::vector<uint8_t>> bytes = reader.Read(path);
        MCFitIniFile file;
        std::string map;

        if (!bytes.has_value() || file.OpenImage(path, std::move(*bytes)) != 0 || file.SeekBlock("Campaign") != 0 ||
            !ReadText(file, "MapFile", MapFileChars, map))
        {
            return std::nullopt;
        }

        return map;
    }

    /// <summary>
    /// The briefing map a mission's name stands for (its mission file's MapFile's <c>.log.tga</c>); port-only, a
    /// campaign's not in play (<c>mis0101@dh42</c>, MCRmlArt::MapSource's) read through its reader, its path marked so.
    /// </summary>
    std::expected<std::string, std::string> MapFile(std::string_view scenario)
    {
        const size_t mark = scenario.find(CampaignMark);
        const std::string_view mission = scenario.substr(0, mark);
        const std::optional<std::string_view> package =
            mark != std::string_view::npos ? std::optional(scenario.substr(mark + 1)) : std::nullopt;

        if (mission.empty() || mission.find_first_of(":/\\.") != std::string_view::npos ||
            (package.has_value() && !package->empty() && !MCFanCampaign::IsId(*package)))
        {
            return std::unexpected(std::format("'{}' isn't the name of a mission", scenario));
        }

        // Port-only: each mission's map kept, its mission file read once (the game's thread's, as its read).
        if (const auto kept = MapFiles().find(scenario); kept != MapFiles().end())
        {
            return kept->second;
        }

        std::optional<std::string> path;

        if (!package.has_value())
        {
            path = MCLogistics::BriefingMapFile(mission);
        }
        else if (const std::optional<std::string> map = MapNameIn(*CampaignReader(*package), mission); map.has_value())
        {
            path = std::format("{}{}{}", *package, CampaignMark, GamePath(TerrainPath, *map, ".log.tga"));
        }

        if (path.has_value())
        {
            MapFiles().emplace(std::string(scenario), *path);
            return std::move(*path);
        }

        return std::unexpected(std::format("the mission {} names no map", scenario));
    }

    /// <summary>
    /// The briefing map a map file's name stands for (<c>terrain:</c>): its <c>.log.tga</c> under TerrainPath, as the
    /// room's 1998 screen read it.
    /// </summary>
    std::expected<std::string, std::string> TerrainFile(std::string_view map)
    {
        if (map.empty() || map.find("..") != std::string_view::npos ||
            map.find_first_of(":/\\") != std::string_view::npos)
        {
            return std::unexpected(std::format("'{}' isn't the name of a map", map));
        }

        return GamePath(TerrainPath, map, ".log.tga");
    }

    /// <summary>The picture a source names: <c>art:</c>'s, <c>map:</c>'s or <c>terrain:</c>'s file.</summary>
    std::expected<std::string, std::string> GameFile(std::string_view source)
    {
        if (source.starts_with(MCRmlArt::MapScheme))
        {
            return MapFile(source.substr(MCRmlArt::MapScheme.size()));
        }

        if (source.starts_with(MCRmlArt::TerrainScheme))
        {
            return TerrainFile(source.substr(MCRmlArt::TerrainScheme.size()));
        }

        return ArtFile(source.substr(MCRmlArt::Scheme.size()));
    }

    /// <summary>Why a game file the menus name can't be read.</summary>
    std::string NotInGameFiles(std::string_view path)
    {
        return std::format("{} isn't in the game's files", path);
    }

    /// <summary>
    /// The game's file <paramref name="path"/>, read as the logistics screens read their art (the game's thread).
    /// </summary>
    std::expected<std::vector<uint8_t>, std::string> ReadGameBytes(const std::string& path)
    {
        // Port-only (SPEC-campaigns.md): a campaign's not in play, through its reader.
        if (const auto campaign = InCampaign(path); campaign.has_value())
        {
            std::optional<std::vector<uint8_t>> bytes = CampaignReader(campaign->first)->Read(campaign->second);
            return bytes.has_value() ? std::expected<std::vector<uint8_t>, std::string>(std::move(*bytes))
                                     : std::unexpected(NotInGameFiles(path));
        }

        MCShapeFile file;

        if (file.Open(path) != 0)
        {
            return std::unexpected(NotInGameFiles(path));
        }

        std::vector<uint8_t> data(file.FileSize());
        file.Read(data);
        file.Close();
        return data;
    }

    /// <summary>
    /// The TGA <paramref name="data"/> (the file <paramref name="path"/>'s) as a picture with its colours; any thread.
    /// </summary>
    std::expected<MCArtPicture, std::string> ParseArt(std::span<const uint8_t> data, std::string_view path)
    {
        const MCLogTga tga = ReadLogTga(data);

        if (tga.Width <= 0 || tga.Height <= 0 || tga.Pixels.empty() ||
            data.size() < ColorMapAt + ColorCount * ColorBytes)
        {
            return std::unexpected(std::format("{} is too short for its picture", path));
        }

        MCArtPicture picture{.Width = tga.Width, .Height = tga.Height};
        picture.Pixels.assign(tga.Pixels.begin(), tga.Pixels.end());

        for (size_t entry = 0; entry < ColorCount; ++entry)
        {
            const uint8_t* color = data.data() + ColorMapAt + entry * ColorBytes;
            picture.Colors[entry] = SDL_Color{color[2], color[1], color[0], Opaque};
        }

        return picture;
    }

    /// <summary>Whether <paramref name="source"/> is one of a map's pictures (<c>map:</c>'s, <c>terrain:</c>'s).</summary>
    bool IsMapPicture(std::string_view source)
    {
        return source.starts_with(MCRmlArt::MapScheme) || source.starts_with(MCRmlArt::TerrainScheme);
    }

    /// <summary>
    /// Port-only: a map's picture just read, noted for the map's own HD copy (which the pack's lack of one leaves to
    /// show), which is read from now off the game's thread. The game's thread.
    /// </summary>
    void NoteIfMapPicture(std::string_view source, const std::string& path, const MCArtPicture& picture)
    {
        if (IsMapPicture(source))
        {
            MCHdArt::NoteMapPicture(path, picture.Pixels, picture.Width, picture.Height);
        }
    }

    /// <summary>
    /// The game's picture <paramref name="source"/> names (<c>art:</c>'s, <c>map:</c>'s or <c>terrain:</c>'s), with its
    /// colours.
    /// </summary>
    std::expected<MCArtPicture, std::string> ReadArt(std::string_view source)
    {
        const std::expected<std::string, std::string> path = GameFile(source);

        if (!path)
        {
            return std::unexpected(path.error());
        }

        const std::expected<std::vector<uint8_t>, std::string> data = ReadGameBytes(*path);

        if (!data)
        {
            return std::unexpected(data.error());
        }

        std::expected<MCArtPicture, std::string> picture = ParseArt(*data, *path);

        if (picture)
        {
            NoteIfMapPicture(source, *path, *picture);
        }

        return picture;
    }

    /// <summary>The 1998 picture in its colours, premultiplied (its key transparent).</summary>
    std::vector<uint8_t> Coloured(const MCArtPicture& picture)
    {
        std::vector<uint8_t> rgba(picture.Pixels.size() * PixelBytes);

        for (size_t i = 0; i < picture.Pixels.size(); ++i)
        {
            const SDL_Color& color = picture.Colors[picture.Pixels[i]];

            if (!IsKey(color))
            {
                rgba[i * PixelBytes] = color.r;
                rgba[i * PixelBytes + 1] = color.g;
                rgba[i * PixelBytes + 2] = color.b;
                rgba[i * PixelBytes + 3] = Opaque;
            }
        }

        return rgba;
    }

    /// <summary>The 1998 picture in its colours as a texture (drawn by its pixels).</summary>
    MCRmlRecorder::MCLoaded ColouredTexture(const MCArtPicture& picture)
    {
        return MCRmlRecorder::MCLoaded{
            .Texture = MCRmlRecorder::MakeTexture(picture.Width, picture.Height, Coloured(picture), false),
            .Width = picture.Width,
            .Height = picture.Height,
        };
    }

    /// <summary>An HD copy's colours' shape: their size, HD pixels per 1998 pixel, and format.</summary>
    struct MCHdShape
    {
        int32_t Width = 0;
        int32_t Height = 0;
        int32_t Scale = 1;
        MCHdArt::ColorFormat Format = MCHdArt::ColorFormat::Rgba8;
    };

    /// <summary>
    /// The pack's HD copy of <paramref name="picture"/>: its shape and its colours as the cache holds them (valid until
    /// the cache next changes); none without one. The game's thread's.
    /// </summary>
    std::optional<std::pair<MCHdShape, std::span<const uint8_t>>> FindHd(const MCArtPicture& picture)
    {
        const std::shared_ptr<const MCHdArt::Frame> frame =
            MCHdArt::FindPicture(picture.Pixels, picture.Width, picture.Height);

        if (frame == nullptr || frame->OriginalWidth() != picture.Width || frame->OriginalHeight() != picture.Height)
        {
            return std::nullopt;
        }

        return std::pair(MCHdShape{frame->Width, frame->Height, std::max(frame->Scale, 1), frame->Format},
                         MCHdArt::ColorsOf(*frame));
    }

    /// <summary>
    /// An HD frame's <paramref name="colors"/> (premultiplied, as <paramref name="shape"/> says) in RGBA8; empty when they
    /// don't make its size. Any thread.
    /// </summary>
    std::vector<uint8_t> DecodedColors(const MCHdShape& shape, std::span<const uint8_t> colors)
    {
        const size_t bytes = static_cast<size_t>(shape.Width) * static_cast<size_t>(shape.Height) * PixelBytes;
        std::vector<uint8_t> rgba;

        if (shape.Format == MCHdArt::ColorFormat::Rgba8 && colors.size() >= bytes)
        {
            rgba.assign(colors.begin(), colors.begin() + static_cast<ptrdiff_t>(bytes));
        }
        else if (shape.Format == MCHdArt::ColorFormat::Bc7 && !colors.empty())
        {
            rgba = MCBc7::Decode(colors, shape.Width, shape.Height);
        }

        if (rgba.size() != bytes)
        {
            rgba.clear();
        }

        return rgba;
    }

    /// <summary>
    /// The HD copy of <paramref name="picture"/> shaped <paramref name="shape"/> from its <paramref name="colors"/>, in
    /// RGBA8, its key pixels left out; none when they don't make one. Any thread.
    /// </summary>
    std::optional<MCRmlRecorder::MCLoaded> MakeHdCopy(const MCArtPicture& picture, const MCHdShape& shape,
                                                      std::span<const uint8_t> colors)
    {
        std::vector<uint8_t> rgba = DecodedColors(shape, colors);

        if (rgba.empty())
        {
            return std::nullopt;
        }

        for (int32_t y = 0; y < shape.Height; ++y)
        {
            for (int32_t x = 0; x < shape.Width; ++x)
            {
                const size_t original = static_cast<size_t>(y / shape.Scale) * static_cast<size_t>(picture.Width) +
                                        static_cast<size_t>(x / shape.Scale);

                if (IsKey(picture.Colors[picture.Pixels[original]]))
                {
                    const size_t at =
                        (static_cast<size_t>(y) * static_cast<size_t>(shape.Width) + static_cast<size_t>(x)) *
                        PixelBytes;
                    std::fill_n(rgba.begin() + static_cast<ptrdiff_t>(at), PixelBytes, uint8_t{0});
                }
            }
        }

        return MCRmlRecorder::MCLoaded{
            .Texture = MCRmlRecorder::MakeTexture(shape.Width, shape.Height, std::move(rgba), true),
            .Width = picture.Width,
            .Height = picture.Height,
        };
    }

    /// <summary>
    /// The pack's HD copy of <paramref name="picture"/>, made now; none without one. The game's thread's.
    /// </summary>
    std::optional<MCRmlRecorder::MCLoaded> HdCopy(const MCArtPicture& picture)
    {
        const std::optional<std::pair<MCHdShape, std::span<const uint8_t>>> found = FindHd(picture);
        return found.has_value() ? MakeHdCopy(picture, found->first, found->second) : std::nullopt;
    }
}

namespace
{
    /// <summary>A PNG's width and height, from its header (its IHDR chunk, first after the signature).</summary>
    constexpr size_t PngWidthAt = 16;
    constexpr size_t PngHeaderBytes = 24;
    constexpr std::array<uint8_t, 8> PngSignature = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    /// <summary>The folder beside an app picture its HD copy is in.</summary>
    constexpr std::string_view HdFolder = "hd";

    uint32_t BigEndian(const std::vector<char>& bytes, size_t at)
    {
        uint32_t value = 0;

        for (size_t i = 0; i < sizeof(uint32_t); ++i)
        {
            value = (value << CHAR_BIT) | static_cast<uint8_t>(bytes[at + i]);
        }

        return value;
    }

    std::expected<SDL_Point, std::string> PngSize(const std::vector<char>& bytes, std::string_view path)
    {
        if (bytes.size() < PngHeaderBytes ||
            !std::equal(PngSignature.begin(), PngSignature.end(), bytes.begin(),
                        [](uint8_t want, char have) { return static_cast<uint8_t>(have) == want; }))
        {
            return std::unexpected(std::format("the menus' picture {} isn't a PNG", path));
        }

        return SDL_Point{static_cast<int>(BigEndian(bytes, PngWidthAt)),
                         static_cast<int>(BigEndian(bytes, PngWidthAt + sizeof(uint32_t)))};
    }

    /// <summary>A PNG's pixels in RGBA8, premultiplied, smoothly filtered when drawn at another size.</summary>
    std::expected<std::shared_ptr<const MCUiTexture>, std::string> DecodePng(const std::vector<char>& bytes,
                                                                             std::string_view path)
    {
        // The stream is the load's to close (SDL's closeio).
        SDL_IOStream* stream = SDL_IOFromConstMem(bytes.data(), bytes.size());
        MCSdlHandle<SDL_Surface> loaded(stream != nullptr ? SDL_LoadPNG_IO(stream, true) : nullptr);
        MCSdlHandle<SDL_Surface> rgba(loaded != nullptr ? SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32)
                                                        : nullptr);
        loaded.reset();

        if (rgba == nullptr)
        {
            return std::unexpected(std::format("the menus' picture {} can't be read: {}", path, SDL_GetError()));
        }

        std::vector<uint8_t> pixels(static_cast<size_t>(rgba->w) * static_cast<size_t>(rgba->h) * PixelBytes);

        for (int y = 0; y < rgba->h; ++y)
        {
            const auto* row = static_cast<const uint8_t*>(rgba->pixels) + static_cast<ptrdiff_t>(y) * rgba->pitch;

            for (int x = 0; x < rgba->w; ++x)
            {
                const uint8_t* from = row + static_cast<size_t>(x) * PixelBytes;
                uint8_t* to = pixels.data() + (static_cast<size_t>(y) * static_cast<size_t>(rgba->w) + x) * PixelBytes;
                const uint32_t alpha = from[3];

                for (size_t c = 0; c < 3; ++c)
                {
                    to[c] = static_cast<uint8_t>((from[c] * alpha + Opaque / 2) / Opaque);
                }

                to[3] = from[3];
            }
        }

        const int width = rgba->w;
        const int height = rgba->h;
        rgba.reset();
        return MCRmlRecorder::MakeTexture(width, height, std::move(pixels), true);
    }

    /// <summary>
    /// The app's picture <paramref name="path"/>, its HD copy in its place when asked and there (the 1998 file's header
    /// alone read then, for its size); any thread.
    /// </summary>
    std::expected<MCRmlRecorder::MCLoaded, std::string> LoadAppArt(std::string_view path, bool hd,
                                                                   const MCRmlFiles& files)
    {
        const std::string hdPath = MCRmlArt::HdPath(path);
        const bool hdCopy = hd && files.Has(hdPath);
        std::expected<std::vector<char>, std::string> bytes =
            hdCopy ? files.ReadStart(path, PngHeaderBytes) : files.ReadFile(path);

        if (!bytes)
        {
            return std::unexpected(bytes.error());
        }

        const std::expected<SDL_Point, std::string> size = PngSize(*bytes, path);

        if (!size)
        {
            return std::unexpected(size.error());
        }

        if (hdCopy)
        {
            const std::expected<std::vector<char>, std::string> hdBytes = files.ReadFile(hdPath);
            std::expected<std::shared_ptr<const MCUiTexture>, std::string> texture =
                hdBytes ? DecodePng(*hdBytes, hdPath) : std::unexpected(hdBytes.error());

            if (texture)
            {
                return MCRmlRecorder::MCLoaded{.Texture = std::move(*texture), .Width = size->x, .Height = size->y};
            }

            SDL_Log("Menus: %s; the 1998 picture drawn instead", texture.error().c_str());
            // The 1998 picture drawn: read whole now.
            bytes = files.ReadFile(path);

            if (!bytes)
            {
                return std::unexpected(bytes.error());
            }
        }

        auto texture = DecodePng(*bytes, path);

        if (!texture)
        {
            return std::unexpected(texture.error());
        }

        return MCRmlRecorder::MCLoaded{.Texture = std::move(*texture), .Width = size->x, .Height = size->y};
    }
}

namespace
{
    /// <summary>
    /// 1998's tile's outline: its size (a diagram's own block, a mech's or a vehicle's), a mech's locations and a
    /// vehicle's. 1998's tile drew a vehicle's block 11 pixels further right than a mech's, in a tile wider than the
    /// block; the outline is the block alone, so both are drawn at its left (at 11 a vehicle lost its right 11 columns).
    /// </summary>
    constexpr int32_t OutlineWidth = 0x19;
    constexpr int32_t OutlineHeight = 0x1e;
    constexpr int32_t MechLocations = 8;
    constexpr int32_t VehicleLocations = 5;
    /// <summary>The outline's ground (left transparent), and the colours the logistics screens show it in.</summary>
    constexpr uint8_t OutlineGround = 0xff;
    constexpr std::string_view LogisticsColors = "logart/lsrupm05";
    constexpr std::string_view MechKind = "mech";
    constexpr std::string_view VehicleKind = "vehicle";
    constexpr char Unhurt = '-';
    constexpr char NoLocation = 'x';
    constexpr char FirstFade = '0';

    /// <summary>
    /// Port-only: the logistics' colours the outlines are drawn in, kept once read (read ahead with a screen's
    /// pictures, MCRmlArt::ReadAhead), until the menus stop (MCRmlArt::Forget); any thread.
    /// </summary>
    struct MCOutlineColors
    {
        std::mutex Lock;
        std::optional<std::array<SDL_Color, ColorCount>> Colors;
    };

    MCOutlineColors& OutlineColors()
    {
        static MCOutlineColors colors;
        return colors;
    }

    void KeepOutlineColors(const std::array<SDL_Color, ColorCount>& colors)
    {
        MCOutlineColors& kept = OutlineColors();
        const std::scoped_lock lock(kept.Lock);
        kept.Colors = colors;
    }

    bool HasOutlineColors()
    {
        MCOutlineColors& kept = OutlineColors();
        const std::scoped_lock lock(kept.Lock);
        return kept.Colors.has_value();
    }

    /// <summary>The outlines' colours: kept, or read now (the game's thread's) and kept.</summary>
    std::expected<std::array<SDL_Color, ColorCount>, std::string> LogisticsOutlineColors()
    {
        {
            MCOutlineColors& kept = OutlineColors();
            const std::scoped_lock lock(kept.Lock);

            if (kept.Colors.has_value())
            {
                return *kept.Colors;
            }
        }

        std::expected<std::array<SDL_Color, ColorCount>, std::string> colors = MCRmlArt::Colors(LogisticsColors);

        if (colors)
        {
            KeepOutlineColors(*colors);
        }

        return colors;
    }

    char StateMark(std::optional<int32_t> state)
    {
        if (!state.has_value())
        {
            return NoLocation;
        }

        return *state < 0 ? Unhurt : static_cast<char>(FirstFade + *state);
    }

    /// <summary>A location's damage state (-1 unhurt) from its mark in a <c>unit:</c> source (StateMark's).</summary>
    int32_t MarkState(char mark)
    {
        return mark == Unhurt ? -1 : mark - FirstFade;
    }

    /// <summary>
    /// The icon shapes the outlines are drawn from: logistics', or in a mission the art it kept from logistics
    /// (MCMission::KeptLogisticsArt: the results' salvage and best pilot); none without either.
    /// </summary>
    std::shared_ptr<const MCLogisticsArtFiles> IconShapes()
    {
        if (const std::shared_ptr<MCLogistics> logistics = GlobalLog(); logistics != nullptr)
        {
            return {logistics, logistics.get()};
        }

        if (const std::shared_ptr<MCMission> mission = Mission();
            mission != nullptr && mission->KeptLogisticsArt != nullptr)
        {
            return {mission->KeptLogisticsArt, &mission->KeptLogisticsArt->Files};
        }

        return nullptr;
    }

    /// <summary>The share each channel gives a colour's brightness, as the draw shader's Corrected weighs them.</summary>
    constexpr std::array<float, 3> Luma = {0.299f, 0.587f, 0.114f};
    constexpr float ByteMax = 255.0f;
    /// <summary>An HD frame's index picture: two bytes a 1998 pixel, its index and whether it has one.</summary>
    constexpr size_t IndexBytes = 2;
    constexpr uint8_t HasIndex = 255;

    /// <summary>The brightness of <paramref name="rgb"/>'s first three bytes, 0 to 1.</summary>
    float LumaOf(const uint8_t* rgb)
    {
        return (Luma[0] * rgb[0] + Luma[1] * rgb[1] + Luma[2] * rgb[2]) / ByteMax;
    }

    /// <summary>The least brightness a shade is divided by (one step of a byte).</summary>
    constexpr float LeastLuma = 1.0f / ByteMax;

    /// <summary>A damage state's shade: a 1998 shade's brightness (0 to 1) and the colour the state shows it in.</summary>
    struct MCRampStop
    {
        float Luma = 0.0f;
        std::array<float, 3> Rgb{};
    };

    /// <summary>
    /// The shades <paramref name="state"/> recolours a location to: one for each index of its frame's 1998 pixels
    /// (<paramref name="indices"/>, two bytes a pixel) that MCLogistics::DiagramColor changes, by that index's
    /// brightness, darkest first.
    /// </summary>
    std::vector<MCRampStop> StateRamp(std::span<const uint8_t> indices, int32_t state,
                                      const std::array<SDL_Color, ColorCount>& colors)
    {
        std::array<bool, ColorCount> seen{};
        std::vector<MCRampStop> ramp;

        for (size_t at = 0; at + 1 < indices.size(); at += IndexBytes)
        {
            const uint8_t index = indices[at];

            if (indices[at + 1] != HasIndex || seen[index])
            {
                continue;
            }

            seen[index] = true;

            if (const uint8_t shown = MCLogistics::DiagramColor(state, index); shown != index)
            {
                const SDL_Color& then = colors[index];
                const SDL_Color& now = colors[shown];
                const std::array<uint8_t, 3> thenRgb = {then.r, then.g, then.b};
                ramp.push_back(MCRampStop{.Luma = LumaOf(thenRgb.data()),
                                          .Rgb = {now.r / ByteMax, now.g / ByteMax, now.b / ByteMax}});
            }
        }

        std::ranges::sort(ramp, {}, &MCRampStop::Luma);
        return ramp;
    }

    /// <summary>
    /// What <paramref name="ramp"/> shows brightness <paramref name="luma"/> as: between two shades, their colours mixed
    /// by where it falls; past the darkest or brightest, that shade's colour scaled by the brightness. A shading that
    /// changes smoothly stays smooth (the user, 2 Dec: each 1998 pixel's own scale stepped the HD shading).
    /// </summary>
    std::array<float, 3> RampColor(std::span<const MCRampStop> ramp, float luma)
    {
        const auto scaled = [luma](const MCRampStop& stop)
        {
            const float by = luma / std::max(stop.Luma, LeastLuma);
            return std::array<float, 3>{std::clamp(stop.Rgb[0] * by, 0.0f, 1.0f),
                                        std::clamp(stop.Rgb[1] * by, 0.0f, 1.0f),
                                        std::clamp(stop.Rgb[2] * by, 0.0f, 1.0f)};
        };

        if (luma <= ramp.front().Luma)
        {
            return scaled(ramp.front());
        }

        if (luma >= ramp.back().Luma)
        {
            return scaled(ramp.back());
        }

        const auto brighter = std::ranges::upper_bound(ramp, luma, {}, &MCRampStop::Luma);
        const MCRampStop& high = *brighter;
        const MCRampStop& low = *std::prev(brighter);
        const float t = (luma - low.Luma) / std::max(high.Luma - low.Luma, LeastLuma);
        return {std::lerp(low.Rgb[0], high.Rgb[0], t), std::lerp(low.Rgb[1], high.Rgb[1], t),
                std::lerp(low.Rgb[2], high.Rgb[2], t)};
    }

    /// <summary>
    /// The index (two bytes) an HD frame's pixel (<paramref name="x"/>, <paramref name="y"/>) is recoloured by: its
    /// 1998 pixel's, or for an edge the 1998 shape didn't draw, the nearest drawn one beside it (the user, 2 Dec: the
    /// smoother HD edges kept their unhurt teal); none when none is.
    /// </summary>
    const uint8_t* IndexAt(std::span<const uint8_t> indices, int32_t across, int32_t down, int32_t scale, int32_t x,
                           int32_t y)
    {
        const int32_t column = x / scale;
        const int32_t row = y / scale;
        const uint8_t* nearest = nullptr;
        int32_t nearestDistance = std::numeric_limits<int32_t>::max();

        for (int32_t dy = -1; dy <= 1; ++dy)
        {
            for (int32_t dx = -1; dx <= 1; ++dx)
            {
                const int32_t atColumn = column + dx;
                const int32_t atRow = row + dy;

                if (atColumn < 0 || atRow < 0 || atColumn >= across || atRow >= down)
                {
                    continue;
                }

                const uint8_t* at = &indices[(static_cast<size_t>(atRow) * static_cast<size_t>(across) +
                                              static_cast<size_t>(atColumn)) *
                                             IndexBytes];

                // From the HD pixel's centre to the 1998 pixel's, in half HD pixels.
                const int32_t offX = (atColumn * 2 + 1) * scale - (x * 2 + 1);
                const int32_t offY = (atRow * 2 + 1) * scale - (y * 2 + 1);
                const int32_t distance = offX * offX + offY * offY;

                if (at[1] == HasIndex && distance < nearestDistance)
                {
                    nearest = at;
                    nearestDistance = distance;
                }
            }
        }

        return nearest;
    }

    /// <summary>
    /// Whether <paramref name="bounds"/>, a location's frame placed as 1998's tile places it, lies wholly outside the
    /// outline: 1998's diagram shows none of it (fifteen vehicles' fifth location, a 3x3 frame 101 pixels to the left,
    /// which a store's whole outline names), and the pack has no frame for it.
    /// </summary>
    bool OutsideOutline(const MCFrameBounds& bounds)
    {
        return bounds.MinX + bounds.Width <= 0.0f || bounds.MinY + bounds.Height <= 0.0f ||
               bounds.MinX >= static_cast<float>(OutlineWidth) || bounds.MinY >= static_cast<float>(OutlineHeight);
    }

    /// <summary>
    /// Port-only (the 12 v 12 playtest, 4 Dec: "the mauler diagram is off-center"): how far right of 1998's place the
    /// outline is drawn, in its pixels, so the columns its locations' frames cover sit in the middle of the block (half a
    /// pixel where they leave an odd number clear). 1998's shapes leave the Mauler 2 clear columns on its left and 4 on
    /// its right (two vehicles too), five 'Mechs and three vehicles half a column off, which the remade screens' wells
    /// show many times 1998's size. Its rows stay 1998's: every unit stands on one line. The same for every damage state.
    /// </summary>
    float CentringShift(std::span<const uint8_t> table, std::string_view states)
    {
        float left = static_cast<float>(OutlineWidth);
        float right = 0.0f;

        for (size_t location = 0; location < states.size(); ++location)
        {
            const MCFrameBounds bounds = MCShapeFrameBounds(table, static_cast<int32_t>(location));

            if (states[location] == NoLocation || bounds.Width <= 0.0f || OutsideOutline(bounds))
            {
                continue;
            }

            left = std::min(left, bounds.MinX);
            right = std::max(right, bounds.MinX + bounds.Width);
        }

        return left < right ? (static_cast<float>(OutlineWidth) - left - right) / 2.0f : 0.0f;
    }

    /// <summary>
    /// Port-only (round 16): the outline drawn from the pack's HD body diagrams (tools/upscale/body_diagrams.py, the
    /// icon shapes logistics ties to the pack), each location's frame where 1998's tile draws its shape,
    /// <paramref name="shift"/> pixels right (CentringShift), recoloured for its state: a pixel whose index (its own, or
    /// an edge's nearest, IndexAt) the state changes takes the state's shades by its own brightness (StateRamp,
    /// RampColor); none unless every location drawn has a frame (one outside the outline isn't drawn), all at one scale.
    /// The game's thread's.
    /// </summary>
    std::optional<MCRmlRecorder::MCLoaded> HdUnit(std::span<const uint8_t> table, std::string_view states, float shift,
                                                  const std::array<SDL_Color, ColorCount>& colors)
    {
        if (!MCHdArt::Active() || !MCHdArt::Attached(table))
        {
            return std::nullopt;
        }

        int32_t scale = 0;
        std::vector<uint8_t> drawn;

        for (size_t location = 0; location < states.size(); ++location)
        {
            const char mark = states[location];

            if (mark == NoLocation)
            {
                continue;
            }

            const int32_t frame = static_cast<int32_t>(location);
            const MCFrameBounds bounds = MCShapeFrameBounds(table, frame);

            if (OutsideOutline(bounds))
            {
                continue;
            }

            const std::shared_ptr<const MCHdArt::Frame> hd =
                MCHdArt::Find(table, frame, static_cast<int32_t>(bounds.Width), static_cast<int32_t>(bounds.Height));

            if (hd == nullptr || hd->Scale < 1 || (scale != 0 && hd->Scale != scale))
            {
                return std::nullopt;
            }

            if (scale == 0)
            {
                scale = hd->Scale;
                drawn.assign(static_cast<size_t>(OutlineWidth * scale) * static_cast<size_t>(OutlineHeight * scale) *
                                 PixelBytes,
                             0);
            }

            // Its colours now: the cache's may change with the next frame found.
            const std::vector<uint8_t> rgba =
                DecodedColors({hd->Width, hd->Height, scale, hd->Format}, MCHdArt::ColorsOf(*hd));
            const int32_t state = MarkState(mark);
            const bool recolor = state >= 0 && !MCAgShapeIsAlpha(table, frame);
            const int32_t across = hd->OriginalWidth();
            const int32_t down = hd->OriginalHeight();

            if (rgba.empty() ||
                (recolor && hd->Indices.size() <
                                static_cast<size_t>(across) * static_cast<size_t>(hd->OriginalHeight()) * IndexBytes))
            {
                return std::nullopt;
            }

            const std::vector<MCRampStop> ramp =
                recolor ? StateRamp(hd->Indices, state, colors) : std::vector<MCRampStop>{};
            // Placed as 1998's tile draws the shape, its box from the hot spot at the block's corner, then centred.
            const int32_t left = static_cast<int32_t>(std::lround((bounds.MinX + shift) * static_cast<float>(scale)));
            const int32_t top = static_cast<int32_t>(std::lround(bounds.MinY * static_cast<float>(scale)));

            for (int32_t y = 0; y < hd->Height; ++y)
            {
                for (int32_t x = 0; x < hd->Width; ++x)
                {
                    const int32_t toX = left + x;
                    const int32_t toY = top + y;
                    const uint8_t* from =
                        &rgba[(static_cast<size_t>(y) * static_cast<size_t>(hd->Width) + static_cast<size_t>(x)) *
                              PixelBytes];

                    if (toX < 0 || toY < 0 || toX >= OutlineWidth * scale || toY >= OutlineHeight * scale ||
                        from[3] == 0)
                    {
                        continue;
                    }

                    std::array<float, PixelBytes> color = {from[0] / ByteMax, from[1] / ByteMax, from[2] / ByteMax,
                                                           from[3] / ByteMax};

                    if (const uint8_t* index = ramp.empty() ? nullptr : IndexAt(hd->Indices, across, down, scale, x, y);
                        index != nullptr && MCLogistics::DiagramColor(state, index[0]) != index[0])
                    {
                        // Its own brightness: the frame's colours are premultiplied.
                        const std::array<float, 3> shown = RampColor(ramp, LumaOf(from) / color[3]);

                        for (size_t c = 0; c < shown.size(); ++c)
                        {
                            color[c] = shown[c] * color[3];
                        }
                    }

                    // Over what's drawn (premultiplied): a later location over an earlier, as the tile draws them.
                    uint8_t* to = &drawn[(static_cast<size_t>(toY) * static_cast<size_t>(OutlineWidth * scale) +
                                          static_cast<size_t>(toX)) *
                                         PixelBytes];

                    for (size_t c = 0; c < PixelBytes; ++c)
                    {
                        const float over = color[c] + to[c] / ByteMax * (1.0f - color[3]);
                        to[c] = static_cast<uint8_t>(std::lround(std::clamp(over, 0.0f, 1.0f) * ByteMax));
                    }
                }
            }
        }

        if (scale == 0)
        {
            return std::nullopt;
        }

        return MCRmlRecorder::MCLoaded{
            .Texture = MCRmlRecorder::MakeTexture(OutlineWidth * scale, OutlineHeight * scale, std::move(drawn), true),
            .Width = OutlineWidth,
            .Height = OutlineHeight,
        };
    }

    /// <summary>
    /// The outline a <c>unit:</c> source names, drawn as 1998's tile draws it, in the logistics' colours: from the pack's
    /// HD diagrams when it has them.
    /// </summary>
    std::expected<MCRmlRecorder::MCLoaded, std::string> LoadUnit(std::string_view source)
    {
        const std::string_view rest = source.substr(MCRmlArt::UnitScheme.size());
        const size_t kindEnd = rest.find('/');
        const size_t indexEnd = kindEnd == std::string_view::npos ? kindEnd : rest.find('/', kindEnd + 1);
        const std::shared_ptr<const MCLogisticsArtFiles> logistics = IconShapes();

        if (indexEnd == std::string_view::npos || logistics == nullptr)
        {
            return std::unexpected(std::format("'{}' isn't a unit's outline the logistics can draw", source));
        }

        const std::string_view kind = rest.substr(0, kindEnd);
        const std::string_view number = rest.substr(kindEnd + 1, indexEnd - kindEnd - 1);
        const std::string_view states = rest.substr(indexEnd + 1);
        size_t index = 0;
        const auto [end, error] = std::from_chars(number.data(), number.data() + number.size(), index);
        const bool mech = kind == MechKind;
        const size_t shapes = mech ? logistics->MechIconShapes.size() : logistics->VehicleIconShapes.size();

        if (error != std::errc() || end != number.data() + number.size() || (!mech && kind != VehicleKind) ||
            index >= shapes || states.size() != static_cast<size_t>(mech ? MechLocations : VehicleLocations))
        {
            return std::unexpected(std::format("'{}' isn't a unit's outline the logistics can draw", source));
        }

        const std::span<const uint8_t> table =
            mech ? logistics->MechIconShapes[index].Bytes() : logistics->VehicleIconShapes[index].Bytes();
        const std::expected<std::array<SDL_Color, ColorCount>, std::string> colors = LogisticsOutlineColors();

        if (table.empty() || !colors)
        {
            return std::unexpected(std::format("the outline {} can't be drawn: {}", source,
                                               colors ? std::string("its shapes aren't loaded") : colors.error()));
        }

        const float shift = CentringShift(table, states);

        if (std::optional<MCRmlRecorder::MCLoaded> hd = HdUnit(table, states, shift, *colors); hd.has_value())
        {
            return std::move(*hd);
        }

        // 1998's pixels move by whole ones: half a pixel off stays.
        const auto across = static_cast<int32_t>(std::trunc(shift));
        MCLogPort port;
        port.Init(OutlineWidth, OutlineHeight);
        VfxPaneWipe(port.Frame(), OutlineGround);

        for (size_t location = 0; location < states.size(); ++location)
        {
            const char mark = states[location];

            if (mark == NoLocation)
            {
                continue;
            }

            const int32_t state = MarkState(mark);
            MCLogistics::DrawBodyLoc(table, static_cast<int32_t>(location), state, port, across, 0);
        }

        const std::span<const uint8_t> pixels = port.Pixels();
        std::vector<uint8_t> rgba(pixels.size() * PixelBytes);

        for (size_t i = 0; i < pixels.size(); ++i)
        {
            if (pixels[i] != OutlineGround)
            {
                const SDL_Color& color = (*colors)[pixels[i]];
                rgba[i * PixelBytes] = color.r;
                rgba[i * PixelBytes + 1] = color.g;
                rgba[i * PixelBytes + 2] = color.b;
                rgba[i * PixelBytes + 3] = Opaque;
            }
        }

        return MCRmlRecorder::MCLoaded{
            .Texture = MCRmlRecorder::MakeTexture(OutlineWidth, OutlineHeight, std::move(rgba), false),
            .Width = OutlineWidth,
            .Height = OutlineHeight,
        };
    }
}

/// <summary>
/// A picture read ahead: its source and how it's read, and where its read has got to, which the readers and the game's
/// thread take in turn (<see cref="MCStep"/>), under its lock.
/// </summary>
struct MCRmlArt::MCPicturesAhead::MCPart
{
    /// <summary>
    /// The app's art (a PNG, its HD copy beside it), the game's (a TGA, its HD copy the pack's), or the outlines'
    /// colours.
    /// </summary>
    enum class MCKind : uint8_t
    {
        App,
        Game,
        OutlineColors,
    };

    /// <summary>
    /// Where the read has got to: its file read on a reader; read, the game's thread's (its HD copy asked of HD art's
    /// readers, then found); made on a reader (decoded, keyed); made.
    /// </summary>
    enum class MCStep : uint8_t
    {
        Reading,
        Read,
        Making,
        Made,
    };

    std::string Source;
    /// <summary>
    /// Its key among the pictures read ahead and drawn (KeyOf: the source with the art it's read for).
    /// </summary>
    std::string Key;
    bool Hd = false;
    MCKind Kind = MCKind::App;
    /// <summary>The app's art's folder (the menus' files', MCRmlFiles::Folder).</summary>
    std::filesystem::path Folder;
    /// <summary>
    /// The game's art's file, and its bytes when the pack has them (MCShapeFile's copy, PackShapeFile).
    /// </summary>
    std::string GamePath;
    std::optional<std::vector<uint8_t>> PackBytes;
    /// <summary>The game whose files it is read from (their archives, open while it lives).</summary>
    std::shared_ptr<MCGameContext> Context;
    /// <summary>Port-only: the reader of a campaign's data not in play it's read from instead (InCampaign's paths).</summary>
    std::shared_ptr<MCFanCampaign::MCReader> Reader;
    /// <summary>
    /// Whether HD art's guard is told of the game's file read (MCShapeFile notes its reads so), once read.
    /// </summary>
    bool GuardsRead = false;
    /// <summary>
    /// Taken by whoever runs the reader's step (a reader, or the game's thread finishing it); set to drop it.
    /// </summary>
    std::atomic<bool> Claimed = false;
    /// <summary>
    /// The read-ahead batches holding it (the game's thread only): a part one batch is reading is shared by the next
    /// that wants it, and dropped when the last lets go (the WIP 16 review).
    /// </summary>
    int Batches = 0;

    std::mutex Lock;
    std::condition_variable Changed;
    MCStep Step = MCStep::Reading;
    /// <summary>
    /// The file left to the game's thread (MCFilesAhead::ReadOnAnyThread can't: a test's, a file the game put).
    /// </summary>
    bool ReadHere = false;
    bool ReadOriginal = false;
    /// <summary>The game's art read: the picture, and its pixels' hash (the pack's name for its HD copy).</summary>
    MCArtPicture Picture;
    uint64_t Hash = 0;
    /// <summary>The game's thread's: the HD copy asked for, when, and its colours found.</summary>
    bool Asked = false;
    std::chrono::steady_clock::time_point AskedAt;
    std::optional<MCHdShape> Shape;
    std::vector<uint8_t> HdColors;
    /// <summary>What Load gives for it, once made (none for the outlines' colours).</summary>
    std::optional<std::expected<MCRmlRecorder::MCLoaded, std::string>> Result;
};

namespace
{
    using MCPart = MCRmlArt::MCPicturesAhead::MCPart;

    /// <summary>
    /// The longest a picture waits on HD art's readers for its HD copy before its read is left to FindPicture (readers
    /// held, or busy with a large read): its screen shows then.
    /// </summary>
    constexpr std::chrono::milliseconds MostHdWait{2000};
    /// <summary>
    /// RmlUi's names (SourcesOf): an img and its attributes; a tile left out (DecoratorTiled); a raw source.
    /// </summary>
    constexpr std::string_view ImageTag = "img";
    constexpr std::string_view SpriteAttribute = "sprite";
    constexpr std::string_view SourceAttribute = "src";
    constexpr std::string_view ListTemplateAttribute = "data-for";
    constexpr std::string_view NoTile = "auto";
    constexpr char RawSource = '?';
    /// <summary>KeyOf's marks of the art a picture is read for.</summary>
    constexpr std::string_view HdKey = "hd|";
    constexpr std::string_view OriginalKey = "1998|";

    /// <summary>Threads running work in turn: the menus' readers.</summary>
    class MCArtReaders
    {
    public:
        MCArtReaders() = default;

        ~MCArtReaders()
        {
            {
                const std::scoped_lock lock(_Lock);
                _Stopping = true;
                _Queue.clear();
            }

            _Changed.notify_all();
            _Threads.clear();
        }

        MCArtReaders(const MCArtReaders&) = delete;
        MCArtReaders& operator=(const MCArtReaders&) = delete;

        /// <summary>Runs <paramref name="work"/> on a reader (started at the first).</summary>
        void Run(std::function<void()> work)
        {
            {
                const std::scoped_lock lock(_Lock);

                while (_Threads.size() < MCRmlArt::MenusReaders)
                {
                    _Threads.emplace_back([this] { Serve(); });
                }

                _Queue.push_back(std::move(work));
            }

            _Changed.notify_one();
        }

        /// <summary>Waits until the readers have nothing to do: none queued, none running.</summary>
        void Settle()
        {
            std::unique_lock lock(_Lock);
            _Idle.wait(lock, [this] { return _Stopping || (_Queue.empty() && _Running == 0); });
        }

    private:
        void Serve()
        {
            for (;;)
            {
                std::function<void()> work;

                {
                    std::unique_lock lock(_Lock);
                    _Changed.wait(lock, [this] { return _Stopping || !_Queue.empty(); });

                    if (_Stopping)
                    {
                        return;
                    }

                    work = std::move(_Queue.front());
                    _Queue.pop_front();
                    _Running++;
                }

                work();

                {
                    const std::scoped_lock lock(_Lock);
                    _Running--;
                }

                _Idle.notify_all();
            }
        }

        std::mutex _Lock;
        std::condition_variable _Changed;
        /// <summary>Told as a reader finishes its work (<see cref="Settle"/> waits on it).</summary>
        std::condition_variable _Idle;
        std::deque<std::function<void()>> _Queue;
        /// <summary>The works running now.</summary>
        size_t _Running = 0;
        bool _Stopping = false;
        std::vector<std::jthread> _Threads;
    };

    MCArtReaders& Readers()
    {
        static MCArtReaders readers;
        return readers;
    }

    /// <summary>
    /// The game's thread's record of the pictures: those being read ahead (by KeyOf), those RmlUi was given since it
    /// last let go of them all (it asks for each once), and the outlines' colours' read.
    /// </summary>
    struct MCAheadState
    {
        std::map<std::string, std::weak_ptr<MCPart>, std::less<>> Reading;
        std::set<std::string, std::less<>> Given;
        std::weak_ptr<MCPart> OutlineColorsRead;
        /// <summary>
        /// Port-only (SPEC-campaigns.md): the game's pictures RmlUi was given before the game's data changed
        /// (GameDataChanged), let go of once the screen fading out is dark (ReleaseChangedArt).
        /// </summary>
        std::set<std::string, std::less<>> ReleaseWhenDark;
    };

    MCAheadState& AheadState()
    {
        static MCAheadState state;
        return state;
    }

    /// <summary>Pictures read ahead made at once (MCRmlArt::SetReadsAtOnce: the tests').</summary>
    bool& AtOnce()
    {
        static bool atOnce = false;
        return atOnce;
    }

    std::string KeyOf(std::string_view source, bool hd)
    {
        return std::format("{}{}", hd ? HdKey : OriginalKey, source);
    }

    bool IsGameArt(std::string_view source)
    {
        return source.starts_with(MCRmlArt::Scheme) || IsMapPicture(source);
    }

    /// <summary>The part's step reached (with what it made), and whoever waits on it woken.</summary>
    void Reached(MCPart& part, MCPart::MCStep step,
                 std::optional<std::expected<MCRmlRecorder::MCLoaded, std::string>> result = std::nullopt)
    {
        {
            const std::scoped_lock lock(part.Lock);
            part.Step = step;

            if (result.has_value())
            {
                part.Result = std::move(result);
            }
        }

        part.Changed.notify_all();
    }

    MCPart::MCStep StepOf(MCPart& part)
    {
        const std::scoped_lock lock(part.Lock);
        return part.Step;
    }

    /// <summary>
    /// The game's picture read for <paramref name="part"/>: the outlines' colours kept, a picture for the 1998 art made
    /// in its colours, one for HD art left to the game's thread to find its HD copy. Any thread.
    /// </summary>
    void Parsed(MCPart& part, std::expected<MCArtPicture, std::string> picture)
    {
        if (!picture)
        {
            Reached(part, MCPart::MCStep::Made, std::unexpected(picture.error()));
            return;
        }

        if (part.Kind == MCPart::MCKind::OutlineColors)
        {
            KeepOutlineColors(picture->Colors);
            Reached(part, MCPart::MCStep::Made);
            return;
        }

        if (!part.Hd)
        {
            Reached(part, MCPart::MCStep::Made, ColouredTexture(*picture));
            return;
        }

        const uint64_t hash = MCHdArt::PictureHash(picture->Pixels, picture->Width, picture->Height);

        {
            const std::scoped_lock lock(part.Lock);
            part.Picture = std::move(*picture);
            part.Hash = hash;
            part.Step = MCPart::MCStep::Read;
        }

        part.Changed.notify_all();
    }

    /// <summary>A reader's read of <paramref name="part"/>'s file (the app's art made whole).</summary>
    void ReadPart(MCPart& part)
    {
        if (part.Kind == MCPart::MCKind::App)
        {
            Reached(part, MCPart::MCStep::Made, LoadAppArt(part.Source, part.Hd, MCRmlFiles(part.Folder)));
            return;
        }

        std::vector<uint8_t> bytes;

        if (part.PackBytes.has_value())
        {
            bytes = std::move(*part.PackBytes);
        }
        else if (part.Reader != nullptr)
        {
            std::optional<std::vector<uint8_t>> read = part.Reader->Read(InCampaign(part.GamePath)->second);

            if (!read.has_value())
            {
                Reached(part, MCPart::MCStep::Made, std::unexpected(NotInGameFiles(part.GamePath)));
                return;
            }

            bytes = std::move(*read);
        }
        else
        {
            std::optional<MCFilesAhead::MCAheadFile> read =
                MCFilesAhead::ReadOnAnyThread(part.GamePath, part.Context->FastFiles());

            if (!read.has_value())
            {
                {
                    const std::scoped_lock lock(part.Lock);
                    part.ReadHere = true;
                    part.Step = MCPart::MCStep::Read;
                }

                part.Changed.notify_all();
                return;
            }

            if (!read->Found)
            {
                Reached(part, MCPart::MCStep::Made, std::unexpected(NotInGameFiles(part.GamePath)));
                return;
            }

            bytes = std::move(read->Bytes);
            const std::scoped_lock lock(part.Lock);
            part.ReadOriginal = true;
        }

        Parsed(part, ParseArt(bytes, part.GamePath));
    }

    /// <summary>
    /// A reader's making of <paramref name="part"/>'s picture: its HD copy decoded and keyed, else its colours.
    /// </summary>
    void MakePart(MCPart& part)
    {
        std::optional<MCRmlRecorder::MCLoaded> made =
            part.Shape.has_value() ? MakeHdCopy(part.Picture, *part.Shape, part.HdColors) : std::nullopt;

        if (!made.has_value())
        {
            made = ColouredTexture(part.Picture);
        }

        part.HdColors = {};
        part.Picture = {};
        Reached(part, MCPart::MCStep::Made, std::move(*made));
    }

    /// <summary>The reader's step <paramref name="part"/> is at (reading or making), on the calling thread.</summary>
    void Work(MCPart& part)
    {
        try
        {
            switch (StepOf(part))
            {
                case MCPart::MCStep::Reading:
                    ReadPart(part);
                    break;
                case MCPart::MCStep::Making:
                    MakePart(part);
                    break;
                case MCPart::MCStep::Read:
                case MCPart::MCStep::Made:
                    break;
            }
        }
        catch (const std::exception& error)
        {
            SDL_Log("Menus: the picture %s couldn't be read ahead: %s", part.Source.c_str(), error.what());
            Reached(part, MCPart::MCStep::Made,
                    std::unexpected(std::format("the picture {} couldn't be read: {}", part.Source, error.what())));
        }
    }

    /// <summary>
    /// Has a reader take <paramref name="part"/>'s step (unless it's taken first: by a finish, or dropped).
    /// </summary>
    void Start(const std::shared_ptr<MCPart>& part)
    {
        part->Claimed.store(false);
        Readers().Run(
            [part]
            {
                if (!part->Claimed.exchange(true))
                {
                    Work(*part);
                }
            });
    }

    /// <summary>
    /// The game's art's file found for <paramref name="part"/>, as MCShapeFile finds it (the pack's copy with HD art's
    /// numbered folders, which the guard then hears no read of); an error when the source names none. The game's
    /// thread's.
    /// </summary>
    void Gather(MCPart& part, std::expected<std::string, std::string> path, std::shared_ptr<MCGameContext> context)
    {
        if (!path)
        {
            part.Step = MCPart::MCStep::Made;
            part.Result = std::unexpected(path.error());
            return;
        }

        part.GamePath = std::move(*path);

        // Port-only (SPEC-campaigns.md): a campaign's not in play read through its reader, on a reader.
        if (const auto campaign = InCampaign(part.GamePath); campaign.has_value())
        {
            part.Reader = CampaignReader(campaign->first);
            part.Context = std::move(context);
            return;
        }

        if (MCHdArt::NumberedFolders())
        {
            if (const std::optional<uint32_t> size = FileSizeOf(part.GamePath); size.has_value())
            {
                part.PackBytes = MCHdArt::PackShapeFile(part.GamePath, std::nullopt, *size);
            }

            part.GuardsRead = !part.PackBytes.has_value();
        }

        part.Context = std::move(context);

        // No game (a tool's): its file read on the game's thread.
        if (part.Context == nullptr && !part.PackBytes.has_value())
        {
            part.ReadHere = true;
            part.Step = MCPart::MCStep::Read;
        }
    }

    /// <summary>
    /// The guard told of the game's file the readers read, as MCShapeFile tells it (the game's thread).
    /// </summary>
    void GuardRead(MCPart& part)
    {
        bool read = false;

        {
            const std::scoped_lock lock(part.Lock);
            read = part.ReadOriginal;
            part.ReadOriginal = false;
        }

        if (read && part.GuardsRead)
        {
            MCHdArt::NoteOriginalRead(MCShapeFile::FileRead, part.GamePath);
        }
    }

    /// <summary>
    /// The game's thread's steps of <paramref name="part"/>: a file left to it read; an HD copy asked of HD art's
    /// readers, then (once they have read it, after MostHdWait, or now when <paramref name="finishing"/>) found and
    /// handed to a reader to make. Whether it's made.
    /// </summary>
    bool Advance(const std::shared_ptr<MCPart>& part, bool finishing)
    {
        MCPart::MCStep step = MCPart::MCStep::Reading;
        bool here = false;

        {
            const std::scoped_lock lock(part->Lock);
            step = part->Step;
            here = part->ReadHere;
            part->ReadHere = false;
        }

        // Read: the game's archives no longer needed (a part kept past its game, the next briefing's map, holds none).
        if (step != MCPart::MCStep::Reading)
        {
            part->Context.reset();
            part->Reader.reset();
        }

        if (step == MCPart::MCStep::Made)
        {
            GuardRead(*part);
            return true;
        }

        if (step != MCPart::MCStep::Read)
        {
            return false;
        }

        if (here)
        {
            // MCShapeFile tells the guard of its own reads; a first use, one of the menus' pictures.
            MCFirstUseScope use(
                MCFirstUseKind::Read, [&part] { return std::format("a menus' picture: {}", part->Source); }, 0);
            const std::expected<std::vector<uint8_t>, std::string> bytes = ReadGameBytes(part->GamePath);
            Parsed(*part, bytes ? ParseArt(*bytes, part->GamePath) : std::unexpected(bytes.error()));
            return Advance(part, finishing);
        }

        GuardRead(*part);

        if (MCHdArt::Active())
        {
            const auto now = std::chrono::steady_clock::now();

            // A map's own HD copy, where the pack has none, read meanwhile off the game's thread (and waited for
            // below).
            if (!part->Asked)
            {
                NoteIfMapPicture(part->Source, part->GamePath, part->Picture);
            }

            // Finishing: found now, read here if it must be (asking the readers first would only wait on them).
            if (!part->Asked && !finishing)
            {
                const MCHdArt::PictureAhead picture{part->Picture.Pixels, part->Picture.Width, part->Picture.Height};
                part->Asked = true;
                part->AskedAt = now;
                MCHdArt::ReadPicturesAhead(std::span(&picture, 1), MCHdArt::ReadAs::Load);
            }

            if (!finishing && now - part->AskedAt < MostHdWait && MCHdArt::PictureBeingRead(part->Hash))
            {
                return false;
            }

            if (const std::optional<std::pair<MCHdShape, std::span<const uint8_t>>> found = FindHd(part->Picture);
                found.has_value())
            {
                part->Shape = found->first;
                part->HdColors.assign(found->second.begin(), found->second.end());
            }
        }

        Reached(*part, MCPart::MCStep::Making);
        Start(part);
        return false;
    }

    /// <summary>
    /// <paramref name="part"/> made now: its steps run on the calling thread (the game's), or waited for on a reader.
    /// </summary>
    void Finish(const std::shared_ptr<MCPart>& part)
    {
        while (!Advance(part, true))
        {
            if (!part->Claimed.exchange(true))
            {
                Work(*part);
                continue;
            }

            std::unique_lock lock(part->Lock);
            const MCPart::MCStep step = part->Step;

            if (step == MCPart::MCStep::Reading || step == MCPart::MCStep::Making)
            {
                part->Changed.wait(lock, [&part, step] { return part->Step != step; });
            }
        }
    }

    /// <summary>The picture <paramref name="source"/> names, made now (the game's thread's).</summary>
    std::expected<MCRmlRecorder::MCLoaded, std::string> LoadNow(std::string_view source, bool hd,
                                                                const MCRmlFiles& files)
    {
        if (source.starts_with(MCRmlArt::UnitScheme))
        {
            return LoadUnit(source);
        }

        // Port-only (SPEC-menus.md: no late read): a picture made on the game's thread, not read ahead, is a first use
        // (the menus' screens' check finds it).
        MCFirstUseScope use(
            MCFirstUseKind::Unpack, [source] { return std::format("a menus' picture: {}", source); }, 0);

        if (!IsGameArt(source))
        {
            return LoadAppArt(source, hd, files);
        }

        const std::expected<MCArtPicture, std::string> picture = ReadArt(source);

        if (!picture)
        {
            return std::unexpected(picture.error());
        }

        if (hd)
        {
            if (std::optional<MCRmlRecorder::MCLoaded> copy = HdCopy(*picture); copy.has_value())
            {
                return std::move(*copy);
            }
        }

        return ColouredTexture(*picture);
    }
}

MCRmlArt::MCPicturesAhead::MCPicturesAhead(std::vector<std::shared_ptr<MCPart>> parts) : _Parts(std::move(parts))
{
    for (const std::shared_ptr<MCPart>& part : _Parts)
    {
        ++part->Batches;
    }
}

MCRmlArt::MCPicturesAhead::~MCPicturesAhead()
{
    MCAheadState& state = AheadState();

    for (const std::shared_ptr<MCPart>& part : _Parts)
    {
        // Still wanted by a later batch (shared): kept going.
        if (--part->Batches > 0)
        {
            continue;
        }

        // A step no reader has taken yet is dropped; one running ends on its own.
        part->Claimed.store(true);

        if (const auto found = state.Reading.find(part->Key);
            found != state.Reading.end() && found->second.lock() == part)
        {
            state.Reading.erase(found);
        }
    }
}

bool MCRmlArt::MCPicturesAhead::Advance()
{
    if (!_Made)
    {
        bool made = true;

        for (const std::shared_ptr<MCPart>& part : _Parts)
        {
            made = ::Advance(part, false) && made;
        }

        _Made = made;
    }

    return _Made;
}

void MCRmlArt::MCPicturesAhead::Finish()
{
    for (const std::shared_ptr<MCPart>& part : _Parts)
    {
        ::Finish(part);
    }

    _Made = true;
}

namespace
{
    /// <summary>
    /// The pictures the elements under <paramref name="root"/> draw (MCRmlArt::SourcesOf): the shown ones', or with
    /// <paramref name="hidden"/> those hidden now (MCRmlArt::HiddenSourcesOf).
    /// </summary>
    std::vector<std::string> Sources(Rml::Element& root, bool hidden);
}

namespace MCRmlArt
{
    std::string UnitSource(bool mech, int32_t nameIndex, std::span<const std::optional<int32_t>> states)
    {
        std::string marks;

        for (const std::optional<int32_t>& state : states)
        {
            marks += StateMark(state);
        }

        return std::format("{}{}/{}/{}", UnitScheme, mech ? MechKind : VehicleKind, nameIndex, marks);
    }

    std::string UnitSource(const MCLogPart& part)
    {
        if (part.PartType == 1)
        {
            const auto& mech = static_cast<const MCLogMech&>(part);
            std::array<std::optional<int32_t>, MechLocations> states;

            for (int32_t location = 0; location < MechLocations; ++location)
            {
                states[static_cast<size_t>(location)] = MCLogistics::MechBodyLocState(mech, location);
            }

            return UnitSource(true, mech.NameIndex, states);
        }

        const auto& vehicle = static_cast<const MCLogVehicle&>(part);
        std::array<std::optional<int32_t>, VehicleLocations> states;

        for (int32_t location = 0; location < VehicleLocations; ++location)
        {
            states[static_cast<size_t>(location)] = MCLogistics::VehicleBodyLocState(vehicle, location);
        }

        return UnitSource(false, vehicle.NameIndex, states);
    }

    std::string WholeUnitSource(bool mech, int32_t nameIndex)
    {
        const std::vector<std::optional<int32_t>> states(static_cast<size_t>(mech ? MechLocations : VehicleLocations),
                                                         -1);
        return UnitSource(mech, nameIndex, states);
    }

    std::string TerrainPicture(std::string_view map)
    {
        return map.empty() ? std::string(NoPicture) : std::format(TerrainPictureFormat, TerrainScheme, map);
    }

    std::string HdPath(std::string_view path)
    {
        const std::filesystem::path file(path);
        return (file.parent_path() / HdFolder / file.filename()).generic_string();
    }

    std::expected<MCRmlRecorder::MCLoaded, std::string> Load(std::string_view source, bool hd, const MCRmlFiles& files)
    {
        MCAheadState& state = AheadState();
        const std::string key = KeyOf(source, hd);
        state.Given.insert(key);

        // Port-only (SPEC-menus.md: no late read): one read ahead taken made, or finished now if it isn't yet.
        if (const auto found = state.Reading.find(key); found != state.Reading.end())
        {
            const std::shared_ptr<MCPart> part = found->second.lock();
            state.Reading.erase(found);

            if (part != nullptr && part->Kind != MCPart::MCKind::OutlineColors)
            {
                if (StepOf(*part) != MCPart::MCStep::Made)
                {
                    MCFirstUseScope wait(
                        MCFirstUseKind::Wait,
                        [source] { return std::format("a menus' picture not read yet: {}", source); }, 0);
                    ::Finish(part);
                }

                GuardRead(*part);
                const std::scoped_lock lock(part->Lock);

                if (part->Result.has_value())
                {
                    std::expected<MCRmlRecorder::MCLoaded, std::string> made = std::move(*part->Result);
                    part->Result.reset();
                    return made;
                }
            }
        }

        return LoadNow(source, hd, files);
    }

    std::shared_ptr<MCPicturesAhead> ReadAhead(std::span<const std::string> sources, bool hd, const MCRmlFiles& files)
    {
        MCAheadState& state = AheadState();
        const std::shared_ptr<MCGameContext> context = MCGameContext::CurrentShared();
        std::vector<std::shared_ptr<MCPart>> parts;
        // Parts an earlier batch is reading, wanted again: shared, not started again.
        std::vector<std::shared_ptr<MCPart>> shared;
        bool outlines = false;

        // The HD copies' archives opened on HD art's readers from the first screen on, before a picture is looked for
        // in them (a screen's own read ahead, or the saves' map's).
        if (hd)
        {
            MCHdArt::OpenPictureArchivesAhead();
        }

        for (const std::string& source : sources)
        {
            if (source.starts_with(UnitScheme))
            {
                outlines = true;
                continue;
            }

            std::string key = KeyOf(source, hd);

            if (source.empty() || source.starts_with(MCRmlRecorder::LiveScheme) || state.Given.contains(key))
            {
                continue;
            }

            // Port-only (the WIP 16 review): a part being read for an earlier batch is held by this one too. Skipped,
            // the earlier batch let go of (CHOOSE MAP two maps on, then back one) dropped it unread, and the picture
            // was read in the frame or not drawn.
            if (const auto found = state.Reading.find(key); found != state.Reading.end())
            {
                if (std::shared_ptr<MCPart> held = found->second.lock())
                {
                    shared.push_back(std::move(held));
                    continue;
                }
            }

            auto part = std::make_shared<MCPart>();
            part->Source = source;
            part->Key = key;
            part->Hd = hd;

            if (IsGameArt(source))
            {
                part->Kind = MCPart::MCKind::Game;
                Gather(*part, GameFile(source), context);
            }
            else
            {
                part->Folder = files.Folder();
            }

            state.Reading.insert_or_assign(std::move(key), part);
            parts.push_back(std::move(part));
        }

        // The outlines are drawn at their first draw (from the logistics' shapes), in colours read ahead.
        if (outlines && !HasOutlineColors() && state.OutlineColorsRead.expired())
        {
            auto part = std::make_shared<MCPart>();
            part->Source = LogisticsColors;
            part->Kind = MCPart::MCKind::OutlineColors;
            Gather(*part, ArtFile(LogisticsColors), context);
            state.OutlineColorsRead = part;
            parts.push_back(std::move(part));
        }

        for (const std::shared_ptr<MCPart>& part : parts)
        {
            if (part->Step == MCPart::MCStep::Reading && !AtOnce())
            {
                Start(part);
            }
        }

        parts.insert(parts.end(), std::make_move_iterator(shared.begin()), std::make_move_iterator(shared.end()));
        auto ahead = std::make_shared<MCPicturesAhead>(std::move(parts));

        if (AtOnce())
        {
            ahead->Finish();
        }

        return ahead;
    }

    bool Drawable(std::span<const std::string> sources, bool hd)
    {
        MCAheadState& state = AheadState();

        return std::ranges::all_of(sources,
                                   [&state, hd](const std::string& source)
                                   {
                                       if (source.starts_with(UnitScheme))
                                       {
                                           return HasOutlineColors();
                                       }

                                       if (source.empty() || source.starts_with(MCRmlRecorder::LiveScheme))
                                       {
                                           return true;
                                       }

                                       const std::string key = KeyOf(source, hd);

                                       if (state.Given.contains(key))
                                       {
                                           return true;
                                       }

                                       const auto found = state.Reading.find(key);
                                       const std::shared_ptr<MCPart> part =
                                           found != state.Reading.end() ? found->second.lock() : nullptr;
                                       return part != nullptr && ::Advance(part, false);
                                   });
    }

    std::vector<std::string> SourcesOf(Rml::Element& root)
    {
        return Sources(root, false);
    }

    std::vector<std::string> HiddenSourcesOf(Rml::Element& root)
    {
        return Sources(root, true);
    }

    void AdvanceAhead()
    {
        for (const auto& [key, reading] : AheadState().Reading)
        {
            if (const std::shared_ptr<MCPart> part = reading.lock(); part != nullptr)
            {
                ::Advance(part, false);
            }
        }
    }
}

namespace
{
    std::vector<std::string> Sources(Rml::Element& root, bool hidden)
    {
        std::vector<std::string> sources;
        Rml::SystemInterface* const system = Rml::GetSystemInterface();

        if (system == nullptr)
        {
            return sources;
        }

        // As RmlUi names them: an img's joined to its document's folder (ElementImage), a decorator's to the path of
        // the sheet or document naming it (ElementEffects), through the system's JoinPath (RenderManager::LoadTexture).
        const Rml::ElementDocument* const document = root.GetOwnerDocument();
        const Rml::StyleSheet* const sheet = document != nullptr ? document->GetStyleSheet() : nullptr;
        const Rml::String url = document != nullptr ? document->GetSourceURL() : Rml::String();
        const Rml::String folder = Rml::URL(url).GetPath();
        const auto add = [&](const Rml::String& from, const Rml::String& name)
        {
            if (name.empty() || name == NoTile)
            {
                return;
            }

            Rml::String path;

            if (name.front() == RawSource)
            {
                path = name;
            }
            else
            {
                system->JoinPath(path, Rml::StringUtilities::Replace(from, '|', ':'), name);
            }

            if (std::ranges::find(sources, path) == sources.end())
            {
                sources.push_back(std::move(path));
            }
        };

        // Each element with whether it or one above it is hidden.
        std::vector<std::pair<Rml::Element*, bool>> elements{{&root, false}};

        while (!elements.empty())
        {
            const auto [at, hiddenAbove] = elements.back();
            Rml::Element& element = *at;
            elements.pop_back();
            const bool none = element.GetComputedValues().display() == Rml::Style::Display::None;
            const bool hiddenHere = hiddenAbove || none;

            // Hidden: none of it for the shown; a list's template (data-for's, hidden by RmlUi) draws nothing at all,
            // its copies being the list's rows.
            if ((none && !hidden) || (none && element.HasAttribute(Rml::String(ListTemplateAttribute))))
            {
                continue;
            }

            for (int child = element.GetNumChildren() - 1; child >= 0; --child)
            {
                elements.emplace_back(element.GetChild(child), hiddenHere);
            }

            if (hiddenHere != hidden)
            {
                continue;
            }

            if (element.GetTagName() == ImageTag &&
                element.GetAttribute<Rml::String>(Rml::String(SpriteAttribute), "").empty())
            {
                add(folder, element.GetAttribute<Rml::String>(Rml::String(SourceAttribute), ""));
            }

            if (const Rml::Property* const decorator = element.GetProperty(Rml::PropertyId::Decorator);
                decorator != nullptr && decorator->unit == Rml::Unit::DECORATOR)
            {
                if (const Rml::DecoratorsPtr declared = decorator->Get<Rml::DecoratorsPtr>(); declared != nullptr)
                {
                    const Rml::String& from = decorator->source != nullptr ? decorator->source->path : url;

                    // An image decorator's picture is its one string (image-src; its fit and alignment are keywords).
                    // A string naming a sprite (a ninepatch's two) is its @spritesheet's picture, joined to the path
                    // of the sheet declaring it (Spritesheet's TextureSource).
                    for (const Rml::DecoratorDeclaration& declaration : declared->list)
                    {
                        for (const auto& [id, property] : declaration.properties.GetProperties())
                        {
                            if (property.unit != Rml::Unit::STRING)
                            {
                                continue;
                            }

                            const Rml::String& name = property.Get<Rml::String>();

                            if (const Rml::Sprite* const sprite = sheet != nullptr ? sheet->GetSprite(name) : nullptr;
                                sprite != nullptr && sprite->sprite_sheet != nullptr)
                            {
                                const Rml::TextureSource& texture = sprite->sprite_sheet->texture_source;
                                add(texture.GetDefinitionSource(), texture.GetSource());
                            }
                            else
                            {
                                add(from, name);
                            }
                        }
                    }
                }
            }
        }

        return sources;
    }
}

namespace MCRmlArt
{

    void SetReadsAtOnce(bool atOnce)
    {
        AtOnce() = atOnce;
    }

    bool ReadsAtOnce()
    {
        return AtOnce();
    }

    void TexturesReleased()
    {
        AheadState().Given.clear();
    }

    void TextureReleased(std::string_view source)
    {
        MCAheadState& state = AheadState();

        for (const bool hd : {false, true})
        {
            state.Given.erase(KeyOf(source, hd));
        }
    }

    void OnReader(std::function<void()> work)
    {
        Readers().Run(std::move(work));
    }

    void SettleReaders()
    {
        Readers().Settle();
    }

    void GameDataChanged()
    {
        MCAheadState& state = AheadState();
        const auto gameArt = [](std::string_view key)
        {
            const std::string_view source = key.substr(key.starts_with(HdKey)         ? HdKey.size()
                                                       : key.starts_with(OriginalKey) ? OriginalKey.size()
                                                                                      : 0);
            return std::pair{IsGameArt(source) || source.starts_with(MCRmlArt::UnitScheme), source};
        };

        for (auto given = state.Given.begin(); given != state.Given.end();)
        {
            if (const auto [game, source] = gameArt(*given); game)
            {
                state.ReleaseWhenDark.emplace(source);
                given = state.Given.erase(given);
            }
            else
            {
                ++given;
            }
        }

        std::erase_if(state.Reading, [&](const auto& reading) { return gameArt(reading.first).first; });
        state.OutlineColorsRead.reset();
        MapFiles().clear();
        const std::scoped_lock lock(OutlineColors().Lock);
        OutlineColors().Colors.reset();
    }

    void ReleaseChangedArt()
    {
        MCAheadState& state = AheadState();

        for (const std::string& source : std::exchange(state.ReleaseWhenDark, {}))
        {
            Rml::ReleaseTexture(source);
        }
    }

    void Forget()
    {
        MCAheadState& state = AheadState();
        state.ReleaseWhenDark.clear();
        state.Given.clear();
        state.Reading.clear();
        state.OutlineColorsRead.reset();
        MapFiles().clear();
        CampaignReaders().clear();
        const std::scoped_lock lock(OutlineColors().Lock);
        OutlineColors().Colors.reset();
    }

    std::string MapSource(std::string_view scenario, const std::optional<std::string>& package)
    {
        if (MCFanCampaign::InPlayId() == package)
        {
            return std::format("{}{}", MapScheme, scenario);
        }

        return std::format("{}{}{}{}", MapScheme, scenario, CampaignMark, package.value_or(std::string()));
    }

    std::expected<std::array<SDL_Color, 256>, std::string> Colors(std::string_view name)
    {
        const std::expected<MCArtPicture, std::string> picture = ReadArt(std::string(Scheme) + std::string(name));

        if (!picture)
        {
            return std::unexpected(picture.error());
        }

        return picture->Colors;
    }
}
