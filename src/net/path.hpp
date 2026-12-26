#pragma once
// Smooth playback of a vehicle: places stamped with the sender's own clock (ms), played kPathDelayMs behind the newest
// one and interpolated, position and rotation. The arrival times, uneven by a network round and a frame, are not used.
#include <algorithm>
#include <cmath>
#include <deque>

#include "net/interp.hpp"
#include "net/truck.hpp"

namespace ds2coop::net {

struct PathPoint {
    double ms = 0;
    double pos[3] = {};
    float rot[9] = {};
    Truck truck{};
};

class Path {
public:
    static constexpr double kDelayMs = 120.0, kSnapMs = 600.0;
    void Reset() { points_.clear(); }
    void Add(const PathPoint& p) {
        if (!std::isfinite(p.ms)) return;
        if (!points_.empty()) {
            const double gap = p.ms - points_.back().ms;
            if (gap <= 0 && gap > -5000) return;         // late or repeated
            if (gap < 0 || gap > 5000) points_.clear();  // another run of that game, or a long pause
        }
        if (points_.empty()) play_ = p.ms;
        points_.push_back(p);
        if (points_.size() > 64) points_.pop_front();
    }
    // Advances by dt_ms of this game's time. False while nothing came.
    bool Sample(double dt_ms, PathPoint* out) {
        if (points_.empty()) return false;
        const double err = points_.back().ms - kDelayMs - play_;
        if (std::fabs(err) > kSnapMs) play_ += err;
        else play_ += std::max(0.0, dt_ms) * (1.0 + std::clamp(err / 400.0, -0.25, 0.25));
        play_ = std::clamp(play_, points_.front().ms, points_.back().ms);
        while (points_.size() > 2 && points_[1].ms <= play_) points_.pop_front();
        *out = points_[0];
        if (points_.size() > 1) {
            const PathPoint &a = points_[0], &b = points_[1];
            const double t = std::clamp((play_ - a.ms) / (b.ms - a.ms), 0.0, 1.0);
            for (int k = 0; k < 3; ++k) out->pos[k] = a.pos[k] + (b.pos[k] - a.pos[k]) * t;
            BlendRot(a.rot, b.rot, static_cast<float>(t), out->rot);
            out->truck = BlendTruck(a.truck, b.truck, static_cast<float>(t), b.ms - a.ms);
            out->ms = play_;
        }
        return true;
    }

private:
    std::deque<PathPoint> points_;  // oldest first
    double play_ = 0;               // in the sender's ms
};

}  // namespace ds2coop::net
