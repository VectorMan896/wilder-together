#pragma once
// Network areas (docs/link-protocol.md type 32, docs/re/progress-sync-spec.md part c): the host's connected areas go
// to its guests, whose games connect the same areas (upgrade only: never disconnected, never lowered, never an area
// the guest has not discovered). Host -> guests only, not relayed:
//   [0] 32  [1] page (0..pages-1)  [2] pages (1..)  [3] count (1..kQpidPerMsg)
//   then count x 6 bytes: u32 area id, u8 EDSQpidUnitState (0 undiscovered, 1 unconnected, 2 connected),
//   u8 EDSQpidBandwidthLevel (0..5).
// The whole list goes every kQpidEveryMs; a lost page is replaced by the next round.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgQpid = 32;
inline constexpr std::size_t kQpidHeader = 4, kQpidEntry = 6, kQpidPerMsg = 180;
inline constexpr std::uint64_t kQpidEveryMs = 5000;
inline constexpr std::uint8_t kQpidMaxState = 2, kQpidMaxBandwidth = 5;

struct QpidArea {
    std::uint32_t id = 0;
    std::uint8_t state = 0, bandwidth = 0;
};

// The list as pages of kQpidPerMsg (at most 255 pages); none for an empty list.
std::vector<std::vector<std::uint8_t>> EncodeQpid(std::span<const QpidArea> areas);
// False for a malformed page: wrong type or size, a page past the count, no entry or too many, a state above
// kQpidMaxState or a level above kQpidMaxBandwidth.
bool DecodeQpid(std::span<const std::uint8_t> in, std::vector<QpidArea>* out);

}  // namespace ds2coop::net
