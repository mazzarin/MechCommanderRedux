#include "stdafx.h"
#include "logistics/MCBriefingText.h"

namespace
{
    /// <summary>The formatting codes' lead and the codes the reading follows (MCSmuti's: a line's end, a font, a tab).</summary>
    constexpr char CodeMark = '%';
    constexpr char LineEnd = 'n';
    constexpr char FontCode = 'f';
    constexpr char ColorCode = 'c';
    constexpr char TabCode = 't';
    /// <summary>Characters under this are left out, as MCSmuti leaves them (the file's own line ends).</summary>
    constexpr unsigned char FirstPrinted = 0x20;

    /// <summary>The lines the parts are found by.</summary>
    constexpr std::string_view Stars = "***";
    constexpr std::string_view FireSupportLine = "FIRE SUPPORT:";
    constexpr std::string_view ArtilleryLine = "ARTILLERY:";
    constexpr std::string_view SensorProbeLine = "SENSOR PROBE:";
    constexpr std::string_view CameraDroneLine = "CAMERA DRONE:";
    constexpr std::string_view SmallWord = "Small";
    constexpr std::string_view LargeWord = "Large";
    constexpr std::string_view WarningLead = "**TACTICAL";
    constexpr std::string_view WarningMark = "**";
    constexpr std::string_view ItemMark = "*";
    constexpr std::string_view DashItemMark = "- ";
    constexpr std::string_view EndLine = "<<<<END DISPATCH";
    /// <summary>
    /// The fan campaigns' ends of a dispatch: a run of at least two arrows then END ("<<<<< END DISPATCH", "<<END
    /// DISPATCH>>", ">>>>END DATA"), or three or more arrows alone ("<<<").
    /// </summary>
    constexpr std::string_view EndMarks = "<>";
    constexpr std::string_view EndWord = "END";
    constexpr size_t LeastEndMarks = 2;
    constexpr size_t LeastBareEndMarks = 3;
    /// <summary>The least run of dashes a rule is: 1998's are ten, the fan campaigns' from five to twenty.</summary>
    constexpr size_t LeastRule = 5;
    constexpr char RuleMark = '-';
    /// <summary>
    /// The marks an objective's number may have after it: 1998's dash ("1-Destroy"), the fan campaigns' "1.", "1.)", "1)"
    /// and "1:".
    /// </summary>
    constexpr std::string_view NumberMarks = "-.):";
    constexpr char OpenBracket = '(';
    /// <summary>
    /// A line a paragraph never carries on to: one under a short heading (at most this many words, no full stop or
    /// other closing mark: "Waypoints", "ELEMENTALS"), one opening with a label ("Speed: 3 m/s"), or a bullet.
    /// </summary>
    constexpr size_t MostShortHeadingWords = 3;
    constexpr std::string_view ClosingMarks = ".!?:;,\"')*";
    /// <summary>The most words a heading over objectives has ("Primary:", "Secondary Objectives:").</summary>
    constexpr size_t MostHeadingWords = 3;
    constexpr char HeadingMark = ':';
    /// <summary>The words a fan campaign heads its objectives with, alone on a line ("PRIMARY", "Secondary").</summary>
    constexpr std::array<std::string_view, 5> ObjectivesHeadings = {"PRIMARY", "SECONDARY", "BONUS", "OPTIONAL",
                                                                    "OBJECTIVES"};
    /// <summary>ObjectiveOf's due number when an objective must have a mark after its number.</summary>
    constexpr size_t NoObjectiveDue = 0;
    /// <summary>The fire support's one line when it gives nothing.</summary>
    constexpr std::string_view NoFireSupport = "None";
    /// <summary>
    /// A time limit's line: TIME LIMIT and its time (minutes, or minutes:seconds), and nothing but these words ("MISSION
    /// TIME LIMIT- 15:00", "%t9OBJECTIVE TIME LIMIT- 06:00", "TIME LIMIT: 25 MINUTES", "***25 MINUTE TIME LIMIT***"); an
    /// objective's names OBJECTIVE.
    /// </summary>
    constexpr std::string_view TimeWord = "TIME";
    constexpr std::string_view LimitWord = "LIMIT";
    constexpr std::string_view ObjectiveWord = "OBJECTIVE";
    constexpr std::array<std::string_view, 3> LimitWords = {"MISSION", "MINUTE", "MINUTES"};
    constexpr char TimeMark = ':';
    constexpr size_t SecondsDigits = 2;
    constexpr int32_t SecondsPerMinute = 60;
    /// <summary>Words too common to tell two objectives' words apart (campaign_lint.py's).</summary>
    constexpr std::array<std::string_view, 5> CommonWords = {"THE", "A", "OF", "ALL", "TO"};
    /// <summary>A briefing's note after a secondary objective's words, in upper case ("Destroy Bridge (secondary)").</summary>
    constexpr std::string_view SecondaryNote = "(SECONDARY)";

