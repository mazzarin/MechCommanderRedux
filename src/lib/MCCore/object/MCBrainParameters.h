#pragma once

// A pilot's orders as its mission gives them: its brain's memory cells and static variables, in the mission's brain
// parameter file (its [Warriors] block's BrainParameterFile, in WarriorPath; the map editor's <mission>Params.fit,
// UnitBrainWrite.cpp), section "Warrior<n>" for its pilot n and that section's "Warrior<n>Cell<i>" and
// "Warrior<n>Static<i>" blocks. Read apart from the pilot (MCMechWarrior::LoadBrainParameters applies them), so a match
// can carry a map's computer units' orders under their pilots' new numbers (main/MCMatchComputerUnits.h).

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

class MCFitIniFile;

/// <summary>A brain memory cell's value: its cell, and an integer or a real (its alternative's index is its MemType).</summary>
struct MCBrainCell
{
    int32_t Cell = 0;
    std::variant<int32_t, float> Value;

    bool operator==(const MCBrainCell&) const = default;
};

/// <summary>
/// A brain static variable's value: its name, and an integer, a real, integers or reals (its alternative's index is its
/// Type).
/// </summary>
struct MCBrainStatic
{
    std::string Name;
    std::variant<int32_t, float, std::vector<int32_t>, std::vector<float>> Value;

    bool operator==(const MCBrainStatic&) const = default;
};

/// <summary>A pilot's orders: its brain's cells, then its statics, in the file's order.</summary>
struct MCBrainParameters
{
    std::vector<MCBrainCell> Cells;
    std::vector<MCBrainStatic> Statics;

    bool operator==(const MCBrainParameters&) const = default;
};

/// <summary>What <see cref="MCReadBrainParameters"/> read of a pilot's orders.</summary>
struct MCBrainParametersRead
{
    /// <summary>
    /// The cells and statics read, up to the first that failed (the original applied each as it read it); none where
    /// the file has no section for the pilot.
    /// </summary>
    std::optional<MCBrainParameters> Parameters;
    /// <summary>
    /// 0, or what stopped the reading: the FIT reader's error, 0x29a for a cell of an unknown MemType, 0x29b for a static
    /// of an unknown Type (the original's loadBrainParameters' results).
    /// </summary>
    int32_t Result = 0;
};

/// <summary>The orders of pilot <paramref name="warriorId"/> in brain parameter file <paramref name="brainFile"/>.</summary>
MCBrainParametersRead MCReadBrainParameters(MCFitIniFile& brainFile, int32_t warriorId);

/// <summary>
/// Port-only (Redux HD): <paramref name="parameters"/> as a brain parameter file's section for pilot
/// <paramref name="warriorId"/> (its blocks, each ended by a blank line; no FITini or FITend), as the map editor writes
/// them, which <see cref="MCReadBrainParameters"/> reads back the same: each value as the shortest text that reads back
/// as it, an array's a line each (the reader's lines and elements are short).
/// </summary>
std::string MCBrainParametersText(const MCBrainParameters& parameters, int32_t warriorId);
