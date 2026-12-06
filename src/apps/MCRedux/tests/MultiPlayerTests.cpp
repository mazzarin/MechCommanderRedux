#include "stdafx.h"
#include "MCTest.h"
#include "MCMock.h"
#include "fakes/MCLoopbackTransport.h"
#include "fixtures/MCTinyMap.h"
#include "TestGame.h"
#include "ai/MCScenarioMap.h"
#include "ai/MCTacticalOrder.h"
#include "MCScratchFolder.h"
#include "fakes/MCMemoryFileSource.h"
#include "lib/MCFastFileSet.h"
#include "lib/MCFitIniFile.h"
#include "lib/MCPacketFile.h"
#include "linkup/MCFidpMessage.h"
#include "linkup/MCFidpPlayer.h"
#include "linkup/MCFidpSession.h"
#include "linkup/MCSessionManager.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "main/MCMatchComputerUnits.h"
#include "main/MCMissionGlobals.h"
#include "mission/MCScenario.h"
#include "mission/MCScenarioPart.h"
#include "mission/MCWeatherPlay.h"
#include "network/MCGameDataHash.h"
#include "network/MCMapPacket.h"
#include "network/MCMapSettings.h"
#include "network/MCMoreUnitsMessages.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerHandlers.h"
#include "network/MCWideMoverMessages.h"
#include "network/MCWideTurretMessages.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCBrainParameters.h"
#include "object/MCCommander.h"
#include "object/MCForces.h"
#include "object/MCBattleMech.h"
#include "object/MCEffectSystem.h"
#include "object/MCFire.h"
#include "object/MCMasterComponent.h"
#include "object/MCMechWarrior.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMiscTerrainObjectType.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCObjectTypeManager.h"
#include "object/MCStatusChunk.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCWeaponFireChunk.h"
#include "object/MCWeaponShotInfo.h"
#include "platform/MCFileSystem.h"
#include "sprite/MCMechStops.h"
#include "sprite/MCSceneLights.h"
#include "sprite/MCWeather.h"
// The editor's dusk and night sight (header-only), for the game's own to be held to.
#include "../../MCEditor/MissionTimeOfDay.h"

// The game's side of multiplayer: the packed world-state and weapon-hit chunks the server sends, the queues they wait
// in, and the handlers that apply the server's updates on a client.

namespace
{
    /// <summary>Gives <paramref name="scope"/> a new multiplayer game (no session).</summary>
    MCMultiPlayer& InstallGame(MCTestContextScope& scope)
    {
        scope.Context().SetMultiPlayer(std::make_shared<MCMultiPlayer>());
        return *scope.Context().MultiPlayer();
    }

    /// <summary>A mover whose network updates the test can watch, in play (as the game sets a unit it creates).</summary>
    class FakeMover : public MCBattleMech
    {
    public:
        FakeMover() { SetExists(1); }

        int32_t HandleMoveChunk(uint32_t chunk) override
        {
            MoveChunks(chunk);
            return 0;
        }

        int32_t HandleStatusChunk(int32_t updateAge, uint32_t chunk) override
        {
            StatusChunks(updateAge, chunk);
            return 0;
        }

        std::shared_ptr<MCMechWarrior> GetPilot() override { return FakePilot; }

        MCMock::Calls<uint32_t> MoveChunks;
        MCMock::Calls<int32_t, uint32_t> StatusChunks;
        std::shared_ptr<MCMechWarrior> FakePilot = std::make_shared<MCMechWarrior>();
    };

    /// <summary>A client of a two-player LAN game in a running mission.</summary>
    struct ClientGame
    {
        ClientGame()
        {
            Scope.Context().SetScenario(std::make_unique<MCScenario>());
            InstallGame(Scope);
            Game = Scope.Context().MultiPlayer();
            NumLanPlayers = 2;
            Game->InMission = true;
        }

        ~ClientGame() { NumLanPlayers = 1; }

        MCTestContextScope Scope;
        /// <summary>The game, pinned until the scope ends.</summary>
        std::shared_ptr<MCMultiPlayer> Game;
    };

    /// <summary>A message of the game's: its header word, then <paramref name="body"/>.</summary>
    std::vector<uint8_t> Message(MCMPMessageType type, std::initializer_list<uint8_t> body)
    {
        std::vector<uint8_t> bytes{static_cast<uint8_t>(type), 0};
        bytes.insert(bytes.end(), body);
        return bytes;
    }

    /// <summary>Appends a little-endian word.</summary>
    void PutWord(std::vector<uint8_t>& bytes, uint32_t word)
    {
        for (int i = 0; i < 4; i++)
        {
            bytes.push_back(static_cast<uint8_t>(word >> (8 * i)));
        }
    }

    /// <summary>A chunk packed, then unpacked again from its word alone.</summary>
    MCWorldStateChunk RoundTrip(MCWorldStateChunk& chunk)
    {
        chunk.Pack();
        MCWorldStateChunk received;
        received.Data = chunk.Data;
        received.Unpack();
        return received;
    }
}

/// <summary>
/// Each world event packs into one word, the 4-bit type at the bottom: a mine (column 4-13, row 14-23, state 24-26,
/// team 27), a terrain fire (item 4-6, vertex 7-15, block 16-23, seconds 24-31), an artillery strike (column, row,
/// seconds + 1 at 24-28, strike type 29-31), a script message (message 4-11, value + 32000 at 12-27) and a pilot's kill
/// (kind 4-6, mover 7-11).
/// </summary>
TEST_CASE("network: each world-state chunk packs into its word and unpacks to the same event")
{
    MCWorldStateChunk mine;
    mine.BuildMine(5, 7, 1, 3, 2);
    MCWorldStateChunk received = RoundTrip(mine);
    CHECK_EQ(mine.Data, (7u << 4) | (5u << 14) | (5u << 24) | (1u << 27));
    CHECK(received.EqualTo(mine));
    CHECK_EQ(received.Param2, 5);

    // A fire on terrain object 0x1000 + block 3 * 0xc80 + vertex 17 * 8 + item 5, for 40 seconds.
    const auto burning = std::make_shared<MCBattleMech>();
    burning->SetPartId(0x1000 + 3 * 0xc80 + 17 * 8 + 5);
    MCWorldStateChunk fire;
    fire.BuildTerrainFire(*burning, 40);
    received = RoundTrip(fire);
    CHECK_EQ(fire.Data, 1u | (5u << 4) | (17u << 7) | (3u << 16) | (40u << 24));
    CHECK(received.EqualTo(fire));
    CHECK_EQ(received.ObjectWid, burning->PartId);

    // OB-104 (kept): only 6 of the seconds' 8 bits are unpacked, so 100 seconds come back as 36.
    fire.BuildTerrainFire(*burning, 100);
    CHECK_EQ(RoundTrip(fire).Param1, 100 - 64);

    // Commander 3's strike of type 6 at cell (100, 200), in 30 seconds; and one landing now (-1).
    MCWorldStateChunk strike;
    strike.Type = MCWorldStateChunk::Artillery + 3;
    strike.TileRow = 100;
    strike.TileCol = 200;
    strike.Param1 = 6;
    strike.Param2 = 30;
    received = RoundTrip(strike);
    CHECK_EQ(strike.Data, 5u | (200u << 4) | (100u << 14) | (31u << 24) | (6u << 29));
    CHECK(received.EqualTo(strike));
    strike.Param2 = -1;
    CHECK_EQ(RoundTrip(strike).Param2, -1);

    // Port-only (Redux HD; co-op): a computer commander's strike, a co-op mission's script's, has a type of its own:
    // the Clans' 11, the Inner Sphere's 10. Older builds, which never play co-op, drop both.
    CHECK_EQ(MCWorldStateChunk::ArtilleryCommander(MCWorldStateChunk::Artillery + 3), 3);
    CHECK_EQ(MCWorldStateChunk::ArtilleryCommander(MCWorldStateChunk::LastComputerArtillery),
             MCForces::ComputerCommander(MCForces::ClanId));
    CHECK_EQ(MCWorldStateChunk::ArtilleryCommander(MCWorldStateChunk::ComputerArtillery),
             MCForces::ComputerCommander(MCForces::InnerSphereId));
    CHECK_EQ(MCWorldStateChunk::ArtilleryCommander(MCWorldStateChunk::MissionScriptMessage), -1);
    strike.Type = MCWorldStateChunk::LastComputerArtillery;
    strike.Param2 = 30;
    received = RoundTrip(strike);
    CHECK_EQ(strike.Data, 11u | (200u << 4) | (100u << 14) | (31u << 24) | (6u << 29));
    CHECK(received.EqualTo(strike));

    MCWorldStateChunk script;
    script.BuildMissionScriptMessage(200, -1234);
    received = RoundTrip(script);
    CHECK_EQ(script.Data, 8u | (200u << 4) | (static_cast<uint32_t>(32000 - 1234) << 12));
    CHECK_EQ(received.Param2, -1234);
    script.BuildMissionScriptMessage(0, 32000);
    CHECK_EQ(RoundTrip(script).Param2, 32000);

    MCWorldStateChunk kill;
    kill.BuildPilotKillStat(17, 4, 24);
    received = RoundTrip(kill);
    CHECK_EQ(kill.Data, 9u | (4u << 4) | (17u << 7));
    CHECK(received.EqualTo(kill));
}

/// <summary>
/// A hit on a mover packs, from the low bit: target type 0 (2 bits), damage in quarter points (10), the roster index
/// (12-16), cause + 7 (17-19), hit location + 2 (20-23), entry angle (24-25) and the refit flag (26).
/// </summary>
TEST_CASE("network: a weapon hit on a mover packs its damage in quarter points and its roster index")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 4;

    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.TargetType = 0;
    hit.TargetId = 3;
    hit.Cause = -2;
    hit.Damage = 12.25f;
    hit.HitLocation = 4;
    hit.EntryAngle = 2;
    CHECK_EQ(game.AddWeaponHitChunk(hit), 1);
    CHECK_EQ(hit.Data, 0u | (49u << 2) | (3u << 12) | (5u << 17) | (6u << 20) | (2u << 24));

    MCWeaponHitChunk received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.Damage, 12.25f);
}

/// <summary>
/// A hit on anything but a mover goes by the target's class: a building, tree, turret or gate as a terrain object
/// (item at bits 12-14, vertex 15-23, block 24-31), a train car by train (20-27) and car (12-19) with the entry quadrant
/// (28-29), a camera drone as train 0x80; the damage in quarter points sits at bits 2-11 for all of them.
/// </summary>
TEST_CASE("network: a weapon hit on a terrain object, train car or camera drone packs the target by its class")
{
    MCTestContextScope scope;
    InstallGame(scope);
    MCWeaponShotInfo shot;
    shot.Damage = 6.5f;
    shot.EntryAngle = 180.0f;

    const auto building = std::make_shared<MCBattleMech>();
    building->ObjectClass = MCObjectClass::Building;
    building->SetPartId(0x1000 + 3 * 0xc80 + 17 * 8 + 5);
    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.Build(*building, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 1u | (26u << 2) | (5u << 12) | (17u << 15) | (3u << 24));
    MCWeaponHitChunk received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.TargetId, building->PartId);

    const auto car = std::make_shared<MCBattleMech>();
    car->ObjectClass = MCObjectClass::TrainCar;
    car->SetPartId(0x7d000 + 7 * 100 + 12);
    hit = EmptyWeaponHitChunk();
    hit.Build(*car, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 2u | (26u << 2) | (12u << 12) | (7u << 20) | (1u << 28));
    received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK(received.EqualTo(hit) != 0);
    CHECK_EQ(received.TargetId, car->PartId);

    const auto drone = std::make_shared<MCBattleMech>();
    drone->ObjectClass = MCObjectClass::CameraDrone;
    drone->SetPartId(0x802c8 + 3);
    hit = EmptyWeaponHitChunk();
    hit.Build(*drone, shot, 0);
    hit.Pack();
    CHECK_EQ(hit.Data, 2u | (26u << 2) | (3u << 12) | (0x80u << 20) | (1u << 28));
    received = EmptyWeaponHitChunk();
    received.Data = hit.Data;
    received.Unpack();
    CHECK_EQ(received.TargetId, drone->PartId);
    CHECK_EQ(received.Damage, 6.5f);
}

namespace
{
    /// <summary>A weapon fire chunk packed, then unpacked again from its word alone for <paramref name="attacker"/>.</summary>
    MCWeaponFireChunk RoundTrip(MCWeaponFireChunk& chunk, MCBigGameObject& attacker)
    {
        chunk.Pack();
        MCWeaponFireChunk received;
        received.Init();
        received.Data = chunk.Data;
        received.Unpack(attacker);
        return received;
    }
}

/// <summary>
/// A weapon fired packs, from the low bit: the target type (2 bits), the weapon index (5) and the hit flag (1), then
/// the target: a mover's roster index (5 bits), hit location + 2 (4) and entry quadrant (2); a terrain object's item
/// (3), vertex (9) and block (8); a train car's car (8), train (8) and quadrant (2), a camera drone being train 0x80;
/// a map cell's column (10) and row (10). A missile weapon puts its counts below the target, 4 bits each: on a mover
/// the anti-missile shots, the missiles past them and the missiles fired; on anything else the missiles fired alone.
/// The receiver knows the weapon fires missiles from the attacker's own weapon.
/// </summary>
TEST_CASE("network: a weapon fire chunk packs its target, weapon and missiles, and unpacks to the same shot")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 8;

    // A turret attacker whose weapon is a laser, then a missile launcher.
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(2, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    MasterComponentList[1].Form = MCComponentForm::WeaponMissile;
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto attacker = std::make_shared<MCTurret>();
    attacker->ObjectClass = MCObjectClass::Turret;
    attacker->ObjType = turretType;

    // Weapon 7 hits roster mover 5 in location 3, from the right (100 degrees).
    const auto target = std::make_shared<MCBattleMech>();
    target->NetRosterIndex = 5;
    MCWeaponFireChunk fire;
    fire.Init();
    fire.BuildMoverTarget(*target, 7, 1, 100.0f, 0, 0, 0, 3);
    MCWeaponFireChunk received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (5u << 8) | (5u << 13) | (3u << 17));
    CHECK(received.EqualTo(fire) != 0);

    // A missed shot at terrain object 0x1000 + block 3 * 0xc80 + vertex 17 * 8 + item 5.
    const auto building = std::make_shared<MCBattleMech>();
    building->SetPartId(0x1000 + 3 * 0xc80 + 17 * 8 + 5);
    fire.Init();
    fire.BuildTerrainTarget(*building, 2, 0, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 1u | (2u << 2) | (5u << 8) | (17u << 11) | (3u << 20));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, building->PartId);

    // Car 12 of train 7, from behind; and camera drone 3 (train 0x80), from the left.
    const auto car = std::make_shared<MCBattleMech>();
    car->SetPartId(0x7d000 + 7 * 100 + 12);
    fire.Init();
    fire.BuildTrainTarget(*car, 1, 1, 180.0f, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 2u | (1u << 2) | (1u << 7) | (12u << 8) | (7u << 16) | (1u << 24));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, car->PartId);

    const auto drone = std::make_shared<MCBattleMech>();
    drone->SetPartId(0x802c8 + 3);
    fire.Init();
    fire.BuildCameraDroneTarget(*drone, 1, 1, -90.0f, 0);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 2u | (1u << 2) | (1u << 7) | (3u << 8) | (0x80u << 16) | (2u << 24));
    CHECK_EQ(received.TargetId, drone->PartId);
    CHECK_EQ(received.EntryAngle, 2);

    // Map cell (row 300, column 700).
    fire.Init();
    fire.TargetType = 3;
    fire.TargetCell = {300, 700};
    fire.WeaponIndex = 4;
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 3u | (4u << 2) | (700u << 8) | (300u << 18));
    CHECK(received.TargetCell == fire.TargetCell);

    // With the missile launcher: 9 missiles at the mover, 2 shot down by 3 anti-missile shots, from the front.
    turretType->WeaponType = 1;
    fire.Init();
    fire.BuildMoverTarget(*target, 7, 1, 0.0f, 9, 7, 3, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (3u << 8) | (7u << 12) | (9u << 16) | (5u << 20) | (5u << 25));
    CHECK(received.EqualTo(fire) != 0);

    // At a map cell, only the missiles fired go: all of them count as past the anti-missile systems.
    fire.Init();
    fire.TargetType = 3;
    fire.TargetCell = {300, 700};
    fire.NumMissiles = 6;
    fire.NumMissilesPastAms = 6;
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 3u | (6u << 8) | (700u << 12) | (300u << 22));
    CHECK_EQ(received.NumMissiles, 6);
    CHECK_EQ(received.NumMissilesPastAms, 6);
    CHECK(received.TargetCell == fire.TargetCell);

    attacker->ObjType = nullptr;
    MasterComponentList = savedComponents;
}

/// <summary>
/// A mover's queued weapon fire goes out a message's room at a time, each shot once and in order: what didn't fit waits
/// for the next message. The original left the first shots queued again, so a mover whose shots straddled a message
/// sent its first ones twice and its last never (OB-277).
/// </summary>
TEST_CASE("network: a mover's weapon fire that doesn't fit one message goes in the next, each shot once in order")
{
    const auto mover = std::make_shared<FakeMover>();
    const std::vector<uint64_t> shots = {0x11, 0x22, 0x33, 0x44, 0x55};

    for (const uint64_t shot : shots)
    {
        mover->WeaponFireChunks[0][static_cast<size_t>(mover->NumWeaponFireChunks[0]++)] = shot;
    }

    // Room for three in this message, the rest in the next.
    std::vector<uint64_t> first(3);
    REQUIRE_EQ(mover->GrabWeaponFireChunks(0, first), 3);
    CHECK_EQ(first[0], 0x11u);
    CHECK_EQ(first[1], 0x22u);
    CHECK_EQ(first[2], 0x33u);
    CHECK_EQ(mover->NumWeaponFireChunks[0], 2);

    std::vector<uint64_t> next(3);
    REQUIRE_EQ(mover->GrabWeaponFireChunks(0, next), 2);
    CHECK_EQ(next[0], 0x44u);
    CHECK_EQ(next[1], 0x55u);
    CHECK_EQ(mover->NumWeaponFireChunks[0], 0);
    CHECK_EQ(mover->GrabWeaponFireChunks(0, next), 0);
}

/// <summary>
/// An artillery strike packs into one word: the commander (bits 0-2), the strike type (3-5), the cell's column (6-15)
/// and row (16-25), and the seconds to impact + 1 (26-31), so -1 (the type's own time) goes as 0.
/// </summary>
TEST_CASE("network: an artillery strike packs its commander, type, cell and seconds into one word")
{
    MCArtilleryChunk strike;
    strike.CommanderId = 3;
    strike.StrikeType = 2;
    strike.CellRow = 300;
    strike.CellCol = 700;
    strike.Seconds = 20;
    strike.Pack();
    CHECK_EQ(strike.Data, 3u | (2u << 3) | (700u << 6) | (300u << 16) | (21u << 26));

    MCArtilleryChunk received;
    received.Data = strike.Data;
    received.Unpack();
    CHECK(received.EqualTo(strike) != 0);

    strike.Seconds = -1;
    strike.Pack();
    CHECK_EQ(strike.Data >> 26, 0u);
    received.Data = strike.Data;
    received.Unpack();
    CHECK_EQ(received.Seconds, -1);
    CHECK_EQ(received.CellRow, 300);
}

/// <summary>
/// The server sends a shot's damage in quarter points (rounded down) and its entry angle as a quadrant: front from -45
/// to 45 degrees, left from -135 to -45, right from 45 to 135, the rest the rear; the angle it keeps is the quadrant's
/// middle (0, -90, 90, 180). A client, or a single-player game, keeps both as they are.
/// </summary>
TEST_CASE("network: the server rounds a shot's damage to quarter points and its angle to the quadrant's middle")
{
    const std::array<std::tuple<float, int8_t, float>, 9> angles = {{{0.0f, 0, 0.0f},
                                                                     {45.0f, 0, 0.0f},
                                                                     {-45.0f, 0, 0.0f},
                                                                     {-46.0f, 2, -90.0f},
                                                                     {-134.0f, 2, -90.0f},
                                                                     {46.0f, 3, 90.0f},
                                                                     {134.0f, 3, 90.0f},
                                                                     {135.0f, 1, 180.0f},
                                                                     {-170.0f, 1, 180.0f}}};

    for (const auto& [angle, quadrant, middle] : angles)
    {
        MCTest::Scope scope(std::format("angle {}", angle));
        CHECK_EQ(AngleQuadrant(angle), quadrant);
        CHECK_EQ(SnapAngle(angle), middle);
    }

    CHECK_EQ(QuarterPoints(12.3f), 12.25f);
    CHECK_EQ(QuarterPoints(12.74f), 12.5f);
    CHECK_EQ(QuarterPoints(3.0f), 3.0f);

    MCWeaponShotInfo shot;
    shot.SetDamage(7.6f);
    shot.SetEntryAngle(100.0f);
    CHECK_EQ(shot.Damage, 7.6f);
    CHECK_EQ(shot.EntryAngle, 100.0f);

    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    shot.SetDamage(7.6f);
    CHECK_EQ(shot.Damage, 7.6f);
    game.IsServer = true;
    shot.SetDamage(7.6f);
    shot.SetEntryAngle(100.0f);
    CHECK_EQ(shot.Damage, 7.5f);
    CHECK_EQ(shot.EntryAngle, 90.0f);
    shot.Init(nullptr, 4, 9.9f, 2, -100.0f);
    CHECK_EQ(shot.Damage, 9.75f);
    CHECK_EQ(shot.EntryAngle, -90.0f);
    CHECK_EQ(shot.MasterId, 4);
    CHECK_EQ(shot.HitLocation, 2);
}

/// <summary>
/// The server's chunks wait in queues without a limit: world events with a tally per type (sent all at once, the
/// tally then cleared), weapon hits handed out a message's worth at a time, oldest first.
/// </summary>
TEST_CASE("network: chunks queue in order, world events tallied by type, hits taken a message's worth at a time")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.NumMovers = 4;

    for (int32_t i = 0; i < 1100; i++)
    {
        game.AddMineChunk(i % 1000, 7, 0, 1, 0);
    }

    CHECK_EQ(game.AddMissionScriptMessageChunk(3, 9), 1101);
    const auto mover = std::make_shared<FakeMover>();
    mover->NetRosterIndex = 1;
    CHECK_EQ(game.AddPilotKillStat(*mover, 2), 1102);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::Mine], 1100);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::MissionScriptMessage], 1);
    CHECK_EQ(game.WorldStateChunkTally[MCWorldStateChunk::PilotKillStat], 1);
    CHECK_EQ(game.WorldStateChunks[1] >> 14 & 0x3ff, 1u);

    for (int32_t i = 0; i < 3; i++)
    {
        MCWeaponHitChunk hit = EmptyWeaponHitChunk();
        hit.TargetId = i;
        hit.Damage = static_cast<float>(i + 1);
        game.AddWeaponHitChunk(hit);
    }

    const std::vector<uint32_t> queued = game.WeaponHitChunks;
    std::array<uint32_t, 2> first{};
    CHECK_EQ(game.GrabWeaponHitChunks(first), size_t{2});
    CHECK_EQ(first[0], queued[0]);
    CHECK_EQ(first[1], queued[1]);
    CHECK(game.WeaponHitChunks == (std::vector<uint32_t>{queued[2]}));

    // A new game starts with empty queues.
    game.ResetForNewGame();
    CHECK(game.WorldStateChunks.empty());
    CHECK(game.WeaponHitChunks.empty());
}

/// <summary>The multiplayer game is a context system: absent in a single-player game, a scope's own while it lasts.</summary>
TEST_CASE("network: the multiplayer game is the context's, and gone with it")
{
    CHECK(MultiPlayer() == nullptr);

    {
        MCTestContextScope scope;
        MCMultiPlayer& game = InstallGame(scope);
        CHECK(MultiPlayer().get() == &game);
        // A new game: nobody checked in, no team, no roles yet.
        CHECK_EQ(game.CheckInId, -1);
        CHECK_EQ(game.HomeTeam, -1);
        CHECK(!game.IsServer);
        CHECK_EQ(NumLanPlayers, 1);
        CHECK(game.SessionManager == nullptr);
        scope.Context().SetMultiPlayer(nullptr);
        CHECK(MultiPlayer() == nullptr);
    }

    CHECK(MultiPlayer() == nullptr);
}

/// <summary>
/// A message is built over the last one in the buffer: the original wrote only the fields it set, so the others keep the
/// earlier message's bytes, and the header is the new type's.
/// </summary>
TEST_CASE("network: a message built in the buffer keeps the bytes of the fields it doesn't set")
{
    MCTestContextScope scope;
    MCMultiPlayer& game = InstallGame(scope);
    game.MsgBuffer.fill(0xab);
    auto start = game.StartGuaranteedMessage<MCMPStartScenarioMessage>(MCMPMessageType::StartScenario);
    CHECK_EQ(start.Header, GuaranteedHeader(MCMPMessageType::StartScenario));
    CHECK_EQ(start.PlayerValues[5], static_cast<int32_t>(0xabababab));
    CHECK_EQ(start.MoverFlags[23], 0xab);
    start.PlayerValues[0] = 7;
    game.PutMessage(start);
    CHECK_EQ(ReadLinkupMessage<MCMPStartScenarioMessage>(game.Built(sizeof(start))).PlayerValues[0], 7);
    CHECK_EQ(ReadLinkupMessage<MCMPStartScenarioMessage>(game.Built(sizeof(start))).PlayerValues[1],
             static_cast<int32_t>(0xabababab));
    // Past the layout the buffer is untouched (a mission name goes there).
    CHECK_EQ(game.MsgBuffer[sizeof(start)], 0xab);
    // A plain message sets only its header word.
    game.MsgBuffer.fill(0xab);
    game.StartPlainMessage(MCMPMessageType::MoverUpdate);
    CHECK_EQ(LinkupHeaderOf(game.Built(2)), PlainHeader(MCMPMessageType::MoverUpdate));
    CHECK_EQ(game.MsgBuffer[2], 0xab);
}

/// <summary>
/// A client applies the server's mover update: each rostered mover gets its move chunk, its status chunk with the
/// update's age, and its pilot the id of the order it runs. An update older than the last one is dropped. Port-only
/// (Redux HD): a mover not in play (a match map's unit its script hasn't brought in) gets no chunks.
/// </summary>
TEST_CASE("network: a client hands each mover its move and status chunks and drops an older update")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto first = std::make_shared<FakeMover>();
    const auto second = std::make_shared<FakeMover>();
    game.AddToMoverRoster(first);
    game.AddToMoverRoster(second);
    CHECK_EQ(second->NetRosterIndex, 1);
    game.MoverUpdateSequence = 4;

    // Update 6: two move chunks, two status chunks, two order ids.
    std::vector<uint8_t> update = Message(MCMPMessageType::MoverUpdate, {6, 0});
    PutWord(update, 0x11111111);
    PutWord(update, 0x22222222);
    PutWord(update, 0x33333333);
    PutWord(update, 0x44444444);
    update.push_back(9);
    update.push_back(12);
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED_WITH(first->MoveChunks, 0x11111111u);
    CHECK_CALLED_WITH(second->MoveChunks, 0x22222222u);
    // Two updates (4 and 5) were missed: the status is two updates old.
    CHECK_CALLED_WITH(first->StatusChunks, 2, 0x33333333u);
    CHECK_CALLED_WITH(second->StatusChunks, 2, 0x44444444u);
    CHECK_EQ(first->FakePilot->LastTacOrderId, 9);
    CHECK_EQ(second->FakePilot->LastTacOrderId, 12);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // Update 5 arrives late: nothing happens.
    update[2] = 5;
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED(first->MoveChunks, 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // The server sends these; it doesn't apply them, but counts on from them.
    game.IsServer = true;
    update[2] = 8;
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED(first->MoveChunks, 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 9);

    // Update 9 with the second mover not in play: only the first takes its chunks.
    game.IsServer = false;
    second->SetExists(0);
    update[2] = 9;
    HandleAppMoverUpdate(1, update);
    CHECK_CALLED(first->MoveChunks, 2);
    CHECK_CALLED(first->StatusChunks, 2);
    CHECK_CALLED(second->MoveChunks, 1);
    CHECK_CALLED(second->StatusChunks, 1);
}

