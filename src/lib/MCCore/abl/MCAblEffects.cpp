#include "stdafx.h"
#include "abl/MCAblEffects.h"
#include "abl/MCAblCoopLedger.h"
#include "abl/MCAblRoutineList.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCFatal.h"
#include "main/MCGameStrings.h"
#include "mission/MCCoopIds.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "object/MCBuilding.h"
#include "object/MCForces.h"
#include "object/MCGate.h"
#include "object/MCGroundVehicle.h"
#include "object/MCMover.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectSystem.h"
#include "object/MCTrain.h"
#include "object/MCTrainCar.h"
#include "object/MCTreeBuilding.h"
#include "object/MCTurret.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCVfxBuildingAppearance.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace
{
    using Key = MCAblRoutineKey;

    /// <summary>A routine whose effect is made here, and the numbers it carries.</summary>
    struct MCShapedRoutine
    {
        Key Routine;
        MCAblEffectShape Shape;
    };

    constexpr MCShapedRoutine Shapes[] = {{Key::SetObjectiveTimer, {.Integers = 1, .Reals = 1}}, // objective; seconds
                                          {Key::SetObjectiveStatus, {.Integers = 2}},            // objective, status
                                          {Key::SetObjectiveType, {.Integers = 2}},              // objective, kind
                                          {Key::SetObjectivePos, {.Integers = 1, .Reals = 3}},   // objective; x, y, z
                                          {Key::PlayDigitalMusic, {.Integers = 1}},              // music
                                          {Key::StopMusic, {}},                                  //
                                          {Key::PlaySoundEffect, {.Integers = 1}},               // sound
                                          {Key::PlayVideo, {.Integers = 1}},                     // video
                                          {Key::PlayBetty, {.Integers = 1}},                     // Betty's line
                                          {Key::ObjectChangeSides, {.Integers = 2}},             // object, alignment
                                          {Key::SetCaptured, {.Integers = 1}},                   // object
                                          {Key::SetCaptureable, {.Integers = 2}},                // object, capturable
                                          {Key::SetPotentialContact, {.Integers = 2}}, // object or group, contact kind
                                          {Key::SetObjectActive, {.Integers = 2}},     // object or group, active
                                          {Key::ObjectCreate, {.Integers = 1}},        // the mission's part
                                          {Key::SetRevealed, {.Integers = 1, .Reals = 3}},    // team; radius, x, y
                                          {Key::SetSalvage, {.Integers = 3}},                 // object, item, count
                                          {Key::SetSalvageStatus, {.Integers = 2}},           // object, status
                                          {Key::LockGateOpen, {.Integers = 1}},               // gate
                                          {Key::LockGateClosed, {.Integers = 1}},             // gate
                                          {Key::ReleaseGateLock, {.Integers = 1}},            // gate
                                          {Key::SetAnimation, {.Integers = 3}},               // object, state, substate
                                          {Key::SetBuildingName, {.Integers = 2}},            // building, string
                                          {Key::SetTrainSpeed, {.Integers = 1, .Reals = 1}}}; // train car; speed

    /// <summary>An objective timer's seconds as the GUI's timers count them.</summary>
    constexpr float MillisecondsASecond = 1000.0f;

    /// <summary>The effects a co-op host's game has made and not yet sent.</summary>
    std::vector<MCAblEffect> Kept;

    /// <summary>Whether this game keeps the effects it makes for guests: a co-op mission's host's, its script's own.</summary>
    bool KeepsEffects()
    {
        return MCCoopIds::InForce() && MultiPlayer() != nullptr && MultiPlayer()->IsServer != 0;
    }

    /// <summary>The object the script names <paramref name="partId"/> (ScriptObject).</summary>
    std::shared_ptr<MCGameObject> GameObject(int32_t partId)
    {
        return std::static_pointer_cast<MCGameObject>(ScriptObject(partId));
    }

    int32_t ChangeSides(int32_t partId, int32_t alignment)
    {
        if (const std::shared_ptr<MCGameObject> object = GameObject(partId);
            object != nullptr && object->GetObjectType() != nullptr)
        {
            object->SetAlignment(alignment);
        }

        return 0;
    }

    int32_t SetCaptured(int32_t partId)
    {
        if (const std::shared_ptr<MCGameObject> object = GameObject(partId); object != nullptr)
        {
            object->SetCaptured();
        }

        return 0;
    }

    int32_t SetCaptureable(int32_t partId, int32_t given)
    {
        const int32_t captureable = given == 1 ? 1 : 0;
        const std::shared_ptr<MCGameObject> object = GameObject(partId);

        if (object == nullptr)
        {
            return 0;
        }

        if (MultiPlayer())
        {
            object->ClearCaptured();
        }

        switch (object->ObjectClass)
        {
            case MCObjectClass::GroundVehicle:
                static_cast<MCGroundVehicle&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::Building:
                static_cast<MCBuilding&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::TreeBuilding:
                static_cast<MCTreeBuilding&>(*object).Captureable = captureable;
                break;
            case MCObjectClass::Turret:
                // Original behaviour (OB-044): a turret's flag goes where tree buildings keep theirs, +0x110,
                // which is the turret's lastFireTime.
                static_cast<MCTurret&>(*object).LastFireTime = std::bit_cast<float>(captureable);
                break;
            default:
                break;
        }

        return 0;
    }

    int32_t SetPotentialContact(int32_t partId, int32_t contactType)
    {
        if (IsGroupId(partId))
        {
            for (const std::shared_ptr<MCMover>& mover : GetGroupMovers(partId))
            {
                mover->SetPotentialContact(contactType);
            }
        }
        else if (const std::shared_ptr<MCGameObject> object = GameObject(partId); object != nullptr)
        {
            object->SetPotentialContact(contactType);
        }

        // Original behaviour: the contact type is left on the stack as the result.
        return contactType;
    }

    int32_t SetActive(int32_t partId, int32_t given)
    {
        const int active = given == 1 ? 1 : 0;
        int32_t numChanged = 0;

        if (!IsGroupId(partId))
        {
            const std::shared_ptr<MCGameObject> object = GameObject(partId);

            if (object && object->GetAwake() != active)
            {
                object->SetAwake(active);
                TacticalInterface()->ActivateMech(object->PartId);
                numChanged = 1;
            }

            return numChanged;
        }

        // Original behaviour: the walk stops at the first member already in the wanted state.
        std::shared_ptr<MCBaseObject> object = MCObjectQueue::FindObjectInGroup(nullptr, partId);

        while (object && static_cast<MCGameObject&>(*object).GetAwake() != active)
        {
            object->SetAwake(active);
            TacticalInterface()->ActivateMech(object->PartId);
            numChanged++;
            object = MCObjectQueue::FindObjectInGroup(object, partId);
        }

        return numChanged;
    }

    int32_t Create(int32_t scriptId)
    {
        // Port-only (Redux HD): in co-op, the mission's number's unit (MCCoopIds), which it answers by.
        const int32_t partId = MCCoopIds::FromScript(scriptId);
        const std::vector<MCCreatedPart>& createdParts = Scenario()->CreatedParts;
        const auto created = std::ranges::find(createdParts, partId, &MCCreatedPart::PartId);

        if (created == createdParts.end() || created->Created)
        {
            return 0;
        }

        Scenario()->CreateScenarioObject(partId);
        InnerSphereTeam()->ScanBattlefield();

        if (AlliedTeam())
        {
            AlliedTeam()->ScanBattlefield();
        }

        return scriptId;
    }

    int32_t Reveal(int32_t teamId, float radius, float x, float y)
    {
        const MCVector3D looker{x, y, 0.0f};
        const MCVector3D lookVector{0.0f, 0.0f, 0.0f};
        Terrain()->MarkRadiusSeen(looker, lookVector, 360.0f, radius, static_cast<uint8_t>(teamId));

        if (teamId == 1)
        {
            InnerSphereTeam()->ScanBattlefield();
        }
        else
        {
            ClanTeam()->ScanBattlefield();
        }

        if (AlliedTeam())
        {
            AlliedTeam()->ScanBattlefield();
        }

        return 0;
    }

    int32_t AddSalvage(int32_t partId, int32_t itemId, int32_t numItems)
    {
        if (IsGroupId(partId))
        {
            return 0;
        }

        const std::shared_ptr<MCGameObject> object = GameObject(partId);

        // An object without a salvage list (not a big object) takes nothing, yet the call still succeeds.
        if (object == nullptr)
        {
            return 0;
        }

        object->AddSalvage(static_cast<uint8_t>(itemId), static_cast<uint8_t>(numItems));
        return 1;
    }

    int32_t SetSalvageStatus(int32_t partId, int32_t status)
    {
        if (IsGroupId(partId))
        {
            return 0;
        }

        const std::shared_ptr<MCGameObject> object = GameObject(partId);

        if (object == nullptr || !TacticalMap() || !(IsMover(*object) || object->IsBuilding()))
        {
            return 0;
        }

        return status == 1 ? TacticalMap()->AddSalvage(object) : TacticalMap()->RemoveSalvage(*object, 1);
    }

    int32_t SetGateLocks(int32_t partId, int32_t blownOpen, int32_t lockedClosed)
    {
        if (const std::shared_ptr<MCGameObject> object = GameObject(partId);
            object != nullptr && object->ObjectClass == MCObjectClass::Gate)
        {
            static_cast<MCGate&>(*object).BlownOpen = blownOpen;
            static_cast<MCGate&>(*object).LockedClosed = lockedClosed;
        }

        return 0;
    }

    int32_t SetAnimation(int32_t partId, int32_t givenState, int32_t subState)
    {
        const auto state = static_cast<uint32_t>(givenState);
        const std::shared_ptr<MCGameObject> object = IsGroupId(partId) ? nullptr : GameObject(partId);

        if (object == nullptr)
        {
            return 0;
        }

        if (object->ObjectClass == MCObjectClass::Building)
        {
            MCVfxBuildingAppearance& buildingAppearance = *static_cast<MCBuilding&>(*object).Appearance;

            if (state >= buildingAppearance.BuildType->AnimStates.size())
            {
                buildingAppearance.AnimState = -1;
            }
            else
            {
                buildingAppearance.AnimState = static_cast<int32_t>(state);
            }

            buildingAppearance.CurrentFrame = 0;
        }
        else if (object->ObjectClass == MCObjectClass::TreeBuilding)
        {
            static_cast<MCTreeBuilding&>(*object).Appearance->SetTypeId(static_cast<MCActorState>(state),
                                                                        static_cast<uint8_t>(subState));
        }

        return 0;
    }

    int32_t SetBuildingName(int32_t partId, int32_t stringId)
    {
        const std::shared_ptr<MCGameObject> object = GameObject(partId);

        if (object == nullptr || !object->IsBuilding())
        {
            return 0;
        }

        const std::string name = LoadGameString(static_cast<uint32_t>(stringId), 0xfe);

        if (object->ObjectClass == MCObjectClass::Building)
        {
            static_cast<MCBuilding&>(*object).Name = name;
        }

        if (object->ObjectClass == MCObjectClass::TreeBuilding)
        {
            static_cast<MCTreeBuilding&>(*object).Name = name;
        }

        if (object->ObjectClass == MCObjectClass::Turret)
        {
            static_cast<MCTurret&>(*object).Name = name;
        }

        return 0;
    }

    int32_t SetTrainSpeed(int32_t partId, float given)
    {
        const std::shared_ptr<MCGameObject> object = GameObject(partId);

        if (object == nullptr || object->ObjectClass != MCObjectClass::TrainCar)
        {
            return 0;
        }

        std::shared_ptr<MCTrain> train = static_cast<MCTrainCar&>(*object).Train.lock();

        // Port: a car whose train is gone has no speed to set (a host's effect may name one).
        if (train == nullptr)
        {
            return 0;
        }

        float speed = given;

        if (std::fabs(speed) > train->MaxSpeed)
        {
            speed = speed > 0.0f ? train->MaxSpeed : -train->MaxSpeed;
        }

        train->DesiredSpeed = speed;
        return 0;
    }

    /// <summary>Plays a sound system call when there is a sound system (none in a game without sound): 0.</summary>
    template <typename Play> int32_t WithSound(Play play)
    {
        if (SoundSystem())
        {
            play(*SoundSystem());
        }

        return 0;
    }
}

