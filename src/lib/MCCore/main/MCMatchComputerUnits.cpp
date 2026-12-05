#include "stdafx.h"
#include "main/MCMatchComputerUnits.h"
#include "lib/MCFile.h"
#include "lib/MCFitIniFile.h"
#include "main/MCGamePaths.h"
#include "mission/MCScenarioReading.h"
#include "object/MCForces.h"
#include "object/MCMoverGroup.h"

namespace
{
    /// <summary>The most units a group holds.</summary>
    constexpr size_t GroupSize = MCMoverGroup::MaxMovers;

    /// <summary>
    /// The side (MCComputerUnits::TeamIds) a computer unit of team <paramref name="teamId"/> fights for: an allied one
    /// the Inner Sphere's.
    /// </summary>
    int32_t SideOf(int32_t teamId)
    {
        constexpr int32_t InnerSphereSide = 0;
        const auto side = std::ranges::find(MCComputerUnits::TeamIds, teamId);
        return side != MCComputerUnits::TeamIds.end()
                   ? static_cast<int32_t>(std::distance(MCComputerUnits::TeamIds.begin(), side))
                   : InnerSphereSide;
    }

    static_assert(MCComputerUnits::TeamIds[0] == MCForces::InnerSphereId &&
                  MCComputerUnits::TeamIds[1] == MCForces::ClanId &&
                  MCComputerUnits::TeamIds[2] == MCForces::RenegadesId);

    /// <summary>
    /// Appends the mission's groups of mission commander <paramref name="commander"/> to <paramref name="units"/>' sides,
    /// each group's computer units only (<paramref name="unitOf"/>: a mission part's index in the units), each unit in
    /// its first group alone (<paramref name="grouped"/>).
    /// </summary>
    void ReadGroups(MCFitIniFile& mission, int32_t commander, const std::map<int32_t, size_t>& unitOf,
                    std::vector<bool>& grouped, MCComputerUnits& units)
    {
        for (int32_t group = 0; mission.SeekBlock(std::format("Commander{}Group:{}", commander, group)) == 0; group++)
        {
            std::array<int32_t, GroupSize> mates{};

            if (const MCFitResult<uint32_t> read = mission.ReadArray<int32_t>("Mates", mates); !read)
            {
                Fatal(std::to_underlying(read.error()),
                      std::format(" could not find Mates in Commander{}Group:{} for the match's computer units ",
                                  commander, group));
            }

            std::array<std::vector<size_t>, MCComputerUnits::Sides> bySide;

            for (const int32_t mate : mates)
            {
                const auto unit = unitOf.find(mate);

                if (unit == unitOf.end() || grouped[unit->second])
                {
                    continue;
                }

                grouped[unit->second] = true;
                bySide[static_cast<size_t>(units.Units[unit->second].Side)].push_back(unit->second);
            }

            for (size_t side = 0; side < MCComputerUnits::Sides; side++)
            {
                if (!bySide[side].empty())
                {
                    units.Groups[side].push_back(std::move(bySide[side]));
                }
            }
        }
    }

    /// <summary>
    /// Reads <paramref name="units"/>' orders: each pilot's section of the brain parameter file the mission's [Warriors]
    /// block names, as its load reads them (MCScenario::LoadWarriors; one it names but the game hasn't is fatal there
    /// too). A pilot without a section has no orders; one whose section fails part way keeps what was read, as the load
    /// sets it.
    /// </summary>
    void ReadOrders(MCFitIniFile& mission, MCComputerUnits& units)
    {
        if (mission.SeekBlock("Warriors") != 0)
        {
            return;
        }

        const MCFitResult<std::string> fileName = mission.Read<std::string>("BrainParameterFile");

        if (!fileName.has_value())
        {
            return;
        }

        const std::string path = GamePath(WarriorPath, *fileName, ".fit");
        MCFitIniFile parameterFile;

        if (const int32_t result = parameterFile.Open(path); result != 0)
        {
            Fatal(result,
                  std::format(" could not open the brain parameter file {} for the match's computer units ", path));
        }

        for (MCComputerUnit& unit : units.Units)
        {
            const auto pilot = static_cast<int32_t>(unit.Part.Pilot);
            MCBrainParametersRead read = MCReadBrainParameters(parameterFile, pilot);

            if (read.Parameters.has_value() && read.Result != 0)
            {
                SDL_Log("MCLogistics: pilot %d's orders in %s stop at error 0x%x, after %zu cells and %zu statics: the "
                        "match's unit plays what was read, as the mission's load sets it",
                        pilot, path.c_str(), static_cast<uint32_t>(read.Result), read.Parameters->Cells.size(),
                        read.Parameters->Statics.size());
            }

            unit.Orders = std::move(read.Parameters);
        }
    }
}

