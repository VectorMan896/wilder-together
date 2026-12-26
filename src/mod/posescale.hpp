#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>

// How high a worn character's hips go when it copies a player's pose (game.cpp, CapturePoseSource). No game code here.
namespace ds2coop::game {

// The right leg on the 80-joint rig every person shares (docs/re/playable-characters.md): hip, knee, ankle. A joint is
// 12 floats: rotation, translation from its parent, scale.
inline constexpr int kHipJoint = 63, kLegJoints = 80;

// From the hips down to the ankle, leg straight.
inline float LegLength(const float* joints) {
    const auto bone = [&](int k) {
        const float* t = joints + k * 12 + 4;
        return std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    };
    return std::fabs(joints[kHipJoint * 12 + 5]) + bone(kHipJoint + 1) + bone(kHipJoint + 2);
}

// Your hip height on legs of another length leaves the feet in the air (Fragile 6 cm, Rainy 10 cm): what to multiply it by.
inline float HipScale(const float* own, const float* yours, int joints) {
    if (joints != kLegJoints) return 1.f;
    const float a = LegLength(own), b = LegLength(yours);
    const float scale = b > 0.1f ? a / b : 1.f;
    return scale > 0.5f && scale < 2.f ? scale : 1.f;
}

// A joint with no length at rest is not a bone: the animation alone places it. So is the grip that carries what is in the hand
// (15.5 cm from the wrist with a rifle): put on the character's bones it went to the wrist, and the gun with it (log 2026-12-25).
inline bool IsGrip(const float* own_joint) {
    return std::fabs(own_joint[4]) + std::fabs(own_joint[5]) + std::fabs(own_joint[6]) < 0.001f;
}

inline void Turn(const float* r, const float* t, float* out) {  // t turned by the rotation r (x, y, z, w)
    const float u[3] = {r[1] * t[2] - r[2] * t[1], r[2] * t[0] - r[0] * t[2], r[0] * t[1] - r[1] * t[0]};
    const float v[3] = {u[0] + r[3] * t[0], u[1] + r[3] * t[1], u[2] + r[3] * t[2]};
    const float w[3] = {r[1] * v[2] - r[2] * v[1], r[2] * v[0] - r[0] * v[2], r[0] * v[1] - r[1] * v[0]};
    for (int i = 0; i < 3; ++i) out[i] = t[i] + 2 * w[i];
}
inline void Times(const float* r, const float* q, float* out) {  // q, then r
    const float o[4] = {r[3] * q[0] + r[0] * q[3] + r[1] * q[2] - r[2] * q[1], r[3] * q[1] - r[0] * q[2] + r[1] * q[3] + r[2] * q[0],
                        r[3] * q[2] + r[0] * q[1] - r[1] * q[0] + r[2] * q[3], r[3] * q[3] - r[0] * q[0] - r[1] * q[1] - r[2] * q[2]};
    std::memcpy(out, o, sizeof(o));
}

// The joints in model space: `turns`' rotations on `bones`' lengths (`parents`: each joint's parent, -1 for none, parents
// before children). The grips (`own`) say nothing of the body: at rest.
struct Posed {
    float pos[kLegJoints][3] = {}, rot[kLegJoints][4] = {};
};
inline void PoseBones(const float* turns, const float* bones, const float* own, const std::int16_t* parents, int n, Posed& at) {
    for (int k = 0; k < n; ++k) {
        const float* q = turns + k * 12;
        const float* t = (IsGrip(own + k * 12) ? own : bones) + k * 12 + 4;
        const int p = parents[k];
        if (p < 0 || p >= k) {
            std::memcpy(at.rot[k], q, sizeof(at.rot[k]));
            std::memcpy(at.pos[k], t, sizeof(at.pos[k]));
            continue;
        }
        Turn(at.rot[p], t, at.pos[k]);
        for (int i = 0; i < 3; ++i) at.pos[k][i] += at.pos[p][i];
        Times(at.rot[p], q, at.rot[k]);
    }
}

// How wide the worn character's upper body is against yours (the owner, 2026-12-21: gear stood a hand off Rainy's hips;
// her bones are 5 % shorter but her shoulders 27 % narrower). Both skeletons are posed with your rotations and their own
// bones, and the joints above the hips are measured
// across the body from the hips (model space, z up). Your gear hangs that much nearer your joints on it (PullWornGear).
inline float WidthScale(const float* own, const float* yours, const std::int16_t* parents, int n) {
    if (n != kLegJoints) return 1.f;
    const auto spread = [&](const float* bones) {
        Posed at;
        PoseBones(yours, bones, own, parents, n, at);
        double s = 0;
        for (int k = 2; k < kHipJoint; ++k) s += std::hypot(at.pos[k][0] - at.pos[1][0], at.pos[k][1] - at.pos[1][1]);
        return s;
    };
    const double a = spread(own), b = spread(yours);
    const double s = b > 0.1 ? a / b : 1.0;
    return s > 0.5 && s < 1.5 ? float(s) : 1.f;
}

// The arms: upper arm, forearm, hand; right and left (names in the log, `[cast] gear: your body joints`).
inline constexpr int kArms[2][3] = {{7, 8, 9}, {37, 38, 39}};

inline float WristGap(const float* turns, const float* bones, const std::int16_t* parents, int n) {
    if (n != kLegJoints) return 0;
    Posed at;
    PoseBones(turns, bones, bones, parents, n, at);
    const float *a = at.pos[kArms[0][2]], *b = at.pos[kArms[1][2]];
    return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
}

// Bends and swings one arm of the pose `at` so that its hand is at `to`; the hand keeps the way it points. False: not an arm
// that can be bent (straight, no length).
inline bool ReachWith(const int (&arm)[3], const float* to, const std::int16_t* parents, const Posed& at, float* joints) {
    const float *s = at.pos[arm[0]], *e = at.pos[arm[1]], *h = at.pos[arm[2]];
    const auto len = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    const float up[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]}, fore[3] = {h[0] - e[0], h[1] - e[1], h[2] - e[2]};
    const float want[3] = {to[0] - s[0], to[1] - s[1], to[2] - s[2]};
    float axis[3] = {up[1] * fore[2] - up[2] * fore[1], up[2] * fore[0] - up[0] * fore[2], up[0] * fore[1] - up[1] * fore[0]};
    const float a = len(up), b = len(fore), across = len(axis), reach_to = len(want);
    if (a < 0.05f || b < 0.05f || across < 0.02f * a * b || reach_to < 0.05f) return false;
    const float d = std::fmin(std::fmax(reach_to, std::fabs(a - b) * 1.02f), (a + b) * 0.998f);
    // The bend at the elbow: 0 is a straight arm.
    const float have = std::atan2(across, up[0] * fore[0] + up[1] * fore[1] + up[2] * fore[2]);
    const float bend = std::acos(std::fmin(1.f, std::fmax(-1.f, (d * d - a * a - b * b) / (2 * a * b))));
    const float half = (bend - have) / 2, sn = std::sin(half) / across;
    const float elbow[4] = {axis[0] * sn, axis[1] * sn, axis[2] * sn, std::cos(half)};
    float reach[3];
    Turn(elbow, fore, reach);
    for (int i = 0; i < 3; ++i) reach[i] += up[i];
    // The swing at the shoulder: from where the hand is now to where it goes.
    const float r = len(reach);
    if (r < 0.01f) return false;
    float swing[4] = {reach[1] * want[2] - reach[2] * want[1], reach[2] * want[0] - reach[0] * want[2], reach[0] * want[1] - reach[1] * want[0],
                      r * reach_to + reach[0] * want[0] + reach[1] * want[1] + reach[2] * want[2]};
    const float m = std::sqrt(swing[0] * swing[0] + swing[1] * swing[1] + swing[2] * swing[2] + swing[3] * swing[3]);
    if (m < 0.01f * r * reach_to) return false;
    for (float& f : swing) f /= m;
    float upper[4], lower[4];
    Times(swing, at.rot[arm[0]], upper);
    Times(elbow, at.rot[arm[1]], lower);
    Times(swing, lower, lower);
    const auto local = [&](const float* parent, const float* model, int k) {
        const float back[4] = {-parent[0], -parent[1], -parent[2], parent[3]};
        Times(back, model, joints + k * 12);
    };
    local(at.rot[parents[arm[0]]], upper, arm[0]);
    local(upper, lower, arm[1]);
    local(lower, at.rot[arm[2]], arm[2]);
    return true;
}

