#pragma once

#include "network/MCMatchFeatures.h"
#include "object/MCCommander.h"
#include "object/MCTeam.h"

/// <summary>
/// The mission's sides: the Inner Sphere, clan and (when the scenario has one) allied teams, the commanders that lead
/// them, and which of each the player is. A game system of <see cref="MCGameContext"/> (Forces()), made by the
/// scenario's Teams block and removed at its end.
/// </summary>
/// <remarks>The pieces were globals in the original (clanTeam, alliedTeam, ISTeam, homeTeam, TeamTable,
/// commanders, homeCommander, numCommanders).</remarks>
class MCForces
{
public:
    /// <summary>Teams by id: Inner Sphere, clan, allied and (Redux HD) the Renegades.</summary>
    static constexpr int32_t NumTeams = 4;
    /// <summary>The players' commanders of a multiplayer game (kept: their check-in ids go up to 5 on the wire).</summary>
    static constexpr int32_t MaxPlayerCommanders = 6;
    /// <summary>
    /// Port-only (Redux HD): and a computer commander a side past them, whose units are a match map's own
    /// (MCMatchFeature::ComputerUnits): nobody's to order, the server's to run; and the Renegades' past those
    /// (<see cref="RenegadesCommander"/>). Their units' part ids stay under MCMover::EndPartId (MCScenario::LoadGroups
    /// numbers them from the commander's id: the Renegades' from 3584, 384 of them below 4096).
    /// </summary>
    static constexpr int32_t MaxCommanders = MaxPlayerCommanders + 3;
    /// <summary>Port-only (Redux HD): the commanders of a match whose map has computer units but no Renegades.</summary>
    static constexpr int32_t MaxSidesCommanders = MaxPlayerCommanders + 2;
    /// <summary>
    /// Port-only (Redux HD): the Renegades' commander (MCMatchFeature::Renegades), whose units are the map's computer
    /// units on their side; made only in a match whose map needs them.
    /// </summary>
    static constexpr int32_t RenegadesCommander = MaxPlayerCommanders + 2;
    /// <summary>The Inner Sphere team's id.</summary>
    static constexpr int32_t InnerSphereId = 0;
    /// <summary>The clan team's id.</summary>
    static constexpr int32_t ClanId = 1;
    /// <summary>The allied team's id.</summary>
    static constexpr int32_t AlliedId = 2;
    /// <summary>
    /// Port-only (Redux HD): the Renegades' team's id (MCMatchFeature::Renegades), a mission part's TeamId 3, which
    /// 1998's files never use (their loads refused it).
    /// </summary>
    static constexpr int32_t RenegadesId = 3;

    /// <summary>
    /// The Inner Sphere and clan teams, an allied one when <paramref name="allied"/>, and (Redux HD) the Renegades' when
    /// <paramref name="renegades"/> (a match whose map needs MCMatchFeature::Renegades) and the map's third side,
    /// <paramref name="thirdSide"/>, is both teams' enemy: alongside a team, its units join that team.
    /// </summary>
    explicit MCForces(bool allied, bool renegades = false, MCThirdSide thirdSide = {});
    ~MCForces();
    MCForces(const MCForces&) = delete;
    MCForces& operator=(const MCForces&) = delete;

    /// <summary>
    /// Port-only (Redux HD): the computer commander of a match's side <paramref name="teamId"/> (the Inner Sphere's, the
    /// Clans' or the Renegades').
    /// </summary>
    static constexpr int32_t ComputerCommander(int32_t teamId)
    {
        return teamId == RenegadesId ? RenegadesCommander : MaxPlayerCommanders + teamId;
    }

    /// <summary>Port-only (Redux HD): whether commander <paramref name="id"/> is a match's player's, not a computer's.</summary>
    static constexpr bool IsPlayerCommander(int32_t id) { return id >= 0 && id < MaxPlayerCommanders; }

    /// <summary>Makes commanders 0..<paramref name="count"/>-1 (dropping any made before).</summary>
    void MakeCommanders(int32_t count);
    /// <summary>Team <paramref name="id"/> (null when the scenario has no such team).</summary>
    std::shared_ptr<MCTeam> Team(int32_t id) const { return Teams[id]; }

    /// <summary>
    /// The teams by id; the allied one is null without an allied team, the Renegades' without them (and with the map's
    /// third side alongside a team).
    /// </summary>
    std::array<std::shared_ptr<MCTeam>, NumTeams> Teams;
    /// <summary>
    /// Port-only (Redux HD): a match map's third side, as its mission names it and sets its allegiance (the Renegades,
    /// both teams' enemy, where it says nothing); its units are those of <see cref="RenegadesCommander"/>.
    /// </summary>
    MCThirdSide ThirdSide;
    /// <summary>The commanders by id.</summary>
    std::vector<std::shared_ptr<MCCommander>> Commanders;
    /// <summary>The player's team.</summary>
    std::weak_ptr<MCTeam> PlayerTeam;
    /// <summary>The player's commander.</summary>
    std::weak_ptr<MCCommander> PlayerCommander;
};

/// <summary>The mission's forces.</summary>
MCForces& Forces();
/// <summary>The clan team (null without forces).</summary>
std::shared_ptr<MCTeam> ClanTeam();
/// <summary>The allied team (null without one).</summary>
std::shared_ptr<MCTeam> AlliedTeam();
/// <summary>
/// Port-only (Redux HD): the Renegades' team (null but in a match whose map needs MCMatchFeature::Renegades, its third
/// side both teams' enemy).
/// </summary>
std::shared_ptr<MCTeam> RenegadesTeam();
/// <summary>
/// Port-only (Redux HD): the side a match map's third side plays on (MCThirdSide::Alignment): MCRenegadesAlignment
/// without forces.
/// </summary>
int32_t ThirdSideAlignment();
/// <summary>
/// Port-only (Redux HD): the team a match map's third side's units (a mission part's TeamId 3) join: the Renegades' as
/// both teams' enemy, its ally's alongside one; null without either.
/// </summary>
std::shared_ptr<MCTeam> ThirdSideTeam();
/// <summary>The Inner Sphere team (null without forces).</summary>
std::shared_ptr<MCTeam> InnerSphereTeam();
/// <summary>The player's team (null without forces).</summary>
std::shared_ptr<MCTeam> HomeTeam();
/// <summary>Team <paramref name="id"/>: 0 Inner Sphere, 1 clan, 2 allied (the original's TeamTable), 3 the Renegades.</summary>
std::shared_ptr<MCTeam> TeamById(int32_t id);
/// <summary>Commanders in play.</summary>
int32_t NumCommanders();
/// <summary>Commander <paramref name="id"/> (the original's commanders table); null past the commanders in play.</summary>
std::shared_ptr<MCCommander> CommanderById(int32_t id);
/// <summary>The player's commander (null without forces).</summary>
std::shared_ptr<MCCommander> HomeCommander();