/// <summary>
/// The server sends the next mover update early once a mover whose last chunk said its move goes on past it has more of
/// it planned: its next path or leg, or its wait over (its paths changed since). A chunk that said the move ends there,
/// or a mover whose paths stand as they were, waits for the update's time.
/// </summary>
TEST_CASE("network: the server sends a mover's next cells early once the move it said goes on has more planned")
{
    ClientGame server;
    MCMultiPlayer& game = *server.Game;
    game.IsServer = true;
    const auto mover = std::make_shared<FakeMover>();
    game.AddToMoverRoster(mover);
    MCMechWarrior& pilot = *mover->FakePilot;
    CHECK(!game.MoverCellsAwaited());

    mover->MoveChunk.Word = MCChunkWord::GoesOn;
    mover->MoveChunk.Paths = MCChunkPaths::Of(pilot);
    CHECK(!game.MoverCellsAwaited());

    // The next leg planned.
    constexpr int32_t LegSteps = 5;
    pilot.MoveOrders.Path[1]->NumStepsWhenNotPaused = LegSteps;
    CHECK(game.MoverCellsAwaited());

    // Sent: the chunk it gets now is built from the paths as they stand.
    mover->MoveChunk.Paths = MCChunkPaths::Of(pilot);
    CHECK(!game.MoverCellsAwaited());

    // A wait over: the path paused, then walked on.
    pilot.MoveOrders.Path[0]->NumStepsWhenNotPaused = LegSteps;
    mover->MoveChunk.Paths = MCChunkPaths::Of(pilot);
    pilot.MoveOrders.Path[0]->NumSteps = LegSteps;
    CHECK(game.MoverCellsAwaited());

    // A chunk that said the move ends there is no reason to send early.
    mover->MoveChunk.Word = MCChunkWord::EndsHere;
    CHECK(!game.MoverCellsAwaited());
}

/// <summary>
/// A client points each rostered turret at the mover the server's turret update names by roster index; 0xff is no
/// target. Outside a mission with company, the update is ignored.
/// </summary>
TEST_CASE("network: a client aims each turret at the rostered mover the server names")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto target = std::make_shared<FakeMover>();
    game.AddToMoverRoster(target);
    const auto aiming = std::make_shared<MCTurret>();
    const auto idle = std::make_shared<MCTurret>();
    game.AddToTurretRoster(aiming);
    game.AddToTurretRoster(idle);
    CHECK_EQ(idle->NetRosterIndex, 1);
    idle->Target = target;

    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {0, 0, 0, 0xff}));
    CHECK(LockObject(aiming->Target) == target);
    CHECK(LockObject(idle->Target) == nullptr);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);

    // Alone in the session (the other player left), the game is no longer synchronised.
    NumLanPlayers = 1;
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {1, 0, 0xff, 0}));
    CHECK(LockObject(aiming->Target) == target);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);
}

/// <summary>The session messages a client keeps: the planning has started, and the scenario's result.</summary>
TEST_CASE("network: the start-planning and end-scenario messages set the game's state")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.InMission = false;
    HandleAppStartPlanning(1, Message(MCMPMessageType::StartPlanning, {0, 0, 0, 0, 0, 0}));
    CHECK(game.InLogistics);

    std::vector<uint8_t> end = Message(MCMPMessageType::EndScenario, {0, 0, 0, 0, 0, 0});
    PutWord(end, 2);
    HandleAppEndScenario(1, end);
    CHECK_EQ(game.ScenarioResult, 2);
}

namespace
{
    /// <summary>Hands <paramref name="bytes"/> to the game as a message from player <paramref name="fromID"/>.</summary>
    void Deliver(uint32_t fromID, std::span<const uint8_t> bytes)
    {
        MCFidpMessage msg(0, 0x200);
        msg.FromID = fromID;
        msg.SetMessageBuffer(bytes);
        MultiPlayerApplicationCallback(msg);
    }
}

/// <summary>
/// What runs the game (here the planning's start and the scenario's end) is taken only from the server or the session's
/// host; from any other player it is dropped (issue #25: the original took it from anyone).
/// </summary>
TEST_CASE("network: the server's and host's messages are dropped from anyone else")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.InMission = false;
    game.ServerID = 7;
    game.HostID = 8;

    std::vector<uint8_t> end = Message(MCMPMessageType::EndScenario, {0, 0, 0, 0, 0, 0});
    PutWord(end, 3);
    Deliver(9, end);
    CHECK_EQ(game.ScenarioResult, 0);
    Deliver(7, end);
    CHECK_EQ(game.ScenarioResult, 3);
    end[8] = 4;
    Deliver(8, end);
    CHECK_EQ(game.ScenarioResult, 4);

    const std::vector<uint8_t> planning = Message(MCMPMessageType::StartPlanning, {0, 0, 0, 0, 0, 0});
    Deliver(9, planning);
    CHECK(!game.InLogistics);
    Deliver(8, planning);
    CHECK(game.InLogistics);
}

/// <summary>
/// A chat message shorter than its header (another machine's) is dropped before the chat windows read its team flag and
/// its text past the header; a whole one is handed on.
/// </summary>
TEST_CASE("network: a chat message shorter than its header is dropped")
{
    ClientGame client;
    int32_t chats = 0;
    client.Game->ChatCallback = [&chats](MCFidpMessage&) { ++chats; };
    Deliver(9, Message(MCMPMessageType::Chat, {0, 0}));
    CHECK_EQ(chats, 0);
    // The guaranteed header's 8 bytes, the team flag, then the text.
    Deliver(9, Message(MCMPMessageType::Chat, {0, 0, 0, 0, 0, 0, 1, 'h', 'i', 0}));
    CHECK_EQ(chats, 1);
    client.Game->ChatCallback = nullptr;
}

/// <summary>
/// The server's updates name movers, turrets and targets by index, and events by type; a client skips any it doesn't
/// have (issue #25: the original read and wrote past its rosters, or was fatal), and keeps the ones it does.
/// </summary>
TEST_CASE("network: a client skips update entries that name movers, turrets or events it doesn't have")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const auto mover = std::make_shared<FakeMover>();
    game.AddToMoverRoster(mover);
    const auto turret = std::make_shared<MCTurret>();
    game.AddToTurretRoster(turret);
    turret->Target = mover;

    // A turret aimed at roster index 30 (of one) has no target.
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {0, 0, 30}));
    CHECK(LockObject(turret->Target) == nullptr);
    HandleAppTurretUpdate(1, Message(MCMPMessageType::TurretUpdate, {1, 0, 0}));
    CHECK(LockObject(turret->Target) == mover);

    // Weapon fire and critical hits for movers 20 and 21, and turret 40: nobody gets them.
    std::vector<uint8_t> fire = Message(MCMPMessageType::MoverWeaponFireUpdate, {0, 0, 0, 0, 0, 0, 20, 2, 1, 1});
    fire.resize(0x22);
    PutWord(fire, 0x12345678);
    PutWord(fire, 0x12345678);
    HandleAppMoverWeaponFireUpdate(1, fire);
    CHECK_EQ(mover->NumWeaponFireChunks[1], 0);
    HandleAppTurretWeaponFireUpdate(
        1, Message(MCMPMessageType::TurretWeaponFireUpdate, {0, 0, 0, 0, 0, 0, 1, 40 << 2 | 1, 0, 0, 0, 0}));
    CHECK(turret->WeaponFireChunks[1].empty());
    std::vector<uint8_t> critical = Message(MCMPMessageType::MoverCriticalHitUpdate, {0, 0, 0, 0, 0, 0, 100, 1, 1});
    critical.resize(0x3b, 0x11);
    {
        // The original's assert on the radio count (0x11 here) still reports.
        MCTest::ExpectAssert badRadio("bad numRDO", 1);
        HandleAppMoverCriticalHitUpdate(1, critical);
    }

    CHECK_EQ(mover->NumCriticalHitChunks[1], 0);

    // Weapon hits on roster mover 31 and of target type 3 hit nothing.
    std::vector<uint8_t> hits = Message(MCMPMessageType::WeaponHitUpdate, {0, 0, 0, 0, 0, 0, 2});
    PutWord(hits, 31u << 12 | 4u << 2);
    PutWord(hits, 3u | 4u << 2);
    {
        // The original's asserts on the unpacked hits still report.
        MCTest::ExpectAssert badTarget("bad targetId", 1);
        MCTest::ExpectAssert badLocation("bad hitLocation", 1);
        HandleAppWeaponHitUpdate(1, hits);
    }

    CHECK_EQ(mover->TotalDamageTaken, 0.0f);

    // A world event of a type the game doesn't have, and a kill of kind 7 (the pilot counts six kinds and the
    // elementals), change nothing.
    std::vector<uint8_t> world = Message(MCMPMessageType::WorldStateUpdate, {0, 0, 0, 0, 0, 0, 2, 0});
    PutWord(world, 12);
    PutWord(world, MCWorldStateChunk::PilotKillStat | 7u << 4);
    HandleAppWorldStateUpdate(1, world);

    for (const auto& kills : mover->FakePilot->NumKilled)
    {
        CHECK_EQ(kills[1], 0);
    }

    // The mover the server does have still gets its fire.
    fire[8] = 0;
    fire[9] = 1;
    HandleAppMoverWeaponFireUpdate(1, fire);
    CHECK_EQ(mover->NumWeaponFireChunks[1], 1);
}

namespace
{
    /// <summary>The match's features in force (MCSetMatchFeaturesInForce) until the scope ends, then none.</summary>
    struct MCFeaturesInForce
    {
        explicit MCFeaturesInForce(uint32_t features) { MCSetMatchFeaturesInForce(features); }
        ~MCFeaturesInForce() { MCSetMatchFeaturesInForce(0); }

        MCFeaturesInForce(const MCFeaturesInForce&) = delete;
        MCFeaturesInForce& operator=(const MCFeaturesInForce&) = delete;
    };
}

/// <summary>
/// Port-only (Redux HD): the wide turret messages carry every turret's target and weapon fire by a 16-bit roster index,
/// in as many messages as a link carries: an update's targets read back whole from its messages, each numbered on from
/// the first; each turret's fire read back whole, one too big for a message going on in the next. A message shorter
/// than its head or its entries is refused.
/// </summary>
TEST_CASE("network: the wide turret messages carry every turret's target and fire, in messages a link carries")
{
    // 1200 turrets' targets: three messages, numbered 9 to 11.
    constexpr size_t turrets = 1200;
    std::vector<uint8_t> targets(turrets);

    for (size_t i = 0; i < turrets; ++i)
    {
        targets[i] = static_cast<uint8_t>(i % 3 == 0 ? 0xff : i % 24);
    }

    const std::vector<std::vector<uint8_t>> updates = MCWideTurretUpdates(9, targets);
    REQUIRE_EQ(updates.size(), 3u);
    std::vector<uint8_t> read;

    for (size_t i = 0; i < updates.size(); ++i)
    {
        CHECK(updates[i].size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(updates[i][0], static_cast<uint8_t>(MCMPMessageType::WideTurretUpdate));
        const std::optional<MCWideTurretUpdate> update = MCReadWideTurretUpdate(updates[i]);
        REQUIRE(update.has_value());
        CHECK_EQ(update->Sequence, 9 + i);
        CHECK_EQ(update->First, read.size());
        read.insert(read.end(), update->Targets.begin(), update->Targets.end());
    }

    CHECK(read == targets);
    CHECK(MCWideTurretUpdates(0, {}).empty());
    CHECK(!MCReadWideTurretUpdate(std::span(updates[0]).first(sizeof(MCMPWideTurretUpdateMessage) - 1)).has_value());

    // Fire from turrets past 1998's 64 and up to the last a 16-bit index names; one turret's 300 chunks more than a
    // message holds.
    std::vector<MCUnitFire> fire = {
        {.Index = 0, .Chunks = {0x100}}, {.Index = 64, .Chunks = {0x200, 0x300}}, {.Index = 0xffff, .Chunks = {}}};

    for (uint32_t i = 0; i < 300; ++i)
    {
        fire[2].Chunks.push_back(0x1000 + (i << 8));
    }

    fire.push_back({.Index = 370, .Chunks = {0x400}});
    const std::vector<std::vector<uint8_t>> fires = MCFireMessages(MCMPMessageType::WideTurretFire, fire);
    CHECK(fires.size() > 2);
    std::map<uint16_t, std::vector<uint64_t>> firedBy;

    for (const std::vector<uint8_t>& message : fires)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(MCMPMessageType::WideTurretFire));
        const std::optional<std::vector<MCUnitFire>> turretsFired = MCReadFireMessage(message);
        REQUIRE(turretsFired.has_value());

        for (const MCUnitFire& turret : *turretsFired)
        {
            CHECK(!turret.Chunks.empty());
            firedBy[turret.Index].insert(firedBy[turret.Index].end(), turret.Chunks.begin(), turret.Chunks.end());
        }
    }

    CHECK_EQ(firedBy.size(), fire.size());

    for (const MCUnitFire& turret : fire)
    {
        CHECK(firedBy[turret.Index] == turret.Chunks);
    }

    CHECK(MCFireMessages(MCMPMessageType::WideTurretFire, {}).empty());

    // Short: under its head; fewer entries than it counts; an entry's chunks past its end.
    const std::vector<uint8_t>& first = fires.front();
    CHECK(!MCReadFireMessage(std::span(first).first(sizeof(MCMPWideTurretFireMessage) - 1)).has_value());
    CHECK(!MCReadFireMessage(std::span(first).first(sizeof(MCMPWideTurretFireMessage) + 1)).has_value());
    CHECK(!MCReadFireMessage(std::span(first).first(first.size() - 1)).has_value());
}

/// <summary>
/// Port-only (Redux HD): in a match whose map needs MCMatchFeature::ManyTurrets, the roster takes turrets past 1998's
/// 64, and a client aims and fires each from the server's wide messages: by its index past 64, an older update
/// dropped, fire for a turret past the roster given to none.
/// </summary>
TEST_CASE("network: a client in a match with many turrets aims and fires them past 1998's 64 from the wide messages")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    constexpr uint32_t serverId = 1;
    game.ServerID = serverId;
    const MCFeaturesInForce features(MCMatchFeature::ManyTurrets);
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(1, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto target = std::make_shared<FakeMover>();
    game.AddToMoverRoster(target);
    constexpr int32_t turrets = 100;
    std::vector<std::shared_ptr<MCTurret>> roster;

    for (int32_t i = 0; i < turrets; ++i)
    {
        const auto turret = std::make_shared<MCTurret>();
        turret->ObjectClass = MCObjectClass::Turret;
        turret->ObjType = turretType;
        game.AddToTurretRoster(turret);
        roster.push_back(turret);
    }

    CHECK_EQ(game.NumTurrets, turrets);
    CHECK_EQ(roster.back()->NetRosterIndex, turrets - 1);

    // Turret 99 aims at the mover; the rest at nothing.
    std::vector<uint8_t> targets(turrets, 0xff);
    targets.back() = 0;
    const std::vector<std::vector<uint8_t>> updates = MCWideTurretUpdates(4, targets);
    REQUIRE_EQ(updates.size(), 1u);
    roster.front()->Target = target;
    Deliver(serverId, updates.front());
    CHECK(LockObject(roster.back()->Target) == target);
    CHECK(LockObject(roster.front()->Target) == nullptr);
    CHECK_EQ(int{game.TurretUpdateSequence}, 5);

    // An older update is dropped.
    targets.back() = 0xff;
    Deliver(serverId, MCWideTurretUpdates(3, targets).front());
    CHECK(LockObject(roster.back()->Target) == target);

    // Turret 99's shot reaches it; turret 200's, past the roster, no one's.
    constexpr uint32_t shot = 0x2a00;
    const std::vector<MCUnitFire> fire = {{.Index = 99, .Chunks = {shot}}, {.Index = 200, .Chunks = {shot}}};
    const std::vector<std::vector<uint8_t>> fires = MCFireMessages(MCMPMessageType::WideTurretFire, fire);
    REQUIRE_EQ(fires.size(), 1u);
    Deliver(serverId, fires.front());
    CHECK(roster.back()->WeaponFireChunks[1] == std::vector<uint64_t>{shot});
    CHECK(roster.front()->WeaponFireChunks[1].empty());

    // One shorter than its entries is dropped.
    Deliver(serverId, std::span(fires.front()).first(fires.front().size() - 1));
    CHECK_EQ(roster.back()->WeaponFireChunks[1].size(), 1u);
    MasterComponentList = savedComponents;
}

/// <summary>
/// Port-only (Redux HD): the wide mover update carries each mover's move chunk, status chunk and order id, as 1998's
/// MoverUpdate does, from a roster index on: in as few messages as a link carries (56 movers to one), split evenly,
/// each numbered as an update of its own. The weapon fire and critical hit updates go a page of 24 movers to a message,
/// so a roster of 24 is 1998's one message; the start-scenario message's flags past 24 follow the mission's name.
/// </summary>
TEST_CASE("network: the wide mover update carries every mover's chunks and order id, in messages a link carries")
{
    // ManyUnits's 64 movers: two messages of 32, numbered 9 and 10.
    std::vector<MCMoverState> movers(MCMultiPlayer::MaxManyMovers);

    for (size_t i = 0; i < movers.size(); ++i)
    {
        movers[i].Move = 0x10000000u + static_cast<uint32_t>(i);
        movers[i].Status = 0x20000000u + static_cast<uint32_t>(i) * 3;
        movers[i].Order = static_cast<uint8_t>(i * 5);
    }

    const std::vector<std::vector<uint8_t>> updates = MCWideMoverUpdates(9, movers);
    REQUIRE_EQ(updates.size(), 2u);
    std::vector<MCMoverState> read;

    for (size_t i = 0; i < updates.size(); ++i)
    {
        CHECK(updates[i].size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(updates[i]), PlainHeader(MCMPMessageType::WideMoverUpdate));
        const std::optional<MCWideMoverUpdate> update = MCReadWideMoverUpdate(updates[i]);
        REQUIRE(update.has_value());
        CHECK_EQ(update->Sequence, 9 + i);
        CHECK_EQ(update->First, std::ssize(read));
        CHECK_EQ(update->Movers.size(), movers.size() / 2);
        read.insert(read.end(), update->Movers.begin(), update->Movers.end());
    }

    CHECK(read == movers);

    // As many as a message holds fill one; one more makes two, split evenly.
    constexpr size_t moverBytes = 9;
    const std::span<const MCMoverState> all(movers);
    const std::vector<std::vector<uint8_t>> full = MCWideMoverUpdates(0, all.first(MCWideMoverUpdateCapacity));
    REQUIRE_EQ(full.size(), 1u);
    CHECK_EQ(full.front().size(), sizeof(MCMPWideMoverUpdateMessage) + MCWideMoverUpdateCapacity * moverBytes);
    CHECK(full.front().size() + moverBytes > MCMultiPlayer::MaxWireMessage);
    const std::vector<std::vector<uint8_t>> split = MCWideMoverUpdates(0, all.first(MCWideMoverUpdateCapacity + 1));
    REQUIRE_EQ(split.size(), 2u);
    CHECK_EQ(MCReadWideMoverUpdate(split[0])->Movers.size(), 29u);
    CHECK_EQ(MCReadWideMoverUpdate(split[1])->First, 29);
    CHECK_EQ(MCReadWideMoverUpdate(split[1])->Movers.size(), 28u);
    CHECK(MCWideMoverUpdates(0, {}).empty());

    // Short: under its head; a byte short of its movers.
    CHECK(!MCReadWideMoverUpdate(std::span(updates[0]).first(sizeof(MCMPWideMoverUpdateMessage) - 1)).has_value());
    CHECK(!MCReadWideMoverUpdate(std::span(updates[0]).first(updates[0].size() - 1)).has_value());

    // The weapon fire and critical hit updates' pages.
    const std::vector<MCMoverPage> pages1998 = {{.First = 0, .Count = 24}};
    const std::vector<MCMoverPage> pages35 = {{.First = 0, .Count = 24}, {.First = 24, .Count = 11}};
    const MCMoverPage lastOf64{.First = 48, .Count = 16};
    CHECK(MCMoverPages(0).empty());
    CHECK(MCMoverPages(MCMultiPlayer::MaxMovers1998) == pages1998);
    CHECK(MCMoverPages(35) == pages35);
    CHECK_EQ(MCMoverPages(MCMultiPlayer::MaxManyMovers).size(), 3u);
    CHECK(MCMoverPages(MCMultiPlayer::MaxManyMovers).back() == lastOf64);

    // The start's flags past 24: what follows the name's end; none when nothing does, or the name has no end.
    MCMPStartScenarioMessage start{};
    start.Header = GuaranteedHeader(MCMPMessageType::StartScenario);
    const std::span<uint8_t> head = LinkupBytes(start);
    std::vector<uint8_t> message(head.begin(), head.end());
    constexpr std::string_view name = "mp0304t";
    message.insert(message.end(), name.begin(), name.end());
    CHECK(MCStartFlagsPast1998(message).empty());
    message.push_back(0);
    CHECK(MCStartFlagsPast1998(message).empty());
    const std::vector<uint8_t> past = {1, 0, 0, 1, 1};
    message.insert(message.end(), past.begin(), past.end());
    CHECK(std::ranges::equal(MCStartFlagsPast1998(message), past));
}

namespace
{
    /// <summary>A mover for the roster of a match with many units.</summary>
    std::shared_ptr<FakeMover> RosterMech(MCMultiPlayer& game)
    {
        const auto mover = std::make_shared<FakeMover>();
        mover->ObjectClass = MCObjectClass::BattleMech;
        game.AddToMoverRoster(mover);
        return mover;
    }
}

/// <summary>
/// Port-only (Redux HD): in a match whose map needs MCMatchFeature::ManyUnits, the roster takes movers past 1998's 24,
/// and a client gives each what the server says of it: its chunks and order id from the wide mover update (an older one
/// dropped, and one naming movers past the roster), its weapon fire from 1998's update paged from the 25th, and its
/// pilot's escape by ejecting from the start-scenario message's flags after the mission's name.
/// </summary>
TEST_CASE("network: a client in a match with many units updates, fires and starts the movers past 1998's 24")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    constexpr uint32_t serverId = 1;
    game.ServerID = serverId;
    const MCFeaturesInForce features(MCMatchFeature::ManyUnits);
    constexpr int32_t movers = 40;
    std::vector<std::shared_ptr<FakeMover>> roster;

    for (int32_t i = 0; i < movers; ++i)
    {
        roster.push_back(RosterMech(game));
    }

    CHECK_EQ(game.NumMovers, movers);
    CHECK_EQ(roster.back()->NetRosterIndex, movers - 1);
    game.MoverUpdateSequence = 4;

    // Update 6, in one message.
    constexpr uint32_t moveBase = 0x100;
    constexpr uint32_t statusBase = 0x200;
    std::vector<MCMoverState> states(movers);

    for (size_t i = 0; i < states.size(); ++i)
    {
        states[i].Move = moveBase + static_cast<uint32_t>(i);
        states[i].Status = statusBase + static_cast<uint32_t>(i);
        states[i].Order = static_cast<uint8_t>(i);
    }

    const std::vector<std::vector<uint8_t>> updates = MCWideMoverUpdates(6, states);
    REQUIRE_EQ(updates.size(), 1u);
    Deliver(serverId, updates.front());
    CHECK_CALLED_WITH(roster.front()->MoveChunks, moveBase);
    CHECK_CALLED_WITH(roster.back()->MoveChunks, moveBase + movers - 1);
    // Two updates (4 and 5) were missed: the status is two updates old.
    CHECK_CALLED_WITH(roster.back()->StatusChunks, 2, statusBase + movers - 1);
    CHECK_EQ(roster.back()->FakePilot->LastTacOrderId, movers - 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // Update 5 arrives late, and update 8 names a mover past the roster: both dropped.
    Deliver(serverId, MCWideMoverUpdates(5, states).front());
    states.emplace_back();
    Deliver(serverId, MCWideMoverUpdates(8, states).front());
    CHECK_CALLED(roster.back()->MoveChunks, 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 7);

    // Weapon fire for the page from the 25th: mover 30's shot.
    constexpr size_t fireCounts = 10;
    constexpr size_t fireChunks = 0x22;
    constexpr uint32_t shot = 0x2a00;
    std::vector<uint8_t> fire =
        Message(MCMPMessageType::MoverWeaponFireUpdate,
                {0, 0, 0, 0, 0, 0, MCMultiPlayer::MaxMovers1998, movers - MCMultiPlayer::MaxMovers1998});
    fire.resize(fireChunks, 0);
    fire[fireCounts + 30 - MCMultiPlayer::MaxMovers1998] = 1;
    PutWord(fire, shot);
    HandleAppMoverWeaponFireUpdate(serverId, fire);
    CHECK_EQ(roster[30]->NumWeaponFireChunks[1], 1);
    CHECK_EQ(roster[30]->WeaponFireChunks[1][0], shot);
    CHECK_EQ(roster[30 - MCMultiPlayer::MaxMovers1998]->NumWeaponFireChunks[1], 0);

    // The start: mover 0's and mover 39's pilots escape by ejecting, mover 38's doesn't.
    roster[movers - 2]->FakePilot->EscapesThruEjection = 1;
    MCMPStartScenarioMessage start{};
    start.Header = GuaranteedHeader(MCMPMessageType::StartScenario);
    start.MoverFlags[0] = 1;
    const std::span<uint8_t> head = LinkupBytes(start);
    std::vector<uint8_t> message(head.begin(), head.end());
    constexpr std::string_view name = "mp0304t";
    message.insert(message.end(), name.begin(), name.end());
    message.push_back(0);
    message.resize(message.size() + movers - MCMultiPlayer::MaxMovers1998, 0);
    message.back() = 1;
    game.InMission = false;
    HandleAppStartScenario(serverId, message);
    CHECK(game.InMission);
    CHECK_EQ(roster.front()->FakePilot->EscapesThruEjection, 1);
    CHECK_EQ(roster[1]->FakePilot->EscapesThruEjection, 0);
    CHECK_EQ(roster[movers - 2]->FakePilot->EscapesThruEjection, 0);
    CHECK_EQ(roster.back()->FakePilot->EscapesThruEjection, 1);
}

