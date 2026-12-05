#pragma once

// Port-only (Redux HD; the workspace's SPEC-editor.md, "Saving"): the codes a match map's script events travel under.
// The map editor gives each event (a structure captured, a gate locked, a crate picked up) a case of the script's
// handleMessage, which every game in the match runs when the host's script sends it (ABL's sendMessage: its code in 8
// bits, 250 to 255 the alarms' and the end music's, and a parameter of -32000 to 32000;
// MCWorldStateChunk::BuildMissionScriptMessage). 1998's editor stopped at 249 events, writing the rest's lines into the
// last case. Here events past the codes they can have alone share codes, the parameter carrying which and the event's
// own value. Only the standard library: the map editor builds it (MCEditor.vcxproj), and mc_tests tests it on every
// platform.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace MCScriptEvents
{
    /// <summary>The last code an event can use: 250 to 255 are the alarms' and the end music's.</summary>
    inline constexpr int32_t LastCode = 249;
    /// <summary>The codes the events past the rest share (the last ones).</summary>
    inline constexpr int32_t SharedCodes = 10;
    /// <summary>The last code an event has to itself: 239.</summary>
    inline constexpr int32_t LastOwnCode = LastCode - SharedCodes;
    /// <summary>
    /// The values an event's own parameter can take in a shared code, -128 to 127: the editor's events send 0, a side,
    /// or a crate's (commander + 1) * 10 + strike type.
    /// </summary>
    inline constexpr int32_t ParamValues = 256;
    /// <summary>What an event's own parameter is raised by in a shared code, to start at 0.</summary>
    inline constexpr int32_t ParamOffset = ParamValues / 2;
    /// <summary>A script message's parameter: -32000 to 32000 (MCWorldStateChunk's).</summary>
    inline constexpr int32_t ParamLimit = 32000;
    /// <summary>The events one shared code carries: 250.</summary>
    inline constexpr int32_t EventsPerSharedCode = (2 * ParamLimit + 1) / ParamValues;
    /// <summary>The most events a script: 2,739.</summary>
    inline constexpr int32_t MaxEvents = LastOwnCode + SharedCodes * EventsPerSharedCode;
    /// <summary>The code an event left out for want of room sends: no case runs it.</summary>
    inline constexpr int32_t NoCode = 0;
}

/// <summary>Where an event travels: its code and, in a shared code, its place there (from 0).</summary>
struct MCScriptEventCode
{
    int32_t Code = MCScriptEvents::NoCode;
    std::optional<int32_t> Place;

    bool operator==(const MCScriptEventCode&) const = default;
};

/// <summary>Where event <paramref name="event"/> (from 1) travels; none past MCScriptEvents::MaxEvents or below 1.</summary>
std::optional<MCScriptEventCode> MCScriptEventCodeOf(int32_t event);

/// <summary>
/// The call that sends event <paramref name="event"/> with <paramref name="param"/> (an expression of its own value,
/// -128 to 127), without its ";": "sendMessage(code,param)", or in a shared code the parameter carrying its place and
/// value. An event left out (none) sends MCScriptEvents::NoCode, which nothing runs.
/// </summary>
std::string MCScriptEventSend(int32_t event, std::string_view param);

/// <summary>A line of handleMessage: the column it starts at (1-based, VB's Tab; 0 for an empty line) and its text.</summary>
struct MCScriptLine
{
    int32_t Column = 0;
    std::string Text;

    bool operator==(const MCScriptLine&) const = default;
};

/// <summary>
/// handleMessage's cases as the editor adds events: the lines that end the last event and start the next, and the
/// column an event's own lines go in. An event with a code to itself is a case of handleMessage's switch on the code;
/// a shared code's case unpacks the parameter and switches on the event's place.
/// </summary>
class MCScriptEventCases
{
public:
    /// <summary>Starts the next event, adding the lines that end the last one and start it to <paramref name="lines"/>.</summary>
    /// <returns>Its number (from 1), or 0 when there's no room: it's left out, and nothing is added.</returns>
    int32_t Open(std::vector<MCScriptLine>& lines);

    /// <summary>The lines that end the last event (none when there are none), for the end of handleMessage's switch.</summary>
    std::vector<MCScriptLine> Close() const;

    /// <summary>The column the event started last starts its own lines at.</summary>
    int32_t BodyColumn() const;

    /// <summary>The events started.</summary>
    int32_t Events() const { return _Events; }

    /// <summary>The events left out for want of room.</summary>
    int32_t LeftOut() const { return _LeftOut; }

private:
    int32_t _Events = 0;
    int32_t _LeftOut = 0;
};
