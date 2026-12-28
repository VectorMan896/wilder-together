// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the throw message's fields (throw_rules.hpp). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
// Throws (docs/link-protocol.md type 41; public issue 30): a grenade or rocket a player launched, and later where it
// ended, so the other games make the same one with that player's copy as its thrower (mod/throws.cpp,
// docs/re/throws.md). Every player sends its own; the host relays. Each message rides in kThrowSends sends; the
// receiver handles each (player, id) once.
//   [0] 41  [1] what (1 launch, 2 end)  [2] id u16 (the sender's message counter)  [4] seq u16 (the throw's number:
//   a launch and its end share it)  [6] zero u16
//   launch, kLaunchSize: [8] weapon u16 [10] ammo u16 [12] projectile u16 [14] level u8 [15] zero
//     [16] start f64 x3 [40] rotation f32 x9 [76] velocity f32 x3 (m/s) [88] factors f32 x3 [100] a, b, c f32 x3
//   end, kEndSize: [8] bang u8 (0: taken away without one) [9..15] zero [16] place f64 x3 [40] rotation f32 x9
// The launch's parameters are the game's own (DSThrowable params +0x30 transform, +0x70 velocity, +0x84 factors,
// +0x90 level, +0x94 / +0x98 / +0xA0 three values some weapons set).
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgThrow = 41;
inline constexpr std::size_t kThrowHead = 8, kLaunchSize = 112, kEndSize = 76;
inline constexpr unsigned kThrowSends = 3;

// What is only a flying thing and a bang: launchers' grenades, rockets and what they split into, grenades thrown by
// hand, thrown rods. Not what lies and waits for a signal, carries cargo, calls a BT (219..226) or belongs to the story.
// (Projectile ids from Stranded Together 2 v0.3.0, throw_rules.hpp; checked there in the running game.)
constexpr bool ThrowRod(std::uint16_t projectile) { return projectile >= 232 && projectile <= 246; }
constexpr bool ThrowShared(std::uint16_t projectile) {
    return (projectile >= 138 && projectile <= 212) || projectile == 215 || ThrowRod(projectile) || projectile == 264;
}
// The weapons whose throws lie and wait: the game keeps a list of them per weapon and ends the oldest, so a copy in it
// would end the player's own. (The game's own mark, ammo set +0x3B or ammo +0x162, is checked too where it is made.)
constexpr bool ThrowWaits(std::uint16_t weapon) {
    return weapon == 62 || weapon == 63 || weapon == 65 || weapon == 86 || (weapon >= 93 && weapon <= 95);
}

struct Throw {
    enum What : std::uint8_t { kLaunch = 1, kEnd = 2 };
    What what = kLaunch;
    std::uint16_t id = 0;   // set by the session
    std::uint16_t seq = 0;  // the throw's number, from the thrower
    // launch
    std::uint16_t weapon = 0, ammo = 0, projectile = 0;
    std::uint8_t level = 0;
    double start[3] = {};
    float rot[9] = {}, v[3] = {}, factors[3] = {1, 1, 1}, abc[3] = {0, 0, -1};
    // end (start and rot are its place)
    std::uint8_t bang = 0;
};

namespace throw_detail {
template <class T>
inline void Put(std::vector<std::uint8_t>& b, std::size_t at, const T* v, std::size_t n = 1) {
    std::memcpy(b.data() + at, v, sizeof(T) * n);
}
template <class T>
inline void Get(std::span<const std::uint8_t> b, std::size_t at, T* v, std::size_t n = 1) {
    std::memcpy(v, b.data() + at, sizeof(T) * n);
}
template <class T>
inline bool Within(const T* p, int n, double most) {
    for (int i = 0; i < n; ++i)
        if (!(std::fabs(static_cast<double>(p[i])) <= most)) return false;
    return true;
}
inline bool Zero(std::span<const std::uint8_t> b, std::size_t at, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i)
        if (b[at + i]) return false;
    return true;
}
}  // namespace throw_detail

// Whether a throw may be sent and made: a kind that is shared, ids set, every value finite and in range (positions
// within 1e5 m, a rotation's entries within 1.01, speeds within 300 m/s, factors 0..10).
inline bool ThrowSane(const Throw& t) {
    using throw_detail::Within;
    if (!Within(t.start, 3, 1e5) || !Within(t.rot, 9, 1.01)) return false;
    if (t.what == Throw::kEnd) return t.bang <= 1;
    if (t.what != Throw::kLaunch) return false;
    if (!t.weapon || !t.ammo || !ThrowShared(t.projectile) || ThrowWaits(t.weapon)) return false;
    if (!Within(t.v, 3, 300) || !Within(t.factors, 3, 10) || !Within(t.abc, 3, 1e4)) return false;
    for (float f : t.factors)
        if (f < 0) return false;
    return true;
}

inline std::vector<std::uint8_t> EncodeThrow(const Throw& t) {
    using throw_detail::Put;
    std::vector<std::uint8_t> b(t.what == Throw::kEnd ? kEndSize : kLaunchSize, 0);
    b[0] = kMsgThrow;
    b[1] = t.what;
    Put(b, 2, &t.id);
    Put(b, 4, &t.seq);
    Put(b, 16, t.start, 3);
    Put(b, 40, t.rot, 9);
    if (t.what == Throw::kEnd) {
        b[8] = t.bang;
        return b;
    }
    Put(b, 8, &t.weapon);
    Put(b, 10, &t.ammo);
    Put(b, 12, &t.projectile);
    b[14] = t.level;
    Put(b, 76, t.v, 3);
    Put(b, 88, t.factors, 3);
    Put(b, 100, t.abc, 3);
    return b;
}

// False for a malformed one: wrong type or size for its kind, nonzero padding, or one ThrowSane refuses.
inline bool DecodeThrow(std::span<const std::uint8_t> in, Throw* out) {
    using throw_detail::Get;
    using throw_detail::Zero;
    if (in.size() < kThrowHead || in[0] != kMsgThrow || !Zero(in, 6, 2)) return false;
    Throw t;
    if (in[1] == Throw::kEnd) {
        if (in.size() != kEndSize || !Zero(in, 9, 7)) return false;
        t.what = Throw::kEnd;
        t.bang = in[8];
    } else if (in[1] == Throw::kLaunch) {
        if (in.size() != kLaunchSize || in[15]) return false;
        t.what = Throw::kLaunch;
        Get(in, 8, &t.weapon);
        Get(in, 10, &t.ammo);
        Get(in, 12, &t.projectile);
        t.level = in[14];
        Get(in, 76, t.v, 3);
        Get(in, 88, t.factors, 3);
        Get(in, 100, t.abc, 3);
    } else {
        return false;
    }
    Get(in, 2, &t.id);
    Get(in, 4, &t.seq);
    Get(in, 16, t.start, 3);
    Get(in, 40, t.rot, 9);
    if (!ThrowSane(t)) return false;
    *out = t;
    return true;
}

}  // namespace ds2coop::net
