#include "stdafx.h"
#include "MCTest.h"
#include "MCMissionModules.h"
#include "MCScratchFolder.h"
#include "MCTestGuest.h"
#include "MCTwoGames.h"
#include "RemadeScreens.h"
#include "TestGame.h"
#include "abl/MCAblCompiler.h"
#include "abl/MCAblCoopLedger.h"
#include "abl/MCAblEffects.h"
#include "abl/MCAblRuntime.h"
#include "abl/MCAblSymbolTable.h"
#include "lib/MCFitIniFile.h"
#include "linkup/MCFidpGroup.h"
#include "linkup/MCSessionManager.h"
#include "logistics/MCCampaignMenu.h"
#include "logistics/MCCoopRoom.h"
#include "logistics/MCDeploy.h"
#include "logistics/MCMatchMaps.h"
#include "logistics/MCRoomScreen.h"
#include "main/MCGameContext.h"
#include "main/MCGamePaths.h"
#include "mission/MCCoopIds.h"
#include "mission/MCMission.h"
#include "mission/MCScenario.h"
#include "network/MCCoopDrift.h"
#include "network/MCCoopMessages.h"
#include "network/MCMatchFeatures.h"
#include "network/MCMultiPlayer.h"
#include "network/MCMultiPlayerMessages.h"
#include "object/MCArtillery.h"
#include "object/MCCommander.h"
#include "object/MCForces.h"
#include "object/MCMover.h"
#include "object/MCMoverGroup.h"
#include "object/MCObjectSystem.h"
#include "platform/MCFileSystem.h"

// Port-only (Redux HD; the workspace's SPEC-coop.md): co-op campaigns, two or three players against a campaign
// mission's own forces, the mission script on the host's game alone.

namespace
{
    /// <summary>The two campaigns' master files: 1998's campaign and the expansion's.</summary>
    constexpr std::array<std::string_view, 2> CampaignMasters = {"mechcmdr1", "xmechcmdr1"};

    /// <summary>The missions the two campaigns play: 1998's 30 and the expansion's 12.</summary>
    constexpr size_t CampaignMissions = 42;

    /// <summary>
    /// The missions <paramref name="master"/>'s campaign plays, in order: its scenarios up to its LastScenario (those
    /// after it are never played).
    /// </summary>
    std::vector<std::string> CampaignScenarios(std::string_view master)
    {
        MCFitIniFile file;
        REQUIRE_EQ(file.Open(std::format("data\\missions\\{}.fit", master)), NO_ERR);
        const std::expected<MCMissionLists, int32_t> lists = MCMission::ReadMissionLists(file, true, false);
        REQUIRE(lists.has_value());
        REQUIRE(lists->LastScenario.has_value());
        const size_t played = std::min(lists->Scenarios.size(), size_t{*lists->LastScenario} + 1);
        return {lists->Scenarios.begin(), lists->Scenarios.begin() + static_cast<ptrdiff_t>(played)};
    }

    /// <summary>The names of <paramref name="keys"/>, between commas.</summary>
    std::string RoutineNames(std::span<const MCAblRoutineKey> keys)
    {
        std::string names;

        for (const MCAblRoutineKey key : keys)
        {
            names += std::format("{}{}", names.empty() ? "" : ", ", MCAblRoutineName(key));
        }

        return names;
    }
}

TEST_CASE("co-op: the ledger sorts the script routines, each effect with what carries it")
{
    int32_t sorted = 0;

    for (int32_t i = 0; i < static_cast<int32_t>(MCAblRoutineKey::Count); i++)
    {
        const auto key = static_cast<MCAblRoutineKey>(i);
        const MCCoopLedgerEntry entry = MCCoopLedger(key);
        MCTest::Scope routine(std::format("routine {} ({})", i, MCAblRoutineName(key)));

        // An effect names what takes it to the guests; a read carries nothing.
        if (entry.Sort == MCCoopSort::Effect)
        {
            CHECK(entry.Carrier != MCCoopCarrier::None);
        }

        if (entry.Sort == MCCoopSort::Read || entry.Sort == MCCoopSort::Unsorted)
        {
            CHECK_EQ(entry.Carrier, MCCoopCarrier::None);
        }

        // Only a routine a script can name is sorted.
        if (entry.Sort != MCCoopSort::Unsorted)
        {
            CHECK(!MCAblRoutineName(key).empty());
            sorted++;
        }
    }

    // The objectives, the music, Betty and the sides go in co-op's own effects; a script's strike in 1998's chunk.
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::SetObjectiveStatus),
             (MCCoopLedgerEntry{MCCoopSort::Effect, MCCoopCarrier::CoopEffect}));
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::CallStrikeEx),
             (MCCoopLedgerEntry{MCCoopSort::Effect, MCCoopCarrier::ArtilleryChunk}));
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::CheckObjectiveStatus), (MCCoopLedgerEntry{MCCoopSort::Read}));
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::Random), (MCCoopLedgerEntry{MCCoopSort::Host}));
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::OrderPowerDown),
             (MCCoopLedgerEntry{MCCoopSort::Host, MCCoopCarrier::UnitUpdates}));
    CHECK_EQ(MCCoopLedger(MCAblRoutineKey::Count), MCCoopLedgerEntry{});
    CHECK(sorted > 150);

    // The unsorted among a script's calls, each once.
    const std::array called = {MCAblRoutineKey::GetTime, MCAblRoutineKey::SetTonnage, MCAblRoutineKey::Repair,
                               MCAblRoutineKey::SetTonnage, MCAblRoutineKey::SetObjectiveStatus};
    CHECK_EQ(MCCoopUnsortedRoutines(called),
             (std::vector<MCAblRoutineKey>{MCAblRoutineKey::SetTonnage, MCAblRoutineKey::Repair}));
}

