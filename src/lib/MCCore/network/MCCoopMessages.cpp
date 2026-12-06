#include "stdafx.h"
#include "network/MCCoopMessages.h"
#include "lib/MCFatal.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"

namespace
{
    /// <summary>The bytes an effect's routine takes.</summary>
    constexpr size_t RoutineBytes = sizeof(uint16_t);

    /// <summary>The bytes <paramref name="effect"/> takes in a message.</summary>
    size_t EffectBytes(const MCAblEffect& effect)
    {
        return RoutineBytes + effect.Integers.size() * sizeof(int32_t) + effect.Reals.size() * sizeof(float);
    }

    /// <summary>An effects message being filled: its count and its effects' bytes.</summary>
    struct MCEffectsPage
    {
        uint16_t Count = 0;
        std::vector<uint8_t> Bytes;

        bool Fits(const MCAblEffect& effect) const
        {
            return sizeof(MCMPCoopEffectsMessage) + Bytes.size() + EffectBytes(effect) <= MCMultiPlayer::MaxWireMessage;
        }

        void Add(const MCAblEffect& effect)
        {
            AppendLinkupMessage(Bytes, static_cast<uint16_t>(effect.Routine));

            for (const int32_t value : effect.Integers)
            {
                AppendLinkupMessage(Bytes, value);
            }

            for (const float value : effect.Reals)
            {
                AppendLinkupMessage(Bytes, value);
            }

            Count++;
        }

        std::vector<uint8_t> Message() const
        {
            MCMPCoopEffectsMessage head;
            head.Header = GuaranteedHeader(MCMPMessageType::CoopEffects);
            head.Count = Count;
            std::vector<uint8_t> bytes;
            AppendLinkupMessage(bytes, head);
            bytes.insert(bytes.end(), Bytes.begin(), Bytes.end());
            return bytes;
        }
    };

    /// <summary>Reads a <typeparamref name="T"/> at <paramref name="at"/>, moving past it; none past the end.</summary>
    template <typename T> std::optional<T> Next(std::span<const uint8_t> bytes, size_t& at)
    {
        if (bytes.size() - at < sizeof(T))
        {
            return std::nullopt;
        }

        const T value = ReadLinkupMessage<T>(bytes.subspan(at));
        at += sizeof(T);
        return value;
    }
}

std::vector<std::vector<uint8_t>> MCCoopEffectsMessages(std::span<const MCAblEffect> effects)
{
    std::vector<std::vector<uint8_t>> messages;
    MCEffectsPage page;

    for (const MCAblEffect& effect : effects)
    {
        Assert(MCAblEffects::WellFormed(effect), static_cast<int32_t>(effect.Routine),
               " MCCoopEffectsMessages: an effect not made by MCAblEffects ");

        if (!page.Fits(effect))
        {
            messages.push_back(page.Message());
            page = {};
        }

        page.Add(effect);
    }

    if (page.Count > 0)
    {
        messages.push_back(page.Message());
    }

    return messages;
}

std::optional<std::vector<MCAblEffect>> MCReadCoopEffects(std::span<const uint8_t> message)
{
    if (message.size() < sizeof(MCMPCoopEffectsMessage))
    {
        return std::nullopt;
    }

    const auto head = ReadLinkupMessage<MCMPCoopEffectsMessage>(message);
    std::vector<MCAblEffect> effects;
    size_t at = sizeof(MCMPCoopEffectsMessage);

    for (uint16_t i = 0; i < head.Count; i++)
    {
        const std::optional<uint16_t> routine = Next<uint16_t>(message, at);

        if (!routine.has_value())
        {
            return std::nullopt;
        }

        MCAblEffect effect{.Routine = static_cast<MCAblRoutineKey>(*routine)};
        const std::optional<MCAblEffectShape> shape = MCAblEffects::Shape(effect.Routine);

        if (!shape.has_value())
        {
            return std::nullopt;
        }

        for (uint8_t n = 0; n < shape->Integers; n++)
        {
            const std::optional<int32_t> value = Next<int32_t>(message, at);

            if (!value.has_value())
            {
                return std::nullopt;
            }

            effect.Integers.push_back(*value);
        }

        for (uint8_t n = 0; n < shape->Reals; n++)
        {
            const std::optional<float> value = Next<float>(message, at);

            if (!value.has_value())
            {
                return std::nullopt;
            }

            effect.Reals.push_back(*value);
        }

        if (!MCAblEffects::WellFormed(effect))
        {
            return std::nullopt;
        }

        effects.push_back(std::move(effect));
    }

    // Bytes past the effects counted are no effect's.
    if (at != message.size())
    {
        return std::nullopt;
    }

    return effects;
}
