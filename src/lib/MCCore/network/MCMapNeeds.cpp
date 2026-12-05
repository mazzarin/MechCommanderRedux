// Plain C++, built without the precompiled header (MCCore.vcxproj, src/mac's MC_CORE_NO_PCH): the map editor builds it
// too (MCEditor.vcxproj).

#include "network/MCMapNeeds.h"

#include <algorithm>
#include <format>

namespace
{
    /// <summary>The status bar's line for a map that needs nothing of any game.</summary>
    constexpr std::string_view AnyGame = "ANY GAME";
    /// <summary>What the status bar's needs line starts with, before the rows a game lacking them is told.</summary>
    constexpr std::string_view NeedsHead = "REDUX HD: ";
    /// <summary>Between the needs line's rows.</summary>
    constexpr std::string_view RowsBetween = ", ";

    /// <summary>A count's status bar word: <paramref name="label"/> and <paramref name="count"/>, with the limit past it.</summary>
    std::string CountWord(std::string_view label, int32_t count, int32_t most)
    {
        return count > most ? std::format("{} {} ({} AT MOST)", label, count, most)
                            : std::format("{} {}", label, count);
    }
}

uint32_t MCMapNeedsOf(const MCMapContents& map)
{
    uint32_t needs = 0;
    const bool thirdSideHolds = map.ThirdSideBuildings > 0 || map.ThirdSideUnits > 0;

    if (map.Turrets > MCMapLimit::Turrets1998)
    {
        needs |= MCMatchFeature::ManyTurrets;
    }

    if (map.ThirdSideBuildings > 0)
    {
        needs |= MCMatchFeature::RogueTurrets;
    }

    if (map.Units > 0)
    {
        needs |= MCMatchFeature::ComputerUnits | MCMatchFeature::ManyUnits;
    }

    if (map.ThirdSideUnits > 0)
    {
        needs |= MCMatchFeature::Renegades;
    }

    if (thirdSideHolds && map.ThirdSideAlly.has_value())
    {
        needs |= MCMatchFeature::AlliedSide;
    }

    if (map.Units > MCMapLimit::ComputerUnitsWithin64)
    {
        needs |= MCMatchFeature::MoreUnits;
    }

    return needs | MCEnvironmentNeeds(map.ClearWeather, map.Night);
}

std::vector<std::string> MCMapPastLimits(const MCMapContents& map)
{
    std::vector<std::string> past;

    if (map.Units > MCMapLimit::ComputerUnits)
    {
        past.push_back(
            std::format("This map has {} computer units; a match holds {}.", map.Units, MCMapLimit::ComputerUnits));
    }

    if (map.Turrets > MCMapLimit::Turrets)
    {
        past.push_back(std::format("This map has {} turrets; a match holds {}.", map.Turrets, MCMapLimit::Turrets));
    }

    for (size_t team = 0; team < map.DropZones.size(); team++)
    {
        if (map.DropZones[team] > MCMapLimit::TeamDropZones)
        {
            past.push_back(std::format("Team {} has {} drop zones; a team has {}.", team + 1, map.DropZones[team],
                                       MCMapLimit::TeamDropZones));
        }
    }

    return past;
}

MCMapStatus MCMapStatusOf(const MCMapContents& map)
{
    MCMapStatus status;
    status.Units = CountWord("UNITS", map.Units, MCMapLimit::ComputerUnits);
    status.Turrets = CountWord("TURRETS", map.Turrets, MCMapLimit::Turrets);
    const std::vector<std::string> rows = MCFeatureRows(MCMapNeedsOf(map));

    if (rows.empty())
    {
        status.Needs = AnyGame;
        return status;
    }

    status.Needs = NeedsHead;

    for (size_t i = 0; i < rows.size(); i++)
    {
        status.Needs += std::format("{}{}", i == 0 ? "" : RowsBetween, rows[i]);
    }

    return status;
}

std::string MCThirdSideNameOf(std::string_view typed)
{
    constexpr std::string_view Blanks = " \t";
    constexpr unsigned char FirstPrintable = 0x20;
    constexpr unsigned char Delete = 0x7f;
    std::string name;

    for (const char letter : typed)
    {
        const auto byte = static_cast<unsigned char>(letter);

        if (byte >= FirstPrintable && byte != Delete && letter != '"')
        {
            name += letter;
        }
    }

    const size_t first = name.find_first_not_of(Blanks);

    if (first == std::string::npos)
    {
        return std::string(MCRenegadesName);
    }

    name = name.substr(first, name.find_last_not_of(Blanks) - first + 1);

    if (name.size() > MCThirdSideNameMost)
    {
        name.resize(MCThirdSideNameMost);
        name.erase(name.find_last_not_of(Blanks) + 1);
    }

    return name;
}

std::vector<std::string> MCThirdSideLines(const MCThirdSide& side)
{
    std::vector<std::string> lines;
    const std::string name = MCThirdSideNameOf(side.Name);

    if (name != MCRenegadesName)
    {
        lines.push_back(std::format("st {} = \"{}\"", MCThirdSideKey, name));
    }

    if (side.Ally.has_value() && *side.Ally >= 0 && static_cast<size_t>(*side.Ally) < MCThirdSideAllies.size())
    {
        lines.push_back(std::format("st {} = \"{}\"", MCThirdSideAllyKey, MCThirdSideAllies[*side.Ally]));
    }

    return lines;
}
