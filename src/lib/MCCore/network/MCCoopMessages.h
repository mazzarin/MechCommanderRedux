#pragma once

// Port-only (Redux HD; the workspace's SPEC-coop.md, "The script"): co-op's messages, a co-op mission's host's to its
// guests. The effects message (MCMPMessageType::CoopEffects) carries the script's effects the host's game made
// (MCAblEffects), in the order made: its head (MCMPCoopEffectsMessage), then each effect's routine in 16 bits and the
// numbers it carries (MCAblEffects::Shape), 32 bits each, in as many messages as it takes. Built and read here, apart
// from the game, so the tests take them apart.

#include "abl/MCAblEffects.h"
#include "network/MCMultiPlayerMessages.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "Drift"): the bits of a message's header word (above the delivery
/// flags, unused by 1998's) that carry a co-op mission's instance number, counted round from 0: a message from a
/// mission before, late, doesn't name the one being played.
/// </summary>
inline constexpr int MCCoopMissionShift = 13;
inline constexpr uint16_t MCCoopMissionBits = 0x7;

/// <summary>Port-only (Redux HD): whether a co-op game's messages of <paramref name="type"/> carry the mission's instance.</summary>
bool MCCoopInMission(MCMPMessageType type);

/// <summary>Port-only (Redux HD): <paramref name="header"/> naming co-op mission <paramref name="mission"/>.</summary>
constexpr uint16_t MCCoopTagged(uint16_t header, uint16_t mission)
{
    return static_cast<uint16_t>((header & ~(MCCoopMissionBits << MCCoopMissionShift)) |
                                 ((mission & MCCoopMissionBits) << MCCoopMissionShift));
}

/// <summary>Port-only (Redux HD): the co-op mission <paramref name="header"/> names.</summary>
constexpr uint16_t MCCoopMissionOf(uint16_t header)
{
    return (header >> MCCoopMissionShift) & MCCoopMissionBits;
}

/// <summary>Port-only (Redux HD): the effects messages for <paramref name="effects"/>, each well formed (MCAblEffects).</summary>
std::vector<std::vector<uint8_t>> MCCoopEffectsMessages(std::span<const MCAblEffect> effects);

/// <summary>
/// Port-only (Redux HD): the effects <paramref name="message"/> carries; none when it is malformed (shorter than its
/// effects, an effect of a routine not made by MCAblEffects, or a real number not finite).
/// </summary>
std::optional<std::vector<MCAblEffect>> MCReadCoopEffects(std::span<const uint8_t> message);
