#include "stdafx.h"
#include "network/MCMoreUnitsMessages.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include <cstring>

namespace
{
    /// <summary>The turrets a MoreUnits turret update's message holds: a 16-bit target each after its head.</summary>
    constexpr size_t TurretsPerMessage =
        (MCMultiPlayer::MaxWireMessage - sizeof(MCMPWideTurretUpdateMessage)) / sizeof(uint16_t);

    /// <summary>A MoreUnits critical hits message being filled: its entries and their bytes.</summary>
    struct MCCriticalHitsPage
    {
        std::vector<MCMPMoreUnitsCriticalHitsEntry> Entries;
        std::vector<uint8_t> Bytes;

        /// <summary>Whether <paramref name="mover"/> fits the message as well.</summary>
        bool Fits(const MCUnitCriticalHits& mover) const
        {
            return sizeof(MCMPMoreUnitsCriticalHitsMessage) +
                       (Entries.size() + 1) * sizeof(MCMPMoreUnitsCriticalHitsEntry) + Bytes.size() +
                       mover.CriticalHits.size() + mover.Radio.size() <=
                   MCMultiPlayer::MaxWireMessage;
        }

        std::vector<uint8_t> Message() const
        {
            MCMPMoreUnitsCriticalHitsMessage head;
            head.Header = GuaranteedHeader(MCMPMessageType::MoreUnitsCriticalHits);
            head.Count = static_cast<uint16_t>(Entries.size());
            std::vector<uint8_t> bytes;
            AppendLinkupMessage(bytes, head);

            for (const MCMPMoreUnitsCriticalHitsEntry& entry : Entries)
            {
                AppendLinkupMessage(bytes, entry);
            }

            bytes.insert(bytes.end(), Bytes.begin(), Bytes.end());
            return bytes;
        }
    };
}

std::vector<std::vector<uint8_t>> MCMoreUnitsTurretUpdates(uint16_t sequence, std::span<const uint16_t> targets)
{
    std::vector<std::vector<uint8_t>> messages;

    for (size_t first = 0; first < targets.size(); first += TurretsPerMessage)
    {
        const MCMPWideTurretUpdateMessage head{.Header = PlainHeader(MCMPMessageType::MoreUnitsTurretUpdate),
                                               .Sequence = sequence++,
                                               .First = static_cast<uint16_t>(first)};
        std::vector<uint8_t> bytes;
        AppendLinkupMessage(bytes, head);

        for (const uint16_t target : targets.subspan(first, std::min(TurretsPerMessage, targets.size() - first)))
        {
            AppendLinkupMessage(bytes, target);
        }

        messages.push_back(std::move(bytes));
    }

    return messages;
}

std::optional<MCMoreUnitsTurretUpdate> MCReadMoreUnitsTurretUpdate(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPWideTurretUpdateMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPWideTurretUpdateMessage>(message);
    MCMoreUnitsTurretUpdate update{.Sequence = head.Sequence, .First = head.First};
    const std::span<const uint8_t> targets = message.subspan(sizeof(MCMPWideTurretUpdateMessage));

    // A last odd byte is no turret's.
    for (size_t at = 0; at + sizeof(uint16_t) <= targets.size(); at += sizeof(uint16_t))
    {
        update.Targets.push_back(ReadLinkupMessage<uint16_t>(targets.subspan(at)));
    }

    return update;
}

std::vector<std::vector<uint8_t>> MCMoreUnitsCriticalHitMessages(std::span<const MCUnitCriticalHits> movers)
{
    std::vector<std::vector<uint8_t>> messages;
    MCCriticalHitsPage page;

    for (const MCUnitCriticalHits& mover : movers)
    {
        if (!page.Fits(mover))
        {
            messages.push_back(page.Message());
            page = {};
        }

        page.Entries.push_back({.Index = mover.Index,
                                .CriticalHits = static_cast<uint8_t>(mover.CriticalHits.size()),
                                .Radio = static_cast<uint8_t>(mover.Radio.size())});
        page.Bytes.insert(page.Bytes.end(), mover.CriticalHits.begin(), mover.CriticalHits.end());
        page.Bytes.insert(page.Bytes.end(), mover.Radio.begin(), mover.Radio.end());
    }

    if (!page.Entries.empty())
    {
        messages.push_back(page.Message());
    }

    return messages;
}

std::optional<std::vector<MCUnitCriticalHits>> MCReadMoreUnitsCriticalHits(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPMoreUnitsCriticalHitsMessage))
    {
        return std::nullopt;
    }

    const size_t count = ReadLinkupMessage<MCMPMoreUnitsCriticalHitsMessage>(message).Count;
    const size_t entriesEnd = sizeof(MCMPMoreUnitsCriticalHitsMessage) + count * sizeof(MCMPMoreUnitsCriticalHitsEntry);

    if (message.size() < entriesEnd)
    {
        return std::nullopt;
    }

    std::vector<MCUnitCriticalHits> movers;
    size_t byteAt = entriesEnd;

    for (size_t i = 0; i < count; ++i)
    {
        const auto entry = ReadLinkupMessage<MCMPMoreUnitsCriticalHitsEntry>(
            message.subspan(sizeof(MCMPMoreUnitsCriticalHitsMessage) + i * sizeof(MCMPMoreUnitsCriticalHitsEntry)));
        const size_t bytes = size_t{entry.CriticalHits} + entry.Radio;

        if (message.size() < byteAt + bytes)
        {
            return std::nullopt;
        }

        const std::span<const uint8_t> hits = message.subspan(byteAt, entry.CriticalHits);
        const std::span<const uint8_t> radio = message.subspan(byteAt + entry.CriticalHits, entry.Radio);
        movers.push_back({.Index = entry.Index,
                          .CriticalHits = std::vector<uint8_t>(hits.begin(), hits.end()),
                          .Radio = std::vector<uint8_t>(radio.begin(), radio.end())});
        byteAt += bytes;
    }

    return movers;
}
