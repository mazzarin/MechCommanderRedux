#include "stdafx.h"
#include "object/MCForces.h"
#include "main/MCGameContext.h"
#include "network/MCMatchFeatures.h"

MCForces::MCForces(bool allied, bool renegades, MCThirdSide thirdSide) : ThirdSide(std::move(thirdSide))
{
    // The order the scenario made them in: clan, allied, Inner Sphere.
    Teams[ClanId] = std::make_shared<MCTeam>(ClanId, -1);

    if (allied)
    {
        Teams[AlliedId] = std::make_shared<MCTeam>(AlliedId, 1);
    }

    Teams[InnerSphereId] = std::make_shared<MCTeam>(InnerSphereId, 1);

    // Port-only (Redux HD): a third side alongside a team (MCMatchFeature::AlliedSide) has none of its own.
    if (renegades && !ThirdSide.Ally.has_value())
    {
        Teams[RenegadesId] = std::make_shared<MCTeam>(RenegadesId, MCRenegadesAlignment);
    }
}

MCForces::~MCForces()
{
    // The commanders went before the teams.
    Commanders.clear();
}

auto MCForces::MakeCommanders(int32_t count) -> void
{
    Commanders.clear();

    for (int32_t i = 0; i < count; i++)
    {
        Commanders.push_back(std::make_shared<MCCommander>(i));
    }
}

auto Forces() -> MCForces&
{
    return MCGameContext::Current().Forces();
}

auto ClanTeam() -> std::shared_ptr<MCTeam>
{
    return TeamById(MCForces::ClanId);
}

auto AlliedTeam() -> std::shared_ptr<MCTeam>
{
    return TeamById(MCForces::AlliedId);
}

auto RenegadesTeam() -> std::shared_ptr<MCTeam>
{
    return TeamById(MCForces::RenegadesId);
}

auto ThirdSideAlignment() -> int32_t
{
    const MCGameContext& context = MCGameContext::Current();
    return context.HasForces() ? context.Forces().ThirdSide.Alignment() : MCRenegadesAlignment;
}

// A third side's ally (MCThirdSide::Ally: 0 Team 1's, 1 Team 2's) is its team's id.
static_assert(MCForces::InnerSphereId == 0 && MCForces::ClanId == 1);

auto ThirdSideTeam() -> std::shared_ptr<MCTeam>
{
    const MCGameContext& context = MCGameContext::Current();

    if (!context.HasForces())
    {
        return nullptr;
    }

    const std::optional<int32_t> ally = context.Forces().ThirdSide.Ally;
    return TeamById(ally.has_value() ? *ally : MCForces::RenegadesId);
}

auto InnerSphereTeam() -> std::shared_ptr<MCTeam>
{
    return TeamById(MCForces::InnerSphereId);
}

auto HomeTeam() -> std::shared_ptr<MCTeam>
{
    const MCGameContext& context = MCGameContext::Current();
    return context.HasForces() ? context.Forces().PlayerTeam.lock() : nullptr;
}

auto TeamById(int32_t id) -> std::shared_ptr<MCTeam>
{
    const MCGameContext& context = MCGameContext::Current();
    return context.HasForces() ? context.Forces().Team(id) : nullptr;
}

auto NumCommanders() -> int32_t
{
    const MCGameContext& context = MCGameContext::Current();
    return context.HasForces() ? static_cast<int32_t>(context.Forces().Commanders.size()) : 0;
}

auto CommanderById(int32_t id) -> std::shared_ptr<MCCommander>
{
    // The original's table held six entries, null past the commanders in play.
    const MCGameContext& context = MCGameContext::Current();

    if (!context.HasForces() || id < 0 || id >= static_cast<int32_t>(context.Forces().Commanders.size()))
    {
        return nullptr;
    }

    return context.Forces().Commanders[id];
}

auto HomeCommander() -> std::shared_ptr<MCCommander>
{
    const MCGameContext& context = MCGameContext::Current();
    return context.HasForces() ? context.Forces().PlayerCommander.lock() : nullptr;
}
