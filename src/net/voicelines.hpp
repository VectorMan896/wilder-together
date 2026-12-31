#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

// A line of the player's own voice that began: a grunt, a groan, a word (type 58, relayed; docs/re/partner-sounds.md). Every game has the
// same table of them. Little endian: u8 type, u8 0, u16 id (the sender's counter), the GUID of the sentence (16).
// Each goes out kLineSends times; the receiver plays an id once.
namespace ds2coop::net {
inline constexpr std::uint8_t kMsgLine = 58;
inline constexpr std::size_t kLineSize = 20;
inline constexpr unsigned kLineSends = 3;
struct Line {
    std::uint16_t id = 0;
    std::array<std::uint8_t, 16> sentence{};
};
inline std::vector<std::uint8_t> EncodeLine(const Line& l) {
    std::vector<std::uint8_t> b(kLineSize);
    b[0] = kMsgLine;
    std::memcpy(&b[2], &l.id, 2);
    std::memcpy(&b[4], l.sentence.data(), 16);
    return b;
}
inline bool DecodeLine(std::span<const std::uint8_t> b, Line* out) {
    if (b.size() != kLineSize || b[0] != kMsgLine || b[1]) return false;
    Line l;
    std::memcpy(&l.id, &b[2], 2);
    std::memcpy(l.sentence.data(), &b[4], 16);
    if (l.sentence == decltype(l.sentence){}) return false;
    *out = l;
    return true;
}
}  // namespace ds2coop::net
