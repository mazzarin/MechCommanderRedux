#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What the map maker sees" 2 and "The map's files"): a map's
// units as the map editor places, groups, numbers and writes them: their sides and the order the editor writes them
// in, their force groups, their numbers in play (their part ids, for map makers' scripts), the time one comes in, and
// on a match map the mission's blocks the game reads its computer units from (MCReadComputerUnits). Only the standard
// library: the map editor builds it (MCEditor.vcxproj), and mc_tests tests it on every platform.

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// <summary>
/// The sides of the editor's objects (EditorObject::side). On a match map Team 1 is the Inner Sphere and Team 2 the
/// Clans; on a single-player map side 2 is the player's allies and side 1 the enemy.
/// </summary>
namespace MCMapSide
{
    inline constexpr int32_t Neutral = 0;
    inline constexpr int32_t Team2 = 1;
    inline constexpr int32_t Team1 = 2;
    /// <summary>A match map's third side (SPEC-editor.md, "The third side"); none on a single-player map.</summary>
    inline constexpr int32_t Third = 3;
}

/// <summary>The words a unit's MissionAssignments row names its side by (its Alignment column).</summary>
namespace MCUnitAlignment
{
    /// <summary>Team 2's, the enemy's on a single-player map (1998's).</summary>
    inline constexpr std::string_view Clan = "Clan";
    /// <summary>Team 1's, the allies' on a single-player map (1998's).</summary>
    inline constexpr std::string_view Other = "Other";
    /// <summary>The third side's: after "Other" in the rows' descending order, so its units are written first.</summary>
    inline constexpr std::string_view Third = "Third";
}

/// <summary>The Alignment word of a unit of <paramref name="side"/>: Team 2's "Clan", the third side's "Third", else "Other".</summary>
std::string_view MCUnitAlignmentOf(int32_t side);

/// <summary>
/// The side of a unit whose row's Alignment is <paramref name="alignment"/> (as the database compares it, any case):
/// "Clan" Team 2, "Third" the third side, any other Team 1 (1998's editor read "Other" so).
/// </summary>
int32_t MCUnitSideOf(std::string_view alignment);

/// <summary>
/// The sides in the order their units are written: their Alignment words' descending order (the third side's, Team
/// 1's, Team 2's), which is how the editor and the mission's writer read the rows back (ORDER BY Alignment DESC), so
/// the warriors' orders keep their numbers.
/// </summary>
inline constexpr std::array<int32_t, 3> MCUnitSidePasses = {MCMapSide::Third, MCMapSide::Team1, MCMapSide::Team2};

/// <summary>The most units a force group holds (MCMoverGroup::MaxMovers).</summary>
inline constexpr int32_t MCUnitGroupSize = 12;
/// <summary>The force groups a side's units go in on a single-player map (1998's editor's).</summary>
inline constexpr int32_t MCUnitGroupsSingle = 12;
/// <summary>The force groups a side's units go in on a match map (MCCommander::MaxGroups), for its 232 units.</summary>
inline constexpr int32_t MCUnitGroupsMatch = 32;

/// <summary>A unit the editor puts in a force group: its side and the objectives that name it.</summary>
struct MCUnitToGroup
{
    int32_t Side = MCMapSide::Team1;
    /// <summary>The objectives that name it, by their index among the map's objectives, in their order.</summary>
    std::vector<int32_t> Objectives;
};

/// <summary>A unit's force group (MissionAssignments' ForceGroup less one) and its role in it.</summary>
struct MCUnitPlace
{
    /// <summary>-1 where every group is taken.</summary>
    int32_t Group = -1;
    int32_t Role = 0;

    bool operator==(const MCUnitPlace&) const = default;
};

/// <summary>
/// The force groups of <paramref name="units"/>, as 1998's editor gave them at save, each side's apart, in
/// <paramref name="groups"/> groups a side: the units an objective names share its group (the first free one); the
/// others fill the first group no objective has, up to 12. Original behaviour: a unit several objectives name is put
/// in each one's group, the last one winning, and counts in every group (so a group may be left with no unit in it or
/// with gaps in its roles); objectives' groups have no size limit (the mission's writer refuses one past 12).
/// </summary>
std::vector<MCUnitPlace> MCGroupUnits(const std::vector<MCUnitToGroup>& units, int32_t groups);

/// <summary>The part id a mission's commander's groups start at, and each commander's ids (MCScenario::LoadGroups).</summary>
inline constexpr int32_t MCFirstUnitPartId = 0x200;
inline constexpr int32_t MCUnitPartIdsPerCommander = 0x180;

/// <summary>The part id of the unit at <paramref name="slot"/> of <paramref name="commander"/>'s group <paramref name="group"/>.</summary>
inline constexpr int32_t MCUnitPartId(int32_t commander, int32_t group, int32_t slot)
{
    return MCFirstUnitPartId + commander * MCUnitPartIdsPerCommander + group * MCUnitGroupSize + slot;
}

/// <summary>The mission's TeamID of a unit of <paramref name="side"/> on a match map: 0 Team 1, 1 Team 2, 3 the third side.</summary>
int32_t MCMatchUnitTeam(int32_t side);

/// <summary>
/// The commander a match puts the computer units of <paramref name="side"/> under (MCForces::ComputerCommander): 6
/// Team 1's, 7 Team 2's, 8 the third side's.
/// </summary>
int32_t MCMatchUnitCommander(int32_t side);

