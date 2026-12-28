#include "net/pose.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ds2coop::net {

void EncodePose(const Pose& pose, std::uint8_t out[kPoseSize], std::uint8_t type) {
    out[0] = type;
    out[1] = pose.flags & ~Pose::kElsewhere;
    out[2] = pose.player;
    out[3] = 0;
    std::memcpy(out + 4, &pose.seq, 4);  // x64 Windows: the machine order is already little-endian
    std::memcpy(out + 8, pose.pos, 24);
    std::memcpy(out + 32, pose.rot, 36);
    std::memcpy(out + 68, &pose.area, 2);
    std::int16_t seat[12] = {};
    const auto pack = [](float v, float scale) { return static_cast<std::int16_t>(std::lround(std::clamp(v * scale, -32767.0f, 32767.0f))); };
    if (pose.flags & Pose::kSeated) {
        for (int i = 0; i < 3; ++i) seat[i] = pack(pose.seat.at[i], 1000);
        for (int i = 0; i < 9; ++i) seat[3 + i] = pack(pose.seat.rot[i], 32767);
    }
    std::memcpy(out + 70, seat, sizeof(seat));
}

bool DecodePose(std::span<const std::uint8_t> in, Pose* out, std::span<const std::uint8_t>* anim) {
    const bool plain = in.size() == kPoseSize && in[0] == kMsgPose;
    const bool with_anim = in.size() > kPoseSize && in[0] == kMsgPoseAnim;
    if (!plain && !with_anim) return false;
    Pose p;
    p.flags = in[1] & ~Pose::kElsewhere;
    p.player = in[2];
    std::memcpy(&p.seq, in.data() + 4, 4);
    std::memcpy(p.pos, in.data() + 8, 24);
    std::memcpy(p.rot, in.data() + 32, 36);
    std::memcpy(&p.area, in.data() + 68, 2);
    std::int16_t seat[12];
    std::memcpy(seat, in.data() + 70, sizeof(seat));
    if (p.flags & Pose::kSeated) {
        for (int i = 0; i < 3; ++i) p.seat.at[i] = seat[i] / 1000.0f;
        for (int i = 0; i < 9; ++i) p.seat.rot[i] = seat[3 + i] / 32767.0f;
        const auto unit = [&](int row) { return std::fabs(std::hypot(p.seat.rot[row], p.seat.rot[row + 1], p.seat.rot[row + 2]) - 1) < 0.1f; };
        if (!unit(0) || !unit(3) || !unit(6)) p.flags &= ~Pose::kSeated, p.seat = {};
    }
    for (double v : p.pos)
        if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
    for (float v : p.rot)
        if (!std::isfinite(v) || std::fabs(v) > 2.0f) return false;  // unit vectors
    *out = p;
    if (anim) *anim = in.subspan(kPoseSize);
    return true;
}

}  // namespace ds2coop::net
