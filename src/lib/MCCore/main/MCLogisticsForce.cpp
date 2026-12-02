#include "stdafx.h"
#include "logistics/MCDeploy.h"
#include "main/MCLogistics.h"
#include "vfx/MCAgShape.h"
#include "vfx/MCVfxFunctions.h"

namespace
{
    /// <summary>
    /// The colours that replace the mech and vehicle diagram shapes' pixels 0xea, 0xe8 and 0xe7, per damage state (armor
    /// left: 0 under 76%, 1 under 51%, 2 under 26%, 3 armor and structure gone; above that the shape keeps its own).
    /// </summary>
    constexpr std::array<std::array<uint8_t, 3>, 4> IconFade = {
        {{242, 241, 240}, {245, 244, 243}, {239, 238, 237}, {19, 19, 19}}};
    /// <summary>The diagram shapes' pixels <see cref="IconFade"/> replaces, in its columns' order.</summary>
    constexpr std::array<uint8_t, 3> FadedColors = {0xea, 0xe8, 0xe7};

    /// <summary>The damage state of a diagram location from its armor left (-1 = undamaged).</summary>
    int32_t DiagramState(int32_t percent, uint8_t internals)
    {
        if (percent == 0)
        {
            return internals == 0 ? 3 : 2;
        }

        if (percent < 0x1a)
        {
            return 2;
        }

        if (percent < 0x33)
        {
            return 1;
        }

        return percent < 0x4c ? 0 : -1;
    }

    /// <summary>
    /// Draws diagram shape <paramref name="location"/> of <paramref name="shapes"/> at (<paramref name="xPos"/>,
    /// <paramref name="yPos"/>) of <paramref name="port"/>, recoloured for <paramref name="state"/>.
    /// </summary>
    /// <remarks>
    /// The original drew the shape into a 0x19 x 0x1e picture wiped to 0xff, recoloured its pixels 0xe7, 0xe8 and 0xea
    /// to the state's <see cref="IconFade"/> colours in memory, and copied the picture keyed on 0xff. The port draws the
    /// shape in place through a table that does the recolouring, which comes out the same.
    /// </remarks>
    void DrawDiagram(std::span<const uint8_t> shapes, int32_t location, int32_t state, MCLogPort& port, int32_t xPos,
                     int32_t yPos)
    {
        MCLogBlockPort diagram(port.Frame(), xPos, yPos, 0x19, 0x1e, true);

        if (state < 0 || MCAgShapeIsAlpha(shapes, location))
        {
            AGShapeDraw(diagram.Frame(), shapes, location, 0, 0);
            return;
        }

        // Built once and registered: a renderer reads translate tables only from registered blocks (the GPU drew an
        // unregistered one as the identity, so no damage showed).
        static const auto& recolor = []() -> const std::array<std::array<uint8_t, 256>, 4>&
        {
            static std::array<std::array<uint8_t, 256>, 4> tables{};

            for (size_t fade = 0; fade < tables.size(); ++fade)
            {
                for (size_t color = 0; color < 256; ++color)
                {
                    tables[fade][color] =
                        MCLogistics::DiagramColor(static_cast<int32_t>(fade), static_cast<uint8_t>(color));
                }
            }

            MCRenderer::RegisterData(std::span(tables[0].data(), sizeof(tables)), MCDataKind::Tables);
            return tables;
        }();

        MCAgDrawShape(diagram.Frame(), shapes, location, 0, 0, MCShapeOp::Xlat,
                      MCColorTable(recolor[static_cast<size_t>(state)]));
    }
}

auto MCLogistics::SetPilot(int32_t mechIndex, int32_t pilotIndex) const -> void
{
    std::shared_ptr<MCLogMech> mech;

    if (ForceMechList->GetMechInfo(mechIndex, mech) != 0)
    {
        return;
    }

    // The mech's PilotIndex is the one record of who is in it (the original also kept the mech, unread, on the
    // pilot's inventory block); a negative index takes the pilot off. Its condition is worked out as a card shows it.
    mech->PilotIndex = pilotIndex;
    mech->CalcPilotModifier();
}

