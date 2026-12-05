#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "The map's files"): the keys a match map's room packet carries
// beyond 1998's, as the map editor writes them and every game reads them: [Multiplayer]'s Needs (what the map needs of
// every game, network/MCMatchFeatures.h) and MissionTime (its time limit, the same figure as its mission's [Objectives]
// TimeLeft), and [MatchOptions], the map's starting values for MATCH OPTIONS' rows, each in its launcher flag's word and
// values (st Sensors = "off", st Pilot = "veteran"). Only the standard library, as network/MCMatchFeatures.h: the editor
// builds it too. The game reads the keys with its own readers (network/MCMapSettings.h).

#include "network/MCMPGameConfiguration.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

/// <summary>The room packet's block of the map's starting values for MATCH OPTIONS.</summary>
inline constexpr std::string_view MCMapOptionsBlock = "MatchOptions";
/// <summary>The room packet's [Multiplayer] key of the map's mission, its name (data/missions/NAME.fit).</summary>
inline constexpr std::string_view MCMissionNameKey = "MissionName";
/// <summary>The room packet's [Multiplayer] key of the map's time limit, in seconds (none or 0: none).</summary>
inline constexpr std::string_view MCMissionTimeKey = "MissionTime";

/// <summary>An on/off row's values in [MatchOptions], as its launcher flag takes them (ON, the original's).</summary>
inline constexpr std::array<std::string_view, 2> MCOnOffWords = {"on", "off"};
/// <summary>The most skilled pilot's values, as -matchpilot takes them, the most skilled (the original's) first.</summary>
inline constexpr std::array<std::string_view, 4> MCPilotWords = {"elite", "veteran", "regular", "green"};

/// <summary>
/// A MATCH OPTIONS row a map can start at a value of its own: its key, its launcher flag, the values it takes and its
/// name in the room.
/// </summary>
struct MCMapOptionKey
{
    /// <summary>Its key in [MatchOptions], its flag's word after "-match" ("Sensors" for -matchsensors).</summary>
    std::string_view Key;
    std::string_view Flag;
    std::span<const std::string_view> Values;
    /// <summary>Its row's name in MATCH OPTIONS (MCOptionCapabilities' and WeaponFamilies'), as the editor shows it.</summary>
    std::string_view Label;
};

/// <summary>
/// Every row a map can start at a value of its own, in MATCH OPTIONS' order: BRAKING, ARTILLERY, PROBES, SENSORS, MINES,
/// the most skilled pilot and each weapon family's. The weather and time of day are its mission's own ([Environment]).
/// </summary>
inline constexpr std::array MCMapOptionKeys = {
    MCMapOptionKey{.Key = "Braking", .Flag = MatchBrakingFlag, .Values = MCOnOffWords, .Label = "BRAKING"},
    MCMapOptionKey{.Key = "Artillery", .Flag = MatchArtilleryFlag, .Values = MCOnOffWords, .Label = "ARTILLERY"},
    MCMapOptionKey{.Key = "Probes", .Flag = MatchProbesFlag, .Values = MCOnOffWords, .Label = "PROBES"},
    MCMapOptionKey{.Key = "Sensors", .Flag = MatchSensorsFlag, .Values = MCOnOffWords, .Label = "SENSORS"},
    MCMapOptionKey{.Key = "Mines", .Flag = MatchMinesFlag, .Values = MCOnOffWords, .Label = "MINES"},
    MCMapOptionKey{.Key = "Pilot", .Flag = MatchPilotFlag, .Values = MCPilotWords, .Label = "MOST SKILLED PILOT"},
    MCMapOptionKey{.Key = "Lrms", .Flag = MatchLrmsFlag, .Values = MCOnOffWords, .Label = "LRMS"},
    MCMapOptionKey{.Key = "Srms", .Flag = MatchSrmsFlag, .Values = MCOnOffWords, .Label = "SRMS"},
    MCMapOptionKey{
        .Key = "Thunderbolts", .Flag = MatchThunderboltsFlag, .Values = MCOnOffWords, .Label = "THUNDERBOLTS"},
    MCMapOptionKey{.Key = "Ppcs", .Flag = MatchPpcsFlag, .Values = MCOnOffWords, .Label = "PPCS"},
    MCMapOptionKey{.Key = "Lasers", .Flag = MatchLasersFlag, .Values = MCOnOffWords, .Label = "LASERS"},
    MCMapOptionKey{.Key = "PulseLasers", .Flag = MatchPulseLasersFlag, .Values = MCOnOffWords, .Label = "PULSE LASERS"},
    MCMapOptionKey{.Key = "Flamers", .Flag = MatchFlamersFlag, .Values = MCOnOffWords, .Label = "FLAMERS"},
    MCMapOptionKey{.Key = "Autocannons", .Flag = MatchAutocannonsFlag, .Values = MCOnOffWords, .Label = "AUTOCANNONS"},
    MCMapOptionKey{.Key = "Gauss", .Flag = MatchGaussFlag, .Values = MCOnOffWords, .Label = "GAUSS RIFLES"},
    MCMapOptionKey{.Key = "MachineGuns", .Flag = MatchMachineGunsFlag, .Values = MCOnOffWords, .Label = "MACHINE GUNS"},
    MCMapOptionKey{.Key = "LongToms", .Flag = MatchLongTomsFlag, .Values = MCOnOffWords, .Label = "LONG TOMS"},
};

