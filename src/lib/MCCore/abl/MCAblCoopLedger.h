#pragma once

// Port-only (Redux HD; the workspace's SPEC-coop.md, "The script"): co-op's ledger of the script routines. In co-op the
// mission script runs on the host's game alone, and its effects on the world go to every guest; so every routine a
// campaign's scripts call (its mission script, the libraries it loads and its units' brains) is sorted here as a read,
// an effect sent to the guests, or the host's alone, and each effect names what carries it: one of 1998's messages
// where it already rides one, or co-op's own effects message. A mission whose scripts call a routine not sorted can't be
// played in co-op (MCCoopUnsortedRoutines). Only the standard library and the ABL keys: mc_tests reads it on every
// platform.

#include "abl/MCAblSymbol.h"

#include <span>
#include <vector>

/// <summary>Port-only (Redux HD): how a script routine plays in co-op, the script running on the host's game alone.</summary>
enum class MCCoopSort : uint8_t
{
    /// <summary>Not judged yet: a mission whose scripts call it can't be played in co-op.</summary>
    Unsorted,
    /// <summary>
    /// Reads the world, the mission's state or the script's own values (selects included), changing nothing a guest
    /// sees: the host's game, which decides the world, reads its own.
    /// </summary>
    Read,
    /// <summary>Changes what every game shows: the host's game sends it to every guest (<see cref="MCCoopCarrier"/>).</summary>
    Effect,
    /// <summary>
    /// Acts on what the host's game alone keeps or decides: the script's own timers, values and log, its dice, and the
    /// orders and brains of the units the host runs, whose results reach the guests by the match's own messages.
    /// </summary>
    Host,
};

/// <summary>Port-only (Redux HD): what takes a routine's effect, or its result, to the guests.</summary>
enum class MCCoopCarrier : uint8_t
{
    /// <summary>Nothing: a read, or the host's alone with nothing for a guest.</summary>
    None,
    /// <summary>1998's weapon hits (WeaponHitUpdate), which a hit the server applies goes out in.</summary>
    WeaponHits,
    /// <summary>1998's world-state artillery chunk (MCWorldStateChunk::Artillery), a strike from the server.</summary>
    ArtilleryChunk,
    /// <summary>1998's world-state script message chunk (MCWorldStateChunk::MissionScriptMessage).</summary>
    ScriptMessageChunk,
    /// <summary>1998's radio lines, beside each mover's critical hits (MoverCriticalHitUpdate, MoreUnitsCriticalHits).</summary>
    RadioLines,
    /// <summary>The match's unit updates: each unit's moves, power, target and fire, as the server runs it.</summary>
    UnitUpdates,
    /// <summary>
    /// Co-op's own: a chunk of the co-op effects message (MCMPMessageType::CoopEffects): the routine and the
    /// arguments it acted on, which each guest's game acts on in turn.
    /// </summary>
    CoopEffect,
};

/// <summary>Port-only (Redux HD): a routine's line in co-op's ledger.</summary>
struct MCCoopLedgerEntry
{
    MCCoopSort Sort = MCCoopSort::Unsorted;
    MCCoopCarrier Carrier = MCCoopCarrier::None;

    bool operator==(const MCCoopLedgerEntry&) const = default;
};

/// <summary>Port-only (Redux HD): routine <paramref name="key"/>'s line in co-op's ledger (unsorted for none).</summary>
MCCoopLedgerEntry MCCoopLedger(MCAblRoutineKey key);

/// <summary>
/// Port-only (Redux HD): the routines among <paramref name="called"/> that co-op's ledger hasn't sorted, each once, in
/// their order there: none, and the mission can be played in co-op.
/// </summary>
std::vector<MCAblRoutineKey> MCCoopUnsortedRoutines(std::span<const MCAblRoutineKey> called);
