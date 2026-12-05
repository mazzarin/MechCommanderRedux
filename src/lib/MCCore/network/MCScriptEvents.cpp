// Plain C++, built without the precompiled header (MCCore.vcxproj, src/mac's MC_CORE_NO_PCH): the map editor builds it
// too (MCEditor.vcxproj).

#include "network/MCScriptEvents.h"

#include <format>

namespace
{
    /// <summary>The columns handleMessage's lines start at: a code's case, an event's own lines in it, a shared code's
    /// places and their events' lines.</summary>
    constexpr int32_t CaseColumn = 18;
    constexpr int32_t CaseBodyColumn = 24;
    constexpr int32_t PlaceColumn = 30;
    constexpr int32_t PlaceBodyColumn = 36;

    /// <summary>The lines that end the case of <paramref name="code"/>, the last event's, with its places' switch.</summary>
    void AddEndOf(const MCScriptEventCode& code, std::vector<MCScriptLine>& lines)
    {
        if (code.Place)
        {
            lines.push_back({PlaceBodyColumn, "endcase;"});
            lines.push_back({CaseBodyColumn, "endswitch;"});
        }

        lines.push_back({CaseBodyColumn, "endcase;"});
        lines.push_back({});
    }

    /// <summary>
    /// A shared code's case start, after its label: the parameter split into the event's place (in MsgCode, whose
    /// switch has already chosen this case) and its own value (back in MsgParams), and the switch on the place.
    /// </summary>
    void AddSharedStart(std::vector<MCScriptLine>& lines)
    {
        using namespace MCScriptEvents;
        lines.push_back(
            {CaseBodyColumn, std::format("// Events share this code: MsgParams + {} is {} times the event's "
                                         "place, plus its own value + {}.",
                                         ParamLimit, ParamValues, ParamOffset)});
        lines.push_back({CaseBodyColumn, std::format("MsgParams = MsgParams + {};", ParamLimit)});
        lines.push_back({CaseBodyColumn, std::format("MsgCode = MsgParams / {};", ParamValues)});
        lines.push_back(
            {CaseBodyColumn, std::format("MsgParams = (MsgParams MOD {}) - {};", ParamValues, ParamOffset)});
        lines.push_back({CaseBodyColumn, "switch (MsgCode)"});
    }
}

std::optional<MCScriptEventCode> MCScriptEventCodeOf(int32_t event)
{
    using namespace MCScriptEvents;

    if (event < 1 || event > MaxEvents)
    {
        return std::nullopt;
    }

    if (event <= LastOwnCode)
    {
        return MCScriptEventCode{.Code = event};
    }

    const int32_t shared = event - LastOwnCode - 1;
    return MCScriptEventCode{.Code = LastOwnCode + 1 + shared / EventsPerSharedCode,
                             .Place = shared % EventsPerSharedCode};
}

std::string MCScriptEventSend(int32_t event, std::string_view param)
{
    using namespace MCScriptEvents;
    const std::optional<MCScriptEventCode> code = MCScriptEventCodeOf(event);

    if (!code)
    {
        return std::format("sendMessage({},{})", NoCode, param);
    }

    if (!code->Place)
    {
        return std::format("sendMessage({},{})", code->Code, param);
    }

    // Unpacked by AddSharedStart's lines: + ParamLimit, then / ParamValues for the place and MOD for the value.
    const int32_t packed = *code->Place * ParamValues + ParamOffset - ParamLimit;
    return std::format("sendMessage({},({}){:+})", code->Code, param, packed);
}

int32_t MCScriptEventCases::Open(std::vector<MCScriptLine>& lines)
{
    const std::optional<MCScriptEventCode> next = MCScriptEventCodeOf(_Events + 1);

    if (!next)
    {
        _LeftOut++;
        return 0;
    }

    const std::optional<MCScriptEventCode> last = MCScriptEventCodeOf(_Events);

    if (next->Place && last && last->Code == next->Code)
    {
        lines.push_back({PlaceBodyColumn, "endcase;"});
    }
    else
    {
        if (last)
        {
            AddEndOf(*last, lines);
        }

        lines.push_back({CaseColumn, std::format("Case {}:", next->Code)});
        lines.push_back({});

        if (next->Place)
        {
            AddSharedStart(lines);
        }
    }

    if (next->Place)
    {
        lines.push_back({PlaceColumn, std::format("case {}:", *next->Place)});
    }

    return ++_Events;
}

std::vector<MCScriptLine> MCScriptEventCases::Close() const
{
    std::vector<MCScriptLine> lines;

    if (const std::optional<MCScriptEventCode> last = MCScriptEventCodeOf(_Events))
    {
        AddEndOf(*last, lines);
    }

    return lines;
}

int32_t MCScriptEventCases::BodyColumn() const
{
    const std::optional<MCScriptEventCode> last = MCScriptEventCodeOf(_Events);
    return last && last->Place ? PlaceBodyColumn : CaseBodyColumn;
}