/// <summary>
/// Port-only (Redux HD): the chunks of a match whose map needs MCMatchFeature::ManyUnits name a mover by six bits of
/// its roster index: a shot keeps the sixth at bit 31 and a hit at bit 27, which no chunk of 1998's sets, the low five
/// where 1998's have them; a status's target, a pilot's kill and an order's target sit at their word's top as before,
/// read in six bits. A mover under 32 packs as 1998's did.
/// </summary>
TEST_CASE("network: the chunks name movers from 32 to 63 in six bits, and those under 32 as 1998's did")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const MCFeaturesInForce features(MCMatchFeature::ManyUnits);
    std::vector<std::shared_ptr<FakeMover>> roster;

    for (int32_t i = 0; i < MCMultiPlayer::MaxManyMovers; ++i)
    {
        roster.push_back(RosterMech(game));
    }

    // A turret attacker whose weapon is a laser, then a missile launcher.
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(2, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    MasterComponentList[1].Form = MCComponentForm::WeaponMissile;
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto attacker = std::make_shared<MCTurret>();
    attacker->ObjectClass = MCObjectClass::Turret;
    attacker->ObjType = turretType;

    // Weapon 7 hits mover 37 (32 + 5) in location 3, from the right; then mover 31, the last 1998's chunks name.
    MCWeaponFireChunk fire;
    fire.Init();
    fire.BuildMoverTarget(*roster[37], 7, 1, 100.0f, 0, 0, 0, 3);
    MCWeaponFireChunk received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (5u << 8) | (5u << 13) | (3u << 17) | (1u << 31));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, 37);
    fire.Init();
    fire.BuildMoverTarget(*roster[31], 7, 1, 100.0f, 0, 0, 0, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (31u << 8) | (5u << 13) | (3u << 17));
    CHECK_EQ(received.TargetId, 31);

    // The missile launcher's 9 missiles at mover 63: the counts below the target, the sixth bit still at the top.
    turretType->WeaponType = 1;
    fire.Init();
    fire.BuildMoverTarget(*roster[63], 7, 1, 0.0f, 9, 7, 3, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data,
             0u | (7u << 2) | (1u << 7) | (3u << 8) | (7u << 12) | (9u << 16) | (31u << 20) | (5u << 25) | (1u << 31));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, 63);
    MasterComponentList = savedComponents;

    // A hit on mover 45 (32 + 13).
    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.TargetType = 0;
    hit.TargetId = 45;
    hit.Cause = -2;
    hit.Damage = 12.25f;
    hit.HitLocation = 4;
    hit.EntryAngle = 2;
    hit.Pack();
    CHECK_EQ(hit.Data, 0u | (49u << 2) | (13u << 12) | (5u << 17) | (6u << 20) | (2u << 24) | (1u << 27));
    MCWeaponHitChunk hitReceived = EmptyWeaponHitChunk();
    hitReceived.Data = hit.Data;
    hitReceived.Unpack();
    CHECK(hitReceived.EqualTo(hit) != 0);
    CHECK_EQ(hitReceived.TargetId, 45);

    // A status whose target is mover 50 (the check's error a global, which only an unpack clears).
    MCStatusChunk status;
    status.BodyState = 2;
    status.TargetType = 1;
    status.TargetId = 50;
    StatusChunkUnpackErr = 0;
    status.Pack();
    CHECK_EQ(StatusChunkUnpackErr, 0);
    CHECK_EQ(status.Data, 2u | (1u << 5) | (50u << 8));
    MCStatusChunk statusReceived;
    statusReceived.Data = status.Data;
    statusReceived.Unpack();
    CHECK_EQ(StatusChunkUnpackErr, 0);
    CHECK_EQ(statusReceived.TargetId, 50);

    // Mover 60's pilot's kill.
    MCWorldStateChunk kill;
    kill.BuildPilotKillStat(60, 4, MCMultiPlayer::MaxManyMovers);
    const MCWorldStateChunk killed = RoundTrip(kill);
    CHECK_EQ(kill.Data, 9u | (4u << 4) | (60u << 7));
    CHECK_EQ(killed.Param1, 60);

    // An order to attack mover 40.
    MCTacticalOrder order;
    order.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 1);
    order.Target = roster[40];
    order.Pack();
    MCTacticalOrder orderReceived;
    orderReceived.Data[0] = order.Data[0];
    orderReceived.Data[1] = order.Data[1];
    orderReceived.Unpack();
    CHECK(LockObject(orderReceived.Target) == roster[40]);
}

/// <summary>
/// Port-only (Redux HD): the roster holds 1998's 24 movers, ManyUnits' 64, MoreUnits' 256, by the features in force.
/// </summary>
TEST_CASE("network: the mover roster holds 24, 64 with many units, 256 with more units")
{
    CHECK_EQ(MCMultiPlayer::RosterLimit(), MCMultiPlayer::MaxMovers1998);
    {
        const MCFeaturesInForce features(MCMatchFeature::ManyUnits);
        CHECK_EQ(MCMultiPlayer::RosterLimit(), MCMultiPlayer::MaxManyMovers);
    }

    {
        const MCFeaturesInForce features(MCMatchFeature::MoreUnits);
        CHECK_EQ(MCMultiPlayer::RosterLimit(), MCMultiPlayer::MaxMovers);
    }

    {
        const MCFeaturesInForce features(MCMatchFeature::ManyUnits | MCMatchFeature::MoreUnits);
        CHECK_EQ(MCMultiPlayer::RosterLimit(), MCMultiPlayer::MaxMovers);
    }

    CHECK_EQ(MCMultiPlayer::MaxMovers, 256);
}

/// <summary>
/// Port-only (Redux HD): a match whose map needs MCMatchFeature::MoreUnits names every unit in 16 bits: the mover
/// update's first mover and count, each fire entry (a chunk taking six bytes, its index's rest above the word), each
/// mover's critical hits and radio lines, each turret's target. Each reads back whole from as many messages as a link
/// carries; one shorter than its head or its entries is refused.
/// </summary>
TEST_CASE("network: a match with more units names every unit in 16 bits, in messages a link carries")
{
    // 256 movers' update: five messages of 52 or fewer, numbered 9 to 13, each head's first and count 16 bits.
    std::vector<MCMoverState> movers(MCMultiPlayer::MaxMovers);

    for (size_t i = 0; i < movers.size(); ++i)
    {
        movers[i].Move = 0x10000000u + static_cast<uint32_t>(i);
        movers[i].Status = 0x20000000u + static_cast<uint32_t>(i) * 3;
        movers[i].Order = static_cast<uint8_t>(i * 5);
    }

    const std::vector<std::vector<uint8_t>> updates =
        MCWideMoverUpdates(9, movers, MCMPMessageType::MoreUnitsMoverUpdate);
    REQUIRE_EQ(updates.size(), 5u);
    std::vector<MCMoverState> read;

    for (size_t i = 0; i < updates.size(); ++i)
    {
        CHECK(updates[i].size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(updates[i]), PlainHeader(MCMPMessageType::MoreUnitsMoverUpdate));
        const std::optional<MCWideMoverUpdate> update = MCReadWideMoverUpdate(updates[i]);
        REQUIRE(update.has_value());
        CHECK_EQ(update->Sequence, 9 + i);
        CHECK_EQ(update->First, std::ssize(read));
        read.insert(read.end(), update->Movers.begin(), update->Movers.end());
    }

    CHECK(read == movers);
    CHECK_EQ(MCReadWideMoverUpdate(updates.back())->First, 208);
    CHECK_EQ(updates.back().size(), sizeof(MCMPMoreUnitsMoverUpdateMessage) + 48 * 9);
    CHECK(!MCReadWideMoverUpdate(std::span(updates[0]).first(sizeof(MCMPMoreUnitsMoverUpdateMessage) - 1)).has_value());
    CHECK(!MCReadWideMoverUpdate(std::span(updates[0]).first(updates[0].size() - 1)).has_value());

    // The fire chunks: four bytes in the wide turret fire, six in a MoreUnits match's.
    CHECK_EQ(MCFireChunkBytes(MCMPMessageType::WideTurretFire), sizeof(uint32_t));
    CHECK_EQ(MCFireChunkBytes(MCMPMessageType::MoreUnitsMoverFire), MCMoreUnitsChunkBytes);
    CHECK_EQ(MCFireChunkBytes(MCMPMessageType::MoreUnitsTurretFire), MCMoreUnitsChunkBytes);
    CHECK_EQ(MCFireChunkBytes(MCMPMessageType::MoreUnitsMoverUpdate), 0u);

    // Movers 0 and 255 fire, a shot's index rest up to the 16th bit; mover 255's 300 chunks more than a message holds.
    for (const MCMPMessageType type : {MCMPMessageType::MoreUnitsMoverFire, MCMPMessageType::MoreUnitsTurretFire})
    {
        std::vector<MCUnitFire> fire = {{.Index = 0, .Chunks = {0x100}},
                                        {.Index = 64, .Chunks = {0x200 | (uint64_t{0x3ff} << 32), 0x300}},
                                        {.Index = 255, .Chunks = {}}};

        for (uint64_t i = 0; i < 300; ++i)
        {
            fire[2].Chunks.push_back(0x80001000u + (i << 8) + ((i % 4) << 32));
        }

        fire.push_back({.Index = 0xfffe, .Chunks = {0xffffffffffffull}});
        const std::vector<std::vector<uint8_t>> fires = MCFireMessages(type, fire);
        CHECK(fires.size() > 3);
        std::map<uint16_t, std::vector<uint64_t>> firedBy;
        size_t chunks = 0;

        for (const std::vector<uint8_t>& message : fires)
        {
            CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
            CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(type));
            const std::optional<std::vector<MCUnitFire>> unitsFired = MCReadFireMessage(message);
            REQUIRE(unitsFired.has_value());
            size_t messageChunks = 0;

            for (const MCUnitFire& unit : *unitsFired)
            {
                CHECK(!unit.Chunks.empty());
                messageChunks += unit.Chunks.size();
                firedBy[unit.Index].insert(firedBy[unit.Index].end(), unit.Chunks.begin(), unit.Chunks.end());
            }

            CHECK_EQ(message.size(), sizeof(MCMPWideTurretFireMessage) +
                                         unitsFired->size() * sizeof(MCMPWideTurretFireEntry) +
                                         messageChunks * MCMoreUnitsChunkBytes);
            chunks += messageChunks;
        }

        CHECK_EQ(chunks, 304u);
        CHECK_EQ(firedBy.size(), fire.size());

        for (const MCUnitFire& unit : fire)
        {
            CHECK(firedBy[unit.Index] == unit.Chunks);
        }

        CHECK(MCFireMessages(type, {}).empty());
        const std::vector<uint8_t>& first = fires.front();
        CHECK(!MCReadFireMessage(std::span(first).first(sizeof(MCMPWideTurretFireMessage) - 1)).has_value());
        CHECK(!MCReadFireMessage(std::span(first).first(first.size() - 1)).has_value());
    }

    // 600 turrets' targets, two bytes each: three messages, numbered 4 to 6; movers 255 and none among them.
    std::vector<uint16_t> targets(600);

    for (size_t i = 0; i < targets.size(); ++i)
    {
        targets[i] = i % 3 == 0 ? MCMoreUnitsNoTarget : static_cast<uint16_t>(i % 256);
    }

    const std::vector<std::vector<uint8_t>> aims = MCMoreUnitsTurretUpdates(4, targets);
    REQUIRE_EQ(aims.size(), 3u);
    std::vector<uint16_t> aimed;

    for (size_t i = 0; i < aims.size(); ++i)
    {
        CHECK(aims[i].size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(aims[i]), PlainHeader(MCMPMessageType::MoreUnitsTurretUpdate));
        const std::optional<MCMoreUnitsTurretUpdate> update = MCReadMoreUnitsTurretUpdate(aims[i]);
        REQUIRE(update.has_value());
        CHECK_EQ(update->Sequence, 4 + i);
        CHECK_EQ(update->First, aimed.size());
        aimed.insert(aimed.end(), update->Targets.begin(), update->Targets.end());
    }

    CHECK(aimed == targets);
    CHECK_EQ(std::ranges::count(aimed, uint16_t{255}), 1);
    CHECK(MCMoreUnitsTurretUpdates(0, {}).empty());
    CHECK(!MCReadMoreUnitsTurretUpdate(std::span(aims[0]).first(sizeof(MCMPWideTurretUpdateMessage) - 1)).has_value());

    // Critical hits and radio lines for 40 movers up to 255, the most of each a mover queues: many messages, each mover
    // whole in one.
    std::vector<MCUnitCriticalHits> hits;

    for (uint16_t i = 0; i < 40; ++i)
    {
        MCUnitCriticalHits mover{.Index = static_cast<uint16_t>(255 - i * 6)};
        mover.CriticalHits.assign(i % 2 == 0 ? size_t{MCMover::MaxWeaponFireChunks} : size_t{i},
                                  static_cast<uint8_t>(i));
        mover.Radio.assign(size_t{i} % MCMover::MaxRadioChunks, static_cast<uint8_t>(0x80 + i));
        hits.push_back(std::move(mover));
    }

    const std::vector<std::vector<uint8_t>> criticals = MCMoreUnitsCriticalHitMessages(hits);
    CHECK(criticals.size() > 5);
    std::vector<MCUnitCriticalHits> hitsRead;

    for (const std::vector<uint8_t>& message : criticals)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(MCMPMessageType::MoreUnitsCriticalHits));
        const std::optional<std::vector<MCUnitCriticalHits>> movers = MCReadMoreUnitsCriticalHits(message);
        REQUIRE(movers.has_value());
        hitsRead.insert(hitsRead.end(), movers->begin(), movers->end());
    }

    CHECK(hitsRead == hits);
    CHECK(MCMoreUnitsCriticalHitMessages({}).empty());
    const std::vector<uint8_t>& first = criticals.front();
    CHECK(
        !MCReadMoreUnitsCriticalHits(std::span(first).first(sizeof(MCMPMoreUnitsCriticalHitsMessage) - 1)).has_value());
    CHECK(
        !MCReadMoreUnitsCriticalHits(std::span(first).first(sizeof(MCMPMoreUnitsCriticalHitsMessage) + 1)).has_value());
    CHECK(!MCReadMoreUnitsCriticalHits(std::span(first).first(first.size() - 1)).has_value());
}

/// <summary>
/// Port-only (Redux HD): in a match whose map needs MCMatchFeature::MoreUnits, the roster takes 256 movers, and a client
/// gives each what the server says of it in 16 bits: its chunks and order id from the mover update, its weapon fire,
/// its critical hits and radio lines, a turret's aim at it, its pilot's escape by ejecting from the start's flags. A
/// mover or turret past the roster gets nothing.
/// </summary>
TEST_CASE("network: a client in a match with more units updates, fires, hits, aims and starts the movers past 64")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    constexpr uint32_t serverId = 1;
    game.ServerID = serverId;
    const MCFeaturesInForce features(MCMatchFeature::MoreUnits);
    constexpr int32_t movers = MCMultiPlayer::MaxMovers;
    constexpr int32_t last = movers - 1;
    std::vector<std::shared_ptr<FakeMover>> roster;

    for (int32_t i = 0; i < movers; ++i)
    {
        roster.push_back(RosterMech(game));
    }

    CHECK_EQ(game.NumMovers, movers);
    CHECK_EQ(roster.back()->NetRosterIndex, last);
    game.MoverUpdateSequence = 6;

    // Updates 6 to 10, one each message.
    constexpr uint32_t moveBase = 0x100;
    constexpr uint32_t statusBase = 0x200;
    std::vector<MCMoverState> states(movers);

    for (size_t i = 0; i < states.size(); ++i)
    {
        states[i].Move = moveBase + static_cast<uint32_t>(i);
        states[i].Status = statusBase + static_cast<uint32_t>(i);
        states[i].Order = static_cast<uint8_t>(i);
    }

    const std::vector<std::vector<uint8_t>> updates =
        MCWideMoverUpdates(6, states, MCMPMessageType::MoreUnitsMoverUpdate);

    for (const std::vector<uint8_t>& update : updates)
    {
        Deliver(serverId, update);
    }

    CHECK_CALLED_WITH(roster.front()->MoveChunks, moveBase);
    CHECK_CALLED_WITH(roster[200]->MoveChunks, moveBase + 200);
    CHECK_CALLED_WITH(roster.back()->MoveChunks, moveBase + last);
    CHECK_CALLED_WITH(roster.back()->StatusChunks, 0, statusBase + last);
    CHECK_EQ(roster.back()->FakePilot->LastTacOrderId, last);
    CHECK_EQ(int{game.MoverUpdateSequence}, 6 + std::ssize(updates));

    // Weapon fire for movers 200 and 255, its index rest kept; mover 300's, past the roster, no one's.
    constexpr uint64_t shot = 0x2a00 | (uint64_t{3} << 32);
    const std::vector<MCUnitFire> fire = {
        {.Index = 200, .Chunks = {shot}}, {.Index = last, .Chunks = {shot, shot}}, {.Index = 300, .Chunks = {shot}}};
    const std::vector<std::vector<uint8_t>> fires = MCFireMessages(MCMPMessageType::MoreUnitsMoverFire, fire);
    REQUIRE_EQ(fires.size(), 1u);
    Deliver(serverId, fires.front());
    CHECK_EQ(roster[200]->NumWeaponFireChunks[1], 1);
    CHECK_EQ(roster[200]->WeaponFireChunks[1][0], shot);
    CHECK_EQ(roster.back()->NumWeaponFireChunks[1], 2);
    CHECK_EQ(roster[200 - MCMultiPlayer::MaxManyMovers]->NumWeaponFireChunks[1], 0);

    // Critical hits and a radio line for mover 255.
    const std::vector<MCUnitCriticalHits> hits = {{.Index = last, .CriticalHits = {5, 6}, .Radio = {1}},
                                                  {.Index = 300, .CriticalHits = {7}, .Radio = {}}};
    Deliver(serverId, MCMoreUnitsCriticalHitMessages(hits).front());
    CHECK_EQ(roster.back()->NumCriticalHitChunks[1], 2);
    CHECK_EQ(roster.back()->NumRadioChunks[1], 1);

    // A turret aims at mover 255, then at none, then at one past the roster (none).
    const auto turret = std::make_shared<MCTurret>();
    turret->ObjectClass = MCObjectClass::Turret;
    game.AddToTurretRoster(turret);
    Deliver(serverId, MCMoreUnitsTurretUpdates(0, std::vector<uint16_t>{last}).front());
    CHECK(LockObject(turret->Target) == roster.back());
    Deliver(serverId, MCMoreUnitsTurretUpdates(1, std::vector<uint16_t>{MCMoreUnitsNoTarget}).front());
    CHECK(LockObject(turret->Target) == nullptr);
    Deliver(serverId, MCMoreUnitsTurretUpdates(2, std::vector<uint16_t>{last}).front());
    Deliver(serverId, MCMoreUnitsTurretUpdates(3, std::vector<uint16_t>{300}).front());
    CHECK(LockObject(turret->Target) == nullptr);

    // The start: mover 255's pilot escapes by ejecting, its flag the 232nd past the name.
    MCMPStartScenarioMessage start{};
    start.Header = GuaranteedHeader(MCMPMessageType::StartScenario);
    const std::span<uint8_t> head = LinkupBytes(start);
    std::vector<uint8_t> message(head.begin(), head.end());
    constexpr std::string_view name = "mp0304t";
    message.insert(message.end(), name.begin(), name.end());
    message.push_back(0);
    message.resize(message.size() + movers - MCMultiPlayer::MaxMovers1998, 0);
    message.back() = 1;
    CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
    game.InMission = false;
    HandleAppStartScenario(serverId, message);
    CHECK(game.InMission);
    CHECK_EQ(roster[last - 1]->FakePilot->EscapesThruEjection, 0);
    CHECK_EQ(roster.back()->FakePilot->EscapesThruEjection, 1);
}

/// <summary>
/// Port: update numbers come in RFC 1982's order (MCSerialBefore). Its section 5.2's pairs at 8 bits, the first of each
/// greater; its undefined pairs, half the numbers apart, in neither order; every other pair of different numbers in one.
/// At the updates' 16 bits the number after 65,535 is 0, and later.
/// </summary>
TEST_CASE("network: update numbers come in RFC 1982's order, counted round the top of their bits")
{
    constexpr std::array<std::pair<uint8_t, uint8_t>, 10> greater = {
        {{1, 0}, {44, 0}, {100, 0}, {100, 44}, {200, 100}, {255, 200}, {0, 255}, {100, 255}, {0, 200}, {44, 200}}};

    for (const auto& [later, earlier] : greater)
    {
        CHECK(MCSerialBefore(earlier, later));
        CHECK(!MCSerialBefore(later, earlier));
    }

    constexpr int numbers = UINT8_MAX + 1;
    constexpr int half = numbers / 2;
    int misordered = 0;

    for (int a = 0; a < numbers; ++a)
    {
        for (int b = 0; b < numbers; ++b)
        {
            const auto first = static_cast<uint8_t>(a);
            const auto second = static_cast<uint8_t>(b);
            const int orders = int{MCSerialBefore(first, second)} + int{MCSerialBefore(second, first)};
            const int expected = a == b || std::abs(a - b) == half ? 0 : 1;
            misordered += orders == expected ? 0 : 1;
        }
    }

    CHECK_EQ(misordered, 0);

    constexpr uint16_t top = UINT16_MAX;
    CHECK(MCSerialBefore<uint16_t>(top, 0));
    CHECK(!MCSerialBefore<uint16_t>(0, top));
    CHECK(MCSerialBefore<uint16_t>(top - 1, 1));
    CHECK(MCSerialBefore<uint16_t>(4, 6));
    CHECK(!MCSerialBefore<uint16_t>(6, 4));
    CHECK(!MCSerialBefore<uint16_t>(6, 6));
}

/// <summary>
/// Port-only (Redux HD) (OB-274): a host drops out as the mover and turret updates' numbers come round from 65,535 to 0,
/// its last updates reaching one guest only. That guest, taking the match over, numbers its own on from 0; the other,
/// still awaiting 65,535, takes them from 0 on in every kind of update (1998's, the wide ones and MoreUnits'), and drops
/// the old host's 65,535 when it comes late. The original dropped every update after, and that guest's units stood
/// still for the rest of the match.
/// </summary>
TEST_CASE("network: a client that missed the last updates before their numbers came round to 0 takes the next server's")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const std::shared_ptr<FakeMover> mover = RosterMech(game);
    const auto turret = std::make_shared<MCTurret>();
    turret->ObjectClass = MCObjectClass::Turret;
    game.AddToTurretRoster(turret);
    constexpr uint32_t oldServer = 1;
    constexpr uint32_t newServer = 2;
    constexpr uint16_t top = UINT16_MAX;
    constexpr uint8_t moverIndex = 0;
    constexpr uint8_t noTarget = UINT8_MAX;
    constexpr uint8_t orderId = 3;
    constexpr uint32_t moveChunk = 0x100;
    constexpr uint32_t statusChunk = 0x200;

    // 1998's updates for the one mover and the one turret.
    const auto numbered = [](MCMPMessageType type, uint16_t sequence)
    { return Message(type, {static_cast<uint8_t>(sequence), static_cast<uint8_t>(sequence >> CHAR_BIT)}); };
    const auto moverUpdate = [&](uint16_t sequence, uint32_t step)
    {
        std::vector<uint8_t> update = numbered(MCMPMessageType::MoverUpdate, sequence);
        PutWord(update, moveChunk + step);
        PutWord(update, statusChunk + step);
        update.push_back(orderId);
        return update;
    };

    const auto turretUpdate = [&](uint16_t sequence, uint8_t target)
    {
        std::vector<uint8_t> update = numbered(MCMPMessageType::TurretUpdate, sequence);
        update.push_back(target);
        return update;
    };

    const auto states = [&](uint32_t step)
    { return std::vector<MCMoverState>{{.Move = moveChunk + step, .Status = statusChunk + step, .Order = orderId}}; };

    // The guest taking over got the old server's 65,535s: it numbers its own on from 0.
    game.MoverUpdateSequence = top;
    game.TurretUpdateSequence = top;
    HandleAppMoverUpdate(oldServer, moverUpdate(top, 0));
    HandleAppTurretUpdate(oldServer, turretUpdate(top, noTarget));
    CHECK_EQ(int{game.MoverUpdateSequence}, 0);
    CHECK_EQ(int{game.TurretUpdateSequence}, 0);

    // The other guest, still awaiting 65,535, takes the new server's 0 in each kind of update, one update missed.
    game.MoverUpdateSequence = top;
    game.TurretUpdateSequence = top;
    HandleAppMoverUpdate(newServer, moverUpdate(0, 1));
    CHECK_CALLED_WITH(mover->MoveChunks, moveChunk + 1);
    CHECK_CALLED_WITH(mover->StatusChunks, 1, statusChunk + 1);
    CHECK_EQ(int{game.MoverUpdateSequence}, 1);

    game.MoverUpdateSequence = top;
    HandleAppWideMoverUpdate(newServer, MCWideMoverUpdates(0, states(2)).front());
    CHECK_CALLED_WITH(mover->MoveChunks, moveChunk + 2);
    CHECK_CALLED_WITH(mover->StatusChunks, 1, statusChunk + 2);
    CHECK_EQ(int{game.MoverUpdateSequence}, 1);

    game.MoverUpdateSequence = top;
    HandleAppWideMoverUpdate(newServer,
                             MCWideMoverUpdates(0, states(3), MCMPMessageType::MoreUnitsMoverUpdate).front());
    CHECK_CALLED_WITH(mover->MoveChunks, moveChunk + 3);
    CHECK_CALLED_WITH(mover->StatusChunks, 1, statusChunk + 3);
    CHECK_EQ(int{game.MoverUpdateSequence}, 1);

    HandleAppTurretUpdate(newServer, turretUpdate(0, moverIndex));
    CHECK(LockObject(turret->Target) == mover);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);

    game.TurretUpdateSequence = top;
    HandleAppWideTurretUpdate(newServer, MCWideTurretUpdates(0, std::vector<uint8_t>{noTarget}).front());
    CHECK(LockObject(turret->Target) == nullptr);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);

    game.TurretUpdateSequence = top;
    HandleAppMoreUnitsTurretUpdate(newServer, MCMoreUnitsTurretUpdates(0, std::vector<uint16_t>{moverIndex}).front());
    CHECK(LockObject(turret->Target) == mover);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);

    // The old server's 65,535s come late: older, dropped.
    HandleAppMoverUpdate(oldServer, moverUpdate(top, 0));
    HandleAppWideMoverUpdate(oldServer, MCWideMoverUpdates(top, states(0)).front());
    HandleAppTurretUpdate(oldServer, turretUpdate(top, noTarget));
    HandleAppMoreUnitsTurretUpdate(oldServer,
                                   MCMoreUnitsTurretUpdates(top, std::vector<uint16_t>{MCMoreUnitsNoTarget}).front());
    CHECK_CALLED(mover->MoveChunks, 4);
    CHECK(LockObject(turret->Target) == mover);
    CHECK_EQ(int{game.MoverUpdateSequence}, 1);
    CHECK_EQ(int{game.TurretUpdateSequence}, 1);
}

