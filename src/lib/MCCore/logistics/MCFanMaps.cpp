#include "stdafx.h"
#include "logistics/MCFanMaps.h"
#include "logistics/MCMissionNames.h"
#include "platform/MCUtf8Path.h"

#include <nlohmann/json.hpp>

#include <unordered_set>

namespace
{
    using Json = nlohmann::json;
    using MCFanMaps::MCFanMap;
    using MCFanMaps::MCFix;

    /// <summary>The data file's name in the app's ui folder, and its keys.</summary>
    constexpr std::string_view UiFolder = "ui";
    constexpr std::string_view FileName = "fan_maps.json";
    constexpr const char* OriginalKey = "original";
    constexpr const char* MapsKey = "maps";
    constexpr const char* BriefingsKey = "briefings";
    constexpr const char* NameKey = "name";
    constexpr const char* ByKey = "by";
    constexpr const char* ListedKey = "listed";
    constexpr const char* PointsKey = "points";
    constexpr const char* DescriptionKey = "description";
    constexpr const char* QuoteKey = "quote";
    constexpr const char* ShownKey = "shown";
    /// <summary>A match map's file's extension, as the table keys them ("arena2.mpk").</summary>
    constexpr std::string_view MapExtension = ".mpk";
    /// <summary>The most a data file may hold (it is tens of kilobytes): a larger one isn't read.</summary>
    constexpr std::uintmax_t MostFileBytes = 1 << 22;
    /// <summary>What a line its fixes left holding only these is: blank, so taken out.</summary>
    constexpr std::string_view Blanks = " \t\r";
    /// <summary>The highest character Latin-1, the maps' texts' own, has.</summary>
    constexpr uint32_t HighestLatin1 = 0xff;

    struct MCTable
    {
        bool Read = false;
        /// <summary>The fan maps by their room packet's file, lower case with its extension.</summary>
        std::unordered_map<std::string, MCFanMap> Maps;
        /// <summary>1998's room packets, the same way.</summary>
        std::unordered_set<std::string> Original;
        /// <summary>The briefings' fixes by their file's name, lower case.</summary>
        std::unordered_map<std::string, std::vector<MCFix>> Briefings;
    };

    MCTable& Table()
    {
        static MCTable table;
        return table;
    }

    /// <summary>
    /// A room packet's key in the table: its file's name lower case, with its extension, from its name or a game path
    /// to it (a guest's room loads the path its host sends: "data\savegame\ARENA2.MPK").
    /// </summary>
    std::string MapKey(std::string_view file)
    {
        if (const size_t slash = file.find_last_of("\\/"); slash != std::string_view::npos)
        {
            file = file.substr(slash + 1);
        }

        std::string key = MCMissionNames::Lowered(file);

        if (!key.ends_with(MapExtension))
        {
            key += MapExtension;
        }

        return key;
    }

    /// <summary>
    /// <paramref name="utf8"/>, the data file's text, in Latin-1 as the maps' files have their words; none when it has
    /// a character Latin-1 lacks or isn't UTF-8.
    /// </summary>
    std::optional<std::string> Latin1Of(std::string_view utf8)
    {
        std::string out;
        out.reserve(utf8.size());

        for (size_t at = 0; at < utf8.size();)
        {
            const auto lead = static_cast<unsigned char>(utf8[at]);

            if (lead < 0x80)
            {
                out += static_cast<char>(lead);
                ++at;
                continue;
            }

            // Two bytes (110xxxxx 10xxxxxx) reach every Latin-1 character; anything longer is past it.
            if ((lead & 0xe0) != 0xc0 || at + 1 >= utf8.size() ||
                (static_cast<unsigned char>(utf8[at + 1]) & 0xc0) != 0x80)
            {
                return std::nullopt;
            }

            const uint32_t code = ((lead & 0x1fu) << 6) | (static_cast<unsigned char>(utf8[at + 1]) & 0x3fu);

            if (code > HighestLatin1)
            {
                return std::nullopt;
            }

            out += static_cast<char>(code);
            at += 2;
        }

        return out;
    }

    /// <summary>A list of fixes from the data file's <paramref name="json"/>; why not when one isn't a quote and a text.</summary>
    std::expected<std::vector<MCFix>, std::string> FixesOf(const Json& json, std::string_view whose)
    {
        std::vector<MCFix> fixes;

        if (!json.is_array())
        {
            return std::unexpected(std::format("{}'s fixes aren't a list", whose));
        }

        for (const Json& fix : json)
        {
            if (!fix.is_object() || !fix.contains(QuoteKey) || !fix.at(QuoteKey).is_string() ||
                !fix.contains(ShownKey) || !fix.at(ShownKey).is_string())
            {
                return std::unexpected(std::format("a fix of {} has no quote and text", whose));
            }

            const std::optional<std::string> quote = Latin1Of(fix.at(QuoteKey).get<std::string>());
            const std::optional<std::string> shown = Latin1Of(fix.at(ShownKey).get<std::string>());

            if (!quote.has_value() || !shown.has_value() || quote->empty())
            {
                return std::unexpected(std::format("a fix of {} isn't Latin-1 text, or quotes nothing", whose));
            }

            fixes.push_back(MCFix{.Quote = *quote, .Shown = *shown});
        }

        return fixes;
    }