/// <summary>
/// The effects co-op's host sends in its own message (MCAblEffects) are those of the routines the ledger sends so, each
/// carrying the numbers its routine acts on.
/// </summary>
TEST_CASE("co-op: the script's effects made apart are the routines the ledger sends in co-op's own message")
{
    for (int32_t i = 0; i < static_cast<int32_t>(MCAblRoutineKey::Count); i++)
    {
        const auto key = static_cast<MCAblRoutineKey>(i);
        MCTest::Scope routine(std::format("routine {} ({})", i, MCAblRoutineName(key)));
        CHECK_EQ(MCAblEffects::Shape(key).has_value(), MCCoopLedger(key).Carrier == MCCoopCarrier::CoopEffect);
    }

    // An objective's status: the objective and the status; its place, three reals.
    CHECK(MCAblEffects::WellFormed({.Routine = MCAblRoutineKey::SetObjectiveStatus, .Integers = {2, 1}}));
    CHECK(!MCAblEffects::WellFormed({.Routine = MCAblRoutineKey::SetObjectiveStatus, .Integers = {2}}));
    CHECK(MCAblEffects::WellFormed(
        {.Routine = MCAblRoutineKey::SetObjectivePos, .Integers = {0}, .Reals = {10.0f, 20.0f, 0.0f}}));
    CHECK(!MCAblEffects::WellFormed({.Routine = MCAblRoutineKey::SetObjectivePos,
                                     .Integers = {0},
                                     .Reals = {std::numeric_limits<float>::quiet_NaN(), 20.0f, 0.0f}}));
    CHECK(!MCAblEffects::WellFormed({.Routine = MCAblRoutineKey::GetTime}));
}

/// <summary>
/// The players' strikes in a co-op mission are one pool every player's commander shows: a strike by one spends the kind
/// from each, and none is called once it is gone. Mission 1-1's two commanders stand in for two players' (commander 1 is
/// a co-op guest's).
/// </summary>
TEST_CASE_ISOLATED("game: a co-op player's strike spends its kind from every player's count, none past the pool's end")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartMission(1));
    constexpr int32_t PlayerMechPart = 0x200;
    constexpr int32_t SmallStrike = 0;
    constexpr int32_t NominalTime = -1;
    constexpr int32_t Pool = 2;
    const std::shared_ptr<MCMover> mech = GetMoverFromPartId(PlayerMechPart);
    REQUIRE(mech != nullptr);
    const std::shared_ptr<MCCommander> host = CommanderById(0);
    const std::shared_ptr<MCCommander> guest = CommanderById(1);
    REQUIRE(host != nullptr);
    REQUIRE(guest != nullptr);
    const auto strikesInWorld = []
    {
        return std::ranges::count_if(ObjectList()->DefaultList(), [](const std::shared_ptr<MCBaseObject>& object)
                                     { return object->ObjectClass == MCObjectClass::Artillery; });
    };

    for (const std::shared_ptr<MCCommander>& player : {host, guest})
    {
        player->SetNumSmallStrikes(Pool);
        player->SetNumLargeStrikes(1);
    }

    MCSetMatchFeaturesInForce(MCMatchFeature::Coop);
    CallArtillery(guest->GetId(), SmallStrike, mech->GetPosition(), NominalTime, 0);
    CHECK_EQ(host->NumSmallStrikes, Pool - 1);
    CHECK_EQ(guest->NumSmallStrikes, Pool - 1);
    CHECK_EQ(host->NumLargeStrikes, 1);
    CallArtillery(host->GetId(), SmallStrike, mech->GetPosition(), NominalTime, 0);
    CHECK_EQ(host->NumSmallStrikes, 0);
    CHECK_EQ(guest->NumSmallStrikes, 0);

    // The pool's end: no strike.
    const auto before = strikesInWorld();
    CallArtillery(guest->GetId(), SmallStrike, mech->GetPosition(), NominalTime, 0);
    CHECK_EQ(strikesInWorld(), before);

    // Outside co-op a commander's strikes are its own.
    MCSetMatchFeaturesInForce(0);
    host->SetNumSmallStrikes(1);
    guest->SetNumSmallStrikes(1);
    CallArtillery(host->GetId(), SmallStrike, mech->GetPosition(), NominalTime, 0);
    CHECK_EQ(host->NumSmallStrikes, 0);
    CHECK_EQ(guest->NumSmallStrikes, 1);
}

