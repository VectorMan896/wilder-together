#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The chiral creatures on a player (type 49, relayed; docs/re/chiral-creatures.md): all that hang on the sender now, the whole
// list each time, also when it just became empty. Little endian: u8 type, u8 count, u16 zero, u32 seq, then per creature u16 id
// (new for each creature), u8 kind (1 rat, 2 spider), u8 state (the game's, 3..8), f32 size, the GUID of the helper of the
// player's skeleton it hangs on (16, zero: the player's own place), its place there f32 pos[3], f32 rot[9] (rows), and where that
// is from the player's place, along their axes, f32 at[3] (zero: not known).
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgCreatures = 49;
inline constexpr std::size_t kCreaturesHeader = 8, kCreatureEntry = 84, kCreaturesMax = 8;  // the game's own list holds 8
struct Creature {
    std::uint16_t id = 0;
    std::uint8_t kind = 0, state = 0;
    float size = 1;
    std::array<std::uint8_t, 16> helper{};
    float pos[3] = {};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float at[3] = {};
};
struct Creatures {
    std::uint32_t seq = 0;
    std::vector<Creature> list;
};
// What the game can have made: a known kind and state, on the player, not torn.
inline bool Sound(const Creature& c) {
    if (!c.id || c.kind < 1 || c.kind > 2 || c.state < 3 || c.state > 8 || !(c.size >= 0.05f && c.size <= 5.f)) return false;
    for (int i = 0; i < 3; ++i)
        if (!(std::fabs(c.pos[i]) <= 3.f && std::fabs(c.at[i]) <= 4.f)) return false;
    for (int r = 0; r < 9; r += 3)
        if (!(std::fabs(std::hypot(c.rot[r], c.rot[r + 1], c.rot[r + 2]) - 1.f) <= 0.05f)) return false;
    return true;
}
inline std::vector<std::uint8_t> EncodeCreatures(const Creatures& m) {
    const std::size_t n = std::min(m.list.size(), kCreaturesMax);
    std::vector<std::uint8_t> b(kCreaturesHeader + n * kCreatureEntry);
    b[0] = kMsgCreatures, b[1] = static_cast<std::uint8_t>(n);
    std::memcpy(&b[4], &m.seq, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = b.data() + kCreaturesHeader + i * kCreatureEntry;
        const Creature& c = m.list[i];
        std::memcpy(e, &c.id, 2), e[2] = c.kind, e[3] = c.state;
        std::memcpy(e + 4, &c.size, 4), std::memcpy(e + 8, c.helper.data(), 16);
        std::memcpy(e + 24, c.pos, 12), std::memcpy(e + 36, c.rot, 36), std::memcpy(e + 72, c.at, 12);
    }
    return b;
}
inline bool DecodeCreatures(std::span<const std::uint8_t> b, Creatures* out) {
    if (b.size() < kCreaturesHeader || b[0] != kMsgCreatures || b[1] > kCreaturesMax || b[2] || b[3] ||
        b.size() != kCreaturesHeader + b[1] * kCreatureEntry)
        return false;
    Creatures m;
    std::memcpy(&m.seq, &b[4], 4);
    for (std::size_t i = 0; i < b[1]; ++i) {
        const std::uint8_t* e = b.data() + kCreaturesHeader + i * kCreatureEntry;
        Creature c;
        std::memcpy(&c.id, e, 2), c.kind = e[2], c.state = e[3];
        std::memcpy(&c.size, e + 4, 4), std::memcpy(c.helper.data(), e + 8, 16);
        std::memcpy(c.pos, e + 24, 12), std::memcpy(c.rot, e + 36, 36), std::memcpy(c.at, e + 72, 12);
        if (!Sound(c)) return false;
        for (const Creature& o : m.list)
            if (o.id == c.id) return false;
        m.list.push_back(c);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
