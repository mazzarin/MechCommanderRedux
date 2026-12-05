#include "stdafx.h"
#include "logistics/MCMissionNames.h"
#include "logistics/MCBriefingText.h"
#include "logistics/MCFanMaps.h"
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
    /// <summary>What a line of only a rule or stars is made of: no heading's words.</summary>
    constexpr std::string_view RuleMarks = "*- \t\r";
    /// <summary>What may stand around a fan campaign's dispatch head (HeaderOf): stars, dashes and blanks.</summary>
    constexpr std::string_view HeaderMarks = "*- \t\r";
    /// <summary>A sender's word before its colon: capitals, digits and spaces ("OP7COM", "BONDSMAN").</summary>
    constexpr std::string_view SenderLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 ";
    /// <summary>A head that numbers its operation and mission ("OP1 MIS16").</summary>
    constexpr std::string_view NumberedOperation = "OP";
    constexpr std::string_view NumberedMission = "MIS";
    /// <summary>A Roman numeral's letters, kept capitals in an operation's name ("Elissa IX").</summary>
    constexpr std::string_view RomanDigits = "IVXLC";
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

    /// <summary>A fan campaign's dispatch head (<see cref="HeaderOf"/>): its operation as written, and its mission's number.</summary>
    struct MCHeader
    {
        std::string Operation;
        std::optional<int32_t> Mission;
    };

    /// <summary>The run of digits at <paramref name="at"/> in <paramref name="text"/>: its end.</summary>
    size_t DigitsEnd(std::string_view text, size_t at)
    {
        while (at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])) != 0)
        {
            ++at;
        }

        return at;
    }

    /// <summary>
    /// Port-only (Redux HD's fan campaigns, 4 Dec): a dispatch's head in the fan campaigns' layouts, stars around it or
    /// not: a sender in capitals, a colon, the operation, a slash and a mission's code of digits, letters and digits
    /// ("OP7COM:X-RAY/02PRDN16", "***CLANCOM:ELISSA IX/01PRDN07***", "BONDSMAN:GUERILLA/01OPMIS02"), or the operation
    /// and mission by number ("OP1 MIS16", no operation's word); none for another line. 1998's FEDCOM line is one too.
    /// </summary>
    std::optional<MCHeader> HeaderOf(std::string_view visible)
    {
        std::string_view text = visible;
        const size_t first = text.find_first_not_of(HeaderMarks);

        if (first == std::string_view::npos)
        {
            return std::nullopt;
        }

        text = text.substr(first, text.find_last_not_of(HeaderMarks) - first + 1);

        // "OP1 MIS16" (a sender "OP7COM:" read below).
        if (text.starts_with(NumberedOperation))
        {
            const size_t operationEnd = DigitsEnd(text, NumberedOperation.size());
            const size_t missionAt = text.find_first_not_of(' ', operationEnd);

            if (operationEnd > NumberedOperation.size() && missionAt != std::string_view::npos &&
                missionAt > operationEnd && text.substr(missionAt).starts_with(NumberedMission))
            {
                const size_t numberAt = missionAt + NumberedMission.size();
                const size_t numberEnd = DigitsEnd(text, numberAt);
                int32_t number = 0;

                if (numberEnd > numberAt && numberEnd == text.size() &&
                    std::from_chars(text.data() + numberAt, text.data() + numberEnd, number).ec == std::errc())
                {
                    return MCHeader{.Mission = number};
                }
            }
        }

        const size_t colon = text.find(':');
        const size_t slash = colon == std::string_view::npos ? std::string_view::npos : text.find('/', colon);

        if (colon == 0 || slash == std::string_view::npos ||
            text.substr(0, colon).find_first_not_of(SenderLetters) != std::string_view::npos)
        {
            return std::nullopt;
        }

        // The code: digits, letters, digits ("01PRDN07"), the last its mission's number.
        const std::string_view code = Trimmed(text.substr(slash + 1));
        const size_t lettersAt = DigitsEnd(code, 0);
        size_t numberAt = lettersAt;

        while (numberAt < code.size() && std::isupper(static_cast<unsigned char>(code[numberAt])) != 0)
        {
            ++numberAt;
        }

        int32_t number = 0;

        if (lettersAt == 0 || numberAt == lettersAt || DigitsEnd(code, numberAt) != code.size() ||
            numberAt == code.size() ||
            std::from_chars(code.data() + numberAt, code.data() + code.size(), number).ec != std::errc())
        {
            return std::nullopt;
        }

        return MCHeader{.Operation = std::string(Trimmed(text.substr(colon + 1, slash - colon - 1))),
                        .Mission = number};
    }

    /// <summary>
    /// <paramref name="operation"/> (a fan campaign's, in capitals: "ELISSA IX", "X-RAY") as a name: each word's first
    /// letter a capital and the rest small, a Roman numeral kept ("Elissa IX", "X-Ray").
    /// </summary>
    std::string Named(std::string_view operation)
    {
        std::string named;
        std::string word;

        const auto flush = [&named, &word]
        {
            const bool numeral = !word.empty() && word.find_first_not_of(RomanDigits) == std::string::npos;

            for (size_t i = 0; i < word.size(); ++i)
            {
                const auto c = static_cast<unsigned char>(word[i]);
                named += static_cast<char>(numeral || i == 0 ? c : std::tolower(c));
            }

            word.clear();
        };

        for (const char c : operation)
        {
            if (std::isalnum(static_cast<unsigned char>(c)) != 0)
            {
                word += c;
                continue;
            }

            flush();
            named += c;
        }

        flush();
        return named;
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

    // Port-only (stage 8): a match's side briefing has no dispatch head; its starred lines open it. (A fan campaign's
    // head may name no operation, "OP1 MIS16", its title read under it all the same.)
    if (written.Operation.empty() && written.Mission.empty())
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
    // Port-only (Redux HD's fan campaigns, 4 Dec): the head's mission number, when a fan campaign's head marks it.
    std::optional<MCHeader> header;

    // Port-only (the WIP 15 review): the lines as the briefing shows them (MCBriefingText's, to each %n), so a centred
    // title and the line after it in one of the file's lines are two; they were read at the file's own line ends.
    for (const MCBriefingText::MCLine& line : MCBriefingText::Lines(text))
    {
        const std::string& visible = line.Text;

        if (const std::optional<std::string_view> rest = afterMark ? std::nullopt : AfterMark(visible);
            rest.has_value())
        {
            written.Operation = std::string(Trimmed(rest->substr(0, rest->find('/'))));
            afterMark = true;
            continue;
        }

        // Its operation's word stays unread, as a match's sender line's ("COMMAND DESIGNATION:GAMBIT/7PRDN3"): the
        // menus name no operation they don't know. Read from the start, a head is never the title ("***OP1 MIS18***").
        std::optional<MCHeader> head = HeaderOf(visible);

        if (head.has_value() && !afterMark)
        {
            header = std::move(head);
            afterMark = true;
            continue;
        }

        if (!afterMark || head.has_value())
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

        // (A fan campaign's empty starred lines, "******", or a longer rule, are rules too.)
        if (!title.empty() || plain.find_first_not_of(RuleMarks) != std::string_view::npos)
        {
            break;
        }
    }

    for (const std::string& line : title)
    {
        written.Mission += (written.Mission.empty() ? "" : " ") + line;
    }

    // Port-only (Redux HD's fan campaigns, 4 Dec; you: "Operation and number"): a head with no title under it (the
    // Prometheus campaign's Clan missions) names the mission by its operation and number ("Elissa IX, mission 7").
    if (written.Mission.empty() && header.has_value() && !header->Operation.empty() && header->Mission.has_value())
    {
        written.Mission = std::format("{}, mission {}", Named(header->Operation), *header->Mission);
    }

    return written;
}

