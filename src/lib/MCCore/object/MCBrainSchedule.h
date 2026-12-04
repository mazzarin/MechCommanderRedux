#pragma once

/// <summary>
/// Port-only (SPEC-unit-ai.md's "When pilots think"): which frame each pilot's brain runs on. The original runs a
/// pilot's brain on the first frame at or after its due time, every 2 s (<c>BrainUpdateFrequency</c>), in ten slots
/// 0.2 s apart by the order the pilots were made: at its 15 frames a second a slot's pilots think within one tick, and
/// above it they still all think on one frame, which then takes a few times one pilot's work.
/// </summary>
/// <remarks>
/// Here a brain that falls due runs on the first frame no other brain runs on, or on the frame after which it would be
/// 1/15 s late (the next frame starting at or after its due time plus 1/15 s, by this frame's length), whichever is
/// first. So it runs within the tick it would have run in at 15 frames a second. A frame on which a pilot asked about
/// the frame before is late is left to the late: a brain that could wait doesn't run on it, though it updates first.
/// Pilots due together run in the order they update, as in the original; the next run counts from the due time, as in
/// the original. At 15 frames a second or fewer every brain is a tick late as it falls due, so it runs on the frame it
/// runs on in the original.
/// </remarks>
class MCBrainSchedule
{
public:
    /// <summary>
    /// A pilot's turn on frame <paramref name="frame"/> (starting at <paramref name="time"/>, <paramref name="length"/>
    /// long): whether its brain, due at <paramref name="due"/>, runs now. Asked once a frame of each pilot with a brain
    /// to run, in the order they update. <paramref name="every"/> is the seconds from this due time to the next, which
    /// the frame after reads if the brain runs now.
    /// </summary>
    bool Runs(int32_t frame, float time, float length, float due, float every);

    /// <summary>
    /// Whether a brain due at <paramref name="due"/> is late on the frame starting at <paramref name="time"/>,
    /// <paramref name="length"/> long: it is due, and the next frame would start a tick or more after its due time.
    /// </summary>
    static bool Late(float time, float length, float due);

private:
    /// <summary>The frame last asked about.</summary>
    int32_t _Frame = -1;
    /// <summary>A brain has run on <see cref="_Frame"/>.</summary>
    bool _Ran = false;
    /// <summary>A pilot asked about on the frame before is late on <see cref="_Frame"/>: its brain runs on it.</summary>
    bool _LateDue = false;
    /// <summary>The earliest due time the pilots asked about on <see cref="_Frame"/> leave for the frame after.</summary>
    float _NextDue = std::numeric_limits<float>::infinity();
};
