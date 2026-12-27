#pragma once
// A save of the game as it lies in its memory (docs/re/join-leave.md): a head of 0x200 bytes (+0x24 the save's version, +0x1EC the MD5 of
// the rest with its first byte ^ 6, +0x1FC the rest's size u32), then the world. Packed for the way to a guest:
//   [0..3] "WTW1"  [4..7] the host's world u32 (net/roster.hpp)  [8..11] size unpacked u32  then XPRESS_HUFF
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace ds2coop::net {

inline constexpr std::size_t kSaveHead = 0x200, kSaveMax = 0x1000000;
inline constexpr std::uint8_t kSaveVersion = 10;

// The size of the save at `buffer` (kSaveMax bytes), its head included; 0: there is none that this game knows.
std::size_t SaveSize(std::span<const std::uint8_t> buffer);
// Empty when it cannot be packed. Writes the MD5 into `save`: the game leaves it out of one kept in memory.
std::vector<std::uint8_t> PackWorld(std::vector<std::uint8_t>* save, std::uint32_t world);
// Empty, and why, for anything but a whole save of this game's version.
std::vector<std::uint8_t> UnpackWorld(std::span<const std::uint8_t> packed, std::uint32_t* world, std::string* error);

}  // namespace ds2coop::net
