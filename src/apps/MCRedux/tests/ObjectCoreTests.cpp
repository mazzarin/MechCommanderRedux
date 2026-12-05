#include "stdafx.h"
#include "MCTest.h"
#include "main/MCGameContext.h"
#include "network/MCMatchFeatures.h"
#include "mission/MCScenario.h"
#include "object/MCBattleMech.h"
#include "object/MCBigGameObject.h"
#include "object/MCCollisionGrid.h"
#include "object/MCCollisionSystem.h"
#include "object/MCContactSystem.h"
#include "object/MCForces.h"
#include "object/MCObjectSystem.h"
#include "object/MCObjectType.h"
#include "object/MCObjectTypeManager.h"
#include "object/MCSensorSystem.h"
#include "object/MCSortList.h"
#include "object/MCTeam.h"
#include "terrain/MCTerrain.h"
#include <algorithm>
#include <numeric>
#include <random>

namespace
{
    /// <summary>A test context with the forces (no allied team) and a contact system of its own.</summary>
    class ContactWorld
    {
    public:
        /// <summary>The teams, and (Redux HD) the Renegades' when <paramref name="renegades"/>.</summary>
        explicit ContactWorld(bool renegades = false)
        {
            _Scope.Context().SetForces(std::make_unique<MCForces>(false, renegades));
            _Scope.Context().SetContactSystem(std::make_unique<MCContactSystem>(8));
        }

        /// <summary>A big object (part <paramref name="partId"/>) at x = <paramref name="x"/>, with a potential
        /// contact of the manager's.</summary>
        std::shared_ptr<MCPotentialContact> AddObject(int32_t partId, float x, int32_t alignment)
        {
            auto object = std::make_shared<MCBigGameObject>();
            object->SetPartId(partId);
            object->Position = MCVector3D(x, 0.0f, 0.0f);
            object->SetAlignment(alignment);
            std::shared_ptr<MCPotentialContact> contact =
                PotentialContactManager().Add(MCPotentialContactType::InnerSphere, *object, 0);
            Objects.push_back(std::move(object));
            return contact;
        }

        std::vector<std::shared_ptr<MCBigGameObject>> Objects;

    private:
        MCTestContextScope _Scope;
    };

    /// <summary>A game object of class <paramref name="objectClass"/> at (x, y) that takes part in collisions.</summary>
    std::shared_ptr<MCGameObject> CollidingObject(std::shared_ptr<MCObjectType> type, MCObjectClass objectClass,
                                                  float x, float y)
    {
        auto object = std::make_shared<MCGameObject>();
        object->ObjectClass = objectClass;
        object->ObjType = std::move(type);
        object->CollisionsOn = 1;
        object->Position = MCVector3D(x, y, 0.0f);
        return object;
    }

    /// <summary>An object type that notes each pair of its objects the collision system finds touching, and lets them
    /// be.</summary>
    class TouchNotingType final : public MCObjectType
    {
    public:
        int HandleCollision(MCGameObject& collidee, MCGameObject& collider) override
        {
            Touches.emplace(&collidee, &collider);
            return 0;
        }

        std::set<std::pair<const MCGameObject*, const MCGameObject*>> Touches;
    };

    /// <summary>The pairs a grid checks, each as (lower index, higher index) into <paramref name="objects"/>.</summary>
    std::set<std::pair<size_t, size_t>> CheckedPairs(const MCCollisionGrid& grid,
                                                     const std::vector<std::shared_ptr<MCGameObject>>& objects)
    {
        std::set<std::pair<size_t, size_t>> pairs;
        grid.CheckPairs(
            [&](MCGameObject& first, MCGameObject& second)
            {
                const auto index = [&](MCGameObject& object)
                {
                    return static_cast<size_t>(std::ranges::find_if(objects,
                                                                    [&object](const std::shared_ptr<MCGameObject>& held)
                                                                    { return held.get() == &object; }) -
                                               objects.begin());
                };

                pairs.insert(std::minmax(index(first), index(second)));
            });
        return pairs;
    }
}

TEST_CASE("forces: the clan fights alone, the Inner Sphere and its allies share a side")
{
    MCTestContextScope scope;
    scope.Context().SetForces(std::make_unique<MCForces>(true));
    REQUIRE(ClanTeam() != nullptr);
    REQUIRE(InnerSphereTeam() != nullptr);
    REQUIRE(AlliedTeam() != nullptr);
    CHECK_EQ(ClanTeam()->Alignment, -1);
    CHECK_EQ(InnerSphereTeam()->Alignment, 1);
    CHECK_EQ(AlliedTeam()->Alignment, 1);
    CHECK(TeamById(MCForces::ClanId) == ClanTeam());
    CHECK(HomeTeam() == nullptr);

    // Commanders exist as the scenario makes them; past them there are none.
    Forces().MakeCommanders(3);
    CHECK_EQ(NumCommanders(), 3);
    CHECK(CommanderById(2) != nullptr);
    CHECK(CommanderById(3) == nullptr);
    CHECK(CommanderById(-1) == nullptr);

    scope.Context().SetForces(std::make_unique<MCForces>(false));
    CHECK(AlliedTeam() == nullptr);
}

