#include "stdafx.h"
#include "MCTest.h"
#include "MCMenusPictures.h"
#include "MCScratchFolder.h"
#include "MCTestGuest.h"
#include "RemadeScreens.h"
#include "TestGame.h"
#include "ai/MCTacticalOrder.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCCommandParser.h"
#include "iface/MCTacticalInterface.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCMenuScreens.h"
#include "logistics/MCRoomScreen.h"
#include "main/MCLogMechList.h"
#include "main/MCLogistics.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCMission.h"
#include "mission/MCResultsMenu.h"
#include "mission/MCScenario.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayer.h"
#include "object/MCBattleMech.h"
#include "object/MCForces.h"
#include "object/MCMechGameSystem.h"
#include "object/MCMechWarrior.h"
#include "object/MCMover.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCWeaponShotInfo.h"
#include "platform/MCFileSystem.h"
#include "terrain/MCTerrain.h"

// A LAN match between two games, each a process of its own, on the loopback: the room, the load, a minute's battle, the
// results and the way back. The other tests of a match have one game, and a guest of the tests' own that plays none.

namespace
{
    /// <summary>The test's own options: the guest's role (the folder the two games share), another map than the default
    /// and another port (runs beside each other: the workspace's tools/fan-maps/match_test.py), and how many 'Mechs each
    /// player fields (a map whose own units outgun the default's two).</summary>
    constexpr std::string_view GuestFolderOption = "match-guest-folder";
    constexpr std::string_view MapOption = "match-map";
    constexpr std::string_view PortOption = "match-port";
    constexpr std::string_view MechsOption = "match-mechs";
    constexpr std::string_view DefaultMap = "ARENA";
    constexpr std::string_view DefaultPort = "29031";

    constexpr std::string_view HostName = "BOB";
    constexpr std::string_view GuestName = "ANN";
    constexpr std::string_view GameName = "Two games";

    /// <summary>The files the two games signal by: the host's room is open; its test has ended; where the guest's game has
    /// the units after the battle; its results' players by kills.</summary>
    constexpr std::string_view HostingSignal = "hosting";
    constexpr std::string_view HostEndedSignal = "host-ended";
    constexpr std::string_view GuestUnitsFile = "guest-units";
    constexpr std::string_view GuestPlacesFile = "guest-places";
    /// <summary>What the guest's game saw the map's computer units do (MCComputerWatch).</summary>
    constexpr std::string_view GuestComputerFile = "guest-computer";
    /// <summary>Whom the guest's game saw the turrets and the Renegades' guards fire at (MCRenegadesWatch).</summary>
    constexpr std::string_view GuestRenegadesFile = "guest-renegades";

    /// <summary>How long a game waits for the other, which boots and loads beside it on a loaded machine.</summary>
    constexpr std::chrono::seconds PeerWait{90};
    /// <summary>The battle's length, and its first part, the units only sent forward, in the match's seconds.</summary>
    constexpr float BattleSeconds = 60.0f;
    constexpr float AdvanceSeconds = 10.0f;
    /// <summary>An attack's fire range as a click gives it: each unit's own best (MCTacOrderAttackParams::Range).</summary>
    constexpr int32_t OptimalRange = -4;
    /// <summary>How long the units have to stand still once stopped, in the match's seconds: past what one game's match
    /// may be behind the other's.</summary>
    constexpr float StandingSeconds = 10.0f;
    /// <summary>How long the mission's script has to end the match once a side is gone, in the match's seconds.</summary>
    constexpr float ScriptEndSeconds = 30.0f;
    /// <summary>The shots that destroy a unit at the match's end: nearly the most a shot carries (255), and more of them
    /// than any 'Mech stands.</summary>
    constexpr float ShotDamage = 250.0f;
    constexpr int32_t MostShots = 8;
    /// <summary>
    /// How far apart the two games may have a map's computer unit that is still on the move when both look, in tiles:
    /// the guest sees the server's units a mover update late.
    /// </summary>
    constexpr float MovingApartTiles = 4.0f;
    /// <summary>The window --shots draws the briefing at.</summary>
    constexpr MCMenusPictures::MCWindowSize ShotWindow{1920, 1080};
    /// <summary>The 'Mechs each player buys and drops, unless --match-mechs says otherwise.</summary>
    constexpr size_t Mechs = 2;

    /// <summary>The 'Mechs each player buys and drops: --match-mechs (1 to a drop zone's 4), else <see cref="Mechs"/>.</summary>
    size_t MechsFielded()
    {
        constexpr size_t MostMechs = 4;
        const std::optional<std::string_view> given = MCTest::Option(MechsOption);

        if (!given.has_value())
        {
            return Mechs;
        }

        size_t mechs = 0;
        const auto [end, error] = std::from_chars(given->data(), given->data() + given->size(), mechs);

        if (error != std::errc() || end != given->data() + given->size() || mechs == 0 || mechs > MostMechs)
        {
            FAIL(std::format("--{} takes 1 to {} 'Mechs, not \"{}\"", MechsOption, MostMechs, *given));
        }

        return mechs;
    }

    /// <summary>The match's players: the host and the guest.</summary>
    constexpr size_t Players = 2;

    /// <summary>The match's seconds in one of the clock's, the same in both games, and the least time a frame takes.</summary>
    constexpr float MatchSpeed = 4.0f;
    constexpr std::chrono::milliseconds LeastFrame{16};

    /// <summary>A match's result with neither side the winner (MCMissionEnd).</summary>
    constexpr uint32_t BothSidesLost = 3;

