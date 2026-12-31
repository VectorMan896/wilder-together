#include "net/events.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

std::vector<std::uint8_t> EncodeEvents(std::span<const WorldEvent> events) {
    const std::size_t n = events.size() > kEventsMax ? kEventsMax : events.size();
    std::vector<std::uint8_t> out(4 + n * kEventSize);
    out[0] = kMsgEvents, out[2] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + 4 + k * kEventSize;
        const WorldEvent& v = events[k];
        std::memcpy(e, &v.id, 2);
        e[2] = static_cast<std::uint8_t>(v.kind), e[3] = v.flag;
        std::memcpy(e + 4, v.guid.data(), 16);
        std::memcpy(e + 20, v.pos, 24);
        std::memcpy(e + 44, v.rot, 36);
        if (v.kind == EventKind::vehicle) std::memcpy(e + 68, &v.vehicle, 8), std::memset(e + 76, 0, 4);
        std::memcpy(e + 80, v.state.data(), 24);
    }
    return out;
}

bool DecodeEvents(std::span<const std::uint8_t> in, std::vector<WorldEvent>* out) {
    if (in.size() < 4 || in[0] != kMsgEvents || in[1] || in[3]) return false;
    const std::size_t n = in[2];
    if (n == 0 || n > kEventsMax || in.size() != 4 + n * kEventSize) return false;
    std::vector<WorldEvent> v;
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + 4 + k * kEventSize;
        if (e[2] < 1 || (e[2] > 11 && e[2] != 13 && e[2] != 15)) return false;
        WorldEvent w;
        std::memcpy(&w.id, e, 2);
        w.kind = static_cast<EventKind>(e[2]), w.flag = e[3];
        std::memcpy(w.guid.data(), e + 4, 16);
        std::memcpy(w.pos, e + 20, 24);
        std::memcpy(w.rot, e + 44, 36);
        if (w.kind == EventKind::vehicle) {
            std::memcpy(&w.vehicle, e + 68, 8);
            const float* r = w.rot;
            w.rot[6] = r[1] * r[5] - r[2] * r[4], w.rot[7] = r[2] * r[3] - r[0] * r[5], w.rot[8] = r[0] * r[4] - r[1] * r[3];
        }
        std::memcpy(w.state.data(), e + 80, 24);
        for (int i = 0; i < 3; ++i)
            if (!std::isfinite(w.pos[i]) || std::fabs(w.pos[i]) > 1e7) return false;
        for (int i = 0; i < 9; ++i)
            if (!std::isfinite(w.rot[i])) return false;
        v.push_back(w);
    }
    *out = std::move(v);
    return true;
}

}  // namespace ds2coop::net
