// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
#pragma once
// The hands of a passenger, from the wheel onto the thighs: plain arithmetic on a person's 80 joints. No game code here.
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: adapted from Stranded Together 2 v0.4.0, native/mod/features/players_pose.cpp
// (RestHands), see THIRD-PARTY-NOTICES.txt. Changed for this mod: only what this needs, on the pose as it is copied into the model.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace ds2coop::resthands {

inline constexpr int kJoints = 80;
inline constexpr std::uint32_t kHumanLayout = 0x449C2F83;  // skeleton +0x80: these joints in this order

struct Quat { float x = 0, y = 0, z = 0, w = 1; };
struct Vec { float x = 0, y = 0, z = 0; };
struct Joint { Quat rot; Vec pos; float pad = 0; Vec scale{1, 1, 1}; float pad2 = 1; };  // as in the game's memory
static_assert(sizeof(Joint) == 0x30);

inline Vec operator+(const Vec& a, const Vec& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec operator-(const Vec& a, const Vec& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec operator*(const Vec& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(const Vec& a, const Vec& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec Cross(const Vec& a, const Vec& b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Length(const Vec& a) { return std::sqrt(Dot(a, a)); }
inline Vec Unit(const Vec& a) { const float n = Length(a); return n > 1e-6f ? a * (1 / n) : Vec{0, 0, 1}; }
inline Quat Mul(const Quat& a, const Quat& b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
inline Quat Inv(const Quat& q) { return {-q.x, -q.y, -q.z, q.w}; }
inline Quat Norm(const Quat& q) {
    const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return n > 1e-6f ? Quat{q.x / n, q.y / n, q.z / n, q.w / n} : Quat{};
}
inline Quat Blend(const Quat& a, const Quat& b, float t) {
    const float s = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0 ? -t : t, r = 1 - t;
    return Norm({a.x * r + b.x * s, a.y * r + b.y * s, a.z * r + b.z * s, a.w * r + b.w * s});
}
inline Vec Rotate(const Quat& q, const Vec& v) {
    const Quat r = Mul(Mul(q, {v.x, v.y, v.z, 0}), Inv(q));
    return {r.x, r.y, r.z};
}
inline Quat About(const Vec& axis, float angle) { const Vec v = axis * std::sin(angle / 2); return {v.x, v.y, v.z, std::cos(angle / 2)}; }
inline Quat Turn(const Vec& from, const Vec& to) {  // the shortest way
    const Vec a = Unit(from), b = Unit(to), c = Cross(a, b);
    const float d = Dot(a, b);
    return d > -0.9999f ? Norm({c.x, c.y, c.z, 1 + d}) : About(Unit(Cross(a, std::fabs(a.x) < 0.9f ? Vec{1, 0, 0} : Vec{0, 1, 0})), 3.14159265f);
}

// The joint each one hangs on, and the first joints of right arm, left arm, right leg and left leg (the next two follow).
inline constexpr std::array<signed char, kJoints> kParent{
    -1, 0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 9,  13, 14, 9,  16, 17, 9, 19, 20, 21, 9, 23, 24, 25, 9,  9, 9, 5, 30, 31, 32, 32, 32, 5, 36, 37, 38,
    39, 40, 41, 39, 43, 44, 39, 46, 47, 39, 49, 50, 51, 39, 53, 54, 55, 39, 39, 39, 5, 5,  5,  1, 63, 64, 65, 65, 1, 68, 69, 70, 70, 1,  1,  1,  0, 0,  0,  0};
inline constexpr int kUpper[4] = {7, 37, 63, 68};

inline void Place(const Joint* local, std::array<Joint, kJoints>& at) {  // every joint seen from the model's origin
    at[0] = {};
    for (std::size_t i = 1; i < kJoints; ++i) {
        const Joint& on = at[static_cast<std::size_t>(kParent[i])];
        at[i].pos = on.pos + Rotate(on.rot, local[i].pos);
        at[i].rot = Norm(Mul(on.rot, local[i].rot));
    }
}

// As far as `weight` says, 0 to 1. The skeleton's rest pose gives the open fingers. Only rotations are changed.
inline void Apply(Joint* joints, const Joint* rest, float weight) {
    if (!(weight > 0)) return;
    std::array<Joint, kJoints> at;
    Place(joints, at);
    const Vec up{0, 0, 1};
    for (int side = 0; side < 2; ++side) {
        const std::size_t u = static_cast<std::size_t>(kUpper[side]), hip = static_cast<std::size_t>(kUpper[2 + side]), fingers = u + 3;
        const Vec inward = Unit(at[side ? 63 : 68].pos - at[hip].pos), thigh = at[hip + 1].pos - at[hip].pos;
        const Vec shoulder = at[u].pos, upper = at[u + 1].pos - shoulder, lower = at[u + 2].pos - at[u + 1].pos;
        const float a = Length(upper), b = Length(lower);
        if (!(a > 0.05f && b > 0.05f && Length(thigh) > 0.05f)) return;
        // The wrist over the thigh, the elbow out, back and a little down.
        const Vec way = at[hip].pos + thigh * 0.6f + up * 0.09f + inward * 0.03f - shoulder, to = Unit(way);
        const float reach = std::clamp(Length(way), std::fabs(a - b) + 0.02f, (a + b) * 0.98f);
        const Vec back = Unit(Cross(up, inward)) * (side ? -1.f : 1.f), pole = inward * -0.7f + back * 0.5f + up * -0.2f;
        const float along = (a * a - b * b + reach * reach) / (2 * reach);
        const Vec elbow = to * along + Unit(pole - to * Dot(pole, to)) * std::sqrt(std::max(0.f, a * a - along * along));
        const Vec bend = Cross(upper, lower), bent = Cross(elbow, to * reach - elbow);
        // The upper arm turns with the plane the arm bends in; the forearm starts from rest.
        const Quat turn = Turn(upper, elbow);
        const Vec plane = Rotate(turn, bend), axis = Unit(elbow);
        const Quat first = Norm(Mul(Length(bend) > 1e-4f ? About(axis, std::atan2(Dot(axis, Cross(plane, bent)), Dot(plane, bent))) : Quat{}, Mul(turn, at[u].rot)));
        const Quat straight = Mul(first, rest[u + 1].rot);
        Quat second = Norm(Mul(Turn(Rotate(straight, joints[u + 2].pos), to * reach - elbow), straight));
        // The hand lies on the thigh: the fingers along it, the thumb to the inside.
        const Vec middle = Unit(rest[fingers + 6].pos), across = rest[fingers + 3].pos - rest[fingers + 13].pos;
        const Vec thumb = across * (Dot(across, rest[fingers].pos) < 0 ? -1.f : 1.f);
        const Vec ahead = Unit(Unit(thigh) + inward * 0.25f + up * -0.1f);
        const Quat aim = Turn(middle, ahead);
        const Vec side_is = Rotate(aim, thumb), side_be = inward - ahead * Dot(inward, ahead);
        const Quat hand = Norm(Mul(About(ahead, std::atan2(Dot(ahead, Cross(side_is, side_be)), Dot(side_is, side_be))), aim));
        // Most of the hand's roll belongs to the forearm, or the wrist is wrung out.
        const Quat off = Mul(Mul(Inv(second), hand), Inv(rest[u + 2].rot));
        const Vec bone = Unit(joints[u + 2].pos);
        const float roll = 2 * std::atan2(off.x * bone.x + off.y * bone.y + off.z * bone.z, off.w);
        second = Norm(Mul(second, About(bone, std::remainder(roll, 6.2831853f) * 0.7f)));
        joints[u].rot = Blend(joints[u].rot, Norm(Mul(Inv(at[static_cast<std::size_t>(kParent[u])].rot), first)), weight);
        joints[u + 1].rot = Blend(joints[u + 1].rot, Norm(Mul(Inv(first), second)), weight);
        joints[u + 2].rot = Blend(joints[u + 2].rot, Norm(Mul(Inv(second), hand)), weight);
        for (std::size_t i = fingers; i < fingers + 17; ++i) joints[i].rot = Blend(joints[i].rot, rest[i].rot, weight);
    }
}

inline float Eased(float ms, float from, float to) {
    const float t = std::clamp((ms - from) / (to - from), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}

}  // namespace ds2coop::resthands
