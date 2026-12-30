#pragma once
// Shared order cargo (docs/link-protocol.md type 24; docs/re/shared-orders-design.md): with order_cargo=1, every game
// makes the same pieces for a shared order, and each player tells the others where the pieces it holds are, so the
// other games keep their own copies out of play while that player has them, put them down where that player did, and
// hand them in where that player did. Each player sends its own whole list; the host relays. A list replaces the
// sender's previous one.
//   [0] 24  [1] zero  [2..5] seq u32  [6] count u8 (0..kOrderCargoMax)  [7] zero [8..11] host world u32
//   per piece, 24 bytes: handle u64 (the order), index u16 (the piece: link bits 52..60), place u8, slot u8 (the
//   slot type it is in, for place 1), then 12 bytes: place 2 the position f32 x3; place 3 the terminal id u32 and
//   8 zero bytes; place 1 zero
// Sent when it changes (at most kOrderCargoMinMs apart) and again every kOrderCargoRepeatMs.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgOrderCargo = 24;
inline constexpr std::size_t kOrderCargoHeader = 12, kOrderCargoEntry = 24, kOrderCargoMax = 32;
inline constexpr std::uint64_t kOrderCargoMinMs = 250, kOrderCargoRepeatMs = 2000;

enum class CargoPlace : std::uint8_t {
    carried = 1,    // the sender has it (on them, in their vehicle or a box they put it in)
    dropped = 2,    // the sender put it down; it lies at pos
    handed_in = 3,  // the sender handed it in at terminal
};

struct OrderPiece {
    std::uint64_t handle = 0;
    std::uint16_t index = 0;
    CargoPlace place = CargoPlace::carried;
    std::uint8_t slot = 0;
    float pos[3] = {};
    std::uint32_t terminal = 0;
    bool operator==(const OrderPiece& o) const;
};
struct OrderCargo {
    std::uint32_t seq = 0, world = 0;
    std::vector<OrderPiece> pieces;  // at most kOrderCargoMax (more are not encoded)
    bool SameAs(const OrderCargo& o) const { return world==o.world && pieces == o.pieces; }
};

std::vector<std::uint8_t> EncodeOrderCargo(const OrderCargo& c);
// False for a malformed one: wrong type or size, a count over kOrderCargoMax, nonzero padding, an unknown place, an
// index over 511, a position not finite or beyond 1e6, nonzero bytes where the place has none.
bool DecodeOrderCargo(std::span<const std::uint8_t> in, OrderCargo* out);

}  // namespace ds2coop::net