/// <summary>
/// The effects message takes a host's effects to its guests whole and in order, in as many messages as they need, none
/// longer than a message carries; a short, padded or unknown one is refused whole.
/// </summary>
TEST_CASE("co-op: the effects message carries the host's effects in order, and a malformed one is refused")
{
    // One of each routine's, then enough reveals for a second message.
    constexpr int32_t Reveals = 40;
    std::vector<MCAblEffect> effects;

    for (int32_t i = 0; i < static_cast<int32_t>(MCAblRoutineKey::Count); i++)
    {
        const auto key = static_cast<MCAblRoutineKey>(i);

        if (const std::optional<MCAblEffectShape> shape = MCAblEffects::Shape(key); shape.has_value())
        {
            MCAblEffect effect{.Routine = key};

            for (int32_t n = 0; n < shape->Integers; n++)
            {
                effect.Integers.push_back(i * 100 - n);
            }

            for (int32_t n = 0; n < shape->Reals; n++)
            {
                effect.Reals.push_back(static_cast<float>(i) + 0.25f * static_cast<float>(n));
            }

            effects.push_back(std::move(effect));
        }
    }

    for (int32_t i = 0; i < Reveals; i++)
    {
        effects.push_back({.Routine = MCAblRoutineKey::SetRevealed,
                           .Integers = {i % 2},
                           .Reals = {250.0f, static_cast<float>(i), -static_cast<float>(i)}});
    }

    const std::vector<std::vector<uint8_t>> messages = MCCoopEffectsMessages(effects);
    REQUIRE(messages.size() >= 2);
    std::vector<MCAblEffect> received;

    for (const std::vector<uint8_t>& message : messages)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(MCMPMessageType::CoopEffects));
        const std::optional<std::vector<MCAblEffect>> read = MCReadCoopEffects(message);
        REQUIRE(read.has_value());
        received.insert(received.end(), read->begin(), read->end());
    }

    CHECK(received == effects);
    CHECK(MCCoopEffectsMessages({}).empty());

    // A message cut short, one with a byte past its effects, one counting an effect it hasn't: refused.
    const std::vector<uint8_t>& first = messages.front();
    CHECK(!MCReadCoopEffects(std::span(first).first(first.size() - 1)).has_value());
    std::vector<uint8_t> padded = first;
    padded.push_back(0);
    CHECK(!MCReadCoopEffects(padded).has_value());
    std::vector<uint8_t> overcounted = first;
    // The count follows the header, low byte first.
    overcounted[sizeof(MCFIGuaranteedMessageHeader)]++;
    CHECK(!MCReadCoopEffects(overcounted).has_value());

    // A routine whose effect isn't made apart (a read), and a real that isn't a number: refused.
    std::vector<uint8_t> unknown =
        MCCoopEffectsMessages(std::vector<MCAblEffect>{{.Routine = MCAblRoutineKey::StopMusic}}).front();
    REQUIRE_EQ(unknown.size(), sizeof(MCMPCoopEffectsMessage) + sizeof(uint16_t));
    const auto getTime = static_cast<uint16_t>(MCAblRoutineKey::GetTime);
    std::memcpy(unknown.data() + sizeof(MCMPCoopEffectsMessage), &getTime, sizeof(getTime));
    CHECK(!MCReadCoopEffects(unknown).has_value());
    std::vector<uint8_t> notANumber =
        MCCoopEffectsMessages(
            std::vector<MCAblEffect>{{.Routine = MCAblRoutineKey::SetTrainSpeed, .Integers = {7}, .Reals = {1.0f}}})
            .front();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(notANumber.data() + notANumber.size() - sizeof(float), &nan, sizeof(nan));
    CHECK(!MCReadCoopEffects(notANumber).has_value());
}

TEST_CASE("co-op: a mission's messages name it in their header, its type and flags kept")
{
    const uint16_t effects = GuaranteedHeader(MCMPMessageType::CoopEffects);

    for (uint16_t mission = 0; mission <= MCCoopMissionBits; mission++)
    {
        const uint16_t tagged = MCCoopTagged(effects, mission);
        CHECK_EQ(MCCoopMissionOf(tagged), mission);
        CHECK_EQ(tagged & FIMSG_TYPE_MASK, static_cast<uint16_t>(MCMPMessageType::CoopEffects));
        CHECK_EQ(tagged & FIMSG_GUARANTEED, FIMSG_GUARANTEED);
        // Tagged again, it names the new mission alone.
        CHECK_EQ(MCCoopTagged(tagged, 0), effects);
    }

    // Counted round: the mission after the last a header holds is the first.
    CHECK_EQ(MCCoopMissionOf(MCCoopTagged(effects, MCCoopMissionBits + 1)), 0);
    CHECK(MCCoopInMission(MCMPMessageType::CoopEffects));
    CHECK(MCCoopInMission(MCMPMessageType::CoopDigest));
    CHECK(MCCoopInMission(MCMPMessageType::MoverUpdate));
    CHECK(MCCoopInMission(MCMPMessageType::PlayerOrder));
    CHECK(MCCoopInMission(MCMPMessageType::EndScenario));
    CHECK(!MCCoopInMission(MCMPMessageType::StartScenario));
    CHECK(!MCCoopInMission(MCMPMessageType::Chat));
    CHECK(!MCCoopInMission(MCMPMessageType::PlayerCheckIn));
}

