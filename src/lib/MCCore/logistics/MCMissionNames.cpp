#include "stdafx.h"
#include "logistics/MCMissionNames.h"
#include "platform/MCUtf8Path.h"

#include <nlohmann/json.hpp>

namespace
{
    using Json = nlohmann::json;

    /// <summary>The data file's name in the app's ui folder, and its tables' keys.</summary>
    constexpr std::string_view UiFolder = "ui";
    constexpr std::string_view FileName = "missions.json";
    constexpr const char* OperationsKey = "operations";
    constexpr const char* MissionsKey = "missions";
    constexpr const char* MapsKey = "maps";
    constexpr const char* ObjectivesKey = "objectives";
    /// <summary>An objective's entry's keys: its 1998 words, and the menus' words for them.</summary>
    constexpr const char* WrittenKey = "written";
    constexpr const char* ShownKey = "shown";
    /// <summary>A match map's file's extension, as the maps' table keys them ("caldera.mpk").</summary>
    constexpr std::string_view MapExtension = ".mpk";
    /// <summary>
    /// The line a briefing names its operation on, before the word (its operation's, then a slash): the Inner Sphere's
    /// FEDCOM, or STARCOM in the single missions played against a Clan's aces (ACEHUNT's, PAREDUX's).
    /// </summary>
    constexpr std::array<std::string_view, 2> OperationMarks = {"FEDCOM:", "STARCOM:"};
    /// <summary>The dispatch's starred head over every briefing ("****CLASSIFIED****"), never its mission's title.</summary>
    constexpr std::string_view ClassifiedHead = "CLASSIFIED";
    /// <summary>The formatting code that centres a briefing's line (after its %).</summary>
    constexpr char CentreCode = 'c';
    /// <summary>What a line of only a rule or stars is made of: no heading's words.</summary>
    constexpr std::string_view RuleMarks = "*- \t\r";
    /// <summary>The most a data file may hold (it is a few kilobytes): a larger one isn't read.</summary>
    constexpr std::uintmax_t MostFileBytes = 1 << 20;

    /// <summary>An objective's 1998 words, and the menus' words for them.</summary>
    struct MCObjectiveWords
    {
        std::string Written;
        std::string Shown;
    };

    struct MCNames
    {
        bool Read = false;
        /// <summary>
        /// The operations by their written word; the missions by their briefing's file, the match maps by their room
        /// packet's, lower case.
        /// </summary>
        std::unordered_map<std::string, std::string> Operations;
        std::unordered_map<std::string, std::string> Missions;
        std::unordered_map<std::string, std::string> Maps;
        /// <summary>The objectives' words by their briefing's file (lower case) and number.</summary>
        std::map<std::pair<std::string, int32_t>, MCObjectiveWords> Objectives;
    };

    /// <summary>What follows the operation's mark on a briefing's line; none when the line has none.</summary>
    std::optional<std::string_view> AfterMark(std::string_view line)
    {
        for (const std::string_view mark : OperationMarks)
        {
            if (const size_t at = line.find(mark); at != std::string_view::npos)
            {
                return line.substr(at + mark.size());
            }
        }

        return std::nullopt;
    }

    /// <summary>
    /// Whether <paramref name="plain"/> is a dispatch's sender line: its words, a colon, then a code with a slash
    /// ("COMMAND DESIGNATION:GAMBIT/7PRDN3", a match's; the campaigns' FEDCOM line the same form).
    /// </summary>
    bool IsSenderLine(std::string_view plain)
    {
        const size_t colon = plain.find(':');
        return colon != std::string_view::npos && colon > 0 && plain.find('/', colon) != std::string_view::npos;
    }

    MCNames& Names()
    {
        static MCNames names;
        return names;
    }

    std::string_view Trimmed(std::string_view text)
    {
        constexpr std::string_view Blanks = " \t\r";
        const size_t first = text.find_first_not_of(Blanks);

        if (first == std::string_view::npos)
        {
            return {};
        }

        return text.substr(first, text.find_last_not_of(Blanks) - first + 1);
    }

    /// <summary>A briefing's line read: its words without its formatting codes, and whether it's centred.</summary>
    struct MCLine
    {
        std::string Text;
        /// <summary>Its %c: 1998's briefings centre their heads (the dispatch's, the sender's, the rules, the title).</summary>
        bool Centred = false;
    };