// Hands that meet on the player (rubbing them in the cold) went past each other on a character with narrower shoulders and
// shorter arms (the owner, 2026-12-26). `joints`: the player's pose on the player's bones; its arms are turned so that on the
// `own` bones the wrists stand to each other as the player's do. Whole up to 25 cm apart, nothing from 45 cm. Gives the
// player's wrist distance (0: nothing done), and in `was` what it would have been on the character.
inline float KeepHands(float* joints, const float* own, const std::int16_t* parents, int n, float* was) {
    if (n != kLegJoints) return 0;
    for (const auto& arm : kArms)
        if (parents[arm[2]] != arm[1] || parents[arm[1]] != arm[0] || parents[arm[0]] < 0 || parents[arm[0]] >= arm[0]) return 0;
    Posed you, it;
    PoseBones(joints, joints, own, parents, n, you);
    PoseBones(joints, own, own, parents, n, it);
    float apart = 0, gap = 0, to[2][3];
    const float *yr = you.pos[kArms[0][2]], *yl = you.pos[kArms[1][2]], *r = it.pos[kArms[0][2]], *l = it.pos[kArms[1][2]];
    for (int i = 0; i < 3; ++i) apart += (yl[i] - yr[i]) * (yl[i] - yr[i]), gap += (l[i] - r[i]) * (l[i] - r[i]);
    apart = std::sqrt(apart), gap = std::sqrt(gap);
    const float x = std::fmin(1.f, std::fmax(0.f, (0.45f - apart) / 0.2f)), part = x * x * (3 - 2 * x);
    if (!(part > 0)) return 0;
    for (int i = 0; i < 3; ++i) {
        const float shift = ((yl[i] - yr[i]) - (l[i] - r[i])) / 2 * part;
        to[0][i] = r[i] - shift, to[1][i] = l[i] + shift;
    }
    float turned[2][3][4];  // both arms or none
    for (int a = 0; a < 2; ++a)
        for (int k = 0; k < 3; ++k) std::memcpy(turned[a][k], joints + kArms[a][k] * 12, 16);
    if (!ReachWith(kArms[0], to[0], parents, it, joints) || !ReachWith(kArms[1], to[1], parents, it, joints)) {
        for (int a = 0; a < 2; ++a)
            for (int k = 0; k < 3; ++k) std::memcpy(joints + kArms[a][k] * 12, turned[a][k], 16);
        return 0;
    }
    *was = gap;
    return apart;
}

