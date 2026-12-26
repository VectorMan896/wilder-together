#pragma once
// Smooth playback of the partner's poses. They come about 30 times a second, unevenly (network jitter, bursts), while
// the game draws 60-140 frames a second: placing the body only when one arrives makes it stutter.
//
// The timeline keeps the last poses by sequence number and plays them back a few poses behind the newest one
// (kDelayPoses, about 100 ms), interpolating between the two around the play position every frame. The play position
// runs at the sender's pace (kPoseMs a pose) and speeds up or slows down a little to keep that distance, so jitter
// and a sender a bit faster or slower than 30/s do not make it run dry or fall behind. Missing poses (lost, or merged
// by the receiver) are bridged by their neighbours.
#include <cstdint>
#include <deque>

#include "net/pose.hpp"

namespace ds2coop::net {

// Rotation between a and b (columns right, forward, up) at t 0..1, kept square.
void BlendRot(const float* a, const float* b, float t, float* out);

class PoseTimeline {
public:
    static constexpr double kPoseMs = 33.0;      // the sender's pose interval
    static constexpr double kDelayPoses = 3.0;   // how far behind the newest pose it plays
    static constexpr double kSnapPoses = 15.0;   // further off than this: jump to the target instead of catching up

    void Reset();
    // A received pose; older or repeated ones are ignored. A pose with no character clears the timeline.
    void Add(const Pose& pose);
    // Advances the play position by dt_ms and writes the interpolated pose. False while there is nothing to play.
    // *from_seq gets the sequence number of the pose at or just before the play position.
    bool Sample(double dt_ms, Pose* out, std::uint32_t* from_seq = nullptr);
    bool empty() const { return poses_.empty(); }

private:
    std::deque<Pose> poses_;  // oldest first, increasing seq
    double play_ = 0;         // play position, in poses after poses_.front().seq
};

}  // namespace ds2coop::net
