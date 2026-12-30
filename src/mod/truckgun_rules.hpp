#pragma once
// The rules of truckguns.cpp without the game (tests/test_main.cpp, TestTruckGuns).
#include <cstdint>

#include "net/truckguns.hpp"

namespace ds2coop::truckguns {

// The machine guns of a player's truck, left and right (docs/re/truck-weapons.md): the only truck weapons whose shots are bullets.
inline constexpr std::uint16_t kGunLeft = 0x76, kGunRight = 0x77;
inline constexpr bool Mounted(std::uint16_t gun) { return gun == kGunLeft || gun == kGunRight; }
inline constexpr int SideOf(std::uint16_t gun) { return gun == kGunRight ? 1 : 0; }

// A place seen from a truck (rot: three axes, as WorldTransform has them), and back. The copy lags behind its driver's truck: a place told
// this way keeps its direction, and one on the truck's own bed stays on the bed.
inline void ToTruck(const double pos[3], const float rot[9], const double at[3], float out[3]) {
    for (int k = 0; k < 3; ++k) {
        double sum = 0;
        for (int i = 0; i < 3; ++i) sum += (at[i] - pos[i]) * rot[3 * k + i];
        out[k] = static_cast<float>(sum);
    }
}
inline void FromTruck(const double pos[3], const float rot[9], const float at[3], double out[3]) {
    for (int i = 0; i < 3; ++i) {
        out[i] = pos[i];
        for (int k = 0; k < 3; ++k) out[i] += double(at[k]) * rot[3 * k + i];
    }
}

inline constexpr unsigned long long kFreshMs = 1000;  // without news for this long the weapon folds
// What the weapon of `kind` on `side` of another player's truck is to do here: null (fold), or its driver's.
inline const net::TruckGun* Told(const net::TruckGuns& m, unsigned long long age_ms, int side, int kind) {
    if (age_ms > kFreshMs) return nullptr;
    for (const net::TruckGun& g : m.list)
        // Kind 4 pulls its trigger by itself in one of the game's modes, before it looks for a target (0x1F5827E): it stays folded.
        if (g.side == side && g.kind == kind && g.state && g.kind != 4) return &g;
    return nullptr;
}
inline constexpr std::uint32_t WithWeapons(std::uint32_t fitted, std::uint8_t weapons) { return (fitted & ~0xFFu) | weapons; }

}  // namespace ds2coop::truckguns
