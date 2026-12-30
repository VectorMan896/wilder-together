#pragma once
// The rope of a partner's anchor while its owner holds it again (public 35, docs/re/anchor-rope.md, section 5): which joint of the
// copy's rope is at their hand, and whether a rope came to lie as another does. Without the game.
#include <algorithm>
#include <cmath>
#include <vector>

#include "net/structures.hpp"

namespace ds2coop::net {

struct RopeJoint {
    float pos[3] = {};
    bool fixed = false;  // the game keeps it where it is: the anchor's own, one bent round an edge, the one in the hand
};

inline float Apart(const float* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

inline int NearestJoint(const std::vector<RopeJoint>& rope, const float* to) {
    int best = 1;
    for (int i = 2; i < static_cast<int>(rope.size()); ++i)
        if (Apart(rope[i].pos, to) < Apart(rope[best].pos, to)) best = i;
    return best;
}

// The joint to be at the hand next: the rope is nearly taut from the anchor, or from the last edge it bends round, to the hand. `now`:
// the one there at present. At most 4 joints (0.4 m) a frame, so that nothing jumps. Never joint 0, the anchor's.
inline int HeldJoint(const std::vector<RopeJoint>& rope, int now, const float* hand, float spacing) {
    const int last = static_cast<int>(rope.size()) - 1;
    const auto reach = [&](int from) { return from + static_cast<int>(std::ceil(std::min(Apart(rope[from].pos, hand) * 1.03f / spacing, 1e6f))); };
    int want = reach(0);
    for (int i = 1; i < last && i < want; ++i)
        if (rope[i].fixed && i != now) want = reach(i);
    return std::clamp(std::clamp(want, now - 4, now + 4), 1, last);
}

// The widest gap between two neighbours from the anchor to joint `to`. A rope the game moves has none far over its spacing; one that lies
// still while only the joint in the hand is put there has one from the ground to the hand.
inline float WidestGap(const std::vector<RopeJoint>& rope, int to) {
    float most = 0;
    for (int i = 1; i <= to && i < static_cast<int>(rope.size()); ++i) most = std::max(most, Apart(rope[i - 1].pos, rope[i].pos));
    return most;
}

// The most a point of `theirs` (its end too) is away from the rope `here`, in metres; negative: one of them has no rope.
inline float RopeApart(const Structure& here, const Structure& theirs) {
    std::vector<RopePoint> line = RopePath(here), points = RopePath(theirs);
    if (line.empty() || points.empty()) return -1.f;
    RopePoint anchor;
    for (int k = 0; k < 3; ++k) anchor.pos[k] = static_cast<float>(here.pos[k]);
    line.insert(line.begin(), anchor);
    float most = 0;
    for (const RopePoint& p : points) {
        float least = 1e9f;
        for (std::size_t i = 1; i < line.size(); ++i) {
            const float *a = line[i - 1].pos, *b = line[i].pos;
            float along = 0, length = 0, at[3];
            for (int k = 0; k < 3; ++k) along += (p.pos[k] - a[k]) * (b[k] - a[k]), length += (b[k] - a[k]) * (b[k] - a[k]);
            const float t = length > 0 ? std::clamp(along / length, 0.f, 1.f) : 0.f;
            for (int k = 0; k < 3; ++k) at[k] = a[k] + t * (b[k] - a[k]);
            least = std::min(least, Apart(p.pos, at));
        }
        most = std::max(most, least);
    }
    return std::max(most, Apart(line.back().pos, points.back().pos));
}

}  // namespace ds2coop::net
