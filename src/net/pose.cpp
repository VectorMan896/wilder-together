#include "net/pose.hpp"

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
    for (double v : p.pos)
        if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
    for (float v : p.rot)
        if (!std::isfinite(v) || std::fabs(v) > 2.0f) return false;  // unit vectors
    *out = p;
    if (anim) *anim = in.subspan(kPoseSize);
    return true;
}

}  // namespace ds2coop::net