namespace
{
    /// <summary>A unit's state as a mech's would be (8 body locations, 11 armor), told apart by <paramref name="n"/>.</summary>
    MCCoopUnitState MechState(uint16_t n)
    {
        constexpr size_t BodyLocations = 8;
        constexpr size_t ArmorLocations = 11;
        MCCoopUnitState state{.Index = n,
                              .Status = static_cast<MCCoopStatus>(n % 4),
                              .Exists = 1,
                              .Awake = static_cast<uint8_t>(n % 2),
                              .Alignment = n % 3,
                              .PilotStatus = n % 5};

        for (size_t i = 0; i < BodyLocations; i++)
        {
            state.DamageStates.push_back(static_cast<uint8_t>((n + i) % 3));
            state.Internal.push_back(static_cast<float>(n + i) * 0.25f);
        }

        for (size_t i = 0; i < ArmorLocations; i++)
        {
            state.Armor.push_back(static_cast<float>(n * 2 + i) * 0.25f);
        }

        return state;
    }
}

TEST_CASE("co-op: the digest, drift and resend messages carry what they say, and a malformed one is refused")
{
    // Enough units for each kind to take more than one message.
    constexpr uint16_t Units = 300;
    constexpr uint64_t Objectives = 0x0123456789abcdefull;
    std::vector<uint32_t> digests;
    std::vector<MCCoopUnitState> states;
    MCCoopDriftReport report{.Objectives = true};

    for (uint16_t i = 0; i < Units; i++)
    {
        states.push_back(MechState(i));
        digests.push_back(MCCoopUnitDigest(states.back()));
        report.Units.push_back(i);
    }

    // A unit's digest is its state's, wherever it is in the roster, and any change shows.
    MCCoopUnitState moved = states[1];
    moved.Index = 7;
    CHECK_EQ(MCCoopUnitDigest(moved), digests[1]);
    MCCoopUnitState hit = states[1];
    hit.Armor[3] -= 0.25f;
    CHECK(MCCoopUnitDigest(hit) != digests[1]);
    MCCoopUnitState turned = states[1];
    turned.Alignment++;
    CHECK(MCCoopUnitDigest(turned) != digests[1]);
    const std::array<uint32_t, 2> statuses{1, 0};
    const std::array<uint32_t, 2> kinds{1, 1};
    const std::array<uint32_t, 2> met{1, 1};
    CHECK(MCCoopObjectivesDigest(statuses, kinds) != MCCoopObjectivesDigest(met, kinds));

    const std::vector<std::vector<uint8_t>> digestMessages = MCCoopDigestMessages(Objectives, digests);
    REQUIRE(digestMessages.size() >= 2);
    std::vector<uint32_t> digestsRead;

    for (const std::vector<uint8_t>& message : digestMessages)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), PlainHeader(MCMPMessageType::CoopDigest));
        const std::optional<MCCoopDigest> read = MCReadCoopDigest(message);
        REQUIRE(read.has_value());
        CHECK_EQ(read->Objectives, Objectives);
        CHECK_EQ(read->First, digestsRead.size());
        digestsRead.insert(digestsRead.end(), read->Units.begin(), read->Units.end());
    }

    CHECK(digestsRead == digests);
    // No units: one message, the objectives' alone.
    REQUIRE_EQ(MCCoopDigestMessages(Objectives, {}).size(), 1);
    CHECK(MCReadCoopDigest(MCCoopDigestMessages(Objectives, {}).front())->Units.empty());

    const std::vector<std::vector<uint8_t>> driftMessages = MCCoopDriftMessages(report);
    REQUIRE(driftMessages.size() >= 2);
    MCCoopDriftReport reportRead;

    for (const std::vector<uint8_t>& message : driftMessages)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(MCMPMessageType::CoopDrift));
        const std::optional<MCCoopDriftReport> read = MCReadCoopDrift(message);
        REQUIRE(read.has_value());
        // The objectives ride the first message alone.
        CHECK_EQ(read->Objectives, &message == &driftMessages.front());
        reportRead.Objectives = reportRead.Objectives || read->Objectives;
        reportRead.Units.insert(reportRead.Units.end(), read->Units.begin(), read->Units.end());
    }

    CHECK(reportRead == report);

    const std::vector<std::vector<uint8_t>> unitMessages = MCCoopUnitMessages(states);
    REQUIRE(unitMessages.size() >= 2);
    std::vector<MCCoopUnitState> statesRead;

    for (const std::vector<uint8_t>& message : unitMessages)
    {
        CHECK(message.size() <= MCMultiPlayer::MaxWireMessage);
        CHECK_EQ(LinkupHeaderOf(message), GuaranteedHeader(MCMPMessageType::CoopUnits));
        const std::optional<std::vector<MCCoopUnitState>> read = MCReadCoopUnits(message);
        REQUIRE(read.has_value());
        statesRead.insert(statesRead.end(), read->begin(), read->end());
    }

    CHECK(statesRead == states);

    // Each kind cut short, or with a byte past what it counts: refused.
    for (const std::vector<uint8_t>* message : {&digestMessages.front(), &driftMessages.front(), &unitMessages.front()})
    {
        const std::span<const uint8_t> whole(*message);
        std::vector<uint8_t> padded = *message;
        padded.push_back(0);
        const auto type = static_cast<MCMPMessageType>(LinkupHeaderOf(whole) & FIMSG_TYPE_MASK);
        const auto readable = [type](std::span<const uint8_t> bytes)
        {
            switch (type)
            {
                case MCMPMessageType::CoopDigest:
                    return MCReadCoopDigest(bytes).has_value();
                case MCMPMessageType::CoopDrift:
                    return MCReadCoopDrift(bytes).has_value();
                default:
                    return MCReadCoopUnits(bytes).has_value();
            }
        };

        CHECK(readable(whole));
        CHECK(!readable(whole.first(whole.size() - 1)));
        CHECK(!readable(padded));
        CHECK(!readable(whole.first(sizeof(MCFIMessageHeader))));
    }

    // A unit's state with a status past the last, more locations than a unit has, or armor that isn't a number.
    const std::vector<uint8_t> one = MCCoopUnitMessages(std::span(states).first(1)).front();
    const size_t statusAt = sizeof(MCMPCoopUnitsMessage) + sizeof(uint16_t);
    std::vector<uint8_t> badStatus = one;
    badStatus[statusAt] = static_cast<uint8_t>(MCCoopStatus::Destroyed) + 1;
    CHECK(!MCReadCoopUnits(badStatus).has_value());
    // Past the index, status, presence, wakefulness, side and pilot's status: the body's count.
    const size_t bodyAt = statusAt + sizeof(MCCoopStatus) + 2 * sizeof(uint8_t) + 2 * sizeof(int32_t);
    std::vector<uint8_t> tooMany = one;
    tooMany[bodyAt] = static_cast<uint8_t>(MCCoopMaxLocations + 1);
    CHECK(!MCReadCoopUnits(tooMany).has_value());
    std::vector<uint8_t> notANumber = one;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    std::memcpy(notANumber.data() + notANumber.size() - sizeof(float), &nan, sizeof(nan));
    CHECK(!MCReadCoopUnits(notANumber).has_value());
}