auto MCAblEffects::Shape(MCAblRoutineKey routine) -> std::optional<MCAblEffectShape>
{
    const auto shaped = std::ranges::find(Shapes, routine, &MCShapedRoutine::Routine);
    return shaped == std::end(Shapes) ? std::nullopt : std::optional(shaped->Shape);
}

auto MCAblEffects::WellFormed(const MCAblEffect& effect) -> bool
{
    const std::optional<MCAblEffectShape> shape = Shape(effect.Routine);
    return shape.has_value() && effect.Integers.size() == shape->Integers && effect.Reals.size() == shape->Reals &&
           std::ranges::all_of(effect.Reals, [](float value) { return std::isfinite(value); });
}

auto MCAblEffects::Apply(const MCAblEffect& effect) -> int32_t
{
    Assert(WellFormed(effect), static_cast<int32_t>(effect.Routine),
           " MCAblEffects::Apply: an effect of a routine not made here, or with the wrong numbers ");
    const std::vector<int32_t>& n = effect.Integers;
    const std::vector<float>& r = effect.Reals;

    switch (effect.Routine)
    {
        case Key::SetObjectiveTimer:
            return Scenario()->SetObjectiveTimer(n[0], r[0] * MillisecondsASecond);
        case Key::SetObjectiveStatus:
            return Scenario()->Objectives.SetStatus(n[0], static_cast<uint32_t>(n[1]));
        case Key::SetObjectiveType:
            return Scenario()->Objectives.SetType(n[0], static_cast<uint32_t>(n[1]));
        case Key::SetObjectivePos:
        {
            Scenario()->Objectives.SetPosition(n[0], r[0], r[1], r[2]);
            return 0;
        }
        case Key::PlayDigitalMusic:
            return WithSound([&](MCSoundSystem& sound) { sound.PlayAblDigitalMusic(n[0]); });
        case Key::StopMusic:
            return WithSound([](MCSoundSystem& sound) { sound.StopAblMusic(); });
        case Key::PlaySoundEffect:
            return WithSound([&](MCSoundSystem& sound) { sound.PlayAblsfx(n[0]); });
        case Key::PlayVideo:
            return WithSound([&](MCSoundSystem& sound) { sound.PlayAblVideo(n[0]); });
        case Key::PlayBetty:
            // A guest's game without sound plays none; the host's script reads what Betty answers.
            return SoundSystem() != nullptr ? SoundSystem()->PlayBettySample(static_cast<uint32_t>(n[0])) : 0;
        case Key::ObjectChangeSides:
            return ChangeSides(n[0], n[1]);
        case Key::SetCaptured:
            return SetCaptured(n[0]);
        case Key::SetCaptureable:
            return SetCaptureable(n[0], n[1]);
        case Key::SetPotentialContact:
            return SetPotentialContact(n[0], n[1]);
        case Key::SetObjectActive:
            return SetActive(n[0], n[1]);
        case Key::ObjectCreate:
            return Create(n[0]);
        case Key::SetRevealed:
            return Reveal(n[0], r[0], r[1], r[2]);
        case Key::SetSalvage:
            return AddSalvage(n[0], n[1], n[2]);
        case Key::SetSalvageStatus:
            return SetSalvageStatus(n[0], n[1]);
        case Key::LockGateOpen:
            return SetGateLocks(n[0], 1, 0);
        case Key::LockGateClosed:
            return SetGateLocks(n[0], 0, 1);
        case Key::ReleaseGateLock:
            return SetGateLocks(n[0], 0, 0);
        case Key::SetAnimation:
            return SetAnimation(n[0], n[1], n[2]);
        case Key::SetBuildingName:
            return SetBuildingName(n[0], n[1]);
        case Key::SetTrainSpeed:
            return SetTrainSpeed(n[0], r[0]);
        default:
            return 0;
    }
}

auto MCAblEffects::Make(const MCAblEffect& effect) -> int32_t
{
    if (KeepsEffects())
    {
        Kept.push_back(effect);
    }

    return Apply(effect);
}

auto MCAblEffects::Keep(const MCAblEffect& effect) -> void
{
    Assert(WellFormed(effect), static_cast<int32_t>(effect.Routine), " MCAblEffects::Keep: an effect not made here ");
    Kept.push_back(effect);
}

auto MCAblEffects::TakeKept() -> std::vector<MCAblEffect>
{
    return std::exchange(Kept, {});
}

auto MCAblEffects::ForgetKept() -> void
{
    Kept.clear();
}
