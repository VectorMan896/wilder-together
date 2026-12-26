#include "net/pickups.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ds2coop::net {

namespace {
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint32_t Get32(std::span<const std::uint8_t> in, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{in[at + i]} << (8 * i);
    return v;
}
}  // namespace

std::vector<std::uint8_t> EncodePickups(const Pickups& p) {
    const std::size_t n = std::min(p.items.size(), kPickupsMax);
    std::vector<std::uint8_t> o = {kMsgPickups, 0};
    Put32(o, p.seq);
    o.push_back(static_cast<std::uint8_t>(n)), o.push_back(0);
    for (std::size_t i = 0; i < n; ++i) {
        const Pickup& x = p.items[i];
        Put32(o, x.event), Put32(o, x.id);
        o.push_back(x.type), o.push_back(x.kind), o.push_back(0), o.push_back(0);
        for (float f : x.pos) {
            std::uint32_t v;
            std::memcpy(&v, &f, 4);
            Put32(o, v);
        }
    }
    return o;
}

bool DecodePickups(std::span<const std::uint8_t> in, Pickups* out) {
    if (in.size() < kPickupsHeader || in[0] != kMsgPickups || in[1] || in[7]) return false;
    const std::size_t n = in[6];
    if (n > kPickupsMax || in.size() != kPickupsHeader + n * kPickupSize) return false;
    Pickups p;
    p.seq = Get32(in, 2);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t at = kPickupsHeader + i * kPickupSize;
        Pickup x;
        x.event = Get32(in, at), x.id = Get32(in, at + 4), x.type = in[at + 8], x.kind = in[at + 9];
        if (!x.id || x.type >= kPickupTypes || x.kind > 5 || in[at + 10] || in[at + 11]) return false;
        for (int k = 0; k < 3; ++k) {
            const std::uint32_t v = Get32(in, at + 12 + 4 * k);
            std::memcpy(&x.pos[k], &v, 4);
            if (!std::isfinite(x.pos[k]) || std::fabs(x.pos[k]) > 1e7f) return false;
        }
        p.items.push_back(x);
    }
    *out = std::move(p);
    return true;
}

bool PickupOutbox::Due(std::uint64_t now, Pickups* out) {
    pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                  [&](const P& p) { return now - p.added >= kPickupResendMs; }),
                   pending_.end());
    if (pending_.empty()) return fresh_ = false;
    if (!fresh_ && now - last_ms_ < kPickupRepeatMs) return false;
    fresh_ = false, last_ms_ = now;
    out->items.clear();
    std::vector<std::size_t> order(pending_.size());
    for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](std::size_t a, std::size_t b) { return pending_[a].sends < pending_[b].sends; });
    for (std::size_t k = 0; k < order.size() && k < kPickupsMax; ++k) {
        P& p = pending_[order[k]];
        ++p.sends;
        out->items.push_back(p.p);
    }
    return true;
}

bool PickupDedup::First(std::uint32_t event) {
    if (std::find(seen_.begin(), seen_.end(), event) != seen_.end()) return false;
    if (seen_.size() >= 512) seen_.erase(seen_.begin());
    seen_.push_back(event);
    return true;
}

}  // namespace ds2coop::net
