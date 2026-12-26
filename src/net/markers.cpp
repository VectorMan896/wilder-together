#include "net/markers.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

bool MarkerPoint::operator==(const MarkerPoint& o) const {
    return set == o.set && point == o.point && kind == o.kind && std::memcmp(pos, o.pos, sizeof(pos)) == 0;
}

std::vector<std::uint8_t> EncodeMarkers(const Markers& m) {
    const std::size_t n = m.points.size() > kMarkersMax ? kMarkersMax : m.points.size();
    std::vector<std::uint8_t> out(kMarkersHeader + n * kMarkerSize);
    out[0] = kMsgMarkers;
    std::memcpy(out.data() + 2, &m.seq, 4);
    out[6] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + kMarkersHeader + k * kMarkerSize;
        const MarkerPoint& p = m.points[k];
        e[0] = p.set, e[1] = p.point, e[2] = p.kind;
        std::memcpy(e + 4, p.pos, 12);
    }
    return out;
}

bool DecodeMarkers(std::span<const std::uint8_t> in, Markers* out) {
    if (in.size() < kMarkersHeader || in[0] != kMsgMarkers || in[1] || in[7]) return false;
    const std::size_t n = in[6];
    if (n > kMarkersMax || in.size() != kMarkersHeader + n * kMarkerSize) return false;
    Markers m;
    std::memcpy(&m.seq, in.data() + 2, 4);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kMarkersHeader + k * kMarkerSize;
        if (e[0] >= kMarkerSets || e[1] >= kMarkerPoints || e[3]) return false;
        MarkerPoint p;
        p.set = e[0], p.point = e[1], p.kind = e[2];
        std::memcpy(p.pos, e + 4, 12);
        for (float f : p.pos)
            if (!std::isfinite(f) || std::fabs(f) > 1e6f) return false;
        m.points.push_back(p);
    }
    *out = std::move(m);
    return true;
}

}  // namespace ds2coop::net
