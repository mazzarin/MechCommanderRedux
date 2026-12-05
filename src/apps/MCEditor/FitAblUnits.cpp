#include "stdafx.h"
#include "FitAbl.h"
#include "network/MCMapUnits.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

// Port-only (Redux HD; the workspace's SPEC-editor.md, "What the map maker sees" 2 and "The map's files"): a mission's
// units read back as the game lists and numbers them; a match map's computer units in its .FIT (MCMatchUnitsText);
// and the script's part that brings in the units that come in at a time.

namespace
{
    /// <summary>The caption of the writers' error messages.</summary>
    const char* const ERROR_TITLE = "Error";
    /// <summary>The file number of the .FIT, and of the .ABL while the script is written.</summary>
    inline constexpr int FIT_FILE = 2;
    inline constexpr int SCRIPT_FILE = 2;
    /// <summary>The Alignment of 1998's trains' rows, which the editor never writes and a match map doesn't take.</summary>
    const char* const TRAIN_ALIGNMENT = "aTrain";
    /// <summary>The brain of a unit whose row names none: a single-player mission's computer units' (never "pbrain").</summary>
    const char* const DEFAULT_BRAIN = "attackbrain";
    /// <summary>The Vehicles table's VehicleType of an elemental.</summary>
    inline constexpr long ELEMENTAL_VEHICLE_TYPE = 3;
    /// <summary>The control data of a mech, a vehicle and an elemental (the .FIT's ControlDataType).</summary>
    inline constexpr uint32_t MECH_CONTROL_DATA = 1;
    inline constexpr uint32_t VEHICLE_CONTROL_DATA = 2;
    inline constexpr uint32_t ELEMENTAL_CONTROL_DATA = 3;
    /// <summary>The digits of a pilot's id in the profile named after it ("PMW00042").</summary>
    inline constexpr int PILOT_ID_DIGITS = 5;
    /// <summary>The indent of the script's lines in its main code, and of the lines inside an if.</summary>
    const char* const SCRIPT_INDENT = "            ";
    const char* const SCRIPT_INNER_INDENT = "                  ";

    /// <summary>The text of <paramref name="value"/> as the .FIT writer prints a string.</summary>
    std::string textOf(const COleVariant& value)
    {
        return static_cast<LPCTSTR>(Vb::CStr(value));
    }

    /// <summary>Whether <paramref name="value"/> is Null or blank.</summary>
    bool isBlank(const COleVariant& value)
    {
        return Vb::IsNull(value) || Vb::Eq(Vb::Trim(value), Vb::String(""));
    }

    /// <summary>The number <paramref name="value"/> holds; 0 for Null.</summary>
    double number(const COleVariant& value)
    {
        if (Vb::IsNull(value))
        {
            return 0.0;
        }

        COleVariant converted(value);
        converted.ChangeType(VT_R8);
        return converted.dblVal;
    }

    /// <summary>The message for a row's <paramref name="what"/> <paramref name="id"/> missing from the database.</summary>
    CString notFound(const char* what, const COleVariant& id, short missionId)
    {
        return CString(what) + " " + Vb::CStr(id) + " not found in database. [" + Vb::CStr(missionId) + "]";
    }
}

