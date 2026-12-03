#include "stdafx.h"
#include "network/MCWideTurretMessages.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include <cstring>
#include <limits>

namespace
{
    constexpr size_t ChunkSize = sizeof(uint32_t);

    /// <summary>Appends <paramref name="value"/>'s bytes to <paramref name="bytes"/>.</summary>
    template <class T> void Append(std::vector<uint8_t>& bytes, const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const size_t at = bytes.size();
        bytes.resize(at + sizeof(T));
        std::memcpy(bytes.data() + at, &value, sizeof(T));
    }

    /// <summary>A wide turret weapon fire message being filled: its entries and their chunks.</summary>
    struct MCFirePage
    {
        std::vector<MCMPWideTurretFireEntry> Entries;
        std::vector<uint32_t> Chunks;

        /// <summary>The chunks another entry could bring and still fit a message.</summary>
        size_t ChunksFree() const
        {
            const size_t used = sizeof(MCMPWideTurretFireMessage) +
                                (Entries.size() + 1) * sizeof(MCMPWideTurretFireEntry) + Chunks.size() * ChunkSize;
            return used < MCMultiPlayer::MaxWireMessage ? (MCMultiPlayer::MaxWireMessage - used) / ChunkSize : 0;
        }

        std::vector<uint8_t> Message() const
        {
            MCMPWideTurretFireMessage head;
            head.Header = GuaranteedHeader(MCMPMessageType::WideTurretFire);
            head.Count = static_cast<uint16_t>(Entries.size());
            std::vector<uint8_t> bytes;
            Append(bytes, head);

            for (const MCMPWideTurretFireEntry& entry : Entries)
            {
                Append(bytes, entry);
            }

            for (const uint32_t chunk : Chunks)
            {
                Append(bytes, chunk);
            }

            return bytes;
        }
    };
}

std::vector<std::vector<uint8_t>> MCWideTurretUpdates(uint16_t sequence, std::span<const uint8_t> targets)
{
    constexpr size_t perMessage = MCMultiPlayer::MaxWireMessage - sizeof(MCMPWideTurretUpdateMessage);
    std::vector<std::vector<uint8_t>> messages;

    for (size_t first = 0; first < targets.size(); first += perMessage)
    {
        MCMPWideTurretUpdateMessage head;
        head.Header = PlainHeader(MCMPMessageType::WideTurretUpdate);
        head.Sequence = sequence++;
        head.First = static_cast<uint16_t>(first);
        std::vector<uint8_t> bytes;
        Append(bytes, head);
        const std::span<const uint8_t> these = targets.subspan(first, std::min(perMessage, targets.size() - first));
        bytes.insert(bytes.end(), these.begin(), these.end());
        messages.push_back(std::move(bytes));
    }

    return messages;
}

std::optional<MCWideTurretUpdate> MCReadWideTurretUpdate(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPWideTurretUpdateMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPWideTurretUpdateMessage>(message);
    return MCWideTurretUpdate{.Sequence = head.Sequence,
                              .First = head.First,
                              .Targets = message.subspan(sizeof(MCMPWideTurretUpdateMessage))};
}

std::vector<std::vector<uint8_t>> MCWideTurretFires(std::span<const MCTurretFire> fire)
{
    std::vector<std::vector<uint8_t>> messages;
    MCFirePage page;

    for (const MCTurretFire& turret : fire)
    {
        std::span<const uint32_t> left = turret.Chunks;

        while (!left.empty())
        {
            const size_t fits = std::min<size_t>(page.ChunksFree(), std::numeric_limits<uint8_t>::max());

            if (fits == 0)
            {
                messages.push_back(page.Message());
                page = {};
                continue;
            }

            const std::span<const uint32_t> these = left.first(std::min(fits, left.size()));
            page.Entries.push_back({.Index = turret.Index, .Chunks = static_cast<uint8_t>(these.size())});
            page.Chunks.insert(page.Chunks.end(), these.begin(), these.end());
            left = left.subspan(these.size());
        }
    }

    if (!page.Entries.empty())
    {
        messages.push_back(page.Message());
    }

    return messages;
}

std::optional<std::vector<MCTurretFire>> MCReadWideTurretFire(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPWideTurretFireMessage))
    {
        return std::nullopt;
    }

    const size_t count = ReadLinkupMessage<MCMPWideTurretFireMessage>(message).Count;
    const size_t entriesEnd = sizeof(MCMPWideTurretFireMessage) + count * sizeof(MCMPWideTurretFireEntry);

    if (message.size() < entriesEnd)
    {
        return std::nullopt;
    }

    std::vector<MCTurretFire> fire;
    size_t chunkAt = entriesEnd;

    for (size_t i = 0; i < count; ++i)
    {
        const auto entry = ReadLinkupMessage<MCMPWideTurretFireEntry>(
            message.subspan(sizeof(MCMPWideTurretFireMessage) + i * sizeof(MCMPWideTurretFireEntry)));

        if (message.size() < chunkAt + entry.Chunks * ChunkSize)
        {
            return std::nullopt;
        }

        MCTurretFire turret{.Index = entry.Index};

        for (size_t chunk = 0; chunk < entry.Chunks; ++chunk, chunkAt += ChunkSize)
        {
            turret.Chunks.push_back(ReadLinkupMessage<uint32_t>(message.subspan(chunkAt)));
        }

        fire.push_back(std::move(turret));
    }

    return fire;
}