    std::string Trimmed(std::string_view text)
    {
        const size_t first = text.find_first_not_of(' ');

        if (first == std::string_view::npos)
        {
            return {};
        }

        return std::string(text.substr(first, text.find_last_not_of(' ') - first + 1));
    }

    /// <summary><paramref name="text"/> with each run of spaces one space, trimmed.</summary>
    std::string Spaced(std::string_view text)
    {
        std::string spaced;

        for (const char c : text)
        {
            if (c != ' ' || (!spaced.empty() && spaced.back() != ' '))
            {
                spaced += c;
            }
        }

        return Trimmed(spaced);
    }

    /// <summary>The number after <paramref name="lead"/> in <paramref name="line"/>, and before <paramref name="word"/> when given.</summary>
    int32_t NumberIn(std::string_view line, std::string_view lead, std::string_view word = {})
    {
        size_t at = line.find(lead);

        if (at == std::string_view::npos)
        {
            return 0;
        }

        std::string_view rest = line.substr(at + lead.size());

        if (!word.empty())
        {
            const size_t end = rest.find(word);

            if (end == std::string_view::npos)
            {
                return 0;
            }

            // The last number before the word.
            rest = rest.substr(0, end);
            const size_t last = rest.find_last_of("0123456789");

            if (last == std::string_view::npos)
            {
                return 0;
            }

            at = rest.find_last_not_of("0123456789", last);
            rest = rest.substr(at == std::string_view::npos ? 0 : at + 1);
        }

        const size_t digits = rest.find_first_of("0123456789");
        int32_t number = 0;

        if (digits != std::string_view::npos)
        {
            const std::string_view from = rest.substr(digits);
            std::from_chars(from.data(), from.data() + from.size(), number);
        }

        return number;
    }

    /// <summary>
    /// An objective's line: its text after its number and mark ("1-Destroy the HQ", 1998's; "1. Destroy", "1.) Destroy",
    /// "1) Destroy", the fan campaigns'), or after the number alone when it is <paramref name="due"/>, the next
    /// objective's ("2 Destroy"; 0 for none); none for another line, or a time ("12:00").
    /// </summary>
    std::optional<std::string> ObjectiveOf(std::string_view line, size_t due)
    {
        // "(1) Destroy", 1998's match maps' way: the bracket before the number left out, the one after it a mark.
        if (line.size() > 1 && line.front() == OpenBracket && std::isdigit(static_cast<unsigned char>(line[1])) != 0)
        {
            line.remove_prefix(1);
        }

        size_t digits = 0;

        while (digits < line.size() && std::isdigit(static_cast<unsigned char>(line[digits])) != 0)
        {
            ++digits;
        }

        const size_t marksAt = digits == 0 ? std::string_view::npos : line.find_first_not_of(' ', digits);

        if (marksAt == std::string_view::npos)
        {
            return std::nullopt;
        }

        const std::string_view rest = line.substr(marksAt);
        const size_t wordsAt = rest.find_first_not_of(NumberMarks);
        const std::string words = Trimmed(rest.substr(wordsAt == std::string_view::npos ? rest.size() : wordsAt));

        if (words.empty() || std::isdigit(static_cast<unsigned char>(words.front())) != 0)
        {
            return std::nullopt;
        }

        if (wordsAt != 0)
        {
            return words;
        }

        // No mark: the number due alone, a space before its words.
        size_t number = 0;
        std::from_chars(line.data(), line.data() + digits, number);

        if (marksAt == digits || number != due || std::isalpha(static_cast<unsigned char>(words.front())) == 0)
        {
            return std::nullopt;
        }

        return words;
    }

