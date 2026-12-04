#include "stdafx.h"
#include "abl/MCAblRoutineList.h"
#include "abl/MCAblDebugger.h"
#include "ai/MCMoveSystem.h"
#include "gui/MCGuiSystem.h"
#include "iface/MCTacticalInterface.h"
#include "lib/MCDice.h"
#include "lib/MCFatal.h"
#include "lib/MCFile.h"
#include "lib/MCFrameOfRef.h"
#include "lib/MCVector2D.h"
#include "mission/MCScenario.h"
#include "network/MCMultiPlayer.h"
#include "object/MCArtillery.h"
#include "object/MCArtilleryType.h"
#include "object/MCArtilleryChunk.h"
#include "object/MCCameraDrone.h"
#include "object/MCCameraDroneType.h"
#include "object/MCBuilding.h"
#include "object/MCBuildingType.h"
#include "object/MCBuildingMarines.h"
#include "object/MCObjectDrawing.h"
#include "object/MCMiscTerrainObject.h"
#include "object/MCMiscTerrainObjectType.h"
#include "object/MCMasterComponent.h"
#include "object/MCForces.h"
#include "object/MCContactSystem.h"
#include "object/MCBigGameObject.h"
#include "object/MCGate.h"
#include "object/MCGateType.h"
#include "object/MCMoverGroup.h"
#include "object/MCGroundVehicle.h"
#include "object/MCGroundVehicleType.h"
#include "object/MCGroundVehicleGameSystem.h"
#include "object/MCMover.h"
#include "object/MCMoverGameSystem.h"
#include "object/MCObjectSystem.h"
#include "object/MCObjectQueue.h"
#include "object/MCObjectType.h"
#include "object/MCTreeBuilding.h"
#include "object/MCTreeBuildingType.h"
#include "object/MCTerrainObject.h"
#include "object/MCTerrainObjectType.h"
#include "object/MCTrain.h"
#include "object/MCTrainCar.h"
#include "object/MCTrainCarType.h"
#include "object/MCTrainManager.h"
#include "object/MCTurret.h"
#include "object/MCTurretType.h"
#include "object/MCMechWarrior.h"
#include "sound/MCRadio.h"
#include "sound/MCSoundSystem.h"
#include "sprite/MCVfxAppearance.h"
#include "sprite/MCVfxBuildingAppearance.h"
#include "terrain/MCTacticalMap.h"
#include "terrain/MCTerrain.h"

// The language's built-ins: return, print, concat, the maths, the module name and loop limit, fatal and assert.

namespace
{
    /// <summary>
    /// The value on top of the stack as print and concat show it: an integer, a char, a real (4 decimals) or a
    /// string.
    /// </summary>
    auto FormatValue(MCAblRuntime& abl, MCAblTypeId typePtr) -> std::string
    {
        if (typePtr == MCAblTypeId::Integer)
        {
            return std::format("{}", abl.Top().Integer);
        }

        if (typePtr == MCAblTypeId::Char)
        {
            return std::string(1, static_cast<char>(abl.Top().Byte));
        }

        if (typePtr == MCAblTypeId::Real)
        {
            return std::format("{:.4f}", abl.Top().Real);
        }

        if (typePtr != MCAblTypeId::None && abl.Type(typePtr).Form == MCAblTypeForm::Array &&
            abl.Type(typePtr).Array.ElementType == MCAblTypeId::Char)
        {
            return std::string(abl.Text(abl.Top().Address));
        }

        // The original returned its empty buffer.
        return {};
    }

    /// <summary>Reports where a print, fatal or assert ran: the module, file and line.</summary>
    auto PrintLocation(MCAblRuntime& abl, std::string_view what, bool withId) -> void
    {
        const std::shared_ptr<MCAblDebugger> debugger = abl.Debugger();
        debugger->Print(what);
        const std::shared_ptr<MCAblModule> module = abl.CurrentModule();
        debugger->Print(withId ? std::format("   MODULE ({}) {}", module->Id(), module->Name())
                               : std::format("   MODULE {}", module->Name()));
        debugger->Print(std::format("   FILE {}", abl.FileName()));
        debugger->Print(std::format("   LINE {}", abl.LineNumber()));
    }
}

auto ExecStdReturn(MCAblRuntime& abl) -> void
{
    abl.ExecReturn();
}

auto ExecStdPrint(MCAblRuntime& abl) -> void
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    const MCAblTypeId typePtr = abl.ExecExpression();
    std::string text = FormatValue(abl, typePtr);
    abl.Pop();

    if (abl.Debugger())
    {
        PrintLocation(abl, std::format("PRINT:  \"{}\"", text), false);
        abl.GetCodeToken();
        return;
    }

    // Port-only (Redux HD): in a match, the game's own line on the chat page, the tab blinking (the original wrote it as
    // a chat message from "?", unannounced). A script's prints are compiled only where it turns them on (#print_on).
    if (TacticalMap())
    {
        TacticalMap()->ShowScriptLine(text);
    }

    abl.GetCodeToken();
}

