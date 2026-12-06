#include "stdafx.h"
#include "mission/MCCoopIds.h"

#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayer.h"
#include "object/MCMover.h"

namespace
{
    /// <summary>The part numbers a commander's groups take (MCScenario::LoadGroups: 32 groups of 12).</summary>
    constexpr int32_t CommanderParts = 0x180;

    /// <summary>
    /// <paramref name="partId"/> with its commander as <paramref name="commanders"/> has it; a number past every
    /// commander's units as it is.
    /// </summary>
    int32_t Moved(int32_t partId, const std::array<int32_t, MCCoopIds::Commanders>& commanders)
    {
        if (partId < MCMover::FirstPartId || partId >= MCMover::FirstPartId + MCCoopIds::Commanders * CommanderParts)
        {
            return partId;
        }

        const int32_t offset = partId - MCMover::FirstPartId;
        const int32_t commander = offset / CommanderParts;
        return MCMover::FirstPartId + commanders[static_cast<size_t>(commander)] * CommanderParts +
               offset % CommanderParts;
    }

    /// <summary><paramref name="commander"/> as <paramref name="commanders"/> has it; one out of range as it is.</summary>
    int32_t Commander(int32_t commander, const std::array<int32_t, MCCoopIds::Commanders>& commanders)
    {
        return commander >= 0 && commander < MCCoopIds::Commanders ? commanders[static_cast<size_t>(commander)]
                                                                   : commander;
    }

    static_assert(MCMover::FirstPartId + MCCoopIds::Commanders * CommanderParts <= MCMover::EndPartId,
                  "every commander's units are movers' numbers");
}

int32_t MCCoopIds::GameCommander(int32_t commander)
{
    return Commander(commander, GameCommanders);
}

int32_t MCCoopIds::MissionCommander(int32_t commander)
{
    return Commander(commander, MissionCommanders);
}

int32_t MCCoopIds::GamePart(int32_t partId)
{
    return Moved(partId, GameCommanders);
}

int32_t MCCoopIds::MissionPart(int32_t partId)
{
    return Moved(partId, MissionCommanders);
}

bool MCCoopIds::InForce()
{
    return MCMatchHas(MCMatchFeature::Coop);
}

bool MCCoopIds::Played()
{
    return MultiPlayer() != nullptr && (MultiPlayer()->Played.Features & MCMatchFeature::Coop) != 0;
}

int32_t MCCoopIds::FromScript(int32_t partId)
{
    return InForce() ? GamePart(partId) : partId;
}

int32_t MCCoopIds::ToScript(int32_t partId)
{
    return InForce() ? MissionPart(partId) : partId;
}

int32_t MCCoopIds::CommanderFromScript(int32_t commander)
{
    return InForce() ? GameCommander(commander) : commander;
}

int32_t MCCoopIds::CommanderToScript(int32_t commander)
{
    return InForce() ? MissionCommander(commander) : commander;
}