/// <summary>
/// A team's line-of-sight and sensor contacts are lists of contact ids, each contact knowing its slot. Taking one out
/// moves the last into its slot. The original's lists held 500, and its line-of-sight list checked the sensor list's
/// count (OB-146); the port's grow.
/// </summary>
TEST_CASE("team contacts: contacts come and go by slot, past the original's 500")
{
    ContactWorld world;
    std::shared_ptr<MCTeam> team = InnerSphereTeam();
    std::vector<std::shared_ptr<MCPotentialContact>> contacts;

    for (int32_t i = 0; i < 600; i++)
    {
        contacts.push_back(world.AddObject(0x200 + i, static_cast<float>(i), -1));
        team->AddLosContact(*contacts.back());
    }

    REQUIRE_EQ(team->NumLosContacts(), 600);
    CHECK_EQ(team->NumSensorContacts(), 0);
    CHECK_EQ(contacts[599]->TeamSlot[team->Id], 599);

    // The last fills the gap.
    team->RemoveLosContact(*contacts[10]);
    CHECK_EQ(team->NumLosContacts(), 599);
    CHECK_EQ(contacts[10]->TeamSlot[team->Id], -1);
    CHECK_EQ(contacts[599]->TeamSlot[team->Id], 10);
    CHECK_EQ(team->LosContacts()[10], contacts[599]->Id);

    // A sensor contact goes in the other list, its slot its own.
    team->AddSensorContact(*contacts[10]);
    CHECK_EQ(team->NumSensorContacts(), 1);
    CHECK_EQ(contacts[10]->TeamSlot[team->Id], 0);

    // Every slot still names its contact.
    for (int32_t slot = 0; slot < team->NumLosContacts(); slot++)
    {
        MCTest::Scope at("slot " + std::to_string(slot));
        CHECK_EQ(PotentialContactManager().Contact(team->LosContacts()[slot]).TeamSlot[team->Id], slot);
    }
}

/// <summary>
/// getContacts lists a team's contacts, enemies only when asked, sorted by distance (nearest first). The original
/// sorted them in a 200-entry list, so past 200 contacts the rest stayed unsorted (OB-143); the port sorts them all.
/// </summary>
TEST_CASE("team contacts: getContacts keeps the enemies and sorts every contact by distance")
{
    ContactWorld world;
    std::shared_ptr<MCTeam> team = InnerSphereTeam();
    constexpr int32_t count = 250;

    // Found farthest first; every fifth is a friend.
    for (int32_t i = 0; i < count; i++)
    {
        team->AddLosContact(*world.AddObject(0x200 + i, static_cast<float>(count - i) * 10.0f, i % 5 == 0 ? 1 : -1));
    }

    const auto looker = std::make_shared<MCGameObject>();
    std::vector<int32_t> found(count);
    REQUIRE_EQ(team->GetContacts(*looker, found, 0, 2), count);

    // Nearest first: the last found comes first.
    for (int32_t i = 0; i < count; i++)
    {
        MCTest::Scope at("place " + std::to_string(i));
        CHECK_EQ(found[i], 0x200 + count - 1 - i);
    }

    // Enemies only (criteria bit 1): the friends are left out, the order unsorted with sort type 0.
    const int32_t enemies = team->GetContacts(*looker, found, 1, 0);
    CHECK_EQ(enemies, count - count / 5);
    CHECK_EQ(found[0], 0x201);
    CHECK_EQ(found[3], 0x204);
    CHECK_EQ(found[4], 0x206);
}

/// <summary>
/// getContacts gives a script's array no more contacts than it holds, the nearest first, and leaves what lies past it
/// alone. The original wrote every contact found into it, past its end once the team's contacts outnumbered it (a long
/// match on the Starbase against the orders' 255-entry list) (OB-276).
/// </summary>
TEST_CASE("team contacts: getContacts fills a script's array no further than it holds, the nearest first")
{
    ContactWorld world;
    std::shared_ptr<MCTeam> team = InnerSphereTeam();
    constexpr int32_t count = 300;
    constexpr size_t held = 255;
    constexpr int32_t guard = -7;

    // Found farthest first, all enemies.
    for (int32_t i = 0; i < count; i++)
    {
        team->AddLosContact(*world.AddObject(0x200 + i, static_cast<float>(count - i) * 10.0f, -1));
    }

    // The array is backed by room for every contact and more, so the original's overrun stays in the test's memory and
    // fails the guards' checks rather than corrupting the heap.
    const auto looker = std::make_shared<MCGameObject>();
    std::vector<int32_t> array(static_cast<size_t>(count) + 8, guard);
    const std::span<int32_t> script = std::span(array).first(held);

    // Sorted by distance: the 255 nearest, nearest first.
    REQUIRE_EQ(team->GetContacts(*looker, script, 1, 2), static_cast<int32_t>(held));

    for (size_t i = 0; i < held; i++)
    {
        MCTest::Scope at("place " + std::to_string(i));
        CHECK_EQ(array[i], 0x200 + count - 1 - static_cast<int32_t>(i));
    }

    // Unsorted: the first 255 in the list's order.
    REQUIRE_EQ(team->GetContacts(*looker, script, 1, 0), static_cast<int32_t>(held));
    CHECK_EQ(array[0], 0x200);
    CHECK_EQ(array[held - 1], 0x200 + static_cast<int32_t>(held) - 1);

    for (size_t i = held; i < array.size(); i++)
    {
        MCTest::Scope at("past the array, " + std::to_string(i));
        CHECK_EQ(array[i], guard);
    }
}