/// <summary>
/// Every routine the two campaigns' 42 missions call (their scripts, the libraries they load and their units' brains, as
/// the scenario compiles them) is sorted in co-op's ledger: a read, an effect sent to the guests, or the host's alone.
/// A mission calling one not sorted couldn't be played in co-op; this lists them.
/// </summary>
TEST_CASE("game: every routine the campaigns' missions' scripts call is sorted in co-op's ledger")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    MCTestGame::OpenFastFiles();
    MCTestContextScope scope;
    std::vector<std::string> missions;

    for (const std::string_view master : CampaignMasters)
    {
        std::ranges::copy(CampaignScenarios(master), std::back_inserter(missions));
    }

    CHECK_EQ(missions.size(), CampaignMissions);
    std::set<MCAblRoutineKey> everyCall;

    for (const std::string& mission : missions)
    {
        MCTest::Scope entry(mission);
        const std::optional<MCMissionModules> loaded =
            MCReadMissionModules(MCLowerPath(std::format("data\\missions\\{}.fit", mission)));
        REQUIRE(loaded.has_value());
        AblInit();
        std::vector<MCAblRoutineKey> called;

        for (const std::string& library : loaded->Libraries)
        {
            REQUIRE_EQ(AblLoadLibrary(library), 0);
        }

        // The libraries' calls, as the runtime registered them.
        for (int32_t handle = 0; handle < AblRuntime()->ModuleCount(); handle++)
        {
            std::ranges::copy(AblRuntime()->Module(handle).RoutinesCalled, std::back_inserter(called));
        }

        for (const std::string& module : loaded->Modules)
        {
            MCTest::Scope moduleEntry(module);
            auto compiled = MCAblCompiler::Compile(module, {});
            REQUIRE(compiled.has_value());
            std::ranges::copy(compiled->RoutinesCalled, std::back_inserter(called));
        }

        const std::vector<MCAblRoutineKey> unsorted = MCCoopUnsortedRoutines(called);

        if (!unsorted.empty())
        {
            FAIL_CHECK(std::format("not sorted for co-op: {}", RoutineNames(unsorted)));
        }

        everyCall.insert(called.begin(), called.end());
        AblClose();
    }

    // Each campaign mission's script sets its objectives and reads its timers.
    CHECK(everyCall.contains(MCAblRoutineKey::SetObjectiveStatus));
    CHECK(everyCall.contains(MCAblRoutineKey::CheckTimer));
    std::cout << std::format("  {} missions, {} routines called\n", missions.size(), everyCall.size());
}

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "The mission's start file"): a co-op mission's units under the
/// match's commanders, the mission's numbers for them both ways. The mission's enemy is the Clans' computer commander's,
/// its allies the Inner Sphere's, its player the host's; the guests' commanders are numbers no mission has, so every
/// number comes back to the same unit. Outside co-op nothing changes.
/// </summary>
TEST_CASE("co-op: a mission's unit numbers name its units under co-op's commanders, both ways")
{
    // Mission 1-1's Uller, its enemy's first unit (commander 1's group 0), is the Clans' computer commander's (7).
    constexpr int32_t Uller = 0x380;
    CHECK_EQ(MCCoopIds::GamePart(Uller), 0xc80);
    CHECK_EQ(MCCoopIds::MissionPart(0xc80), Uller);
    CHECK_EQ(MCCoopIds::GameCommander(1), MCForces::ComputerCommander(MCForces::ClanId));
    CHECK_EQ(MCCoopIds::GameCommander(2), MCForces::ComputerCommander(MCForces::InnerSphereId));
    CHECK_EQ(MCCoopIds::GameCommander(0), 0);
    // The player's units and every number past the movers' (a building's, a group's, the script's own -1) as they are.
    CHECK_EQ(MCCoopIds::GamePart(0x200), 0x200);
    CHECK_EQ(MCCoopIds::GamePart(-1), -1);
    CHECK_EQ(MCCoopIds::GamePart(500), 500);
    CHECK_EQ(MCCoopIds::GamePart(0x1008), 0x1008);

    // Every unit number and commander comes back to itself.
    for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; partId++)
    {
        CHECK_EQ(MCCoopIds::MissionPart(MCCoopIds::GamePart(partId)), partId);
    }

    for (int32_t commander = 0; commander < MCCoopIds::Commanders; commander++)
    {
        CHECK_EQ(MCCoopIds::MissionCommander(MCCoopIds::GameCommander(commander)), commander);
    }

    // A guest's units (commanders 1 and 2) are no mission unit's: the mission's numbers past its own commanders.
    CHECK_EQ(MCCoopIds::MissionCommander(1), 3);
    CHECK_EQ(MCCoopIds::MissionCommander(2), 4);

    // Outside co-op, a script's numbers are the game's.
    MCSetMatchFeaturesInForce(0);
    CHECK_EQ(MCCoopIds::FromScript(Uller), Uller);
    CHECK_EQ(MCCoopIds::ToScript(0xc80), 0xc80);
    MCSetMatchFeaturesInForce(MCMatchFeature::Coop);
    CHECK_EQ(MCCoopIds::FromScript(Uller), 0xc80);
    CHECK_EQ(MCCoopIds::CommanderToScript(7), 1);
    MCSetMatchFeaturesInForce(0);
}

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "The room and the door"): a co-op room's packet names its campaign
/// mission and needs co-op of every game; CHOOSE MAP doesn't list it, and a packet's name says which mission it plays.
/// </summary>
TEST_CASE_ISOLATED("game: a co-op room's packet names its campaign mission and needs co-op, unlisted in CHOOSE MAP")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    REQUIRE(MCTestGame::StartLogistics());
    CHECK_EQ(MCCoopRoom::PacketName("mis0101"), std::string("COOP_MIS0101"));
    CHECK(MCCoopRoom::MissionOf("data\\savegame\\COOP_MIS0101.mpk") == std::optional<std::string>("mis0101"));
    CHECK(MCCoopRoom::MissionOf("COOP_MIS0101") == std::optional<std::string>("mis0101"));
    CHECK(!MCCoopRoom::MissionOf("ARENA").has_value());
    CHECK(!MCCoopRoom::MissionOf("COOP_").has_value());
    REQUIRE(MCCoopRoom::Write("mis0101"));
    const std::optional<MCMatchMap> map = MCReadMatchMap(MCCoopRoom::PacketName("mis0101"));
    REQUIRE(map.has_value());
    CHECK_EQ(map->Needs.Features, MCCoopNeeds);
    CHECK_EQ(map->MapFile, std::string("M0101"));
    CHECK(!map->Listed);
    // Written again as it is, it is left alone; its text names the mission.
    CHECK(MCCoopRoom::Write("mis0101"));
    const std::optional<std::string> text = MCCoopRoom::PacketText("mis0101");
    REQUIRE(text.has_value());
    CHECK(text->contains("st MissionName = \"mis0101\""));
    CHECK(!MCCoopRoom::PacketText("nosuchmission").has_value());
    CHECK(MCFileSystem::RemoveFile(GamePath(SavePath, MCCoopRoom::PacketName("mis0101"), MCMatchMapExtension)));
}

