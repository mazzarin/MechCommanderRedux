#pragma once

// Port-only (Redux HD; the workspace's SPEC-coop.md, "The script"): the changes script routines make to what every game
// shows, apart from the reading of their arguments. Each such routine works its values out and makes its effect here.
// In co-op the mission's script and the units' brains run on the host's game alone: it keeps each effect it makes for
// its guests (co-op's effects message, network/MCCoopMessages.h), whose games make the same. The routines made here are
// the ones co-op's ledger sends so (MCCoopCarrier::CoopEffect, abl/MCAblCoopLedger.h).

#include "abl/MCAblSymbol.h"

#include <cstdint>
#include <optional>
#include <vector>

/// <summary>Port-only (Redux HD): a script routine's change to the world, with the values it acted on.</summary>
struct MCAblEffect
{
    MCAblRoutineKey Routine{};
    /// <summary>
    /// Its whole numbers in the routine's order: units, groups and buildings by the script's numbers (its own unit's
    /// worked out), objectives, sides, sounds and flags.
    /// </summary>
    std::vector<int32_t> Integers;
    /// <summary>Its real numbers in the routine's order: a time, a place, a radius, a speed.</summary>
    std::vector<float> Reals;

    bool operator==(const MCAblEffect&) const = default;
};

/// <summary>Port-only (Redux HD): how many whole and real numbers a routine's effect carries.</summary>
struct MCAblEffectShape
{
    uint8_t Integers = 0;
    uint8_t Reals = 0;
};

namespace MCAblEffects
{
    /// <summary>The numbers an effect of <paramref name="routine"/> carries; none for a routine whose effect isn't made here.</summary>
    std::optional<MCAblEffectShape> Shape(MCAblRoutineKey routine);

    /// <summary>Whether <paramref name="effect"/> is of a routine made here, with the numbers that routine's carries.</summary>
    bool WellFormed(const MCAblEffect& effect);

    /// <summary>Makes <paramref name="effect"/> on this game: what its routine answers the script.</summary>
    int32_t Apply(const MCAblEffect& effect);

    /// <summary>
    /// Makes <paramref name="effect"/>, a routine's own, keeping it for the guests on a co-op host's game: what the routine
    /// answers the script.
    /// </summary>
    int32_t Make(const MCAblEffect& effect);

    /// <summary>Keeps <paramref name="effect"/> for the guests without making it again here: a co-op host's resend.</summary>
    void Keep(const MCAblEffect& effect);

    /// <summary>The effects kept for the guests since the last take, in the order made; none kept after.</summary>
    std::vector<MCAblEffect> TakeKept();

    /// <summary>Forgets the effects kept: a mission's start, none of the last mission's sent in it.</summary>
    void ForgetKept();
}