    /// <summary>Whether <paramref name="mover"/> is one of the map's computer units (its commander no player's).</summary>
    bool IsComputerUnit(MCMover& mover)
    {
        return !MCForces::IsPlayerCommander(mover.GetCommanderId());
    }

    /// <summary>The match's computer units, in the roster's order.</summary>
    std::vector<std::shared_ptr<MCMover>> ComputerUnits()
    {
        std::vector<std::shared_ptr<MCMover>> units;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && IsComputerUnit(*mover))
            {
                units.push_back(mover);
            }
        }

        return units;
    }

    /// <summary>The sides a shot's shooter and target are counted by: the two teams', the Renegades', and anything else.</summary>
    constexpr std::array<int32_t, 3> ShotSides = {1, -1, MCRenegadesAlignment};
    constexpr size_t InnerSphereShots = 0;
    constexpr size_t ClanShots = 1;
    constexpr size_t RenegadeShots = 2;
    constexpr size_t OtherSide = ShotSides.size();
    constexpr size_t ShotSideCount = ShotSides.size() + 1;
    static_assert(ShotSides[InnerSphereShots] == 1 && ShotSides[ClanShots] == -1 &&
                  ShotSides[RenegadeShots] == MCRenegadesAlignment);

    /// <summary>The index in <see cref="ShotSides"/> of <paramref name="object"/>'s side; <see cref="OtherSide"/> for none.</summary>
    size_t ShotSideOf(const std::shared_ptr<MCGameObject>& object)
    {
        if (object == nullptr)
        {
            return OtherSide;
        }

        const auto side = std::ranges::find(ShotSides, object->GetAlignment());
        return side != ShotSides.end() ? static_cast<size_t>(std::distance(ShotSides.begin(), side)) : OtherSide;
    }

    /// <summary>
    /// Port-only (Redux HD): whom a game sees shot at, on a map with the Renegades (MCMatchFeature::Renegades), frame by
    /// frame from the battle's start: each turret's shots (its weapon's recycle started) by the turret's side and its
    /// target's, and the Renegades' guards' (their pilots' last targets), by their target's side.
    /// </summary>
    struct MCRenegadesWatch
    {
        bool Watching = false;
        std::map<int32_t, float> TurretReady;
        std::array<std::array<int32_t, ShotSideCount>, ShotSideCount> TurretShots{};
        std::array<int32_t, ShotSideCount> GuardShots{};

        void Begin()
        {
            Watching = RenegadesTeam() != nullptr;
            Look(false);
        }

        void Look(bool count)
        {
            if (!Watching)
            {
                return;
            }

            for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
            {
                const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

                if (turret == nullptr)
                {
                    continue;
                }

                float& seen = TurretReady[turret->PartId];

                if (count && turret->ReadyTime != seen)
                {
                    ++TurretShots[ShotSideOf(turret)][ShotSideOf(LockObject(turret->Target))];
                }

                seen = turret->ReadyTime;
            }
        }

        /// <summary>A guard of the Renegades (<paramref name="unit"/>) fired: counted by its pilot's last target.</summary>
        void GuardFired(MCMover& unit)
        {
            if (Watching && unit.GetAlignment() == MCRenegadesAlignment)
            {
                const std::shared_ptr<MCMechWarrior> pilot = unit.GetPilot();
                ++GuardShots[ShotSideOf(pilot != nullptr ? LockObject(pilot->LastTarget) : nullptr)];
            }
        }

        std::string Said() const
        {
            std::string said;

            for (const std::array<int32_t, ShotSideCount>& row : TurretShots)
            {
                for (const int32_t shots : row)
                {
                    said += std::format("{} ", shots);
                }
            }

            for (const int32_t shots : GuardShots)
            {
                said += std::format("{} ", shots);
            }

            return said;
        }

        std::string Described() const
        {
            const auto at = [](const std::array<int32_t, ShotSideCount>& row)
            {
                return std::format("{} at the Inner Sphere's, {} at the Clans', {} at the Renegades', {} at none",
                                   row[InnerSphereShots], row[ClanShots], row[RenegadeShots], row[OtherSide]);
            };

            return std::format("turrets of the Inner Sphere: {}; of the Clans: {}; of the Renegades: {}; the "
                               "Renegades' guards: {}",
                               at(TurretShots[InnerSphereShots]), at(TurretShots[ClanShots]),
                               at(TurretShots[RenegadeShots]), at(GuardShots));
        }
    };

    MCRenegadesWatch RenegadesWatch;

    /// <summary>Port-only (Redux HD): whether the match's map has the Renegades (MCMatchFeature::Renegades).</summary>
    bool RenegadesMatch = false;

    /// <summary>
    /// What a game sees a map's computer units do, frame by frame from the battle's start: the ones that went more than a
    /// tile from where they started, and the shots they fired (a weapon's recycle started, by the server's own fire or,
    /// in a guest's game, the server's fire it replays); by roster index, so a match with more units than 1998's
    /// messages number (MCMatchFeature::ManyUnits) shows those past its 24 apart.
    /// </summary>
    struct MCComputerWatch
    {
        bool Watching = false;
        std::map<int32_t, MCVector3D> Start;
        std::map<std::pair<int32_t, int32_t>, float> Ready;
        std::set<int32_t> Moved;
        std::set<int32_t> Fired;
        int32_t Shots = 0;

        /// <summary>How many of <paramref name="units"/> (roster indexes) are past 1998's 24.</summary>
        static size_t Past1998(const std::set<int32_t>& units)
        {
            return static_cast<size_t>(
                std::ranges::count_if(units, [](int32_t index) { return index >= MCMultiPlayer::MaxMovers1998; }));
        }

        void Begin()
        {
            Watching = true;

            for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
            {
                Start[unit->PartId] = unit->GetPosition();
            }

            Look(false);
        }

        void Look(bool count)
        {
            for (const std::shared_ptr<MCMover>& unit : ComputerUnits())
            {
                if ((unit->GetPosition() - Start[unit->PartId]).Magnitude() > MCTerrain::MetersPerVertex)
                {
                    Moved.insert(unit->NetRosterIndex);
                }

                for (int32_t weapon = unit->NumOther; weapon < unit->NumOther + unit->NumWeapons; ++weapon)
                {
                    const float ready = unit->Inventory[static_cast<size_t>(weapon)].ReadyTime;
                    float& seen = Ready[{unit->PartId, weapon}];

                    if (count && ready != seen)
                    {
                        ++Shots;
                        Fired.insert(unit->NetRosterIndex);
                        RenegadesWatch.GuardFired(*unit);
                    }

                    seen = ready;
                }
            }
        }

        std::string Said() const
        {
            return std::format("{} {} {} {} {}", Moved.size(), Fired.size(), Shots, Past1998(Moved), Past1998(Fired));
        }
    };

    MCComputerWatch Watch;

    /// <summary>
    /// Runs a frame as long as the clock's time since the last (at <see cref="MatchSpeed"/>), so that both games' matches
    /// go on together: the tests' frames are a fixed length, however fast each game runs them.
    /// </summary>
    void PlayFrame()
    {
        static std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
        std::this_thread::sleep_until(last + LeastFrame);
        const auto now = std::chrono::steady_clock::now();
        const float seconds = std::chrono::duration<float>(now - last).count() * MatchSpeed;
        last = now;
        MCTestGame::RunFrame(std::min(seconds, MCScenario::MaxFrameLength));

        if (Watch.Watching && MultiPlayer() != nullptr && MultiPlayer()->InMission && Scenario() != nullptr)
        {
            Watch.Look(true);
            RenegadesWatch.Look(true);
        }
    }

    /// <summary>The guest's: the host's word that its test has ended (none in the host's own game).</summary>
    std::filesystem::path HostEnded;

    /// <summary>
    /// Plays until <paramref name="done"/>, for <see cref="PeerWait"/> at most, and no longer than the host's test: whether
    /// it did.
    /// </summary>
    bool PlayUntil(const std::function<bool()>& done)
    {
        const auto deadline = std::chrono::steady_clock::now() + PeerWait;

        while (!done())
        {
            if (std::chrono::steady_clock::now() >= deadline ||
                (!HostEnded.empty() && std::filesystem::exists(HostEnded)))
            {
                return false;
            }

            PlayFrame();
        }

        return true;
    }

    /// <summary>
    /// Plays until <paramref name="done"/>, ending the test when that doesn't come, saying <paramref name="what"/> was
    /// waited for and what the game's dialog says.
    /// </summary>
    void PlayTo(std::string_view what, const std::function<bool()>& done)
    {
        if (!PlayUntil(done))
        {
            FAIL(std::format("waited for {}; the dialog says \"{}\"", what, MCTestGuest::DialogText()));
        }
    }

    /// <summary>Whether the match is over in this game.</summary>
    bool Over()
    {
        return Mission()->State == MCMissionState::Results;
    }

    /// <summary>Where a game has a unit of the match.</summary>
    struct MCUnit
    {
        int32_t PartId = 0;
        MCVector3D At;
    };

    /// <summary>The match's units (the roster both games keep in the same order) where this game has them.</summary>
    std::vector<MCUnit> Units()
    {
        std::vector<MCUnit> units;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i); mover != nullptr)
            {
                units.push_back({.PartId = mover->PartId, .At = mover->GetPosition()});
            }
        }

        return units;
    }

    /// <summary>
    /// The match's movers that are this game's player's (<paramref name="mine"/>), or the other player's (not the map's
    /// computer units).
    /// </summary>
    std::vector<std::shared_ptr<MCMover>> Side(bool mine)
    {
        std::vector<std::shared_ptr<MCMover>> side;

        for (int32_t i = 0; i < MultiPlayer()->NumMovers; ++i)
        {
            if (const std::shared_ptr<MCMover> mover = MultiPlayer()->RosterMover(i);
                mover != nullptr && !IsComputerUnit(*mover) &&
                (mover->GetCommanderId() == MultiPlayer()->CheckInId) == mine)
            {
                side.push_back(mover);
            }
        }

        return side;
    }

    /// <summary>
    /// From the room's BEGIN PLANNING to the battle, as each player goes: the 'Mechs and MechWarriors bought, the drop
    /// filled, BEGIN MISSION, the load, and the match started by the host once both are in.
    /// </summary>
    void IntoTheBattle()
    {
        PlayTo("the match's briefing", [] { return MCCampaignMenu::Shown(); });
        MCCampaignScreen& screen = MCRemadeTest::CampaignScreen(MCCampaignScreen::MCTab::Briefing);

        // A map may bring each side's force, already in the drop.
        if (!MCDeploy::CanBegin())
        {
            MCRemadeTest::FieldMechs(screen, MechsFielded());
        }

        screen.ChooseTab(MCCampaignScreen::MCTab::Briefing);
        PlayFrame();

        // --shots keeps the briefing each game shows before the drop.
        if (MCTest::Option("shots").has_value())
        {
            static_cast<void>(MCMenusPictures::MenusDrawnAt(
                ShotWindow, std::format("match {} briefing", HostEnded.empty() ? HostName : GuestName)));
        }

        for (const std::shared_ptr<MCLogPart>& unit : MCDeploy::ReadyUnits())
        {
            CHECK(MCDeploy::Lift(*unit) == MCDeploy::MCRefusal::None);
            CHECK(MCDeploy::Send(*unit, std::nullopt) == MCDeploy::MCRefusal::None);
        }

        PlayFrame();
        REQUIRE(MCDeploy::CanBegin());
        screen.PressBegin();
        PlayTo("the battle",
               [] { return MultiPlayer()->InMission && Scenario() != nullptr && !Scenario()->StartingUp && Turn > 1; });
        CHECK(MCTestGuest::DialogText().empty());
    }

    /// <summary><paramref name="order"/> given to this player's units, as a click or a key in the battle gives it.</summary>
    void OrderMine(const MCTacticalOrder& order)
    {
        MCCommandParser& parser = *TacticalInterface()->CommandParser;
        parser.ClearSubjects();

        for (const std::shared_ptr<MCMover>& mover : Side(true))
        {
            REQUIRE(parser.AddSubject(mover->PartId));
        }

        REQUIRE(parser.SendTacOrder(order, false));
    }

    /// <summary>Plays until <paramref name="seconds"/> of the match are over, or the match is.</summary>
    void PlayToSecond(float seconds)
    {
        PlayTo(std::format("the match's second {}", seconds),
               [seconds] { return Over() || Scenario()->RunningTime >= seconds; });
    }

    /// <summary>The map's computer unit against <paramref name="unit"/>'s team nearest it, standing; null for none.</summary>
    std::shared_ptr<MCMover> NearestComputerEnemy(MCMover& unit)
    {
        const MCVector3D from = unit.GetPosition();
        std::shared_ptr<MCMover> nearest;

        for (const std::shared_ptr<MCMover>& other : ComputerUnits())
        {
            if (other->GetTeam() != unit.GetTeam() && other->IsDisabled() == 0 &&
                (nearest == nullptr ||
                 (other->GetPosition() - from).Magnitude() < (nearest->GetPosition() - from).Magnitude()))
            {
                nearest = other;
            }
        }

        return nearest;
    }

    /// <summary>
    /// The unit this game's player attacks: the nearest of the map's computer units against it, where the map has some
    /// (they fight back), or else the other player's first.
    /// </summary>
    std::shared_ptr<MCMover> Enemy()
    {
        const std::shared_ptr<MCMover> nearest = NearestComputerEnemy(*Side(true).front());
        return nearest != nullptr ? nearest : Side(false).front();
    }

    /// <summary>Port-only (Redux HD): how many of the Renegades' guards stand (not disabled).</summary>
    int32_t RenegadesStanding()
    {
        return static_cast<int32_t>(
            std::ranges::count_if(ComputerUnits(), [](const std::shared_ptr<MCMover>& unit)
                                  { return unit->GetTeam() == RenegadesTeam() && unit->IsDisabled() == 0; }));
    }

    /// <summary>
    /// Port-only (Redux HD): the server captures for this game's player the Renegades' turret control nearest
    /// <paramref name="near"/> (<paramref name="what"/>), as a capture order ends (MCTacticalOrder: the building captured,
    /// on the capturer's side and commander). The map's script then turns that control's turrets to the side, in every
    /// game.
    /// </summary>
    void CaptureControlNear(const MCVector3D& near, std::string_view what)
    {
        // The Renegades' controls: a script puts them on the Renegades' side, captureable.
        std::set<int32_t> parts;
        static_cast<void>(ObjectList()->FindIf(
            [&parts](MCBaseObject& object)
            {
                auto* building = dynamic_cast<MCGameObject*>(&object);

                if (building != nullptr &&
                    (building->ObjectClass == MCObjectClass::Building ||
                     building->ObjectClass == MCObjectClass::TreeBuilding) &&
                    building->GetAlignment() == MCRenegadesAlignment && building->IsCaptureable() != 0)
                {
                    parts.insert(building->PartId);
                }

                return false;
            }));
        REQUIRE(!parts.empty());
        std::shared_ptr<MCGameObject> nearest;

        for (const int32_t part : parts)
        {
            const auto control = std::dynamic_pointer_cast<MCGameObject>(ObjectList()->FindObjectFromPart(part));

            if (control != nullptr && (nearest == nullptr || (control->GetPosition() - near).Magnitude() <
                                                                 (nearest->GetPosition() - near).Magnitude()))
            {
                nearest = control;
            }
        }

        REQUIRE(nearest != nullptr);
        const std::shared_ptr<MCMover> mine = Side(true).front();
        nearest->SetCaptured();
        nearest->SetAlignment(mine->GetAlignment());
        nearest->SetCommanderId(mine->GetCommanderId());
        std::cout << std::format("  captured the Renegades' turret control {} (of {}) for side {}, {:.0f} from {}\n",
                                 nearest->PartId, parts.size(), mine->GetAlignment(),
                                 (nearest->GetPosition() - near).Magnitude(), what);
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' standing turret nearest <paramref name="unit"/>, where a side walking at their
    /// base first comes under fire; null for none.
    /// </summary>
    std::shared_ptr<MCTurret> NearestRenegadesTurret(MCMover& unit)
    {
        const MCVector3D from = unit.GetPosition();
        std::shared_ptr<MCTurret> nearest;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

            if (turret != nullptr && !turret->Destroyed && turret->GetAlignment() == MCRenegadesAlignment &&
                (nearest == nullptr ||
                 (turret->GetPosition() - from).Magnitude() < (nearest->GetPosition() - from).Magnitude()))
            {
                nearest = turret;
            }
        }

        return nearest;
    }

    /// <summary>
    /// Port-only (Redux HD): the Renegades' turret with one of their guards deepest in its reach (its type's attack
    /// radius), and that guard; nulls for none.
    /// </summary>
    std::pair<std::shared_ptr<MCTurret>, std::shared_ptr<MCMover>> TurretOverGuard()
    {
        std::pair<std::shared_ptr<MCTurret>, std::shared_ptr<MCMover>> deepest;
        // A guard's distance as a share of the turret's reach: under 1, in it.
        float deepestShare = 1.0f;

        for (int32_t i = 0; i < MultiPlayer()->NumTurrets; ++i)
        {
            const std::shared_ptr<MCTurret> turret = MultiPlayer()->RosterTurret(i);

            if (turret == nullptr || turret->Destroyed || turret->GetAlignment() != MCRenegadesAlignment)
            {
                continue;
            }

            const float reach = turret->TypeAs<MCTurretType>().AttackRadius;

            for (const std::shared_ptr<MCMover>& guard : ComputerUnits())
            {
                if (reach <= 0.0f || guard->GetTeam() != RenegadesTeam() || guard->IsDisabled() != 0)
                {
                    continue;
                }

                const float share =
                    static_cast<float>((guard->GetPosition() - turret->GetPosition()).Magnitude()) / reach;

                if (share < deepestShare)
                {
                    deepestShare = share;
                    deepest = {turret, guard};
                }
            }
        }

        return deepest;
    }

    /// <summary>
    /// Port-only (Redux HD): the server captures two of the Renegades' turret controls for this game's player, as a player
    /// takes a control to turn its turrets on an enemy: the one nearest the other player's units, and the one nearest the
    /// turret with a guard deepest in its reach (a map's control has the turrets nearest it).
    /// </summary>
    void CaptureControls()
    {
        CaptureControlNear(Side(false).front()->GetPosition(), "the other player's first unit");
        const auto [turret, guard] = TurretOverGuard();
        REQUIRE(turret != nullptr);
        CaptureControlNear(turret->GetPosition(),
                           std::format("turret {}, {:.0f} from guard {}", turret->PartId,
                                       (guard->GetPosition() - turret->GetPosition()).Magnitude(), guard->PartId));
    }

    /// <summary>
    /// A minute's battle as a player fights it: the units sent at the other side (on a map with the Renegades, at the
    /// nearest of their turrets), then at its first unit (or the map's nearest computer unit against them), then stopped
    /// and given the time to stand still. Where this game has the match's units at its end.
    /// </summary>
    std::vector<MCUnit> Battle()
    {
        const std::vector<MCUnit> start = Units();
        REQUIRE(!Side(true).empty());
        REQUIRE_EQ(Side(false).size(), Side(true).size());
        REQUIRE_EQ(start.size(), Side(true).size() * Players + ComputerUnits().size());
        std::cout << std::format("  {} units, {} of them the map's computer units\n", start.size(),
                                 ComputerUnits().size());
        Watch.Begin();
        RenegadesWatch.Begin();
        RenegadesMatch = RenegadesWatch.Watching;

        if (!MCTest::Option(MapOption).has_value())
        {
            REQUIRE_EQ(Side(true).size(), MechsFielded());
        }

        const std::shared_ptr<MCMover> enemy = Enemy();
        // Port-only (Redux HD): on a map with the Renegades, each side walks first at their base, whose turrets stand
        // between its landing zone and the guards (the Starbase lands both teams out of the turrets' reach).
        const std::shared_ptr<MCTurret> base = RenegadesMatch ? NearestRenegadesTurret(*Side(true).front()) : nullptr;
        const MCWayPathPoint point{base != nullptr ? base->GetPosition() : enemy->GetPosition(), true};
        MCTacticalOrder advance;
        advance.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::MoveToPoint, 0);
        advance.InitWayPath(std::span(&point, 1));
        advance.MoveParams.Wait = 0;
        OrderMine(advance);
        PlayToSecond(AdvanceSeconds);

        if (!Over())
        {
            MCTacticalOrder attack;
            attack.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 0);
            // Port-only (Redux HD): the Renegades' guards walk their patrols: the nearest as the attack goes in.
            attack.Target = RenegadesMatch ? Enemy() : enemy;
            attack.AttackParams.Type = 1;
            attack.AttackParams.Range = OptimalRange;
            OrderMine(attack);

            // Port-only (Redux HD): on a map with the Renegades, the server captures turret controls as the attack goes
            // in, for the battle's rest.
            if (RenegadesMatch && MultiPlayer()->IsServer)
            {
                CaptureControls();
            }

            PlayToSecond(BattleSeconds);
        }

        if (!Over())
        {
            MCTacticalOrder stop;
            stop.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::Stop, 0);
            OrderMine(stop);
            PlayToSecond(BattleSeconds + StandingSeconds);
        }

        if (RenegadesMatch)
        {
            std::cout << std::format("  the Renegades' guards: {} of {} moved, {} fired {} shots; shots seen: {}\n",
                                     Watch.Moved.size(), Watch.Start.size(), Watch.Fired.size(), Watch.Shots,
                                     RenegadesWatch.Described());
        }

        if (Over())
        {
            std::cout << std::format("  the match ended in battle at its second {:.0f}, result {}\n",
                                     Scenario()->RunningTime, ScenarioResult);
            return {};
        }

        const std::vector<MCUnit> end = Units();
        REQUIRE_EQ(end.size(), start.size());

        for (size_t i = 0; i < end.size(); ++i)
        {
            const double went = (end[i].At - start[i].At).Magnitude();
            std::cout << std::format("  unit {} went {:.0f}\n", end[i].PartId, went);

            // Another map's units may have only a jump out of where they drop.
            if (!MCTest::Option(MapOption).has_value())
            {
                CHECK(went > MCTerrain::MetersPerVertex);
            }
        }

        if (!Watch.Start.empty())
        {
            std::cout << std::format(
                "  the map's computer units: {} of {} moved, {} fired {} shots; past 1998's 24, {} "
                "moved and {} fired\n",
                Watch.Moved.size(), Watch.Start.size(), Watch.Fired.size(), Watch.Shots,
                MCComputerWatch::Past1998(Watch.Moved), MCComputerWatch::Past1998(Watch.Fired));
        }

        return end;
    }

    /// <summary>Writes <paramref name="text"/> as the file <paramref name="path"/>, whole once it's there.</summary>
    void Say(const std::filesystem::path& path, std::string_view text)
    {
        std::filesystem::path unfinished = path;
        unfinished += ".part";
        std::ofstream(unfinished) << text;
        std::filesystem::rename(unfinished, path);
    }

    /// <summary>
    /// The match's results, then DONE: back at the LAN games, nothing said over them. The results' players by kills.
    /// </summary>
    std::string Leave()
    {
        PlayTo("the results", [] { return Over() && Mission()->ResultsUp(); });
        const auto results = MCRemadeTest::OnTop<MCResultsScreen>(MCRemadeTest::MCLayer::Mission);
        REQUIRE(results != nullptr);
        // Port-only (Redux HD): and the Renegades' line, where the map has them.
        CHECK_EQ(results->Places().size(), Players + (RenegadesMatch ? 1 : 0));
        CHECK_EQ(std::ranges::count_if(results->Places(), [](const MCResultsScreen::MCPlaceRow& place)
                                       { return place.Name == MCRenegadesName; }),
                 RenegadesMatch ? 1 : 0);
        std::string places;

        for (const MCResultsScreen::MCPlaceRow& place : results->Places())
        {
            places += std::format("{} {} {} {}\n", place.At, place.Name, place.Kills, place.Side);
        }

        std::cout << std::format("  the results:\n{}", places);

        results->MoveOn();
        PlayTo("the LAN games", [] { return MCTestGuest::OnLan(); });
        CHECK(Scenario() == nullptr);
        CHECK(MCTestGuest::DialogText().empty());
        return places;
    }

    /// <summary>The guest's game: joins the host's room, plays, and says where its game has the match's units.</summary>
    void PlayAsGuest(const std::filesystem::path& folder, std::string_view port)
    {
        HostEnded = folder / HostEndedSignal;
        REQUIRE(MCTestGame::StartLogistics());
        MCTestGuest::OpenLan();
        PlayTo("the host's room", [&folder] { return std::filesystem::exists(folder / HostingSignal); });
        MCTestGuest::JoinFromLan(port, GuestName);
        IntoTheBattle();
        const std::vector<MCUnit> end = Battle();

        // Port-only (Redux HD): what it saw of the Renegades, however the battle ended (they may end it).
        if (RenegadesMatch)
        {
            Say(folder / GuestRenegadesFile, RenegadesWatch.Said());
        }

        if (!Over())
        {
            std::string units;

            for (const MCUnit& unit : end)
            {
                units += std::format("{} {} {}\n", unit.PartId, unit.At.X, unit.At.Y);
            }

            Say(folder / GuestComputerFile, Watch.Said());

            Say(folder / GuestUnitsFile, units);
        }

        Say(folder / GuestPlacesFile, Leave());
    }

    /// <summary>
    /// Where this game had the units at the battle's end (<paramref name="units"/>) against where the guest's had them
    /// then: the players' within a tile, standing still; the map's computer units, which may be on the move, within
    /// <see cref="MovingApartTiles"/>.
    /// </summary>
    void CompareUnits(const std::filesystem::path& file, const std::vector<MCUnit>& units)
    {
        std::ifstream theirs(file);

        for (const MCUnit& unit : units)
        {
            MCUnit seen;
            REQUIRE(theirs >> seen.PartId >> seen.At.X >> seen.At.Y);
            CHECK_EQ(seen.PartId, unit.PartId);
            const auto mover = std::dynamic_pointer_cast<MCMover>(ObjectList()->FindObjectFromPart(unit.PartId));
            const bool computer = mover != nullptr && IsComputerUnit(*mover);
            const float apart = std::hypot(unit.At.X - seen.At.X, unit.At.Y - seen.At.Y);
            std::cout << std::format("  {} {} stands {:.0f} apart in the two games\n",
                                     computer ? "computer unit" : "unit", unit.PartId, apart);
            CHECK(apart < MCTerrain::MetersPerVertex * (computer ? MovingApartTiles : 1.0f));
        }
    }

    /// <summary>
    /// That both games saw the map's computer units move and fight (this one's <see cref="Watch"/>, the guest's in
    /// <paramref name="file"/>): some went more than a tile, and some fired.
    /// </summary>
    void CompareComputerUnits(const std::filesystem::path& file)
    {
        size_t moved = 0;
        size_t fired = 0;
        int32_t shots = 0;
        size_t movedPast = 0;
        size_t firedPast = 0;
        std::ifstream theirs(file);
        REQUIRE(theirs >> moved >> fired >> shots >> movedPast >> firedPast);
        std::cout << std::format(
            "  the guest's game saw {} of them move, {} fire {} shots; past 1998's 24, {} move and "
            "{} fire\n",
            moved, fired, shots, movedPast, firedPast);
        CHECK(!Watch.Moved.empty());
        CHECK(!Watch.Fired.empty());
        CHECK(moved > 0);
        CHECK(fired > 0);

        // More units than 1998's messages number: both games saw those past its 24 move and fire.
        if (MultiPlayer()->NumMovers > MCMultiPlayer::MaxMovers1998)
        {
            CHECK(MCComputerWatch::Past1998(Watch.Moved) > 0);
            CHECK(MCComputerWatch::Past1998(Watch.Fired) > 0);
            CHECK(movedPast > 0);
            CHECK(firedPast > 0);
        }
    }

    /// <summary>
    /// Port-only (Redux HD): that a game (<paramref name="who"/>'s) saw the turrets and the Renegades' guards fight as the
    /// Renegades do: theirs at both teams' units and never at each other; the turrets the host captured for its side,
    /// the Inner Sphere (team 1), at the guest's and at the guards; a team's turrets never at their own team.
    /// </summary>
    void CheckRenegadesShots(std::string_view who, const MCRenegadesWatch& watch)
    {
        MCTest::Scope scope(std::format("{}'s game: {}", who, watch.Described()));
        const std::array<int32_t, ShotSideCount>& renegadeTurrets = watch.TurretShots[RenegadeShots];
        CHECK(renegadeTurrets[InnerSphereShots] > 0);
        CHECK(renegadeTurrets[ClanShots] > 0);
        CHECK_EQ(renegadeTurrets[RenegadeShots], 0);
        CHECK(watch.GuardShots[InnerSphereShots] > 0);
        CHECK(watch.GuardShots[ClanShots] > 0);
        CHECK_EQ(watch.GuardShots[RenegadeShots], 0);
        CHECK(watch.TurretShots[InnerSphereShots][ClanShots] > 0);
        CHECK(watch.TurretShots[InnerSphereShots][RenegadeShots] > 0);
        CHECK_EQ(watch.TurretShots[InnerSphereShots][InnerSphereShots], 0);
        CHECK_EQ(watch.TurretShots[ClanShots][ClanShots], 0);
    }

    /// <summary>Port-only (Redux HD): both games' <see cref="CheckRenegadesShots"/>, the guest's from <paramref name="file"/>.</summary>
    void CompareRenegades(const std::filesystem::path& file)
    {
        MCRenegadesWatch theirs;
        std::ifstream said(file);

        for (std::array<int32_t, ShotSideCount>& row : theirs.TurretShots)
        {
            for (int32_t& shots : row)
            {
                REQUIRE(said >> shots);
            }
        }

        for (int32_t& shots : theirs.GuardShots)
        {
            REQUIRE(said >> shots);
        }

        std::cout << std::format("  the guest's game saw: {}\n", theirs.Described());
        CheckRenegadesShots(HostName, RenegadesWatch);
        CheckRenegadesShots(GuestName, theirs);
    }

    /// <summary>
    /// Destroys <paramref name="units"/> as weapon fire from this game's first unit does, on the server, which sends the
    /// hits to the other game.
    /// </summary>
    void Destroy(const std::vector<std::shared_ptr<MCMover>>& units)
    {
        for (const std::shared_ptr<MCMover>& unit : units)
        {
            MCWeaponShotInfo shot;
            const int32_t location = unit->ObjectClass == MCObjectClass::BattleMech ? MechCenterTorso : 0;

            for (int32_t shots = 0; shots < MostShots && unit->IsDisabled() == 0; ++shots)
            {
                shot.Init(Side(true).front(), 0, ShotDamage, location, 0.0f);
                unit->HandleWeaponHit(shot, 1);
            }

            CHECK(unit->IsDisabled() != 0);
        }
    }

    /// <summary>
    /// The match ended as its server ends it: the guest's units destroyed, its mission's script saying so; a map whose
    /// script goes on (its objectives are others) ended with neither side the winner, as a script's end is sent.
    /// </summary>
    void EndTheMatch()
    {
        const std::vector<std::shared_ptr<MCMover>> guests = Side(false);
        Destroy(guests);
        std::vector<std::shared_ptr<MCMover>> guards;
        std::ranges::copy_if(ComputerUnits(), std::back_inserter(guards),
                             [&guests](const std::shared_ptr<MCMover>& unit)
                             { return unit->GetTeam() == guests.front()->GetTeam() && unit->IsDisabled() == 0; });

        // Port-only (Redux HD): the map's computer units fight for the guest's side, and its script counts them with it:
        // the side stands while they do.
        if (!guards.empty())
        {
            const float standing = Scenario()->RunningTime + ScriptEndSeconds;
            PlayTo("the side's computer units standing for it",
                   [standing] { return Over() || Scenario()->RunningTime >= standing; });
            CHECK(!Over());
            std::cout << std::format("  the guest's side stands by its {} computer units; they're destroyed too\n",
                                     guards.size());
            Destroy(guards);
        }

        // Port-only (Redux HD): the Renegades are no player's side: the script ends the match with guards standing.
        const int32_t standing = RenegadesStanding();
        const float until = Scenario()->RunningTime + ScriptEndSeconds;
        PlayTo("the script's end", [until] { return Over() || Scenario()->RunningTime >= until; });
        std::cout << (Over() ? std::format("  the script ended the match, result {}\n", ScenarioResult)
                             : std::string("  the script went on with a side gone: the test ends the match\n"));

        if (RenegadesMatch)
        {
            std::cout << std::format("  {} of the Renegades' guards stood as the guest's side fell\n", standing);
            CHECK(standing > 0);
            CHECK(Over());
        }

        if (!Over())
        {
            ScenarioResult = BothSidesLost;
            MultiPlayer()->SendEndScenario(static_cast<int32_t>(ScenarioResult));
        }
    }
}

