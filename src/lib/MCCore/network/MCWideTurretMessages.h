#pragma once

// Port-only (Redux HD): the turret messages of a match whose map needs MCMatchFeature::ManyTurrets (its room packet's
// Needs), which number a turret in 16 bits where 1998's weapon fire numbers it in 6 (MCMultiPlayer::MaxTurrets1998),
// and the fire messages' layout, which a MoreUnits match's movers and turrets share (network/MCMoreUnitsMessages.h).
// Each is cut into as many messages as it takes, none longer than a message carries (MCMultiPlayer::MaxWireMessage).
// Built and read here, apart from the game, so the tests take them apart.

#include "network/MCMultiPlayerMessages.h"
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/// <summary>
/// Port-only (Redux HD): a turret's or mover's weapon fire: its roster index and its packed chunks
/// (MCWeaponFireChunk::Data).
/// </summary>
struct MCUnitFire
{
    uint16_t Index = 0;
    std::vector<uint64_t> Chunks;

    bool operator==(const MCUnitFire&) const = default;
};

/// <summary>
/// Port-only (Redux HD): the bytes a weapon fire chunk takes in a fire message of <paramref name="type"/>: a word in the
/// wide turret weapon fire (MCMPMessageType::WideTurretFire, whose roster numbers its movers in a word's six bits),
/// MCMoreUnitsChunkBytes in a MoreUnits match's (MoreUnitsMoverFire, MoreUnitsTurretFire); none for another type.
/// </summary>
size_t MCFireChunkBytes(MCMPMessageType type);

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
/// Port-only (Redux HD): the fire messages of <paramref name="type"/> (MCMPWideTurretFireMessage's layout, each chunk in
/// <see cref="MCFireChunkBytes"/>) for <paramref name="fire"/>; a turret's or mover's chunks that don't fit a message go
/// on in the next, under an entry of their own.
/// </summary>
std::vector<std::vector<uint8_t>> MCFireMessages(MCMPMessageType type, std::span<const MCUnitFire> fire);

/// <summary>
/// Port-only (Redux HD): each turret's or mover's fire a fire <paramref name="message"/> says (its type's chunks,
/// <see cref="MCFireChunkBytes"/>); none when it is shorter than its entries say, or isn't a fire message.
/// </summary>
std::optional<std::vector<MCUnitFire>> MCReadFireMessage(std::span<const uint8_t> message);
