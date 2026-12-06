#include "stdafx.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCFanMaps.h"
#include "logistics/MCMissionNames.h"
#include "MCPort.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "main/MCGamePaths.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "platform/MCFileSystem.h"
#include "platform/MCServices.h"

namespace
{
    /// <summary>The longest line the room reads of a description (the original's buffer).</summary>
    constexpr int32_t LongestLine = 0xfe;
    /// <summary>The packets: the room's facts, then its description.</summary>
    constexpr int32_t FactsPacket = 0;
    constexpr int32_t DescriptionPacket = 1;
    /// <summary>Digits in a group of points' thousands.</summary>
    constexpr size_t DigitsGrouped = 3;
    /// <summary>What a description's line may have round its words.</summary>
    constexpr std::string_view Blanks = " \t";
    /// <summary>1998's banners' mark, and what lies round a banner's words (the marks and blanks).</summary>
    constexpr char Asterisk = '*';
    constexpr std::string_view BannerMarks = " \t*";

    /// <summary>Whether <paramref name="line"/> is <see cref="NoArtilleryLine"/>, whatever its capitals and blanks.</summary>
    bool SaysNoArtillery(std::string_view line)
    {
        const size_t first = line.find_first_not_of(Blanks);

        if (first == std::string_view::npos)
        {
            return false;
        }

        const std::string_view words = line.substr(first, line.find_last_not_of(Blanks) - first + 1);
        return MCPort::StrICmp(words, NoArtilleryLine) == 0;
    }

    /// <summary>
    /// Room packet <paramref name="file"/> (its name without the extension) in folder <paramref name="folder"/> read,
    /// its name as the menus show it (MCMatchMap::Name) left to the game's thread (MCMissionNames is its own); none when
    /// it can't be. Any thread.
    /// </summary>
    std::optional<MCMatchMap> ReadPacket(std::string_view folder, std::string_view file)
    {
        const std::string path = GamePath(folder, file, MCMatchMapExtension);
        MCPacketFile packets;
        MCFitIniFile facts;
        MCMatchMap map{.File = std::string(file)};

        if (packets.Open(path) != 0 || packets.SeekPacket(FactsPacket) != 0 ||
            facts.Open(packets, packets.GetPacketSize()) != 0 || facts.SeekBlock("Multiplayer") != 0)
        {
            SDL_Log("CHOOSE MAP: %s can't be read", path.c_str());
            return std::nullopt;
        }

        const MCFitResult<std::string> name = facts.Read<std::string>("LongMissionName");
        const MCFitResult<std::string> mapFile = facts.Read<std::string>("MapFileName");

        if (!name.has_value() || !mapFile.has_value())
        {
            SDL_Log("CHOOSE MAP: %s has no name or map", path.c_str());
            return std::nullopt;
        }

        map.Written = *name;
        map.MapFile = *mapFile;

        // Port-only (Redux HD): its time limit and needs as the room shows them (MCRoomModel::LoadMission): its mission's
        // own limit, which the battle plays (the packet's only where its mission can't be read), and what its mission's
        // weather and time of day need with what the packet says.
        const MCFitResult<std::string> mission = facts.Read<std::string>(MCMissionNameKey);
        const std::optional<MCMissionSettings> own =
            mission.has_value() ? MCReadMissionSettings(*mission) : std::optional<MCMissionSettings>();

        if (own.has_value())
        {
            map.Seconds = own->Seconds;
        }
        else if (uint32_t seconds = 0; facts.ReadIdULong(MCMissionTimeKey, seconds) == 0)
        {
            map.Seconds = seconds;
        }

        // Port-only (Redux HD): what its map needs of every game in its room.
        map.Needs = MCMatchNeedsOf(facts.Read<std::string>(MCMatchNeedsKey).value_or(""));
        map.Needs.Features |= own.has_value() ? MCNeedsOf(*own) : 0;

        // Each team's points; an older file has one figure for both (as the room reads it).
        if (facts.SeekBlock("ResourcePoints") == 0)
        {
            uint32_t points = 0;
            uint32_t both = 0;
            const bool hasBoth = facts.ReadIdULong("numPoints", both) == 0;
            map.Team1Points = static_cast<int32_t>(facts.ReadIdULong("Team1Points", points) == 0 ? points
                                                   : hasBoth                                     ? both
                                                                                                 : 0);
            map.Team2Points = static_cast<int32_t>(facts.ReadIdULong("Team2Points", points) == 0 ? points
                                                   : hasBoth                                     ? both
                                                                                                 : 0);
        }

        facts.Close();
        MCFile description;

        if (packets.SeekPacket(DescriptionPacket) == 0 && description.Open(packets, packets.GetPacketSize()) == 0)
        {
            while (!description.Eof())
            {
                map.Description.push_back(description.ReadLine(LongestLine));
            }
        }

        map.NoArtillery = std::ranges::any_of(map.Description, SaysNoArtillery);
        return map;
    }

