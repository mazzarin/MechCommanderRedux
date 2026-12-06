#include "stdafx.h"
#include "network/MCCoopDrift.h"
#include "lib/MCFatal.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"

#include <algorithm>
#include <cmath>

// xxHash, header-only: its functions inline in this file alone.
#define XXH_INLINE_ALL
#include "xxhash.h"

namespace
{
    /// <summary>A game object's status (MCGameObject::Status) as the mover sets it.</summary>
    enum MoverStatus : int32_t
    {
        Normal = 0,
        Disabled = 1,
        Destroyed = 2,
        StartingUp = 3,
        ShuttingDown = 4,
        Shut = 5,
    };

    /// <summary>The cause a resend's disabling gives the pilot's alarm: none of the game's own.</summary>
    constexpr uint32_t ResentCause = 0;

    /// <summary>The status co-op compares for <paramref name="status"/>, a mover's.</summary>
    MCCoopStatus CoopStatusOf(int32_t status)
    {
        switch (status)
        {
            case Disabled:
                return MCCoopStatus::Disabled;
            case Destroyed:
                return MCCoopStatus::Destroyed;
            case ShuttingDown:
            case Shut:
                return MCCoopStatus::ShutDown;
            default:
                return MCCoopStatus::Running;
        }
    }

    /// <summary>Appends <paramref name="state"/> as a resend carries it (its index first).</summary>
    void AppendState(std::vector<uint8_t>& bytes, const MCCoopUnitState& state)
    {
        AppendLinkupMessage(bytes, state.Index);
        AppendLinkupMessage(bytes, state.Status);
        AppendLinkupMessage(bytes, state.Exists);
        AppendLinkupMessage(bytes, state.Awake);
        AppendLinkupMessage(bytes, state.Alignment);
        AppendLinkupMessage(bytes, state.PilotStatus);
        AppendLinkupMessage(bytes, static_cast<uint8_t>(state.DamageStates.size()));
        AppendLinkupMessage(bytes, static_cast<uint8_t>(state.Armor.size()));

        for (size_t i = 0; i < state.DamageStates.size(); i++)
        {
            AppendLinkupMessage(bytes, state.DamageStates[i]);
            AppendLinkupMessage(bytes, state.Internal[i]);
        }

        for (const float armor : state.Armor)
        {
            AppendLinkupMessage(bytes, armor);
        }
    }

    /// <summary>Reads a state at <paramref name="at"/>, moving past it; none when malformed.</summary>
    std::optional<MCCoopUnitState> ReadState(std::span<const uint8_t> bytes, size_t& at)
    {
        MCCoopUnitState state;
        const auto index = ReadNextLinkup<uint16_t>(bytes, at);
        const auto status = ReadNextLinkup<MCCoopStatus>(bytes, at);
        const auto exists = ReadNextLinkup<uint8_t>(bytes, at);
        const auto awake = ReadNextLinkup<uint8_t>(bytes, at);
        const auto alignment = ReadNextLinkup<int32_t>(bytes, at);
        const auto pilotStatus = ReadNextLinkup<int32_t>(bytes, at);
        const auto body = ReadNextLinkup<uint8_t>(bytes, at);
        const auto armor = ReadNextLinkup<uint8_t>(bytes, at);

        if (!index || !status || !exists || !awake || !alignment || !pilotStatus || !body || !armor ||
            *status > MCCoopStatus::Destroyed || *body > MCCoopMaxLocations || *armor > MCCoopMaxLocations)
        {
            return std::nullopt;
        }

        state = {.Index = *index,
                 .Status = *status,
                 .Exists = *exists,
                 .Awake = *awake,
                 .Alignment = *alignment,
                 .PilotStatus = *pilotStatus};

        for (uint8_t i = 0; i < *body; i++)
        {
            const auto damage = ReadNextLinkup<uint8_t>(bytes, at);
            const auto internal = ReadNextLinkup<float>(bytes, at);

            if (!damage || !internal || !std::isfinite(*internal))
            {
                return std::nullopt;
            }

            state.DamageStates.push_back(*damage);
            state.Internal.push_back(*internal);
        }

        for (uint8_t i = 0; i < *armor; i++)
        {
            const auto value = ReadNextLinkup<float>(bytes, at);

            if (!value || !std::isfinite(*value))
            {
                return std::nullopt;
            }

            state.Armor.push_back(*value);
        }

        return state;
    }

