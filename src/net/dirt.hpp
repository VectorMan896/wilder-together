#pragma once
// The dirt message: how dirty a player's suit is (docs/link-protocol.md, type 6), from the CPU records of its
// DSPlayerMeshPaintComponent: 12 stain types (water, sand, soot, mud, ..., docs/re/suit-dirt.md) x 24 body spheres,
// each a level 0..255 (power / the resource's maximum).
//
//   [0] message type (6)  [1] zero  [2..5] sequence u32  [6..7] type mask u16 (bit t: type t has a level; bits
//   12..15 zero), then for each set bit in ascending order 24 bytes: the levels of spheres 0..23
//
// Sent when it changes (at most kDirtMinMs apart) and again every kDirtRepeatMs. Each player sends their own.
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