bool FitAbl::readMissionUnits(short missionId, std::vector<MCMissionUnit>& units)
{
    const CString missionText = Vb::CStr(missionId);
    FitAblRecordset rows(database);
    rows.OpenDynaset("SELECT * FROM [MissionAssignments] WHERE [MissionID] = " + missionText +
                     " ORDER BY [ALIGNMENT] DESC, [FORCEGROUP] ASC, [Role] ASC");
    FitAblRecordset mechTable(database);
    mechTable.OpenDynaset("Mechs");
    FitAblRecordset vehicleTable(database);
    vehicleTable.OpenDynaset("Vehicles");
    FitAblRecordset pilotTable(database);
    pilotTable.OpenDynaset("NewMW");
    units.clear();

    for (rows.FindFirst("[MissionID] = " + missionText); !rows.noMatch; rows.FindNext("[MissionID] = " + missionText))
    {
        const std::string alignment = textOf(rows["Alignment"]);

        if (alignment == TRAIN_ALIGNMENT)
        {
            continue;
        }

        MCMissionUnit unit;
        unit.Slot = {
            .Side = MCUnitSideOf(alignment), .Group = Vb::CInt(rows["ForceGroup"]) - 1, .Role = Vb::CInt(rows["Role"])};

        // The pilot: its profile file, or "PMW" and its id in five digits; the brain the row names, or the default.
        const COleVariant pilotId = rows["MWID"];

        if (!Vb::IsNull(pilotId))
        {
            pilotTable.FindFirst("[MWID] = " + Vb::CStr(pilotId));
        }

        if (Vb::IsNull(pilotId) || pilotTable.noMatch)
        {
            Vb::MsgBox(notFound("MWID", pilotId, missionId), Vb::MSGBOX_CRITICAL, ERROR_TITLE);
            return false;
        }

        if (const COleVariant file = pilotTable["FITFileName"]; !isBlank(file))
        {
            unit.Profile = textOf(file);
        }
        else
        {
            CString profile;
            profile.Format("PMW%0*ld", PILOT_ID_DIGITS, Vb::CLng(pilotId));
            unit.Profile = static_cast<LPCTSTR>(profile);
        }

        const COleVariant brain = rows["BrainFile"];
        unit.Brain = isBlank(brain) ? DEFAULT_BRAIN : textOf(brain);

        // The mech or vehicle: its object number, control data, profile and name, as the single-player parts'.
        const COleVariant mechId = rows["MechID"];
        const COleVariant vehicleId = rows["VehicleID"];

        if (!Vb::IsNull(mechId) && Vb::Ne(mechId, Vb::Integer(0)))
        {
            mechTable.FindFirst("[ID] = " + Vb::CStr(mechId));

            if (mechTable.noMatch)
            {
                Vb::MsgBox(notFound("MechID", mechId, missionId), Vb::MSGBOX_CRITICAL, ERROR_TITLE);
                return false;
            }

            unit.ObjectNumber = static_cast<uint32_t>(Vb::CLng(mechTable["ObjectNumber"]));
            unit.ControlDataType = MECH_CONTROL_DATA;
            const COleVariant file = mechTable["FITFileName"];
            unit.ObjectProfile = isBlank(file) ? "PM" + textOf(mechTable["ID"]) : textOf(file);
            unit.TypeName = textOf(mechTable["Name"]);
        }
        else if (!Vb::IsNull(vehicleId) && Vb::Ne(vehicleId, Vb::Integer(0)))
        {
            vehicleTable.FindFirst("[VehicleID] = " + Vb::CStr(vehicleId));

            if (vehicleTable.noMatch)
            {
                Vb::MsgBox(notFound("VehicleID", vehicleId, missionId), Vb::MSGBOX_CRITICAL, ERROR_TITLE);
                return false;
            }

            unit.ObjectNumber = static_cast<uint32_t>(Vb::CLng(vehicleTable["TypeID"]));
            unit.ControlDataType = Vb::CLng(vehicleTable["VehicleType"]) == ELEMENTAL_VEHICLE_TYPE
                                       ? ELEMENTAL_CONTROL_DATA
                                       : VEHICLE_CONTROL_DATA;
            const COleVariant file = vehicleTable["FITFileName"];
            unit.ObjectProfile = isBlank(file) ? "PV" + textOf(vehicleTable["VehicleID"]) : textOf(file);
            unit.TypeName = textOf(vehicleTable["Name"]);
        }
        else
        {
            Vb::MsgBox("No MechID or VehicleID has been assigned. [" + missionText + "]", Vb::MSGBOX_CRITICAL,
                       ERROR_TITLE);
            return false;
        }

        unit.X = number(rows["XCoordinate"]);
        unit.Y = number(rows["YCoordinate"]);
        unit.Rotation = number(rows["Rotation"]);
        const COleVariant entryTime = rows["EntryTime"];
        unit.Entry = MCUnitEntryOf(Vb::IsTrue(rows["Exists"]), Vb::IsNull(entryTime) ? 0 : Vb::CLng(entryTime));
        units.push_back(std::move(unit));
    }

    return true;
}

