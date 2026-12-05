// Plain C++, built without the precompiled header (MCCore.vcxproj, src/mac's MC_CORE_NO_PCH): the map editor builds it
// too (MCEditor.vcxproj).

#include "network/MCMapUnits.h"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <numeric>

namespace
{
    /// <summary>No objective has a force group (1998's null objective).</summary>
    constexpr int32_t NoObjective = -1;
    /// <summary>No part id, for a unit in no group.</summary>
    constexpr int32_t NoPartId = -1;
    /// <summary>The players' commanders of a match (MCForces::MaxPlayerCommanders): its computer commanders come after.</summary>
    constexpr int32_t PlayersCommanders = 6;
    /// <summary>The third side's commander in a match (MCForces::RenegadesCommander), after the two sides' computer ones.</summary>
    constexpr int32_t ThirdSideCommander = PlayersCommanders + 2;
    /// <summary>The mission's teams (TeamID): Team 1, Team 2, the third side (MCForces' ids).</summary>
    constexpr int32_t Team1Id = 0;
    constexpr int32_t Team2Id = 1;
    constexpr int32_t ThirdSideId = 3;
    /// <summary>The mission's commanders: Team 1's on a match map, the enemy's, the allies' (and the third side's).</summary>
    constexpr int32_t Team1MissionCommander = 0;
    constexpr int32_t EnemyMissionCommander = 1;
    constexpr int32_t AlliedMissionCommander = 2;
    /// <summary>A unit's part's fixed keys: computer control, its gesture, its height (the terrain's) and its icon.</summary>
    constexpr int32_t ComputerControl = 2;
    constexpr int32_t StartGesture = 2;
    /// <summary>Seconds a minute, and the most minutes and seconds' digits the map maker types.</summary>
    constexpr int32_t SecondsAMinute = 60;
    constexpr size_t MinuteDigitsMost = 2;
    constexpr size_t SecondDigits = 2;

    /// <summary>The side a unit of <paramref name="side"/> is written and played on: a unit on none is Team 1's (1998's "Other").</summary>
    int32_t UnitSide(int32_t side)
    {
        return MCUnitSideOf(MCUnitAlignmentOf(side));
    }

    /// <summary>Where <paramref name="side"/> comes in MCUnitSidePasses.</summary>
    size_t PassOf(int32_t side)
    {
        const auto pass = std::ranges::find(MCUnitSidePasses, UnitSide(side));
        return static_cast<size_t>(std::distance(MCUnitSidePasses.begin(), pass));
    }

    /// <summary>The words a side goes by in a message: "Team 1", "Team 2", "The third side".</summary>
    std::string_view SideWords(int32_t side)
    {
        switch (UnitSide(side))
        {
            case MCMapSide::Team2:
                return "Team 2";
            case MCMapSide::Third:
                return "The third side";
            default:
                return "Team 1";
        }
    }

    /// <summary>Whether <paramref name="text"/> is 1 to <paramref name="most"/> digits.</summary>
    bool AllDigits(std::string_view text, size_t most)
    {
        return !text.empty() && text.size() <= most &&
               std::ranges::all_of(text, [](char c) { return std::isdigit(static_cast<unsigned char>(c)) != 0; });
    }

    /// <summary>The number <paramref name="digits"/> (all digits) makes.</summary>
    int32_t NumberOf(std::string_view digits)
    {
        return std::accumulate(digits.begin(), digits.end(), 0,
                               [](int32_t total, char c) { return total * 10 + (c - '0'); });
    }