    /// <summary>A fan map from the data file's <paramref name="json"/>; why not when it isn't one.</summary>
    std::expected<MCFanMap, std::string> MapOf(const Json& json, std::string_view file)
    {
        if (!json.is_object())
        {
            return std::unexpected(std::format("{} isn't an object", file));
        }

        MCFanMap map;
        const auto text = [&json](const char* key)
        { return json.contains(key) && json.at(key).is_string() ? json.at(key).get<std::string>() : std::string(); };
        map.Name = text(NameKey);
        map.By = text(ByKey);
        map.Listed = !json.contains(ListedKey) || !json.at(ListedKey).is_boolean() || json.at(ListedKey).get<bool>();

        if (json.contains(PointsKey))
        {
            const Json& points = json.at(PointsKey);

            if (!points.is_array() || points.size() != 2 || !points[0].is_number_integer() ||
                !points[1].is_number_integer() || points[0].get<int64_t>() < 0 || points[1].get<int64_t>() < 0 ||
                points[0].get<int64_t>() > INT32_MAX || points[1].get<int64_t>() > INT32_MAX)
            {
                return std::unexpected(std::format("{}'s points aren't two counts", file));
            }

            map.Points = std::array{static_cast<int32_t>(points[0].get<int64_t>()),
                                    static_cast<int32_t>(points[1].get<int64_t>())};
        }

        if (json.contains(DescriptionKey))
        {
            auto fixes = FixesOf(json.at(DescriptionKey), file);

            if (!fixes)
            {
                return std::unexpected(fixes.error());
            }

            map.Description = std::move(*fixes);
        }

        return map;
    }

    void ReadAppFileOnce()
    {
        if (Table().Read)
        {
            return;
        }

        Table().Read = true;

        if (const auto read = MCFanMaps::Load(MCFanMaps::AppFile()); !read)
        {
            SDL_Log("MCFanMaps: %s; every map shows as written", read.error().c_str());
        }
    }
}

auto MCFanMaps::Load(const std::filesystem::path& file) -> std::expected<void, std::string>
{
    Table() = MCTable{.Read = true};
    const std::string where = MCFileSystem::ToUtf8(file);
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(file, error);

    if (error || size > MostFileBytes)
    {
        return std::unexpected(std::format("the fan maps' table {} can't be read{}", where,
                                           error ? std::format(" ({})", error.message()) : std::string(": too large")));
    }

    std::ifstream in(file, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const Json parsed = Json::parse(bytes, nullptr, false);

    if (!parsed.is_object())
    {
        return std::unexpected(std::format("the fan maps' table {} isn't a JSON object", where));
    }

    MCTable table{.Read = true};

    if (parsed.contains(OriginalKey) && parsed.at(OriginalKey).is_array())
    {
        for (const Json& name : parsed.at(OriginalKey))
        {
            if (name.is_string())
            {
                table.Original.insert(MapKey(name.get<std::string>()));
            }
        }
    }

    if (parsed.contains(MapsKey) && parsed.at(MapsKey).is_object())
    {
        for (const auto& [file, json] : parsed.at(MapsKey).items())
        {
            auto map = MapOf(json, file);

            if (!map)
            {
                return std::unexpected(std::format("the fan maps' table {}: {}", where, map.error()));
            }

            table.Maps.insert_or_assign(MapKey(file), std::move(*map));
        }
    }

    if (parsed.contains(BriefingsKey) && parsed.at(BriefingsKey).is_object())
    {
        for (const auto& [briefing, json] : parsed.at(BriefingsKey).items())
        {
            auto fixes = FixesOf(json, briefing);

            if (!fixes)
            {
                return std::unexpected(std::format("the fan maps' table {}: {}", where, fixes.error()));
            }

            table.Briefings.insert_or_assign(MCMissionNames::Lowered(briefing), std::move(*fixes));
        }
    }

    Table() = std::move(table);
    return {};
}

auto MCFanMaps::AppFile() -> std::filesystem::path
{
    // SDL's base path is the program's folder, or the Mac app's resources (null when it can't tell).
    const char* base = SDL_GetBasePath();
    const std::filesystem::path folder = base != nullptr ? MCFileSystem::FromUtf8(base) : std::filesystem::path();
    return folder / UiFolder / FileName;
}

auto MCFanMaps::Find(std::string_view file) -> MCOptionalRef<const MCFanMap>
{
    ReadAppFileOnce();
    const auto found = Table().Maps.find(MapKey(file));
    return found != Table().Maps.end() ? MCOptionalRef<const MCFanMap>(found->second) : std::nullopt;
}

auto MCFanMaps::Original(std::string_view file) -> bool
{
    ReadAppFileOnce();
    // A table without 1998's list (none read) can't tell them apart: every map as 1998's, none listed apart.
    return Table().Original.empty() || Table().Original.contains(MapKey(file));
}

auto MCFanMaps::FixDescription(std::string_view file, std::vector<std::string>& lines) -> void
{
    const MCOptionalRef<const MCFanMap> map = Find(file);

    if (!map.has_value())
    {
        return;
    }

    for (const MCFix& fix : map->get().Description)
    {
        const auto line = std::ranges::find_if(lines, [&fix](const std::string& text)
                                               { return text.find(fix.Quote) != std::string::npos; });

        if (line == lines.end())
        {
            continue;
        }

        line->replace(line->find(fix.Quote), fix.Quote.size(), fix.Shown);

        if (line->find_first_not_of(Blanks) == std::string::npos)
        {
            lines.erase(line);
        }
    }
}

auto MCFanMaps::FixBriefing(std::string_view briefingFile, std::string text) -> std::string
{
    ReadAppFileOnce();
    const auto found = Table().Briefings.find(MCMissionNames::Lowered(briefingFile));

    if (found == Table().Briefings.end())
    {
        return text;
    }

    for (const MCFix& fix : found->second)
    {
        if (const size_t at = text.find(fix.Quote); at != std::string::npos)
        {
            text.replace(at, fix.Quote.size(), fix.Shown);
        }
    }

    return text;
}