bool FitAbl::writeMatchUnits(short missionId, const COleVariant& brainParameterFile)
{
    VbFile& fit = files[FIT_FILE];
    std::vector<MCMissionUnit> units;

    if (!readMissionUnits(missionId, units))
    {
        return false;
    }

    if (units.empty())
    {
        return true;
    }

    const MCMissionUnitsText written =
        MCMatchUnitsText(units, Vb::IsNull(brainParameterFile) ? std::string() : textOf(brainParameterFile));

    if (!written.Error.empty())
    {
        Vb::MsgBox(written.Error.c_str(), Vb::MSGBOX_CRITICAL, ERROR_TITLE);
        return false;
    }

    // A blank line after [Campaign], then the blocks' lines; the text ends with a line break.
    fit.Line();
    size_t start = 0;

    for (size_t end = written.Text.find('\n'); end != std::string::npos; end = written.Text.find('\n', start))
    {
        fit.Line(written.Text.substr(start, end - start).c_str());
        start = end + 1;
    }

    return true;
}

bool FitAbl::writeUnitEntries(short missionId, bool match)
{
    std::vector<MCMissionUnit> units;

    if (!readMissionUnits(missionId, units))
    {
        return false;
    }

    std::vector<MCUnitSlot> slots;

    for (const MCMissionUnit& unit : units)
    {
        slots.push_back(unit.Slot);
    }

    // The units that come in at a time, by the time (a check, a flag and, in a match, a message each).
    const std::vector<int32_t> partIds = MCUnitPartIds(slots, match);
    std::map<int32_t, std::vector<int32_t>> comingIn;

    for (size_t index = 0; index < units.size(); index++)
    {
        if (units[index].Entry > 0 && partIds[index] >= 0)
        {
            comingIn[units[index].Entry].push_back(partIds[index]);
        }
    }

    if (comingIn.empty())
    {
        return true;
    }

    VbFile& script = files[SCRIPT_FILE];
    script.Line(CString(SCRIPT_INDENT) + "//---------------------------------------");
    script.Line(CString(SCRIPT_INDENT) + "// Units Coming In");
    script.Line(CString(SCRIPT_INDENT) + "//---------------------------------------");

    for (const auto& [seconds, parts] : comingIn)
    {
        const CString flag = "UnitsIn_" + CString(std::to_string(seconds).c_str());
        addVariable("static boolean", flag, "FALSE");
        script.Line(CString(SCRIPT_INDENT) + "if ((NOT " + flag +
                    ") AND (gametime >= " + std::to_string(seconds).c_str() + ".0)) then");

        if (match)
        {
            // Every game creates them (objectCreate makes a unit in its own game only), through handleMessage.
            short messageCode = 0;
            bool first = true;

            for (const int32_t partId : parts)
            {
                messageCode =
                    addMultiplayerEvent("objectCreate(" + CString(std::to_string(partId).c_str()) + ");", first);
                first = false;
            }

            messageCode = addMultiplayerEvent(flag + " = TRUE;", false);
            script.Line(CString(SCRIPT_INNER_INDENT) + "sendMessage(" + Vb::CStr(messageCode) + ",0);");
            script.Line(CString(SCRIPT_INNER_INDENT) + "handleMessage;");
        }
        else
        {
            for (const int32_t partId : parts)
            {
                script.Line(CString(SCRIPT_INNER_INDENT) + "objectCreate(" + std::to_string(partId).c_str() + ");");
            }

            script.Line(CString(SCRIPT_INNER_INDENT) + flag + " = TRUE;");
        }

        script.Line(CString(SCRIPT_INDENT) + "endif;");
    }

    script.Line();
    return true;
}
