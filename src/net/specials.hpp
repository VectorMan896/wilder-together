#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// Special weapons (type 52, relayed; docs/re/special-weapons.md): what the shot message (type 18) cannot carry, one event a message.
// Little endian: u8 type, u8 what, u16 id (the sender's counter; each id once), then
//   bola: u16 weapon, u16 0, f64 pos[3], f32 rot[9]: where the bola left the gun
//   beam: u16 weapon, u8 firing (0 charging), u8 0: every 100 ms while it is on
//   down: u16 attack (what the last hit was), u8 type (0 Dead, 1 Faint, 2 Sleep, 3 Restrained), u8 0, the MULE's uuid (16)
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgSpecial = 52;
inline constexpr unsigned kSpecialSends = 3;  // a beam: 1
struct Special {
    enum What : std::uint8_t { kBola = 1, kBeam = 2, kDown = 3 };
    std::uint8_t what = kBeam;
    std::uint16_t id = 0;
    std::uint16_t weapon = 0;  // kDown: the attack
    std::uint8_t state = 0;    // kBeam: firing; kDown: the type
    double pos[3] = {};
    float rot[9] = {};
    std::array<std::uint8_t, 16> uuid{};
};
inline std::vector<std::uint8_t> EncodeSpecial(const Special& s) {
    std::vector<std::uint8_t> b(s.what == Special::kBola ? 68 : s.what == Special::kDown ? 24 : 8);
    b[0] = kMsgSpecial, b[1] = s.what;
    std::memcpy(&b[2], &s.id, 2), std::memcpy(&b[4], &s.weapon, 2);
    if (s.what == Special::kBola) std::memcpy(&b[8], s.pos, 24), std::memcpy(&b[32], s.rot, 36);
    else b[6] = s.state;
    if (s.what == Special::kDown) std::memcpy(&b[8], s.uuid.data(), 16);
    return b;
}
inline bool DecodeSpecial(std::span<const std::uint8_t> b, Special* out) {
    if (b.size() < 8 || b[0] != kMsgSpecial || b[7]) return false;
    Special s;
    s.what = b[1];
    std::memcpy(&s.id, &b[2], 2), std::memcpy(&s.weapon, &b[4], 2);
    switch (s.what) {
        case Special::kBola:
            if (b.size() != 68 || b[6]) return false;
            std::memcpy(s.pos, &b[8], 24), std::memcpy(s.rot, &b[32], 36);
            for (double v : s.pos)
                if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
            for (float v : s.rot)
                if (!std::isfinite(v) || std::fabs(v) > 1.01f) return false;
            break;
        case Special::kBeam:
            if (b.size() != 8 || b[6] > 1) return false;
            s.state = b[6];
            break;
        case Special::kDown:
            if (b.size() != 24 || b[6] > 3) return false;
            s.state = b[6];
            std::memcpy(s.uuid.data(), &b[8], 16);
            if (s.uuid == decltype(s.uuid){}) return false;
            break;
        default: return false;
    }
    *out = s;
    return true;
}
}  // namespace ds2coop::net
