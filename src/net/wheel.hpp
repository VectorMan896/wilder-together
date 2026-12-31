#pragma once
// Who drives which truck or bike (type 55, not relayed; docs/re/vehicles.md, "One owner for each truck"). Little endian, each every 250 ms:
//   what a guest says, guest -> host, while it sits in a truck and for a second after: u8 55, u8 1, u8 state (0 in none, 1 at the wheel,
//     2 gave way: it is the passenger of the one the host named, or gets off the bike), u8 whose (0 a vehicle of its own copy of the world,
//     1..4 one that is only shown there for player 0..3, 5 the same, and the number is its name: truckowner.hpp, Names), u32 world, u32 seq, u64 the vehicle's number (0 for one that is only shown),
//     u8[16] its kind, f64[3] where it stood before anybody drove it.
//   the host's word, host -> every guest, while a guest says something: u8 55, u8 2, u16 0, u32 world, u32 seq, u8[4] per player who drives
//     the truck that player got into: 0..3, 0xFF not decided.
// State, not orders: a lost one is made good by the next.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ds2coop::net {
inline constexpr std::uint8_t kMsgWheel = 55;
inline constexpr std::size_t kWheelSaySize = 60, kWheelWordSize = 16;
inline constexpr std::uint8_t kWheelNobody = 0xFF, kWheelNamed = 5;
enum class WheelState : std::uint8_t { none = 0, drives = 1, gave_way = 2 };
// The game's number of a saved vehicle (entity +0x320): a counter (bits 0..40), its place in a table (41..55) and its kind (56..63). It is
// kept in the save, so a copy of a world has the same numbers. Only the place in the table may be another after a load.
inline std::uint64_t WheelId(std::uint64_t entity_number) {
    return !entity_number || entity_number == ~0ull ? 0 : entity_number & 0xFF0001FFFFFFFFFFull;
}
struct WheelSay {
    WheelState state = WheelState::none;
    std::uint8_t of = 0;
    std::uint32_t world = 0, seq = 0;
    std::uint64_t id = 0;
    std::array<std::uint8_t, 16> kind{};
    double stood[3] = {};
};
struct WheelWord {
    std::uint32_t world = 0, seq = 0;
    std::array<std::uint8_t, 4> driver{kWheelNobody, kWheelNobody, kWheelNobody, kWheelNobody};
};

inline std::vector<std::uint8_t> EncodeWheelSay(const WheelSay& s) {
    std::vector<std::uint8_t> m(kWheelSaySize);
    m[0] = kMsgWheel, m[1] = 1, m[2] = static_cast<std::uint8_t>(s.state), m[3] = s.of;
    std::memcpy(&m[4], &s.world, 4), std::memcpy(&m[8], &s.seq, 4), std::memcpy(&m[12], &s.id, 8);
    std::copy(s.kind.begin(), s.kind.end(), m.begin() + 20);
    std::memcpy(&m[36], s.stood, 24);
    return m;
}
inline bool DecodeWheelSay(std::span<const std::uint8_t> m, WheelSay* out) {
    if (m.size() != kWheelSaySize || m[0] != kMsgWheel || m[1] != 1 || m[2] > 2 || m[3] > kWheelNamed) return false;
    WheelSay s;
    s.state = static_cast<WheelState>(m[2]), s.of = m[3];
    std::memcpy(&s.world, &m[4], 4), std::memcpy(&s.seq, &m[8], 4), std::memcpy(&s.id, &m[12], 8);
    std::copy(m.begin() + 20, m.begin() + 36, s.kind.begin());
    std::memcpy(s.stood, &m[36], 24);
    const bool named = s.of == kWheelNamed;
    if (!s.world || (!named && s.id != WheelId(s.id))) return false;
    if (s.state == WheelState::none ? s.id || s.of : named ? !s.id : (s.id != 0) == (s.of != 0)) return false;
    for (double v : s.stood)
        if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
    *out = s;
    return true;
}
inline std::vector<std::uint8_t> EncodeWheelWord(const WheelWord& w) {
    std::vector<std::uint8_t> m(kWheelWordSize);
    m[0] = kMsgWheel, m[1] = 2;
    std::memcpy(&m[4], &w.world, 4), std::memcpy(&m[8], &w.seq, 4);
    std::copy(w.driver.begin(), w.driver.end(), m.begin() + 12);
    return m;
}
inline bool DecodeWheelWord(std::span<const std::uint8_t> m, WheelWord* out) {
    if (m.size() != kWheelWordSize || m[0] != kMsgWheel || m[1] != 2 || m[2] || m[3]) return false;
    WheelWord w;
    std::memcpy(&w.world, &m[4], 4), std::memcpy(&w.seq, &m[8], 4);
    std::copy(m.begin() + 12, m.end(), w.driver.begin());
    if (!w.world) return false;
    for (std::uint8_t d : w.driver)
        if (d > 3 && d != kWheelNobody) return false;
    *out = w;
    return true;
}
}  // namespace ds2coop::net
