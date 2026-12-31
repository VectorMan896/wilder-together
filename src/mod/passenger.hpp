// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the place beside the truck (OnFoot in ride_rules.hpp). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
// A second player on the truck (docs/re/truck-passenger.md): the seat beside the driver, and a truck that somebody else drives. In
// the dev edition, alone: the seat can be moved by hand, and a copy of your truck drives your last ride again (vehicleprobe.cpp).

#include <algorithm>
#include <array>
#include <cmath>

#include "mod/game.hpp"
#include "net/pose.hpp"

namespace ds2coop::passenger {

// What to add to the move of the mover's seat offset (a move in the helper's axes `helper`, three rows, which may be scaled) so that the
// rider goes `right`, `forward`, `up` metres in the truck's axes `truck`.
inline std::array<float, 3> SeatMove(const float* helper, const float* truck, float right, float forward, float up) {
    std::array<float, 3> out{};
    for (int a = 0; a < 3; ++a) {
        const float* h = helper + a * 3;
        const float size = h[0] * h[0] + h[1] * h[1] + h[2] * h[2];
        for (int k = 0; k < 3 && size > 1e-6f; ++k)
            out[a] += (truck[k] * right + truck[3 + k] * forward + truck[6 + k] * up) * h[k] / size;
    }
    return out;
}

// How far a passenger is moved to the right, for a body that the game has `x` metres to the right of the driver's place. On the way in and
// out on the left it crosses the passenger's seat: not moved while outside (1.6 m), all of it at the driver's place, and never backwards.
inline constexpr float kBesideDriver = -0.79f;  // measured by the owner on 2026-12-27: the truck's other seat
inline float PassengerShift(float x) {
    const float u = std::clamp(x / 1.6f + 1, 0.0f, 1.0f);
    return kBesideDriver * u * u * (3 - 2 * u);
}
// This frame's, for a body seen at `x` with last frame's shift in it. Half the way: the body may show an older shift than that, and the
// whole way would then make it swing.
inline float NextShift(float x, float last) { return (last + PassengerShift(x - last)) / 2; }

// Where somebody who sits in a vehicle is saved instead: on foot beside its left door, looking the way it does (docs/re/st2-0.4.0-compare.md).
// `truck` and `out`: a place and three rows, right, forward, up. After Stranded Together 2 v0.4.0 (GPL-3.0), ride_rules.hpp (OnFoot).
inline void OnFoot(const double* truck, const float* axes, double* out, float* rot) {
    for (int k = 0; k < 3; ++k) out[k] = truck[k] - 2.1 * axes[k] + axes[3 + k] + (k == 2 ? 0.3 : 0.0);
    const float flat = std::max(std::hypot(axes[3], axes[4]), 0.001f), x = axes[3] / flat, y = axes[4] / flat;
    const float upright[9] = {y, -x, 0, x, y, 0, 0, 0, 1};
    std::copy(upright, upright + 9, rot);
}

// Where a body is on a truck, and back. Places and three rows: right, forward, up.
inline net::Seat OnTruck(const double* truck, const float* axes, const double* pos, const float* rot) {
    net::Seat s;
    for (int a = 0; a < 3; ++a)
        for (int k = 0; k < 3; ++k) {
            s.at[a] += static_cast<float>(pos[k] - truck[k]) * axes[a * 3 + k];
            for (int row = 0; row < 3; ++row) s.rot[row * 3 + a] += rot[row * 3 + k] * axes[a * 3 + k];
        }
    return s;
}
inline void FromTruck(const double* truck, const float* axes, const net::Seat& s, double* pos, float* rot) {
    for (int k = 0; k < 3; ++k) {
        pos[k] = truck[k];
        for (int a = 0; a < 3; ++a) pos[k] += s.at[a] * axes[a * 3 + k];
        for (int row = 0; row < 3; ++row) rot[row * 3 + k] = s.rot[row * 3] * axes[k] + s.rot[row * 3 + 1] * axes[3 + k] + s.rot[row * 3 + 2] * axes[6 + k];
    }
}
// The cabin sways on a truck that is driven (by 0.25 m) and hardly on a copy. How far the driver's seat, now at `seat` on the truck, is
// from its place at rest. Nothing of it while the seat is lowered to get in and out (0.65 m): only down, for on rough ground the cabin
// stands 0.46 m up for seconds (2026-12-30 23:03:58), and a part of that left out lifted the riders off their seats.
inline std::array<float, 3> Sway(const float* seat) {
    const std::array<float, 3> d{seat[0] - 0.40f, seat[1] - 1.69f, seat[2] - 2.36f};
    const float off = std::clamp((std::max(-d[2], std::hypot(d[0], d[1], d[2]) - 0.65f) - 0.35f) / 0.25f, 0.0f, 1.0f), w = 1 - off * off * (3 - 2 * off);
    return {d[0] * w, d[1] * w, d[2] * w};
}

// Any thread: the vehicle you sit in and where it is, null if none; and its cabin's sway (a bike: 0).
void* Sits(void* local_entity, game::WorldTransform* vehicle, std::array<float, 3>* sway);

// Start-up thread, before hooks::EnableAll.
void Install();
// The same, in every edition: a passenger, and the copy of this world for a guest, are saved on foot.
void InstallSave();
// Game thread, each frame: the vehicle you sit in, null none.
void SetSat(void* vehicle);

// Any thread: metres from the driver's place, in the truck's axes. All 0: the seat is left alone.
void SetShift(float right, float forward, float up);
void Shift(float* right, float* forward, float* up);

// Game thread, each frame: the vehicle you sit in that somebody else drives (null: none). Your buttons do not drive it, and you sit
// beside the driver.
void SetCarried(void* vehicle);

// Any thread: get out of the truck that takes you along, it stands. By the game's own order for it, which asks for no key.
void GetOut();
// The game has not let you out for a moment: the truck is left alone until you are, as one of your own.
bool OutRefused();

// Game thread, each frame.
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::passenger
