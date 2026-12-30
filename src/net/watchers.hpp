#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Watchers (type 48, relayed; docs/re/watchers.md): those alive near a player in that player's world, and those that died there in the
// last 30 s. Little endian: u8 type, u8 alive, u8 died, u8 0, u16 area, u16 0, u32 seq; per Watcher alive guid (16), u8 kind, u8 life
// percent (255 unknown), u16 seconds it was seen for, f32 pos[3]; per dead one guid (16), u8 kind, 3 zero bytes, u32 event.
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgWatchers = 48;
inline constexpr std::size_t kWatchersHeader = 12, kWatcherEntry = 32, kWatcherDeathEntry = 24, kWatchersMax = 16, kWatcherDeathsMax = 8;
enum class WatcherKind : std::uint8_t { floating = 1, hunter = 2 };  // DSGazerWatcherComponent, DSHunterWatcherComponent
using WatcherId = std::array<std::uint8_t, 16>;
struct Watcher {
    WatcherId id{};
    WatcherKind kind = WatcherKind::floating;
    std::uint8_t life = 255;
    std::uint16_t seen_s = 0;
    float pos[3] = {};
};
struct WatcherDeath {
    WatcherId id{};
    WatcherKind kind = WatcherKind::floating;
    std::uint32_t event = 0;
};
struct Watchers {
    std::uint16_t area = 0;
    std::uint32_t seq = 0;
    std::vector<Watcher> alive;
    std::vector<WatcherDeath> died;
};
inline bool WatcherKindOk(std::uint8_t k) { return k == 1 || k == 2; }
inline std::vector<std::uint8_t> EncodeWatchers(const Watchers& m) {
    const std::size_t n = std::min(m.alive.size(), kWatchersMax), d = std::min(m.died.size(), kWatcherDeathsMax);
    std::vector<std::uint8_t> b(kWatchersHeader + n * kWatcherEntry + d * kWatcherDeathEntry);
    b[0] = kMsgWatchers, b[1] = static_cast<std::uint8_t>(n), b[2] = static_cast<std::uint8_t>(d);
    std::memcpy(&b[4], &m.area, 2), std::memcpy(&b[8], &m.seq, 4);
    std::uint8_t* e = b.data() + kWatchersHeader;
    for (std::size_t i = 0; i < n; ++i, e += kWatcherEntry) {
        const Watcher& w = m.alive[i];
        std::memcpy(e, w.id.data(), 16), e[16] = static_cast<std::uint8_t>(w.kind), e[17] = w.life;
        std::memcpy(e + 18, &w.seen_s, 2), std::memcpy(e + 20, w.pos, 12);
    }
    for (std::size_t i = 0; i < d; ++i, e += kWatcherDeathEntry) {
        const WatcherDeath& w = m.died[i];
        std::memcpy(e, w.id.data(), 16), e[16] = static_cast<std::uint8_t>(w.kind), std::memcpy(e + 20, &w.event, 4);
    }
    return b;
}
inline bool DecodeWatchers(std::span<const std::uint8_t> b, Watchers* out) {
    if (b.size() < kWatchersHeader || b[0] != kMsgWatchers || b[1] > kWatchersMax || b[2] > kWatcherDeathsMax || b[3] || b[6] || b[7] ||
        b.size() != kWatchersHeader + b[1] * kWatcherEntry + b[2] * kWatcherDeathEntry)
        return false;
    Watchers m;
    std::memcpy(&m.area, &b[4], 2), std::memcpy(&m.seq, &b[8], 4);
    const std::uint8_t* e = b.data() + kWatchersHeader;
    for (std::size_t i = 0; i < b[1]; ++i, e += kWatcherEntry) {
        Watcher w;
        std::memcpy(w.id.data(), e, 16), std::memcpy(&w.seen_s, e + 18, 2), std::memcpy(w.pos, e + 20, 12);
        if (w.id == WatcherId{} || !WatcherKindOk(e[16]) || (e[17] > 100 && e[17] != 255)) return false;
        for (float v : w.pos)
            if (!std::isfinite(v) || std::fabs(v) > 100000.f) return false;
        w.kind = static_cast<WatcherKind>(e[16]), w.life = e[17];
        m.alive.push_back(w);
    }
    for (std::size_t i = 0; i < b[2]; ++i, e += kWatcherDeathEntry) {
        WatcherDeath w;
        std::memcpy(w.id.data(), e, 16), std::memcpy(&w.event, e + 20, 4);
        if (w.id == WatcherId{} || !WatcherKindOk(e[16]) || e[17] || e[18] || e[19]) return false;
        w.kind = static_cast<WatcherKind>(e[16]);
        m.died.push_back(w);
    }
    *out = std::move(m);
    return true;
}
}  // namespace ds2coop::net