    /// <summary>
    /// Messages of a head <typeparamref name="Head"/> (made by <paramref name="head"/> from its first item's place and
    /// count), each holding as many of <paramref name="items"/> as fit a message (<paramref name="append"/> writing one);
    /// one with none for no items.
    /// </summary>
    template <typename Head, typename Item, typename MakeHead, typename Append>
    std::vector<std::vector<uint8_t>> Paged(std::span<const Item> items, MakeHead head, Append append)
    {
        std::vector<std::vector<uint8_t>> messages;
        size_t first = 0;

        do
        {
            std::vector<uint8_t> body;
            size_t count = 0;

            for (; first + count < items.size(); count++)
            {
                std::vector<uint8_t> item;
                append(item, items[first + count]);

                if (sizeof(Head) + body.size() + item.size() > MCMultiPlayer::MaxWireMessage)
                {
                    break;
                }

                body.insert(body.end(), item.begin(), item.end());
            }

            Assert(count > 0 || items.empty(), 0, " MCCoopDrift: an item longer than a message carries ");
            std::vector<uint8_t> bytes;
            AppendLinkupMessage(bytes, head(first, count));
            bytes.insert(bytes.end(), body.begin(), body.end());
            messages.push_back(std::move(bytes));
            first += count;
        } while (first < items.size());

        return messages;
    }
}

std::string MCCoopDescribe(const MCCoopUnitState& state)
{
    std::string text =
        std::format("unit {}: status {}, exists {}, awake {}, side {}, pilot {}; body", state.Index,
                    static_cast<int32_t>(state.Status), state.Exists, state.Awake, state.Alignment, state.PilotStatus);

    for (size_t i = 0; i < state.DamageStates.size(); i++)
    {
        text += std::format(" {}/{}", state.DamageStates[i], state.Internal[i]);
    }

    text += "; armor";

    for (const float armor : state.Armor)
    {
        text += std::format(" {}", armor);
    }

    return text;
}

uint32_t MCCoopUnitDigest(const MCCoopUnitState& state)
{
    MCCoopUnitState unindexed = state;
    unindexed.Index = 0;
    std::vector<uint8_t> bytes;
    AppendState(bytes, unindexed);
    return static_cast<uint32_t>(XXH3_64bits(bytes.data(), bytes.size()));
}

uint64_t MCCoopObjectivesDigest(std::span<const uint32_t> statuses, std::span<const uint32_t> types)
{
    std::vector<uint32_t> words(statuses.begin(), statuses.end());
    words.insert(words.end(), types.begin(), types.end());
    return XXH3_64bits(words.data(), words.size() * sizeof(uint32_t));
}

std::vector<std::vector<uint8_t>> MCCoopDigestMessages(uint64_t objectives, std::span<const uint32_t> units)
{
    return Paged<MCMPCoopDigestMessage>(
        units,
        [objectives](size_t first, size_t count)
        {
            MCMPCoopDigestMessage head;
            head.Header = PlainHeader(MCMPMessageType::CoopDigest);
            head.Objectives = objectives;
            head.First = static_cast<uint16_t>(first);
            head.Count = static_cast<uint16_t>(count);
            return head;
        },
        [](std::vector<uint8_t>& bytes, uint32_t digest) { AppendLinkupMessage(bytes, digest); });
}

std::optional<MCCoopDigest> MCReadCoopDigest(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPCoopDigestMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPCoopDigestMessage>(message);
    MCCoopDigest digest{.Objectives = head.Objectives, .First = head.First};
    size_t at = sizeof(MCMPCoopDigestMessage);

    for (uint16_t i = 0; i < head.Count; i++)
    {
        const std::optional<uint32_t> unit = ReadNextLinkup<uint32_t>(message, at);

        if (!unit.has_value())
        {
            return std::nullopt;
        }

        digest.Units.push_back(*unit);
    }

    return at == message.size() ? std::optional(digest) : std::nullopt;
}

std::vector<std::vector<uint8_t>> MCCoopDriftMessages(const MCCoopDriftReport& report)
{
    return Paged<MCMPCoopDriftMessage>(
        std::span(report.Units),
        [&report](size_t first, size_t count)
        {
            MCMPCoopDriftMessage head;
            head.Header = GuaranteedHeader(MCMPMessageType::CoopDrift);
            // The objectives ride the first message alone.
            head.Objectives = report.Objectives && first == 0 ? 1 : 0;
            head.Count = static_cast<uint16_t>(count);
            return head;
        },
        [](std::vector<uint8_t>& bytes, uint16_t index) { AppendLinkupMessage(bytes, index); });
}

