#pragma once

// Port-only (Redux HD): a match map's computer units (MCMatchFeature::ComputerUnits): its mission's parts that aren't
// stand-ins for the player's force, with their pilots and groups, which every machine's start file carries after the
// players' units (MCLogistics::PrepareMultiplayerScenario), each side's under its computer commander
// (MCForces::ComputerCommander). The server runs them, by their own brains and orders, as it runs every unit of a
// match; the other games see them move by its updates. Read and written here, apart from the game, so the tests take
// them apart.

#include "mission/MCScenarioPart.h"
#include "network/MCMatchFeatures.h"
#include "object/MCBrainParameters.h"

class MCFitIniFile;

/// <summary>Port-only (Redux HD): a computer unit of a match map's mission.</summary>
struct MCComputerUnit
{
    /// <summary>Its part as the mission has it (its pilot's number the mission's).</summary>
    MCPart Part;
    /// <summary>Its pilot's profile and brain, as the mission's warrior has them.</summary>
    std::string Profile;
    std::string Brain;
    /// <summary>
    /// Its pilot's orders, its section of the mission's brain parameter file (as far as the mission's load reads it);
    /// none where the mission gives it none.
    /// </summary>
    std::optional<MCBrainParameters> Orders;
    /// <summary>
    /// The side it fights for (MCComputerUnits::TeamIds): 0 the Inner Sphere, 1 the Clans (an allied unit fights for the
    /// Inner Sphere), 2 the Renegades (MCMatchFeature::Renegades: the mission's TeamId 3).
    /// </summary>
    int32_t Side = 0;
};

/// <summary>Port-only (Redux HD): a match map's computer units, in the order of its mission's parts, and their groups.</summary>
struct MCComputerUnits
{
    /// <summary>The sides a match's computer units fight for: the Inner Sphere, the Clans and the Renegades.</summary>
    static constexpr size_t Sides = 3;
    /// <summary>Each side's team (MCForces' ids), its units' TeamId in the start file.</summary>
    static constexpr std::array<int32_t, Sides> TeamIds = {0, 1, 3};

    std::vector<MCComputerUnit> Units;
    /// <summary>
    /// Each side's groups, for its computer commander: each group its mates' indexes in <see cref="Units"/>, the first
    /// its point. The mission's groups as they are, split by side; units the mission groups with none, in groups of
    /// their own after them.
    /// </summary>
    std::array<std::vector<std::vector<size_t>>, Sides> Groups;
};

/// <summary>
/// Port-only (Redux HD): the computer units of <paramref name="mission"/> (a match map's mission file): its parts but
/// those marked PlayerPart, their warriors with their orders (the [Warriors] block's BrainParameterFile, in
/// WarriorPath, as the mission's load reads it), and groups. A part or warrior the mission lacks, a pilot it doesn't
/// have, or a brain parameter file it names that the game hasn't, is fatal, as the mission's load would find it.
/// </summary>
MCComputerUnits MCReadComputerUnits(MCFitIniFile& mission);

/// <summary>
/// Port-only (Redux HD): a match map's third side as its mission's [Teams] block says (MCThirdSide; the current block is
/// <paramref name="mission"/>'s Teams): its name, Renegades where it gives none, and the team it fights alongside. An
/// ally is kept only where the match has MCMatchFeature::AlliedSide (<paramref name="allied"/>), which every game in it
/// has then: without it, older games play the side as both teams' enemy, and so does this one (logged), whatever the
/// key says. With it, a word <c>ThirdSideAlly</c> doesn't take is fatal, as a part's bad team is.
/// </summary>
MCThirdSide MCReadThirdSide(MCFitIniFile& mission, bool allied);

/// <summary>Port-only (Redux HD): a start file's blocks of a match map's computer units.</summary>
struct MCComputerUnitsText
{
    /// <summary>A Warrior block each.</summary>
    std::string Warriors;
    /// <summary>A Part block each.</summary>
    std::string Parts;
    /// <summary>A group block of each side's computer commander's groups.</summary>
    std::string Groups;
    /// <summary>
    /// Their pilots' orders: the sections of a brain parameter file (no FITini or FITend), each unit's that has orders
    /// under its pilot's number in the start file; empty where none has.
    /// </summary>
    std::string Orders;
};

/// <summary>
/// Port-only (Redux HD): the start file's blocks for <paramref name="units"/>: their parts numbered from
/// <paramref name="firstPart"/> on, each under its side's computer commander with <paramref name="controlType"/> (the
/// server's 2, the others' 3), their pilots from <paramref name="firstWarrior"/> on with their orders under those
/// numbers, and their groups.
/// </summary>
MCComputerUnitsText MCWriteComputerUnits(const MCComputerUnits& units, int32_t firstPart, int32_t firstWarrior,
                                         uint32_t controlType);
