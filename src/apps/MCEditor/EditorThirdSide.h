#pragma once

#include "network/MCMapNeeds.h"
#include "network/MCMatchFeatures.h"

#include <string>

// Port-only (Redux HD; the workspace's SPEC-editor.md, "The third side"): a match map's third side as its NewMissions
// row keeps it (FitAblSchema.h's port columns): its name, ThirdSide (empty for Renegades), and whom it fights,
// ThirdSideAlly.

/// <summary>ThirdSideAlly: the third side fights both teams.</summary>
inline constexpr long THIRD_SIDE_ALLY_NONE = 0;
/// <summary>ThirdSideAlly: the third side fights alongside Team 1 (MCThirdSide::Ally 0).</summary>
inline constexpr long THIRD_SIDE_ALLY_TEAM1 = 1;
/// <summary>ThirdSideAlly: the third side fights alongside Team 2 (MCThirdSide::Ally 1).</summary>
inline constexpr long THIRD_SIDE_ALLY_TEAM2 = 2;

/// <summary>The third side a NewMissions row's ThirdSide (<paramref name="name"/>) and ThirdSideAlly give.</summary>
inline MCThirdSide ThirdSideOfColumns(const char* name, long ally)
{
    MCThirdSide side;
    side.Name = MCThirdSideNameOf(name);

    if (ally == THIRD_SIDE_ALLY_TEAM1 || ally == THIRD_SIDE_ALLY_TEAM2)
    {
        side.Ally = static_cast<int32_t>(ally - THIRD_SIDE_ALLY_TEAM1);
    }

    return side;
}

/// <summary>The ThirdSide column of <paramref name="side"/>: its name, empty for Renegades.</summary>
inline std::string ThirdSideNameColumn(const MCThirdSide& side)
{
    return side.Name == MCRenegadesName ? std::string() : side.Name;
}

/// <summary>The ThirdSideAlly column of <paramref name="side"/>.</summary>
inline long ThirdSideAllyColumn(const MCThirdSide& side)
{
    return side.Ally.has_value() ? THIRD_SIDE_ALLY_TEAM1 + *side.Ally : THIRD_SIDE_ALLY_NONE;
}
