#pragma once
// Repairs (docs/link-protocol.md type 15; issue #28): a player's repair spray mended cargo shown on another player's
// copy (cargo.cpp's display copies, which are records of the sprayer's world). The sprayer's game tells the cargo's
// owner, whose game raises the case of its own records to the same level. One message per repair, sent to every
// player (the host relays), handled only by the target:
//   [0] 15  [1] target player (0..3)  [2] count (1..kRepairMax)  [3] zero  [4..7] event u32 (the sender's counter,
//   random start), then count x 8 bytes: piece key u32 (the cargo message's key), case u16 (of 65535), zero u16
// Each repair is sent kRepairSends times, kRepairRepeatMs apart; the receiver handles each (sender, event) once.
// Applying it twice does nothing more (the case is only ever raised to the level given).
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgRepair = 15;
inline constexpr std::size_t kRepairHeader = 8, kRepairEntry = 8, kRepairMax = 16;
inline constexpr unsigned kRepairSends = 3;
inline constexpr std::uint64_t kRepairRepeatMs = 500;

struct RepairPiece {
    std::uint32_t key = 0;
    std::uint16_t case_q = 0;
};
struct Repair {
    std::uint8_t target = 0;
    std::uint32_t event = 0;
    std::vector<RepairPiece> pieces;  // 1..kRepairMax
    int from = -1;                    // not on the wire: the sprayer's player number, set by the receiver (session)
};

// Match the identity advertised in Cargo, including guest mirrors of host pieces.
constexpr std::uint32_t CarriedKey(std::uint64_t local, bool mirror, std::uint64_t host) {
    return static_cast<std::uint32_t>(mirror ? host : local);
}

// Reject ambiguous low words instead of repairing whichever record appears first.
inline std::size_t RepairTarget(std::span<const std::uint32_t> keys, std::uint32_t key) {
    auto found = keys.size();
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] != key) continue;
        if (found != keys.size()) return keys.size();
        found = i;
    }
    return found;
}

// Issue #76: true when a repair brings a case from below full to full (the owner is told once, as the game's own
// "Cargo container condition fully restored" line does). Within 0.1% counts as full (the case is a float).
inline bool RepairReachesFull(float was, float now, float max) {
    return max > 0.0f && was < max * 0.999f && now >= max * 0.999f;
}

// Keep the noise filter for intermediate levels, but never lose the final
// step or the owner's completion threshold to that filter.
inline bool ReportRepair(float sent, float now, float max) {
    return max > 0 && sent >= 0 && now > sent &&
           (now > sent + max * .01f || RepairReachesFull(sent, now, max) || (sent < max && now >= max));
}

std::vector<std::uint8_t> EncodeRepair(const Repair& r);
// False for a malformed one: wrong type or size, a target above 3, no piece or more than kRepairMax, nonzero padding.
bool DecodeRepair(std::span<const std::uint8_t> in, Repair* out);

}  // namespace ds2coop::net