auto MCMissionNames::Heading(std::string_view text) -> std::string
{
    // Its lines as FromBriefing's.
    for (const MCBriefingText::MCLine& line : MCBriefingText::Lines(text))
    {
        const std::string_view plain = Trimmed(line.Text);

        // Past the dispatch's head, the sender's line and the rules (or a line of stars).
        if (!line.Centred || plain.find_first_not_of(RuleMarks) == std::string_view::npos ||
            AfterMark(plain).has_value() || IsSenderLine(plain) || HeaderOf(plain).has_value())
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

auto MCMissionNames::Title(std::string_view briefingFile, std::string_view text, std::string_view fileName)
    -> std::string
{
    if (std::string named = Mission(briefingFile, FromBriefing(text).Mission); !named.empty())
    {
        return named;
    }

    if (std::string heading = Heading(text); !heading.empty())
    {
        return heading;
    }

    return std::string(fileName);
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

    if (const auto found = Names().Maps.find(key); found != Names().Maps.end())
    {
        return found->second;
    }

    // Port-only (Redux HD): a fan map by the fan maps' table's name for it.
    if (const MCOptionalRef<const MCFanMaps::MCFanMap> fan = MCFanMaps::Find(file);
        fan.has_value() && !fan->get().Name.empty())
    {
        return fan->get().Name;
    }

    return std::string(written);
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