/// <summary>
/// Port-only (Redux HD): the chunks of a match whose map needs MCMatchFeature::MoreUnits name a mover past 63: a shot
/// keeps its index's bits from the seventh on above its word (bits 32-41 of MCWeaponFireChunk::Data, a MoreUnits
/// fire message's six bytes), a hit its bits from the sixth on in its word's spare bits 27-31 (ten bits); a status's
/// target, a pilot's kill and an order's target read 16 bits at their word's top. A mover under 64 packs as a ManyUnits
/// match's did, its word alone.
/// </summary>
TEST_CASE("network: the chunks name movers from 64 to 255 in a match with more units, and those under 64 as before")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    const MCFeaturesInForce features(MCMatchFeature::MoreUnits);
    std::vector<std::shared_ptr<FakeMover>> roster;

    for (int32_t i = 0; i < MCMultiPlayer::MaxMovers; ++i)
    {
        roster.push_back(RosterMech(game));
    }

    // A turret attacker whose weapon is a laser, then a missile launcher.
    const std::vector<MCMasterComponent> savedComponents = MasterComponentList;
    MasterComponentList.assign(2, MCMasterComponent{});
    MasterComponentList[0].Form = MCComponentForm::WeaponEnergy;
    MasterComponentList[1].Form = MCComponentForm::WeaponMissile;
    const auto turretType = std::make_shared<MCTurretType>();
    turretType->WeaponType = 0;
    const auto attacker = std::make_shared<MCTurret>();
    attacker->ObjectClass = MCObjectClass::Turret;
    attacker->ObjType = turretType;

    // Weapon 7 hits mover 255 (low five 31, sixth 1, rest 3) in location 3, from the right; mover 37 packs as a
    // ManyUnits match's did.
    MCWeaponFireChunk fire;
    fire.Init();
    fire.BuildMoverTarget(*roster[255], 7, 1, 100.0f, 0, 0, 0, 3);
    MCWeaponFireChunk received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data,
             0u | (7u << 2) | (1u << 7) | (31u << 8) | (5u << 13) | (3u << 17) | (1u << 31) | (uint64_t{3} << 32));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, 255);
    fire.Init();
    fire.BuildMoverTarget(*roster[37], 7, 1, 100.0f, 0, 0, 0, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (5u << 8) | (5u << 13) | (3u << 17) | (1u << 31));
    CHECK_EQ(received.TargetId, 37);

    // The missile launcher's 9 missiles at mover 200 (low five 8, sixth 0, rest 3).
    turretType->WeaponType = 1;
    fire.Init();
    fire.BuildMoverTarget(*roster[200], 7, 1, 0.0f, 9, 7, 3, 3);
    received = RoundTrip(fire, *attacker);
    CHECK_EQ(fire.Data, 0u | (7u << 2) | (1u << 7) | (3u << 8) | (7u << 12) | (9u << 16) | (8u << 20) | (5u << 25) |
                            (uint64_t{3} << 32));
    CHECK(received.EqualTo(fire) != 0);
    CHECK_EQ(received.TargetId, 200);
    MasterComponentList = savedComponents;

    // A hit on mover 255 (low five 31, the rest 7 at bit 27); one on mover 45 as a ManyUnits match's.
    MCWeaponHitChunk hit = EmptyWeaponHitChunk();
    hit.TargetType = 0;
    hit.TargetId = 255;
    hit.Cause = -2;
    hit.Damage = 12.25f;
    hit.HitLocation = 4;
    hit.EntryAngle = 2;
    hit.Pack();
    CHECK_EQ(hit.Data, 0u | (49u << 2) | (31u << 12) | (5u << 17) | (6u << 20) | (2u << 24) | (7u << 27));
    MCWeaponHitChunk hitReceived = EmptyWeaponHitChunk();
    hitReceived.Data = hit.Data;
    hitReceived.Unpack();
    CHECK(hitReceived.EqualTo(hit) != 0);
    CHECK_EQ(hitReceived.TargetId, 255);
    hit.TargetId = 45;
    hit.Pack();
    CHECK_EQ(hit.Data, 0u | (49u << 2) | (13u << 12) | (5u << 17) | (6u << 20) | (2u << 24) | (1u << 27));

    // A status whose target is mover 250.
    MCStatusChunk status;
    status.BodyState = 2;
    status.TargetType = 1;
    status.TargetId = 250;
    StatusChunkUnpackErr = 0;
    status.Pack();
    CHECK_EQ(StatusChunkUnpackErr, 0);
    CHECK_EQ(status.Data, 2u | (1u << 5) | (250u << 8));
    MCStatusChunk statusReceived;
    statusReceived.Data = status.Data;
    statusReceived.Unpack();
    CHECK_EQ(StatusChunkUnpackErr, 0);
    CHECK_EQ(statusReceived.TargetId, 250);

    // Mover 255's pilot's kill.
    MCWorldStateChunk kill;
    kill.BuildPilotKillStat(255, 4, MCMultiPlayer::MaxMovers);
    const MCWorldStateChunk killed = RoundTrip(kill);
    CHECK_EQ(kill.Data, 9u | (4u << 4) | (255u << 7));
    CHECK_EQ(killed.Param1, 255);

    // An order to attack mover 254.
    MCTacticalOrder order;
    order.Reset(MCOrderOrigin::Player, MCTacticalOrderCode::AttackObject, 1);
    order.Target = roster[254];
    order.Pack();
    MCTacticalOrder orderReceived;
    orderReceived.Data[0] = order.Data[0];
    orderReceived.Data[1] = order.Data[1];
    orderReceived.Unpack();
    CHECK(LockObject(orderReceived.Target) == roster[254]);
}

/// <summary>
/// The server's fire spreading to a forest tile, a bridge or a wall (a misc terrain object) gives that object's fire
/// more burn time on each client. Clients took the object for a terrain object, another class, and crashed.
/// </summary>
TEST_CASE("network: a client lights the forest tile the server's fire spread to")
{
    ClientGame client;
    client.Scope.Context().SetObjectSystem(std::make_shared<MCObjectSystem>(std::make_unique<MCObjectTypeManager>()));
    client.Scope.Context().SetEffectSystem(std::make_unique<MCEffectSystem>(4, 30.0f));

    // A forest tile in block 3 (vertex 17, item 5), burning with a second left.
    const auto forest = std::make_shared<MCMiscTerrainObject>();
    forest->ObjType = std::make_shared<MCMiscTerrainObjectType>();
    forest->ObjectClass = MCObjectClass::MiscTerrainObject;
    forest->SetPartId(0x1000 + 3 * 0xc80 + 17 * 8 + 5);
    const std::shared_ptr<MCObjectList> block = ObjectList()->FindOrAddList("RBlk3");
    block->Add(forest);
    const auto fire = std::make_shared<MCFire>();
    fire->Flames.resize(1);
    fire->Flames[0].TimeLeftToBurn = 1.0f;
    forest->FireObject.Light(fire);

    MCWorldStateChunk spread;
    spread.BuildTerrainFire(*forest, 10);
    spread.Pack();
    std::vector<uint8_t> world = Message(MCMPMessageType::WorldStateUpdate, {0, 0, 0, 0, 0, 0, 1, 0});
    PutWord(world, spread.Data);
    HandleAppWorldStateUpdate(1, world);
    CHECK_EQ(fire->Flames[0].TimeLeftToBurn, 11.0f);

    CHECK(block->Remove(*forest));
}

/// <summary>
/// A critical hit the server sends names a body location and critical space; one on an empty space (item 0xff) or a
/// location the mech doesn't have is skipped (issue #25: the original hit inventory item -1).
/// </summary>
TEST_CASE("network: a critical hit on an empty critical space hits no item")
{
    ClientGame client;
    const auto mech = std::make_shared<FakeMover>();
    mech->Body.resize(1);
    mech->Body[0].CriticalSpaces.resize(2);
    mech->Body[0].CriticalSpaces[0].InventoryID = 0xff;
    mech->Body[0].CriticalSpaces[1].InventoryID = 3;
    const std::array<uint8_t, 4> chunks{0x00, 0x01, 0x05, 0x70};
    mech->AddCriticalHitChunks(1, chunks);
    CHECK_EQ(mech->NumCriticalHitChunks[1], 4);
    mech->UpdateCriticalHitChunks(1);
    CHECK_EQ(mech->NumCriticalHitChunks[1], 0);
    CHECK(mech->Inventory.empty());
    CHECK_EQ(mech->Body[0].DamageState, 0);
}

/// <summary>
/// A player checks in only for itself: a check-in naming a check-in id the sender doesn't have is dropped (issue #25:
/// the original wrote any id 0-5, or past the table, into the server's check-in list).
/// </summary>
TEST_CASE("network: a check-in for another player is dropped")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.IsServer = true;
    game.InMission = false;
    std::vector<uint8_t> checkIn = Message(MCMPMessageType::PlayerCheckIn, {0, 0, 0, 0, 0, 0, 1, 0});
    HandleAppPlayerCheckIn(5, checkIn);
    checkIn[8] = 0x7f;
    HandleAppPlayerCheckIn(5, checkIn);
    CHECK(std::ranges::all_of(game.PlayerCheckedIn, [](int32_t id) { return id == 0; }));
}

namespace
{
    /// <summary>A mover that keeps the orders it is given.</summary>
    class OrderedMover : public FakeMover
    {
    public:
        int32_t HandleTacticalOrder(MCTacticalOrder order, int32_t, int) override
        {
            Orders.push_back(order);
            return 0;
        }

        std::vector<MCTacticalOrder> Orders;
    };

    /// <summary>
    /// The last message's bytes where an order's message has its way point, off the map (50 km out each way) as a
    /// chat's letters can be.
    /// </summary>
    constexpr std::array<uint32_t, 2> Leftovers = {std::bit_cast<uint32_t>(50000.0f),
                                                   std::bit_cast<uint32_t>(50000.0f)};

    /// <summary>A player's order of <paramref name="code"/>, at its defaults.</summary>
    MCTacticalOrder PlayerOrder(MCTacticalOrderCode code)
    {
        MCTacticalOrder order;
        order.Reset(MCOrderOrigin::Player, code);
        return order;
    }
}

/// <summary>
/// A guest's order reaches its units whatever its message holds where a move or jump order has its way point: the
/// original's guest, and ours before the fix, left the last message's bytes there for any other order, and the host
/// dropped the attack or stop whose bytes (a chat's letters) put it off the map. A move still has to stay on the map.
/// </summary>
TEST_CASE("network: the host takes a guest's attack and stop orders whatever the last message left in them")
{
    constexpr uint32_t GuestId = 5;
    constexpr int32_t Guest = 1;
    constexpr int32_t MapTiles = 8;
    ClientGame host;
    host.Scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    host.Scope.Context().SetForces(std::make_unique<MCForces>(true));
    Forces().MakeCommanders(MaxLinkupPlayers);
    const MCTinyMap map(MapTiles);
    MCMultiPlayer& game = *host.Game;
    REQUIRE_EQ(game.Start(), 0);
    game.IsServer = true;
    const auto guest = std::make_shared<MCFidpPlayer>(GuestId, DPNAME{"GUEST", "GUEST"}, 0);
    guest->PlayerNumber = Guest;
    game.SessionManager->Players.push_back(guest);
    const auto target = std::make_shared<FakeMover>();
    const auto mover = std::make_shared<OrderedMover>();
    game.AddToMoverRoster(target);
    game.AddToMoverRoster(mover);
    game.AddToPlayerMoverRoster(Guest, mover);

    const auto send = [&](MCTacticalOrder order, const std::array<uint32_t, 2>& wayPoint)
    {
        order.SetGroupFlag(0, true);
        order.Pack();
        MCMPPlayerOrderMessage message{};
        message.Header = GuaranteedHeader(MCMPMessageType::PlayerOrder);
        message.CheckInId = Guest;
        message.OrderParam1 = wayPoint[0];
        message.OrderParam2 = wayPoint[1];
        message.PackedOrder = {order.Data[0], order.Data[1]};
        HandleAppPlayerOrder(GuestId, LinkupBytes(message));
    };

    MCTacticalOrder attack = PlayerOrder(MCTacticalOrderCode::AttackObject);
    attack.Target = target;
    send(attack, Leftovers);
    REQUIRE_EQ(mover->Orders.size(), size_t{1});
    CHECK(mover->Orders[0].Code == MCTacticalOrderCode::AttackObject);
    CHECK(LockObject(mover->Orders[0].Target) == target);

    send(PlayerOrder(MCTacticalOrderCode::Stop), Leftovers);
    REQUIRE_EQ(mover->Orders.size(), size_t{2});
    CHECK(mover->Orders[1].Code == MCTacticalOrderCode::Stop);

    // A guard order's point is the packed order's own.
    const MCVector3D post = map.CellCentre(4, 7);
    MCTacticalOrder guard = PlayerOrder(MCTacticalOrderCode::Guard);
    guard.SetWayPoint(0, post);
    send(guard, Leftovers);
    REQUIRE_EQ(mover->Orders.size(), size_t{3});
    CHECK(std::abs(mover->Orders[2].GetWayPoint(0).X - post.X) < MCTinyMap::MetersPerTile);
    CHECK(std::abs(mover->Orders[2].GetWayPoint(0).Y - post.Y) < MCTinyMap::MetersPerTile);

    // A move's is the message's, and off the map the move is dropped.
    MCTacticalOrder move = PlayerOrder(MCTacticalOrderCode::MoveToPoint);
    move.SetWayPoint(0, post);
    send(move, {std::bit_cast<uint32_t>(post.X), std::bit_cast<uint32_t>(post.Y)});
    REQUIRE_EQ(mover->Orders.size(), size_t{4});
    CHECK_EQ(mover->Orders[3].GetWayPoint(0).X, post.X);
    CHECK_EQ(mover->Orders[3].GetWayPoint(0).Y, post.Y);
    send(move, Leftovers);
    CHECK_EQ(mover->Orders.size(), size_t{4});
}

/// <summary>
/// A guest's order to no point says zeros for its way point, not the last message's bytes (a chat's letters): the hosts
/// of earlier releases check it for every order.
/// </summary>
TEST_CASE("network: a guest's attack and stop orders say no way point after a chat")
{
    ClientGame guest;
    guest.Scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    MCMultiPlayer& game = *guest.Game;
    REQUIRE_EQ(game.Start(), 0);
    const auto target = std::make_shared<FakeMover>();
    game.AddToMoverRoster(target);

    const auto sent = [&](MCTacticalOrder order)
    {
        game.SendChat(0, "hello there");
        game.SendPlayerOrder(order, false, {}, {}, false);
        return ReadLinkupMessage<MCMPPlayerOrderMessage>(game.Built(sizeof(MCMPPlayerOrderMessage)));
    };

    MCTacticalOrder attack = PlayerOrder(MCTacticalOrderCode::AttackObject);
    attack.Target = target;

    for (const MCTacticalOrder& order : {attack, PlayerOrder(MCTacticalOrderCode::Stop)})
    {
        const MCMPPlayerOrderMessage message = sent(order);
        CHECK_EQ(message.OrderParam1, 0u);
        CHECK_EQ(message.OrderParam2, 0u);
    }

    constexpr float X = 100.0f;
    constexpr float Y = -200.0f;
    MCTacticalOrder move = PlayerOrder(MCTacticalOrderCode::MoveToPoint);
    move.SetWayPoint(0, MCVector3D(X, Y, 0.0f));
    const MCMPPlayerOrderMessage message = sent(move);
    CHECK_EQ(std::bit_cast<float>(message.OrderParam1), X);
    CHECK_EQ(std::bit_cast<float>(message.OrderParam2), Y);
}

/// <summary>
/// The match plays by the server's rules beyond the original (MechBraking) that every player's build plays by: a
/// player's rules message is kept by its id; the match's is taken only from the server or host, keeping the rules this
/// build plays by, and a short one is dropped; in a match mechs brake by its rules alone, whatever the player's own
/// MechBraking. The rules agreed: those wanted that every player said it plays by, none with a player that said none
/// (a build without them).
/// </summary>
TEST_CASE("network: a match plays by the server's rules that every player's build plays by")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.ServerID = 7;
    game.HostID = 8;
    GMechBraking = 1;
    const auto rulesMessage = [](MCMPMessageType type, uint32_t rules)
    {
        std::vector<uint8_t> message = Message(type, {0, 0, 0, 0, 0, 0});
        PutWord(message, rules);
        return message;
    };

    Deliver(9, rulesMessage(MCMPMessageType::PlayerRules, MCMatchRule::MechBraking));
    CHECK_EQ(game.PlayerRules.at(9), MCMatchRule::MechBraking);
    CHECK(!MCMechBrakingInForce());

    const std::vector<uint8_t> every = rulesMessage(MCMPMessageType::MatchRules, 0xffffffff);
    Deliver(9, every);
    CHECK_EQ(game.MatchRules, 0u);
    Deliver(7, every);
    CHECK_EQ(game.MatchRules, MCMatchRule::Supported);
    CHECK(MCMechBrakingInForce());
    CHECK_EQ(MCMechBrakingVersion(), BrakingVersion2);
    GMechBraking = 0;
    CHECK(MCMechBrakingInForce());

    // Braking at version 1 with a build without version 2 in the match; version 2's rule alone is no braking.
    Deliver(7, rulesMessage(MCMPMessageType::MatchRules, MCMatchRule::MechBraking));
    CHECK(MCMechBrakingInForce());
    CHECK_EQ(MCMechBrakingVersion(), 1);
    Deliver(7, rulesMessage(MCMPMessageType::MatchRules, MCMatchRule::BrakingV2));
    CHECK(!MCMechBrakingInForce());
    CHECK_EQ(MCMechBrakingVersion(), 0);
    Deliver(7, every);

    std::vector<uint8_t> none = rulesMessage(MCMPMessageType::MatchRules, 0);
    none.pop_back();
    Deliver(8, none);
    CHECK_EQ(game.MatchRules, MCMatchRule::Supported);
    Deliver(8, rulesMessage(MCMPMessageType::MatchRules, 0));
    CHECK(!MCMechBrakingInForce());

    const std::map<uint32_t, uint32_t> said = {{1, MCMatchRule::MechBraking}, {2, MCMatchRule::MechBraking}};
    const std::array<uint32_t, 2> both = {1, 2};
    const std::array<uint32_t, 3> withOld = {1, 2, 3};
    CHECK_EQ(MCAgreedRules(MCMatchRule::MechBraking, both, said), MCMatchRule::MechBraking);
    CHECK_EQ(MCAgreedRules(0, both, said), 0u);
    CHECK_EQ(MCAgreedRules(MCMatchRule::MechBraking, withOld, said), 0u);
}

/// <summary>
/// Port: the log names a player's rules as MCMatchRule does, a whole group by its name and a group in part by its bits,
/// with what no name covers in hex.
/// </summary>
TEST_CASE("network: the log names a player's rules, a whole group by its name")
{
    CHECK_EQ(MCRulesText(0), std::string("none"));
    CHECK_EQ(MCRulesText(MCMatchRule::MechBraking | MCMatchRule::DataHash), std::string("MechBraking DataHash"));
    CHECK_EQ(MCRulesText(MCMatchRule::WeaponBans), std::string("WeaponBans"));
    CHECK_EQ(MCRulesText(MCMatchRule::NoLrms | MCMatchRule::NoPpcs), std::string("NoLrms NoPpcs"));
    CHECK_EQ(MCRulesText(MCMatchRule::MatchWeather | (1u << 30)), std::string("MatchWeather 0x40000000"));
    CHECK_EQ(MCRulesText(MCMatchRule::Supported),
             std::string("MechBraking WeatherRules TimeOfDayRules NoArtillery NoSensors NoMines NoProbes PilotRanks "
                         "WeaponBans DataHashV2 RejoinsHost NightLights MechHandover Rematch BrakingV2"));
}

/// <summary>
/// Port: what a match plays of its host's match options (the session screen's MATCH OPTIONS) is taken only from the
/// host or the server, kept as far as this build knows it (a weather or time of day it doesn't is the mission's own;
/// rules it doesn't play by are left out), and a short message is dropped. The rules the server wants are the host's,
/// else its own PREFS.
/// </summary>
TEST_CASE("network: a guest keeps what the match plays of the host's options as far as its build knows them")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.ServerID = 7;
    game.HostID = 8;
    const auto optionsMessage = [](int8_t weather, int8_t time, uint32_t rules)
    {
        std::vector<uint8_t> message = Message(MCMPMessageType::MatchOptions, {0, 0, 0, 0, 0, 0});
        message.push_back(static_cast<uint8_t>(weather));
        message.push_back(static_cast<uint8_t>(time));
        PutWord(message, rules);
        return message;
    };

    const std::vector<uint8_t> snowyNight = optionsMessage(
        static_cast<int8_t>(MCWeatherKind::Snow), static_cast<int8_t>(MCTimeOfDay::Night), MCMatchRule::MechBraking);
    Deliver(9, snowyNight);
    CHECK(game.Played == MCMatchOptions{});

    Deliver(8, snowyNight);
    CHECK(game.Played.Weather == MCWeatherKind::Snow);
    CHECK(game.Played.TimeOfDay == MCTimeOfDay::Night);
    CHECK(game.Played.Rules == MCMatchRule::MechBraking);
    CHECK(game.MatchOptions == MCMatchOptions{});

    std::vector<uint8_t> shortMessage = optionsMessage(static_cast<int8_t>(MCWeatherKind::Rain), 0, 0);
    shortMessage.pop_back();
    Deliver(7, shortMessage);
    CHECK(game.Played.Weather == MCWeatherKind::Snow);

    // A later build's weather and time of day, and every rule.
    constexpr int8_t Unknown = 99;
    Deliver(7, optionsMessage(Unknown, Unknown, 0xffffffff));
    CHECK(!game.Played.Weather.has_value());
    CHECK(!game.Played.TimeOfDay.has_value());
    CHECK(game.Played.Rules == MCMatchRule::Supported);

    Deliver(8, optionsMessage(MCMPMatchOptionsMessage::MissionOwn, MCMPMatchOptionsMessage::MissionOwn, 0));
    CHECK(!game.Played.Weather.has_value());
    CHECK(!game.Played.TimeOfDay.has_value());
    CHECK(game.Played.Rules == 0u);

    // The host's choice, else the server's own PREFS.
    constexpr uint32_t braking = MCMatchRule::MechBraking | MCMatchRule::BrakingV2;
    game.MatchOptions.Rules = MCMatchRule::MechBraking;
    CHECK_EQ(game.WantedRules(), braking);
    game.MatchOptions.Rules.reset();
    GMechBraking = 1;
    CHECK_EQ(game.WantedRules(), braking);
    GMechBraking = 0;
    CHECK_EQ(game.WantedRules(), 0u);
}

/// <summary>
/// Port: a match plays its host's weather, time of day and rules only as far as every player's build plays them, as its
/// rules message said: the host's time of day brings its version's rules with it (its sight's, and at night the lights'
/// where every build has them), and needs its sight from every build; the weather's play comes with every build
/// playing it (for the mission's own weather too), and the host's weather needs its look and its play from every
/// build. A build of the time of day's sight (3 Nov) keeps the mission's own weather,
/// one of the first match options (the looks alone) the mission's own time of day too, one of the braking's round
/// (braking alone) both, one that said none (the original's) every option. The players without a rule are those whose
/// message left it out or who sent none.
/// </summary>
TEST_CASE("network: a match plays the host's options as far as every player's build plays them")
{
    constexpr uint32_t braking = MCMatchRule::MechBraking;
    constexpr uint32_t timeRules = MCMatchRule::TimeOfDayRules;
    constexpr uint32_t weatherPlay = MCMatchRule::WeatherPlay;
    constexpr uint32_t nightLights = MCMatchRule::NightLights;
    constexpr uint32_t firstOptions = braking | MCMatchRule::MatchWeather | MCMatchRule::MatchTimeOfDay;
    constexpr uint32_t sightOptions = braking | MCMatchRule::MatchWeather | timeRules;
    const MCMatchOptions chosen{.Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Night, .Rules = braking};
    CHECK((MCPlayedOptions(chosen, braking, MCMatchRule::Supported) ==
           MCMatchOptions{.Weather = MCWeatherKind::Snow,
                          .TimeOfDay = MCTimeOfDay::Night,
                          .Rules = braking | timeRules | weatherPlay | nightLights}));
    CHECK((MCPlayedOptions(chosen, 0, MCMatchRule::Supported) ==
           MCMatchOptions{.Weather = MCWeatherKind::Snow,
                          .TimeOfDay = MCTimeOfDay::Night,
                          .Rules = timeRules | weatherPlay | nightLights}));
    CHECK((MCPlayedOptions(MCMatchOptions{}, braking | timeRules, MCMatchRule::Supported) ==
           MCMatchOptions{.Rules = braking | weatherPlay | nightLights}));
    // The host's night plays at the latest version every player's build plays: 2 (the night's lights with it) with
    // every build at it, 1 (the look and the sight, release 1's) with one that isn't.
    CHECK((MCPlayedOptions(chosen, braking, sightOptions | nightLights) ==
           MCMatchOptions{.TimeOfDay = MCTimeOfDay::Night, .Rules = braking | timeRules | nightLights}));
    CHECK((MCPlayedOptions(chosen, braking, sightOptions) ==
           MCMatchOptions{.TimeOfDay = MCTimeOfDay::Night, .Rules = braking | timeRules}));
    CHECK(MCPlayedOptions(chosen, braking, firstOptions) == MCMatchOptions{.Rules = braking});
    CHECK(MCPlayedOptions(chosen, braking, braking) == MCMatchOptions{.Rules = braking});
    CHECK(MCPlayedOptions(chosen, braking, MCMatchRule::MatchWeather) == MCMatchOptions{.Rules = 0u});
    constexpr uint32_t bans =
        MCMatchRule::NoArtillery | MCMatchRule::NoProbes | MCMatchRule::NoSensors | MCMatchRule::NoMines;
    CHECK(MCPlayedOptions(MCMatchOptions{}, bans, MCMatchRule::Supported) ==
          MCMatchOptions{.Rules = bans | weatherPlay | nightLights});
    CHECK(MCPlayedOptions(MCMatchOptions{}, bans, sightOptions | weatherPlay | MCMatchRule::NoMines) ==
          MCMatchOptions{.Rules = MCMatchRule::NoMines | weatherPlay});
    // A build of the match's first rules (3 Nov, build 524) plays neither MOST SKILLED PILOT nor the weapon bans.
    constexpr uint32_t pilotsAndWeapons = MCMatchRule::NoElitePilots | MCMatchRule::NoLrms | MCMatchRule::NoLongToms;
    constexpr uint32_t firstRules = MCMatchRule::Supported & ~(MCMatchRule::PilotRanks | MCMatchRule::WeaponBans);
    CHECK(MCPlayedOptions(MCMatchOptions{}, bans | pilotsAndWeapons, MCMatchRule::Supported) ==
          MCMatchOptions{.Rules = bans | pilotsAndWeapons | weatherPlay | nightLights});
    CHECK(MCPlayedOptions(MCMatchOptions{}, bans | pilotsAndWeapons, firstRules) ==
          MCMatchOptions{.Rules = bans | weatherPlay | nightLights});
    CHECK(MCPlayedOptions(chosen, braking, 0) == MCMatchOptions{.Rules = 0u});

    const std::map<uint32_t, uint32_t> said = {
        {1, MCMatchRule::Supported}, {2, braking}, {4, firstOptions}, {5, sightOptions}};
    const std::array<uint32_t, 5> players = {1, 2, 3, 4, 5};
    CHECK((MCPlayersWithout(MCMatchRule::MatchWeather, players, said) == std::vector<uint32_t>{2, 3}));
    CHECK((MCPlayersWithout(MCMatchRule::WeatherRules, players, said) == std::vector<uint32_t>{2, 3, 4, 5}));
    CHECK((MCPlayersWithout(timeRules, players, said) == std::vector<uint32_t>{2, 3, 4}));
    CHECK(MCPlayersWithout(braking, players, said) == std::vector<uint32_t>{3});
    CHECK(MCPlayersWithout(braking, std::span(players).first(2), said).empty());
}