/// <summary>A match map's ready-made force may name a 'Mech version the game never had (the fan map GSKothDM's Loki).</summary>
TEST_CASE_ISOLATED("logistics: a mech version the game never had is its mech's standard one")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM205101"), std::string("PM205100"));
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM204101"), std::string("PM204101"));
    CHECK_EQ(MCLogMechList::ProfileOrStandard("PM205100"), std::string("PM205100"));
}

/// <summary>
/// Two games play a LAN match, the guest's this test in its role: the host's room on the loopback, the map's data
/// checked on both, each player's 'Mechs bought and dropped, the load, a minute's battle (the units sent at each
/// other's, standing at its end in the same places on both), the guest's units destroyed and the match ended, the same
/// results on both, and each back at the LAN games. Port-only (Redux HD): on a map with the Renegades
/// (MCMatchFeature::Renegades, --match-map), both games see their turrets and guards fire at both teams and never at each
/// other, turret controls the host captures turn their turrets on the guest's side and the guards, the match end with
/// guards standing, and the Renegades' line in the results.
/// </summary>
TEST_CASE_ISOLATED("game: two games play a LAN match, from the room to the results and back")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    const std::string port(MCTest::Option(PortOption).value_or(DefaultPort));
    const std::string map(MCTest::Option(MapOption).value_or(DefaultMap));

    if (const auto folder = MCTest::Option(GuestFolderOption); folder.has_value())
    {
        PlayAsGuest(MCFileSystem::FromUtf8(*folder), port);
        return;
    }

    MCScratchFolder folder("mc_tests_match", port);
    // Before this game opens its sockets, which the peer would hold too.
    MCTestGuest::PeerProcess ann(GuestName, {{std::string(GuestFolderOption), MCFileSystem::ToUtf8(folder.Path())}});
    // Says this game's test is over when it ends, so a test that fails doesn't leave ANN's game waiting for it.
    struct MCHostEnd
    {
        std::filesystem::path Signal;
        ~MCHostEnd() { std::ofstream(Signal).put('1'); }
    } const ended{folder.Path() / HostEndedSignal};
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCTestGuest::HostFromLan(std::format("127.0.0.1:{}", port), HostName, GameName, Players);
    PlayTo("the room", MCTestGuest::InRoom);
    std::ofstream(folder.Path() / HostingSignal).put('1');

    // ANN's game in the room, and in the group the host's inquiries go to.
    PlayTo("the guest", [&ann] { return MCTestGuest::PlayerNamed(GuestName) != nullptr || ann.Ended(); });
    REQUIRE(MCTestGuest::PlayerNamed(GuestName) != nullptr);
    const uint32_t guest = MCTestGuest::PlayerNamed(GuestName)->Id;
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    PlayTo("the guest in the room",
           [&]
           {
               const std::shared_ptr<MCFidpGroup> everyone = manager.GetGroup(MultiPlayer()->AllPlayerGroupID);
               return MCTestGuest::RoomShowsReady(guest) && everyone != nullptr &&
                      std::ranges::contains(everyone->Players, guest);
           });

    // The map picked, its file and the game's data the same on both.
    MCRoomModel& room = GlobalLog()->Room;
    room.Assign(manager.MyPlayerID, 1, 0);
    room.Assign(guest, 2, 0);
    room.ChooseMission(map);
    PlayTo("the map's data check", [&room] { return room.CanStart && MCTestGuest::DialogText().empty(); });
    CHECK(!room.MissionFile.empty());
    const MCGuiHandle<MCRoomScreen> screen = RoomScreen();
    REQUIRE(screen);
    PlayTo("BEGIN PLANNING", [&screen] { return screen->Seen().CanBegin; });
    screen->PressBegin();

    IntoTheBattle();
    const std::vector<MCUnit> end = Battle();

    if (!Over())
    {
        const std::filesystem::path guestUnits = folder.Path() / GuestUnitsFile;
        PlayTo("the guest's units", [&guestUnits] { return std::filesystem::exists(guestUnits) || Over(); });

        if (!Over())
        {
            CompareUnits(guestUnits, end);

            if (!Watch.Start.empty())
            {
                CompareComputerUnits(folder.Path() / GuestComputerFile);
            }

            if (RenegadesMatch)
            {
                CompareRenegades(folder.Path() / GuestRenegadesFile);
            }

            EndTheMatch();
        }
    }
    else if (RenegadesMatch)
    {
        // Port-only (Redux HD): the Renegades ended the battle, a players' team gone to their guards and turrets: the
        // script ended the match with guards standing.
        const int32_t standing = RenegadesStanding();
        std::cout << std::format("  {} of the Renegades' guards stand\n", standing);
        CHECK(standing > 0);
        const std::filesystem::path guestSaw = folder.Path() / GuestRenegadesFile;
        PlayTo("the guest's shots seen", [&guestSaw] { return std::filesystem::exists(guestSaw); });
        CompareRenegades(guestSaw);
    }

    const std::string places = Leave();
    CHECK(ann.Passed(MCTest::Option(MapOption).has_value()));
    std::ifstream guestPlaces(folder.Path() / GuestPlacesFile);
    CHECK_EQ(std::string(std::istreambuf_iterator<char>(guestPlaces), {}), places);
}