/// <summary>
/// Port-only (Redux HD): the Renegades' side (MCRenegadesAlignment) is an enemy contact of both teams; no side's (0)
/// of neither, as before.
/// </summary>
TEST_CASE("team contacts: getContacts counts the Renegades' side an enemy of both teams")
{
    ContactWorld world;
    const std::array<int32_t, 4> sides = {1, -1, 0, MCRenegadesAlignment};

    for (size_t i = 0; i < sides.size(); i++)
    {
        const std::shared_ptr<MCPotentialContact> contact =
            world.AddObject(0x200 + static_cast<int32_t>(i), 10.0f * static_cast<float>(i), sides[i]);
        InnerSphereTeam()->AddLosContact(*contact);
        ClanTeam()->AddLosContact(*contact);
    }

    const auto looker = std::make_shared<MCGameObject>();
    std::vector<int32_t> found(sides.size());
    REQUIRE_EQ(InnerSphereTeam()->GetContacts(*looker, found, 1, 0), 2);
    CHECK_EQ(found[0], 0x201);
    CHECK_EQ(found[1], 0x203);
    REQUIRE_EQ(ClanTeam()->GetContacts(*looker, found, 1, 0), 2);
    CHECK_EQ(found[0], 0x200);
    CHECK_EQ(found[1], 0x203);
}

/// <summary>
/// Port-only (Redux HD): in a match whose map needs MCMatchFeature::Renegades, the Renegades are a team of their own
/// (id 3, MCRenegadesAlignment), whose enemy contacts are both teams' and neither no side's nor their own; both teams
/// count theirs, as before. Alignments are at war two or more apart, no side's with no one.
/// </summary>
TEST_CASE("team contacts: the Renegades' team counts both teams its enemies, and both teams count the Renegades")
{
    ContactWorld world(true);
    const std::shared_ptr<MCTeam> renegades = RenegadesTeam();
    REQUIRE(renegades != nullptr);
    CHECK_EQ(renegades->Id, MCForces::RenegadesId);
    CHECK_EQ(renegades->Alignment, MCRenegadesAlignment);
    CHECK(AlliedTeam() == nullptr);
    const std::array<int32_t, 4> sides = {1, -1, 0, MCRenegadesAlignment};

    for (size_t i = 0; i < sides.size(); i++)
    {
        const std::shared_ptr<MCPotentialContact> contact =
            world.AddObject(0x200 + static_cast<int32_t>(i), 10.0f * static_cast<float>(i), sides[i]);

        for (const std::shared_ptr<MCTeam>& team : {InnerSphereTeam(), ClanTeam(), renegades})
        {
            team->AddLosContact(*contact);
        }
    }

    // The team's slot in the contacts' per-team arrays is its own.
    CHECK_EQ(PotentialContactManager().Contact(renegades->LosContacts()[2]).TeamSlot[MCForces::RenegadesId], 2);
    const auto looker = std::make_shared<MCGameObject>();
    std::vector<int32_t> found(sides.size());
    REQUIRE_EQ(renegades->GetContacts(*looker, found, 1, 0), 2);
    CHECK_EQ(found[0], 0x200);
    CHECK_EQ(found[1], 0x201);
    REQUIRE_EQ(InnerSphereTeam()->GetContacts(*looker, found, 1, 0), 2);
    CHECK_EQ(found[1], 0x203);
    REQUIRE_EQ(ClanTeam()->GetContacts(*looker, found, 1, 0), 2);
    CHECK_EQ(found[1], 0x203);

    // Who is at war with whom.
    CHECK(MCAtWar(1, -1));
    CHECK(MCAtWar(MCRenegadesAlignment, 1));
    CHECK(MCAtWar(-1, MCRenegadesAlignment));
    CHECK(!MCAtWar(MCRenegadesAlignment, MCRenegadesAlignment));
    CHECK(!MCAtWar(0, MCRenegadesAlignment));
    CHECK(!MCAtWar(1, 0));
    // Their units mark their own bits; no side's none.
    CHECK_EQ(MCTerrain::SeenBy(MCRenegadesAlignment), MCTerrain::SeenByRenegades);
    CHECK_EQ(MCTerrain::SeenBy(1), MCTerrain::SeenByInnerSphere);
    CHECK_EQ(MCTerrain::SeenBy(-1), MCTerrain::SeenByClan);
    CHECK_EQ(MCTerrain::SeenBy(0), 0);
}

