#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The host's boss fight (type 34, docs/re/boss-sync.md step 2; log only on the guests): host -> guests, not relayed.
// Sent every kBossEveryMs while the host's catcher fight or boss battle is on, and for kBossTailMs after it ends.
// Little endian, kBossSize bytes:
//   [0] 34  [1] flags (kBoss*)  [2..3] 0  [4] u32 seq  [8] the boss's resource key (16, zero if none)
//   [24] u64 its entity id  [32] f32 life  [36] f32 max life  [40] f32 pos[3]
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgBoss = 34;
inline constexpr std::size_t kBossSize = 52;
inline constexpr std::uint64_t kBossEveryMs = 250, kBossTailMs = 2000;
struct Boss {
    enum : std::uint8_t {
        kFight = 1,           // BossBattle or InCombatCatcher on in the host's world
        kFound = 2,           // a boss is known: key, id, life and place are set
        kBossBattle = 4,      // the host's game state bits, as they are
        kInCombatCatcher = 8,
        kAfterBeatBoss = 16,
        kAll = 31,
    };
    std::uint8_t flags = 0;
    std::uint32_t seq = 0;
    std::array<std::uint8_t, 16> key{};
    std::uint64_t id = 0;
    float life = 0, max = 0;
    float pos[3] = {};
};
inline std::vector<std::uint8_t> EncodeBoss(const Boss& b) {
    std::vector<std::uint8_t> m(kBossSize);
    m[0] = kMsgBoss, m[1] = b.flags & Boss::kAll;
    std::memcpy(&m[4], &b.seq, 4), std::memcpy(&m[8], b.key.data(), 16), std::memcpy(&m[24], &b.id, 8);
    std::memcpy(&m[32], &b.life, 4), std::memcpy(&m[36], &b.max, 4), std::memcpy(&m[40], b.pos, 12);
    return m;
}
// False for a wrong type or size, unknown flags, nonzero reserved bytes, or values that are not finite or out of range.
inline bool DecodeBoss(std::span<const std::uint8_t> m, Boss* out) {
    if (m.size() != kBossSize || m[0] != kMsgBoss || (m[1] & ~Boss::kAll) || m[2] || m[3]) return false;
    Boss b;
    b.flags = m[1];
    std::memcpy(&b.seq, &m[4], 4), std::memcpy(b.key.data(), &m[8], 16), std::memcpy(&b.id, &m[24], 8);
    std::memcpy(&b.life, &m[32], 4), std::memcpy(&b.max, &m[36], 4), std::memcpy(b.pos, &m[40], 12);
    if (!std::isfinite(b.life) || !std::isfinite(b.max) || b.max < 0 || b.max > 1e7f || b.life < 0 || b.life > b.max)
        return false;
    for (float v : b.pos)
        if (!std::isfinite(v) || std::fabs(v) > 100000.f) return false;
    *out = b;
    return true;
}
}  // namespace ds2coop::net