namespace
{
    /// <summary>The co-op load test's options: the guest's role (the folder the two games share) and its port.</summary>
    constexpr std::string_view CoopGuestFolderOption = "coop-guest-folder";
    constexpr std::string_view CoopPort = "29055";
    constexpr std::string_view CoopHostName = "BOB";
    constexpr std::string_view CoopGuestName = "ANN";
    constexpr std::string_view CoopGameName = "Co-op";
    /// <summary>The campaign's first mission, which the co-op tests play.</summary>
    constexpr std::string_view CoopMission = "mis0101";
    constexpr size_t CoopPlayers = 2;
    /// <summary>The files the two games signal by: the host's room is open; its test has ended; the guest's units.</summary>
    constexpr std::string_view CoopHostingSignal = "hosting";
    constexpr std::string_view CoopHostEndedSignal = "host-ended";
    constexpr std::string_view CoopGuestUnitsFile = "guest-units";
    /// <summary>The 'Mechs each co-op player fields: 1-1's 85 tons shared by two.</summary>
    constexpr size_t CoopMechs = 1;

    /// <summary>
    /// The mission's own units by its numbers, with their commanders: every mate of its enemy's and allies' groups
    /// (MCScenario::LoadGroups' numbering).
    /// </summary>
    std::map<int32_t, int32_t> MissionComputerParts(std::string_view mission)
    {
        constexpr int32_t CommanderParts = 0x180;
        MCFitIniFile file;
        REQUIRE_EQ(file.Open(GamePath(MissionPath, mission, ".fit")), NO_ERR);
        std::map<int32_t, int32_t> parts;

        for (const int32_t commander : {1, 2})
        {
            for (int32_t group = 0; file.SeekBlock(std::format("Commander{}Group:{}", commander, group)) == 0; group++)
            {
                std::array<int32_t, MCMoverGroup::MaxMovers> mates{};
                REQUIRE(file.ReadArray<int32_t>("Mates", mates).has_value());

                for (int32_t place = 0; place < MCMoverGroup::MaxMovers; place++)
                {
                    if (mates[static_cast<size_t>(place)] > 0)
                    {
                        parts[MCMover::FirstPartId + commander * CommanderParts + group * MCMoverGroup::MaxMovers +
                              place] = commander;
                    }
                }
            }
        }

        return parts;
    }

