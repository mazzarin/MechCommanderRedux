// Plain C++, built without the precompiled header (MCCore.vcxproj, src/mac's MC_CORE_NO_PCH): the map editor builds it
// too (MCEditor.vcxproj), to write a match map's room packet.

#include "network/MCMapPacket.h"
#include "network/MCMatchFeatures.h"

#include <algorithm>
#include <cctype>
#include <format>

namespace
{
    /// <summary>The end of a line as 1998's room packets have it.</summary>
    constexpr std::string_view LineEnd = "\r\n";
    /// <summary>A text key's line: its key, its value and the line's end.</summary>
    constexpr std::string_view TextKeyLine = "st {} = \"{}\"{}";

    /// <summary>Whether <paramref name="a"/> and <paramref name="b"/> are the same word, whatever their capitals.</summary>
    bool SameWord(std::string_view a, std::string_view b)
    {
        return std::ranges::equal(a, b,
                                  [](unsigned char x, unsigned char y) { return std::tolower(x) == std::tolower(y); });
    }
}

std::optional<MCMapOptionKey> MCMapOptionKeyNamed(std::string_view key)
{
    const auto found =
        std::ranges::find_if(MCMapOptionKeys, [key](const MCMapOptionKey& known) { return SameWord(known.Key, key); });
    return found != MCMapOptionKeys.end() ? std::optional(*found) : std::nullopt;
}

std::string MCMultiplayerKeysText(const MCMapPacketKeys& keys)
{
    std::string text;

    if (!keys.Needs.empty())
    {
        text += std::format(TextKeyLine, MCMatchNeedsKey, keys.Needs, LineEnd);
    }

    if (keys.MissionTime.has_value() && *keys.MissionTime > 0)
    {
        text += std::format("ul {} = {}{}", MCMissionTimeKey, *keys.MissionTime, LineEnd);
    }

    return text;
}

std::string MCMapOptionsText(const MCMapPacketKeys& keys)
{
    std::string lines;
    std::vector<std::string_view> written;

    for (const MCMapOptionValue& option : keys.Options)
    {
        // Each in the table's own spelling.
        const std::optional<MCMapOptionKey> key = MCMapOptionKeyNamed(option.Key);

        if (!key.has_value() || std::ranges::contains(written, key->Key))
        {
            continue;
        }

        const auto value = std::ranges::find_if(key->Values, [&option](std::string_view known)
                                                { return SameWord(known, option.Value); });

        if (value == key->Values.end())
        {
            continue;
        }

        written.push_back(key->Key);
        lines += std::format(TextKeyLine, key->Key, *value, LineEnd);
    }

    return lines.empty() ? std::string() : std::format("[{}]{}{}", MCMapOptionsBlock, LineEnd, lines);
}

namespace
{
    /// <summary>The line that ends a FIT text (a room packet's).</summary>
    constexpr std::string_view FitEnd = "FITend";
    /// <summary>The room packet's block that holds the keys MCMultiplayerKeysText writes.</summary>
    constexpr std::string_view MultiplayerBlock = "Multiplayer";

    /// <summary><paramref name="line"/> without its line's end and the blanks round it.</summary>
    std::string_view Trimmed(std::string_view line)
    {
        constexpr std::string_view Blanks = " \t\r\n";
        const size_t first = line.find_first_not_of(Blanks);
        return first == std::string_view::npos ? std::string_view()
                                               : line.substr(first, line.find_last_not_of(Blanks) - first + 1);
    }

    /// <summary>The block a heading line names ("[Multiplayer]": "Multiplayer"); none for another line.</summary>
    std::optional<std::string_view> HeadingOf(std::string_view line)
    {
        const std::string_view text = Trimmed(line);
        return text.size() >= 2 && text.front() == '[' && text.back() == ']'
                   ? std::optional(text.substr(1, text.size() - 2))
                   : std::nullopt;
    }

    /// <summary>The key a FIT line sets ("ul MissionTime = 0": "MissionTime"); empty for another line.</summary>
    std::string_view KeyOf(std::string_view line)
    {
        constexpr std::string_view Blanks = " \t";
        const std::string_view text = Trimmed(line);
        const size_t type = text.find_first_of(Blanks);
        const size_t equals = text.find('=');

        if (type == std::string_view::npos || equals == std::string_view::npos || equals < type)
        {
            return {};
        }

        return Trimmed(text.substr(type, equals - type));
    }
}