/// <summary>
/// The commander a mission names the units of <paramref name="side"/> under (their parts' CommanderID and their groups'
/// blocks): 0 Team 1 on a match map, 1 Team 2 (the enemy), 2 the allies of a single-player map and a match map's
/// third side.
/// </summary>
int32_t MCMissionUnitCommander(int32_t side, bool match);

/// <summary>A unit as the mission lists it: its side, its force group (from 0) and its role there.</summary>
struct MCUnitSlot
{
    int32_t Side = MCMapSide::Team1;
    int32_t Group = 0;
    int32_t Role = 0;
};

/// <summary>
/// Each of <paramref name="units"/>' part ids in play (a script's objectCreate, objectExists...), in their order:
/// its slot its rank in its force group (by role, then as listed). On a match map
/// (<paramref name="match"/>) under its side's computer commander, its group its force group's rank among its side's
/// (the mission's groups numbered on from 0, as <see cref="MCMatchUnitsText"/> writes them); on a single-player map
/// under the mission's commander, its group its force group (as 1998's writer wrote them). -1 for a unit in no group.
/// </summary>
std::vector<int32_t> MCUnitPartIds(const std::vector<MCUnitSlot>& units, bool match);

/// <summary>What the editor shows of part id <paramref name="partId"/>: "Unit 0x2a4"; "Unit -" for none.</summary>
std::string MCUnitNumberText(int32_t partId);

/// <summary>
/// When a unit comes into play, as its MissionAssignments row keeps it (the port's EntryTime column, beside 1998's
/// Exists): 0 in play from the start, -1 out of play (the map maker's own script brings it in), else the seconds into
/// the mission it comes in at (the editor's script brings it in then).
/// </summary>
namespace MCUnitEntry
{
    inline constexpr int32_t InPlay = 0;
    inline constexpr int32_t OutOfPlay = -1;
    /// <summary>The latest a unit comes in at: 99:59.</summary>
    inline constexpr int32_t Latest = 99 * 60 + 59;
}

/// <summary>Whether a unit of entry <paramref name="entry"/> (MCUnitEntry) is in play from the start (1998's Exists).</summary>
inline constexpr bool MCUnitExistsAtStart(int32_t entry)
{
    return entry == MCUnitEntry::InPlay;
}

/// <summary>
/// The entry (MCUnitEntry) a row keeps from its Exists and EntryTime columns: in play where it exists; where it
/// doesn't, its time, or out of play for none (1998's missions' units brought in by their scripts).
/// </summary>
int32_t MCUnitEntryOf(bool exists, int32_t entryTime);

/// <summary>
/// The seconds a unit comes in at that the map maker typed (<paramref name="typed"/>): minutes and seconds ("3:00",
/// "12:30") or minutes alone ("3"), blanks round it ignored; none for anything else, for 0:00 and past 99:59.
/// </summary>
std::optional<int32_t> MCUnitEntryTimeOf(std::string_view typed);

/// <summary>The minutes and seconds of <paramref name="seconds"/>, as the map maker types them: "3:00".</summary>
std::string MCUnitEntryTimeText(int32_t seconds);

/// <summary>A unit as a match map's mission lists it, with what its row names looked up.</summary>
struct MCMissionUnit
{
    /// <summary>Its side (MCMapSide), its force group (from 0) and its role there.</summary>
    MCUnitSlot Slot;
    /// <summary>Its type's object number, control data (1 a mech, 2 a vehicle, 3 an elemental) and profile.</summary>
    uint32_t ObjectNumber = 0;
    uint32_t ControlDataType = 1;
    std::string ObjectProfile;
    /// <summary>Its type's name, for the part's comment.</summary>
    std::string TypeName;
    /// <summary>Its pilot's profile and brain.</summary>
    std::string Profile;
    std::string Brain;
    /// <summary>Its place in the world and its facing, in degrees.</summary>
    double X = 0.0;
    double Y = 0.0;
    double Rotation = 0.0;
    /// <summary>When it comes into play (MCUnitEntry).</summary>
    int32_t Entry = MCUnitEntry::InPlay;
};

/// <summary>A match map's computer units' blocks in its mission (<see cref="MCMatchUnitsText"/>).</summary>
struct MCMissionUnitsText
{
    /// <summary>[Warriors], a [WarriorN] each, [Parts], a [PartN] each and the groups, each block ending in a blank line.</summary>
    std::string Text;
    /// <summary>Each unit's part id in play, in the units' order (<see cref="MCUnitPartIds"/>).</summary>
    std::vector<int32_t> PartIds;
    /// <summary>Why the units can't be written (a group past 12); empty when they are.</summary>
    std::string Error;
};

/// <summary>
/// The blocks of a match map's mission that hold its computer units (<paramref name="units"/>, in the mission's order:
/// by MCUnitSidePasses, force group and role), which go after its [Campaign] block (a match's start file copies the
/// mission up to it, then writes the players' units and these: MCLogistics::PrepareMultiplayerScenario): [Warriors],
/// their orders in Data\Missions\Warriors\<paramref name="brainParameterFile"/>.fit as a single-player mission keeps
/// them; a warrior and a part each, numbered from 1 in the units' order, the part never the player's, of its side's
/// team (MCMatchUnitTeam), Exists 0 where it isn't in play from the start; each side's groups under its mission
/// commander (MCMissionUnitCommander), numbered from 0.
/// </summary>
MCMissionUnitsText MCMatchUnitsText(const std::vector<MCMissionUnit>& units, std::string_view brainParameterFile);
