#include "stdafx.h"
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
