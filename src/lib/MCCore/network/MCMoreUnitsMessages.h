#pragma once

// Port-only (Redux HD): the messages of a match whose map needs MCMatchFeature::MoreUnits (its room packet's Needs),
// whose roster goes past ManyUnits' 64 movers (MCMultiPlayer::MaxManyMovers) up to MCMultiPlayer::MaxMovers. Each names a
// unit in 16 bits:
// - the mover update: the wide mover update with a 16-bit first mover and count (MCWideMoverUpdates of
//   MCMPMessageType::MoreUnitsMoverUpdate, network/MCWideMoverMessages.h);
// - the weapon fire of movers and turrets: the wide turret weapon fire's layout, a chunk taking MCMoreUnitsChunkBytes
//   (MCFireMessages of MoreUnitsMoverFire and MoreUnitsTurretFire, network/MCWideTurretMessages.h);
// - the critical hits and radio lines, and the turrets' targets, here.
// Each is cut into as many messages as it takes, none longer than a message carries (MCMultiPlayer::MaxWireMessage).
// A weapon hit names its mover in the ten bits its word gives (object/MCWeaponHitChunk.cpp), a status, an order and a
// pilot's kill in 16 at their words' tops, so their messages are 1998's. Built and read here, apart from the game, so
// the tests take them apart.

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/// <summary>
/// Port-only (Redux HD): the bytes a weapon fire chunk takes in a MoreUnits match's fire messages: its word, then the
/// 16 bits above it, where a shot at a mover keeps its roster index's bits from the seventh on (MCWeaponFireChunk::Data).
/// </summary>
inline constexpr size_t MCMoreUnitsChunkBytes = sizeof(uint32_t) + sizeof(uint16_t);

/// <summary>Port-only (Redux HD): a turret's target in a MoreUnits turret update when it has none.</summary>
inline constexpr uint16_t MCMoreUnitsNoTarget = 0xffff;

/// <summary>
/// Port-only (Redux HD): the MoreUnits turret update's messages (MCMPMessageType::MoreUnitsTurretUpdate) for
/// <paramref name="targets"/>, each roster turret's target (a mover's roster index, or <see cref="MCMoreUnitsNoTarget"/>),
/// numbered from <paramref name="sequence"/> on.
/// </summary>
std::vector<std::vector<uint8_t>> MCMoreUnitsTurretUpdates(uint16_t sequence, std::span<const uint16_t> targets);

/// <summary>Port-only (Redux HD): what a MoreUnits turret update says.</summary>
struct MCMoreUnitsTurretUpdate
{
    uint16_t Sequence = 0;
    uint16_t First = 0;
    /// <summary>The target of each turret from <see cref="First"/> on.</summary>
    std::vector<uint16_t> Targets;
};

/// <summary>Port-only (Redux HD): what <paramref name="message"/> says; none when shorter than its head.</summary>
std::optional<MCMoreUnitsTurretUpdate> MCReadMoreUnitsTurretUpdate(std::span<const uint8_t> message);

/// <summary>
/// Port-only (Redux HD): a mover's critical hits and radio lines, as 1998's critical hit update carries them, and its
/// roster index.
/// </summary>
struct MCUnitCriticalHits
{
    uint16_t Index = 0;
    std::vector<uint8_t> CriticalHits;
    std::vector<uint8_t> Radio;

    bool operator==(const MCUnitCriticalHits&) const = default;
};

/// <summary>
/// Port-only (Redux HD): the MoreUnits critical hits' messages (MCMPMessageType::MoreUnitsCriticalHits) for
/// <paramref name="movers"/>, each mover whole in one message (its bytes are at most 1998's 128 and 7), as many to a
/// message as fit.
/// </summary>
std::vector<std::vector<uint8_t>> MCMoreUnitsCriticalHitMessages(std::span<const MCUnitCriticalHits> movers);

/// <summary>
/// Port-only (Redux HD): each mover's critical hits and radio lines <paramref name="message"/> says; none when it is
/// shorter than its entries say.
/// </summary>
std::optional<std::vector<MCUnitCriticalHits>> MCReadMoreUnitsCriticalHits(std::span<const uint8_t> message);