/// <summary>
/// Port: the door's check (the personal build). A joiner is refused only for a value the host chose (a weather, a time
/// of day, a rule turned on that a room without choices plays without) that every game in the room plays at some
/// version, when the joiner's game can't play it at the latest of those (the room's): never over a held option, a rule
/// turned back off or braking the host's PREFS give anyway. A game that keeps an earlier version's play joins a room at
/// that version. An older build's join says nothing, so it counts as having no options: release 1's and upstream's
/// are refused for whatever the host chose. The join card carries a build's rules (a later card may say more after
/// them).
/// </summary>
TEST_CASE("network: a joiner is refused at the door only for a value the host chose that the room plays")
{
    using enum MCMatchOption;
    using Refusing = std::vector<MCMatchOption>;
    constexpr uint32_t supported = MCMatchRule::Supported;
    const uint32_t older = MCJoinCardRules({}).value_or(0);
    constexpr uint32_t timeBehind = supported & ~MCMatchRule::NightLights;
    constexpr uint32_t noArtillery = supported & ~MCMatchRule::NoArtillery;
    constexpr uint32_t releaseOne = 0x18001ffu;
    constexpr uint32_t bans =
        MCMatchRule::NoArtillery | MCMatchRule::NoProbes | MCMatchRule::NoSensors | MCMatchRule::NoMines;
    const MCMatchOptions none{};
    const MCMatchOptions snow{.Weather = MCWeatherKind::Snow};
    const MCMatchOptions night{.TimeOfDay = MCTimeOfDay::Night};
    const MCMatchOptions dusk{.TimeOfDay = MCTimeOfDay::Dusk};
    const MCMatchOptions snowNight{.Weather = MCWeatherKind::Snow, .TimeOfDay = MCTimeOfDay::Night};
    const MCMatchOptions artilleryOff{.Rules = MCMatchRule::NoArtillery};
    const MCMatchOptions everyBan{.Rules = bans};
    const MCMatchOptions brakingOn{.Rules = MCMatchRule::MechBraking};
    const MCMatchOptions brakingOff{.Rules = 0u};
    const auto refusing = [](const MCMatchOptions& chosen, uint32_t room, uint32_t joiner, bool prefsBraking = false)
    { return MCOptionsRefusing(chosen, prefsBraking, room, joiner); };

    // The host has chosen nothing: everyone joins.
    for (const uint32_t joiner : {older, releaseOne, timeBehind, noArtillery, supported})
    {
        CHECK(refusing(none, supported, joiner).empty());
        CHECK(refusing(none, supported, joiner, true).empty());
    }

    // A room of this build's games plays every choice at its latest version: night at 2, which release 1's game can't
    // play; dusk is the same at every version.
    CHECK((refusing(snow, supported, older) == Refusing{Weather}));
    CHECK(refusing(snow, supported, releaseOne).empty());
    CHECK(refusing(snow, supported, timeBehind).empty());
    CHECK((refusing(night, supported, older) == Refusing{TimeOfDay}));
    CHECK((refusing(night, supported, releaseOne) == Refusing{TimeOfDay}));
    CHECK((refusing(night, supported, timeBehind) == Refusing{TimeOfDay}));
    CHECK(refusing(night, supported, noArtillery).empty());
    CHECK(refusing(dusk, supported, releaseOne).empty());
    CHECK(refusing(dusk, supported, timeBehind).empty());
    CHECK((refusing(dusk, supported, older) == Refusing{TimeOfDay}));
    CHECK((refusing(snowNight, supported, older) == Refusing{Weather, TimeOfDay}));
    CHECK((refusing(artilleryOff, supported, noArtillery) == Refusing{Artillery}));
    CHECK(refusing(artilleryOff, supported, timeBehind).empty());
    CHECK((refusing(everyBan, supported, older) == Refusing{Artillery, Probes, Sensors, Mines}));
    CHECK(refusing(snowNight, supported, supported).empty());
    CHECK(refusing(everyBan, supported, supported).empty());

    // Braking: the host's ON when its PREFS have it off; never its OFF (the original's), nor its ON when its PREFS
    // give braking anyway (a room without choices plays it as far as every game does).
    CHECK((refusing(brakingOn, supported, older) == Refusing{Braking}));
    CHECK(refusing(brakingOn, supported, older, true).empty());
    CHECK(refusing(brakingOff, supported, older, true).empty());
    CHECK(refusing(brakingOff, supported, older).empty());

    // Braking's version 2 (MCMatchRule::BrakingV2), which release 8's games lack: a room of this build's games plays the
    // host's ON at it, refusing theirs; with one of their games in the room it plays at version 1, and theirs and this
    // build's join.
    constexpr uint32_t brakingBehind = supported & ~MCMatchRule::BrakingV2;
    CHECK((refusing(brakingOn, supported, brakingBehind) == Refusing{Braking}));
    CHECK(refusing(brakingOn, supported, brakingBehind, true).empty());
    CHECK(refusing(brakingOn, brakingBehind, brakingBehind).empty());
    CHECK(refusing(brakingOn, brakingBehind, supported).empty());
    const MCOptionCapability& braking = MCCapabilityOf(Braking);
    CHECK(MCRoomVersion(braking, 1, supported)->Version == 2);
    CHECK(MCRoomVersion(braking, 1, brakingBehind)->Version == 1);
    CHECK(!MCRoomVersion(braking, 1, older).has_value());

    // MOST SKILLED PILOT and the weapon bans, which releases 1 and 2 lack: a pilot cap or a banned family keeps their
    // games out; a room holding one of their games doesn't play either, so refuses no one for them.
    const MCMatchOptions veteran{.Rules = MCPilotRankRules(MCPilotRank::Veteran)};
    const MCMatchOptions noLrms{.Rules = MCMatchRule::NoLrms};
    CHECK((refusing(veteran, supported, releaseOne) == Refusing{MostSkilledPilot}));
    CHECK((refusing(noLrms, supported, releaseOne) == Refusing{Weapons}));
    CHECK(refusing(veteran, supported, supported).empty());
    CHECK(refusing(noLrms, supported, supported).empty());
    CHECK(refusing(veteran, releaseOne, supported).empty());
    CHECK(refusing(noLrms, releaseOne, releaseOne).empty());

    // With release 1's game in the room, the host's night plays at version 1: this build's game, which keeps version
    // 1's play, joins; a game that has no time of day doesn't. A choice the room doesn't play (held for a game in it:
    // an older build's, that has none) refuses no one.
    CHECK(refusing(night, releaseOne, supported).empty());
    CHECK(refusing(night, releaseOne, timeBehind).empty());
    CHECK((refusing(night, releaseOne, older) == Refusing{TimeOfDay}));
    CHECK(refusing(snowNight, older, supported).empty());
    CHECK(refusing(snowNight, older, older).empty());
    CHECK(refusing(artilleryOff, noArtillery, older).empty());
    const MCOptionCapability& time = MCCapabilityOf(TimeOfDay);
    const int32_t nightValue = static_cast<int32_t>(MCTimeOfDay::Night);
    CHECK(MCRoomVersion(time, nightValue, supported)->Version == 2);
    CHECK(MCRoomVersion(time, nightValue, releaseOne)->Version == 1);
    CHECK(!MCRoomVersion(time, nightValue, MCMatchRule::MechBraking).has_value());
    CHECK(MCRoomVersion(time, static_cast<int32_t>(MCTimeOfDay::Dusk), supported)->Version == 1);

    // A later build's map: night at version 3 (a bit of its own), its build keeping version 2's play (saying its rules
    // too) or not. With version 2's games in the room, a kept version 2 plays: a version 3 joiner that keeps it joins,
    // one that doesn't is refused; a dropped one leaves the room no night (the host's click skips NIGHT, while DAY and
    // DUSK play), so no one is refused for it. A room of version 3's games plays night at 3, refusing version 2's.
    constexpr uint32_t nightThree = 1u << 30;
    static_assert((nightThree & (MCMatchRule::Supported | MCMatchRule::BrakingFromPrefs)) == 0,
                  "Version 3's bit is no rule this build has");
    constexpr uint32_t keepsTwo = supported | nightThree;
    constexpr uint32_t dropsTwo = (supported & ~MCMatchRule::NightLights) | nightThree;
    constexpr std::array keptNight = {MCOptionVersions::Night[0], MCOptionVersions::Night[1],
                                      MCValueVersion{.Version = 3, .Rules = MCMatchRule::TimeOfDayRules | nightThree}};
    constexpr std::array droppedNight = {
        MCValueVersion{.Version = 3, .Rules = MCMatchRule::TimeOfDayRules | nightThree}};

    for (const std::span<const MCValueVersion> versions :
         {std::span<const MCValueVersion>(keptNight), std::span<const MCValueVersion>(droppedNight)})
    {
        const std::array changed = {MCValueVersions{.Value = nightValue, .Versions = versions}};
        std::array map = MCOptionCapabilities;
        map[static_cast<size_t>(TimeOfDay)].Changed = changed;
        const MCOptionCapability& laterTime = map[static_cast<size_t>(TimeOfDay)];
        const bool kept = versions.size() > 1;
        CHECK(MCOptionsRefusing(night, false, supported, keepsTwo, map).empty());
        CHECK(MCOptionsRefusing(night, false, supported, dropsTwo, map).empty() == !kept);
        CHECK((MCOptionsRefusing(night, false, keepsTwo, supported, map) == Refusing{TimeOfDay}));
        CHECK(MCRoomVersion(laterTime, nightValue, keepsTwo)->Version == 3);
        CHECK(MCRoomVersion(laterTime, nightValue, dropsTwo)->Version == 3);
        CHECK(MCRoomVersion(laterTime, nightValue, supported).has_value() == kept);
        CHECK(MCRoomVersion(laterTime, static_cast<int32_t>(MCTimeOfDay::Dusk), supported).has_value());
    }

    // The game's own map: a version 3 game that keeps version 2 joins a room of this build's; one that doesn't, not.
    CHECK(refusing(night, supported, keepsTwo).empty());
    CHECK((refusing(night, supported, dropsTwo) == Refusing{TimeOfDay}));

    // The card: its rules read back; anything else (none, too short, another tag) says nothing; a later card's added
    // bytes are left alone.
    CHECK(MCJoinCardRules(MCJoinCard(supported)) == std::optional(supported));
    CHECK(MCJoinCardRules(MCJoinCard(0)) == std::optional(0u));
    std::vector<uint8_t> longer = MCJoinCard(timeBehind);
    longer.insert(longer.end(), {1, 2, 3, 4});
    CHECK(MCJoinCardRules(longer) == std::optional(timeBehind));
    const std::vector<uint8_t> card = MCJoinCard(supported);
    // Too short for its rules (an older build's card is the tag and the rules alone: it reads them, and no player it
    // was).
    constexpr size_t OlderCard = 2 * sizeof(uint32_t);
    CHECK(!MCJoinCardRules(std::span(card).first(OlderCard - 1)).has_value());
    CHECK(MCJoinCardRules(std::span(card).first(OlderCard)) == std::optional(supported));
    CHECK(!MCJoinCardWas(std::span(card).first(OlderCard)).has_value());
    std::vector<uint8_t> otherTag = card;
    otherTag[0] ^= 1;
    CHECK(!MCJoinCardRules(otherTag).has_value());

    // The refused game's words: the host's, upper-cased, to the font's letters and no longer than the dialog holds.
    CHECK_EQ(MCRefusedText("time of day"),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S TIME OF DAY. UPDATE YOUR GAME TO JOIN."));
    CHECK_EQ(MCRefusedText(""), std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S OPTIONS. UPDATE YOUR GAME TO JOIN."));
    CHECK_EQ(MCRefusedText("MI\nNES\x01"),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S MINES. UPDATE YOUR GAME TO JOIN."));
    CHECK(MCRefusedText(std::string(1000, 'W')).size() < 200);
    const std::array<std::string, 3> names = {"WEATHER", "TIME OF DAY", "MINES"};
    CHECK_EQ(MCNamesJoined(names), std::string("WEATHER, TIME OF DAY AND MINES"));
    CHECK_EQ(MCNamesJoined(std::span(names).first(2)), std::string("WEATHER AND TIME OF DAY"));
}

/// <summary>
/// Port: at a match's time of day units see as far as in a mission the editor set then (each level's sight cut to the
/// same share, rounded the same, the same least), from the game system's table, which is the editor's by day; only when
/// the match plays its sight's rule (every player's game has it): else, or with the mission's own time of day, the
/// mission's own table.
/// </summary>
TEST_CASE("network: a match's time of day sets how far units see when every player's game plays it")
{
    std::array<int32_t, VisualRangeTableSize> day{};

    for (int32_t level = 0; level < VisualRangeTableSize; level++)
    {
        day[static_cast<size_t>(level)] = MissionVisualRange(level, MissionTimeOfDay::Day);
    }

    // The retail game system's, where there is a game.
    if (MCTestGame::Available())
    {
        MCTestGame::OpenFastFiles();
        MCFitIniFile gameSystem;
        REQUIRE_EQ(gameSystem.Open(GamePath(MissionPath, "gamesys", ".fit")), 0);
        REQUIRE_EQ(gameSystem.SeekBlock("General"), 0);
        std::array<int32_t, VisualRangeTableSize> retail{};
        REQUIRE(gameSystem.ReadArray<int32_t>("VisualRangeTable", retail).has_value());
        CHECK(retail == day);
    }

    CHECK(MCSightAt(day, MCTimeOfDay::Day) == day);
    const std::array<int32_t, VisualRangeTableSize> dusk = MCSightAt(day, MCTimeOfDay::Dusk);
    const std::array<int32_t, VisualRangeTableSize> night = MCSightAt(day, MCTimeOfDay::Night);

    for (int32_t level = 0; level < VisualRangeTableSize; level++)
    {
        const auto at = static_cast<size_t>(level);
        CHECK_EQ(dusk[at], MissionVisualRange(level, MissionTimeOfDay::Dusk));
        CHECK_EQ(night[at], MissionVisualRange(level, MissionTimeOfDay::Night));
    }

    const MCMatchOptions atNight =
        MCPlayedOptions(MCMatchOptions{.TimeOfDay = MCTimeOfDay::Night}, 0, MCMatchRule::Supported);
    CHECK(MCMatchSight(atNight, day) == night);
    CHECK(!MCMatchSight(MCMatchOptions{.TimeOfDay = MCTimeOfDay::Night, .Rules = MCMatchRule::MatchTimeOfDay}, day));
    CHECK(!MCMatchSight(MCMatchOptions{.Rules = MCMatchRule::TimeOfDayRules}, day));
    CHECK(!MCMatchSight(MCMatchOptions{}, day));
}

/// <summary>
/// Port: a match's weather changes play (MCWeatherPlay) only when the match plays the weather's play (every player's
/// game has it), the host's weather else the mission's own; clear weather changes nothing. Every weather damps fires
/// and makes a fall likelier, none speeds a vehicle or lengthens sight; a downpour and a blizzard cost long-range aim
/// and sight. Sight is cut as the time of day cuts it.
/// </summary>
TEST_CASE("network: a match's weather changes play when every player's game plays it, clear weather nothing")
{
    CHECK(MCWeatherPlayOf(MCWeatherKind::Clear) == MCWeatherPlay{});

    for (const MCWeatherKind kind : {MCWeatherKind::Rain, MCWeatherKind::Downpour, MCWeatherKind::LightSnow,
                                     MCWeatherKind::Snow, MCWeatherKind::Blizzard})
    {
        const MCWeatherPlay play = MCWeatherPlayOf(kind);
        CHECK(play.Burn > 0.0f);
        CHECK(play.Burn < 1.0f);
        CHECK(play.Spread >= 0);
        CHECK(play.Spread < MCWeatherPlay{}.Spread);
        CHECK(play.Footing > 0.0);
        CHECK(play.LongAim <= 0.0f);
        CHECK(play.Sight > 0.0);
        CHECK(play.Sight <= 1.0);
        CHECK(play.VehicleSpeed > 0.0f);
        CHECK(play.VehicleSpeed <= 1.0f);
    }

    for (const MCWeatherKind kind : {MCWeatherKind::Downpour, MCWeatherKind::Blizzard})
    {
        CHECK(MCWeatherPlayOf(kind).LongAim < 0.0f);
        CHECK(MCWeatherPlayOf(kind).Sight < 1.0);
    }

    constexpr uint32_t weatherPlay = MCMatchRule::WeatherPlay;
    const MCWeatherPlay blizzard = MCWeatherPlayOf(MCWeatherKind::Blizzard);
    CHECK(MCMatchWeatherPlay(MCMatchOptions{.Weather = MCWeatherKind::Blizzard}, MCWeatherKind::Rain) ==
          MCWeatherPlay{});
    CHECK(MCMatchWeatherPlay(MCMatchOptions{.Weather = MCWeatherKind::Blizzard, .Rules = weatherPlay},
                             MCWeatherKind::Rain) == blizzard);
    CHECK(MCMatchWeatherPlay(MCMatchOptions{.Rules = weatherPlay}, MCWeatherKind::Rain) ==
          MCWeatherPlayOf(MCWeatherKind::Rain));
    CHECK(MCMatchWeatherPlay(MCMatchOptions{.Rules = weatherPlay}, MCWeatherKind::Clear) == MCWeatherPlay{});
    CHECK(MCMatchWeatherPlay(MCMatchOptions{}, MCWeatherKind::Snow) == MCWeatherPlay{});

    std::array<int32_t, VisualRangeTableSize> table{};
    table.fill(10);
    table[0] = 5;
    table[1] = 1;
    const std::array<int32_t, VisualRangeTableSize> cut = MCSightCut(table, 0.7);
    CHECK_EQ(cut[0], 4);
    CHECK_EQ(cut[1], LeastSight);
    CHECK_EQ(cut[2], 7);
    CHECK(MCSightCut(table, 1.0) == table);
    CHECK(MCSightAt(table, MCTimeOfDay::Night) == MCSightCut(table, NightSight));
}

/// <summary>
/// Port: a match without artillery gives commanders no artillery strikes, one without probes no sensor probes or
/// camera drones (whatever the mission or its script gives; one without sensors still does), and one without mines
/// clears the map's (each side's laid and gone-off mines, and what each knows of them), the tiles' other bits kept;
/// outside such a match, as given.
/// </summary>
TEST_CASE("network: a match without artillery, probes or mines gives none, and clears the map's mines")
{
    MCTestContextScope scope;
    MCCommander commander(0);
    const auto give = [&commander]
    {
        commander.SetNumSmallStrikes(3);
        commander.SetNumLargeStrikes(2);
        commander.SetNumSensorStrikes(4);
        commander.SetNumCameraDrones(1);
        return std::array{commander.NumSmallStrikes, commander.NumLargeStrikes, commander.NumSensorStrikes,
                          commander.NumCameraDrones};
    };

    CHECK((give() == std::array{3, 2, 4, 1}));
    MCSetMatchRulesInForce(MCMatchRule::NoArtillery);
    CHECK(MCMatchPlays(MCMatchRule::NoArtillery));
    CHECK(!MCMatchPlays(MCMatchRule::NoArtillery | MCMatchRule::NoProbes));
    CHECK((give() == std::array{0, 0, 4, 1}));
    MCSetMatchRulesInForce(MCMatchRule::NoProbes);
    CHECK((give() == std::array{3, 2, 0, 0}));
    MCSetMatchRulesInForce(MCMatchRule::NoSensors);
    CHECK((give() == std::array{3, 2, 4, 1}));
    MCSetMatchRulesInForce(0);
    CHECK((give() == std::array{3, 2, 4, 1}));

    MCScenarioMap map(2, 1);
    map.TileAt(0, 0).Overlay = 0xffffffffu;
    map.TileAt(0, 1).Overlay = 0x00000801u;
    map.ClearMines();
    CHECK_EQ(map.TileAt(0, 0).Overlay, 0xe1ff87ffu);
    CHECK_EQ(map.TileAt(0, 1).Overlay, 0x00000001u);
}

/// <summary>
/// Port: the host's word for every player's rules (MCMPPlayersRulesMessage) is a guest's, for its MATCH OPTIONS: taken
/// only from the server or host, the bits this build doesn't play left out, a short one dropped.
/// </summary>
TEST_CASE("network: a guest keeps the host's word for every player's rules")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.ServerID = 7;
    game.HostID = 7;
    game.PlayerRules = {{9, MCMatchRule::Supported}};
    const auto playersMessage = [](std::initializer_list<std::pair<uint32_t, uint32_t>> players)
    {
        std::vector<uint8_t> message =
            Message(MCMPMessageType::PlayersRules, {0, 0, 0, 0, 0, 0, static_cast<uint8_t>(players.size())});

        for (const auto& [id, rules] : players)
        {
            PutWord(message, id);
            PutWord(message, rules);
        }

        message.resize(sizeof(MCMPPlayersRulesMessage), 0);
        return message;
    };

    const std::vector<uint8_t> heard = playersMessage({{7, 0xffffffff}, {8, MCMatchRule::MechBraking}});
    Deliver(8, heard);
    CHECK((game.PlayerRules == std::map<uint32_t, uint32_t>{{9, MCMatchRule::Supported}}));
    Deliver(7, heard);
    CHECK(
        (game.PlayerRules == std::map<uint32_t, uint32_t>{{7, MCMatchRule::Supported}, {8, MCMatchRule::MechBraking}}));

    std::vector<uint8_t> shortMessage = playersMessage({});
    shortMessage.pop_back();
    Deliver(7, shortMessage);
    CHECK_EQ(game.PlayerRules.size(), 2u);
    Deliver(7, playersMessage({}));
    CHECK(game.PlayerRules.empty());
}

/// <summary>
/// Port-only (Redux HD): what a map needs of every game in its room (its room packet's Needs: words between blanks or
/// commas, case aside; a later build's words this build can't play), and how the games say the features they have:
/// after the rules, in the join card's fourth word (an earlier build reads the card's first two or three words as
/// before, and its card says no feature), the rules message's second word (an earlier build's, the first word alone,
/// says none), and the host's word for every player and for the match after the 1998 layouts, which earlier builds read
/// as far as they go. A short players' message is still dropped.
/// </summary>
TEST_CASE("network: a map's needs and each game's features ride after the rules, which older builds read as before")
{
    constexpr uint32_t both = MCMatchFeature::ManyTurrets | MCMatchFeature::RogueTurrets;
    const MCMatchNeeds needs = MCMatchNeedsOf(" manyturrets,RogueTurrets\tTimeTravel TimeTravel,");
    CHECK_EQ(needs.Features, both);
    CHECK(needs.Unknown == std::vector<std::string>{"TimeTravel"});
    CHECK(!needs.Playable());
    CHECK(MCMatchNeedsOf("") == MCMatchNeeds{});
    CHECK(MCMatchNeedsOf(" , ").Playable());
    CHECK_EQ(MCMatchNeedsOf("ManyTurrets").Features, MCMatchFeature::ManyTurrets);
    CHECK_EQ(MCMatchNeedsOf("ManyUnits moreunits").Features, MCMatchFeature::ManyUnits | MCMatchFeature::MoreUnits);
    // A map of more than 64 units says UNITS, as one of more than 24 does.
    CHECK_EQ(MCFeaturesShown(MCMatchFeature::ManyUnits | MCMatchFeature::MoreUnits), std::string("UNITS"));
    // Both look the same to a player: named once. Turrets and units are a row each, each a plural a line names.
    CHECK_EQ(MCFeaturesShown(both), std::string("TURRETS"));
    CHECK_EQ(MCFeaturesShown(0), std::string());
    CHECK((MCFeatureRows(both | MCMatchFeature::Renegades) == std::vector<std::string>{"TURRETS", "UNITS"}));
    CHECK_EQ(MCFeaturesShown(both | MCMatchFeature::Renegades), std::string("TURRETS AND UNITS"));
    CHECK(MCIsFeatureRow("UNITS"));
    CHECK(!MCIsFeatureRow("SENSORS"));
    static_assert((MCMatchFeature::Supported & both) == both);

    // The join card: this build's says its rules, the player it was and its features. An earlier build reads its first
    // two words (release 1 to 0.5's card), or three (since): the same rules and player; an earlier build's card says
    // no feature. The card fits the player data a joiner may send.
    const std::vector<uint8_t> card = MCOwnJoinCard(7);
    constexpr size_t Word = sizeof(uint32_t);
    CHECK_EQ(card.size(), 4 * Word);
    CHECK(card.size() <= 0x40);
    CHECK(MCJoinCardRules(card) == std::optional(MCMatchRule::Supported));
    CHECK(MCJoinCardWas(card) == std::optional(7u));
    CHECK_EQ(MCJoinCardFeatures(card), MCMatchFeature::Supported);
    CHECK(MCJoinCardRules(std::span(card).first(2 * Word)) == std::optional(MCMatchRule::Supported));
    CHECK(MCJoinCardWas(std::span(card).first(3 * Word)) == std::optional(7u));
    CHECK_EQ(MCJoinCardFeatures(std::span(card).first(3 * Word)), 0u);
    CHECK_EQ(MCJoinCardFeatures({}), 0u);
    const std::vector<uint8_t> earlier = MCJoinCard(MCMatchRule::Supported, 7);
    CHECK(std::ranges::equal(std::span(card).first(3 * Word), std::span(earlier).first(3 * Word)));
    std::vector<uint8_t> otherTag = card;
    otherTag[0] ^= 1;
    CHECK_EQ(MCJoinCardFeatures(otherTag), 0u);

    // The rules message: an earlier build's (the rules alone) says no feature; this build's says its features.
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.ServerID = 7;
    game.HostID = 7;
    std::vector<uint8_t> rules = Message(MCMPMessageType::PlayerRules, {0, 0, 0, 0, 0, 0});
    PutWord(rules, MCMatchRule::Supported);
    Deliver(9, rules);
    CHECK_EQ(game.PlayerRules[9], MCMatchRule::Supported);
    CHECK_EQ(game.PlayerFeatures[9], 0u);
    PutWord(rules, 0xffffffff);
    Deliver(9, rules);
    CHECK_EQ(game.PlayerRules[9], MCMatchRule::Supported);
    CHECK_EQ(game.PlayerFeatures[9], MCMatchFeature::Supported);

    // The host's word for every player: each one's features after the 1998 layout, in the players' order.
    const auto playersMessage =
        [](std::initializer_list<std::tuple<uint32_t, uint32_t, uint32_t>> players, bool withFeatures)
    {
        std::vector<uint8_t> message =
            Message(MCMPMessageType::PlayersRules, {0, 0, 0, 0, 0, 0, static_cast<uint8_t>(players.size())});

        for (const auto& [id, playerRules, features] : players)
        {
            PutWord(message, id);
            PutWord(message, playerRules);
        }

        message.resize(sizeof(MCMPPlayersRulesMessage), 0);

        if (withFeatures)
        {
            for (const auto& [id, playerRules, features] : players)
            {
                PutWord(message, features);
            }

            message.resize(sizeof(MCMPPlayersFeaturesMessage), 0);
        }

        return message;
    };

    Deliver(7, playersMessage({{7, MCMatchRule::Supported, both}, {8, MCMatchRule::Supported, 0}}, true));
    CHECK((game.PlayerFeatures == std::map<uint32_t, uint32_t>{{7, both}, {8, 0}}));
    CHECK((game.PlayerRules == std::map<uint32_t, uint32_t>{{7, MCMatchRule::Supported}, {8, MCMatchRule::Supported}}));
    // An earlier host's word: the rules as before, no features.
    Deliver(7, playersMessage({{7, MCMatchRule::Supported, both}}, false));
    CHECK((game.PlayerFeatures == std::map<uint32_t, uint32_t>{{7, 0}}));
    std::vector<uint8_t> shortMessage = playersMessage({}, false);
    shortMessage.pop_back();
    Deliver(7, shortMessage);
    CHECK_EQ(game.PlayerFeatures.size(), 1u);
    game.ForgetPlayersRules();
    CHECK(game.PlayerRules.empty());
    CHECK(game.PlayerFeatures.empty());

    // The match's word: what the map needs after the options; an earlier host's says none.
    const auto optionsMessage = [](std::optional<uint32_t> features)
    {
        std::vector<uint8_t> message = Message(MCMPMessageType::MatchOptions, {0, 0, 0, 0, 0, 0});
        message.push_back(static_cast<uint8_t>(MCMPMatchOptionsMessage::MissionOwn));
        message.push_back(static_cast<uint8_t>(MCMPMatchOptionsMessage::MissionOwn));
        PutWord(message, MCMatchRule::MechBraking);

        if (features.has_value())
        {
            PutWord(message, *features);
        }

        return message;
    };

    Deliver(7, optionsMessage(0xffffffff));
    CHECK_EQ(game.Played.Features, MCMatchFeature::Supported);
    CHECK(game.Played.Rules == MCMatchRule::MechBraking);
    Deliver(7, optionsMessage(std::nullopt));
    CHECK_EQ(game.Played.Features, 0u);
    CHECK(game.Played.Rules == MCMatchRule::MechBraking);

    // In force for the mission being played, as its match's options say.
    MCSetMatchFeaturesInForce(MCMatchFeature::ManyTurrets);
    CHECK(MCMatchHas(MCMatchFeature::ManyTurrets));
    CHECK(!MCMatchHas(both));
    MCSetMatchFeaturesInForce(0);
    CHECK(!MCMatchHas(MCMatchFeature::ManyTurrets));

    // Whose game lacks what: a player that said none lacks everything.
    const std::map<uint32_t, uint32_t> said = {{1, both}, {2, MCMatchFeature::ManyTurrets}};
    const std::array<uint32_t, 3> players = {1, 2, 3};
    CHECK((MCPlayersLacking(both, players, said) == std::vector<uint32_t>{2, 3}));
    CHECK((MCPlayersLacking(MCMatchFeature::ManyTurrets, players, said) == std::vector<uint32_t>{3}));
    CHECK(MCPlayersLacking(0, players, said).empty());
}

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "The room and the door"): a co-op room needs co-op and the units'
/// features it relies on (more units, the computer's units, an allied side) of every game, said in its room packet's
/// Needs as any map's; a game lacking any of them is told the match's CO-OP alone, which stands for them all.
/// </summary>
TEST_CASE("network: a co-op room needs co-op and the units' features it relies on, told as CO-OP alone")
{
    CHECK_EQ(MCCoopNeeds, MCMatchFeature::Coop | MCMatchFeature::MoreUnits | MCMatchFeature::ComputerUnits |
                              MCMatchFeature::AlliedSide);
    CHECK_EQ(MCMatchNeedsOf(MCNeedsWords(MCCoopNeeds)).Features, MCCoopNeeds);
    CHECK_EQ(MCNeedsWords(MCMatchFeature::Coop), std::string("Coop"));
    CHECK((MCFeatureRows(MCCoopNeeds) == std::vector<std::string>{"CO-OP"}));
    CHECK((MCFeatureRows(MCMatchFeature::Coop) == std::vector<std::string>{"CO-OP"}));
    CHECK((MCFeatureRows(MCMatchFeature::CoopRelies) == std::vector<std::string>{"UNITS"}));
    CHECK((MCFeatureRows(MCCoopNeeds | MCMatchFeature::WeatherPlay) == std::vector<std::string>{"WEATHER", "CO-OP"}));
    CHECK_EQ(MCRefusedText("CO-OP"),
             std::string("YOUR GAME DOESN'T HAVE THIS MATCH'S CO-OP. UPDATE YOUR GAME TO JOIN."));
}

/// <summary>
/// Port: a launcher's -matchweather, -matchtime and -matchbraking set the match's options, any of them "mission" (or
/// braking "prefs") for its choice without, in any case; a value that is none of a flag's changes nothing.
/// </summary>
TEST_CASE("network: the command line's match options set the weather, the time of day and braking")
{
    MCMatchOptions options;
    CHECK(MPReadMatchOption(MatchWeatherFlag, "LightSnow", options));
    CHECK(options.Weather == MCWeatherKind::LightSnow);
    CHECK(MPReadMatchOption(MatchTimeFlag, "dusk", options));
    CHECK(options.TimeOfDay == MCTimeOfDay::Dusk);
    CHECK(MPReadMatchOption(MatchBrakingFlag, "ON", options));
    CHECK(options.Rules == MCMatchRule::MechBraking);
    CHECK(MPReadMatchOption(MatchBrakingFlag, "off", options));
    CHECK(options.Rules == 0u);

    CHECK(!MPReadMatchOption(MatchWeatherFlag, "hail", options));
    CHECK(!MPReadMatchOption(MatchTimeFlag, "noon", options));

    // ON is the original's; OFF bans the thing, the other rules kept.
    MCMatchOptions bans{.Rules = MCMatchRule::MechBraking};
    CHECK(MPReadMatchOption(MatchArtilleryFlag, "OFF", bans));
    CHECK(MPReadMatchOption(MatchMinesFlag, "off", bans));
    CHECK(MPReadMatchOption(MatchProbesFlag, "off", bans));
    CHECK(bans.Rules ==
          (MCMatchRule::MechBraking | MCMatchRule::NoArtillery | MCMatchRule::NoMines | MCMatchRule::NoProbes));
    CHECK(MPReadMatchOption(MatchProbesFlag, "on", bans));
    CHECK(MPReadMatchOption(MatchArtilleryFlag, "on", bans));
    CHECK(MPReadMatchOption(MatchSensorsFlag, "on", bans));
    CHECK(bans.Rules == (MCMatchRule::MechBraking | MCMatchRule::NoMines));
    CHECK(!MPReadMatchOption(MatchSensorsFlag, "mission", bans));
    CHECK(MPIsMatchOptionFlag("-MATCHSENSORS"));
    CHECK(MPIsMatchOptionFlag("-matchprobes"));

    // A ban without a braking flag keeps the PREFS' braking (at its latest version), and the PREFS' braking keeps the
    // bans.
    constexpr uint32_t braking = MCMatchRule::MechBraking | MCMatchRule::BrakingV2;
    MCMatchOptions prefs;
    CHECK(MPReadMatchOption(MatchMinesFlag, "off", prefs));
    CHECK_EQ(MCWantedRules(prefs.Rules, true), braking | MCMatchRule::NoMines);
    CHECK_EQ(MCWantedRules(prefs.Rules, false), MCMatchRule::NoMines);
    CHECK(MPReadMatchOption(MatchBrakingFlag, "off", prefs));
    CHECK_EQ(MCWantedRules(prefs.Rules, true), MCMatchRule::NoMines);
    CHECK(MPReadMatchOption(MatchBrakingFlag, "prefs", prefs));
    CHECK_EQ(MCWantedRules(prefs.Rules, true), braking | MCMatchRule::NoMines);
    CHECK(MPReadMatchOption(MatchMinesFlag, "on", prefs));
    CHECK_EQ(MCWantedRules(prefs.Rules, true), braking);
    CHECK_EQ(MCWantedRules(std::nullopt, true), braking);
    CHECK_EQ(MCWantedRules(std::nullopt, false), 0u);
    CHECK(!MPIsMatchOptionFlag("-matchpilots"));
    CHECK(!MPReadMatchOption(MatchBrakingFlag, "mission", options));
    CHECK(options.Weather == MCWeatherKind::LightSnow);
    CHECK(options.TimeOfDay == MCTimeOfDay::Dusk);
    CHECK(options.Rules == 0u);

    CHECK(MPReadMatchOption(MatchWeatherFlag, "Mission", options));
    CHECK(MPReadMatchOption(MatchTimeFlag, "mission", options));
    CHECK(MPReadMatchOption(MatchBrakingFlag, "prefs", options));
    CHECK(options == MCMatchOptions{});
}

/// <summary>
/// Port: -matchpilot sets MOST SKILLED PILOT (elite, the original's, down to green), and each weapon family's flag bans
/// it when OFF; the other rules kept, a value none of the flag's changing nothing.
/// </summary>
TEST_CASE("network: the command line's most skilled pilot and weapon bans")
{
    constexpr uint32_t kept = MCMatchRule::MechBraking | MCMatchRule::NoMines;
    MCMatchOptions options{.Rules = kept};
    CHECK(MPIsMatchOptionFlag("-MatchPilot"));
    CHECK(MPReadMatchOption(MatchPilotFlag, "Veteran", options));
    CHECK(options.Rules == (kept | MCMatchRule::NoElitePilots));
    CHECK(MPReadMatchOption(MatchPilotFlag, "green", options));
    CHECK(options.Rules == (kept | MCMatchRule::PilotRanks));
    CHECK(!MPReadMatchOption(MatchPilotFlag, "ace", options));
    CHECK(options.Rules == (kept | MCMatchRule::PilotRanks));
    CHECK(MPReadMatchOption(MatchPilotFlag, "elite", options));
    CHECK(options.Rules == kept);

    const std::array<std::pair<std::string_view, uint32_t>, 11> families = {{
        {MatchLrmsFlag, MCMatchRule::NoLrms},
        {MatchSrmsFlag, MCMatchRule::NoSrms},
        {MatchThunderboltsFlag, MCMatchRule::NoThunderbolts},
        {MatchPpcsFlag, MCMatchRule::NoPpcs},
        {MatchLasersFlag, MCMatchRule::NoLasers},
        {MatchPulseLasersFlag, MCMatchRule::NoPulseLasers},
        {MatchFlamersFlag, MCMatchRule::NoFlamers},
        {MatchAutocannonsFlag, MCMatchRule::NoAutocannons},
        {MatchGaussFlag, MCMatchRule::NoGaussRifles},
        {MatchMachineGunsFlag, MCMatchRule::NoMachineGuns},
        {MatchLongTomsFlag, MCMatchRule::NoLongToms},
    }};
    uint32_t banned = 0;

    for (const auto& [flag, rule] : families)
    {
        MCTest::Scope scope(flag);
        CHECK(MPIsMatchOptionFlag(flag));
        CHECK(MPReadMatchOption(flag, "OFF", options));
        banned |= rule;
        CHECK(options.Rules == (kept | banned));
    }

    CHECK_EQ(banned, MCMatchRule::WeaponBans);

    for (const auto& [flag, rule] : families)
    {
        CHECK(MPReadMatchOption(flag, "on", options));
    }

    CHECK(options.Rules == kept);
}

/// <summary>
/// Port: MOST SKILLED PILOT is the rank under the lowest one banned, and each rank's rules leave it the most skilled:
/// elite (none banned, the original's) to green (every one above banned).
/// </summary>
TEST_CASE("network: the most skilled pilot for hire is the rank under the lowest banned")
{
    for (const MCPilotRank rank : {MCPilotRank::Elite, MCPilotRank::Veteran, MCPilotRank::Regular, MCPilotRank::Green})
    {
        MCTest::Scope scope(std::format("rank {}", static_cast<int32_t>(rank)));
        CHECK(MCMostSkilledPilot(MCPilotRankRules(rank)) == rank);
    }

    CHECK_EQ(MCPilotRankRules(MCPilotRank::Elite), 0u);
    CHECK_EQ(MCPilotRankRules(MCPilotRank::Veteran), MCMatchRule::NoElitePilots);
    CHECK_EQ(MCPilotRankRules(MCPilotRank::Green), MCMatchRule::PilotRanks);
    CHECK(MCMostSkilledPilot(0) == MCPilotRank::Elite);
    CHECK(MCMostSkilledPilot(MCMatchRule::NoVeteranPilots) == MCPilotRank::Regular);
    CHECK(MCMostSkilledPilot(0xffffffffu) == MCPilotRank::Green);
}

namespace
{
    /// <summary>A map's room packet facts and mission, as a test's memory source holds them.</summary>
    constexpr std::string_view SettingsPacket = "data\\missions\\zzpacket.fit";
    constexpr std::string_view NightMission = "zznight";
    constexpr std::string_view DuskMission = "zzdusk";
    constexpr std::string_view DayMission = "zzday";
    /// <summary>A time limit of 20 minutes, as three fan maps' missions have it.</summary>
    constexpr uint32_t TwentyMinutes = 1200;

    /// <summary>The test's memory source, holding game file <paramref name="path"/> as <paramref name="text"/>.</summary>
    MCMemoryFileSource& HoldFile(MCTestContextScope& scope, std::string_view path, std::string_view text)
    {
        MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
        files.AddFile(path, text);
        return files;
    }
}

/// <summary>
/// Port-only (Redux HD; SPEC-editor.md, "The map's files"): a map's room packet keys as the editor writes them
/// (MCMultiplayerKeysText, MCMapOptionsText) are what the game's readers read back: its needs, its time limit and its
/// starting values for MATCH OPTIONS, each row in its launcher flag's word and value, in any capitals. The writer leaves
/// out a key or value none of a row's and a key given again; the reader leaves such a row to the host.
/// </summary>
TEST_CASE("network: a map's room packet keys read back as the editor writes them")
{
    const MCMapPacketKeys keys{.Needs = MCNeedsWords(MCMatchFeature::NightLights | MCMatchFeature::ManyTurrets),
                               .MissionTime = TwentyMinutes,
                               .Options = {{"sensors", "OFF"},
                                           {"Pilot", "Veteran"},
                                           {"LRMS", "off"},
                                           {"Braking", "on"},
                                           {"Sensors", "on"},
                                           {"Hovercraft", "off"},
                                           {"Mines", "maybe"}}};
    CHECK_EQ(keys.Needs, std::string("ManyTurrets NightLights"));
    CHECK_EQ(MCMultiplayerKeysText(keys),
             std::string("st Needs = \"ManyTurrets NightLights\"\r\nul MissionTime = 1200\r\n"));
    const std::string block = MCMapOptionsText(keys);
    CHECK_EQ(block, std::string("[MatchOptions]\r\nst Sensors = \"off\"\r\nst Pilot = \"veteran\"\r\n"
                                "st Lrms = \"off\"\r\nst Braking = \"on\"\r\n"));
    CHECK(MCMapOptionsText(MCMapPacketKeys{}).empty());
    CHECK(MCMultiplayerKeysText(MCMapPacketKeys{.MissionTime = 0}).empty());

    MCTestContextScope scope;
    HoldFile(scope, SettingsPacket,
             std::format("FITini\r\n[Multiplayer]\r\nst MissionName = \"{}\"\r\n{}{}FITend\r\n", NightMission,
                         MCMultiplayerKeysText(keys), block));
    MCFitIniFile facts;
    REQUIRE_EQ(facts.Open(SettingsPacket), 0);
    REQUIRE_EQ(facts.SeekBlock("Multiplayer"), 0);
    CHECK_EQ(MCMatchNeedsOf(facts.Read<std::string>(MCMatchNeedsKey).value_or("")).Features,
             MCMatchFeature::ManyTurrets | MCMatchFeature::NightLights);
    uint32_t seconds = 0;
    CHECK_EQ(facts.ReadIdULong(MCMissionTimeKey, seconds), 0);
    CHECK_EQ(seconds, TwentyMinutes);

    // Sensors off, veteran pilots at most, no LRMs, braking on: those rows, the others left to the host.
    const MCMapOptions read = MCReadMapOptions(facts, "zzpacket");
    CHECK_EQ(read.Set,
             MCMatchRule::NoSensors | MCMatchRule::PilotRanks | MCMatchRule::NoLrms | MCMatchRule::BrakingChoice);
    CHECK_EQ(read.Rules,
             MCMatchRule::NoSensors | MCMatchRule::NoElitePilots | MCMatchRule::NoLrms | MCMatchRule::MechBraking);
    facts.Close();

    // A packet's own spelling and a value none of the row's: the row read, the other left to the host.
    HoldFile(scope, SettingsPacket,
             "FITini\r\n[Multiplayer]\r\n[MatchOptions]\r\nst ARTILLERY = \"OFF\"\r\nst Mines = \"maybe\"\r\n"
             "st Braking = \"off\"\r\nFITend\r\n");
    REQUIRE_EQ(facts.Open(SettingsPacket), 0);
    CHECK((
        MCReadMapOptions(facts, "zzpacket") ==
        MCMapOptions{.Set = MCMatchRule::NoArtillery | MCMatchRule::BrakingChoice, .Rules = MCMatchRule::NoArtillery}));
    facts.Close();

    // 1998's packets have no such block: no row of the map's own.
    HoldFile(scope, SettingsPacket, "FITini\r\n[Multiplayer]\r\nst MissionName = \"mp0703\"\r\nFITend\r\n");
    REQUIRE_EQ(facts.Open(SettingsPacket), 0);
    CHECK(MCReadMapOptions(facts, "zzpacket") == MCMapOptions{});
}

/// <summary>
/// Port-only (Redux HD): every row a map starts at a value of its own is a launcher flag's, each of its values one the
/// flag takes, and sets rules of the row's own; the key is found in any capitals.
/// </summary>
TEST_CASE("network: a map's MATCH OPTIONS keys are the launcher flags' words and values")
{
    uint32_t covered = 0;

    for (const MCMapOptionKey& key : MCMapOptionKeys)
    {
        MCTest::Scope scope(key.Key);
        CHECK(MPIsMatchOptionFlag(key.Flag));
        const uint32_t rules = MPMatchOptionRules(key.Flag);
        CHECK(rules != 0);
        CHECK_EQ(covered & rules, 0u);
        covered |= rules;

        for (const std::string_view value : key.Values)
        {
            MCMatchOptions options;
            CHECK(MPReadMatchOption(key.Flag, value, options));
            // Its own rules alone, braking as the PREFS say where it isn't braking's row.
            CHECK_EQ(options.Rules.value_or(MCMatchRule::BrakingFromPrefs) & ~(rules | MCMatchRule::BrakingFromPrefs),
                     0u);
        }

        std::string upper(key.Key);
        std::ranges::transform(upper, upper.begin(),
                               [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        const std::optional<MCMapOptionKey> named = MCMapOptionKeyNamed(upper);
        REQUIRE(named.has_value());
        CHECK_EQ(named->Key, key.Key);
    }

    CHECK_EQ(covered & MCMatchRule::WeaponBans, MCMatchRule::WeaponBans);
    CHECK(!MCMapOptionKeyNamed("Weather").has_value());
    CHECK_EQ(MPMatchOptionRules(MatchWeatherFlag), 0u);
    CHECK_EQ(MPMatchOptionRules(MatchTimeFlag), 0u);
}

/// <summary>
/// Port-only (Redux HD): the rows a map starts take its values over the host's own, the others the host's (its weather
/// and time of day always); a launcher's flag given keeps its row. Braking as the PREFS say, the host's when it chose
/// none, gives way to a map's braking either way.
/// </summary>
TEST_CASE("network: a map's starting values go over the host's own options, a launcher flag's kept")
{
    const MCMatchOptions own{.Weather = MCWeatherKind::Snow,
                             .TimeOfDay = MCTimeOfDay::Dusk,
                             .Rules = MCMatchRule::MechBraking | MCMatchRule::NoMines | MCMatchRule::NoArtillery};
    const MCMapOptions map{.Set = MCMatchRule::NoSensors | MCMatchRule::PilotRanks | MCMatchRule::NoMines,
                           .Rules = MCMatchRule::NoSensors | MCMatchRule::NoElitePilots};
    const MCMatchOptions over = MCMapOptionsOver(own, map);
    CHECK(over.Weather == MCWeatherKind::Snow);
    CHECK(over.TimeOfDay == MCTimeOfDay::Dusk);
    CHECK(over.Rules ==
          (MCMatchRule::MechBraking | MCMatchRule::NoArtillery | MCMatchRule::NoSensors | MCMatchRule::NoElitePilots));
    CHECK_EQ(over.Features, own.Features);

    // -matchsensors given: SENSORS as the flag says (on), the map's other rows as the map says.
    const MCMatchOptions flagged = MCMapOptionsOver(own, map, MCMatchRule::NoSensors);
    CHECK(flagged.Rules == (MCMatchRule::MechBraking | MCMatchRule::NoArtillery | MCMatchRule::NoElitePilots));

    // A map starting no row leaves the host's as they are, braking as the PREFS say too.
    CHECK(MCMapOptionsOver(MCMatchOptions{}, MCMapOptions{}) == MCMatchOptions{});
    CHECK(MCMapOptionsOver(own, map, map.Set) == own);

    // Braking as the PREFS say keeps that with a map's mines off; a map's braking off or on replaces it.
    constexpr uint32_t braking = MCMatchRule::MechBraking | MCMatchRule::BrakingV2;
    const MCMatchOptions noMines =
        MCMapOptionsOver(MCMatchOptions{}, MCMapOptions{.Set = MCMatchRule::NoMines, .Rules = MCMatchRule::NoMines});
    CHECK_EQ(MCWantedRules(noMines.Rules, true), braking | MCMatchRule::NoMines);
    const MCMatchOptions noBraking =
        MCMapOptionsOver(MCMatchOptions{}, MCMapOptions{.Set = MCMatchRule::BrakingChoice, .Rules = 0});
    CHECK_EQ(MCWantedRules(noBraking.Rules, true), 0u);
    const MCMatchOptions withBraking = MCMapOptionsOver(
        MCMatchOptions{.Rules = 0}, MCMapOptions{.Set = MCMatchRule::BrakingChoice, .Rules = MCMatchRule::MechBraking});
    CHECK_EQ(MCWantedRules(withBraking.Rules, false) & MCMatchRule::MechBraking, MCMatchRule::MechBraking);
}

/// <summary>
/// Port-only (Redux HD): a map's mission sets its own weather, time of day and time limit ([Environment], [Objectives]
/// TimeLeft, as the battle reads them): weather that isn't clear needs the weather's play of every game, night the
/// night lights; dusk and a clear day need nothing. A limit of none or less is none; a mission the game can't read
/// says nothing.
/// </summary>
TEST_CASE("network: a map's mission's weather and night are what it needs, and its time limit the room's")
{
    MCTestContextScope scope;
    MCMemoryFileSource& files =
        HoldFile(scope, GamePath(MissionPath, NightMission, ".fit"),
                 "FITini\r\n[Environment]\r\nst TimeOfDay = \"Night\"\r\nst Weather = \"Rain\"\r\n[Objectives]\r\n"
                 "l TimeLeft = 1200\r\nFITend\r\n");
    files.AddFile(GamePath(MissionPath, DuskMission, ".fit"),
                  "FITini\r\n[Environment]\r\nst TimeOfDay = \"dusk\"\r\nst Weather = \"LightSnow\"\r\n"
                  "[Objectives]\r\nl TimeLeft = -1\r\nFITend\r\n");
    files.AddFile(GamePath(MissionPath, DayMission, ".fit"), "FITini\r\n[Objectives]\r\nl TimeLeft = 0\r\nFITend\r\n");

    const std::optional<MCMissionSettings> night = MCReadMissionSettings(NightMission);
    REQUIRE(night.has_value());
    CHECK((*night == MCMissionSettings{
                         .Weather = MCWeatherKind::Rain, .TimeOfDay = MCTimeOfDay::Night, .Seconds = TwentyMinutes}));
    CHECK_EQ(MCNeedsOf(*night), MCMatchFeature::WeatherPlay | MCMatchFeature::NightLights);
    CHECK_EQ(MCTimeLimitText(night->Seconds), std::string("20:00"));

    const std::optional<MCMissionSettings> dusk = MCReadMissionSettings(DuskMission);
    REQUIRE(dusk.has_value());
    CHECK((*dusk == MCMissionSettings{.Weather = MCWeatherKind::LightSnow, .TimeOfDay = MCTimeOfDay::Dusk}));
    CHECK_EQ(MCNeedsOf(*dusk), MCMatchFeature::WeatherPlay);

    const std::optional<MCMissionSettings> day = MCReadMissionSettings(DayMission);
    REQUIRE(day.has_value());
    CHECK(*day == MCMissionSettings{});
    CHECK_EQ(MCNeedsOf(*day), 0u);

    CHECK(!MCReadMissionSettings("zzgone").has_value());
    CHECK(!MCReadMissionSettings("").has_value());
    CHECK_EQ(MCTimeLimitText(905), std::string("15:05"));
    CHECK(MCTimeLimitText(0).empty());
    CHECK(MCTimeLimitText(std::nullopt).empty());

    CHECK_EQ(MCEnvironmentNeeds(true, false), 0u);
    CHECK_EQ(MCEnvironmentNeeds(false, false), MCMatchFeature::WeatherPlay);
    CHECK_EQ(MCEnvironmentNeeds(true, true), MCMatchFeature::NightLights);
}

/// <summary>
/// Port-only (Redux HD): WEATHER and NIGHT are a row each, each one thing a line names ("needs"); a game has them by
/// the rules it plays by, an earlier Redux HD's too (its card says no feature). Every feature's word reads back as
/// itself.
/// </summary>
TEST_CASE("network: the weather's play and the night lights are needs a game has by its rules")
{
    constexpr uint32_t environment = MCMatchFeature::WeatherPlay | MCMatchFeature::NightLights;
    CHECK((MCFeatureRows(environment) == std::vector<std::string>{"WEATHER", "NIGHT"}));
    CHECK_EQ(MCFeaturesShown(environment), std::string("WEATHER AND NIGHT"));
    CHECK(MCIsFeatureRow("WEATHER"));
    CHECK(MCIsFeatureRow("NIGHT"));
    CHECK(!MCIsPluralRow("WEATHER"));
    CHECK(!MCIsPluralRow("NIGHT"));
    CHECK(MCIsPluralRow("TURRETS"));
    CHECK(MCIsPluralRow("UNITS"));
    CHECK(!MCIsPluralRow("SENSORS"));

    CHECK_EQ(MCMatchNeedsOf(MCNeedsWords(MCMatchFeature::Supported)).Features, MCMatchFeature::Supported);
    CHECK_EQ(MCNeedsWords(MCMatchFeature::WeatherPlay | (1u << 30)), std::string("WeatherPlay"));
    CHECK(MCNeedsWords(0).empty());
    CHECK((MCMatchNeedsOf("weatherplay NIGHTLIGHTS").Features == environment));

    CHECK_EQ(MCFeaturesHad(0, MCMatchRule::Supported), environment);
    CHECK_EQ(MCFeaturesHad(0, MCMatchRule::WeatherPlay), MCMatchFeature::WeatherPlay);
    CHECK_EQ(MCFeaturesHad(MCMatchFeature::ManyTurrets, MCMatchRule::NightLights),
             MCMatchFeature::ManyTurrets | MCMatchFeature::NightLights);
    CHECK_EQ(MCFeaturesHad(MCMatchFeature::ManyTurrets, MCMatchRule::MechBraking), MCMatchFeature::ManyTurrets);
    CHECK_EQ(MCFeaturesHad(0, 0), 0u);
}

/// <summary>
/// Port: in a match, the weather and time of day its host chose are shown over the mission's own and over a player's
/// own RAIN, SNOW, DUSK or NIGHT for every mission; a player's HD weather or HD lighting off still shows the original's
/// clear day. Outside a match (none chosen) the player's and the mission's are shown as before.
/// </summary>
TEST_CASE("network: a match's weather and time of day are shown over the mission's and the player's own")
{
    const int weatherWas = GHdWeather;
    const int lightingWas = GHdLighting;
    MCWeather::SetMissionWeather(MCWeatherKind::Rain);
    MCSceneLights::SetMissionTime(MCTimeOfDay::Dusk);

    MCWeather::SetMatchWeather(MCWeatherKind::Blizzard);
    MCSceneLights::SetMatchTime(MCTimeOfDay::Night);

    for (const int setting : {HdWeatherOn, HdWeatherDownpour, HdWeatherLightSnow})
    {
        GHdWeather = setting;
        CHECK(MCWeather::Shown() == MCWeatherKind::Blizzard);
    }

    for (const int setting : {HdLightingOn, HdLightingDusk})
    {
        GHdLighting = setting;
        CHECK(MCSceneLights::TimeOfDay() == MCTimeOfDay::Night);
    }

    GHdWeather = HdWeatherOff;
    GHdLighting = HdLightingOff;
    CHECK(MCWeather::Shown() == MCWeatherKind::Clear);
    CHECK(MCSceneLights::TimeOfDay() == MCTimeOfDay::Day);

    MCWeather::SetMatchWeather(std::nullopt);
    MCSceneLights::SetMatchTime(std::nullopt);
    GHdWeather = HdWeatherOn;
    GHdLighting = HdLightingOn;
    CHECK(MCWeather::Shown() == MCWeatherKind::Rain);
    CHECK(MCSceneLights::TimeOfDay() == MCTimeOfDay::Dusk);
    GHdWeather = HdWeatherSnow;
    GHdLighting = HdLightingNight;
    CHECK(MCWeather::Shown() == MCWeatherKind::Snow);
    CHECK(MCSceneLights::TimeOfDay() == MCTimeOfDay::Night);

    GHdWeather = weatherWas;
    GHdLighting = lightingWas;
    MCWeather::SetMissionWeather(MCWeatherKind::Clear);
    MCSceneLights::SetMissionTime(MCTimeOfDay::Day);
}

namespace
{
    /// <summary>The retail game's folders (its SYSTEM.CFG's), set for the scope's lifetime.</summary>
    class RetailPaths
    {
    public:
        RetailPaths()
        {
            for (size_t i = 0; i < Paths.size(); i++)
            {
                _Saved[i] = std::exchange(Paths[i].get(), std::string(Retail[i]));
            }
        }

        ~RetailPaths()
        {
            for (size_t i = 0; i < Paths.size(); i++)
            {
                Paths[i].get() = std::move(_Saved[i]);
            }
        }

        RetailPaths(const RetailPaths&) = delete;
        RetailPaths& operator=(const RetailPaths&) = delete;

    private:
        static constexpr size_t Count = 7;
        inline static const std::array<std::reference_wrapper<std::string>, Count> Paths = {
            ObjectPath, MissionPath, WarriorPath, ProfilePath, TerrainPath, ShapesPath, SavePath};
        static constexpr std::array<std::string_view, Count> Retail = {"data\\objects\\",
                                                                       "data\\missions\\",
                                                                       "data\\missions\\warriors\\",
                                                                       "data\\missions\\profiles\\",
                                                                       "data\\terrain\\",
                                                                       "data\\sprites\\",
                                                                       "data\\savegame\\"};
        std::array<std::string, Count> _Saved;
    };

    /// <summary>The small game's mission file (DataGame).</summary>
    constexpr std::string_view DataMission = "data\\savegame\\TEST.MPK";

    /// <summary>
    /// A small game's data, as the retail game lays it out: every match's gameplay files, a mission's (its scenario,
    /// script, an include and its map) and what doesn't count (art, a map picture, another mission's script and map, a
    /// mech's pictures, a backup): game path and contents.
    /// </summary>
    constexpr std::array<std::pair<std::string_view, std::string_view>, 23> DataGameFiles = {{
        {"data\\missions\\gamesys.fit", "FITini\n[General]\nf MaxVisualRange = 600.0\nFITend\n"},
        {"data\\objects\\compbas.csv", "1,Medium Laser,3\n"},
        {"data\\objects\\object2.pak", "objects"},
        {"data\\missions\\warriors\\pbrain.abl", "module pbrain;\n#include_ \"UnitConst.abi\"\n"},
        {"data\\missions\\warriors\\UnitConst.abi", "const\n"},
        {"data\\missions\\warriors\\pbrain.bak", "an old brain"},
        {"data\\missions\\profiles\\PM100100.fit", "FITini\nFITend\n"},
        {"data\\missions\\orders.abx", "library orders;\n#include_ \"OConst.abi\"\n"},
        {"data\\missions\\OConst.abi", "const\n"},
        {"data\\missions\\purchase.fit", "FITini\n[PilotCosts]\nl Green = 1\nFITend\n"},
        {"data\\missions\\mp0703.fit", "FITini\n[TerrainSystem]\nst TerrainFileName = \"mp0703\"\n"
                                       "[Script]\nst ScenarioScript = \"mp0703\"\nFITend\n"},
        {"data\\missions\\mp0703.abl", "module mp0703;\n#include_ \"MP7_3VAR.ABI\"\n"
                                       "// #include_ \"gone.abi\"\n/* #include \"gone2.abi\" */\n"},
        {"data\\missions\\MP7_3VAR.ABI", "var\n"},
        {"data\\missions\\other.abl", "module other;\n"},
        {"data\\terrain\\mp0703.dat", "cells"},
        {"data\\terrain\\mp0703.elv", "heights"},
        {"data\\terrain\\mp0703.tga", "a picture"},
        {"data\\terrain\\mp0703.log.tga", "the briefing's picture"},
        {"data\\terrain\\mp0704.dat", "another map"},
        {"data\\sprites\\cm.hsp", "hot spots"},
        {"data\\sprites\\cm.inf", "FITini\nFITend\n"},
        {"data\\sprites\\legs.pak", "legs"},
        {"data\\art\\button.tga", "a button"},
    }};

    /// <summary>
    /// The small game's mission file, written where the game writes (the current context's files): packet 0 its
    /// settings (no PurchaseInfo block: the "purchase" list), as the game writes it.
    /// </summary>
    void WriteDataMission()
    {
        MCPacketFile mission;
        REQUIRE_EQ(mission.Create(DataMission), 0);
        mission.Reserve(1);
        constexpr std::string_view Settings = "FITini\n[General]\nst PurchaseFile=\"netpur\"\n"
                                              "[Multiplayer]\nst MissionName=\"mp0703\"\nFITend\n";
        mission.WritePacket(0, std::span(reinterpret_cast<const uint8_t*>(Settings.data()), Settings.size()),
                            MCPacketStorage::Raw);
        mission.Close();
    }

    /// <summary>The small game's data (<see cref="DataGameFiles"/>, <see cref="WriteDataMission"/>) in memory.</summary>
    void AddDataGame(MCMemoryFileSource& files)
    {
        for (const auto& [path, contents] : DataGameFiles)
        {
            files.AddFile(path, contents);
        }

        WriteDataMission();
    }

    /// <summary>The bytes of <paramref name="text"/>.</summary>
    std::vector<uint8_t> Bytes(std::string_view text)
    {
        return {text.begin(), text.end()};
    }

    /// <summary>
    /// The small game's (DataGame) mission's hash, in a context of its own (nothing kept from another, no archives),
    /// with <paramref name="loose"/> (path, contents) in the user folder over the install's.
    /// </summary>
    uint32_t DataGameHash(std::initializer_list<std::pair<std::string_view, std::string_view>> loose = {})
    {
        MCTestContextScope scope;
        MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
        scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
        AddDataGame(files);

        for (const auto& [path, contents] : loose)
        {
            files.AddUserFile(path, Bytes(contents));
        }

        return MCMissionDataHash(DataMission);
    }
}

/// <summary>
/// Port: a game's file report carries the hash of the mission's and every match's gameplay data as the game finds
/// them (network/MCGameDataHash.h): the mission's file, purchase list, the shop's lists, scenario, script and what it
/// includes, its map
/// but its pictures; the objects', pilots' and profiles' folders, the game system, the ABL libraries and what they
/// include, the mechs' shape data. A loose file of the player's own over a gameplay file changes it; one over the art,
/// a map's picture (or its Redux HD copy, which the map editor draws), another mission's script, a mech's pictures or a
/// backup doesn't. Without the mission file it is 0,
/// as the original's report; it is never 0 otherwise.
/// </summary>
TEST_CASE("network: the game data's hash changes with a gameplay file's loose override, not with an art file")
{
    const RetailPaths paths;

    {
        MCTestContextScope scope;
        MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
        scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
        AddDataGame(files);
        const std::vector<std::string> mission = MCMissionDataFiles(DataMission);
        CHECK((mission == std::vector<std::string>{"data\\missions\\clanpur.fit", "data\\missions\\ispur.fit",
                                                   "data\\missions\\mp0703.abl", "data\\missions\\mp0703.fit",
                                                   "data\\missions\\MP7_3VAR.ABI", "data\\missions\\purchase.fit",
                                                   std::string(DataMission), "data\\terrain\\mp0703.dat",
                                                   "data\\terrain\\mp0703.elv"}));
        const std::vector<std::string> shared = MCSharedDataFiles();
        CHECK((shared == std::vector<std::string>{
                             "data\\missions\\gamesys.fit", "data\\missions\\OConst.abi", "data\\missions\\orders.abx",
                             "data\\missions\\profiles\\PM100100.fit", "data\\missions\\warriors\\pbrain.abl",
                             "data\\missions\\warriors\\UnitConst.abi", "data\\objects\\compbas.csv",
                             "data\\objects\\object2.pak", "data\\sprites\\cm.hsp", "data\\sprites\\cm.inf"}));

        // Port-only (Redux HD): files held in memory have no time to tell they're the same by, so the part is hashed
        // again each time: a file changed later changes it.
        const uint64_t before = MCSharedDataHash();
        files.AddUserFile("data\\missions\\gamesys.fit", Bytes("FITini\nFITend\n"));
        CHECK(MCSharedDataHash() != before);
    }

    const uint32_t original = DataGameHash();
    CHECK(original != 0u);
    CHECK_EQ(DataGameHash(), original);

    for (const std::string_view gameplay :
         {"data\\missions\\gamesys.fit", "data\\objects\\compbas.csv", "data\\missions\\warriors\\UnitConst.abi",
          "data\\missions\\OConst.abi", "data\\missions\\MP7_3VAR.ABI", "data\\missions\\mp0703.fit",
          "data\\terrain\\mp0703.elv", "data\\missions\\purchase.fit", "data\\missions\\ispur.fit",
          "data\\missions\\clanpur.fit", "data\\sprites\\cm.hsp"})
    {
        MCTest::Scope scope(gameplay);
        CHECK(DataGameHash({{gameplay, "the player's own"}}) != original);
    }

    for (const std::string_view looks :
         {"data\\art\\button.tga", "data\\terrain\\mp0703.tga", "data\\terrain\\mp0703.log.tga",
          "data\\terrain\\mp0703.tga.hd", "data\\terrain\\mp0703.log.hd", "data\\missions\\other.abl",
          "data\\terrain\\mp0704.dat", "data\\sprites\\legs.pak", "data\\missions\\warriors\\pbrain.bak"})
    {
        MCTest::Scope scope(looks);
        CHECK_EQ(DataGameHash({{looks, "the player's own"}}), original);
    }

    // A file the mission names but the game hasn't counts, as missing (here an include of its script's).
    constexpr std::string_view Script = "data\\missions\\mp0703.abl";
    constexpr std::string_view NewInclude = "data\\missions\\MP7_3NEW.ABI";
    constexpr std::string_view IncludesNew = "#include_ \"MP7_3NEW.ABI\"\n";
    CHECK(DataGameHash({{Script, IncludesNew}}) != DataGameHash({{Script, IncludesNew}, {NewInclude, "var\n"}}));

    MCTestContextScope scope;
    scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
    CHECK_EQ(MCMissionDataHash(DataMission), 0u);
}

namespace
{
    /// <summary>Writes <paramref name="contents"/> to game path <paramref name="gamePath"/> under <paramref name="root"/>.</summary>
    void WriteUnder(const std::filesystem::path& root, std::string_view gamePath, std::string_view contents)
    {
        std::string relative(gamePath);
        std::ranges::replace(relative, '\\', '/');
        const std::filesystem::path path = root / MCFileSystem::FromUtf8(relative);
        std::filesystem::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(contents.data(), static_cast<std::streamsize>(contents.size()));
    }
}

/// <summary>
/// Port-only (Redux HD): each part of the game data's hash is kept while its files' sizes and times are the same
/// (network/MCGameDataHash.h), so a check again reads nothing; a loose file written again is read again, its hash
/// changing with its contents. A report is worked out a slice at a time (a guest's: MCMultiPlayer::OweFileReport),
/// the same as the whole hash.
/// </summary>
TEST_CASE("network: the game data's hash is kept while its files' sizes and times are the same, a slice at a time")
{
    const RetailPaths paths;
    const MCScratchFolder game("mc-data-hash", "game");
    const MCScratchFolder user("mc-data-hash", "user");
    MCTestContextScope scope;
    scope.Context().SetFiles(std::make_unique<MCDiskFileSource>());
    scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
    MCFileSystem::SetGameRoot(game.Path());
    MCFileSystem::SetUserRoot(user.Path());

    for (const auto& [path, contents] : DataGameFiles)
    {
        WriteUnder(game.Path(), path, contents);
    }

    WriteDataMission();

    // A slice at a time: one file a step, given no time.
    MCDataHashJob sliced(DataMission);
    std::optional<uint32_t> report;
    int32_t steps = 0;

    while (!(report = sliced.Step(std::chrono::steady_clock::duration::zero())).has_value())
    {
        steps++;
    }

    CHECK(steps > 1);
    CHECK(sliced.FilesRead() > 0u);
    REQUIRE(*report != 0u);

    // Kept: the same report, nothing read.
    MCDataHashJob again(DataMission);
    CHECK_EQ(again.Finish(), *report);
    CHECK_EQ(again.FilesRead(), 0u);

    // A map's file written again, the same size: read again, a new report; its contents back, the first one again.
    constexpr std::string_view Heights = "data\\terrain\\mp0703.elv";
    const std::filesystem::path heights = game.Path() / "data" / "terrain" / "mp0703.elv";
    const std::filesystem::file_time_type written = std::filesystem::last_write_time(heights);
    WriteUnder(game.Path(), Heights, "HEIGHTS");
    std::filesystem::last_write_time(heights, written + std::chrono::seconds(1));
    MCDataHashJob changed(DataMission);
    const uint32_t changedReport = changed.Finish();
    CHECK(changedReport != *report);
    CHECK(changed.FilesRead() > 0u);

    WriteUnder(game.Path(), Heights, "heights");
    std::filesystem::last_write_time(heights, written + std::chrono::seconds(2));
    MCDataHashJob back(DataMission);
    CHECK_EQ(back.Finish(), *report);
    CHECK(back.FilesRead() > 0u);

    // A shared file the player puts over the install's in the user folder: every match's part is read again.
    WriteUnder(user.Path(), "data\\missions\\gamesys.fit", "FITini\nFITend\n");
    MCDataHashJob overridden(DataMission);
    CHECK(overridden.Finish() != *report);
    CHECK(overridden.FilesRead() > 0u);
}

/// <summary>
/// Port-only (Redux HD): a sliced hash (a guest's report, the host's check) works a share of the frame before
/// (MCDataHashSlice), so it takes about as long at 30 Hz as at 240 Hz, where a millisecond a frame took eight times as
/// long: a quarter of the frame, a millisecond at least and 8 ms at most (a load's long frame).
/// </summary>
TEST_CASE("network: a sliced hash works a quarter of the frame, from a millisecond to 8 ms")
{
    using Clock = std::chrono::steady_clock;
    constexpr int32_t Quarter = 4;
    constexpr std::chrono::milliseconds Least{1};
    constexpr std::chrono::milliseconds Most{8};
    constexpr std::chrono::milliseconds LoadFrame{500};
    constexpr int32_t Hz500 = 500;
    constexpr int32_t Hz240 = 240;
    constexpr int32_t Hz60 = 60;
    constexpr int32_t Hz30 = 30;
    const auto frameAt = [](int32_t hertz)
    { return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / hertz)); };

    CHECK(MCDataHashSlice(Clock::duration::zero()) == Least);
    CHECK(MCDataHashSlice(frameAt(Hz240)) == frameAt(Hz240) / Quarter);
    CHECK(MCDataHashSlice(frameAt(Hz60)) == frameAt(Hz60) / Quarter);
    CHECK(MCDataHashSlice(frameAt(Hz30)) == Most);
    CHECK(MCDataHashSlice(LoadFrame) == Most);
    CHECK(MCDataHashSlice(frameAt(Hz500)) == Least);
}

/// <summary>
/// Port: the host checks a player's file report against its own hash of the mission it asked about: from a build that
/// says it hashes its data (MCMatchRule::DataHashV2), the same hash has the same data, another differs; from a build that
/// doesn't (an older one, or one that said nothing), any report but 0 has the file, unchecked; 0 is no file from any. A
/// build hashing at version 1 alone (Redux HD's releases 2-8: other files) is unchecked too, never "differs".
/// </summary>
TEST_CASE("network: the host checks a file report's hash only from a build that hashes its data")
{
    ClientGame client;
    MCMultiPlayer& game = *client.Game;
    game.AskedFileHash = 0x12345678;
    const auto rulesMessage = [](uint32_t rules)
    {
        std::vector<uint8_t> message = Message(MCMPMessageType::PlayerRules, {0, 0, 0, 0, 0, 0});
        PutWord(message, rules);
        return message;
    };

    game.PlayerRules[9] = MCMatchRule::Supported;
    game.PlayerRules[8] = MCMatchRule::Supported & ~MCMatchRule::DataHashV2;
    game.PlayerRules[6] = (MCMatchRule::Supported & ~MCMatchRule::DataHashV2) | MCMatchRule::DataHash;
    CHECK(game.CheckFileReport(9, 0x12345678) == MCFileCheck::Same);
    CHECK(game.CheckFileReport(9, 0x12345679) == MCFileCheck::Differs);
    CHECK(game.CheckFileReport(9, 0) == MCFileCheck::Missing);
    CHECK(game.CheckFileReport(8, 0x12345679) == MCFileCheck::Unchecked);
    CHECK(game.CheckFileReport(8, 0) == MCFileCheck::Missing);
    CHECK(game.CheckFileReport(7, 0x12345678) == MCFileCheck::Unchecked);
    CHECK(game.CheckFileReport(6, 0x12345679) == MCFileCheck::Unchecked);
    CHECK(game.CheckFileReport(6, 0) == MCFileCheck::Missing);
    CHECK((MCMatchRule::Supported & MCMatchRule::DataHash) == 0u);

    // A player's rules message says it.
    game.PlayerRules.clear();
    Deliver(7, rulesMessage(MCMatchRule::DataHashV2));
    CHECK(game.CheckFileReport(7, 0x12345678) == MCFileCheck::Same);
}

/// <summary>
/// Port: the retail game's gameplay data are the files play reads, not its art: Arena's mission file, purchase list,
/// scenario, script and its includes, and its map's files but pictures; every match's: the game system, the objects,
/// pilots, profiles, libraries and the mechs' shape data, nothing from the art, sounds, tiles or sprites' pictures.
/// </summary>
TEST_CASE("network: the retail game's gameplay data are the files play reads, not its art")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestGame::OpenFastFiles();
    const RetailPaths paths;
    MCTestContextScope scope;
    const auto has = [](const std::vector<std::string>& files, std::string_view file)
    {
        return std::ranges::any_of(files, [file](const std::string& name) { return MCPort::StrICmp(name, file) == 0; });
    };

    const auto none = [](const std::vector<std::string>& files, std::string_view part)
    {
        return std::ranges::none_of(files,
                                    [part](const std::string& name)
                                    {
                                        std::string upper = name;
                                        std::ranges::transform(upper, upper.begin(), [](unsigned char c)
                                                               { return static_cast<char>(std::toupper(c)); });
                                        return upper.contains(part);
                                    });
    };

    const std::vector<std::string> mission = MCMissionDataFiles("data\\savegame\\ARENA.MPK");

    for (const std::string_view file :
         {"data\\savegame\\ARENA.MPK", "data\\missions\\purchase.fit", "data\\missions\\MP0703.FIT",
          "data\\missions\\MP0703.ABL", "data\\missions\\MP7_3VAR.ABI", "data\\missions\\MP7_3MP.ABI",
          "data\\missions\\misconst.abi", "data\\terrain\\mp0703.FIT", "data\\terrain\\mp0703.dat",
          "data\\terrain\\mp0703.ELV", "data\\terrain\\mp0703.gmm", "data\\terrain\\mp0703.OBJ",
          "data\\terrain\\mp0703.bdg", "data\\terrain\\mp0703.pre"})
    {
        MCTest::Scope fileScope(file);
        CHECK(has(mission, file));
    }

    CHECK(none(mission, ".TGA"));
    const std::vector<std::string> shared = MCSharedDataFiles();

    for (const std::string_view file :
         {"data\\missions\\gamesys.fit", "data\\objects\\compbas.csv", "data\\objects\\OBJECT2.PAK",
          "data\\objects\\allcomp.fit", "data\\missions\\orders.abx", "data\\missions\\OConst.abi",
          "data\\missions\\warriors\\pbrain.abl", "data\\missions\\warriors\\UBInit.abi",
          "data\\missions\\profiles\\PM100100.fit", "data\\sprites\\cm.hsp", "data\\sprites\\cm.inf"})
    {
        MCTest::Scope fileScope(file);
        CHECK(has(shared, file));
    }

    for (const std::string_view part :
         {"DATA\\ART\\", "DATA\\SOUND\\", "DATA\\TILES\\", "DATA\\SPRITES\\LEGS", ".SHP", ".BAK"})
    {
        MCTest::Scope partScope(part);
        CHECK(none(shared, part));
    }

    CHECK(MCMissionDataHash("data\\savegame\\ARENA.MPK") != 0u);
    CHECK(MCMissionDataHash("data\\savegame\\ARENA.MPK") != MCMissionDataHash("data\\savegame\\FORT.MPK"));
}