/// <summary>
/// A team's status count (the mission scripts' force checks, objectStatusCount) counts each roster part's mover by its
/// state, and skips a part whose mover is gone, as a mission started without logistics leaves inactive player parts.
/// </summary>
TEST_CASE("team: a status count skips a roster part whose mover is gone")
{
    MCTestContextScope scope;
    scope.Context().SetForces(std::make_unique<MCForces>(false));
    const std::shared_ptr<MCTeam> team = InnerSphereTeam();
    REQUIRE(team != nullptr);

    // Part FirstPartId has an awake mover in play; the part after it has none.
    const auto mover = std::make_shared<MCBattleMech>();
    mover->SetExists(1);
    mover->SetAwake(1);
    constexpr size_t MoverSlot = 0;
    MoverRoster[MoverSlot] = mover;
    team->Roster = {MCMover::FirstPartId, MCMover::FirstPartId + 1};

    constexpr size_t StatusSlots = 9; // as objectStatusCount's array
    constexpr size_t InPlayStatus = 0;
    std::array<int32_t, StatusSlots> counts{};
    team->StatusCount(counts);
    CHECK_EQ(counts[InPlayStatus], 1);
    CHECK_EQ(std::accumulate(counts.begin(), counts.end(), 0), 1);
    MoverRoster[MoverSlot].reset();
}

/// <summary>
/// Port-only (Redux HD): a match map's third side alongside a team (MCMatchFeature::AlliedSide) makes no team of its own:
/// its units join their ally's team, on its side, sharing its eyes; as both teams' enemy, the Renegades' team on side 3.
/// </summary>
TEST_CASE("team contacts: a third side alongside a team joins that team, on its side")
{
    for (const int32_t ally : {MCForces::InnerSphereId, MCForces::ClanId})
    {
        MCTest::Scope scope(std::format("alongside team {}", ally));
        MCTestContextScope context;
        context.Context().SetForces(
            std::make_unique<MCForces>(false, true, MCThirdSide{.Name = "Pirates", .Ally = ally}));
        CHECK(RenegadesTeam() == nullptr);
        REQUIRE(ThirdSideTeam() != nullptr);
        CHECK(ThirdSideTeam() == TeamById(ally));
        CHECK_EQ(ThirdSideAlignment(), TeamById(ally)->Alignment);
        CHECK_EQ(Forces().ThirdSide.Name, std::string("Pirates"));
    }

    ContactWorld world(true);
    REQUIRE(RenegadesTeam() != nullptr);
    CHECK(ThirdSideTeam() == RenegadesTeam());
    CHECK_EQ(ThirdSideAlignment(), MCRenegadesAlignment);
    CHECK_EQ(Forces().ThirdSide.Name, std::string(MCRenegadesName));
}

/// <summary>A sensor's contacts are ids with slots too; the original held 200 and missed the rest (OB-145).</summary>
TEST_CASE("sensors: a sensor holds every contact in range, past the original's 200")
{
    ContactWorld world;
    std::shared_ptr<MCSensorSystem> sensor = SensorSystemManager().NewSensor();
    REQUIRE(sensor != nullptr);
    sensor->TeamIndex = MCForces::InnerSphereId;
    std::vector<std::shared_ptr<MCPotentialContact>> contacts;

    for (int32_t i = 0; i < 250; i++)
    {
        contacts.push_back(world.AddObject(0x200 + i, static_cast<float>(i), -1));
        sensor->AddSensorContact(*contacts.back());
    }

    REQUIRE_EQ(sensor->NumContacts(), 250);
    CHECK_EQ(contacts[249]->SensorSlot(sensor->Id), 249);
    CHECK_EQ(contacts[249]->NumSensors[MCForces::InnerSphereId], 1);

    // Added twice, counted once.
    sensor->AddSensorContact(*contacts[0]);
    CHECK_EQ(sensor->NumContacts(), 250);

    sensor->RemoveSensorContact(*contacts[0]);
    CHECK_EQ(sensor->NumContacts(), 249);
    CHECK_EQ(contacts[0]->SensorSlot(sensor->Id), -1);
    CHECK_EQ(contacts[0]->NumSensors[MCForces::InnerSphereId], 0);
    CHECK_EQ(contacts[249]->SensorSlot(sensor->Id), 0);
}

/// <summary>
/// Each mission's sensors stagger their first scans by the sensors alive before them, so a mission played again
/// scans as soon as the first time. (The port once counted every sensor ever made, so each restart put off the
/// radar 6.5 s more.)
/// </summary>
TEST_CASE("sensors: a mission played again scans as soon as the first time")
{
    constexpr size_t missions = 3;
    std::array<float, missions> firstScan{};
    std::array<float, missions> lastScan{};

    for (size_t mission = 0; mission < missions; mission++)
    {
        ContactWorld world;
        firstScan[mission] = SensorSystemManager().Sensor(0).NextScanTime;
        lastScan[mission] = SensorSystemManager().Sensor(MCSensorSystemManager::InitialSensors - 1).NextScanTime;
    }

    for (size_t mission = 1; mission < missions; mission++)
    {
        CHECK_EQ(firstScan[mission], firstScan[0]);
        CHECK_EQ(lastScan[mission], lastScan[0]);
    }
}

TEST_CASE("contacts: the manager hands out contacts lowest id first, reuses freed ones and grows")
{
    ContactWorld world;
    std::shared_ptr<MCPotentialContact> first = world.AddObject(0x200, 0.0f, -1);
    std::shared_ptr<MCPotentialContact> second = world.AddObject(0x201, 0.0f, -1);
    CHECK_EQ(first->Id, 0);
    CHECK_EQ(second->Id, 1);
    CHECK_EQ(PotentialContactManager().List(MCPotentialContactType::InnerSphere).size(), 2u);

    PotentialContactManager().Remove(*first);
    CHECK_EQ(PotentialContactManager().List(MCPotentialContactType::InnerSphere).size(), 1u);
    CHECK_EQ(world.AddObject(0x202, 0.0f, -1)->Id, 0);

    // Past the scenario's MaxPotentialContacts (8 here) the pool grows.
    for (int32_t i = 0; i < 10; i++)
    {
        world.AddObject(0x203 + i, 0.0f, -1);
    }

    CHECK_EQ(PotentialContactManager().List(MCPotentialContactType::InnerSphere).size(), 12u);
}

