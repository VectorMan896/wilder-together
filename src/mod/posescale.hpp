// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: fitting a pose to other arm and leg lengths (FitLimbs, ReachWith; pose::Fit). Details: THIRD-PARTY-NOTICES.txt.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// How high a worn character's hips go when it copies a player's pose (game.cpp, CapturePoseSource). No game code here.
namespace ds2coop::game {

// The right leg on the 80-joint rig every person shares (docs/re/playable-characters.md): hip, knee, ankle. A joint is
// 12 floats: rotation, translation from its parent, scale.
inline constexpr int kHipJoint = 63, kHeadJoint = 32, kLegJoints = 80;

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

// 0, or 1 and the hair joints it hangs on, if a mesh is hair, eyes, a hood: it hangs on the head, and at least half of the joints it hangs on (`bound`) are the head's,
// hair, hood or neck. `names` and `parents`: the skeleton's joints. Hair moved by physics hangs on joints with no parent, so the
// head's scale never reaches it. Checked offline on the wearable looks (docs/re/hair-and-hidden-parts.md); jackets stay far below half.
inline int OnHead(const std::vector<std::string>& names, const std::vector<std::int16_t>& parents, const std::vector<std::uint16_t>& bound) {
    const auto has = [&](int k, const char* what) { return names[std::size_t(k)].find(what) != std::string::npos; };
    std::size_t head = 0, near_it = 0, hair = 0;
    for (const std::uint16_t b : bound) {
        if (b >= names.size() || b >= parents.size()) return 0;
        bool on = has(b, "Hair") || has(b, "hair");
        hair += on;
        for (int k = b, steps = 0; !on && k >= 0 && k < int(names.size()) && steps < 64; k = parents[std::size_t(k)], ++steps) on = has(k, "C_B_008_Head");
        head += on, near_it += on || has(b, "Hood") || has(b, "Neck");
    }
    return head > 0 && near_it * 2 >= bound.size() ? 1 + int(hair) : 0;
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

// The legs: thigh, shin, foot; right and left.
inline constexpr int kLegs[2][3] = {{63, 64, 65}, {68, 69, 70}};

// Bends and swings one limb of the pose `at` so that its end is at `to`; the end keeps the way it points. `hinge`: the axis it bends
// about while it is straight (model space). False: a limb with no length.
inline bool ReachWith(const int (&limb)[3], const float* to, const float* hinge, const std::int16_t* parents, const Posed& at, float* joints) {
    const float *s = at.pos[limb[0]], *e = at.pos[limb[1]], *h = at.pos[limb[2]];
    const auto len = [](const float* v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); };
    const float up[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]}, fore[3] = {h[0] - e[0], h[1] - e[1], h[2] - e[2]};
    const float want[3] = {to[0] - s[0], to[1] - s[1], to[2] - s[2]};
    const float a = len(up), b = len(fore), reach_to = len(want);
    if (!(a > 0.05f && b > 0.05f && reach_to > 0.05f)) return false;
    float axis[3] = {up[1] * fore[2] - up[2] * fore[1], up[2] * fore[0] - up[0] * fore[2], up[0] * fore[1] - up[1] * fore[0]};
    for (int i = 0; i < 3; ++i) axis[i] = axis[i] / (a * b) + hinge[i] * 0.05f;
    const float across = len(axis);
    if (!(across > 0.001f)) return false;
    const float d = std::fmin(std::fmax(reach_to, std::fabs(a - b) + 0.02f), (a + b) * 0.998f);
    const auto bent = [&](float length) { return std::acos(std::fmin(1.f, std::fmax(-1.f, (length * length - a * a - b * b) / (2 * a * b)))); };
    const float whole[3] = {h[0] - s[0], h[1] - s[1], h[2] - s[2]};
    const float half = (bent(d) - bent(len(whole))) / 2, sn = std::sin(half) / across;  // the bend: 0 is a straight limb
    const float fold[4] = {axis[0] * sn, axis[1] * sn, axis[2] * sn, std::cos(half)};
    float reach[3];
    Turn(fold, fore, reach);
    for (int i = 0; i < 3; ++i) reach[i] += up[i];
    // The swing at its root: from where the end is now to where it goes.
    const float r = len(reach);
    float swing[4] = {reach[1] * want[2] - reach[2] * want[1], reach[2] * want[0] - reach[0] * want[2], reach[0] * want[1] - reach[1] * want[0],
                      r * reach_to + reach[0] * want[0] + reach[1] * want[1] + reach[2] * want[2]};
    const float m = std::sqrt(swing[0] * swing[0] + swing[1] * swing[1] + swing[2] * swing[2] + swing[3] * swing[3]);
    if (!(m > 0.01f * r * reach_to)) return false;
    for (float& f : swing) f /= m;
    float upper[4], lower[4];
    Times(swing, at.rot[limb[0]], upper);
    Times(fold, at.rot[limb[1]], lower);
    Times(swing, lower, lower);
    const auto local = [&](const float* parent, const float* model, int k) {
        const float back[4] = {-parent[0], -parent[1], -parent[2], parent[3]};
        Times(back, model, joints + k * 12);
    };
    local(at.rot[parents[limb[0]]], upper, limb[0]);
    local(upper, lower, limb[1]);
    local(lower, at.rot[limb[2]], limb[2]);
    return true;
}

