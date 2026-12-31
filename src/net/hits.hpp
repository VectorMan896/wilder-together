#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// The effect a hit drew on a player, or a player's own blow on what it struck: blood, sparks, dust, with its sound (type 54, relayed;
// docs/re/partner-hits.md). Sent by who was hit, or who struck, for show only. The game picks the effect by two materials: what hit and what was hit. Little endian: u8 type, u8 flags (the game's own seven,
// bit 7: a blow of the sender's), u16 id (the sender's counter), the two materials' GUIDs (16 each), u32 context (a third key of the pick), and its place in the
// world: f32 at[3] from the player's place, f32 rot[9] (rows), f32 way[3] (what hit came along it, metres a second), f32 strength.
// Each goes out kHitSends times; the receiver shows an id once.
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgHit = 54;
inline constexpr std::size_t kHitSize = 104;
inline constexpr unsigned kHitSends = 3;
struct Hit {
    static constexpr std::uint8_t kBlow = 0x80;
    std::uint16_t id = 0;
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 16> by{}, on{};
    std::uint32_t context = 0;
    float at[3] = {};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float way[3] = {};
    float strength = 1;
};
// On or beside a player, not torn. NaN fails each of these.
inline bool Sound(const Hit& h) {
    if (h.by == std::array<std::uint8_t, 16>{} || h.on == std::array<std::uint8_t, 16>{}) return false;
    if (!(h.strength >= 0 && h.strength <= 10)) return false;
    for (int i = 0; i < 3; ++i)
        if (!(std::fabs(h.at[i]) <= 4.f && std::fabs(h.way[i]) <= 5000.f)) return false;
    for (int r = 0; r < 9; r += 3)
        if (!(std::fabs(std::hypot(h.rot[r], h.rot[r + 1], h.rot[r + 2]) - 1.f) <= 0.05f)) return false;
    return true;
}
inline std::vector<std::uint8_t> EncodeHit(const Hit& h) {
    std::vector<std::uint8_t> b(kHitSize);
    b[0] = kMsgHit, b[1] = h.flags;
    std::memcpy(&b[2], &h.id, 2);
    std::memcpy(&b[4], h.by.data(), 16), std::memcpy(&b[20], h.on.data(), 16);
    std::memcpy(&b[36], &h.context, 4);
    std::memcpy(&b[40], h.at, 12), std::memcpy(&b[52], h.rot, 36), std::memcpy(&b[88], h.way, 12);
    std::memcpy(&b[100], &h.strength, 4);
    return b;
}
inline bool DecodeHit(std::span<const std::uint8_t> b, Hit* out) {
    if (b.size() != kHitSize || b[0] != kMsgHit) return false;
    Hit h;
    h.flags = b[1];
    std::memcpy(&h.id, &b[2], 2);
    std::memcpy(h.by.data(), &b[4], 16), std::memcpy(h.on.data(), &b[20], 16);
    std::memcpy(&h.context, &b[36], 4);
    std::memcpy(h.at, &b[40], 12), std::memcpy(h.rot, &b[52], 36), std::memcpy(h.way, &b[88], 12);
    std::memcpy(&h.strength, &b[100], 4);
    if (!Sound(h)) return false;
    *out = h;
    return true;
}
// A direction told along the axes `from` (rows), in the world, where those axes are `to`. A hit pinned to a joint has its way in the joint's axes.
inline void Turn(const float from[9], const float to[9], const float in[3], float out[3]) {
    out[0] = out[1] = out[2] = 0;
    for (int r = 0; r < 3; ++r) {
        const float along = in[0] * from[3 * r] + in[1] * from[3 * r + 1] + in[2] * from[3 * r + 2];
        for (int i = 0; i < 3; ++i) out[i] += along * to[3 * r + i];
    }
}
}  // namespace ds2coop::net