// Which axis of a thing on the head points up (or back), and how: the best seen while it was worn, so nodding does not turn it.
struct HeadAxis {
    int axis = -1;
    float along = 0;  // the cosine, with its sign
    // `rot`: the thing's three axes in the world; `dir`: a unit vector; `not_axis`: taken already.
    void See(const float* rot, const float* dir, int not_axis = -1) {
        for (int c = 0; c < 3; ++c) {
            const float d = rot[c * 3] * dir[0] + rot[c * 3 + 1] * dir[1] + rot[c * 3 + 2] * dir[2];
            if (c != not_axis && std::fabs(d) > std::fabs(along)) axis = c, along = d;
        }
    }
    void Move(float (&t)[3], float metres) const {
        if (axis >= 0) t[axis] += along < 0 ? -metres : metres;
    }
};

// How far a worn item's pull goes from where it is toward what this frame's pose asks (0..1). The pose swings with every step
// (the measured width, the joint that is nearest): followed at once, the backpack bounced on the character while on Sam it does
// not (the owner, 2026-12-24). So it goes there over seconds; at once for a new item, socket, character or slider.
inline float PullStep(bool at_once, float dt) { return at_once ? 1.f : dt <= 0 ? 0.f : dt / (dt + 2.f); }

// The player's rotations on the worn character's bones: hidden, but backpack, cargo and guns hang on these joints (the
// owner, 2026-12-20: Sam's gear floats around Rainy).
inline void FitToBones(float* joints, const float* own, int n, float hips) {
    for (int t = 4; t < 7; ++t) joints[12 + t] *= hips;
    for (int k = 2; k < n; ++k)
        if (!IsGrip(own + k * 12)) std::memcpy(joints + k * 12 + 4, own + k * 12 + 4, 0x20);
}

// Lowers a pose by its hips, all that hangs on it with it. Up is where the rest pose has the hips above the root (its joint 1);
// null: they are not a body's height apart, nothing is lowered. Returns the number it changed.
inline float* Lower(float* joints, const float* rest, float metres) {
    int up = 4;
    for (int t = 5; t < 7; ++t)
        if (std::fabs(rest[12 + t]) > std::fabs(rest[12 + up])) up = t;
    if (std::fabs(rest[12 + up]) < 0.5f) return nullptr;
    joints[12 + up] -= rest[12 + up] < 0 ? -metres : metres;
    return joints + 12 + up;
}

}  // namespace ds2coop::game