    /// <summary>
    /// A briefing line's words without its formatting codes (MCSmuti's: %fc and a colour's digit, %f and a font's
    /// letter, %t and a tab's digits, %c, %n and the like), and whether it's centred.
    /// </summary>
    MCLine ReadLine(std::string_view line)
    {
        MCLine read;

        for (size_t at = 0; at < line.size(); ++at)
        {
            if (line[at] != '%' || at + 1 >= line.size())
            {
                read.Text += line[at];
                continue;
            }

            const char code = line[++at];

            if (code == 'f' && at + 1 < line.size())
            {
                // %fc and one digit (a colour); %f and one letter (a font).
                at += line[at + 1] == 'c' && at + 2 < line.size() ? 2 : 1;
            }
            else if (code == 't')
            {
                while (at + 1 < line.size() && std::isdigit(static_cast<unsigned char>(line[at + 1])) != 0)
                {
                    ++at;
                }
            }
            else if (code == CentreCode)
            {
                read.Centred = true;
            }
        }

        return read;
    }

    /// <summary><paramref name="text"/>'s lines, without their line ends' \n (a \r kept: the lines are trimmed).</summary>
    std::vector<std::string_view> Lines(std::string_view text)
    {
        std::vector<std::string_view> lines;

        for (size_t start = 0; start <= text.size();)
        {
            const size_t end = std::min(text.find('\n', start), text.size());
            lines.push_back(text.substr(start, end - start));
            start = end + 1;
        }

        return lines;
    }

    /// <summary>A title line's words, between its runs of stars ("***DESTROY CLAN***"); none for another line.</summary>
    std::optional<std::string> Starred(std::string_view visible)
    {
        const std::string_view text = Trimmed(visible);

        if (text.size() < 2 || text.front() != '*' || text.back() != '*')
        {
            return std::nullopt;
        }

        const size_t first = text.find_first_not_of("* ");
        const size_t last = text.find_last_not_of("* ");

        if (first == std::string_view::npos || last < first)
        {
            return std::nullopt;
        }

        return std::string(text.substr(first, last - first + 1));
    }

    /// <summary>The strings of <paramref name="table"/>, each by its key as <paramref name="key"/> makes it.</summary>
    std::unordered_map<std::string, std::string> StringsOf(const Json& table,
                                                           const std::function<std::string(std::string_view)>& key)
    {
        std::unordered_map<std::string, std::string> strings;

        if (!table.is_object())
        {
            return strings;
        }

        for (const auto& [name, value] : table.items())
        {
            if (value.is_string() && !value.get_ref<const std::string&>().empty())
            {
                strings.emplace(key(name), value.get<std::string>());
            }
            else
            {
                SDL_Log("MCMissionNames: '%s' has no name, so it shows as written", name.c_str());
            }
        }

        return strings;
    }

    /// <summary>
    /// The objectives' words of <paramref name="table"/> (each briefing's file an object of numbers, each number an object
    /// with "written" and "shown"); an entry without both, or not numbered from 1, left out.
    /// </summary>
    std::map<std::pair<std::string, int32_t>, MCObjectiveWords> ObjectivesOf(const Json& table)
    {
        std::map<std::pair<std::string, int32_t>, MCObjectiveWords> objectives;

        if (!table.is_object())
        {
            return objectives;
        }

        const auto text = [](const Json& entry, const char* key)
        { return entry.contains(key) && entry.at(key).is_string() ? entry.at(key).get<std::string>() : std::string(); };

        for (const auto& [file, numbers] : table.items())
        {
            if (!numbers.is_object())
            {
                SDL_Log("MCMissionNames: '%s' has no objectives' numbers, so its objectives show as written",
                        file.c_str());
                continue;
            }

            for (const auto& [key, words] : numbers.items())
            {
                int32_t number = 0;
                const auto [end, error] = std::from_chars(key.data(), key.data() + key.size(), number);
                MCObjectiveWords entry{.Written = text(words, WrittenKey), .Shown = text(words, ShownKey)};

                if (error != std::errc() || end != key.data() + key.size() || number < 1 || entry.Written.empty() ||
                    entry.Shown.empty())
                {
                    SDL_Log("MCMissionNames: '%s' objective '%s' has no words to show, so it shows as written",
                            file.c_str(), key.c_str());
                    continue;
                }

                objectives.emplace(std::pair(MCMissionNames::Lowered(file), number), std::move(entry));
            }
        }

        return objectives;
    }

    void ReadAppFileOnce()
    {
        if (Names().Read)
        {
            return;
        }

        Names().Read = true;

        if (const auto read = MCMissionNames::Load(MCMissionNames::AppFile()); !read)
        {
            SDL_Log("MCMissionNames: %s; every name shows as its briefing writes it", read.error().c_str());
        }
    }
}

auto MCMissionNames::FromBriefing(std::string_view text) -> MCWritten
{
    MCWritten written = FromBriefing(text, true);

    // Port-only (stage 8): a match's side briefing has no dispatch head; its starred lines open it.
    if (written.Operation.empty())
    {
        written = FromBriefing(text, false);
    }

    return written;
}