    /// <summary>
    /// Whether <paramref name="words"/> is a heading among a fan campaign's objectives ("Primary:", "Secondary:",
    /// "MISSION OBJECTIVES:", "PRIMARY"): a few words and a colon, or a heading's word alone.
    /// </summary>
    bool IsObjectivesHeading(std::string_view words)
    {
        const bool alone = std::ranges::any_of(
            ObjectivesHeadings,
            [words](std::string_view heading)
            {
                return words.size() == heading.size() &&
                       std::ranges::equal(words, heading, [](char a, char b)
                                          { return std::toupper(static_cast<unsigned char>(a)) == b; });
            });
        return alone ||
               (words.ends_with(HeadingMark) && static_cast<size_t>(std::ranges::count(words, ' ')) < MostHeadingWords);
    }

    /// <summary>
    /// Whether <paramref name="words"/> is a dispatch's sender line: its words, a colon, then a code with a slash
    /// ("FEDCOM:BEACHHEAD/01PRDN01", a fan campaign's "OP7COM:X-RAY/02PRDN09").
    /// </summary>
    bool IsSenderLine(std::string_view words)
    {
        const size_t colon = words.find(HeadingMark);
        return colon != std::string_view::npos && colon > 0 && words.find('/', colon) != std::string_view::npos;
    }

    /// <summary>Whether <paramref name="line"/> is a short heading: a few words with nothing closing them.</summary>
    bool IsShortHeading(std::string_view line)
    {
        return !line.empty() && static_cast<size_t>(std::ranges::count(line, ' ')) < MostShortHeadingWords &&
               ClosingMarks.find(line.back()) == std::string_view::npos;
    }

    /// <summary>Whether <paramref name="line"/> opens with a label: a capital, at most a few words, then a colon.</summary>
    bool HasLabel(std::string_view line)
    {
        const size_t colon = line.find(HeadingMark);

        return colon != std::string_view::npos && colon > 0 &&
               std::isupper(static_cast<unsigned char>(line.front())) != 0 &&
               std::isalpha(static_cast<unsigned char>(line[colon - 1])) != 0 &&
               static_cast<size_t>(std::ranges::count(line.substr(0, colon), ' ')) < MostShortHeadingWords;
    }

    /// <summary>Whether <paramref name="line"/> is a bullet: a star first ("*Mines reported."), or a dash and a space.</summary>
    bool IsItem(std::string_view line)
    {
        return line.starts_with(ItemMark) || line.starts_with(DashItemMark);
    }

    /// <summary>Whether <paramref name="words"/> is a rule between a briefing's sections: dashes only, five or more.</summary>
    bool IsRule(std::string_view words)
    {
        return words.size() >= LeastRule && words.find_first_not_of(RuleMark) == std::string_view::npos;
    }

    /// <summary>Whether <paramref name="words"/> ends the dispatch (1998's "<<<<END DISPATCH", the fan campaigns' others).</summary>
    bool IsEnd(std::string_view words)
    {
        if (words.starts_with(EndLine))
        {
            return true;
        }

        const size_t marks = std::min(words.find_first_not_of(EndMarks), words.size());

        if (marks < LeastEndMarks)
        {
            return false;
        }

        const std::string rest = Trimmed(words.substr(marks));
        return (rest.empty() && marks >= LeastBareEndMarks) || rest.starts_with(EndWord);
    }

    /// <summary>
    /// A fan campaign's heading among its orders, between stars ("**OPS7 CONFIDENTIAL ORDERS**", "****INCOMING****"): its
    /// words; none for another line.
    /// </summary>
    std::optional<std::string> BannerOf(std::string_view words)
    {
        if (!words.starts_with(WarningMark) || !words.ends_with(WarningMark))
        {
            return std::nullopt;
        }

        const size_t first = words.find_first_not_of("* ");
        const size_t last = words.find_last_not_of("* ");

        if (first == std::string_view::npos || last < first)
        {
            return std::nullopt;
        }

        return std::string(words.substr(first, last - first + 1));
    }

    /// <summary>
    /// A time limit a line names: its time as m:ss ("15:00", "6:00"), empty when the line names the limit alone, and
    /// whether it's an objective's.
    /// </summary>
    struct MCLimitLine
    {
        std::string Time;
        bool Objective = false;
    };

