#include "stdafx.h"
#include "abl/MCAblCoopLedger.h"

namespace
{
    using Key = MCAblRoutineKey;

    /// <summary>
    /// Reads: the world, the mission's state (objectives, its clock), the running unit and its pilot, the script's own
    /// values and selections. The host's game, which decides the world, reads its own; nothing changes for a guest.
    /// </summary>
    constexpr Key Reads[] = {Key::Return,
                             Key::Concat,
                             Key::Abs,
                             Key::Round,
                             Key::Sqrt,
                             Key::Trunc,
                             Key::GetModuleHandle,
                             Key::GetModuleName,
                             Key::GetMode,
                             Key::GetAction,
                             Key::GetPhase,
                             Key::GetId,
                             Key::GetTime,
                             Key::GetTimeLeft,
                             Key::GetWarriorStatus,
                             Key::SelectUnit,
                             Key::SelectWarrior,
                             Key::SelectObject,
                             Key::GetContacts,
                             Key::GetEnemyCount,
                             Key::SelectContact,
                             Key::GetContactId,
                             Key::IsContact,
                             Key::GetContactStatus,
                             Key::GetContactRelativePosition,
                             Key::GetGuardObjective,
                             Key::GetGuardPoint,
                             Key::GetGuardRadii,
                             Key::GetGuardDistanceTo,
                             Key::GetTarget,
                             Key::GetWeaponsReady,
                             Key::GetWeaponsLocked,
                             Key::GetWeaponsInRange,
                             Key::GetWeaponShots,
                             Key::GetWeaponRanges,
                             Key::GetObjectPosition,
                             Key::GetIntegerMemory,
                             Key::GetRealMemory,
                             Key::GetAlarmTriggers,
                             Key::GetChallenger,
                             Key::GetFireRanges,
                             Key::GetAttackers,
                             Key::GetAttackerInfo,
                             Key::GetTimeWithoutOrders,
                             Key::HasMoveGoal,
                             Key::HasMovePath,
                             Key::TimeToImpact,
                             Key::GetVisualRange,
                             Key::GetUnitMates,
                             Key::GetTacOrder,
                             Key::GetLastTacOrder,
                             Key::FileExists,
                             Key::DistanceToObject,
                             Key::DistanceToPosition,
                             Key::ObjectExists,
                             Key::ObjectStatus,
                             Key::ObjectVisible,
                             Key::ObjectClass,
                             Key::ObjectSide,
                             Key::ObjectCommander,
                             Key::CheckTimer,
                             Key::CheckObjectiveTimer,
                             Key::CheckObjectiveStatus,
                             Key::CheckObjectiveType,
                             Key::ObjectInWithdrawal,
                             Key::ObjectTypeId,
                             Key::GetTerrainObjectPartId,
                             Key::GetVehiclePartId,
                             Key::GetWeaponAmmo,
                             Key::ObjectStatusCount,
                             Key::InArea,
                             Key::GetRelativePositionToPoint,
                             Key::GetRelativePositionToObject,
                             Key::GetSensorsWorking,
                             Key::GetCurrentBRValue,
                             Key::GetArmorPts,
                             Key::GetMaxArmor,
                             Key::GetPilotId,
                             Key::GetObjectActive,
                             Key::GetObjectDmgPts,
                             Key::GetObjectMaxDmg,
                             Key::GetObjectDamage,
                             Key::GetGlobalValue,
                             Key::IsCaptured,
                             Key::IsCapturable,
                             Key::WasEverCapturable,
                             Key::IsGateOpen,
                             Key::GetUnitStatus,
                             Key::GetFixed,
                             Key::GetRepairState,
                             Key::IsTeamTargeting,
                             Key::GetMessage,
                             Key::GetHomeTeam,
                             Key::GetStrikes,
                             Key::IsServer};

    /// <summary>
    /// The host's alone, nothing for a guest: the script's own timers (7-14, never shown), values, loop limit and log,
    /// its dice (a strike's random points among them), a script's fatal end, and its brains' own state.
    /// </summary>
    constexpr Key HostAlone[] = {Key::Print,
                                 Key::Random,
                                 Key::SetMaxLoops,
                                 Key::Fatal,
                                 Key::Assert,
                                 Key::SetModuleName,
                                 Key::SetTimer,
                                 Key::EndTimer,
                                 Key::SetGlobalValue,
                                 Key::SetIntegerMemory,
                                 Key::SetRealMemory,
                                 Key::SetMode,
                                 Key::SetAction,
                                 Key::SetPhase,
                                 Key::SetUpdateTime,
                                 Key::SetGuardObjective,
                                 Key::SetGuardPoint,
                                 Key::SetGuardRadii,
                                 Key::SetChallenger,
                                 Key::StartFieldScan,
                                 Key::StartEnemyScan,
                                 Key::StartFriendlyScan,
                                 Key::StartVehicleScan,
                                 Key::SortWeapons};

