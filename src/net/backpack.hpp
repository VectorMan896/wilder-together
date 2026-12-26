#pragma once
// The backpack message: how a player's backpack looks (docs/link-protocol.md, type 5), from the applied-look block of
// its DSBackpackComponent (+0x360, 0x22D8 bytes: 30 cells of 0x120 for the options, pouches and patches, then the
// accessories, colour and rain cover; docs/reverse-engineering.md, "The backpack").
//
//   [0] message type (5)  [1] zero  [2..5] sequence u32  [6] accessory 1 (0..8)  [7] accessory 2 (0..8)
//   [8..11] colour f32  [12] rain cover on (0/1)  [13] rain cover level (0..2)  [14..17] rain cover durability f32
//   [18..19] timefall wear u16 (the rust: 1 - life / its maximum, as a fraction of 65535)
//   [20] cell count (at most 30)  [21] zero
//   then per non-empty cell (id not 0), 11 bytes: index u8 (0..29), type u8 (1..94), id u32 (not 0, no id twice),
//   enabled u8 (0/1), rotation u16, flags u16
//
// A cell's position (+8, +0xC) and its helper pointer (+0x10, a pointer into the exe: different on each PC) are never
// sent: the receiver keeps its own. Colour: a palette index as a float, 0 <= colour < 64.
// Sent when it changes (at most kBackpackMinMs apart) and again every kBackpackRepeatMs.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgBackpack = 5;
inline constexpr std::size_t kBackpackHeader = 22;
inline constexpr int kWearTolerance = 131;  // 0.2 %: closer than this is the same (it creeps under timefall)
inline constexpr std::size_t kBackpackCell = 11;
inline constexpr std::size_t kBackpackCells = 30;
inline constexpr std::uint64_t kBackpackMinMs = 250;
inline constexpr std::uint64_t kBackpackRepeatMs = 5000;

struct BackpackCell {
    std::uint8_t index = 0;
    std::uint8_t type = 0;
    std::uint32_t id = 0;
    std::uint8_t enabled = 0;
    std::uint16_t rotation = 0;
    std::uint16_t flags = 0;
    bool operator==(const BackpackCell&) const = default;
};

struct Backpack {
    std::uint32_t seq = 0;
    std::uint8_t accessory[2] = {};
    float colour = 0;
    std::uint8_t rain_on = 0, rain_level = 0;
    float rain_durability = 0;
    std::uint16_t wear = 0;
    std::vector<BackpackCell> cells;  // index order, no index twice
    bool SameAs(const Backpack& o) const {
        return accessory[0] == o.accessory[0] && accessory[1] == o.accessory[1] && colour == o.colour &&
               rain_on == o.rain_on && rain_level == o.rain_level && rain_durability == o.rain_durability &&
               (wear > o.wear ? wear - o.wear : o.wear - wear) <= kWearTolerance && cells == o.cells;
    }
};

std::vector<std::uint8_t> EncodeBackpack(const Backpack& b);
// False for a malformed message: wrong type or size, a value out of its range, an index twice, a float that is not
// finite, nonzero padding.
bool DecodeBackpack(std::span<const std::uint8_t> in, Backpack* out);

}  // namespace ds2coop::net
