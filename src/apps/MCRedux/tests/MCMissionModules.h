#pragma once

#include "lib/MCFitIniFile.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <vector>

// The ABL a retail mission loads, as its scenario loads it: its libraries, then its script, then each of its warriors'
// brains (once per file).

/// <summary>The ABL files a mission loads: its libraries (.abx), then its script and its warriors' brains (.abl).</summary>
struct MCMissionModules
{
    /// <summary>Its ABLibraries' Library0.. in order.</summary>
    std::vector<std::string> Libraries;
    /// <summary>Its script, then each warrior's brain, each file once, lower-cased.</summary>
    std::vector<std::string> Modules;
};

/// <summary>A game path lower-cased, as the scenario names a brain.</summary>
inline std::string MCLowerPath(std::string path)
{
    std::ranges::transform(path, path.begin(), [](char ch) { return static_cast<char>(std::tolower(ch)); });
    return path;
}

/// <summary>
/// The ABL files mission <paramref name="missionFit"/> (a game path, "data\missions\mis0101.fit") loads; none when it
/// won't open or has no script.
/// </summary>
inline std::optional<MCMissionModules> MCReadMissionModules(const std::string& missionFit)
{
    MCFitIniFile fit;

    if (fit.Open(missionFit) != NO_ERR || fit.SeekBlock("Script") != NO_ERR)
    {
        return std::nullopt;
    }

    const auto script = fit.Read<std::string>("ScenarioScript");

    if (!script.has_value())
    {
        return std::nullopt;
    }

    MCMissionModules modules;

    if (fit.SeekBlock("ABLibraries") == NO_ERR)
    {
        for (int32_t i = 0;; i++)
        {
            const auto library = fit.Read<std::string>(std::format("Library{}", i));

            if (!library)
            {
                break;
            }

            modules.Libraries.push_back(std::format("data\\missions\\{}.abx", *library));
        }
    }

    modules.Modules.push_back(std::format("data\\missions\\{}.abl", *script));

    if (fit.SeekBlock("Warriors") == NO_ERR)
    {
        const uint32_t numWarriors = fit.Read<uint32_t>("NumWarriors").value_or(0);

        for (uint32_t i = 1; i <= numWarriors; i++)
        {
            if (fit.SeekBlock(std::format("Warrior{}", i)) == NO_ERR)
            {
                if (const auto brain = fit.Read<std::string>("Brain"))
                {
                    std::string path = MCLowerPath(std::format("data\\missions\\warriors\\{}.abl", *brain));

                    if (!std::ranges::contains(modules.Modules, path))
                    {
                        modules.Modules.push_back(std::move(path));
                    }
                }
            }
        }
    }

    return modules;
}
