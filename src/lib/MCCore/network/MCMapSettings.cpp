#include "stdafx.h"
#include "network/MCMapSettings.h"
#include "lib/MCFitIniFile.h"
#include "main/MCGamePaths.h"
#include "network/MCMapPacket.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayer.h"
#include "sprite/MCSceneLights.h"
#include "sprite/MCWeather.h"

#include <format>

namespace
{
    /// <summary>The mission's block of its objectives, and its time limit's key there (MCScenario::LoadObjectives').</summary>
    constexpr std::string_view ObjectivesBlock = "Objectives";
    constexpr std::string_view TimeLeftKey = "TimeLeft";
    /// <summary>A time limit as the room and CHOOSE MAP write it ("15:00").</summary>
    constexpr std::string_view TimeFormat = "{}:{:02}";
    constexpr uint32_t SecondsAMinute = 60;
}

MCMapOptions MCReadMapOptions(MCFitIniFile& facts, std::string_view map)
{
    MCMapOptions options;

    if (facts.SeekBlock(MCMapOptionsBlock) != 0)
    {
        return options;
    }

    // Each key read as its launcher flag's word is: into options of their own, then only the rows the map starts kept.
    MCMatchOptions read;

    for (const MCMapOptionKey& key : MCMapOptionKeys)
    {
        const MCFitResult<std::string> value = facts.Read<std::string>(key.Key);

        if (!value.has_value())
        {
            continue;
        }

        if (!MPReadMatchOption(key.Flag, *value, read))
        {
            SDL_Log("Map %.*s: its [%.*s] %.*s \"%s\" isn't one of the row's values; the row starts at the host's",
                    static_cast<int>(map.size()), map.data(), static_cast<int>(MCMapOptionsBlock.size()),
                    MCMapOptionsBlock.data(), static_cast<int>(key.Key.size()), key.Key.data(), value->c_str());
            continue;
        }

        options.Set |= MPMatchOptionRules(key.Flag);
    }

    options.Rules = read.Rules.value_or(MCMatchRule::BrakingFromPrefs) & options.Set;

    if (options.Set != 0)
    {
        SDL_Log("Map %.*s starts MATCH OPTIONS' rows %s at %s", static_cast<int>(map.size()), map.data(),
                MCRulesText(options.Set).c_str(), MCRulesText(options.Rules).c_str());
    }

    return options;
}

MCMissionSettings MCMissionSettingsOf(MCFitIniFile& mission)
{
    MCMissionSettings own{.Weather = MCWeather::Read(mission), .TimeOfDay = MCSceneLights::ReadTimeOfDay(mission)};

    // As the battle reads it: a limit only above none (MCScenario's warnings and HbGetTimeLeft).
    if (mission.SeekBlock(ObjectivesBlock) == 0)
    {
        if (const MCFitResult<int32_t> seconds = mission.Read<int32_t>(TimeLeftKey);
            seconds.has_value() && *seconds > 0)
        {
            own.Seconds = static_cast<uint32_t>(*seconds);
        }
    }

    return own;
}

std::optional<MCMissionSettings> MCReadMissionSettings(std::string_view mission)
{
    MCFitIniFile file;
    const std::string path = GamePath(MissionPath, mission, ".fit");

    if (mission.empty() || file.Open(path) != 0)
    {
        SDL_Log("Map settings: the mission %s can't be read; its room packet's time limit is shown", path.c_str());
        return std::nullopt;
    }

    MCMissionSettings own = MCMissionSettingsOf(file);
    file.Close();
    return own;
}

uint32_t MCNeedsOf(const MCMissionSettings& own)
{
    return MCEnvironmentNeeds(own.Weather == MCWeatherKind::Clear, own.TimeOfDay == MCTimeOfDay::Night);
}

MCMatchOptions MCMapOptionsOver(const MCMatchOptions& own, const MCMapOptions& map, uint32_t keep)
{
    const uint32_t set = map.Set & ~keep;

    if (set == 0)
    {
        return own;
    }

    // As chosen rules have them: none is braking as the PREFS say (MCWantedRules), which a map's braking replaces.
    MCMatchOptions over = own;
    over.Rules = (own.Rules.value_or(MCMatchRule::BrakingFromPrefs) & ~set) | (map.Rules & set);
    return over;
}

std::string MCTimeLimitText(std::optional<uint32_t> seconds)
{
    return seconds.has_value() && *seconds > 0
               ? std::format(TimeFormat, *seconds / SecondsAMinute, *seconds % SecondsAMinute)
               : std::string();
}
