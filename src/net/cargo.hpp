#pragma once
// The cargo message: what a player carries (docs/link-protocol.md, type 4), so the partner's copy can show it. One
// entry per piece of cargo in the player's carrier slots (backpack, arms, waist, hands, hooks...; not the worn boots,
// which the gear message carries). A piece is named by its NameCode (DSGameBaggageListItem +0x44, from the game's
// data: the same on both PCs) and placed by its slot type, stack and level, as the sender's game laid it out.
//
//   [0] message type (4)  [1] zero  [2..5] sequence u32  [6] count (at most kCargoMax)  [7] zero
//   then per piece, 18 bytes: key u32 (the low 32 bits of the sender's record id: tells pieces apart between
//   messages), name code u32, slot type u8, stack u8, level u8, flags u8 (bit 0 kCargoGlow, 1 kCargoInHand, 2 kCargoWeaponHidden, 3 kCargoHostPiece; other bits zero), case
//   u16, contents u16 (durability as a fraction of the item's maximum, 0..65535), amount u16
//
// Sent when it changes (at most kCargoMinMs apart) and again every kCargoRepeatMs; the receiver keeps the newest by
// sequence. More than kCargoMax pieces: the first kCargoMax are sent.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgCargo = 4;
inline constexpr std::size_t kCargoHeader = 8;
inline constexpr std::size_t kCargoPiece = 18;
inline constexpr std::size_t kCargoMax = 60;  // 8 + 60 * 18 = 1088 bytes: one packet
inline constexpr std::uint64_t kCargoMinMs = 250;
inline constexpr std::uint64_t kCargoRepeatMs = 2000;
// The piece glows in the sender's game: it is in an order for the delivery area the sender stands in
// (docs/re/delivery-glow.md).
inline constexpr std::uint8_t kCargoGlow = 1;
// A gun (in a weapon slot): in the sender's hand; not shown at all (the sender's game hides it).
inline constexpr std::uint8_t kCargoInHand = 2;
inline constexpr std::uint8_t kCargoWeaponHidden = 4;
// The guest's copy of a host floor piece (protocol 19): its key is the low 32 bits of the HOST's record id, and the
// host's game shows its own record on the guest's body instead of a display copy.
inline constexpr std::uint8_t kCargoHostPiece = 8;
inline constexpr bool HandSlot(std::uint8_t slot) { return slot == 8 || slot == 9; }  // the right hand, the left
inline constexpr std::uint8_t kCargoFlags = kCargoGlow | kCargoInHand | kCargoWeaponHidden | kCargoHostPiece;

struct CargoPiece {
    std::uint32_t key = 0;
    std::uint32_t name = 0;
    std::uint8_t slot = 0;  // EDSBaggageSlotType
    std::uint8_t stack = 0;
    std::uint8_t level = 0;
    std::uint8_t flags = 0;  // kCargoFlags
    std::uint16_t case_q = 0;
    std::uint16_t contents_q = 0;
    std::uint16_t amount = 0;
    bool operator==(const CargoPiece&) const = default;
};

struct Cargo {
    std::uint32_t seq = 0;
    std::vector<CargoPiece> pieces;
    bool SameAs(const Cargo& o) const { return pieces == o.pieces; }
};

// The encoded size for `count` pieces (count is capped at kCargoMax).
std::size_t CargoSize(std::size_t count);
// Writes CargoSize(pieces) bytes; pieces beyond kCargoMax are left out.
std::vector<std::uint8_t> EncodeCargo(const Cargo& cargo);
// False for a malformed message: wrong type or size for its count, a count above kCargoMax, nonzero padding.
bool DecodeCargo(std::span<const std::uint8_t> in, Cargo* out);

}  // namespace ds2coop::net
