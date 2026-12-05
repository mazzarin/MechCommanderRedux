#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "The mission's settings"): a match map's own settings, as every
// game reads them when a room loads the map (MCRoomModel::LoadMission, a guest's too) or a launcher's match starts on it
// (MPBeginConfiguredMatch): its mission's own time of day, weather and time limit (its [Environment] and [Objectives]
// TimeLeft, which the data check has made the same in every game), what they need of every game (MCEnvironmentNeeds),
// and its room packet's starting values for MATCH OPTIONS (network/MCMapPacket.h's [MatchOptions]), which the host's
// options take when it picks the map.

#include "network/MCMPGameConfiguration.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

class MCFitIniFile;

/// <summary>A map's starting values for MATCH OPTIONS' rule rows (its room packet's [MatchOptions]).</summary>
struct MCMapOptions
{
    /// <summary>The MCMatchRule bits the rows it starts cover (MPMatchOptionRules); none: it starts none.</summary>
    uint32_t Set = 0;
    /// <summary>Of <see cref="Set"/>, those it starts on (as MCMatchOptions::Rules has them: NoSensors for SENSORS OFF).</summary>
    uint32_t Rules = 0;

    bool operator==(const MCMapOptions&) const = default;
};

/// <summary>What a map's mission sets for itself, as its battle plays it.</summary>
struct MCMissionSettings
{
    /// <summary>Its own weather (MCWeather::Read: clear without one).</summary>
    MCWeatherKind Weather{};
    /// <summary>Its own time of day (MCSceneLights::ReadTimeOfDay: day without one).</summary>
    MCTimeOfDay TimeOfDay{};
    /// <summary>Its time limit in seconds (MCScenario::TimeLimit, [Objectives] TimeLeft); none for none.</summary>
    std::optional<uint32_t> Seconds;

    bool operator==(const MCMissionSettings&) const = default;
};

/// <summary>What a room's map says of itself, as every game in the room read it (MCMultiPlayer::RoomMap).</summary>
struct MCRoomMap
{
    /// <summary>Its room packet's file name, without folder or extension; empty: no map.</summary>
    std::string Packet;
    /// <summary>Its mission's own settings; none where this game couldn't read its mission.</summary>
    std::optional<MCMissionSettings> Own;
    /// <summary>Its starting values for MATCH OPTIONS.</summary>
    MCMapOptions Options;
};

/// <summary>
/// The starting values of room packet <paramref name="facts"/>' [MatchOptions] (network/MCMapPacket.h's keys, each read
/// as its launcher flag is, MPReadMatchOption), for the map <paramref name="map"/> (named in the log); none without the
/// block. A value its flag doesn't take is logged and left to the host.
/// </summary>
MCMapOptions MCReadMapOptions(MCFitIniFile& facts, std::string_view map);

/// <summary>What mission file <paramref name="mission"/> sets for itself (its [Environment] and [Objectives] TimeLeft).</summary>
MCMissionSettings MCMissionSettingsOf(MCFitIniFile& mission);

/// <summary>
/// What mission <paramref name="mission"/> (its name, as a room packet's MissionName gives it: data/missions/NAME.fit)
/// sets for itself; none where it can't be read.
/// </summary>
std::optional<MCMissionSettings> MCReadMissionSettings(std::string_view mission);

/// <summary>What a map set as <paramref name="own"/> needs of every game (MCEnvironmentNeeds: rain or snow, night).</summary>
uint32_t MCNeedsOf(const MCMissionSettings& own);

/// <summary>
/// <paramref name="own"/> (the host's own match options) with the rows <paramref name="map"/> starts in its values, but
/// those of <paramref name="keep"/> (MCMatchRule bits: a launcher's flags given) kept; the weather and time of day are
/// the host's.
/// </summary>
MCMatchOptions MCMapOptionsOver(const MCMatchOptions& own, const MCMapOptions& map, uint32_t keep = 0);

/// <summary>A time limit of <paramref name="seconds"/> as the room shows it ("20:00"); empty for none.</summary>
std::string MCTimeLimitText(std::optional<uint32_t> seconds);