namespace
{
    /// <summary>
    /// A mover whose control the test can watch (TakeOverMovers gives it the server's), with no pilot (one needs its
    /// unit in a mission to clear its orders).
    /// </summary>
    class ControlledMover : public FakeMover
    {
    public:
        int32_t SetControl(uint32_t controlType, uint32_t, int32_t) override
        {
            Controls(controlType);
            return 0;
        }

        std::shared_ptr<MCMechWarrior> GetPilot() override { return nullptr; }

        MCMock::Calls<uint32_t> Controls;
    };

    /// <summary>The control type of a unit the server runs (MCMover::SetControl's).</summary>
    constexpr uint32_t ServerControl = 2;

    /// <summary>Pumps <paramref name="machines"/>' session managers until <paramref name="done"/> (at most four seconds).</summary>
    bool ExchangeAmong(std::initializer_list<std::reference_wrapper<MCSessionManager>> machines,
                       const std::function<bool()>& done)
    {
        constexpr int32_t rounds = 800;
        constexpr uint32_t roundMs = 5;

        for (int32_t round = 0; round < rounds; round++)
        {
            for (MCSessionManager& machine : machines)
            {
                machine.ProcessMessages();
            }

            if (done())
            {
                return true;
            }

            SDL_Delay(roundMs);
        }

        return false;
    }

