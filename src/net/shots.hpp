#pragma once
// Shots (docs/link-protocol.md type 18; issue #7): the bullets a player's guns fire (DSBulletSystem's add-a-bullet,
// docs/re/gun-shots.md), so the other players' games fire the same bullet from that player's copy. Every player sends
// its own; the host relays. Protocol 13: each shot carries the bullet record's data (all but its pointers), so the
// receiver adds an exact copy.
//   [0] 18  [1] zero  [2] count (1..kShotsMax)  [3] zero
//   per shot, 184 bytes: id u16 (the sender's counter, random start, +1 per bullet), zero u16, record bytes
//   +0x04..+0x07 (flags: +0x04 bullet class), record bytes +0x70..+0x11F (+0x70 gun u16, +0x72 ammo u16 x3, +0x78 start
//   f64 x3, +0x90 velocity f32 x3, +0xAC, +0xB0 ... the spread seed at +0x100..)
// Each shot rides in kShotSends messages (one per frame while any is pending); the receiver handles each id once.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <array>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgShots = 18;
inline constexpr std::size_t kShotHead = 0x04, kShotHeadSize = 4, kShotBody = 0x70, kShotBodySize = 0x120 - 0x70;
inline constexpr std::size_t kShotsHeader = 4, kShotSize = 4 + kShotHeadSize + kShotBodySize, kShotsMax = 5;
inline constexpr unsigned kShotSends = 3;

// The record's offsets kept: the first 4 bytes are record +0x04.., the rest record +0x70...
struct Shot {
    std::uint16_t id = 0;
    std::array<std::uint8_t, kShotHeadSize> head{};  // record +0x04..+0x07
    std::array<std::uint8_t, kShotBodySize> body{};  // record +0x70..+0x11F

    template <class T>
    T At(std::size_t record_off) const {  // a value at a record offset in the body
        T v;
        std::memcpy(&v, body.data() + (record_off - kShotBody), sizeof(v));
        return v;
    }
    template <class T>
    void Set(std::size_t record_off, T v) {
        std::memcpy(body.data() + (record_off - kShotBody), &v, sizeof(v));
    }
    std::uint16_t Gun() const { return At<std::uint16_t>(0x70); }
    std::uint16_t Ammo(int i) const { return At<std::uint16_t>(0x72 + 2 * i); }
    double Start(int i) const { return At<double>(0x78 + 8 * i); }
    float Velocity(int i) const { return At<float>(0x90 + 4 * i); }
    std::uint8_t BulletClass() const { return head[0]; }
};

// At most kShotsMax shots are encoded (the first ones); an empty list makes a message Decode rejects: don't.
std::vector<std::uint8_t> EncodeShots(std::span<const Shot> shots);
// False for a malformed one: wrong type or size, count 0 or over kShotsMax, nonzero padding, a value not finite, a
// position beyond 1e7 or a speed beyond 1e5.
bool DecodeShots(std::span<const std::uint8_t> in, std::vector<Shot>* out);

}  // namespace ds2coop::net