    /// <summary>"25" or "06:00" as minutes and seconds; none for anything else.</summary>
    std::optional<std::pair<int32_t, int32_t>> TimeOf(std::string_view word)
    {
        const size_t mark = word.find(TimeMark);
        const std::string_view minutesWords = word.substr(0, mark);
        const std::string_view secondsWords =
            mark == std::string_view::npos ? std::string_view() : word.substr(mark + 1);
        int32_t minutes = 0;
        int32_t seconds = 0;
        const auto [minutesEnd, minutesError] =
            std::from_chars(minutesWords.data(), minutesWords.data() + minutesWords.size(), minutes);

        if (minutesWords.empty() || minutesError != std::errc() ||
            minutesEnd != minutesWords.data() + minutesWords.size())
        {
            return std::nullopt;
        }

        if (mark != std::string_view::npos)
        {
            const auto [secondsEnd, secondsError] =
                std::from_chars(secondsWords.data(), secondsWords.data() + secondsWords.size(), seconds);

            if (secondsWords.size() != SecondsDigits || secondsError != std::errc() ||
                secondsEnd != secondsWords.data() + secondsWords.size())
            {
                return std::nullopt;
            }
        }

        return std::pair{minutes, seconds};
    }

    /// <summary>
    /// The time limit <paramref name="line"/> names, if it is a time limit's line and nothing more; with
    /// <paramref name="nameAlone"/>, also a line naming the limit without its time ("**Objective Time Limit**").
    /// </summary>
    std::optional<MCLimitLine> TimeLimitOf(std::string_view line, bool nameAlone = false)
    {
        MCLimitLine limit;
        std::optional<std::pair<int32_t, int32_t>> time;
        bool named = false;
        std::string before;
        std::string word;

        const auto digit = [&line](size_t at)
        { return at < line.size() && std::isdigit(static_cast<unsigned char>(line[at])) != 0; };

        // Its words, parted by anything but letters and digits (the time's mark between digits is the time's).
        for (size_t at = 0; at <= line.size(); ++at)
        {
            const char c = at < line.size() ? line[at] : ' ';

            if (std::isalnum(static_cast<unsigned char>(c)) != 0 ||
                (c == TimeMark && at > 0 && digit(at - 1) && digit(at + 1)))
            {
                word += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                continue;
            }

            if (word.empty())
            {
                continue;
            }

            if (word == LimitWord && before == TimeWord)
            {
                named = true;
            }
            else if (word == ObjectiveWord)
            {
                limit.Objective = true;
            }
            else if (const std::optional<std::pair<int32_t, int32_t>> given = TimeOf(word);
                     given.has_value() && !time.has_value())
            {
                time = given;
            }
            else if (word != TimeWord && std::ranges::find(LimitWords, word) == LimitWords.end())
            {
                return std::nullopt;
            }

            before = std::move(word);
            word.clear();
        }

        if (!named || (!time.has_value() && !nameAlone))
        {
            return std::nullopt;
        }

        if (time.has_value())
        {
            limit.Time = MCBriefingText::Clock(time->first * SecondsPerMinute + time->second);
        }

        return limit;
    }

    /// <summary>A mission's title (***LIBERATE WORK CAMPS***), not the classification over it (****CLASSIFIED****).</summary>
    bool Starred(std::string_view line)
    {
        return line.size() > Stars.size() * 2 && line.starts_with(Stars) && line.ends_with(Stars) &&
               line[Stars.size()] != Stars.front();
    }

    /// <summary>
    /// A title between two stars ("**DEFEND FARMS FROM ATTACK**", 1998's brf0105.txt and the fan campaigns' copies of
    /// it): not the dispatch's head ("****CLASSIFIED****") nor its warnings' (<see cref="WarningLead"/>).
    /// </summary>
    bool TwoStarred(std::string_view line)
    {
        return line.size() > WarningMark.size() * 2 && line.starts_with(WarningMark) && line.ends_with(WarningMark) &&
               line[WarningMark.size()] != WarningMark.front() && !line.starts_with(WarningLead);
    }

    /// <summary>
    /// The words of an objective that tell it apart: its runs of letters (an apostrophe or hyphen between two kept) in
    /// upper case, the <see cref="CommonWords"/> left out.
    /// </summary>
    std::vector<std::string> TellingWords(std::string_view text)
    {
        const auto letter = [&text](size_t at)
        { return at < text.size() && std::isalpha(static_cast<unsigned char>(text[at])) != 0; };
        std::vector<std::string> words;
        std::string word;

        for (size_t at = 0; at <= text.size(); ++at)
        {
            if (letter(at) ||
                (!word.empty() && at < text.size() && (text[at] == '\'' || text[at] == '-') && letter(at + 1)))
            {
                word += static_cast<char>(std::toupper(static_cast<unsigned char>(text[at])));
                continue;
            }

            if (!word.empty() && std::ranges::find(CommonWords, word) == CommonWords.end())
            {
                words.push_back(word);
            }

            word.clear();
        }

        return words;
    }

