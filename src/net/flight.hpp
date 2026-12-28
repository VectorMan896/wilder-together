#pragma once
// A piece of cargo on its way: thrown or dropped by the host, falling, rolling. Host -> guests only, not relayed, each kFlightSendMs while it moves.
// The host's floor list (net/floor.hpp) says which pieces there are; this only says where one of them is just now. Little endian:
//   [0] 44  [1] moments (1..kFlightMoments)  [2] 1: it lies still now, the last moment is its place  [3] zero  [4..11] the host's record id u64
//   then per moment, oldest first, 64 bytes: ms u32 (the host's clock)  position f64 x3  rotation f32 x9 (three rows)
// Each message repeats the last ones, so a lost one leaves no hole.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "net/path.hpp"

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgFlight = 44;
inline constexpr std::size_t kFlightHeader = 12, kFlightMoment = 64, kFlightMoments = 5, kFlightsMost = 8;
inline constexpr std::uint64_t kFlightSampleMs = 30, kFlightSendMs = 60;

struct Flight {
    std::uint64_t id = 0;
    bool ended = false;
    std::vector<PathPoint> way;
};

inline std::vector<std::uint8_t> EncodeFlight(const Flight& f) {
    const std::size_t n = std::min(f.way.size(), kFlightMoments);
    std::vector<std::uint8_t> m(kFlightHeader + n * kFlightMoment);
    m[0] = kMsgFlight, m[1] = static_cast<std::uint8_t>(n), m[2] = f.ended;
    std::memcpy(&m[4], &f.id, 8);
    for (std::size_t k = 0; k < n; ++k) {
        const PathPoint& p = f.way[f.way.size() - n + k];
        std::uint8_t* e = m.data() + kFlightHeader + k * kFlightMoment;
        const auto ms = static_cast<std::uint32_t>(p.ms);
        std::memcpy(e, &ms, 4), std::memcpy(e + 4, p.pos, 24), std::memcpy(e + 28, p.rot, 36);
    }
    return m;
}

inline bool DecodeFlight(std::span<const std::uint8_t> in, Flight* out) {
    if (in.size() < kFlightHeader || in[0] != kMsgFlight || !in[1] || in[1] > kFlightMoments || in[2] > 1 || in[3] ||
        in.size() != kFlightHeader + in[1] * kFlightMoment) return false;
    Flight f;
    f.ended = in[2] != 0;
    std::memcpy(&f.id, &in[4], 8);
    if (!f.id) return false;
    for (std::size_t k = 0; k < in[1]; ++k) {
        const std::uint8_t* e = in.data() + kFlightHeader + k * kFlightMoment;
        PathPoint p;
        std::uint32_t ms = 0;
        std::memcpy(&ms, e, 4), std::memcpy(p.pos, e + 4, 24), std::memcpy(p.rot, e + 28, 36);
        p.ms = ms;
        for (const double v : p.pos)
            if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
        for (const float v : p.rot)
            if (!std::isfinite(v) || std::fabs(v) > 1.01f) return false;
        f.way.push_back(p);
    }
    *out = std::move(f);
    return true;
}

// The host's side of one: when it lies still. At the top of a throw straight up it does for a moment too, so it takes a while.
class FlightRest {
public:
    static constexpr std::uint64_t kStillMs = 400, kLongestMs = 20000;
    bool Step(std::uint64_t now, const double* pos) {
        if (!began_) began_ = now;
        const double d = std::hypot(pos[0] - at_[0], pos[1] - at_[1], pos[2] - at_[2]);
        if (!since_ || d > 0.03) since_ = now, std::memcpy(at_, pos, sizeof(at_));
        return now - since_ >= kStillMs || now - began_ >= kLongestMs;
    }

private:
    std::uint64_t began_ = 0, since_ = 0;
    double at_[3] = {};
};

}  // namespace ds2coop::net
