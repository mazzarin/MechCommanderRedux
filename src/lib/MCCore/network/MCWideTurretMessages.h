#pragma once

// Port-only (Redux HD): the turret messages of a match whose map needs MCMatchFeature::ManyTurrets (its room packet's
// Needs), which number a turret in 16 bits where 1998's weapon fire numbers it in 6 (MCMultiPlayer::MaxTurrets1998).
// Each is cut into as many messages as it takes, none longer than a message carries (MCMultiPlayer::MaxWireMessage).
// Built and read here, apart from the game, so the tests take them apart.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/// <summary>Port-only (Redux HD): a turret's weapon fire: its roster index and its packed chunks.</summary>
struct MCTurretFire
{
    uint16_t Index = 0;
    std::vector<uint32_t> Chunks;

    bool operator==(const MCTurretFire&) const = default;
};

/// <summary>
/// Port-only (Redux HD): the wide turret update's messages (MCMPWideTurretUpdateMessage) for <paramref name="targets"/>,
/// each roster turret's byte as 1998's TurretUpdate has it, numbered from <paramref name="sequence"/> on.
/// </summary>
std::vector<std::vector<uint8_t>> MCWideTurretUpdates(uint16_t sequence, std::span<const uint8_t> targets);

/// <summary>Port-only (Redux HD): what a wide turret update says.</summary>
struct MCWideTurretUpdate
{
    uint16_t Sequence = 0;
    uint16_t First = 0;
    /// <summary>The byte of each turret from <see cref="First"/> on.</summary>
    std::span<const uint8_t> Targets;
};

/// <summary>Port-only (Redux HD): what <paramref name="message"/> says; none when shorter than its head.</summary>
std::optional<MCWideTurretUpdate> MCReadWideTurretUpdate(std::span<const uint8_t> message);

/// <summary>
/// Port-only (Redux HD): the wide turret weapon fire's messages (MCMPWideTurretFireMessage) for <paramref name="fire"/>;
/// a turret's chunks that don't fit a message go on in the next, under an entry of their own.
/// </summary>
std::vector<std::vector<uint8_t>> MCWideTurretFires(std::span<const MCTurretFire> fire);

/// <summary>
/// Port-only (Redux HD): each turret's fire <paramref name="message"/> says; none when it is shorter than its entries
/// say.
/// </summary>
std::optional<std::vector<MCTurretFire>> MCReadWideTurretFire(std::span<const uint8_t> message);