    /// <summary>The movers this game has: a line each, its part id and commander.</summary>
    std::string UnitsSeen()
    {
        std::string seen;

        for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; partId++)
        {
            if (const std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId); mover != nullptr)
            {
                seen += std::format("{} {}\n", partId, mover->GetCommanderId());
            }
        }

        return seen;
    }

    /// <summary>The briefing, each player's 'Mechs bought and dropped, and the mission's load.</summary>
    void IntoTheCoopMission()
    {
        MCTwoGames::PlayTo("the co-op briefing", [] { return MCCampaignMenu::Shown(); });
        MCCampaignScreen& screen = MCRemadeTest::CampaignScreen(MCCampaignScreen::MCTab::Briefing);
        MCRemadeTest::FieldMechs(screen, CoopMechs);
        screen.ChooseTab(MCCampaignScreen::MCTab::Briefing);
        MCTwoGames::PacedFrame();

        for (const std::shared_ptr<MCLogPart>& unit : MCDeploy::ReadyUnits())
        {
            CHECK(MCDeploy::Lift(*unit) == MCDeploy::MCRefusal::None);
            CHECK(MCDeploy::Send(*unit, std::nullopt) == MCDeploy::MCRefusal::None);
        }

        MCTwoGames::PacedFrame();
        REQUIRE(MCDeploy::CanBegin());
        screen.PressBegin();
        MCTwoGames::PlayTo("the co-op mission",
                           [] { return MultiPlayer()->InMission && Scenario() != nullptr && !Scenario()->StartingUp; });
        CHECK(MCTestGuest::DialogText().empty());
    }

    /// <summary>
    /// The mission as co-op loads it: its own units under the computer commanders, each where the mission's number
    /// finds it; each player's units under its commander, at passable places, the guest's lance beside the mission's one
    /// zone.
    /// </summary>
    void CheckCoopLoaded()
    {
        CHECK(MCCoopIds::InForce());
        const std::map<int32_t, int32_t> missionParts = MissionComputerParts(CoopMission);
        REQUIRE(!missionParts.empty());

        for (const auto& [partId, commander] : missionParts)
        {
            MCTest::Scope part(std::format("the mission's unit {}", partId));
            const std::shared_ptr<MCMover> mover = GetMoverFromPartId(MCCoopIds::FromScript(partId));
            REQUIRE(mover != nullptr);
            CHECK_EQ(mover->GetCommanderId(), MCCoopIds::GameCommander(commander));
        }

        for (int32_t player = 0; player < static_cast<int32_t>(CoopPlayers); player++)
        {
            MCTest::Scope commander(std::format("player commander {}", player));
            size_t units = 0;

            for (int32_t partId = MCMover::FirstPartId; partId < MCMover::EndPartId; partId++)
            {
                const std::shared_ptr<MCMover> mover = GetMoverFromPartId(partId);

                if (mover == nullptr || mover->GetCommanderId() != player)
                {
                    continue;
                }

                units++;
                const auto [row, col] = MCTestGame::CellAt(mover->GetPosition());
                CHECK(MCTestGame::CellPassable(row, col));
                std::cout << std::format("  player {}'s unit {} at ({:.0f}, {:.0f})\n", player, partId,
                                         mover->GetPosition().X, mover->GetPosition().Y);
            }

            CHECK_EQ(units, CoopMechs);
        }
    }

    /// <summary>The guest's game: joins the host's co-op room, loads the mission, and says the units it has.</summary>
    void PlayCoopAsGuest(const std::filesystem::path& folder)
    {
        MCTwoGames::HostEnded = folder / CoopHostEndedSignal;
        REQUIRE(MCTestGame::StartLogistics());
        MCTestGuest::OpenLan();
        MCTwoGames::PlayTo("the host's room",
                           [&folder] { return std::filesystem::exists(folder / CoopHostingSignal); });
        MCTestGuest::JoinFromLan(CoopPort, CoopGuestName);
        IntoTheCoopMission();
        CheckCoopLoaded();
        MCTwoGames::Say(folder / CoopGuestUnitsFile, UnitsSeen());
    }
}

