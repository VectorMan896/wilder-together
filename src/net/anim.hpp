#pragma once
// The animation block: a player's animation-graph inputs (docs/link-protocol.md, "pose + anim"), so the partner's body
// plays the same walk / run / turn as the player. The game side reads them from the player's AnimationManager
// (src/mod/motion.hpp): one table of variables, the same on both PCs (one player resource), of four types: 0 bool,
// 1 int, 2 float, 3 vec4.
//
//   [0..1] table size u16  [2..5] table hash u32 (names and types: both PCs must have the same table)
//   [6..7] entry count u16, then each entry: key u16 (index in bits 0-13, type in bits 14-15) and its value
//   (bool 1 byte, int / float 4 bytes, vec4 16 bytes)                                   all little-endian
//
// Packets are unreliable: the encoder repeats each change in the next kRepeats blocks and refreshes a rotating slice
// of the whole table in every block, so a lost packet heals within about half a second.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::size_t kAnimMaxVars = 1u << 14;  // the index bits
inline constexpr unsigned kAnimRepeats = 3;            // blocks that carry each change
inline constexpr unsigned kAnimRefresh = 32;           // unchanged entries refreshed per block (581 vars: ~0.6 s at 30/s)

struct AnimEntry {
    std::uint16_t index = 0;
    std::uint8_t type = 0;
    std::array<float, 4> value{};  // raw bytes: a bool is the first byte, an int the first 4
};

struct AnimBlock {
    std::uint16_t count = 0;
    std::uint32_t hash = 0;
    std::vector<AnimEntry> entries;
    std::uint32_t dropped = 0;  // entries left out: a float that is not finite or is beyond 1e6
};

// Bytes of a value of this type (0 for an unknown type).
std::size_t AnimValueSize(std::uint8_t type);

// False for a malformed block: short, trailing bytes, an index beyond the table. An entry with a float that is not
// finite or is beyond 1e6 is left out (counted in `dropped`), the rest kept. `in` must be exactly the block.
bool DecodeAnim(std::span<const std::uint8_t> in, AnimBlock* out);

// One per connection, on the sending thread.
class AnimEncoder {
public:
    void Reset();
    // Appends a block for this table (types[i], values[i], n entries) to *out, at most `budget` bytes. Entries that
    // do not fit wait for the next block (newest changes first).
    void Encode(const std::uint8_t* types, const std::array<float, 4>* values, std::size_t n, std::uint32_t hash,
                std::size_t budget, std::vector<std::uint8_t>* out);

private:
    std::uint32_t hash_ = 0;
    std::vector<std::array<float, 4>> sent_;  // the value each entry last changed to
    std::vector<std::uint8_t> repeats_;       // blocks that still have to carry its last change
    std::size_t cursor_ = 0;                  // the refresh slice
};

}  // namespace ds2coop::net