/// <summary>
/// The collision system checks the objects of the object queue's first three lists (the loose objects and both teams'
/// mechs), as the original's, and the later lists' not. Port-only (Redux HD): in a match whose map needs
/// MCMatchFeature::Renegades, it checks the Renegades' movers on their list too, so a turret meets (and targets) them
/// as it does the teams'.
/// </summary>
TEST_CASE("collision system: the Renegades' movers meet the loose objects, as both teams' do")
{
    MCTestContextScope scope;
    scope.Context().SetObjectSystem(std::make_shared<MCObjectSystem>(std::make_unique<MCObjectTypeManager>()));
    ObjectSystem()->AddRenegadesList();
    // The turret wider than a cell (a giant, checked with every object), the units in cells far apart, so no two
    // units are checked together (two movers meet by their terrain vertex, which this world hasn't).
    const auto turretType = std::make_shared<TouchNotingType>();
    turretType->ExtentRadius = 250.0f;
    const auto unitType = std::make_shared<TouchNotingType>();
    unitType->ExtentRadius = 10.0f;
    const std::shared_ptr<MCGameObject> turret = CollidingObject(turretType, MCObjectClass::Turret, 0.0f, 0.0f);
    const std::shared_ptr<MCGameObject> clan = CollidingObject(unitType, MCObjectClass::BattleMech, -200.0f, 0.0f);
    const std::shared_ptr<MCGameObject> renegade = CollidingObject(unitType, MCObjectClass::BattleMech, 200.0f, 0.0f);
    const std::shared_ptr<MCGameObject> icon = CollidingObject(unitType, MCObjectClass::BattleMech, 0.0f, 200.0f);
    ObjectList()->DefaultList().Add(turret);
    ClanMechList()->Add(clan);
    RenegadesMechList()->Add(renegade);
    ObjectList()->FindList(MCObjectSystem::IconListName)->Add(icon);

    // A grid of 4 x 4 cells of 100 around the origin.
    MCCollisionSystem collisions(4, 100);
    collisions.CheckObjects();

    CHECK(turretType->Touches.contains({turret.get(), clan.get()}));
    CHECK(turretType->Touches.contains({turret.get(), renegade.get()}));
    CHECK(unitType->Touches.contains({renegade.get(), turret.get()}));
    CHECK(!turretType->Touches.contains({turret.get(), icon.get()}));
    CHECK(!unitType->Touches.contains({icon.get(), turret.get()}));
}

/// <summary>
/// The collision grid files each object in its cell (giants, wider than a cell, apart) and checks every pair in a
/// cell, with the cells to the right, below and below-right, and every object with the giants. The cell below-left is
/// never checked (OB-147). Turrets and gates never collide among themselves.
/// </summary>
TEST_CASE("collision grid: neighbouring cells and giants are checked, the cell below-left is not")
{
    // A 4 x 4 grid of 100-unit cells around the origin: cell (row, col) spans x from col * 100 - 250.
    MCCollisionGrid grid(4, 100);
    const auto small = std::make_shared<MCObjectType>();
    small->ExtentRadius = 10.0f;
    const auto giant = std::make_shared<MCObjectType>();
    giant->ExtentRadius = 150.0f;
    const auto cellCentre = [](int32_t index) { return static_cast<float>(index * 100 - 200); };
    std::vector<std::shared_ptr<MCGameObject>> objects;
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, cellCentre(1), cellCentre(1))); // 0: (1, 1)
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, cellCentre(2), cellCentre(1))); // 1: (1, 2)
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, cellCentre(0), cellCentre(2))); // 2: (2, 0)
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, cellCentre(3), cellCentre(3))); // 3: (3, 3)
    objects.push_back(CollidingObject(small, MCObjectClass::Turret, cellCentre(3), cellCentre(3)));     // 4: (3, 3)
    objects.push_back(CollidingObject(small, MCObjectClass::Turret, cellCentre(3), cellCentre(3)));     // 5: (3, 3)
    objects.push_back(CollidingObject(giant, MCObjectClass::BattleMech, 0.0f, 0.0f));                   // 6: giant

    for (const std::shared_ptr<MCGameObject>& object : objects)
    {
        grid.Add(*object);
    }

    REQUIRE_EQ(grid.Giants().size(), 1u);
    CHECK_EQ(grid.Cell(1, 1).size(), 1u);
    CHECK_EQ(grid.Cell(3, 3).size(), 3u);

    const std::set<std::pair<size_t, size_t>> pairs = CheckedPairs(grid, objects);
    // Side by side.
    CHECK(pairs.contains({0, 1}));
    // (1, 1) and (2, 0) touch at (1, 1)'s lower-left corner: never checked (OB-147).
    CHECK(!pairs.contains({0, 2}));
    // Far apart.
    CHECK(!pairs.contains({0, 3}));
    // In one cell, but two turrets never collide.
    CHECK(pairs.contains({3, 4}));
    CHECK(pairs.contains({3, 5}));
    CHECK(!pairs.contains({4, 5}));

    // The giant meets everyone.
    for (size_t i = 0; i < 6; i++)
    {
        MCTest::Scope at("object " + std::to_string(i));
        CHECK(pairs.contains({i, 6}));
    }

    // An object out of collisions isn't filed; clearing empties the grid.
    objects[0]->CollisionsOn = 0;
    grid.Clear();
    grid.Add(*objects[0]);
    CHECK_EQ(grid.Cell(1, 1).size(), 0u);
    CHECK(grid.Giants().empty());
}

