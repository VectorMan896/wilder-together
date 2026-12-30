#pragma once
// The dirt message: how dirty a player's suit is (docs/link-protocol.md, type 6), from the CPU records of its
// DSPlayerMeshPaintComponent: 12 stain types (water, sand, soot, mud, ..., docs/re/suit-dirt.md) x 24 body spheres,
// each a level 0..255: the root of power / the resource's maximum. The maximum is 15, thick tar or snow, but one step in
// sand is 0.01, mud 0.2, a wound's blood 0.75: told evenly, a step was 0.06 and light dirt was lost.
//
//   [0] message type (6)  [1] zero  [2..5] sequence u32  [6..7] type mask u16 (bit t: type t has a level; bits
//   12..15 zero), then for each set bit in ascending order 24 bytes: the levels of spheres 0..23
//
// Sent when it changes (at most kDirtMinMs apart) and again every kDirtRepeatMs. Each player sends their own.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgDirt = 6;
inline constexpr std::size_t kDirtTypes = 12;
inline constexpr std::size_t kDirtSpheres = 24;
inline constexpr std::size_t kDirtHeader = 8;
inline constexpr int kDirtTolerance = 2;  // of 255: closer than this is the same
inline constexpr std::uint64_t kDirtMinMs = 500;
inline constexpr std::uint64_t kDirtRepeatMs = 5000;

inline std::uint8_t DirtLevel(float power, float max) {
    const float f = power / max;  // NaN: 0
    return f > 0 ? static_cast<std::uint8_t>(std::lround(std::sqrt(f < 1 ? f : 1.f) * 255)) : std::uint8_t{0};
}
inline float DirtPower(std::uint8_t level, float max) { return level / 255.f * (level / 255.f) * max; }
// The power to add to a copy that has `have` (less than 0: to take off), 0 if it is right: within one level, or less than the
// game's smallest brush (0.004), which would only go to and fro.
inline float DirtMissing(std::uint8_t level, float have, float max) {
    const int off = int{level} - int{DirtLevel(have, max)};
    const float d = DirtPower(level, max) - have;
    return (off >= -1 && off <= 1) || std::fabs(d) < 0.004f ? 0.f : d;
}

struct Dirt {
    std::uint32_t seq = 0;
    std::uint8_t level[kDirtTypes][kDirtSpheres] = {};
    std::uint16_t Mask() const;
    bool SameAs(const Dirt& o) const;
};

std::vector<std::uint8_t> EncodeDirt(const Dirt& d);
// False for a malformed message: wrong type or size, a mask bit past the last type, nonzero padding.
bool DecodeDirt(std::span<const std::uint8_t> in, Dirt* out);

}  // namespace ds2coop::net
