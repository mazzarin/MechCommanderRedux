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
    // A message's first mover and count are bytes.
    static_assert(MCMultiPlayer::MaxMovers <= 0x100 && MCWideMoverUpdateCapacity <= 0xff);

    /// <summary>Appends <paramref name="value"/>'s bytes to <paramref name="bytes"/>.</summary>
    template <class T> void Append(std::vector<uint8_t>& bytes, const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>);
        const size_t at = bytes.size();
        bytes.resize(at + sizeof(T));
        std::memcpy(bytes.data() + at, &value, sizeof(T));
    }

    /// <summary>The <typeparamref name="T"/> at <paramref name="offset"/> of <paramref name="bytes"/>.</summary>
    template <class T> T At(std::span<const uint8_t> bytes, size_t offset)
    {
        T value;
        std::memcpy(&value, bytes.data() + offset, sizeof(T));
        return value;
    }
}

std::vector<std::vector<uint8_t>> MCWideMoverUpdates(uint16_t sequence, std::span<const MCMoverState> movers)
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
        MCMPWideMoverUpdateMessage head;
        head.Header = PlainHeader(MCMPMessageType::WideMoverUpdate);
        head.Sequence = sequence++;
        head.First = static_cast<uint8_t>(first);
        head.Count = static_cast<uint8_t>(these.size());
        std::vector<uint8_t> bytes;
        bytes.reserve(sizeof(head) + these.size() * MoverSize);
        Append(bytes, head);

        for (const MCMoverState& mover : these)
        {
            Append(bytes, mover.Move);
        }

        for (const MCMoverState& mover : these)
        {
            Append(bytes, mover.Status);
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
    if (message.size() < sizeof(MCMPWideMoverUpdateMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPWideMoverUpdateMessage>(message);
    const size_t count = head.Count;

    if (message.size() < sizeof(MCMPWideMoverUpdateMessage) + count * MoverSize)
    {
        return std::nullopt;
    }

    MCWideMoverUpdate update{
        .Sequence = head.Sequence, .First = head.First, .Movers = std::vector<MCMoverState>(count)};
    const size_t statusOffset = sizeof(MCMPWideMoverUpdateMessage) + count * ChunkSize;
    const size_t orderOffset = statusOffset + count * ChunkSize;

    for (size_t i = 0; i < count; i++)
    {
        MCMoverState& mover = update.Movers[i];
        mover.Move = At<uint32_t>(message, sizeof(MCMPWideMoverUpdateMessage) + i * ChunkSize);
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