std::optional<MCCoopDriftReport> MCReadCoopDrift(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPCoopDriftMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPCoopDriftMessage>(message);
    MCCoopDriftReport report{.Objectives = head.Objectives != 0};
    size_t at = sizeof(MCMPCoopDriftMessage);

    for (uint16_t i = 0; i < head.Count; i++)
    {
        const std::optional<uint16_t> index = ReadNextLinkup<uint16_t>(message, at);

        if (!index.has_value())
        {
            return std::nullopt;
        }

        report.Units.push_back(*index);
    }

    return at == message.size() ? std::optional(report) : std::nullopt;
}

std::vector<std::vector<uint8_t>> MCCoopUnitMessages(std::span<const MCCoopUnitState> units)
{
    return Paged<MCMPCoopUnitsMessage>(
        units,
        [](size_t, size_t count)
        {
            MCMPCoopUnitsMessage head;
            head.Header = GuaranteedHeader(MCMPMessageType::CoopUnits);
            head.Count = static_cast<uint16_t>(count);
            return head;
        },
        AppendState);
}

std::optional<std::vector<MCCoopUnitState>> MCReadCoopUnits(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPCoopUnitsMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPCoopUnitsMessage>(message);
    std::vector<MCCoopUnitState> units;
    size_t at = sizeof(MCMPCoopUnitsMessage);

    for (uint16_t i = 0; i < head.Count; i++)
    {
        std::optional<MCCoopUnitState> state = ReadState(message, at);

        if (!state.has_value())
        {
            return std::nullopt;
        }

        units.push_back(std::move(*state));
    }

    return at == message.size() ? std::optional(units) : std::nullopt;
}

MCCoopUnitState MCCoopStateOf(MCMover& mover, uint16_t index)
{
    MCCoopUnitState state{.Index = index,
                          .Status = CoopStatusOf(mover.Status),
                          .Exists = static_cast<uint8_t>(mover.GetExists() != 0),
                          .Awake = static_cast<uint8_t>(mover.GetAwake() != 0),
                          .Alignment = mover.GetAlignment()};

    if (const std::shared_ptr<MCMechWarrior> pilot = mover.GetPilot(); pilot != nullptr)
    {
        state.PilotStatus = pilot->Status;
    }

    for (const MCBodyLocation& location : mover.Body)
    {
        state.DamageStates.push_back(location.DamageState);
        state.Internal.push_back(location.CurInternalStructure);
    }

    for (const MCArmorLocation& location : mover.Armor)
    {
        state.Armor.push_back(location.CurArmor);
    }

    return state;
}

bool MCCoopSetState(MCMover& mover, const MCCoopUnitState& state)
{
    if (state.DamageStates.size() != mover.Body.size() || state.Internal.size() != mover.Body.size() ||
        state.Armor.size() != mover.Armor.size())
    {
        return false;
    }

    const MCCoopStatus status = CoopStatusOf(mover.Status);

    if (state.Status >= MCCoopStatus::Disabled && status < MCCoopStatus::Disabled)
    {
        mover.Disable(ResentCause);
    }
    else if (state.Status == MCCoopStatus::ShutDown && status == MCCoopStatus::Running)
    {
        mover.ShutDown();
    }
    else if (state.Status == MCCoopStatus::Running && status == MCCoopStatus::ShutDown)
    {
        mover.StartUp();
    }

    // Blown apart: as the mover's own disabling leaves a unit with none of its body left.
    if (state.Status == MCCoopStatus::Destroyed && mover.IsDisabled() != 0)
    {
        mover.Status = Destroyed;
    }

    mover.SetExists(state.Exists);
    mover.SetAwake(state.Awake);
    mover.SetAlignment(state.Alignment);

    if (const std::shared_ptr<MCMechWarrior> pilot = mover.GetPilot(); pilot != nullptr)
    {
        pilot->Status = state.PilotStatus;
    }

    for (size_t i = 0; i < mover.Body.size(); i++)
    {
        mover.Body[i].DamageState = state.DamageStates[i];
        mover.Body[i].CurInternalStructure = state.Internal[i];
    }

    for (size_t i = 0; i < mover.Armor.size(); i++)
    {
        mover.Armor[i].CurArmor = state.Armor[i];
    }

    return true;
}
