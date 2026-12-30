#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Holograms of thrown devices (type 45, relayed; docs/re/decoy-sync.md): all that a player's own devices project now, the whole
// list each time, also when it just became empty. Little endian: u8 type, u8 count, u16 area, u32 seq, then per hologram u16 id
// (new for each projection), u16 projectile, u32 age ms, its resource's GUID (16), f32 pos[3], i16 rot[9] (of 32767).
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgHolograms = 45;
inline constexpr std::size_t kHologramsHeader = 8, kHologramEntry = 54, kHologramsMax = 8;
struct Hologram {
    std::uint16_t id = 0, projectile = 0;
    std::uint32_t age_ms = 0;
    std::array<std::uint8_t, 16> resource{};
    float pos[3] = {};
    float rot[9] = {};
};
struct Holograms {
    std::uint16_t area = 0;
    std::uint32_t seq = 0;
    std::vector<Hologram> list;
};
inline std::vector<std::uint8_t> EncodeHolograms(const Holograms& m) {
    const std::size_t n = std::min(m.list.size(), kHologramsMax);
    std::vector<std::uint8_t> b(kHologramsHeader + n * kHologramEntry);
    b[0] = kMsgHolograms, b[1] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[2], &m.area, 2), std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kHologramsHeader + i * kHologramEntry;
        const Hologram& h = m.list[i];
        std::int16_t r[9];
        for (int k = 0; k < 9; ++k) r[k] = static_cast<std::int16_t>(std::lround(std::clamp(h.rot[k], -1.f, 1.f) * 32767.f));
        std::memcpy(e, &h.id, 2), std::memcpy(e + 2, &h.projectile, 2), std::memcpy(e + 4, &h.age_ms, 4);
        std::memcpy(e + 8, h.resource.data(), 16), std::memcpy(e + 24, h.pos, 12), std::memcpy(e + 36, r, 18);
    }
    return b;
}
inline bool DecodeHolograms(std::span<const std::uint8_t> b, Holograms* out) {
    if (b.size() < kHologramsHeader || b[0] != kMsgHolograms || b[1] > kHologramsMax || b.size() != kHologramsHeader + b[1] * kHologramEntry)
        return false;
    Holograms m;
    std::memcpy(&m.area, &b[2], 2), std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kHologramsHeader + i * kHologramEntry;
        Hologram h;
        std::int16_t r[9];
        std::memcpy(&h.id, e, 2), std::memcpy(&h.projectile, e + 2, 2), std::memcpy(&h.age_ms, e + 4, 4);
        std::memcpy(h.resource.data(), e + 8, 16), std::memcpy(h.pos, e + 24, 12), std::memcpy(r, e + 36, 18);
        for (float v : h.pos)
            if (!std::isfinite(v) || std::fabs(v) > 100000.f) return false;
        for (int k = 0; k < 9; ++k) h.rot[k] = r[k] / 32767.f;
        for (int c = 0; c < 9; c += 3)  // each axis must still be about 1 long: anything else draws a torn body
            if (std::fabs(std::hypot(h.rot[c], h.rot[c + 1], h.rot[c + 2]) - 1.f) > 0.05f) return false;
        if (!h.id || h.resource == decltype(h.resource){}) return false;
        for (const Hologram& o : m.list)
            if (o.id == h.id) return false;
        m.list.push_back(h);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