std::string MCRoomPacketWithKeys(std::string_view packet, const MCMapPacketKeys& keys)
{
    std::vector<std::string_view> lines;

    for (size_t at = 0; at < packet.size();)
    {
        const size_t end = packet.find('\n', at);
        const size_t next = end == std::string_view::npos ? packet.size() : end + 1;
        lines.push_back(packet.substr(at, next - at));
        at = next;
    }

    const std::string multiplayer = MCMultiplayerKeysText(keys);
    const std::string options = MCMapOptionsText(keys);
    std::string text;
    std::string_view block;
    // Where the [Multiplayer] block's last key line ended in text: its keys go there.
    std::optional<size_t> multiplayerEnd;
    bool optionsWritten = false;

    for (const std::string_view line : lines)
    {
        if (const std::optional<std::string_view> heading = HeadingOf(line); heading.has_value())
        {
            block = *heading;
        }

        const bool inMultiplayer = SameWord(block, MultiplayerBlock);

        // A [MatchOptions] block it had, its heading and lines, up to the next block or FITend.
        if (SameWord(block, MCMapOptionsBlock) && Trimmed(line) != FitEnd)
        {
            continue;
        }

        if (inMultiplayer && (SameWord(KeyOf(line), MCMatchNeedsKey) || SameWord(KeyOf(line), MCMissionTimeKey)))
        {
            continue;
        }

        if (Trimmed(line) == FitEnd && !optionsWritten)
        {
            text += options.empty() ? std::string() : std::format("{}{}", options, LineEnd);
            optionsWritten = true;
        }

        text += line;

        if (inMultiplayer && !Trimmed(line).empty())
        {
            multiplayerEnd = text.size();
        }
    }

    if (!optionsWritten && !options.empty())
    {
        text += options;
    }

    if (multiplayerEnd.has_value() && !multiplayer.empty())
    {
        // After the block's last line; a last line without its end gets one first.
        const bool ended = *multiplayerEnd > 0 && text[*multiplayerEnd - 1] == '\n';
        text.insert(*multiplayerEnd, ended ? multiplayer : std::format("{}{}", LineEnd, multiplayer));
    }
    else if (!multiplayer.empty())
    {
        const std::string heading = std::format("[{}]{}{}{}", MultiplayerBlock, LineEnd, multiplayer, LineEnd);
        const size_t fitEnd = text.rfind(FitEnd);
        text.insert(fitEnd == std::string::npos ? text.size() : fitEnd, heading);
    }

    return text;
}

std::vector<MCMapOptionValue> MCMapOptionsOfPacket(std::string_view packet)
{
    std::vector<MCMapOptionValue> options;
    std::string_view block;

    for (size_t at = 0; at < packet.size();)
    {
        const size_t end = std::min(packet.find('\n', at), packet.size());
        const std::string_view line = packet.substr(at, end - at);
        at = end + 1;

        if (const std::optional<std::string_view> heading = HeadingOf(line); heading.has_value())
        {
            block = *heading;
            continue;
        }

        if (!SameWord(block, MCMapOptionsBlock))
        {
            continue;
        }

        // st Sensors = "off": the row in the table's spelling, the value one of its own.
        const std::optional<MCMapOptionKey> key = MCMapOptionKeyNamed(KeyOf(line));
        const size_t equals = line.find('=');

        if (!key.has_value() || equals == std::string_view::npos ||
            std::ranges::contains(options, key->Key, &MCMapOptionValue::Key))
        {
            continue;
        }

        std::string_view value = Trimmed(line.substr(equals + 1));

        if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
        {
            value = value.substr(1, value.size() - 2);
        }

        const auto known =
            std::ranges::find_if(key->Values, [value](std::string_view word) { return SameWord(word, value); });

        if (known != key->Values.end())
        {
            options.push_back({std::string(key->Key), std::string(*known)});
        }
    }

    return options;
}
