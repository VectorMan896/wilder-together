#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The weapons on the truck its driver sits in (type 53, relayed; docs/re/vehicle-combat.md): what is fitted, and what each does now.
// Little endian: u8 type, u8 count, u8 fitted (the truck's own bits: left side 0..3, right side 4..7), u8 zero, u32 seq, then per
// weapon u8 side (0 left, 1 right), u8 kind (the game's, 1..6: 5 machine gun, 6 cargo hook), u8 state (0 folded, 1 idle, 2 fires,
// 3 hook out, 4 pulls in), u8 aims (0/1), f32 at[3]: where the arm points, from the truck's place along its axes (zero when it aims at nothing).
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgTruckGuns = 53;
inline constexpr std::size_t kTruckGunsHeader = 8, kTruckGunEntry = 16, kTruckGunsMax = 2;
struct TruckGun {
    std::uint8_t side = 0, kind = 0, state = 0;
    bool aims = false;
    float at[3] = {};
};
struct TruckGuns {
    std::uint8_t fitted = 0;
    std::uint32_t seq = 0;
    std::vector<TruckGun> list;
};
inline std::uint8_t FittedKind(std::uint8_t fitted, int side) { return static_cast<std::uint8_t>(fitted >> (4 * side) & 0xF); }
inline bool Sound(const TruckGun& g, std::uint8_t fitted) {
    if (g.side > 1 || g.kind < 1 || g.kind > 6 || g.state > 4 || FittedKind(fitted, g.side) != g.kind) return false;
    return std::all_of(g.at, g.at + 3, [&](float x) { return std::isfinite(x) && std::fabs(x) <= 2000.f && (g.aims || x == 0); });
}
inline std::vector<std::uint8_t> EncodeTruckGuns(const TruckGuns& m) {
    const std::size_t n = std::min(m.list.size(), kTruckGunsMax);
    std::vector<std::uint8_t> b(kTruckGunsHeader + n * kTruckGunEntry);
    b[0] = kMsgTruckGuns, b[1] = static_cast<std::uint8_t>(n), b[2] = m.fitted;
    std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kTruckGunsHeader + i * kTruckGunEntry;
        const TruckGun& g = m.list[i];
        e[0] = g.side, e[1] = g.kind, e[2] = g.state, e[3] = g.aims;
        std::memcpy(e + 4, g.at, 12);
    }
    return b;
}
inline bool DecodeTruckGuns(std::span<const std::uint8_t> b, TruckGuns* out) {
    if (b.size() < kTruckGunsHeader || b[0] != kMsgTruckGuns || b[1] > kTruckGunsMax || b[3] ||
        b.size() != kTruckGunsHeader + b[1] * kTruckGunEntry)
        return false;
    TruckGuns m;
    m.fitted = b[2];
    if (FittedKind(m.fitted, 0) > 6 || FittedKind(m.fitted, 1) > 6) return false;
    std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kTruckGunsHeader + i * kTruckGunEntry;
        TruckGun g;
        g.side = e[0], g.kind = e[1], g.state = e[2], g.aims = e[3] == 1;
        std::memcpy(g.at, e + 4, 12);
        if (e[3] > 1 || !Sound(g, m.fitted) || (!m.list.empty() && m.list[0].side == g.side)) return false;
        m.list.push_back(g);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
