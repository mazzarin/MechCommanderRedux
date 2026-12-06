#pragma once
// Port-only (Redux HD; the workspace's SPEC-coop.md, "The mission's start file"): a co-op mission's units under the
// match's commanders, and the mission's own numbers for them, which its scripts name them by.
//
// A campaign mission numbers its units by commander (MCScenario::LoadGroups: 0x200 + commander * 0x180 + group * 12 +
// place): the player's 0, the enemy's 1 and the allies' 2. In co-op the players are commanders 0 to 2 (the host's 0), so
// the mission's enemy goes under the Clans' computer commander (7) and its allies under the Inner Sphere's (6), each
// group keeping its number and each unit its place in it: a unit's number differs from the mission's by its commander
// alone. The commanders are swapped both ways (a permutation), so a number the game hands a script and the script hands
// back comes back to the same unit: the guests' commanders 1 and 2 are the mission's 3 and 4, which no mission has.
#include <array>
#include <cstdint>

namespace MCCoopIds
{
    /// <summary>The commanders a co-op mission can have, the match's (MCForces::MaxCommanders).</summary>
    inline constexpr int32_t Commanders = 9;

    /// <summary>
    /// The game's commander of each of the mission's: its player 0 the host's, its enemy (1) the Clans' computer
    /// commander, its allies (2) the Inner Sphere's; the guests' 1 and 2 stand for the mission's 3 and 4.
    /// </summary>
    inline constexpr std::array<int32_t, Commanders> GameCommanders = {0, 7, 6, 1, 2, 5, 4, 3, 8};

    /// <summary>The mission's commander of each of the game's: <see cref="GameCommanders"/> the other way.</summary>
    inline constexpr std::array<int32_t, Commanders> MissionCommanders = []
    {
        std::array<int32_t, Commanders> mission{};

        for (int32_t commander = 0; commander < Commanders; commander++)
        {
            mission[static_cast<size_t>(GameCommanders[static_cast<size_t>(commander)])] = commander;
        }

        return mission;
    }();

    /// <summary>The commander a co-op mission's script (its commander <paramref name="commander"/>) has in the game.</summary>
    int32_t GameCommander(int32_t commander);

    /// <summary>The mission's number of the game's commander <paramref name="commander"/>.</summary>
    int32_t MissionCommander(int32_t commander);

    /// <summary>
    /// The game's number of the mission's unit <paramref name="partId"/> (its commander's moved); any other number (a
    /// building's, a group's, -1 for the script's own unit) as it is.
    /// </summary>
    int32_t GamePart(int32_t partId);

    /// <summary>The mission's number of the game's unit <paramref name="partId"/>; <see cref="GamePart"/> the other way.</summary>
    int32_t MissionPart(int32_t partId);

    /// <summary>Whether the mission played is co-op's (MCMatchFeature::Coop in force): its scripts' numbers translated.</summary>
    bool InForce();

    /// <summary>
    /// Whether the match being set up plays co-op (every game in it agreed MCMatchFeature::Coop): its logistics and start
    /// file are co-op's. Before the mission's load, which puts it in force (<see cref="InForce"/>).
    /// </summary>
    bool Played();

    /// <summary>The unit a script names <paramref name="partId"/>: its game's number in co-op, else the number itself.</summary>
    int32_t FromScript(int32_t partId);

    /// <summary>The number a script knows the game's unit <paramref name="partId"/> by: the mission's in co-op.</summary>
    int32_t ToScript(int32_t partId);

    /// <summary>The commander a script names <paramref name="commander"/>: the game's in co-op.</summary>
    int32_t CommanderFromScript(int32_t commander);

    /// <summary>The number a script knows the game's commander <paramref name="commander"/> by: the mission's in co-op.</summary>
    int32_t CommanderToScript(int32_t commander);
}