    /// <summary>
    /// Whether a briefing's objectives are its battle's one for one: as many, each sharing a word with the battle's in
    /// its place (one without telling words lines up with any). 1998's all do; 45 fan missions' lists didn't.
    /// </summary>
    bool LinesUp(const std::vector<MCBriefingText::MCObjective>& briefed,
                 const std::vector<MCBriefingText::MCObjective>& battle)
    {
        if (briefed.size() != battle.size())
        {
            return false;
        }

        for (size_t at = 0; at < briefed.size(); ++at)
        {
            const std::vector<std::string> ours = TellingWords(briefed[at].Text);
            const std::vector<std::string> theirs = TellingWords(battle[at].Text);

            if (!ours.empty() && !theirs.empty() &&
                std::ranges::none_of(ours, [&theirs](const std::string& word)
                                     { return std::ranges::find(theirs, word) != theirs.end(); }))
            {
                return false;
            }
        }

        return true;
    }

    /// <summary><paramref name="words"/> without a <see cref="SecondaryNote"/> at their end, in any case.</summary>
    std::string WithoutSecondaryNote(std::string_view words)
    {
        const std::string_view trimmed = words.substr(0, words.find_last_not_of(' ') + 1);

        if (trimmed.size() < SecondaryNote.size() ||
            !std::ranges::equal(trimmed.substr(trimmed.size() - SecondaryNote.size()), SecondaryNote,
                                [](char a, char b) { return std::toupper(static_cast<unsigned char>(a)) == b; }))
        {
            return std::string(words);
        }

        return Trimmed(trimmed.substr(0, trimmed.size() - SecondaryNote.size()));
    }

    /// <summary>"<paramref name="count"/> <paramref name="one"/>", its plural with an s.</summary>
    std::string Counted(int32_t count, std::string_view one, bool plural)
    {
        return std::format("{} {}{}", count, one, plural && count != 1 ? "s" : "");
    }
}

auto MCBriefingText::Lines(std::string_view text) -> std::vector<MCLine>
{
    std::vector<MCLine> lines(1);

    for (size_t at = 0; at < text.size(); ++at)
    {
        const char c = text[at];

        if (c != CodeMark)
        {
            if (static_cast<unsigned char>(c) >= FirstPrinted)
            {
                lines.back().Text += c;
            }

            continue;
        }

        if (at + 1 >= text.size())
        {
            break;
        }

        const char code = static_cast<char>(std::tolower(static_cast<unsigned char>(text[++at])));

        if (code == LineEnd)
        {
            lines.emplace_back();
        }
        else if (code == FontCode)
        {
            // A colour's digit follows its code; a size (l, m, s) is the code's own letter.
            if (at + 1 < text.size() && std::tolower(static_cast<unsigned char>(text[++at])) == ColorCode &&
                at + 1 < text.size())
            {
                ++at;
            }
        }
        else if (code == TabCode)
        {
            while (at + 1 < text.size() && std::isdigit(static_cast<unsigned char>(text[at + 1])) != 0)
            {
                ++at;
            }

            // A tab at a line's start carries the line before on; inside one it parts words.
            if (Trimmed(lines.back().Text).empty())
            {
                lines.back().Tabbed = true;
            }
            else
            {
                lines.back().Text += ' ';
            }
        }
        else if (code == CodeMark)
        {
            lines.back().Text += CodeMark;
        }
        else if (code == ColorCode)
        {
            // A centred line's %c is left out, the line marked centred. Past text on its line it starts the next, as
            // MCSmuti's does (a fan campaign's rule, "%c----------", runs into the heading after it without a %n).
            if (!lines.back().Text.empty())
            {
                lines.emplace_back();
            }

            lines.back().Centred = true;
        }
        else
        {
            // Any other code is text, as MCSmuti writes it.
            lines.back().Text += CodeMark;
            lines.back().Text += text[at];
        }
    }

    for (MCLine& line : lines)
    {
        line.Text = Spaced(line.Text);
    }

    return lines;
}