    /// <summary>
    /// Where <paramref name="units"/> are in the mission (MCUnitSidePasses, force group, role, then as listed): their
    /// indexes in that order.
    /// </summary>
    std::vector<size_t> MissionOrder(const std::vector<MCUnitSlot>& units)
    {
        std::vector<size_t> order(units.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::ranges::stable_sort(order,
                                 [&](size_t left, size_t right)
                                 {
                                     const MCUnitSlot& a = units[left];
                                     const MCUnitSlot& b = units[right];
                                     return std::tuple(PassOf(a.Side), a.Group, a.Role) <
                                            std::tuple(PassOf(b.Side), b.Group, b.Role);
                                 });
        return order;
    }

    /// <summary>A unit's group as the mission numbers it, and its slot there.</summary>
    struct GroupSlot
    {
        int32_t Group = -1;
        int32_t Slot = 0;
    };

    /// <summary>
    /// Each of <paramref name="units"/>' group and slot: its slot its rank in its force group in the mission's order;
    /// its group, on a match map (<paramref name="match"/>), its force group's rank among its side's, else its force
    /// group. -1 for a unit in no group.
    /// </summary>
    std::vector<GroupSlot> GroupSlots(const std::vector<MCUnitSlot>& units, bool match)
    {
        std::vector<GroupSlot> slots(units.size());
        // Per side, its force groups' numbers in the mission and the units each holds so far.
        std::map<int32_t, std::map<int32_t, int32_t>> numbers;
        std::map<std::pair<int32_t, int32_t>, int32_t> filled;

        for (const size_t index : MissionOrder(units))
        {
            const MCUnitSlot& unit = units[index];

            if (unit.Group < 0)
            {
                continue;
            }

            const int32_t side = UnitSide(unit.Side);
            std::map<int32_t, int32_t>& sideGroups = numbers[side];
            const int32_t number =
                sideGroups.try_emplace(unit.Group, static_cast<int32_t>(sideGroups.size())).first->second;
            slots[index].Group = match ? number : unit.Group;
            slots[index].Slot = filled[{side, unit.Group}]++;
        }

        return slots;
    }

    /// <summary>The text of a .FIT number <paramref name="value"/>: its shortest form.</summary>
    std::string FitNumber(double value)
    {
        return std::format("{}", value);
    }
}

std::string_view MCUnitAlignmentOf(int32_t side)
{
    switch (side)
    {
        case MCMapSide::Team2:
            return MCUnitAlignment::Clan;
        case MCMapSide::Third:
            return MCUnitAlignment::Third;
        default:
            return MCUnitAlignment::Other;
    }
}

int32_t MCUnitSideOf(std::string_view alignment)
{
    const auto is = [&](std::string_view word)
    {
        return alignment.size() == word.size() &&
               std::ranges::equal(alignment, word,
                                  [](char a, char b)
                                  {
                                      return std::tolower(static_cast<unsigned char>(a)) ==
                                             std::tolower(static_cast<unsigned char>(b));
                                  });
    };

    if (is(MCUnitAlignment::Clan))
    {
        return MCMapSide::Team2;
    }

    return is(MCUnitAlignment::Third) ? MCMapSide::Third : MCMapSide::Team1;
}

std::vector<MCUnitPlace> MCGroupUnits(const std::vector<MCUnitToGroup>& units, int32_t groups)
{
    // Each side's groups: the objective each is for (none for the units no objective names) and its units' count.
    struct Group
    {
        int32_t Objective = NoObjective;
        int32_t Count = 0;
    };

    std::map<int32_t, std::vector<Group>> sides;
    std::vector<MCUnitPlace> places(units.size());

    for (size_t index = 0; index < units.size(); index++)
    {
        const MCUnitToGroup& unit = units[index];
        std::vector<Group>& sideGroups =
            sides.try_emplace(UnitSide(unit.Side), static_cast<size_t>(std::max(groups, 0))).first->second;
        bool grouped = false;

        for (const int32_t objective : unit.Objectives)
        {
            for (int32_t group = 0; group < groups; group++)
            {
                Group& slot = sideGroups[static_cast<size_t>(group)];

                if (slot.Count == 0)
                {
                    slot.Objective = objective;
                }
                else if (slot.Objective == NoObjective || slot.Objective != objective)
                {
                    continue;
                }

                places[index] = {group, slot.Count++};
                grouped = true;
                break;
            }
        }

        if (grouped)
        {
            continue;
        }

        for (int32_t group = 0; group < groups; group++)
        {
            Group& slot = sideGroups[static_cast<size_t>(group)];

            if (slot.Objective == NoObjective && slot.Count < MCUnitGroupSize)
            {
                places[index] = {group, slot.Count++};
                break;
            }
        }
    }

    return places;
}

int32_t MCMatchUnitTeam(int32_t side)
{
    switch (UnitSide(side))
    {
        case MCMapSide::Team2:
            return Team2Id;
        case MCMapSide::Third:
            return ThirdSideId;
        default:
            return Team1Id;
    }
}

int32_t MCMatchUnitCommander(int32_t side)
{
    const int32_t team = MCMatchUnitTeam(side);
    return team == ThirdSideId ? ThirdSideCommander : PlayersCommanders + team;
}

int32_t MCMissionUnitCommander(int32_t side, bool match)
{
    switch (UnitSide(side))
    {
        case MCMapSide::Team2:
            return EnemyMissionCommander;
        case MCMapSide::Third:
            return AlliedMissionCommander;
        default:
            return match ? Team1MissionCommander : AlliedMissionCommander;
    }
}

std::vector<int32_t> MCUnitPartIds(const std::vector<MCUnitSlot>& units, bool match)
{
    const std::vector<GroupSlot> slots = GroupSlots(units, match);
    std::vector<int32_t> ids(units.size(), NoPartId);

    for (size_t index = 0; index < units.size(); index++)
    {
        const GroupSlot& slot = slots[index];

        if (slot.Group < 0 || slot.Slot >= MCUnitGroupSize)
        {
            continue;
        }

        const int32_t side = units[index].Side;
        const int32_t commander = match ? MCMatchUnitCommander(side) : MCMissionUnitCommander(side, false);
        ids[index] = MCUnitPartId(commander, slot.Group, slot.Slot);
    }

    return ids;
}

std::string MCUnitNumberText(int32_t partId)
{
    return partId < 0 ? std::string("Unit -") : std::format("Unit 0x{:x}", partId);
}

int32_t MCUnitEntryOf(bool exists, int32_t entryTime)
{
    if (exists)
    {
        return MCUnitEntry::InPlay;
    }

    return entryTime > 0 ? entryTime : MCUnitEntry::OutOfPlay;
}

std::optional<int32_t> MCUnitEntryTimeOf(std::string_view typed)
{
    constexpr std::string_view Blanks = " \t";
    const size_t first = typed.find_first_not_of(Blanks);

    if (first == std::string_view::npos)
    {
        return std::nullopt;
    }

    typed = typed.substr(first, typed.find_last_not_of(Blanks) - first + 1);
    const size_t colon = typed.find(':');
    const std::string_view minutes = typed.substr(0, colon);
    const std::string_view seconds = colon == std::string_view::npos ? std::string_view("00") : typed.substr(colon + 1);

    if (!AllDigits(minutes, MinuteDigitsMost) || seconds.size() != SecondDigits || !AllDigits(seconds, SecondDigits))
    {
        return std::nullopt;
    }

    const int32_t secondsPart = NumberOf(seconds);
    const int32_t total = NumberOf(minutes) * SecondsAMinute + secondsPart;

    if (secondsPart >= SecondsAMinute || total <= 0 || total > MCUnitEntry::Latest)
    {
        return std::nullopt;
    }

    return total;
}

std::string MCUnitEntryTimeText(int32_t seconds)
{
    return std::format("{}:{:02}", seconds / SecondsAMinute, seconds % SecondsAMinute);
}

MCMissionUnitsText MCMatchUnitsText(const std::vector<MCMissionUnit>& units, std::string_view brainParameterFile)
{
    MCMissionUnitsText written;
    std::vector<MCUnitSlot> places;
    places.reserve(units.size());

    for (const MCMissionUnit& unit : units)
    {
        places.push_back(unit.Slot);

        if (unit.Slot.Group < 0 || unit.Slot.Group >= MCUnitGroupsMatch)
        {
            written.Error =
                std::format("{} has more than {} groups of units.", SideWords(unit.Slot.Side), MCUnitGroupsMatch);
            return written;
        }
    }

    const std::vector<GroupSlot> slots = GroupSlots(places, true);

    for (size_t index = 0; index < units.size(); index++)
    {
        if (slots[index].Slot >= MCUnitGroupSize)
        {
            written.Error = std::format("{} has more than {} units in one group.", SideWords(units[index].Slot.Side),
                                        MCUnitGroupSize);
            return written;
        }
    }

    written.PartIds = MCUnitPartIds(places, true);
    std::string& text = written.Text;
    text += std::format("[Warriors]\nul NumWarriors = {}\n", units.size());

    if (!brainParameterFile.empty())
    {
        text += std::format("st BrainParameterFile = \"{}\"\n", brainParameterFile);
    }

    text += "\n";

    for (size_t index = 0; index < units.size(); index++)
    {
        text += std::format("[Warrior{}]\nst Profile = \"{}\"\nst Brain = \"{}\"\n\n", index + 1, units[index].Profile,
                            units[index].Brain);
    }

    text += std::format("[Parts]\nul NumParts = {}\nb AlliedTeam = FALSE\n\n", units.size());

    for (size_t index = 0; index < units.size(); index++)
    {
        const MCMissionUnit& unit = units[index];
        const int32_t side = unit.Slot.Side;
        text += std::format("[Part{}]\n", index + 1);
        text += std::format("ul ObjectNumber = {}\n", unit.ObjectNumber);
        text += std::format("ul ControlType = {}\n", ComputerControl);
        text += "b PlayerPart = FALSE\n";
        text += std::format("ul ControlDataType = {}\n", unit.ControlDataType);
        text += "c MyIcon = 0\n";
        text += std::format("c TeamID = {}\n", MCMatchUnitTeam(side));
        text += std::format("c CommanderID = {}\n", MCMissionUnitCommander(side, true));
        text += std::format("st ObjectProfile = \"{}\"\n", unit.ObjectProfile);
        text += std::format("ul Pilot = {}\n", index + 1);
        text += std::format("f PositionX = {}\nf PositionY = {}\nf PositionZ = -1.0\n", FitNumber(unit.X),
                            FitNumber(unit.Y));
        text += std::format("f Rotation = {}\n", FitNumber(unit.Rotation));
        text += std::format("ul Gesture = {}\n", StartGesture);
        text += "f Velocity = 0.0\n";
        text += "l Active = 1\n";
        text += std::format("l Exists = {}\n\n", MCUnitExistsAtStart(unit.Entry) ? 1 : 0);
    }

    // Each side's groups, in the passes' order, their mates the parts' numbers in their slots.
    for (const int32_t side : MCUnitSidePasses)
    {
        std::map<int32_t, std::array<size_t, MCUnitGroupSize>> groups;

        for (size_t index = 0; index < units.size(); index++)
        {
            if (UnitSide(units[index].Slot.Side) == side)
            {
                groups[slots[index].Group][static_cast<size_t>(slots[index].Slot)] = index + 1;
            }
        }

        for (const auto& [group, mates] : groups)
        {
            text += std::format("[Commander{}Group:{}]\nl[{}] Mates = ", MCMissionUnitCommander(side, true), group,
                                MCUnitGroupSize);

            for (size_t mate = 0; mate < mates.size(); mate++)
            {
                text += std::format("{}{}", mates[mate], mate + 1 < mates.size() ? ", " : "\n\n");
            }
        }
    }

    return written;
}