/// <summary>The row whose key is <paramref name="key"/>, whatever its capitals; none for none.</summary>
std::optional<MCMapOptionKey> MCMapOptionKeyNamed(std::string_view key);

/// <summary>A row a map starts at a value of its own: its key and the value's word (MCMapOptionKeys').</summary>
struct MCMapOptionValue
{
    std::string Key;
    std::string Value;

    bool operator==(const MCMapOptionValue&) const = default;
};

/// <summary>What a map's room packet says beyond 1998's keys, as the editor writes it.</summary>
struct MCMapPacketKeys
{
    /// <summary>What it needs of every game, its words (MCNeedsWords); empty for nothing.</summary>
    std::string Needs;
    /// <summary>Its time limit in seconds, its mission's TimeLeft; none for none.</summary>
    std::optional<uint32_t> MissionTime;
    /// <summary>The rows it starts at values of its own, in any order; those it leaves out start at the host's.</summary>
    std::vector<MCMapOptionValue> Options;
};

/// <summary>
/// The lines of <paramref name="keys"/> in the room packet's [Multiplayer] block, each ending a line as 1998's packets do
/// (CR LF): <c>st Needs = "..."</c> where it needs something, <c>ul MissionTime = </c>its seconds where it has a limit.
/// </summary>
std::string MCMultiplayerKeysText(const MCMapPacketKeys& keys);

/// <summary>
/// The room packet's [MatchOptions] block of <paramref name="keys"/>, its heading and a line a row (<c>st Sensors =
/// "off"</c>), each ending as 1998's lines do; empty when it starts no row at a value of its own. A key or value
/// MCMapOptionKeys doesn't have is left out, as is a key given again.
/// </summary>
std::string MCMapOptionsText(const MCMapPacketKeys& keys);

/// <summary>
/// The room packet's text <paramref name="packet"/> (its FIT text, from FITini to FITend, as the map editor fills
/// 1998's Teditor\MPK.txt) with <paramref name="keys"/> in it: [Multiplayer]'s Needs and MissionTime lines
/// (<see cref="MCMultiplayerKeysText"/>) at the end of that block in place of any it had, and the [MatchOptions] block
/// (<see cref="MCMapOptionsText"/>) before FITend in place of any it had. The rest stays as it is, byte for byte.
/// </summary>
std::string MCRoomPacketWithKeys(std::string_view packet, const MCMapPacketKeys& keys);

/// <summary>
/// The rows the room packet's text <paramref name="packet"/> starts at values of its own ([MatchOptions], as
/// <see cref="MCMapOptionsText"/> writes it), in its order and the table's spelling: what the map editor shows the map
/// maker again. A key or value MCMapOptionKeys doesn't have is left out, as is a key given again.
/// </summary>
std::vector<MCMapOptionValue> MCMapOptionsOfPacket(std::string_view packet);