auto MCLogistics::UndeployMech(MCLogMech& mech) -> void
{
    if (mech.Deployed == 0)
    {
        return;
    }

    // Out of its slot as DEPLOY takes it out, its tons off the drop's (1998's left the tons as they were, and counted
    // them again from the slots as its briefing screen showed; the remade DEPLOY, a tab away, doesn't show again), its
    // HD art let go, the other players told. (The original also took the mech's briefing block off the screen; DEPLOY
    // shows the slots from the deploy data.)
    MCDeploy::LeaveDrop(mech);
}

auto MCLogistics::RemoveVehicleFromSlots(int32_t forceIndex) -> void
{
    // The vehicle out of the drop first, with the force's rows as they stand (its tons counted again from the slots),
    // as UndeployMech takes a 'Mech out. OB-198 (fixed): in a match the original told the other players of a 'Mech
    // leaving the drop this way, never of a vehicle, so their games kept it in its slot and in the mission they wrote.
    if (std::shared_ptr<MCLogVehicle> vehicle;
        ForceVehicleList->GetVehicleInfo(forceIndex, vehicle) == 0 && vehicle->Deployed)
    {
        MCDeploy::LeaveDrop(*vehicle);
    }

    for (auto& lance : DeploySlots)
    {
        for (auto& slot : lance)
        {
            if (slot.Vehicle < 0)
            {
                continue;
            }

            if (slot.Vehicle == forceIndex)
            {
                // (The original also took the vehicle's briefing block off the screen; the briefing screen shows the
                // slots again from the deploy data.)
                slot.Vehicle = -1;
            }
            else if (slot.Vehicle > forceIndex)
            {
                // OB-183 fix: only the vehicles after the one leaving move up a place in the force list (the original
                // lowered every other deployed vehicle's index, so earlier ones dropped the wrong vehicle or none).
                --slot.Vehicle;
            }
        }
    }
}

namespace
{
    /// <summary>
    /// Moves the elements of <paramref name="from"/> that <paramref name="moves"/> picks into <paramref name="to"/>,
    /// each at the place <paramref name="place"/> finds in <paramref name="to"/>, in <paramref name="from"/>'s order.
    /// </summary>
    /// <remarks>
    /// OB-097 (fixed): the original's walks kept the element just moved as the "previous" one, so a second element to
    /// move right after it was unlinked through the other list; and its search for the place went on from where the
    /// last one stopped. The port searches each from the start. With one element moving per call (as the callers
    /// do), the result is the original's.
    /// </remarks>
    template <typename T, typename Moves, typename Place>
    void MoveElements(std::vector<std::shared_ptr<T>>& from, std::vector<std::shared_ptr<T>>& to, Moves moves,
                      Place place)
    {
        for (auto element = from.begin(); element != from.end();)
        {
            if (!moves(**element))
            {
                ++element;
                continue;
            }

            to.insert(place(to, **element), std::move(*element));
            element = from.erase(element);
        }
    }

    /// <summary>A mech is shown in the inventory's mech list unless it was read without widgets.</summary>
    bool Listed(const MCLogMech& mech)
    {
        return mech.ReadWithWidgets;
    }

    /// <summary>A vehicle is shown in the inventory's vehicle list unless it was read without widgets.</summary>
    bool Listed(const MCLogVehicle& vehicle)
    {
        return vehicle.ReadWithWidgets;
    }

    /// <summary>A pilot is always shown in the inventory's pilot list.</summary>
    bool Listed(const MCLogWarrior&)
    {
        return true;
    }

    /// <summary>Gives each listed element's inventory row its place in <paramref name="list"/> (see <see cref="Listed"/>).</summary>
    template <typename T> void RenumberRows(const std::vector<std::shared_ptr<T>>& list)
    {
        int32_t index = 0;

        for (const std::shared_ptr<T>& element : list)
        {
            if (Listed(*element))
            {
                element->ListIndex = index;
            }

            index++;
        }
    }