MCComputerUnits MCReadComputerUnits(MCFitIniFile& mission)
{
    MCComputerUnits units;
    RequireFitBlock(mission, "Parts", " Could not find the Parts block for the match's computer units ");
    const auto numParts =
        static_cast<int32_t>(RequireFit<uint32_t>(mission, "NumParts", " Could not find NumParts in the Parts block "));
    // A mission part's number -> its unit's index.
    std::map<int32_t, size_t> unitOf;

    for (int32_t number = 1; number <= numParts; number++)
    {
        RequireFitBlock(mission, std::format("Part{}", number), " Could not find PartNumber Block ");

        // The player's stand-ins: a match drops its players' units in their place.
        if (OptionalFit<bool>(mission, "PlayerPart", false))
        {
            continue;
        }

        MCComputerUnit unit;
        unit.Part = ReadScenarioPart(mission, number);
        unit.Side = SideOf(unit.Part.TeamId);
        unitOf[number] = units.Units.size();
        units.Units.push_back(std::move(unit));
    }

    for (MCComputerUnit& unit : units.Units)
    {
        RequireFitBlock(mission, std::format("Warrior{}", unit.Part.Pilot),
                        " Could not find Warrior Number Block for a computer unit's pilot ");
        unit.Profile = RequireFit<std::string>(mission, "Profile", " Could not find Warrior Profile ");
        unit.Brain = RequireFit<std::string>(mission, "Brain", " Could not find Warrior Brain ");
    }

    // The mission's groups, whichever commander's (a mission may split a side between two).
    std::vector<bool> grouped(units.Units.size(), false);

    for (int32_t commander = 0; commander < MCForces::MaxCommanders; commander++)
    {
        ReadGroups(mission, commander, unitOf, grouped, units);
    }

    // Units the mission groups with none: in groups of their own, as many to a group as it holds.
    for (size_t side = 0; side < MCComputerUnits::Sides; side++)
    {
        std::vector<size_t> loose;

        for (size_t index = 0; index < units.Units.size(); index++)
        {
            if (!grouped[index] && units.Units[index].Side == static_cast<int32_t>(side))
            {
                loose.push_back(index);
            }
        }

        for (size_t first = 0; first < loose.size(); first += GroupSize)
        {
            const size_t end = std::min(loose.size(), first + GroupSize);
            units.Groups[side].emplace_back(loose.begin() + static_cast<std::ptrdiff_t>(first),
                                            loose.begin() + static_cast<std::ptrdiff_t>(end));
        }
    }

    ReadOrders(mission, units);
    return units;
}