    /// <summary>Has <paramref name="joiner"/> join the session at <paramref name="address"/> that <paramref name="host"/> hosts.</summary>
    bool JoinRolling(MCSessionManager& joiner, MCSessionManager& host, std::string_view address, std::string_view name)
    {
        constexpr int32_t looks = 40;
        joiner.ConnectTcp(address);
        std::shared_ptr<MCFidpSession> found;

        for (int32_t look = 0; look < looks && found == nullptr; look++)
        {
            const auto sessions = joiner.GetSessions();
            found = sessions.has_value() && !sessions->empty() ? sessions->front() : nullptr;
            host.DirectPlay->Pump();
            SDL_Delay(5);
        }

        if (found == nullptr)
        {
            return false;
        }

        std::atomic<bool> stop = false;
        std::thread pumper(
            [&]
            {
                while (!stop)
                {
                    host.DirectPlay->Pump();
                    SDL_Delay(1);
                }
            });
        const int32_t joined = joiner.JoinSession(found->SessionDesc.guidInstance, name);
        stop = true;
        pumper.join();
        return joined == 0;
    }
}

/// <summary>
/// Port-only (Redux HD): the host's game gone mid-match (its machine off), the session rolls over to Ann's machine, the
/// earliest joined (SPEC-host-rollover.md), and Ann's game serves the match: it is the server, and every unit, which it
/// holds as the old server's updates left it, is its to run (the original's TakeOverMovers), and its updates to the
/// guests run on from then (OB-194); Cat's orders go to it through the session's new hub.
/// </summary>
TEST_CASE(
    "network: the host's game gone mid-match, the game its session rolls over to runs every unit and takes orders")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    MCSessionManager& ann = *game.SessionManager;
    constexpr std::string_view address = "127.0.0.1:28968";
    std::optional<MCSessionManager> bob(std::in_place, MultiPlayerAppGuid);
    bob->ConnectTcp(address);
    MCFidpSession hosted(MultiPlayerAppGuid);
    hosted.SetName("Rolling battle");
    REQUIRE_EQ(bob->HostSession(hosted, "BOB"), 0);
    MCSessionManager cat(MultiPlayerAppGuid);
    REQUIRE(JoinRolling(ann, *bob, address, "ANN"));
    REQUIRE(ExchangeAmong({*bob, ann}, [&] { return ann.HasPlayerNumber; }));
    REQUIRE(JoinRolling(cat, *bob, address, "CAT"));
    REQUIRE(ExchangeAmong({*bob, ann, cat},
                          [&] { return cat.HasPlayerNumber && ann.Players.size() == 3 && cat.Players.size() == 3; }));

    // In the match, BOB's game the server: Ann's game holds the units as the server's updates leave them.
    NumLanPlayers = 3;
    game.InMission = true;
    game.ServerID = bob->MyPlayerID;
    game.HostID = bob->MyPlayerID;
    const auto annsMech = std::make_shared<ControlledMover>();
    const auto catsMech = std::make_shared<ControlledMover>();
    game.AddToMoverRoster(annsMech);
    game.AddToMoverRoster(catsMech);
    std::vector<std::pair<uint32_t, uint16_t>> served;
    ann.ApplicationCallback = [&](MCFidpMessage& msg)
    {
        served.emplace_back(msg.FromID, static_cast<uint16_t>(msg.Type()));
        MultiPlayerApplicationCallback(msg);
    };

    // Ten minutes into the match (the scenario's clock, put back after).
    constexpr float tenMinutes = 600.0f;

    struct ClockScope
    {
        float Saved = ScenarioTime;
        ~ClockScope() { ScenarioTime = Saved; }
    } clock;

    ScenarioTime = tenMinutes;
    bob.reset();
    REQUIRE(ExchangeAmong({ann, cat}, [&] { return game.IsServer && cat.ServerID == ann.MyPlayerID; }));
    CHECK(ann.IsHost);
    CHECK_EQ(game.ServerID, ann.MyPlayerID);
    CHECK_EQ(game.HostID, ann.MyPlayerID);
    CHECK_CALLED_WITH(annsMech->Controls, ServerControl);
    CHECK_CALLED_WITH(catsMech->Controls, ServerControl);
    // Its updates run on from now, not from the match's start (one a frame until they caught up: OB-194).
    CHECK(game.NextMoverUpdateTime >= tenMinutes);
    CHECK(game.NextTurretUpdateTime >= tenMinutes);
    CHECK(game.NextWorldStateUpdateTime >= tenMinutes);

    // Cat's order (here for a unit no commander has: the game drops it after reading it) reaches the new server.
    MCMPPlayerOrderMessage order{};
    order.Header = GuaranteedHeader(MCMPMessageType::PlayerOrder);
    order.CheckInId = static_cast<int8_t>(cat.MyPlayer()->PlayerNumber);
    cat.SendMessageToServerGuaranteed(LinkupBytes(order));
    CHECK(ExchangeAmong({ann, cat},
                        [&]
                        {
                            return std::ranges::contains(
                                served, std::pair(cat.MyPlayerID, static_cast<uint16_t>(MCMPMessageType::PlayerOrder)));
                        }));
    NumLanPlayers = 1;
}

/// <summary>
/// Port-only (Redux HD): the host's game gone mid-match, the game its session rolls over to, its teammate's, is the
/// server, and hands the host's own units to a teammate still playing as it would any player's (network/MCMechHandover.h):
/// Ann's game takes BOB's mechs into Ann's roster as her own, and Cat's game (the other side) is told.
/// </summary>
TEST_CASE("network: the host's game gone mid-match, its mechs go to the teammate whose game takes the session over")
{
    MCTestContextScope scope;
    scope.Context().SetNet(std::make_unique<MCLoopbackTransport>());
    scope.Context().SetScenario(std::make_unique<MCScenario>());
    scope.Context().SetForces(std::make_unique<MCForces>(true));
    Forces().MakeCommanders(MaxLinkupPlayers);
    MCMultiPlayer& game = InstallGame(scope);
    REQUIRE_EQ(game.Start(), 0);
    MCSessionManager& ann = *game.SessionManager;
    constexpr std::string_view address = "127.0.0.1:28972";
    std::optional<MCSessionManager> bob(std::in_place, MultiPlayerAppGuid);
    bob->ConnectTcp(address);
    MCFidpSession hosted(MultiPlayerAppGuid);
    hosted.SetName("Rolling handover");
    REQUIRE_EQ(bob->HostSession(hosted, "BOB"), 0);
    MCSessionManager cat(MultiPlayerAppGuid);
    REQUIRE(JoinRolling(ann, *bob, address, "ANN"));
    REQUIRE(ExchangeAmong({*bob, ann}, [&] { return ann.HasPlayerNumber; }));
    REQUIRE(JoinRolling(cat, *bob, address, "CAT"));
    REQUIRE(ExchangeAmong({*bob, ann, cat},
                          [&] { return cat.HasPlayerNumber && ann.Players.size() == 3 && cat.Players.size() == 3; }));
    const int32_t bobs = bob->MyPlayer()->PlayerNumber;
    const int32_t anns = ann.MyPlayer()->PlayerNumber;
    const int32_t cats = cat.MyPlayer()->PlayerNumber;

    // BOB and Ann on one side, Cat on the other; BOB's game the server, Ann's holding the units as its updates left them.
    CommanderById(bobs)->SetTeam(InnerSphereTeam());
    CommanderById(anns)->SetTeam(InnerSphereTeam());
    CommanderById(cats)->SetTeam(ClanTeam());
    NumLanPlayers = 3;
    game.InMission = true;
    game.ServerID = bob->MyPlayerID;
    game.HostID = bob->MyPlayerID;
    game.CheckInId = anns;
    const auto annsMech = std::make_shared<ControlledMover>();
    annsMech->MCBaseObject::SetPartId(MCMover::FirstPartId);
    annsMech->SetCommanderId(anns);
    std::array<std::shared_ptr<ControlledMover>, 2> bobsMechs;

    for (int32_t i = 0; i < std::ssize(bobsMechs); i++)
    {
        bobsMechs[static_cast<size_t>(i)] = std::make_shared<ControlledMover>();
        bobsMechs[static_cast<size_t>(i)]->MCBaseObject::SetPartId(MCMover::FirstPartId + 1 + i);
        bobsMechs[static_cast<size_t>(i)]->SetCommanderId(bobs);
        game.AddToMoverRoster(bobsMechs[static_cast<size_t>(i)]);
        game.AddToPlayerMoverRoster(bobs, bobsMechs[static_cast<size_t>(i)]);
    }

    game.AddToMoverRoster(annsMech);
    game.AddToPlayerMoverRoster(anns, annsMech);
    game.AddToLocalMovers(annsMech);
    std::vector<std::pair<uint32_t, uint16_t>> catHeard;
    cat.ApplicationCallback = [&](MCFidpMessage& msg)
    { catHeard.emplace_back(msg.FromID, static_cast<uint16_t>(msg.Type())); };

    bob.reset();
    REQUIRE(ExchangeAmong({ann, cat}, [&] { return game.IsServer && cat.ServerID == ann.MyPlayerID; }));

    // BOB's units are Ann's now, after her own, and hers to order; his roster is empty; they keep their commander.
    CHECK(LockObject(game.PlayerMoverRoster[static_cast<size_t>(anns)][0]) == annsMech);
    CHECK(LockObject(game.PlayerMoverRoster[static_cast<size_t>(anns)][1]) == bobsMechs[0]);
    CHECK(LockObject(game.PlayerMoverRoster[static_cast<size_t>(anns)][2]) == bobsMechs[1]);
    CHECK(std::ranges::none_of(game.PlayerMoverRoster[static_cast<size_t>(bobs)],
                               [](const std::weak_ptr<MCMover>& slot) { return LockObject(slot) != nullptr; }));
    CHECK_EQ(bobsMechs[0]->NetPlayerId, 1);
    CHECK_EQ(bobsMechs[1]->NetPlayerId, 2);
    CHECK_EQ(game.NumLocalMovers, 3);
    CHECK_EQ(bobsMechs[0]->GetCommanderId(), bobs);

    // Cat's game hears the handover from the new server.
    CHECK(ExchangeAmong({ann, cat},
                        [&]
                        {
                            return std::ranges::contains(
                                catHeard, std::pair(ann.MyPlayerID, static_cast<uint16_t>(MCMPMessageType::Handover)));
                        }));
    NumLanPlayers = 1;
}

