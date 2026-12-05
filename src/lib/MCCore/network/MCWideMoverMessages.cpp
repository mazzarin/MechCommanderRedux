#include "stdafx.h"
#include "network/MCWideMoverMessages.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include <cstring>

namespace
{
    constexpr size_t ChunkSize = sizeof(uint32_t);
    /// <summary>A mover's bytes in a mover update: its move chunk, its status chunk, its pilot's order id.</summary>
    constexpr size_t MoverSize = 2 * ChunkSize + sizeof(uint8_t);

    static_assert(MCWideMoverUpdateCapacity ==
                  (MCMultiPlayer::MaxWireMessage - sizeof(MCMPWideMoverUpdateMessage)) / MoverSize);
    static_assert(MCWideMoverUpdateCapacity ==
                  (MCMultiPlayer::MaxWireMessage - sizeof(MCMPMoreUnitsMoverUpdateMessage)) / MoverSize);
    // A wide mover update's first mover and count are bytes; a MoreUnits one's, 16 bits.
    static_assert(MCMultiPlayer::MaxManyMovers <= 0x100 && MCWideMoverUpdateCapacity <= 0xff);
    static_assert(MCMultiPlayer::MaxMovers <= 0x10000);

    /// <summary>A mover update's head of <paramref name="type"/>, as the message's first bytes.</summary>
    std::vector<uint8_t> MoverUpdateHead(MCMPMessageType type, uint16_t sequence, size_t first, size_t count)
    {
        std::vector<uint8_t> bytes;

        if (type == MCMPMessageType::MoreUnitsMoverUpdate)
        {
            const MCMPMoreUnitsMoverUpdateMessage head{.Header = PlainHeader(type),
                                                       .Sequence = sequence,
                                                       .First = static_cast<uint16_t>(first),
                                                       .Count = static_cast<uint16_t>(count)};
            AppendLinkupMessage(bytes, head);
            return bytes;
        }

        const MCMPWideMoverUpdateMessage head{.Header = PlainHeader(type),
                                              .Sequence = sequence,
                                              .First = static_cast<uint8_t>(first),
                                              .Count = static_cast<uint8_t>(count)};
        AppendLinkupMessage(bytes, head);
        return bytes;
    }

    /// <summary>The <typeparamref name="T"/> at <paramref name="offset"/> of <paramref name="bytes"/>.</summary>
    template <class T> T At(std::span<const uint8_t> bytes, size_t offset)
    {
        T value;
        std::memcpy(&value, bytes.data() + offset, sizeof(T));
        return value;
    }
}

std::vector<std::vector<uint8_t>> MCWideMoverUpdates(uint16_t sequence, std::span<const MCMoverState> movers,
                                                     MCMPMessageType type)
{
    std::vector<std::vector<uint8_t>> messages;

    if (movers.empty())
    {
        return messages;
    }

    // As few messages as hold them, as many movers in each as the others hold or one more.
    const size_t count = (movers.size() + MCWideMoverUpdateCapacity - 1) / MCWideMoverUpdateCapacity;
    const size_t perMessage = (movers.size() + count - 1) / count;

    for (size_t first = 0; first < movers.size(); first += perMessage)
    {
        const std::span<const MCMoverState> these = movers.subspan(first, std::min(perMessage, movers.size() - first));
        std::vector<uint8_t> bytes = MoverUpdateHead(type, sequence++, first, these.size());
        bytes.reserve(bytes.size() + these.size() * MoverSize);

        for (const MCMoverState& mover : these)
        {
            AppendLinkupMessage(bytes, mover.Move);
        }

        for (const MCMoverState& mover : these)
        {
            AppendLinkupMessage(bytes, mover.Status);
        }

        for (const MCMoverState& mover : these)
        {
            bytes.push_back(mover.Order);
        }

        messages.push_back(std::move(bytes));
    }

    return messages;
}

std::optional<MCWideMoverUpdate> MCReadWideMoverUpdate(std::span<const uint8_t> message)
{
    // The head: a MoreUnits match's names its movers in 16 bits, a ManyUnits match's in a byte.
    const bool moreUnits =
        message.size() >= sizeof(uint16_t) &&
        (LinkupHeaderOf(message) & FIMSG_TYPE_MASK) == static_cast<uint16_t>(MCMPMessageType::MoreUnitsMoverUpdate);
    const size_t headSize = moreUnits ? sizeof(MCMPMoreUnitsMoverUpdateMessage) : sizeof(MCMPWideMoverUpdateMessage);

    if (message.size() < headSize)
    {
        return std::nullopt;
    }

    MCWideMoverUpdate update;
    size_t count = 0;

    if (moreUnits)
    {
        const auto head = ReadLinkupMessage<MCMPMoreUnitsMoverUpdateMessage>(message);
        update.Sequence = head.Sequence;
        update.First = head.First;
        count = head.Count;
    }
    else
    {
        const auto head = ReadLinkupMessage<MCMPWideMoverUpdateMessage>(message);
        update.Sequence = head.Sequence;
        update.First = head.First;
        count = head.Count;
    }

    if (message.size() < headSize + count * MoverSize)
    {
        return std::nullopt;
    }

    update.Movers.resize(count);
    const size_t statusOffset = headSize + count * ChunkSize;
    const size_t orderOffset = statusOffset + count * ChunkSize;

    for (size_t i = 0; i < count; i++)
    {
        MCMoverState& mover = update.Movers[i];
        mover.Move = At<uint32_t>(message, headSize + i * ChunkSize);
        mover.Status = At<uint32_t>(message, statusOffset + i * ChunkSize);
        mover.Order = message[orderOffset + i];
    }

    return update;
}

std::vector<MCMoverPage> MCMoverPages(int32_t numMovers)
{
    std::vector<MCMoverPage> pages;

    for (int32_t first = 0; first < numMovers; first += MCMultiPlayer::MaxMovers1998)
    {
        pages.push_back({.First = first, .Count = std::min(MCMultiPlayer::MaxMovers1998, numMovers - first)});
    }

    return pages;
}

std::span<const uint8_t> MCStartFlagsPast1998(std::span<const uint8_t> message)
{
    const size_t nameOffset = sizeof(MCMPStartScenarioMessage);
    const size_t flagsOffset = nameOffset + MessageText(message, nameOffset).size() + 1;
    return flagsOffset < message.size() ? message.subspan(flagsOffset) : std::span<const uint8_t>();
}