auto MCMissionNames::FromBriefing(std::string_view text, bool marked) -> MCWritten
{
    MCWritten written;
    bool afterMark = !marked;
    std::vector<std::string> title;

    for (const std::string_view line : Lines(text))
    {
        const std::string visible = ReadLine(line).Text;

        if (const std::optional<std::string_view> rest = afterMark ? std::nullopt : AfterMark(visible);
            rest.has_value())
        {
            written.Operation = std::string(Trimmed(rest->substr(0, rest->find('/'))));
            afterMark = true;
            continue;
        }

        if (!afterMark)
        {
            continue;
        }

        if (std::optional<std::string> words = Starred(visible); words.has_value())
        {
            // Read from the start (a match's side briefing), its head comes first.
            if (*words != ClassifiedHead)
            {
                title.push_back(std::move(*words));
            }

            continue;
        }

        // Before the title only the rule between them (dashes), a blank line or, read from the start, the sender's line;
        // after it, the title has ended.
        const std::string_view plain = Trimmed(visible);

        if (title.empty() && !marked && IsSenderLine(plain))
        {
            continue;
        }

        if (!title.empty() || plain.find_first_not_of('-') != std::string_view::npos)
        {
            break;
        }
    }

    for (const std::string& line : title)
    {
        written.Mission += (written.Mission.empty() ? "" : " ") + line;
    }

    return written;
}

auto MCMissionNames::Heading(std::string_view text) -> std::string
{
    for (const std::string_view raw : Lines(text))
    {
        const MCLine line = ReadLine(raw);
        const std::string_view plain = Trimmed(line.Text);

        // Past the dispatch's head, the sender's line and the rules (or a line of stars).
        if (!line.Centred || plain.find_first_not_of(RuleMarks) == std::string_view::npos ||
            AfterMark(plain).has_value() || IsSenderLine(plain))
        {
            continue;
        }

        std::string words = Starred(plain).value_or(std::string(plain));

        if (words != ClassifiedHead)
        {
            return words;
        }
    }

    return {};
}

auto MCMissionNames::Load(const std::filesystem::path& file) -> std::expected<void, std::string>
{
    Names() = MCNames{.Read = true};
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(file, error);

    if (error || size > MostFileBytes)
    {
        return std::unexpected(std::format("the missions' names {} can't be read{}", MCFileSystem::ToUtf8(file),
                                           error ? std::format(" ({})", error.message()) : std::string(": too large")));
    }

    std::ifstream in(file, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const Json parsed = Json::parse(bytes, nullptr, false);

    if (!parsed.is_object())
    {
        return std::unexpected(std::format("the missions' names {} aren't a JSON object", MCFileSystem::ToUtf8(file)));
    }

    const auto table = [&parsed](const char* key) { return parsed.contains(key) ? parsed.at(key) : Json(); };
    Names().Operations = StringsOf(table(OperationsKey), [](std::string_view key) { return std::string(key); });
    Names().Missions = StringsOf(table(MissionsKey), MCMissionNames::Lowered);
    Names().Maps = StringsOf(table(MapsKey), MCMissionNames::Lowered);
    Names().Objectives = ObjectivesOf(table(ObjectivesKey));
    return {};
}

auto MCMissionNames::Lowered(std::string_view text) -> std::string
{
    std::string lower(text);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return lower;
}

auto MCMissionNames::AppFile() -> std::filesystem::path
{
    // SDL's base path is the program's folder, or the Mac app's resources (null when it can't tell).
    const char* base = SDL_GetBasePath();
    const std::filesystem::path folder = base != nullptr ? MCFileSystem::FromUtf8(base) : std::filesystem::path();
    return folder / UiFolder / FileName;
}

auto MCMissionNames::Mission(std::string_view briefingFile, std::string_view written) -> std::string
{
    ReadAppFileOnce();
    const auto found = Names().Missions.find(Lowered(briefingFile));
    return found != Names().Missions.end() ? found->second : std::string(written);
}

auto MCMissionNames::Operation(std::string_view written) -> std::string
{
    ReadAppFileOnce();
    const auto found = Names().Operations.find(std::string(written));
    return found != Names().Operations.end() ? found->second : std::string(written);
}

auto MCMissionNames::Map(std::string_view file, std::string_view written) -> std::string
{
    ReadAppFileOnce();
    std::string key = Lowered(file);

    if (!key.ends_with(MapExtension))
    {
        key += MapExtension;
    }

    const auto found = Names().Maps.find(key);
    return found != Names().Maps.end() ? found->second : std::string(written);
}

auto MCMissionNames::Objective(std::string_view briefingFile, int32_t number, std::string_view written) -> std::string
{
    ReadAppFileOnce();
    const auto found = Names().Objectives.find(std::pair(Lowered(briefingFile), number));

    if (found == Names().Objectives.end() || !written.starts_with(found->second.Written))
    {
        return std::string(written);
    }

    return found->second.Shown + std::string(written.substr(found->second.Written.size()));
}