    /// <summary>Gives every element's inventory row its place in <paramref name="list"/>, listed or not.</summary>
    template <typename T> void NumberRows(const std::vector<std::shared_ptr<T>>& list)
    {
        int32_t index = 0;

        for (const std::shared_ptr<T>& element : list)
        {
            element->ListIndex = index++;
        }
    }

    /// <summary>The front of <paramref name="list"/> (where each assigned unit goes, in front of the one before it).</summary>
    template <typename T> auto Front(std::vector<std::shared_ptr<T>>& list, const T&)
    {
        return list.begin();
    }
}

auto MCLogistics::ReorderMechs() const -> void
{
    // Assigned mechs move from the mech list to the head of the force list; unassigned force mechs go back into the
    // mech list before the first with an equal or higher sort key.
    MoveElements(
        MechList->Mechs, ForceMechList->Mechs, [](const MCLogMech& mech) { return mech.Assigned; }, Front<MCLogMech>);
    MoveElements(
        ForceMechList->Mechs, MechList->Mechs, [](const MCLogMech& mech) { return !mech.Assigned; },
        [](std::vector<std::shared_ptr<MCLogMech>>& list, const MCLogMech& mech)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogMech>& other)
                                        { return other->SortKey >= mech.SortKey; });
        });
    RenumberRows(MechList->Mechs);
    RenumberRows(ForceMechList->Mechs);
    // The force's rows as it now stands, which SetPilot, the drop's slots and a unit leaving read (1998's 'MECH BAY
    // numbered them as it listed the force again, on every unit in or out).
    NumberForce();
}

auto MCLogistics::ReorderVehicles() const -> void
{
    // As ReorderMechs, with the vehicle list sorted by tonnage.
    MoveElements(
        VehicleList->Vehicles, ForceVehicleList->Vehicles, [](const MCLogVehicle& vehicle) { return vehicle.Assigned; },
        Front<MCLogVehicle>);
    MoveElements(
        ForceVehicleList->Vehicles, VehicleList->Vehicles,
        [](const MCLogVehicle& vehicle) { return !vehicle.Assigned; },
        [](std::vector<std::shared_ptr<MCLogVehicle>>& list, const MCLogVehicle& vehicle)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogVehicle>& other)
                                        { return other->CurTonnage >= vehicle.CurTonnage; });
        });
    RenumberRows(VehicleList->Vehicles);
    RenumberRows(ForceVehicleList->Vehicles);
    NumberForce();
}

auto MCLogistics::ReorderWarriors() const -> void
{
    // Assigned pilots move into the assigned list before the first of an equal or higher rank; unassigned ones go
    // back into the pilot list by rank, then callsign.
    MoveElements(
        WarriorList->Warriors, AssignedWarriorList->Warriors,
        [](const MCLogWarrior& warrior) { return warrior.Assigned; },
        [](std::vector<std::shared_ptr<MCLogWarrior>>& list, const MCLogWarrior& warrior)
        {
            return std::ranges::find_if(list, [&](const std::shared_ptr<MCLogWarrior>& other)
                                        { return other->Rank >= warrior.Rank; });
        });
    MoveElements(
        AssignedWarriorList->Warriors, WarriorList->Warriors,
        [](const MCLogWarrior& warrior) { return !warrior.Assigned; },
        [](std::vector<std::shared_ptr<MCLogWarrior>>& list, const MCLogWarrior& warrior)
        {
            auto place = std::ranges::find_if(list, [&](const std::shared_ptr<MCLogWarrior>& other)
                                              { return other->Rank >= warrior.Rank; });

            while (place != list.end() && (*place)->Callsign < warrior.Callsign && (*place)->Rank == warrior.Rank)
            {
                ++place;
            }

            return place;
        });
    RenumberRows(WarriorList->Warriors);
    RenumberRows(AssignedWarriorList->Warriors);
}

auto MCLogistics::NumberMechs() const -> void
{
    NumberRows(MechList->Mechs);
}

auto MCLogistics::NumberVehicles() const -> void
{
    NumberRows(VehicleList->Vehicles);
}

auto MCLogistics::NumberPilots() const -> void
{
    NumberRows(WarriorList->Warriors);
}

