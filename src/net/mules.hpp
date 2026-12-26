#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// MULE positions (type 30, relayed): where the MULEs a player runs stand in that player's world. A MULE has the same
// locator uuid in every world. Little endian: u8 type, u8 count, u16 0, u32 seq, then per MULE uuid (16), f32 pos[3],
// i16 heading (1/10000 rad), u16 distance from that player (decimetres).
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgMules = 30;
inline constexpr std::size_t kMulesHeader = 8, kMuleEntry = 32, kMulesMax = 33;
struct MulePos {
    std::array<std::uint8_t, 16> uuid{};
    float pos[3] = {};
    float heading = 0;  // -pi..pi
    float dist = 0;     // metres
};
struct Mules {
    std::uint32_t seq = 0;
    std::vector<MulePos> list;
};
inline std::vector<std::uint8_t> EncodeMules(const Mules& m) {
    const std::size_t n = std::min(m.list.size(), kMulesMax);
    std::vector<std::uint8_t> b(kMulesHeader + n * kMuleEntry);
    b[0] = kMsgMules, b[1] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kMulesHeader + i * kMuleEntry;
        const MulePos& p = m.list[i];
        const auto h = static_cast<std::int16_t>(std::clamp(p.heading, -3.2f, 3.2f) * 10000.f);
        const auto d = static_cast<std::uint16_t>(std::clamp(p.dist, 0.f, 6500.f) * 10.f);
        std::memcpy(e, p.uuid.data(), 16), std::memcpy(e + 16, p.pos, 12), std::memcpy(e + 28, &h, 2), std::memcpy(e + 30, &d, 2);
    }
    return b;
}
inline bool DecodeMules(std::span<const std::uint8_t> b, Mules* out) {
    if (b.size() < kMulesHeader || b[0] != kMsgMules || b[1] > kMulesMax || b[2] || b[3] ||
        b.size() != kMulesHeader + b[1] * kMuleEntry)
        return false;
    Mules m;
    std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kMulesHeader + i * kMuleEntry;
        MulePos p;
        std::int16_t h;
        std::uint16_t d;
        std::memcpy(p.uuid.data(), e, 16), std::memcpy(p.pos, e + 16, 12), std::memcpy(&h, e + 28, 2), std::memcpy(&d, e + 30, 2);
        for (float v : p.pos)
            if (!std::isfinite(v) || std::fabs(v) > 100000.f) return false;
        if (p.uuid == decltype(p.uuid){}) return false;
        p.heading = h / 10000.f, p.dist = d / 10.f;
        m.list.push_back(p);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
