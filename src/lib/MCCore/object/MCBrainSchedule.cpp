#include "stdafx.h"
#include "object/MCBrainSchedule.h"
#include "main/MCMissionGlobals.h"
#include <algorithm>
#include <cmath>

namespace
{
    /// <summary>The most frames <see cref="MCBrainSchedule::FramesLeft"/> counts (no pilot due: never late).</summary>
    constexpr int32_t MaxFramesLeft = 1 << 20;
}

auto MCBrainSchedule::Late(float time, float length, float due) -> bool
{
    // A frame of the original's tick or longer: every brain due is as late as waiting can make it.
    return due <= time && (LockedFrameLength <= length || due + LockedFrameLength <= time + length);
}

auto MCBrainSchedule::FramesLeft(float time, float length, float due) -> int32_t
{
    // A brain is late on the frame after which the next would start a tick or more after its due time. A thousandth of
    // a frame's float error never counts a frame more.
    constexpr float Slack = 1e-3f;

    if (length <= 0.0f)
    {
        return 1;
    }

    const float frames = std::ceil((due + LockedFrameLength - time) / length - Slack);
    return frames < 1.0f ? 1 : static_cast<int32_t>(std::min(frames, static_cast<float>(MaxFramesLeft)));
}

auto MCBrainSchedule::Share(float time, float length, std::span<float> waiting) -> int32_t
{
    std::ranges::sort(waiting);
    int32_t share = 1;

    for (size_t i = 0; i < waiting.size(); ++i)
    {
        const int32_t brains = static_cast<int32_t>(i) + 1;
        const int32_t frames = FramesLeft(time, length, waiting[i]);
        share = std::max(share, (brains + frames - 1) / frames);
    }

    return share;
}

auto MCBrainSchedule::Runs(int32_t frame, float time, float length, float due, float every) -> bool
{
    if (frame != _Frame)
    {
        // The frame's first pilot: whether a pilot of the frame before is late on this one (the earliest due is, if
        // any is), so that a brain that could wait leaves this frame to it. Port-only (Redux HD): and how many brains
        // that could wait it runs: one, or in a MoreUnits match its share of the pilots the frame before left waiting
        // (one where one a frame keeps them in time).
        const bool next = frame == _Frame + 1;
        _LateDue = next && Late(time, length, _NextDue);
        _Budget = next && _Spread ? Share(time, length, _Waiting) : 1;
        _Frame = frame;
        _Ran = 0;
        _Waiting.clear();
        _NextDue = std::numeric_limits<float>::infinity();
    }

    const bool runs = due <= time && (Late(time, length, due) || (_Ran < _Budget && !_LateDue));
    _Ran += runs ? 1 : 0;

    if (_Spread && !runs && due <= time)
    {
        _Waiting.push_back(due);
    }

    _NextDue = std::min(_NextDue, runs ? every + due : due);
    return runs;
}