    /// <summary>
    /// <paramref name="map"/> as the menus show it (the game's thread's): its name (MCMissionNames::Map); a fan map's
    /// authors, whether it's listed, the points its room starts with and its description's fixes (MCFanMaps).
    /// </summary>
    void Dress(MCMatchMap& map)
    {
        map.Name = MCMissionNames::Map(map.File, map.Written);
        map.Fan = !MCFanMaps::Original(map.File);

        if (const MCOptionalRef<const MCFanMaps::MCFanMap> fan = MCFanMaps::Find(map.File); fan.has_value())
        {
            map.By = fan->get().By;
            map.Listed = fan->get().Listed;

            if (fan->get().Points.has_value())
            {
                map.Team1Points = (*fan->get().Points)[0];
                map.Team2Points = (*fan->get().Points)[1];
            }

            MCFanMaps::FixDescription(map.File, map.Description);
        }

        MCDropNameLine(map.Description, map.Name, map.Written);

        // Port-only (Redux HD): a map that needs what this build doesn't know is a later build's, which this one can't
        // play; a co-op room's packet (logistics/MCCoopRoom.h) is a campaign mission's, not a match map.
        map.Listed = map.Listed && map.Needs.Playable() && (map.Needs.Features & MCMatchFeature::Coop) == 0;
    }