MCComputerUnitsText MCWriteComputerUnits(const MCComputerUnits& units, int32_t firstPart, int32_t firstWarrior,
                                         uint32_t controlType)
{
    MCComputerUnitsText text;

    for (size_t index = 0; index < units.Units.size(); index++)
    {
        const MCComputerUnit& unit = units.Units[index];
        const MCPart& part = unit.Part;
        const int32_t warrior = firstWarrior + static_cast<int32_t>(index);
        text.Warriors +=
            std::format("[Warrior{}]\nst Profile = \"{}\"\nst Brain = \"{}\"\n\n", warrior, unit.Profile, unit.Brain);

        if (unit.Orders.has_value())
        {
            text.Orders += MCBrainParametersText(*unit.Orders, warrior);
        }

        text.Parts += std::format("[Part{}]\n", firstPart + static_cast<int32_t>(index));
        text.Parts += std::format("ul ObjectNumber = {}\n", part.ObjNumber);
        text.Parts += std::format("ul ControlType = {}\n", controlType);
        text.Parts += "b PlayerPart = False\n";
        text.Parts += std::format("ul ControlDataType = {}\n", part.ControlDataType);
        text.Parts += std::format("c MyIcon = {}\n", static_cast<int>(part.MyIcon));
        const int32_t teamId = MCComputerUnits::TeamIds[static_cast<size_t>(unit.Side)];
        text.Parts += std::format("c TeamId = {}\n", teamId);
        text.Parts += std::format("l CommanderId = {}\n", MCForces::ComputerCommander(teamId));
        text.Parts += std::format("st ObjectProfile = \"{}\"\n", part.ProfileName);
        text.Parts += std::format("ul Gesture = {}\n", part.GestureId);

        if (part.PaintScheme != -1)
        {
            text.Parts += std::format("l PaintScheme = {}\n", part.PaintScheme);
        }

        text.Parts += std::format("f Velocity = {}\n", part.Velocity);
        text.Parts += std::format("l Active = {}\n", part.Active);
        text.Parts += std::format("l Exists = {}\n", part.Exists);
        text.Parts += std::format("b Captureable = {}\n", part.Captureable ? "True" : "False");
        text.Parts += std::format("f PositionX = {}\nf PositionY = {}\nf PositionZ = {}\n", part.Position[0],
                                  part.Position[1], part.Position[2]);
        text.Parts += std::format("f Rotation = {}\n", part.Rotation);
        text.Parts += std::format("ul Pilot = {}\n\n", warrior);
    }

    for (size_t side = 0; side < MCComputerUnits::Sides; side++)
    {
        const int32_t commander = MCForces::ComputerCommander(MCComputerUnits::TeamIds[side]);

        for (size_t group = 0; group < units.Groups[side].size(); group++)
        {
            std::array<int32_t, GroupSize> mates{};
            const std::vector<size_t>& members = units.Groups[side][group];

            for (size_t mate = 0; mate < std::min(members.size(), mates.size()); mate++)
            {
                mates[mate] = firstPart + static_cast<int32_t>(members[mate]);
            }

            text.Groups += std::format("[Commander{}Group:{}]\nl[{}] Mates = ", commander, group, mates.size());

            for (size_t mate = 0; mate < mates.size(); mate++)
            {
                text.Groups += std::format("{}{}", mates[mate], mate + 1 < mates.size() ? ", " : "\n");
            }
        }
    }

    return text;
}

MCThirdSide MCReadThirdSide(MCFitIniFile& mission, bool allied)
{
    MCThirdSide side;

    if (std::string name = OptionalFit<std::string>(mission, MCThirdSideKey, std::string()); !name.empty())
    {
        side.Name = std::move(name);
    }

    const MCFitResult<std::string> ally = mission.Read<std::string>(MCThirdSideAllyKey);

    if (!ally)
    {
        return side;
    }

    // Without AlliedSide, older games in the match ignore the key, and so does this one, whatever it says.
    if (!allied)
    {
        SDL_Log("MCScenario: the third side \"%s\" fights alongside \"%s\" on a map that doesn't need AlliedSide: "
                "played as both teams' enemy, as older games play it",
                side.Name.c_str(), ally->c_str());
        return side;
    }

    side.Ally = MCThirdSideAllyOf(*ally);

    if (!side.Ally.has_value())
    {
        Fatal(0, std::format(" {} is \"{}\" in the Teams Block: \"{}\" or \"{}\" ", MCThirdSideAllyKey, *ally,
                             MCThirdSideAllies[0], MCThirdSideAllies[1]));
    }

    return side;
}