inline float Ease(float from, float to, float v) {
    const float x = std::fmin(1.f, std::fmax(0.f, (v - from) / (to - from)));
    return x * x * (3 - 2 * x);
}

// What FitLimbs did, in metres, for the log.
struct Fitted {
    bool done = false;
    float feet = 0, hands = 0;  // the farthest a foot or a hand was moved
    float apart = 0, gap = 0;   // hands that meet: the wrists' distance on the player, and what it was on the character (0: not near)
};

// Arms and legs of other lengths (the owner, 2026-12-26 and 27: hands past each other, things beside the hand, feet off a ladder's rungs).
// `joints`: the player's pose on the player's bones, turned here so that on the `own` bones the feet are where the player's are, and the hands
// where the player's are on the body; `rest`: the player's rest pose (null: not known, both ankles count as equally high).
// Upright, the hips are as high as these legs reach; who sits, lies or rides has them where the player has them, and the hands at the
// player's very places (handlebars, wheel), as with a hand well above the shoulders (rungs, ledges). A hanging arm keeps its own length.
// Adapted from Stranded Together 2 (GPL-3.0; native/mod/features/players_pose.cpp, pose::Fit), see THIRD-PARTY-NOTICES.txt; the hands by the
// body, and those that meet, are ours. Call before FitToBones, which must not scale the hips again. Not `done`: nothing was changed.
inline Fitted FitLimbs(float* joints, const float* own, const float* rest, const std::int16_t* parents, int n) {
    Fitted did;
    if (n != kLegJoints || parents[1] != 0) return did;
    for (const auto* limbs : {kArms, kLegs})
        for (int i = 0; i < 2; ++i) {
            const auto& l = limbs[i];
            if (parents[l[2]] != l[1] || parents[l[1]] != l[0] || parents[l[0]] < 0 || parents[l[0]] >= l[0]) return did;
        }
    const auto bone = [](const float* j, int k) {
        const float* t = j + k * 12 + 4;
        return std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]);
    };
    const float legs = bone(own, kLegs[0][1]) + bone(own, kLegs[0][2]), yours = bone(joints, kLegs[0][1]) + bone(joints, kLegs[0][2]);
    if (!(legs > 0.4f && legs < 1.4f && yours > 0.4f && yours < 1.4f)) return did;
    bool same = true;  // a pose already on its bones (the hook can run twice on one), or a body like yours
    for (int k = 2; k < 72 && same; ++k)
        for (int t = 4; t < 7; ++t) same &= IsGrip(own + k * 12) || std::fabs(own[k * 12 + t] - joints[k * 12 + t]) < 0.001f;
    did.done = true;
    if (same) return did;

    Posed his, body, stood;
    PoseBones(joints, joints, own, parents, n, his);
    PoseBones(own, own, own, parents, n, stood);
    float sole = 0, up[2][3] = {};  // how much higher this ankle is; which way is up, seen from each foot
    if (rest) {
        Posed you;
        PoseBones(rest, rest, rest, parents, n, you);
        sole = stood.pos[kLegs[0][2]][2] - you.pos[kLegs[0][2]][2];
        if (!(std::fabs(sole) < 0.15f)) sole = 0;
        const float z[3] = {0, 0, 1};
        for (int i = 0; i < 2; ++i) {
            const float* q = you.rot[kLegs[i][2]];
            const float back[4] = {-q[0], -q[1], -q[2], q[3]};
            Turn(back, z, up[i]);
        }
    }
    float feet[2][3];
    for (int i = 0; i < 2; ++i) {
        float lift[3];
        Turn(his.rot[kLegs[i][2]], up[i], lift);
        for (int k = 0; k < 3; ++k) feet[i][k] = his.pos[kLegs[i][2]][k] + lift[k] * sole;
    }
    // The hips. Their joints sit elsewhere on them too.
    const int low = his.pos[kLegs[0][2]][2] < his.pos[kLegs[1][2]][2] ? 0 : 1;
    const float ankle = his.pos[kLegs[low][2]][2], height = (his.pos[kLegs[0][0]][2] + his.pos[kLegs[1][0]][2]) / 2 - ankle;
    const float upright = Ease(0.55f, 0.9f, height / yours);
    float off[3], move[3], back[3];
    for (int k = 0; k < 3; ++k)
        off[k] = (joints[kLegs[0][0] * 12 + 4 + k] + joints[kLegs[1][0] * 12 + 4 + k] - own[kLegs[0][0] * 12 + 4 + k] - own[kLegs[1][0] * 12 + 4 + k]) / 2;
    Turn(his.rot[1], off, move);
    move[2] += upright * (feet[low][2] - ankle + height * (legs / yours - 1));
    const float root[4] = {-his.rot[0][0], -his.rot[0][1], -his.rot[0][2], his.rot[0][3]};
    Turn(root, move, back);
    for (int k = 0; k < 3; ++k) joints[12 + 4 + k] += back[k];
    {
        float on_own[kLegJoints * 12];  // the character's bones with the hips just placed
        std::memcpy(on_own, own, sizeof(on_own));
        std::memcpy(on_own + 4, joints + 4, 12), std::memcpy(on_own + 12 + 4, joints + 12 + 4, 12);
        PoseBones(joints, on_own, on_own, parents, n, body);
    }
    const auto apart = [](const float* a, const float* b) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); };
    for (int i = 0; i < 2; ++i) {
        const float across[3] = {-1, 0, 0};  // a knee bends about the axis from right to left
        float hinge[3], local[3];
        const float* q = stood.rot[kLegs[i][0]];
        const float inv[4] = {-q[0], -q[1], -q[2], q[3]};
        Turn(inv, across, local);
        Turn(body.rot[kLegs[i][0]], local, hinge);
        const float d = apart(feet[i], body.pos[kLegs[i][2]]);
        if (ReachWith(kLegs[i], feet[i], hinge, parents, body, joints)) did.feet = std::fmax(did.feet, d);
    }
    const float *yr = his.pos[kArms[0][2]], *yl = his.pos[kArms[1][2]];
    const float wrists = apart(yr, yl), meet = 1 - Ease(0.25f, 0.45f, wrists);
    if (meet > 0) did.apart = wrists, did.gap = apart(body.pos[kArms[0][2]], body.pos[kArms[1][2]]);
    const float shoulders = (his.pos[kArms[0][0]][2] + his.pos[kArms[1][0]][2]) / 2;
    const float free = upright * (1 - Ease(0.05f, 0.25f, std::fmax(yr[2], yl[2]) - shoulders));
    for (int i = 0; i < 2; ++i) {
        const float *hand = his.pos[kArms[i][2]], *now = body.pos[kArms[i][2]];
        const float part = std::fmax(meet, Ease(-0.1f, 0.05f, hand[2] - his.pos[1][2]));
        if (!(part > 0)) continue;
        float to[3];
        for (int k = 0; k < 3; ++k) {
            const float shift = (body.pos[kArms[0][0]][k] + body.pos[kArms[1][0]][k] - his.pos[kArms[0][0]][k] - his.pos[kArms[1][0]][k]) / 2;
            to[k] = now[k] + (hand[k] + shift * free - now[k]) * part;
        }
        // An elbow is bent a little at rest already.
        const auto& arm = kArms[i];
        const float *s = stood.pos[arm[0]], *e = stood.pos[arm[1]], *h = stood.pos[arm[2]], *q = stood.rot[arm[0]];
        const float u[3] = {e[0] - s[0], e[1] - s[1], e[2] - s[2]}, f[3] = {h[0] - e[0], h[1] - e[1], h[2] - e[2]};
        float c[3] = {u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]}, local[3], hinge[3];
        const float m = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
        for (float& v : c) v = m > 1e-5f ? v / m : 0;
        const float inv[4] = {-q[0], -q[1], -q[2], q[3]};
        Turn(inv, c, local);
        Turn(body.rot[arm[0]], local, hinge);
        const float d = apart(to, now);
        if (ReachWith(arm, to, hinge, parents, body, joints)) did.hands = std::fmax(did.hands, d);
    }
    return did;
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

