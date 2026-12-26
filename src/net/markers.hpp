#pragma once
// Map markers (docs/link-protocol.md type 23; docs/re/map-markers.md): the player map markers a player placed with X
// (the game's DSUserMarker pool: 5 sets of 20 points), so the other players' games show them. Each player sends its
// own, whole list; the host relays. A list replaces the sender's previous one (an empty list: all cleared).
//   [0] 23  [1] zero  [2..5] seq u32  [6] count u8 (0..kMarkersMax)  [7] zero
//   per point, 16 bytes: set u8 (0..4), point u8 (0..19), kind u8 (the slot's +0x62: 1 where the player stood,
//   2 the marked spot), zero u8, position f32 x3
// Sent when it changes (at most kMarkersMinMs apart) and again every kMarkersRepeatMs.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgMarkers = 23;
inline constexpr std::size_t kMarkersHeader = 8, kMarkerSize = 16, kMarkersMax = 40;
inline constexpr std::uint8_t kMarkerSets = 5, kMarkerPoints = 20;
inline constexpr std::uint64_t kMarkersMinMs = 500, kMarkersRepeatMs = 5000;

struct MarkerPoint {
    std::uint8_t set = 0, point = 0, kind = 0;
    float pos[3] = {};
    bool operator==(const MarkerPoint& o) const;
};
struct Markers {
    std::uint32_t seq = 0;
    std::vector<MarkerPoint> points;  // at most kMarkersMax (more are not encoded)
    bool SameAs(const Markers& o) const { return points == o.points; }
};

std::vector<std::uint8_t> EncodeMarkers(const Markers& m);
// False for a malformed one: wrong type or size, a count over kMarkersMax, nonzero padding, a set or point out of
// range, a position not finite or beyond 1e6.
bool DecodeMarkers(std::span<const std::uint8_t> in, Markers* out);

}  // namespace ds2coop::net
