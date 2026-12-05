#include "stdafx.h"
#include "network/MCWideTurretMessages.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include "network/MCMoreUnitsMessages.h"
#include "lib/MCFatal.h"
#include <climits>
#include <cstring>
#include <limits>

namespace
{
    /// <summary>A fire message being filled: its entries and their chunks.</summary>
    struct MCFirePage
    {
        MCMPMessageType Type = MCMPMessageType::WideTurretFire;
        size_t ChunkBytes = sizeof(uint32_t);
        std::vector<MCMPWideTurretFireEntry> Entries;
        std::vector<uint64_t> Chunks;

        /// <summary>The chunks another entry could bring and still fit a message.</summary>
        size_t ChunksFree() const
        {
            const size_t used = sizeof(MCMPWideTurretFireMessage) +
                                (Entries.size() + 1) * sizeof(MCMPWideTurretFireEntry) + Chunks.size() * ChunkBytes;
            return used < MCMultiPlayer::MaxWireMessage ? (MCMultiPlayer::MaxWireMessage - used) / ChunkBytes : 0;
        }

        std::vector<uint8_t> Message() const
        {
            MCMPWideTurretFireMessage head;
            head.Header = GuaranteedHeader(Type);
            head.Count = static_cast<uint16_t>(Entries.size());
            std::vector<uint8_t> bytes;
            AppendLinkupMessage(bytes, head);

            for (const MCMPWideTurretFireEntry& entry : Entries)
            {
                AppendLinkupMessage(bytes, entry);
            }

            // Each chunk's low bytes, little-endian: its word, then (a MoreUnits match's) its index's rest.
            for (const uint64_t chunk : Chunks)
            {
                Assert(ChunkBytes == sizeof(uint64_t) || chunk >> (ChunkBytes * CHAR_BIT) == 0,
                       static_cast<int32_t>(Type), " MCFireMessages: a chunk wider than its message's ");
                const size_t at = bytes.size();
                bytes.resize(at + ChunkBytes);
                std::memcpy(bytes.data() + at, &chunk, ChunkBytes);
            }

            return bytes;
        }
    };
}

size_t MCFireChunkBytes(MCMPMessageType type)
{
    switch (type)
    {
        case MCMPMessageType::WideTurretFire:
            return sizeof(uint32_t);
        case MCMPMessageType::MoreUnitsMoverFire:
        case MCMPMessageType::MoreUnitsTurretFire:
            return MCMoreUnitsChunkBytes;
        default:
            return 0;
    }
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
        AppendLinkupMessage(bytes, head);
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

std::vector<std::vector<uint8_t>> MCFireMessages(MCMPMessageType type, std::span<const MCUnitFire> fire)
{
    std::vector<std::vector<uint8_t>> messages;
    const MCFirePage empty{.Type = type, .ChunkBytes = MCFireChunkBytes(type)};
    Assert(empty.ChunkBytes != 0, static_cast<int32_t>(type), " MCFireMessages: not a fire message's type ");
    MCFirePage page = empty;

    for (const MCUnitFire& unit : fire)
    {
        std::span<const uint64_t> left = unit.Chunks;

        while (!left.empty())
        {
            const size_t fits = std::min<size_t>(page.ChunksFree(), std::numeric_limits<uint8_t>::max());

            if (fits == 0)
            {
                messages.push_back(page.Message());
                page = empty;
                continue;
            }

            const std::span<const uint64_t> these = left.first(std::min(fits, left.size()));
            page.Entries.push_back({.Index = unit.Index, .Chunks = static_cast<uint8_t>(these.size())});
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

std::optional<std::vector<MCUnitFire>> MCReadFireMessage(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPWideTurretFireMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPWideTurretFireMessage>(message);
    const size_t chunkBytes = MCFireChunkBytes(static_cast<MCMPMessageType>(head.Header & FIMSG_TYPE_MASK));
    const size_t entriesEnd = sizeof(MCMPWideTurretFireMessage) + head.Count * sizeof(MCMPWideTurretFireEntry);

    if (chunkBytes == 0 || message.size() < entriesEnd)
    {
        return std::nullopt;
    }

    std::vector<MCUnitFire> fire;
    size_t chunkAt = entriesEnd;

    for (size_t i = 0; i < head.Count; ++i)
    {
        const auto entry = ReadLinkupMessage<MCMPWideTurretFireEntry>(
            message.subspan(sizeof(MCMPWideTurretFireMessage) + i * sizeof(MCMPWideTurretFireEntry)));

        if (message.size() < chunkAt + entry.Chunks * chunkBytes)
        {
            return std::nullopt;
        }

        MCUnitFire unit{.Index = entry.Index};

        for (size_t chunk = 0; chunk < entry.Chunks; ++chunk, chunkAt += chunkBytes)
        {
            uint64_t packed = 0;
            std::memcpy(&packed, message.data() + chunkAt, chunkBytes);
            unit.Chunks.push_back(packed);
        }

        fire.push_back(std::move(unit));
    }

    return fire;
}