/// <summary>
/// Port-only (Redux HD): a pair with a turret or gate is measured by distance alone (MCCollisionGrid::InReach, the
/// collision system's test for it), so the grid hands an object's pairs with turrets and gates on only when in reach,
/// a turret among the giants (its extent is its weapon's reach) included; two movers are handed on however far apart,
/// as the collision system tests them by their vertex.
/// </summary>
TEST_CASE("collision grid: an object's pairs with a turret or gate out of reach aren't handed on")
{
    // A 4 x 4 grid of 100-unit cells around the origin: cell (row, col) spans x from col * 100 - 250.
    MCCollisionGrid grid(4, 100);
    const auto small = std::make_shared<MCObjectType>();
    small->ExtentRadius = 10.0f;
    const auto reach = std::make_shared<MCObjectType>();
    reach->ExtentRadius = 150.0f;
    std::vector<std::shared_ptr<MCGameObject>> objects;
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, -100.0f, -100.0f)); // 0: cell (1, 1)
    objects.push_back(CollidingObject(small, MCObjectClass::BattleMech, 0.0f, -100.0f));    // 1: cell (1, 2)
    objects.push_back(CollidingObject(reach, MCObjectClass::Turret, -200.0f, -200.0f));     // 2: a giant
    objects.push_back(CollidingObject(small, MCObjectClass::Gate, 85.0f, -100.0f));         // 3: cell (1, 3)
    objects.push_back(CollidingObject(small, MCObjectClass::Gate, -15.0f, -100.0f));        // 4: cell (1, 2)

    for (const std::shared_ptr<MCGameObject>& object : objects)
    {
        grid.Add(*object);
    }

    REQUIRE_EQ(grid.Giants().size(), 1u);
    REQUIRE_EQ(grid.Cell(1, 2).size(), 2u);
    REQUIRE_EQ(grid.Cell(1, 3).size(), 1u);
    const std::set<std::pair<size_t, size_t>> pairs = CheckedPairs(grid, objects);
    // Two movers, side by side.
    CHECK(pairs.contains({0, 1}));
    // The turret reaches the first mover (141 from it, under 150 and 10), not the second (224).
    CHECK(pairs.contains({0, 2}));
    CHECK(!pairs.contains({1, 2}));
    CHECK(MCCollisionGrid::InReach(-100.0f, -100.0f, 10.0f, -200.0f, -200.0f, 150.0f));
    CHECK(!MCCollisionGrid::InReach(0.0f, -100.0f, 10.0f, -200.0f, -200.0f, 150.0f));
    // The second mover meets the gate 15 from it, in its own cell, not the one 85 from it in the next; the first, 85
    // from that one, doesn't meet it either. Turrets and gates never meet.
    CHECK(pairs.contains({1, 4}));
    CHECK(!pairs.contains({1, 3}));
    CHECK(!pairs.contains({0, 4}));
    CHECK(!pairs.contains({2, 3}));
    CHECK(!pairs.contains({2, 4}));
}

namespace
{
    /// <summary>The grid's pair walk as it was before the fixed giants' index (Redux HD's 2ece8c22 and 2522a065 on
    /// 1998's): every object against every giant, for <see cref="GridWalksAsBefore"/>.</summary>
    class PairWalkBefore
    {
    public:
        using Detect = std::function<void(MCGameObject&, MCGameObject&)>;

        static void Pairs(const MCCollisionGrid& grid, uint32_t cellsAcross, const Detect& detect)
        {
            const std::span<const MCCollisionGrid::MCFiled> giants = grid.Giants();

            for (size_t i = giants.size(); i-- > 0;)
            {
                Area(giants[i], giants, i, detect);
            }

            const auto width = static_cast<int32_t>(cellsAcross);

            for (int32_t row = 0; row < width; row++)
            {
                for (int32_t col = 0; col < width; col++)
                {
                    const std::span<const MCCollisionGrid::MCFiled> cell =
                        grid.Cell(static_cast<uint32_t>(row), static_cast<uint32_t>(col));

                    for (size_t i = cell.size(); i-- > 0;)
                    {
                        const MCCollisionGrid::MCFiled& object = cell[i];
                        Area(object, giants, giants.size(), detect);
                        Area(object, cell, i, detect);

                        if (col < width - 1)
                        {
                            const auto right = grid.Cell(static_cast<uint32_t>(row), static_cast<uint32_t>(col + 1));
                            Area(object, right, right.size(), detect);

                            if (row < width - 1)
                            {
                                const auto below =
                                    grid.Cell(static_cast<uint32_t>(row + 1), static_cast<uint32_t>(col + 1));
                                Area(object, below, below.size(), detect);
                            }
                        }

                        if (row < width - 1)
                        {
                            const auto below = grid.Cell(static_cast<uint32_t>(row + 1), static_cast<uint32_t>(col));
                            Area(object, below, below.size(), detect);
                        }
                    }
                }
            }
        }