auto MCBriefingText::Read(std::string_view text) -> MCRead
{
    enum class MCPart : uint8_t
    {
        Head,
        Objectives,
        FireSupport,
        Orders,
        Warnings,
    };

    MCRead read;
    MCPart part = MCPart::Head;
    bool titled = false;
    // The text outside the stock sections, by paragraph: a briefing without them (a fan campaign's or map's plain
    // lines, no ***TITLE***) shows it as its orders.
    std::vector<std::string> unsorted;
    // A paragraph or an item being read (a line carried on joins it).
    bool open = false;
    // Whether the objectives read are lines unnumbered (Port-only, Redux HD's fan campaigns).
    bool lone = false;

    // The last line added: Port-only (Redux HD's fan campaigns, 4 Dec), a short heading's, a label's or a bullet's
    // line starts a paragraph of its own, as 1998's pane showed it on its own line (Prometheus's lessons ran on, "Waypoints Waypoints
    // give a commander...", "ELEMENTALS Weight: 1 ton Type: Power Armor").
    std::string last;

    // (A line carried on with a tab, 1998's way of wrapping, always joins its paragraph.)
    const auto add = [&open, &last](std::vector<std::string>& to, std::string_view line, bool tabbed)
    {
        if (open && !to.empty() && (tabbed || (!IsShortHeading(last) && !HasLabel(line) && !IsItem(line))))
        {
            to.back() += ' ';
            to.back() += line;
        }
        else
        {
            to.emplace_back(line);
        }

        last = line;
        open = true;
    };

    // Port-only (Redux HD's fan campaigns, 4 Dec): a time limit's name on a line of its own, its time on the next (DH
    // 4.2's Strange Bedfellows, "**Objective Time Limit**" over "4 Minutes"; the remade BRIEFING read both as the
    // objective's words). Held for the next line only.
    std::string heldLimit;
    // Whether the last line among the objectives was a bullet under them (1998's brf0102.txt, "*Capture enemy HQ
    // vehicle to reveal location of "prison""): a note, read as an order, its lines carried on with a tab its own.
    bool noted = false;

    // A time limit read: the objective's above it, or the mission's.
    const auto setLimit = [&read](const MCLimitLine& limit)
    { (limit.Objective && !read.Objectives.empty() ? read.Objectives.back().TimeLimit : read.TimeLimit) = limit.Time; };

    const std::vector<MCLine> lines = Lines(text);
    // Port-only (Redux HD, 4 Dec): a briefing with no title between three stars has its first between two (1998's
    // brf0105.txt, "**DEFEND FARMS FROM ATTACK**", and DH 4.2's copy): the remade BRIEFING showed its objectives and
    // head as its orders.
    const bool twoStarTitle = std::ranges::none_of(lines, [](const MCLine& line) { return Starred(line.Text); });

    for (const MCLine& line : lines)
    {
        const std::string_view words = line.Text;
        // The number the next objective has: one with no mark after it reads as one only then (a line carried on,
        // tabbed, never).
        const size_t due = line.Tabbed ? NoObjectiveDue : read.Objectives.size() + 1;

        if (IsEnd(words))
        {
            break;
        }

        if (const std::string held = std::exchange(heldLimit, {}); !held.empty())
        {
            if (const std::optional<MCLimitLine> limit = TimeLimitOf(std::format("{} {}", held, words));
                limit.has_value())
            {
                setLimit(*limit);
                open = false;
                continue;
            }
        }

        if (words.empty())
        {
            open = false;
            noted = false;

            if (part == MCPart::Objectives)
            {
                part = MCPart::Head;
            }

            continue;
        }

        if (IsRule(words))
        {
            open = false;
            // The orders follow the rule after the objectives (and the fire support).
            part = titled ? MCPart::Orders : MCPart::Head;
            continue;
        }

        // A time limit: the mission's, or the objective's above it (not words of the objective: it reads apart).
        if (const std::optional<MCLimitLine> limit = TimeLimitOf(words, true); limit.has_value())
        {
            if (limit->Time.empty())
            {
                heldLimit = words;
            }
            else
            {
                setLimit(*limit);
            }

            open = false;
            continue;
        }

        const bool afterOrders = part == MCPart::Orders || part == MCPart::Warnings;
        // Port-only (Redux HD's fan campaigns, 4 Dec): a starred banner over the dispatch's head ("***OPS7
        // OPERATIONS***") has nothing under it: the next starred line, past the head's rule, is the title.
        const bool readAny = !read.Objectives.empty() || read.FireSupport.has_value() || !read.Orders.empty();

        if ((Starred(words) || (twoStarTitle && !titled && TwoStarred(words))) && !(afterOrders && titled && readAny))
        {
            titled = true;
            part = MCPart::Objectives;
            open = false;
            continue;
        }

        if (words.starts_with(WarningLead))
        {
            std::string head(words);
            std::erase(head, WarningMark.front());
            read.WarningsHead = Trimmed(head);
            part = MCPart::Warnings;
            open = false;
            continue;
        }

        // Port-only (Redux HD's fan campaigns, 4 Dec): a heading between stars after the orders begins another section
        // of them ("**OPS7 CONFIDENTIAL ORDERS**", "***INCOMING TRANSMISSION***"), its words their first paragraph, or
        // the objectives' ("***MISSION OBJECTIVES***"); 1998's briefings have none, and these read as warnings.
        if (const std::optional<std::string> banner = afterOrders ? BannerOf(words) : std::nullopt; banner.has_value())
        {
            open = false;

            if (banner->find(ObjectiveWord) != std::string::npos)
            {
                part = MCPart::Objectives;
                continue;
            }

            // The heading its own paragraph, the lines under it the next.

            part = MCPart::Orders;
            add(read.Orders, *banner, false);
            open = false;
            continue;
        }

        if (words.starts_with(FireSupportLine))
        {
            read.FireSupport = MCFireSupport{};
            part = MCPart::FireSupport;
            open = false;
            continue;
        }

        switch (part)
        {
            case MCPart::Head:
            {
                // Port-only (Redux HD's fan campaigns, 4 Dec): under the title, the objectives may come after a blank
                // line or a heading of their own ("MISSION OBJECTIVES:"), or a blank line apart.
                if (std::optional<std::string> objective = titled ? ObjectiveOf(words, due) : std::nullopt;
                    objective.has_value())
                {
                    read.Objectives.push_back(MCObjective{.Text = std::move(*objective)});
                    part = MCPart::Objectives;
                    open = false;
                    break;
                }

                // Their heading opens them, an objective under it perhaps unnumbered (Prometheus's "(Primary) Defend
                // the base").
                if (titled && read.Objectives.empty() && !line.Tabbed && IsObjectivesHeading(words))
                {
                    part = MCPart::Objectives;
                    open = false;
                    break;
                }

                add(unsorted, words, line.Tabbed);
                break;
            }
            case MCPart::Objectives:
            {
                if (!line.Tabbed && IsObjectivesHeading(words))
                {
                    break;
                }

                if (!read.Objectives.empty() && !lone &&
                    ((words.starts_with(ItemMark) && !words.starts_with(WarningMark)) || (noted && line.Tabbed)))
                {
                    add(read.Orders, words, line.Tabbed);
                    noted = true;
                    break;
                }

                noted = false;

                if (std::optional<std::string> objective = ObjectiveOf(words, lone ? 1 : due); objective.has_value())
                {
                    // An unnumbered line before numbered objectives was their introduction.
                    if (lone)
                    {
                        read.Objectives.clear();
                        lone = false;
                    }

                    read.Objectives.push_back(MCObjective{.Text = std::move(*objective)});
                }
                else if ((read.Objectives.empty() || lone) && !line.Tabbed && !IsSenderLine(words) &&
                         !words.starts_with(ItemMark))
                {
                    // Port-only (Redux HD's fan campaigns, 4 Dec): objectives right under the title unnumbered, one a
                    // line ("Capture enemy supply base", "Primary--Destroy the enemy Binary."); not the dispatch's
                    // head under a starred banner, nor a title's line starred amiss (1998's brf0401.txt, "****DESTROY
                    // ORBITAL GUNS***").
                    read.Objectives.push_back(MCObjective{.Text = std::string(words)});
                    lone = true;
                }
                else if (!read.Objectives.empty())
                {
                    read.Objectives.back().Text += ' ';
                    read.Objectives.back().Text += words;
                }

                break;
            }
            case MCPart::FireSupport:
            {
                MCFireSupport& support = *read.FireSupport;

                if (words.starts_with(ArtilleryLine))
                {
                    support.SmallArtillery = NumberIn(words, ArtilleryLine, SmallWord);
                    support.LargeArtillery = NumberIn(words, ArtilleryLine, LargeWord);
                }
                else if (words.starts_with(SensorProbeLine))
                {
                    support.SensorProbes = NumberIn(words, SensorProbeLine);
                }
                else if (words.starts_with(CameraDroneLine))
                {
                    support.CameraDrones = NumberIn(words, CameraDroneLine);
                }

                break;
            }
            case MCPart::Orders:
            {
                // Port-only (Redux HD's fan campaigns, 4 Dec): a rule between the title and its objectives ("1.
                // Primary: Defend Star Captain Osis"): numbered with a mark, they are the objectives, not the orders.
                if (std::optional<std::string> objective = readAny ? std::nullopt : ObjectiveOf(words, NoObjectiveDue);
                    objective.has_value())
                {
                    read.Objectives.push_back(MCObjective{.Text = std::move(*objective)});
                    part = MCPart::Objectives;
                    open = false;
                    break;
                }

                add(read.Orders, words, line.Tabbed);
                break;
            }
            case MCPart::Warnings:
            {
                // A star starts a warning; a line without one carries the last on. (Port-only, Redux HD's fan
                // campaigns, 4 Dec: a star doubled, "** Automated turrets", is one; a star alone, an empty bullet left
                // in a template, no warning.)
                if (words.starts_with(ItemMark))
                {
                    open = false;

                    const size_t itemAt = std::min(words.find_first_not_of(ItemMark.front()), words.size());
                    const std::string item = Trimmed(words.substr(itemAt));

                    if (!item.empty())
                    {
                        add(read.Warnings, item, false);
                    }
                }
                else
                {
                    add(read.Warnings, words, line.Tabbed);
                }

                break;
            }
        }
    }

    // Port-only (Redux HD): a briefing without the stock sections, its text left out of every part, shows it as its
    // orders, as 1998's pane drew the file whole (WIP 14 showed nothing).
    if (!titled)
    {
        read.Orders = std::move(unsorted);
    }

    return read;
}