/// <summary>
/// Port-only (Redux HD): a match map's computer units (MCMatchFeature::ComputerUnits) are its mission's parts but the
/// player's stand-ins, with their pilots and groups, each side's under its computer commander past the players'; the
/// start file's blocks read back as the scenario's load reads them.
/// </summary>
TEST_CASE("network: a match map's computer units go into the start file under each side's computer commander")
{
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    // A stand-in, two Clan units of two mission commanders (one a long CommanderId), and an allied unit in no group.
    const auto part = [](int number, bool player, int team, std::string_view commander, int pilot, int x)
    {
        return std::format("[Part{}]\r\nul ObjectNumber = {}\r\nul ControlType = 2\r\nb PlayerPart = {}\r\n"
                           "ul ControlDataType = 1\r\nc MyIcon = 0\r\nc TeamID = {}\r\n{}\r\n"
                           "st ObjectProfile = \"PM20{}\"\r\nul Pilot = {}\r\nf PositionX = {}\r\nf PositionY = -40\r\n"
                           "f PositionZ = -1.0\r\nf Rotation = 90\r\nul Gesture = 2\r\nf Velocity = 0.0\r\n"
                           "l Active = 1\r\nl Exists = {}\r\n",
                           number, 14 + number, player ? "True" : "False", team, commander, number, pilot, x,
                           number == 3 ? 0 : 1);
    };

    std::string mission = "FITini\r\n[Warriors]\r\nul NumWarriors = 4\r\n";

    for (int warrior = 1; warrior <= 4; warrior++)
    {
        mission += std::format("[Warrior{}]\r\nst Profile = \"PMW0003{}\"\r\nst Brain = \"brain{}\"\r\n", warrior,
                               warrior, warrior);
    }

    mission += "[Parts]\r\nul NumParts = 4\r\n" + part(1, true, 0, "c CommanderID = 0", 4, 100) +
               part(2, false, 1, "c CommanderID = 1", 1, 200) + part(3, false, 1, "l CommanderId = 2", 3, 300) +
               part(4, false, 2, "c CommanderID = 0", 2, 400) +
               "[Commander0Group:0]\r\nl[12] Mates = 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\n"
               "[Commander1Group:0]\r\nl[12] Mates = 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\n"
               "[Commander2Group:0]\r\nl[12] Mates = 3, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\nFITend\r\n";
    files.AddFile("data\\missions\\computer.fit", mission);
    MCFitIniFile file;
    REQUIRE_EQ(file.Open("data\\missions\\computer.fit"), 0);
    const MCComputerUnits units = MCReadComputerUnits(file);

    // The stand-in left out; the rest in the mission's order, the allied unit on the Inner Sphere's side.
    REQUIRE_EQ(units.Units.size(), 3u);
    CHECK_EQ(units.Units[0].Part.ObjNumber, 16u);
    CHECK_EQ(units.Units[0].Side, 1);
    CHECK_EQ(units.Units[1].Part.CommanderId, 2);
    CHECK_EQ(units.Units[1].Part.Exists, 0);
    CHECK_EQ(units.Units[2].Side, 0);
    CHECK_EQ(units.Units[0].Brain, "brain1");
    CHECK_EQ(units.Units[2].Profile, "PMW00032");
    // Each unit in its first group; the two Clan commanders' groups both the Clans' computer commander's; the allied
    // unit in no group gets one of its own.
    const std::vector<std::vector<size_t>> clanGroups{{0}, {1}};
    const std::vector<std::vector<size_t>> innerSphereGroups{{2}};
    CHECK(units.Groups[1] == clanGroups);
    CHECK(units.Groups[0] == innerSphereGroups);

    // Written after five players' parts and eight pilots, as a guest writes it (net control); read back as the load does.
    const MCComputerUnitsText text = MCWriteComputerUnits(units, 6, 9, 3);
    CHECK(text.Groups.contains("[Commander7Group:1]\nl[12] Mates = 7, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n"));
    CHECK(text.Groups.contains("[Commander6Group:0]\nl[12] Mates = 8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n"));
    files.AddFile("data\\missions\\start.fit", "FITini\n" + text.Warriors + text.Parts + text.Groups + "FITend\n");
    MCFitIniFile start;
    REQUIRE_EQ(start.Open("data\\missions\\start.fit"), 0);

    for (int32_t number = 6; number <= 8; number++)
    {
        const MCPart& from = units.Units[static_cast<size_t>(number - 6)].Part;
        const MCPart read = ReadScenarioPart(start, number);
        CHECK_EQ(read.CommanderId, MCForces::ComputerCommander(units.Units[static_cast<size_t>(number - 6)].Side));
        CHECK_EQ(read.TeamId, units.Units[static_cast<size_t>(number - 6)].Side);
        CHECK_EQ(read.ControlType, 3u);
        CHECK_EQ(read.Pilot, static_cast<uint32_t>(number + 3));
        CHECK_EQ(read.ObjNumber, from.ObjNumber);
        CHECK_EQ(read.ProfileName, from.ProfileName);
        CHECK_EQ(read.Position, from.Position);
        CHECK_EQ(read.Rotation, from.Rotation);
        CHECK_EQ(read.Exists, from.Exists);
        CHECK_EQ(read.PaintScheme, -1);
        REQUIRE_EQ(start.SeekBlock(std::format("Warrior{}", read.Pilot)), 0);
        CHECK_EQ(start.Read<std::string>("Brain").value_or(""), units.Units[static_cast<size_t>(number - 6)].Brain);
    }

    // The computer commanders are past the players', and no player's.
    CHECK(!MCForces::IsPlayerCommander(MCForces::ComputerCommander(MCForces::InnerSphereId)));
    CHECK_EQ(MCForces::ComputerCommander(MCForces::ClanId), MCForces::MaxSidesCommanders - 1);
    // The map's word, and what a player sees of it in a line naming what a game lacks.
    CHECK_EQ(MCMatchNeedsOf("computerunits").Features, MCMatchFeature::ComputerUnits);
    CHECK_EQ(MCFeaturesShown(MCMatchFeature::ComputerUnits), std::string("UNITS"));
}

namespace
{
    /// <summary>
    /// A path brain's orders for pilot <paramref name="warrior"/> as the map editor writes them (UnitBrainWrite.cpp's
    /// PathBrain::write): the engage radius, run, the tactic and move and fire in cells 2, 9, 28 and 31; the path's two
    /// points, their count and the start time in statics.
    /// </summary>
    std::string EditorPathOrders(int32_t warrior)
    {
        return std::format("[Warrior{0}]\nl NumCells = 4\nl NumStaticVars = 3\n"
                           "\n[Warrior{0}Cell0]\nl Cell = 2\nl MemType = 1\nf Value = 300\n"
                           "\n[Warrior{0}Cell1]\nl Cell = 9\nl MemType = 0\nl Value = 1\n"
                           "\n[Warrior{0}Cell2]\nl Cell = 28\nl MemType = 0\nl Value = 4\n"
                           "\n[Warrior{0}Cell3]\nl Cell = 31\nl MemType = 0\nl Value = 1\n"
                           "\n[Warrior{0}Static0]\nl Type = 3\nst Name = \"Path1\"\nl NumValues = 4\n"
                           "f[4] Values = \n-1500,\n2250.5,\n-700,\n3100,\n"
                           "\n[Warrior{0}Static1]\nl Type = 0\nst Name = \"NumPoints\"\nl Value = 2\n"
                           "\n[Warrior{0}Static2]\nl Type = 0\nst Name = \"StartTime\"\nl Value = 30\n",
                           warrior);
    }

    /// <summary>The orders <see cref="EditorPathOrders"/> gives.</summary>
    const MCBrainParameters PathOrders{
        .Cells = {{.Cell = 2, .Value = 300.0f},
                  {.Cell = 9, .Value = 1},
                  {.Cell = 28, .Value = 4},
                  {.Cell = 31, .Value = 1}},
        .Statics = {{.Name = "Path1", .Value = std::vector<float>{-1500.0f, 2250.5f, -700.0f, 3100.0f}},
                    {.Name = "NumPoints", .Value = 2},
                    {.Name = "StartTime", .Value = 30}}};
}

/// <summary>
/// Port-only (Redux HD): a match map's computer units play their orders, each pilot's section of the brain parameter
/// file its mission names (the map editor's &lt;mission&gt;Params.fit), carried into the start file's own file under
/// the pilot's number there: none for a unit the mission gives none, nor for a player's stand-in. The orders' text reads
/// back as the mission's did, and a section that fails part way keeps what came before it, as the mission's load sets
/// it.
/// </summary>
TEST_CASE("network: a match map's computer units carry their orders into the start file, under their pilots' numbers")
{
    const RetailPaths paths;
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    // A stand-in (pilot 3, with orders of its own), a unit on a path (pilot 1) and one with no orders (pilot 2).
    const auto part = [](int number, bool player, int pilot)
    {
        return std::format("[Part{}]\r\nul ObjectNumber = {}\r\nul ControlType = 2\r\nb PlayerPart = {}\r\n"
                           "ul ControlDataType = 1\r\nc MyIcon = 0\r\nc TeamID = 1\r\nc CommanderID = 1\r\n"
                           "st ObjectProfile = \"PM20{}\"\r\nul Pilot = {}\r\nf PositionX = {}\r\nf PositionY = -40\r\n"
                           "f PositionZ = -1.0\r\nf Rotation = 90\r\nul Gesture = 2\r\nf Velocity = 0.0\r\n"
                           "l Active = 1\r\nl Exists = 1\r\n",
                           number, 14 + number, player ? "True" : "False", number, pilot, 100 * number);
    };

    std::string mission = "FITini\r\n[Warriors]\r\nul NumWarriors = 3\r\nuc CaptureChance = 0\r\nst BrainParameterFile "
                          "= \"ordersParams\"\r\n";

    for (int warrior = 1; warrior <= 3; warrior++)
    {
        mission += std::format("[Warrior{}]\r\nst Profile = \"PMW0003{}\"\r\nst Brain = \"{}\"\r\n", warrior, warrior,
                               warrior == 1 ? "DredPatrol01" : "DredAttack01");
    }

    mission += "[Parts]\r\nul NumParts = 3\r\n" + part(1, true, 3) + part(2, false, 1) + part(3, false, 2) +
               "[Commander1Group:0]\r\nl[12] Mates = 1, 2, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\nFITend\r\n";
    files.AddFile("data\\missions\\orders.fit", mission);
    files.AddFile("data\\missions\\warriors\\ordersParams.fit",
                  "FITini\n" + EditorPathOrders(1) + EditorPathOrders(3) + "FITend\n");
    MCFitIniFile file;
    REQUIRE_EQ(file.Open("data\\missions\\orders.fit"), 0);
    const MCComputerUnits units = MCReadComputerUnits(file);

    // The path's orders on its unit, as the editor wrote them; none on the unit the mission gives none.
    REQUIRE_EQ(units.Units.size(), 2u);
    REQUIRE(units.Units[0].Orders.has_value());
    CHECK(*units.Units[0].Orders == PathOrders);
    CHECK(!units.Units[1].Orders.has_value());

    // Written after eight players' parts and eleven pilots, as the server writes it: the path's unit flies pilot 12, its
    // orders are pilot 12's, and no other pilot has any (the mission's 1 and 3 are players' here).
    const MCComputerUnitsText text = MCWriteComputerUnits(units, 9, 12, 2);
    CHECK(text.Warriors.contains("[Warrior12]\nst Profile = \"PMW00031\"\nst Brain = \"DredPatrol01\"\n"));
    files.AddFile("data\\missions\\start.fit", "FITini\n" + text.Warriors + text.Parts + text.Groups + "FITend\n");
    files.AddFile("data\\missions\\warriors\\startParams.fit", "FITini\n" + text.Orders + "FITend\n");
    MCFitIniFile start;
    REQUIRE_EQ(start.Open("data\\missions\\start.fit"), 0);
    CHECK_EQ(ReadScenarioPart(start, 9).Pilot, 12u);
    MCFitIniFile orders;
    REQUIRE_EQ(orders.Open("data\\missions\\warriors\\startParams.fit"), 0);
    const MCBrainParametersRead carried = MCReadBrainParameters(orders, 12);
    CHECK_EQ(carried.Result, 0);
    CHECK(carried.Parameters == std::optional(PathOrders));

    for (const int32_t other : {1, 3, 13})
    {
        MCTest::Scope otherPilot(std::format("pilot {}", other));
        CHECK(!MCReadBrainParameters(orders, other).Parameters.has_value());
    }

    // Reals of every size read back, each array element within the reader's nine characters.
    const MCBrainParameters reals{
        .Statics = {{.Name = "Reals", .Value = std::vector<float>{1e8f, 1.5e-5f, -0.25f, -12345.6f}},
                    {.Name = "Big", .Value = 3.4e38f}}};
    const std::string realsText = MCBrainParametersText(reals, 4);
    CHECK(realsText.contains("\n1e8,\n1.5e-5,\n-0.25,\n-12345.6,\n"));
    files.AddFile("data\\missions\\warriors\\reals.fit", "FITini\n" + realsText + "FITend\n");
    MCFitIniFile realsFile;
    REQUIRE_EQ(realsFile.Open("data\\missions\\warriors\\reals.fit"), 0);
    CHECK(MCReadBrainParameters(realsFile, 4).Parameters == std::optional(reals));

    // A section that fails part way (a static of a type there is none of) keeps what came before it.
    files.AddFile("data\\missions\\warriors\\partway.fit",
                  "FITini\n[Warrior5]\nl NumCells = 1\nl NumStaticVars = 2\n\n[Warrior5Cell0]\nl Cell = 2\n"
                  "l MemType = 0\nl Value = 7\n\n[Warrior5Static0]\nl Type = 0\nst Name = \"A\"\nl Value = 1\n\n"
                  "[Warrior5Static1]\nl Type = 9\nst Name = \"B\"\nl Value = 2\n\nFITend\n");
    MCFitIniFile partway;
    REQUIRE_EQ(partway.Open("data\\missions\\warriors\\partway.fit"), 0);
    const MCBrainParametersRead failed = MCReadBrainParameters(partway, 5);
    constexpr int32_t UnknownStaticType = 0x29b;
    CHECK_EQ(failed.Result, UnknownStaticType);
    const MCBrainParameters before{.Cells = {{.Cell = 2, .Value = 7}}, .Statics = {{.Name = "A", .Value = 1}}};
    CHECK(failed.Parameters == std::optional(before));
}

/// <summary>
/// Port-only (Redux HD): a match map's pilots' orders, the brain parameter file its mission names, count in the room's
/// data check as the mission's own (the release's copy never holds a map's), so every game in the room plays the same
/// orders; a mission naming none adds nothing.
/// </summary>
TEST_CASE("network: a match map's pilots' orders count in its room's data check")
{
    const RetailPaths paths;
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    scope.Context().SetFastFiles(std::make_unique<MCFastFileSet>());
    const auto writeRoom = [](std::string_view path, std::string_view mission)
    {
        MCPacketFile room;
        REQUIRE_EQ(room.Create(path), 0);
        room.Reserve(1);
        const std::string settings = std::format("FITini\n[Multiplayer]\nst MissionName=\"{}\"\nFITend\n", mission);
        room.WritePacket(0, std::span(reinterpret_cast<const uint8_t*>(settings.data()), settings.size()),
                         MCPacketStorage::Raw);
        room.Close();
    };

    files.AddFile("data\\missions\\orders.fit",
                  "FITini\n[Script]\nst ScenarioScript = \"orders\"\n[Warriors]\n"
                  "ul NumWarriors = 1\nst BrainParameterFile = \"ordersParams\"\n\nFITend\n");
    files.AddFile("data\\missions\\plain.fit", "FITini\n[Script]\nst ScenarioScript = \"orders\"\n[Warriors]\n"
                                               "ul NumWarriors = 1\n\nFITend\n");
    files.AddFile("data\\missions\\orders.abl", "module orders;\n");
    files.AddFile("data\\missions\\warriors\\ordersParams.fit", "FITini\n" + EditorPathOrders(1) + "FITend\n");
    writeRoom("data\\savegame\\ORDERS.MPK", "orders");
    writeRoom("data\\savegame\\PLAIN.MPK", "plain");

    const std::vector<std::string> withOrders = MCMissionDataFiles("data\\savegame\\ORDERS.MPK");
    CHECK(std::ranges::contains(withOrders, std::string("data\\missions\\warriors\\ordersParams.fit")));
    const std::vector<std::string> plain = MCMissionDataFiles("data\\savegame\\PLAIN.MPK");
    CHECK((plain == std::vector<std::string>{"data\\missions\\orders.abl", "data\\missions\\plain.fit",
                                             "data\\savegame\\PLAIN.MPK"}));
}

/// <summary>
/// Port-only (Redux HD): a match map's units on the Renegades (MCMatchFeature::Renegades) are its mission's parts of
/// TeamId 3, a value 1998's files never use. They go into the start file on their team under their own commander, past
/// the two sides' computer commanders, their part ids under 4096; the map says so with its word, which an older game
/// names as the match's units.
/// </summary>
TEST_CASE("network: a match map's Renegades go into the start file on their team, under their commander")
{
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    // A stand-in, a Clan guard, two Renegades the mission groups under its commander 1 with the Clan one, and a
    // Renegade in no group.
    const auto part = [](int number, bool player, int team, int commander)
    {
        return std::format("[Part{}]\r\nul ObjectNumber = {}\r\nul ControlType = 2\r\nb PlayerPart = {}\r\n"
                           "ul ControlDataType = 2\r\nc MyIcon = 0\r\nc TeamID = {}\r\nc CommanderID = {}\r\n"
                           "st ObjectProfile = \"PM20710{}\"\r\nul Pilot = {}\r\nf PositionX = {}\r\n"
                           "f PositionY = -40\r\nf PositionZ = -1.0\r\nf Rotation = 90\r\nul Gesture = 2\r\n"
                           "f Velocity = 0.0\r\nl Active = 1\r\nl Exists = 1\r\n",
                           number, 50 + number, player ? "True" : "False", team, commander, number, number,
                           100 * number);
    };

    std::string mission = "FITini\r\n[Warriors]\r\nul NumWarriors = 5\r\n";

    for (int warrior = 1; warrior <= 5; warrior++)
    {
        mission +=
            std::format("[Warrior{}]\r\nst Profile = \"PMW0002{}\"\r\nst Brain = \"m0506nw\"\r\n", warrior, warrior);
    }

    mission += "[Parts]\r\nul NumParts = 5\r\n" + part(1, true, 0, 0) + part(2, false, 1, 1) + part(3, false, 3, 1) +
               part(4, false, 3, 1) + part(5, false, 3, 1) +
               "[Commander1Group:0]\r\nl[12] Mates = 3, 2, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0\r\nFITend\r\n";
    files.AddFile("data\\missions\\renegades.fit", mission);
    MCFitIniFile file;
    REQUIRE_EQ(file.Open("data\\missions\\renegades.fit"), 0);
    const MCComputerUnits units = MCReadComputerUnits(file);

    // The Renegades on their side, the mission's group split by side, the loose one in a group of its own.
    constexpr int32_t RenegadesSide = 2;
    REQUIRE_EQ(units.Units.size(), 4u);
    CHECK_EQ(units.Units[0].Side, MCForces::ClanId);
    CHECK_EQ(units.Units[1].Side, RenegadesSide);
    CHECK_EQ(units.Units[1].Part.Alignment, MCRenegadesAlignment);
    const std::vector<std::vector<size_t>> renegadesGroups{{1, 2}, {3}};
    const std::vector<std::vector<size_t>> clanGroups{{0}};
    CHECK(units.Groups[RenegadesSide] == renegadesGroups);
    CHECK(units.Groups[MCForces::ClanId] == clanGroups);
    CHECK(units.Groups[MCForces::InnerSphereId].empty());

    // Written after two players' parts, as the server writes it (its brains), and read back as the load does.
    const MCComputerUnitsText text = MCWriteComputerUnits(units, 3, 3, 2);
    CHECK(text.Groups.contains("[Commander8Group:0]\nl[12] Mates = 4, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n"));
    CHECK(text.Groups.contains("[Commander8Group:1]\nl[12] Mates = 6, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n"));
    CHECK(text.Groups.contains("[Commander7Group:0]\nl[12] Mates = 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n"));
    files.AddFile("data\\missions\\start.fit", "FITini\n" + text.Warriors + text.Parts + text.Groups + "FITend\n");
    MCFitIniFile start;
    REQUIRE_EQ(start.Open("data\\missions\\start.fit"), 0);

    for (int32_t number = 4; number <= 6; number++)
    {
        const MCPart read = ReadScenarioPart(start, number);
        CHECK_EQ(read.TeamId, MCForces::RenegadesId);
        CHECK_EQ(read.Alignment, MCRenegadesAlignment);
        CHECK_EQ(read.CommanderId, MCForces::RenegadesCommander);
        CHECK_EQ(read.ControlType, 2u);
    }

    CHECK_EQ(ReadScenarioPart(start, 3).CommanderId, MCForces::ComputerCommander(MCForces::ClanId));
    // Their commander is the last a match makes, no player's, and its 32 groups' part ids stay under 4096.
    CHECK_EQ(MCForces::ComputerCommander(MCForces::RenegadesId), MCForces::RenegadesCommander);
    CHECK_EQ(MCForces::RenegadesCommander, MCForces::MaxCommanders - 1);
    CHECK(!MCForces::IsPlayerCommander(MCForces::RenegadesCommander));
    constexpr int32_t FirstPartId = 0x200;
    constexpr int32_t PartIdsPerCommander = 0x180;
    CHECK(FirstPartId + MCForces::MaxCommanders * PartIdsPerCommander <= MCMover::EndPartId);
    // The map's word, and what an older game shows of it: the match's units.
    CHECK_EQ(MCMatchNeedsOf("ComputerUnits renegades").Features,
             MCMatchFeature::ComputerUnits | MCMatchFeature::Renegades);
    CHECK_EQ(MCFeaturesShown(MCMatchFeature::Renegades), std::string("UNITS"));
    CHECK((MCMatchFeature::Supported & MCMatchFeature::Renegades) != 0);
}

/// <summary>
/// Port-only (Redux HD): a match map's third side (SPEC-editor.md, "The third side") takes its name and whom it fights
/// from its mission's [Teams] block: Renegades and both teams' enemy where it says nothing; alongside Team 1 (the Inner
/// Sphere's side) or Team 2 (the Clans'), any case, only in a match whose map needs AlliedSide, a word an older game
/// names as the match's units.
/// </summary>
TEST_CASE("network: a match map's third side takes its name and whom it fights from its mission")
{
    MCTestContextScope scope;
    MCMemoryFileSource& files = scope.Context().SetFiles(std::make_unique<MCMemoryFileSource>());
    const auto read = [&files](std::string_view teams, bool allied)
    {
        files.AddFile("data\\missions\\third.fit",
                      std::format("FITini\r\n[Teams]\r\nb AlliedTeam = False\r\n{}\r\n[Artillery]\r\n"
                                  "l NumLargeStrikes = 0\r\nFITend\r\n",
                                  teams));
        MCFitIniFile file;
        REQUIRE_EQ(file.Open("data\\missions\\third.fit"), 0);
        REQUIRE_EQ(file.SeekBlock("Teams"), 0);
        return MCReadThirdSide(file, allied);
    };

    // Nothing said: the Renegades, both teams' enemy.
    const MCThirdSide renegades = read("", true);
    CHECK_EQ(renegades.Name, std::string(MCRenegadesName));
    CHECK(!renegades.Ally.has_value());
    CHECK_EQ(renegades.Alignment(), MCRenegadesAlignment);

    // Named by the map, alongside Team 1 or Team 2, on its side.
    const MCThirdSide guard = read("st ThirdSide = \"Star League Guard\"\r\nst ThirdSideAlly = \"Team 1\"", true);
    CHECK_EQ(guard.Name, std::string("Star League Guard"));
    CHECK(guard.Ally == std::optional<int32_t>(MCForces::InnerSphereId));
    CHECK_EQ(guard.Alignment(), 1);
    const MCThirdSide pirates = read("st ThirdSide = \"Pirates\"\r\nst ThirdSideAlly = \" team 2 \"", true);
    CHECK_EQ(pirates.Name, std::string("Pirates"));
    CHECK(pirates.Ally == std::optional<int32_t>(MCForces::ClanId));
    CHECK_EQ(pirates.Alignment(), -1);

    // In a match whose map doesn't need AlliedSide, both teams' enemy, as an older game plays it; its name stays.
    const MCThirdSide unallied = read("st ThirdSide = \"Pirates\"\r\nst ThirdSideAlly = \"Team 2\"", false);
    CHECK_EQ(unallied.Name, std::string("Pirates"));
    CHECK(!unallied.Ally.has_value());
    CHECK_EQ(unallied.Alignment(), MCRenegadesAlignment);
    // There, whatever the key says: older games ignore it.
    CHECK(!read("st ThirdSideAlly = \"Team 3\"", false).Ally.has_value());

    // An empty name is the Renegades'.
    CHECK_EQ(read("st ThirdSide = \"\"", true).Name, std::string(MCRenegadesName));

    // ThirdSideAlly's words, and no others.
    CHECK(MCThirdSideAllyOf("TEAM 1") == std::optional<int32_t>(0));
    CHECK(MCThirdSideAllyOf("\tTeam 2") == std::optional<int32_t>(1));
    CHECK(!MCThirdSideAllyOf("Team 3").has_value());
    CHECK(!MCThirdSideAllyOf("Team").has_value());
    CHECK(!MCThirdSideAllyOf("  ").has_value());

    // The map's word, and what an older game shows of it: the match's units, in a line naming what a game lacks.
    CHECK_EQ(MCMatchNeedsOf("ComputerUnits Renegades alliedside").Features,
             MCMatchFeature::ComputerUnits | MCMatchFeature::Renegades | MCMatchFeature::AlliedSide);
    CHECK_EQ(MCFeaturesShown(MCMatchFeature::AlliedSide), std::string("UNITS"));
    CHECK_EQ(MCFeaturesShown(MCMatchFeature::ManyTurrets | MCMatchFeature::AlliedSide),
             std::string("TURRETS AND UNITS"));
    CHECK((MCMatchFeature::Supported & MCMatchFeature::AlliedSide) != 0);
}