auto ExecStdConcat(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    const MCAblAddress destination = abl.Top().Address;
    abl.Pop();
    abl.GetCodeToken();
    const MCAblTypeId typePtr = abl.ExecExpression();
    // Appended after the string's terminator whatever the array's size, as in the original, but only as far as
    // the array's memory goes (OB-172: the original wrote on past it).
    const std::string text = FormatValue(abl, typePtr);
    const std::span<uint8_t> memory = abl.Bytes(destination);
    const size_t length = abl.Text(destination).size();
    const size_t room = memory.size() - std::min(memory.size(), length + 1);
    const size_t copied = std::min(text.size(), room);
    std::ranges::copy(std::span(text).first(copied), memory.begin() + static_cast<ptrdiff_t>(length));

    if (length + copied < memory.size())
    {
        memory[length + copied] = 0;
    }

    abl.Top().Integer = 0;
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecStdAbs(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    MCAblTypeId resultTypePtr = MCAblTypeId::Integer;

    if (abl.ExecExpression() == MCAblTypeId::Integer)
    {
        if (abl.Top().Integer < 0)
        {
            abl.Top().Integer = -abl.Top().Integer;
        }
    }
    else
    {
        resultTypePtr = MCAblTypeId::Real;

        if (abl.Top().Real < 0.0f)
        {
            abl.Top().Real = -abl.Top().Real;
        }
    }

    abl.GetCodeToken();
    return resultTypePtr;
}

auto ExecStdRound(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();

    if (static_cast<double>(abl.Top().Real) > 0.0)
    {
        abl.Top().Integer = static_cast<int32_t>(static_cast<double>(abl.Top().Real) + 0.5);
    }
    else
    {
        abl.Top().Integer = static_cast<int32_t>(static_cast<double>(abl.Top().Real) - 0.5);
    }

    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecStdSqrt(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();

    if (abl.ExecExpression() == MCAblTypeId::Integer)
    {
        abl.Top().Real = static_cast<float>(abl.Top().Integer);
    }

    if (abl.Top().Real < 0.0f)
    {
        abl.RuntimeError(MCAblRuntimeError::InvalidFunctionArgument);
    }
    else
    {
        abl.Top().Real = std::sqrt(abl.Top().Real);
    }

    abl.GetCodeToken();
    return MCAblTypeId::Real;
}

auto ExecStdTrunc(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();

    if (abl.ExecExpression() == MCAblTypeId::Real)
    {
        abl.Top().Integer = static_cast<int32_t>(abl.Top().Real);
    }

    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecStdRandom(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    abl.Top().Integer = RandomNumber(abl.Top().Integer);
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecStdGetModHandle(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.PushInteger(abl.CurrentModuleHandle());
    abl.GetCodeToken();
    return MCAblTypeId::Integer;
}

auto ExecStdSetMaxLoops(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    abl.SetMaxLoopIterations(abl.Top().Integer + 1);
    abl.Pop();
    abl.GetCodeToken();
    return MCAblTypeId::None;
}

auto ExecStdFatal(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    const int32_t code = abl.Top().Integer;
    abl.Pop();
    const std::string text(abl.Text(abl.NextAddress()));

    if (abl.Debugger())
    {
        PrintLocation(abl, std::format("FATAL:  [{}] \"{}\"", code, text), true);
        abl.Debugger()->DebugMode();
        abl.GetCodeToken();
        return MCAblTypeId::None;
    }

    // Original behaviour: the formatted message ("ABL FATAL: [code] text") is dropped; Fatal gets the script's text.
    Fatal(0, text);
}

auto ExecStdAssert(MCAblRuntime& abl) -> MCAblTypeId
{
    abl.GetCodeToken();
    abl.GetCodeToken();
    abl.ExecExpression();
    const int32_t expression = abl.Top().Integer;
    abl.Pop();
    const int32_t code = abl.NextInteger();
    const std::string text(abl.Text(abl.NextAddress()));

    if (expression == 0)
    {
        if (abl.Debugger())
        {
            PrintLocation(abl, std::format("ASSERT:  [{}] \"{}\"", code, text), true);
            abl.Debugger()->DebugMode();
            abl.GetCodeToken();
            return MCAblTypeId::None;
        }

        Fatal(0, std::format("ABL ASSERT: [{}] {}", code, text));
    }

    abl.GetCodeToken();
    return MCAblTypeId::None;
}
