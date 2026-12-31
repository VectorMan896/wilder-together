#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The tar puddle and the hunters that hold a player a BT caught (type 57, relayed; docs/re/grab-hunters.md): all there are in the
// sender's game now, the whole list each time, also when it just became empty. Little endian: u8 type, u8 count, u16 area, u32 seq,
// then per thing u16 id (new for each one), u8 puddle (1) or hunter (0), u8 zero, the GUID of its EntityResource (16), f32 pos[3], the
// first two rows of its rotation as i16[6] (/32767; the third is their cross product), f32 the size of its model.
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgGrabs = 57;
inline constexpr std::size_t kGrabsHeader = 8, kGrabEntry = 48, kGrabsMax = 20;
struct GrabThing {
    std::uint16_t id = 0;
    bool puddle = false;
    std::array<std::uint8_t, 16> resource{};
    float pos[3] = {};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float size = 1;
};
struct Grabs {
    std::uint16_t area = 0;
    std::uint32_t seq = 0;
    std::vector<GrabThing> list;
};
// What a game can have: a real place, axes that are axes, a size that hides nothing.
inline bool Sound(const GrabThing& g) {
    if (!g.id || g.resource == std::array<std::uint8_t, 16>{} || !(g.size >= 0.001f && g.size <= 100.f)) return false;
    for (const float v : g.pos)
        if (!(std::fabs(v) <= 100000.f)) return false;
    const float* r = g.rot;
    for (int k = 0; k < 6; k += 3)
        if (!(std::fabs(std::hypot(r[k], r[k + 1], r[k + 2]) - 1.f) <= 0.02f)) return false;
    return std::fabs(r[0] * r[3] + r[1] * r[4] + r[2] * r[5]) <= 0.02f;
}
inline std::vector<std::uint8_t> EncodeGrabs(const Grabs& m) {
    const std::size_t n = std::min(m.list.size(), kGrabsMax);
    std::vector<std::uint8_t> b(kGrabsHeader + n * kGrabEntry);
    b[0] = kMsgGrabs, b[1] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[2], &m.area, 2), std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kGrabsHeader + i * kGrabEntry;
        const GrabThing& g = m.list[i];
        std::int16_t rows[6];
        for (int k = 0; k < 6; ++k) rows[k] = static_cast<std::int16_t>(std::lround(std::clamp(g.rot[k], -1.f, 1.f) * 32767));
        std::memcpy(e, &g.id, 2), e[2] = g.puddle, std::memcpy(e + 4, g.resource.data(), 16);
        std::memcpy(e + 20, g.pos, 12), std::memcpy(e + 32, rows, 12), std::memcpy(e + 44, &g.size, 4);
    }
    return b;
}
inline bool DecodeGrabs(std::span<const std::uint8_t> b, Grabs* out) {
    if (b.size() < kGrabsHeader || b[0] != kMsgGrabs || b[1] > kGrabsMax || b.size() != kGrabsHeader + b[1] * kGrabEntry) return false;
    Grabs m;
    std::memcpy(&m.area, &b[2], 2), std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kGrabsHeader + i * kGrabEntry;
        GrabThing g;
        std::int16_t rows[6];
        std::memcpy(&g.id, e, 2), g.puddle = e[2] == 1, std::memcpy(g.resource.data(), e + 4, 16);
        std::memcpy(g.pos, e + 20, 12), std::memcpy(rows, e + 32, 12), std::memcpy(&g.size, e + 44, 4);
        float* r = g.rot;
        for (int k = 0; k < 6; ++k) r[k] = rows[k] / 32767.f;
        r[6] = r[1] * r[5] - r[2] * r[4], r[7] = r[2] * r[3] - r[0] * r[5], r[8] = r[0] * r[4] - r[1] * r[3];
        if (e[2] > 1 || e[3] || !Sound(g)) return false;
        for (const GrabThing& o : m.list)
            if (o.id == g.id) return false;
        m.list.push_back(g);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