    private:
        static bool NeverCollide(MCObjectClass class1, MCObjectClass class2)
        {
            const auto fixed = [](MCObjectClass c) { return c == MCObjectClass::Turret || c == MCObjectClass::Gate; };
            return (fixed(class1) && fixed(class2)) ||
                   (class1 == MCObjectClass::TrainCar && class2 == MCObjectClass::TrainCar) ||
                   (class1 == MCObjectClass::Explosion && class2 == MCObjectClass::Explosion);
        }

        static void Area(const MCCollisionGrid::MCFiled& object, std::span<const MCCollisionGrid::MCFiled> area,
                         size_t count, const Detect& detect)
        {
            bool read = false;
            float x = 0.0f;
            float y = 0.0f;
            float radius = 0.0f;

            for (size_t i = count; i-- > 0;)
            {
                const MCCollisionGrid::MCFiled& filed = area[i];

                if (NeverCollide(object.Class, filed.Class))
                {
                    continue;
                }

                if (filed.Fixed)
                {
                    if (!read)
                    {
                        const std::shared_ptr<MCGameObject> first = LockObject(object.Object);

                        if (first == nullptr)
                        {
                            return;
                        }

                        const MCVector3D position = first->GetPosition();
                        x = position.X;
                        y = position.Y;
                        radius = first->GetExtentRadius();
                        read = true;
                    }

                    if (!MCCollisionGrid::InReach(x, y, radius, filed.X, filed.Y, filed.Radius))
                    {
                        continue;
                    }
                }

                const std::shared_ptr<MCGameObject> first = LockObject(object.Object);
                const std::shared_ptr<MCGameObject> other = LockObject(filed.Object);

                if (first == nullptr || other == nullptr)
                {
                    continue;
                }

                detect(*first, *other);
                read = false;
            }
        }
    };
}

