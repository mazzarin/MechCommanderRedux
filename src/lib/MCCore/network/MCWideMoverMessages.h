#pragma once

// Port-only (Redux HD): the mover messages of a match whose map needs MCMatchFeature::ManyUnits (its room packet's
// Needs), whose roster goes past the 24 movers 1998's messages number (MCMultiPlayer::MaxMovers1998) up to
// MCMultiPlayer::MaxMovers. The mover update goes in the wide mover update, cut into as many messages as it takes, none
// longer than a message carries (MCMultiPlayer::MaxWireMessage); the weapon fire and critical hit updates go in 1998's
// messages, a page of 24 movers to each, from the first mover each names; the start-scenario message carries the flags
// past its 24 after the mission's name. Built and read here, apart from the game, so the tests take them apart.

#include "network/MCMultiPlayerMessages.h"
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/// <summary>Port-only (Redux HD): what a mover update says of a mover, as 1998's MoverUpdate has it.</summary>
struct MCMoverState
{
    /// <summary>Its packed move chunk.</summary>
    uint32_t Move = 0;
    /// <summary>Its packed status chunk.</summary>
    uint32_t Status = 0;
    /// <summary>Its pilot's current order id.</summary>
    uint8_t Order = 0;

    bool operator==(const MCMoverState&) const = default;
};

/// <summary>
/// Port-only (Redux HD): the most movers a wide mover update's message holds: 9 bytes each after its 6-byte head (a
/// MoreUnits match's, 8), in the 512 bytes a message carries.
/// </summary>
inline constexpr size_t MCWideMoverUpdateCapacity = 56;

/// <summary>
/// Port-only (Redux HD): the wide mover update's messages (MCMPWideMoverUpdateMessage; with <paramref name="type"/>
/// MCMPMessageType::MoreUnitsMoverUpdate, a MoreUnits match's, MCMPMoreUnitsMoverUpdateMessage) for
/// <paramref name="movers"/>, each roster mover's state, numbered from <paramref name="sequence"/> on: as few as hold
/// them, split evenly.
/// </summary>
std::vector<std::vector<uint8_t>> MCWideMoverUpdates(uint16_t sequence, std::span<const MCMoverState> movers,
                                                     MCMPMessageType type = MCMPMessageType::WideMoverUpdate);

/// <summary>Port-only (Redux HD): what a wide mover update says.</summary>
struct MCWideMoverUpdate
{
    uint16_t Sequence = 0;
    /// <summary>The roster index of the first of <see cref="Movers"/>.</summary>
    int32_t First = 0;
    std::vector<MCMoverState> Movers;
};

/// <summary>
/// Port-only (Redux HD): what <paramref name="message"/>, a wide or MoreUnits mover update, says; none when it is
/// shorter than its head or its movers.
/// </summary>
std::optional<MCWideMoverUpdate> MCReadWideMoverUpdate(std::span<const uint8_t> message);

/// <summary>Port-only (Redux HD): a page of the roster a weapon fire or critical hit update names.</summary>
struct MCMoverPage
{
    int32_t First = 0;
    int32_t Count = 0;

    bool operator==(const MCMoverPage&) const = default;
};

/// <summary>
/// Port-only (Redux HD): the pages of a roster of <paramref name="numMovers"/> that the weapon fire and critical hit
/// updates send, a message to each: as many as 1998's messages count (MCMultiPlayer::MaxMovers1998) to a page, so a
/// roster of 24 or fewer (every match whose map doesn't need ManyUnits) is one page from 0, 1998's message.
/// </summary>
std::vector<MCMoverPage> MCMoverPages(int32_t numMovers);

/// <summary>
/// Port-only (Redux HD): the flag bytes a start-scenario <paramref name="message"/> carries for the movers past 1998's
/// 24, from the 25th on: whatever follows its mission name's end (none in a match whose roster is 24 or fewer).
/// </summary>
std::span<const uint8_t> MCStartFlagsPast1998(std::span<const uint8_t> message);