    /// <summary>
    /// The host's alone, reaching the guests by the match's unit updates: the orders, targets and moves of the units
    /// the host's game runs, as it runs every unit of a match (the elementals' carriers' too: every campaign mission
    /// loads a library that orders a carrier to deploy its elementals).
    /// </summary>
    constexpr Key HostByUnitUpdates[] = {Key::SetTarget,
                                         Key::SetMoveGoal,
                                         Key::StartMovePath,
                                         Key::FireWeapon,
                                         Key::SetOrderMode,
                                         Key::OrderWait,
                                         Key::OrderMoveTo,
                                         Key::OrderMoveToObject,
                                         Key::OrderMoveToContact,
                                         Key::OrderTraversePath,
                                         Key::OrderPatrolPath,
                                         Key::OrderPowerUp,
                                         Key::OrderPowerDown,
                                         Key::OrderAttackObject,
                                         Key::OrderAttackContact,
                                         Key::AttackThreat,
                                         Key::AttackClosestTarget,
                                         Key::AttackPerOrders,
                                         Key::OrderWithdraw,
                                         Key::Retreat,
                                         Key::OpenFire,
                                         Key::FireUponEnemyFireOnly,
                                         Key::SetAttackRadius,
                                         Key::OrderTest,
                                         Key::OrderRefit,
                                         Key::OrderLoadElementals,
                                         Key::OrderDeployElementals};

    /// <summary>
    /// The host's alone, reaching the guests by 1998's radio lines: a pilot's radio switched on or off decides whether
    /// the host's game sends its lines.
    /// </summary>
    constexpr Key HostByRadioLines[] = {Key::SetRadio};

    /// <summary>Effects 1998's own messages already take from the server to every game.</summary>
    struct MCCarried
    {
        Key Routine;
        MCCoopCarrier Carrier;
    };

    constexpr MCCarried CarriedEffects[] = {
        // A hit the server applies (HandleWeaponHit's multiplayer half) goes out as a weapon hit.
        {Key::SetObjectDamage, MCCoopCarrier::WeaponHits},
        // A strike from the server: the artillery chunk.
        {Key::CallStrike, MCCoopCarrier::ArtilleryChunk},
        {Key::CallStrikeEx, MCCoopCarrier::ArtilleryChunk},
        // A pilot's line, sent by the server when the script asks it to propagate.
        {Key::PlaySpeech, MCCoopCarrier::RadioLines},
        // The script's message to every game's handleMessage.
        {Key::SendMessage, MCCoopCarrier::ScriptMessageChunk}};

    /// <summary>
    /// Effects co-op's own message takes: the objectives' status, kind, timers and markers; music, sound effects, Betty
    /// and videos; sides, capturability and captures; contacts, units switched on and off and made; reveals; salvage
    /// stocked and marked; gates, animations, building names and trains.
    /// </summary>
    constexpr Key CoopEffects[] = {
        Key::SetObjectiveTimer, Key::SetObjectiveStatus, Key::SetObjectiveType, Key::PlayDigitalMusic,
        Key::StopMusic,         Key::PlaySoundEffect,    Key::PlayVideo,        Key::PlayBetty,
        Key::ObjectChangeSides, Key::SetCaptured,        Key::SetCaptureable,   Key::SetPotentialContact,
        Key::SetObjectActive,   Key::ObjectCreate,       Key::SetRevealed,      Key::SetSalvage,
        Key::SetSalvageStatus,  Key::SetObjectivePos,    Key::LockGateOpen,     Key::LockGateClosed,
        Key::ReleaseGateLock,   Key::SetAnimation,       Key::SetBuildingName,  Key::SetTrainSpeed};

    constexpr auto Ledger = []
    {
        std::array<MCCoopLedgerEntry, static_cast<size_t>(Key::Count)> table{};
        auto put = [&table](Key key, MCCoopSort sort, MCCoopCarrier carrier)
        {
            MCCoopLedgerEntry& entry = table[static_cast<size_t>(key)];

            // A routine sorted twice is a mistake in the lists above (made a compile error by the constexpr).
            if (entry.Sort != MCCoopSort::Unsorted)
            {
                throw "a routine sorted twice";
            }

            entry = {.Sort = sort, .Carrier = carrier};
        };

        for (const Key key : Reads)
        {
            put(key, MCCoopSort::Read, MCCoopCarrier::None);
        }

        for (const Key key : HostAlone)
        {
            put(key, MCCoopSort::Host, MCCoopCarrier::None);
        }

        for (const Key key : HostByUnitUpdates)
        {
            put(key, MCCoopSort::Host, MCCoopCarrier::UnitUpdates);
        }

        for (const Key key : HostByRadioLines)
        {
            put(key, MCCoopSort::Host, MCCoopCarrier::RadioLines);
        }

        for (const MCCarried& carried : CarriedEffects)
        {
            put(carried.Routine, MCCoopSort::Effect, carried.Carrier);
        }

        for (const Key key : CoopEffects)
        {
            put(key, MCCoopSort::Effect, MCCoopCarrier::CoopEffect);
        }

        return table;
    }();
}

auto MCCoopLedger(MCAblRoutineKey key) -> MCCoopLedgerEntry
{
    const auto index = static_cast<size_t>(key);
    return index < Ledger.size() ? Ledger[index] : MCCoopLedgerEntry{};
}

auto MCCoopUnsortedRoutines(std::span<const MCAblRoutineKey> called) -> std::vector<MCAblRoutineKey>
{
    std::vector<MCAblRoutineKey> unsorted;

    for (const MCAblRoutineKey key : called)
    {
        if (MCCoopLedger(key).Sort == MCCoopSort::Unsorted && !std::ranges::contains(unsorted, key))
        {
            unsorted.push_back(key);
        }
    }

    return unsorted;
}