/// <summary>
/// Port-only (Redux HD): the grid meets an object with only the fixed giants (turrets and gates bigger than a cell)
/// whose reach its cell's index lists, so the Starbase's 370 turrets aren't each walked by every unit each frame. It
/// hands on the very pairs the walk before handed on, in its order, however many: over random worlds of movers, turrets
/// and gates big and small, train cars and explosions, some of a negative extent, some off the grid (never at no
/// number: MCCollisionGrid::Add's cell of a NaN place is undefined, a Fatal on x86), filed in a mixed order (moving and
/// fixed giants interleaved), with collisions that move a mover mid-walk (its place, and its cell's list, read again),
/// a small mover grown past a cell since it was filed, the index kept from frame to frame and made again when a turret
/// is added.
/// </summary>
TEST_CASE("collision grid: the fixed giants' index hands on the pairs the full walk did, in its order")
{
    constexpr uint32_t Across = 8;
    constexpr uint32_t Size = 100;
    constexpr int Worlds = 300;
    // Places from a little past the grid's edges (it spans -450 to 350), so some clamp to an edge's cells.
    static constexpr float Low = -700.0f;
    static constexpr float High = 600.0f;
    std::mt19937 random(20261205);
    const auto place = [&random] { return std::uniform_real_distribution<float>(Low, High)(random); };
    const auto pick = [&random](int n) { return std::uniform_int_distribution<int>(0, n - 1)(random); };
    size_t pairs = 0;

    for (int world = 0; world < Worlds; world++)
    {
        MCTest::Scope at("world " + std::to_string(world));
        std::vector<std::shared_ptr<MCGameObject>> objects;
        std::vector<std::shared_ptr<MCObjectType>> types;
        // A type of its own for each object, so an extent can be anything up to a turret's reach.
        const auto add = [&](MCObjectClass objectClass, float radius, float x, float y)
        {
            auto type = std::make_shared<MCObjectType>();
            type->ExtentRadius = radius;
            types.push_back(type);
            objects.push_back(CollidingObject(std::move(type), objectClass, x, y));
        };

        const int movers = 5 + pick(40);
        const int turrets = pick(60);

        for (int i = 0; i < movers; i++)
        {
            const std::array kinds = {MCObjectClass::BattleMech, MCObjectClass::GroundVehicle, MCObjectClass::Explosion,
                                      MCObjectClass::TrainCar};
            // Mostly a cell or under; now and then wider (a giant that moves), or of a negative extent.
            const float radius = pick(10) == 0   ? 120.0f + static_cast<float>(pick(300))
                                 : pick(12) == 0 ? -static_cast<float>(pick(600))
                                                 : static_cast<float>(pick(101));
            add(kinds[static_cast<size_t>(pick(static_cast<int>(kinds.size())))], radius, place(), place());
        }

        for (int i = 0; i < turrets; i++)
        {
            const MCObjectClass objectClass = pick(8) == 0 ? MCObjectClass::Gate : MCObjectClass::Turret;
            // Mostly a turret's reach (a giant); now and then one within a cell.
            const float radius = pick(5) == 0 ? static_cast<float>(pick(101)) : 101.0f + static_cast<float>(pick(500));
            add(objectClass, radius, place(), place());
        }

        // Filed in a mixed order, so the walk's order interleaves moving and fixed giants.
        std::vector<size_t> order(objects.size());
        std::iota(order.begin(), order.end(), size_t{0});
        std::ranges::shuffle(order, random);
        std::vector<std::shared_ptr<MCGameObject>> shuffledObjects;
        std::vector<std::shared_ptr<MCObjectType>> shuffledTypes;

        for (const size_t i : order)
        {
            shuffledObjects.push_back(objects[i]);
            shuffledTypes.push_back(types[i]);
        }

        objects = std::move(shuffledObjects);
        types = std::move(shuffledTypes);
        std::vector<MCVector3D> start;

        for (const std::shared_ptr<MCGameObject>& object : objects)
        {
            start.push_back(object->Position);
        }

        MCCollisionGrid grid(Across, Size);
        // Filed at their places at the start (a walk's collisions move some).
        const auto file = [&]
        {
            for (size_t i = 0; i < objects.size(); i++)
            {
                objects[i]->Position = start[i];
            }

            grid.Clear();

            for (const std::shared_ptr<MCGameObject>& object : objects)
            {
                grid.Add(*object);
            }
        };

        // Every seventh pair handed on moves its first object if it's a mover (a turret or gate never moves).
        const auto walk = [&](bool before)
        {
            for (size_t i = 0; i < objects.size(); i++)
            {
                objects[i]->Position = start[i];
            }

            std::vector<std::pair<const MCGameObject*, const MCGameObject*>> handed;
            const auto detect = [&](MCGameObject& first, MCGameObject& second)
            {
                handed.emplace_back(&first, &second);

                if (handed.size() % 7 == 0 && first.ObjectClass != MCObjectClass::Turret &&
                    first.ObjectClass != MCObjectClass::Gate)
                {
                    const auto step = static_cast<float>(handed.size());
                    first.Position.X = std::fmod(first.Position.X + step * 37.0f, High - Low) + Low;
                    first.Position.Y = std::fmod(first.Position.Y + step * 53.0f, High - Low) + Low;
                }
            };

            if (before)
            {
                PairWalkBefore::Pairs(grid, Across, detect);
            }
            else
            {
                grid.CheckPairs(detect);
            }

            return handed;
        };

        file();
        const auto expected = walk(true);
        CHECK(walk(false) == expected);
        // Kept for the next frame: the same again.
        file();
        CHECK(walk(false) == expected);

        // A small mover grown past a cell since it was filed: from its cell it meets every fixed giant, as the walk did.
        if (const auto grown = static_cast<size_t>(pick(static_cast<int>(objects.size())));
            objects[grown]->ObjectClass != MCObjectClass::Turret &&
            objects[grown]->ObjectClass != MCObjectClass::Gate && types[grown]->ExtentRadius >= 0.0f &&
            types[grown]->ExtentRadius <= static_cast<float>(Size))
        {
            const float was = types[grown]->ExtentRadius;
            types[grown]->ExtentRadius = 150.0f + static_cast<float>(pick(300));
            const auto wider = walk(true);
            CHECK(walk(false) == wider);
            types[grown]->ExtentRadius = was;
        }

        // A turret more: the index made again.
        add(MCObjectClass::Turret, 150.0f + static_cast<float>(pick(300)), place(), place());
        start.push_back(objects.back()->Position);
        file();
        const auto more = walk(true);
        CHECK(walk(false) == more);
        pairs += expected.size() + more.size();
    }

    // The worlds meet plenty of pairs, the index's merge with the moving giants included.
    CHECK(pairs > 10000u);
}

TEST_CASE("sort list: values sort highest or lowest first, the cleared filler last")
{
    MCSortList list(6);
    list.Clear(true);
    CHECK_EQ(list.List[5].Id, 5);
    CHECK(list.List[5].Value < -3.0e38f);

    const std::array<float, 4> values = {3.0f, 7.0f, -1.0f, 5.0f};

    for (size_t i = 0; i < values.size(); i++)
    {
        list.List[i].Id = static_cast<int32_t>(10 + i);
        list.List[i].Value = values[i];
    }

    list.Sort(true);
    const std::array<int32_t, 4> highestFirst = {11, 13, 10, 12};

    for (size_t i = 0; i < highestFirst.size(); i++)
    {
        CHECK_EQ(list.List[i].Id, highestFirst[i]);
    }

    CHECK(list.List[4].Id == 4 || list.List[4].Id == 5);

    // Lowest first, as by distance: the filler is the largest float.
    list.Clear(false);

    for (size_t i = 0; i < values.size(); i++)
    {
        list.List[i].Id = static_cast<int32_t>(10 + i);
        list.List[i].Value = values[i];
    }

    list.Sort(false);
    const std::array<int32_t, 4> lowestFirst = {12, 10, 13, 11};

    for (size_t i = 0; i < lowestFirst.size(); i++)
    {
        CHECK_EQ(list.List[i].Id, lowestFirst[i]);
    }

    CHECK(list.List[5].Value > 3.0e38f);
}
