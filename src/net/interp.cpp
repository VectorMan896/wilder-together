#include "net/interp.hpp"

#include <algorithm>
#include <cmath>

namespace ds2coop::net {

namespace {

constexpr std::uint32_t kRestartGap = 64;  // a sequence jump this big (2 s): the partner's session started over
constexpr std::size_t kMaxPoses = 128;

// Offset of b after a, in poses (sequence numbers wrap around).
double After(std::uint32_t a, std::uint32_t b) { return static_cast<double>(static_cast<std::uint32_t>(b - a)); }

bool Normalize(float v[3]) {
    const float n = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (!(n > 1e-6f)) return false;
    for (int i = 0; i < 3; ++i) v[i] /= n;
    return true;
}

}  // namespace

// Forward and up blended, made square again, right = forward x up.
void BlendRot(const float* a, const float* b, float t, float* out) {
    float f[3], u[3];
    for (int i = 0; i < 3; ++i) {
        f[i] = a[3 + i] + (b[3 + i] - a[3 + i]) * t;
        u[i] = a[6 + i] + (b[6 + i] - a[6 + i]) * t;
    }
    if (!Normalize(u)) return (void)std::copy(b, b + 9, out);
    const float d = f[0] * u[0] + f[1] * u[1] + f[2] * u[2];
    for (int i = 0; i < 3; ++i) f[i] -= u[i] * d;
    if (!Normalize(f)) return (void)std::copy(b, b + 9, out);
    const float r[3] = {f[1] * u[2] - f[2] * u[1], f[2] * u[0] - f[0] * u[2], f[0] * u[1] - f[1] * u[0]};
    for (int i = 0; i < 3; ++i) out[i] = r[i], out[3 + i] = f[i], out[6 + i] = u[i];
}

void PoseTimeline::Reset() {
    poses_.clear();
    play_ = 0;
}

void PoseTimeline::Add(const Pose& pose) {
    if (!(pose.flags & Pose::kHasEntity)) return Reset();
    if (!poses_.empty()) {
        const std::uint32_t newest = poses_.back().seq;
        const bool newer = PoseNewer(pose.seq, newest);
        const std::uint32_t gap = newer ? pose.seq - newest : newest - pose.seq;
        if (gap > kRestartGap)
            Reset();
        else if (!newer)
            return;  // late or repeated
    }
    poses_.push_back(pose);
    while (poses_.size() > kMaxPoses) {
        const double step = After(poses_[0].seq, poses_[1].seq);
        poses_.pop_front();
        play_ = std::max(0.0, play_ - step);
    }
}

bool PoseTimeline::Sample(double dt_ms, Pose* out, std::uint32_t* from_seq) {
    if (poses_.empty()) return false;
    const double newest = After(poses_.front().seq, poses_.back().seq);
    const double target = std::max(0.0, newest - kDelayPoses);
    const double err = target - play_;
    if (std::fabs(err) > kSnapPoses)
        play_ = target;
    else
        play_ += std::max(0.0, dt_ms) / kPoseMs * (1.0 + std::clamp(err * 0.1, -0.25, 0.25));
    play_ = std::clamp(play_, 0.0, newest);
    // Poses wholly behind the play position are no longer needed.
    while (poses_.size() > 2 && After(poses_[0].seq, poses_[1].seq) <= play_) {
        play_ -= After(poses_[0].seq, poses_[1].seq);
        poses_.pop_front();
    }
    std::size_t i = 0;
    while (i + 1 < poses_.size() && After(poses_[0].seq, poses_[i + 1].seq) <= play_) ++i;
    const Pose& a = poses_[i];
    *out = a;
    if (from_seq) *from_seq = a.seq;
    if (i + 1 < poses_.size()) {
        const Pose& b = poses_[i + 1];
        const double span = After(a.seq, b.seq);
        const double t = std::clamp((play_ - After(poses_[0].seq, a.seq)) / span, 0.0, 1.0);
        for (int k = 0; k < 3; ++k) out->pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * t;
        BlendRot(a.rot, b.rot, static_cast<float>(t), out->rot);
        if (a.flags & b.flags & Pose::kSeated) {
            for (int k = 0; k < 3; ++k) out->seat.at[k] = a.seat.at[k] + (b.seat.at[k] - a.seat.at[k]) * static_cast<float>(t);
            BlendRot(a.seat.rot, b.seat.rot, static_cast<float>(t), out->seat.rot);
        }
    }
    return true;
}

}  // namespace ds2coop::net
