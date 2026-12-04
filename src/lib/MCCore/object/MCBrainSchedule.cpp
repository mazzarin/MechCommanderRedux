#include "stdafx.h"
#include "object/MCBrainSchedule.h"
#include "main/MCMissionGlobals.h"

auto MCBrainSchedule::Late(float time, float length, float due) -> bool
{
    // A frame of the original's tick or longer: every brain due is as late as waiting can make it.
    return due <= time && (LockedFrameLength <= length || due + LockedFrameLength <= time + length);
}

auto MCBrainSchedule::Runs(int32_t frame, float time, float length, float due, float every) -> bool
{
    if (frame != _Frame)
    {
        // The frame's first pilot: whether a pilot of the frame before is late on this one (the earliest due is, if
        // any is), so that a brain that could wait leaves this frame to it.
        _LateDue = frame == _Frame + 1 && Late(time, length, _NextDue);
        _Frame = frame;
        _Ran = false;
        _NextDue = std::numeric_limits<float>::infinity();
    }

    const bool runs = due <= time && (Late(time, length, due) || (!_Ran && !_LateDue));
    _Ran = _Ran || runs;
    _NextDue = std::min(_NextDue, runs ? every + due : due);
    return runs;
}