// The head shrunk to a point, with all that hangs on it (hair, eyes): for a view out of the character's own eyes.
inline void ShrinkHead(float* joints, int n) {
    if (n != kLegJoints) return;
    for (int i = 8; i < 11; ++i) joints[kHeadJoint * 12 + i] = 0.001f;
}

// The strap Lou hangs in (the one characters wear, 44 joints): which of a person's 80 joints each one is,
// -1 the sling's own. The shared ones hang on the same joint in both, so a person's joint can be taken as it is (package files, 2026-12-28).
inline constexpr int kStrapJoints = 44, kPersonJoints = 80;
inline constexpr signed char kStrapOnPerson[kStrapJoints] = {0,  1,  2,  3,  4,  5,  6,  7,  30, 36, 37, 60, 61, 62, -1, -1, -1, -1, -1, -1, -1, -1,
                                                             -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 63, 68, 73, 74, 75, 76, 77, 78, 79};
// Joint k of the strap characters wear is this one of Sam's own strap: the same names in another order.
constexpr int StrapOnSams(int k) { return k < 3 || k > 29 ? k : k < 14 ? k + 16 : k - 11; }
// The strap on a person, 12 floats a joint: the body's joints are the person's, the sling's from Sam's own strap `sams`,
// or from its own rest pose `rest` without one.
inline void StrapPose(float* out, const float* person, const float* sams, const float* rest) {
    for (int k = 0; k < kStrapJoints; ++k) {
        const int on = kStrapOnPerson[k];
        std::copy_n(on >= 0 ? person + on * 12 : sams ? sams + StrapOnSams(k) * 12 : rest + k * 12, 12, out + k * 12);
    }
}

}  // namespace ds2coop::game
