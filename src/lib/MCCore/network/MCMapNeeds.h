#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What a map needs" and "What the map maker sees"): what a match
// map needs of every game in its room, worked out from what the map holds (never typed), and the game's limits the map
// editor holds a map to, with the words its status bar shows. Only the standard library and network/MCMatchFeatures.h:
// the map editor builds it (MCEditor.vcxproj), and mc_tests tests it on every platform.

#include "network/MCMatchFeatures.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// <summary>What a match map holds that its needs and limits are worked out from.</summary>
struct MCMapContents
{
    /// <summary>Its turrets (MCMatchFeature::ManyTurrets past 1998's): pop-up turrets count, gates don't.</summary>
    int32_t Turrets = 0;
    /// <summary>
    /// Its turrets and structures on the third side (MCMatchFeature::RogueTurrets), at the start or by a turret control
    /// on it: a script's <c>objectChangeSides(part, 3)</c>.
    /// </summary>
    int32_t ThirdSideBuildings = 0;
    /// <summary>The computer's units placed on it, on any side (MCMatchFeature::ComputerUnits).</summary>
    int32_t Units = 0;
    /// <summary>Of <see cref="Units"/>, those on the third side (MCMatchFeature::Renegades).</summary>
    int32_t ThirdSideUnits = 0;
    /// <summary>
    /// The team the third side fights alongside (MCThirdSide::Ally: 0 Team 1, 1 Team 2); none, both teams' enemy.
    /// </summary>
    std::optional<int32_t> ThirdSideAlly;
    /// <summary>Its mission's weather is a clear sky (else MCMatchFeature::WeatherPlay).</summary>
    bool ClearWeather = true;
    /// <summary>Its mission is at night (MCMatchFeature::NightLights; dusk needs nothing).</summary>
    bool Night = false;
    /// <summary>Its drop zones, each team's (Team 1's first).</summary>
    std::array<int32_t, 2> DropZones{};

    bool operator==(const MCMapContents&) const = default;
};

/// <summary>The game's limits on a match map, as the room's rosters and the drop take them.</summary>
namespace MCMapLimit
{
    /// <summary>1998's turrets a match (MCMultiPlayer::MaxTurrets1998); past it, MCMatchFeature::ManyTurrets.</summary>
    inline constexpr int32_t Turrets1998 = 64;
    /// <summary>The most turrets a match (MCMultiPlayer::MaxWideTurrets).</summary>
    inline constexpr int32_t Turrets = 0x10000;
    /// <summary>The players' units a match at most: 12 drop slots a team (logistics/MCDeploy.h), two teams.</summary>
    inline constexpr int32_t PlayersUnits = 24;
    /// <summary>The units ManyUnits' messages number (MCMultiPlayer::MaxManyMovers), the players' among them.</summary>
    inline constexpr int32_t ManyUnits = 64;
    /// <summary>The most units a match (MCMultiPlayer::MaxMovers), the players' among them.</summary>
    inline constexpr int32_t Units = 256;
    /// <summary>The computer's units a map may hold before it needs MCMatchFeature::MoreUnits: 40.</summary>
    inline constexpr int32_t ComputerUnitsWithin64 = ManyUnits - PlayersUnits;
    /// <summary>The most computer units a map may hold: 232.</summary>
    inline constexpr int32_t ComputerUnits = Units - PlayersUnits;
    /// <summary>The drop zones each team needs.</summary>
    inline constexpr int32_t TeamDropZones = 3;
}

/// <summary>
/// What a map holding <paramref name="map"/> needs of every game in its room (MCMatchFeature bits), as SPEC-editor.md's
/// table says: ManyTurrets past 64 turrets; RogueTurrets for a turret or structure on the third side; ComputerUnits and
/// ManyUnits for any unit; Renegades for a unit on the third side; AlliedSide when the third side, holding anything,
/// fights alongside a team; MoreUnits past 40 computer units; WeatherPlay for weather that isn't clear; NightLights at
/// night.
/// </summary>
uint32_t MCMapNeedsOf(const MCMapContents& map);

/// <summary>
/// What of <paramref name="map"/> is past the game's limits (MCMapLimit), a line each in the map maker's words ("232
/// computer units at most: this map has 240."); none for a map the game can play. Drop zones: three a team, no more.
/// </summary>
std::vector<std::string> MCMapPastLimits(const MCMapContents& map);

/// <summary>
/// What the map editor's status bar shows of <paramref name="map"/>: its counts ("UNITS 29", "TURRETS 370") and what it
/// needs, in the words a room shows a player whose game lacks them ("REDUX HD: TURRETS, UNITS, WEATHER"), or
/// "ANY GAME" for a map within 1998's limits.
/// </summary>
struct MCMapStatus
{
    std::string Units;
    std::string Turrets;
    std::string Needs;

    bool operator==(const MCMapStatus&) const = default;
};

/// <summary>The status bar's words for <paramref name="map"/> (<see cref="MCMapStatus"/>).</summary>
MCMapStatus MCMapStatusOf(const MCMapContents& map);

/// <summary>The most characters a third side's name keeps (<see cref="MCThirdSideNameOf"/>).</summary>
inline constexpr size_t MCThirdSideNameMost = 32;

/// <summary>
/// The third side's name as the map maker typed it (<paramref name="typed"/>), as its mission keeps it: blanks round it
/// trimmed, quotes and control characters left out (a .FIT string can't hold them), at most
/// <see cref="MCThirdSideNameMost"/> characters; Renegades (MCRenegadesName) for nothing left.
/// </summary>
std::string MCThirdSideNameOf(std::string_view typed);

/// <summary>
/// The third side's keys in its mission's [Teams] block, a line each, without its end: <c>st ThirdSide = "..."</c>
/// where its name isn't Renegades, <c>st ThirdSideAlly = "Team 1"</c> (or "Team 2") where it fights alongside one;
/// none for the Renegades as both teams' enemy. The game reads them with MCReadThirdSide.
/// </summary>
std::vector<std::string> MCThirdSideLines(const MCThirdSide& side);