void MCBriefingText::UseBattle(MCRead& read, const MCBattle& battle)
{
    if (LinesUp(read.Objectives, battle.Objectives))
    {
        // The briefing's own words (1998's are fuller than its battles': "Escort Allied Captain to Extraction Point"
        // for "Escort Allied Cpt. to Extraction Point"), the rest the battle's; a secondary one's note left to its tag.
        for (size_t at = 0; at < read.Objectives.size(); ++at)
        {
            MCObjective& objective = read.Objectives[at];
            objective.TimeLimit = battle.Objectives[at].TimeLimit;
            objective.Secondary = battle.Objectives[at].Secondary;

            if (objective.Secondary)
            {
                objective.Text = WithoutSecondaryNote(objective.Text);
            }
        }
    }
    else
    {
        read.Objectives = battle.Objectives;
    }

    read.TimeLimit = battle.TimeLimit;

    if (read.FireSupport.has_value() || battle.FireSupport != MCFireSupport{})
    {
        read.FireSupport = battle.FireSupport;
    }
}

auto MCBriefingText::Clock(int32_t seconds) -> std::string
{
    return std::format("{}:{:02}", seconds / SecondsPerMinute, seconds % SecondsPerMinute);
}

auto MCBriefingText::Plain(std::string_view text) -> std::string
{
    std::string plain;

    for (const MCLine& line : Lines(text))
    {
        if (!line.Text.empty())
        {
            plain += plain.empty() ? line.Text : " " + line.Text;
        }
    }

    return plain;
}

auto MCBriefingText::FireSupportLines(const MCFireSupport& support) -> std::vector<std::string>
{
    std::vector<std::string> given;

    if (support.SmallArtillery > 0)
    {
        given.push_back(Counted(support.SmallArtillery, "small artillery", false));
    }

    if (support.LargeArtillery > 0)
    {
        given.push_back(Counted(support.LargeArtillery, "large artillery", false));
    }

    if (support.SensorProbes > 0)
    {
        given.push_back(Counted(support.SensorProbes, "sensor probe", true));
    }

    if (support.CameraDrones > 0)
    {
        given.push_back(Counted(support.CameraDrones, "camera drone", true));
    }

    if (given.empty())
    {
        given.emplace_back(NoFireSupport);
    }

    return given;
}
