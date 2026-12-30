#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The hooks of a player's sticky guns that are out now (type 56, relayed; docs/re/vehicle-combat.md): the one in the hand and those on the
// truck they drive, the whole list each time, also when it just became empty. Little endian: u8 type, u8 count, u16 zero, u32 seq, then per hook
// u8 from (0 the hand, 1 the truck's left side, 2 its right), u8 zero, u16 the gun's weapon id, u32 zero, f64 pos[3] and f32 rot[9]: where the
// hook is in the world.
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgHooks = 56;
inline constexpr std::size_t kHooksHeader = 8, kHookEntry = 68, kHooksMax = 3;
struct Hook {
    std::uint8_t from = 0;
    std::uint16_t gun = 0;
    double pos[3] = {};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
};
struct Hooks {
    std::uint32_t seq = 0;
    std::vector<Hook> list;
};
inline bool Sound(const Hook& h) {
    if (h.from >= kHooksMax || !h.gun || !std::all_of(h.pos, h.pos + 3, [](double x) { return std::fabs(x) <= 1e6; })) return false;
    for (int r = 0; r < 9; r += 3)
        if (!(std::fabs(std::hypot(h.rot[r], h.rot[r + 1], h.rot[r + 2]) - 1.f) <= 0.05f)) return false;
    return true;
}
inline std::vector<std::uint8_t> EncodeHooks(const Hooks& m) {
    const std::size_t n = std::min(m.list.size(), kHooksMax);
    std::vector<std::uint8_t> b(kHooksHeader + n * kHookEntry);
    b[0] = kMsgHooks, b[1] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kHooksHeader + i * kHookEntry;
        const Hook& h = m.list[i];
        e[0] = h.from;
        std::memcpy(e + 2, &h.gun, 2), std::memcpy(e + 8, h.pos, 24), std::memcpy(e + 32, h.rot, 36);
    }
    return b;
}
inline bool DecodeHooks(std::span<const std::uint8_t> b, Hooks* out) {
    if (b.size() < kHooksHeader || b[0] != kMsgHooks || b[1] > kHooksMax || b[2] || b[3] || b.size() != kHooksHeader + b[1] * kHookEntry) return false;
    Hooks m;
    std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kHooksHeader + i * kHookEntry;
        Hook h;
        h.from = e[0];
        std::memcpy(&h.gun, e + 2, 2), std::memcpy(h.pos, e + 8, 24), std::memcpy(h.rot, e + 32, 36);
        if (e[1] || e[4] || e[5] || e[6] || e[7] || !Sound(h)) return false;
        for (const Hook& o : m.list)
            if (o.from == h.from) return false;
        m.list.push_back(h);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