/// <summary>
/// Port-only (Redux HD; the workspace's SPEC-coop.md, "The mission's start file"): two games play the campaign's first
/// mission in co-op, the guest's this test in its role: the host's co-op room on the loopback, the mission's packet and
/// data checked on both, each player's 'Mech bought and dropped from its share of the mission's weight, and the load.
/// On both, the mission's own units are the computer commanders', each where its script's number finds it, and each
/// player's 'Mech is its own commander's at a passable place: the host's at the mission's drop zone, the guest's beside
/// it; both games have the same units under the same commanders.
/// </summary>
TEST_CASE_ISOLATED(
    "game: two games load a campaign mission in co-op, the mission's units under the computer commanders")
{
    if (!MCTestGame::Available())
    {
        return;
    }

    if (const auto folder = MCTest::Option(CoopGuestFolderOption); folder.has_value())
    {
        PlayCoopAsGuest(MCFileSystem::FromUtf8(*folder));
        return;
    }

    MCScratchFolder folder("mc_tests_coop", CoopPort);
    // Before this game opens its sockets, which the peer would hold too.
    MCTestGuest::PeerProcess ann(CoopGuestName,
                                 {{std::string(CoopGuestFolderOption), MCFileSystem::ToUtf8(folder.Path())}});
    // Says this game's test is over when it ends, so a test that fails doesn't leave ANN's game waiting for it.
    struct MCHostEnd
    {
        std::filesystem::path Signal;
        ~MCHostEnd() { std::ofstream(Signal).put('1'); }
    } const ended{folder.Path() / CoopHostEndedSignal};
    REQUIRE(MCTestGame::StartLogistics());
    MCTestGuest::OpenLan();
    MCTestGuest::HostFromLan(std::format("127.0.0.1:{}", CoopPort), CoopHostName, CoopGameName, CoopPlayers);
    MCTwoGames::PlayTo("the room", MCTestGuest::InRoom);
    std::ofstream(folder.Path() / CoopHostingSignal).put('1');

    MCTwoGames::PlayTo("the guest",
                       [&ann] { return MCTestGuest::PlayerNamed(CoopGuestName) != nullptr || ann.Ended(); });
    REQUIRE(MCTestGuest::PlayerNamed(CoopGuestName) != nullptr);
    const uint32_t guest = MCTestGuest::PlayerNamed(CoopGuestName)->Id;
    MCSessionManager& manager = *MultiPlayer()->SessionManager;
    MCTwoGames::PlayTo("the guest in the room",
                       [&]
                       {
                           const std::shared_ptr<MCFidpGroup> everyone =
                               manager.GetGroup(MultiPlayer()->AllPlayerGroupID);
                           return MCTestGuest::RoomShowsReady(guest) && everyone != nullptr &&
                                  std::ranges::contains(everyone->Players, guest);
                       });

    // Both players on one side; the campaign mission's co-op room, its packet and data the same on both.
    MCRoomModel& room = GlobalLog()->Room;
    room.Assign(manager.MyPlayerID, 1, 0);
    room.Assign(guest, 1, 1);
    REQUIRE(room.ChooseCoopMission(CoopMission));
    MCTwoGames::PlayTo("the mission's data check",
                       [&room] { return room.CanStart && MCTestGuest::DialogText().empty(); });
    CHECK_EQ(MultiPlayer()->RoomNeeds.Features, MCCoopNeeds);
    const MCGuiHandle<MCRoomScreen> screen = RoomScreen();
    REQUIRE(screen);
    MCTwoGames::PlayTo("BEGIN PLANNING", [&screen] { return screen->Seen().CanBegin; });
    screen->PressBegin();

    IntoTheCoopMission();
    CheckCoopLoaded();
    const std::filesystem::path guestUnits = folder.Path() / CoopGuestUnitsFile;
    MCTwoGames::PlayTo("the guest's units", [&guestUnits] { return std::filesystem::exists(guestUnits); });
    std::ifstream theirs(guestUnits);
    CHECK_EQ(std::string(std::istreambuf_iterator<char>(theirs), {}), UnitsSeen());
    CHECK(ann.Passed());
}