    /// <summary>
    /// <paramref name="maps"/> named as the menus show them (MCMissionNames::Map: the game's thread's) and put in order:
    /// by that name, whatever its capitals ("Cache & Kill", "Capture Island", a mod's "deathmatch"), then file.
    /// </summary>
    void NameAndSort(std::vector<MCMatchMap>& maps)
    {
        for (MCMatchMap& map : maps)
        {
            Dress(map);
        }

        const auto folded = [](std::string text)
        {
            std::ranges::transform(text, text.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        };

        // Port-only (Redux HD, the fan maps): 1998's first, then the fan maps (and a player's own), each by name.
        std::ranges::sort(maps, {},
                          [&folded](const MCMatchMap& map) { return std::tuple(map.Fan, folded(map.Name), map.File); });
    }
}

std::string MCGroupedPoints(int32_t points)
{
    std::string digits = std::to_string(std::max(points, 0));

    for (size_t at = digits.size(); at > DigitsGrouped; at -= DigitsGrouped)
    {
        digits.insert(at - DigitsGrouped, ",");
    }

    return digits;
}

std::optional<MCMatchMap> MCReadMatchMap(std::string_view file)
{
    std::optional<MCMatchMap> map = ReadPacket(SavePath, file);

    if (map.has_value())
    {
        Dress(*map);
    }

    return map;
}

std::vector<MCMatchMap> MCMatchMaps()
{
    MCMatchMapCatalogue catalogue;
    catalogue.Wait();
    return catalogue.Maps();
}

MCMatchMapCatalogue& MCMatchMapCatalogue::Game()
{
    static MCMatchMapCatalogue catalogue;
    return catalogue;
}

bool MCMatchMapCatalogue::MCMapFile::Same(const MCMapFile& other) const
{
    return Name == other.Name && InUserFolder == other.InUserFolder && InLauncherFolder == other.InLauncherFolder &&
           InGameFolder == other.InGameFolder && Bytes == other.Bytes && Written == other.Written;
}

auto MCMatchMapCatalogue::PlaceNow() -> MCPlace
{
    return MCPlace{.Folder = SavePath, .Roots = {MCFileSystem::GameRoot(), MCFileSystem::LauncherRoot()}};
}

auto MCMatchMapCatalogue::LookIn(const MCPlace& place, const std::vector<MCMapFile>& known) -> MCLooked
{
    MCLooked looked{.Place = place};

    for (const MCFoundFile& found : MCFileSystem::FindFileSources(GamePath(place.Folder, "*", MCMatchMapExtension)))
    {
        MCMapFile file{.Name = found.Name,
                       .InUserFolder = found.InUserFolder,
                       .InLauncherFolder = found.InLauncherFolder,
                       .InGameFolder = found.InGameFolder};
        const std::filesystem::path path = MCFileSystem::Resolve(GamePath(place.Folder, found.Name));
        std::error_code error;
        file.Bytes = std::filesystem::file_size(path, error);

        if (!error)
        {
            file.Written = std::filesystem::last_write_time(path, error);
        }

        // A file whose size and time can't be told is read each look (its read says why it can't be, if it can't).
        if (error)
        {
            SDL_Log("CHOOSE MAP: the map %s's size and time can't be told (%s)", found.Name.c_str(),
                    error.message().c_str());
            file.Bytes = 0;
            file.Written = {};
        }

        if (const auto was = std::ranges::find_if(known, [&file](const MCMapFile& entry) { return entry.Same(file); });
            !error && was != known.end())
        {
            file.Read = was->Read;
        }
        else
        {
            file.Read = ReadPacket(place.Folder, MCFileSystem::ToUtf8(MCFileSystem::FromUtf8(found.Name).stem()));
            looked.Reads++;
        }

        looked.Files.push_back(std::move(file));
    }

    return looked;
}

void MCMatchMapCatalogue::TakeIn(MCLooked looked)
{
    _PacketsRead += looked.Reads;
    const bool same = _Place == looked.Place &&
                      std::ranges::equal(looked.Files, _Files,
                                         [](const MCMapFile& found, const MCMapFile& had) { return found.Same(had); });
    _Place = std::move(looked.Place);
    _Files = std::move(looked.Files);

    if (same)
    {
        return;
    }

    _Maps.clear();

    for (const MCMapFile& file : _Files)
    {
        if (file.Read.has_value())
        {
            _Maps.push_back(*file.Read);
        }
    }

    NameAndSort(_Maps);
    _Revision++;
}

void MCMatchMapCatalogue::Look()
{
    if (_Look != nullptr)
    {
        return;
    }

    _Look = std::make_unique<MCLookJob>();
    MCLookJob& look = *_Look;
    MCPlace place = PlaceNow();
    std::vector<MCMapFile> known = KnownIn(place);
    look.Thread = std::jthread(
        [&look, place = std::move(place), known = std::move(known)]
        {
            look.Looked = LookIn(place, known);
            look.Done.store(true, std::memory_order_release);
        });
}

void MCMatchMapCatalogue::Update()
{
    if (_Look != nullptr && _Look->Done.load(std::memory_order_acquire))
    {
        FinishLook();
    }
}

void MCMatchMapCatalogue::FinishLook()
{
    if (_Look == nullptr)
    {
        return;
    }

    const std::unique_ptr<MCLookJob> look = std::move(_Look);
    look->Thread.join();
    TakeIn(std::move(look->Looked));
}

void MCMatchMapCatalogue::Wait()
{
    FinishLook();

    if (!Current())
    {
        const MCPlace place = PlaceNow();
        TakeIn(LookIn(place, KnownIn(place)));
    }
}

auto MCMatchMapCatalogue::KnownIn(const MCPlace& place) const -> std::vector<MCMapFile>
{
    // Another folder's files are its own, however alike their names, sizes and times.
    return _Place == place ? _Files : std::vector<MCMapFile>();
}

bool MCMatchMapCatalogue::Current() const
{
    return _Place.has_value() && *_Place == PlaceNow();
}

std::string MCShownMapName(std::string_view written, std::span<const MCMatchMap> maps)
{
    std::optional<std::string_view> shown;

    for (const MCMatchMap& map : maps)
    {
        if (map.Written != written)
        {
            continue;
        }

        if (shown.has_value() && *shown != map.Name)
        {
            return std::string(written);
        }

        shown = map.Name;
    }

    return std::string(shown.value_or(written));
}

void MCDropNameLine(std::vector<std::string>& lines, std::string_view shown, std::string_view written)
{
    // Its letters and digits alone, lower case: "Three is a Magic Number" for "Three Is a Magic Number".
    const auto bare = [](std::string_view text)
    {
        std::string out;

        for (const char c : text)
        {
            if (std::isalnum(static_cast<unsigned char>(c)) != 0)
            {
                out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
        }

        return out;
    };

    const auto first = std::ranges::find_if(lines, [&bare](const std::string& line) { return !bare(line).empty(); });

    if (first == lines.end())
    {
        return;
    }

    const std::string line = bare(*first);

    if (line == bare(shown) || line == bare(written))
    {
        lines.erase(first);
    }
}

MCDescriptionRow MCDescriptionRowOf(std::string_view line)
{
    const size_t first = line.find_first_not_of(Blanks);

    if (first == std::string_view::npos)
    {
        return MCDescriptionRow{.Text = std::string(line)};
    }

    const std::string_view row = line.substr(first, line.find_last_not_of(Blanks) - first + 1);

    if (row.front() != Asterisk && row.back() != Asterisk)
    {
        return MCDescriptionRow{.Text = std::string(line)};
    }

    const size_t from = row.find_first_not_of(BannerMarks);

    if (from == std::string_view::npos)
    {
        return MCDescriptionRow{.Kind = MCDescriptionKind::Rule};
    }

    // Words between asterisks, none among them: the label; anything else a banner's row whole.
    const std::string_view words = row.substr(from, row.find_last_not_of(BannerMarks) - from + 1);

    if (row.front() == Asterisk && row.back() == Asterisk && words.find(Asterisk) == std::string_view::npos)
    {
        return MCDescriptionRow{.Kind = MCDescriptionKind::Label, .Text = std::string(words)};
    }

    return MCDescriptionRow{.Kind = MCDescriptionKind::Cut, .Text = std::string(row)};
}

std::vector<MCDescriptionRow> MCDescriptionRows(const std::vector<std::string>& lines, bool joined)
{
    std::vector<MCDescriptionRow> rows;
    std::string paragraph;

    // A paragraph ends at an empty line and at a banner; joined, it carries on the words since the last banner.
    const auto endParagraph = [&rows, &paragraph, joined]
    {
        if (paragraph.empty())
        {
            return;
        }

        if (joined && !rows.empty() && rows.back().Kind == MCDescriptionKind::Text)
        {
            rows.back().Text += " " + std::exchange(paragraph, {});
            return;
        }

        rows.push_back(MCDescriptionRow{.Text = std::exchange(paragraph, {})});
    };

    for (const std::string& line : lines)
    {
        if (line.empty())
        {
            endParagraph();
            continue;
        }

        MCDescriptionRow row = MCDescriptionRowOf(line);

        if (row.Kind == MCDescriptionKind::Text)
        {
            paragraph += paragraph.empty() ? line : " " + line;
            continue;
        }

        endParagraph();
        rows.push_back(std::move(row));
    }

    endParagraph();
    return rows;
}