auto MCLogistics::ShiftPilots(int32_t from, int32_t amount) const -> void
{
    for (const std::shared_ptr<MCLogMech>& mech : ForceMechList->Mechs)
    {
        if (from <= mech->PilotIndex)
        {
            mech->PilotIndex += amount;
        }
    }
}

auto MCLogistics::RequiredAssigned() const -> bool
{
    if (MultiplayerInitialized)
    {
        return true;
    }

    const auto& mechs = MechList->Mechs;
    const auto& forceMechs = ForceMechList->Mechs;
    const auto& vehicles = VehicleList->Vehicles;
    const auto& forceVehicles = ForceVehicleList->Vehicles;

    // Every required mech needs a deployed mech of its chassis in the force, and every required force mech has to
    // be deployed.
    const bool mechsThere =
        std::ranges::all_of(mechs,
                            [&](const std::shared_ptr<MCLogMech>& mech)
                            {
                                return !mech->Required ||
                                       std::ranges::any_of(
                                           forceMechs, [&](const std::shared_ptr<MCLogMech>& found)
                                           { return mech->Chassis == found->Chassis && found->Deployed; });
                            }) &&
        std::ranges::none_of(forceMechs,
                             [](const std::shared_ptr<MCLogMech>& mech) { return mech->Required && !mech->Deployed; });

    if (!mechsThere)
    {
        return false;
    }

    // The same for vehicles, except that a force vehicle of the chassis counts whether it is deployed or not.
    return std::ranges::all_of(vehicles,
                               [&](const std::shared_ptr<MCLogVehicle>& vehicle)
                               {
                                   return !vehicle->Required ||
                                          std::ranges::any_of(forceVehicles,
                                                              [&](const std::shared_ptr<MCLogVehicle>& found)
                                                              { return vehicle->Chassis == found->Chassis; });
                               }) &&
           std::ranges::none_of(forceVehicles, [](const std::shared_ptr<MCLogVehicle>& vehicle)
                                { return vehicle->Required && !vehicle->Deployed; });
}

auto MCLogistics::MechBodyLocState(const MCLogMech& mech, int32_t location) -> int32_t
{
    const MCLogMech::ArmorPoints& armor = mech.Armor[location];
    int32_t percent = static_cast<int32_t>(static_cast<double>(armor.CurArmor) / armor.MaxArmor * 100.0f);

    if (location >= 1 && location <= 3)
    {
        // A torso counts its weaker side, front or rear.
        const MCLogMech::ArmorPoints& rear = mech.Armor[location + 7];
        int32_t rearPercent = static_cast<int32_t>(static_cast<double>(rear.CurArmor) / rear.MaxArmor * 100.0f);

        if (rearPercent < percent)
        {
            percent = rearPercent;
        }
    }

    return DiagramState(percent, mech.Internals[location].CurArmor);
}

auto MCLogistics::VehicleBodyLocState(const MCLogVehicle& vehicle, int32_t location) -> std::optional<int32_t>
{
    uint8_t maxArmor = vehicle.MaxArmorPoints[location];

    if (maxArmor == 0)
    {
        return std::nullopt;
    }

    int32_t percent = static_cast<int32_t>(static_cast<double>(vehicle.CurArmorPoints[location]) / maxArmor * 100.0f);
    return DiagramState(percent, vehicle.CurInternalStructure[location]);
}

auto MCLogistics::DrawBodyLoc(std::span<const uint8_t> shapes, int32_t location, int32_t state, MCLogPort& port,
                              int32_t xPos, int32_t yPos) -> void
{
    DrawDiagram(shapes, location, state, port, xPos, yPos);
}

auto MCLogistics::DiagramColor(int32_t state, uint8_t color) -> uint8_t
{
    if (state < 0 || static_cast<size_t>(state) >= IconFade.size())
    {
        return color;
    }

    const auto faded = std::ranges::find(FadedColors, color);
    return faded == FadedColors.end() ? color : IconFade[static_cast<size_t>(state)][faded - FadedColors.begin()];
}
