#include "net/shots.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {
namespace {

template <class T>
void Put(std::uint8_t* p, T v) {
    std::memcpy(p, &v, sizeof(v));
}
template <class T>
T Get(const std::uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof(v));
    return v;
}

}  // namespace

std::vector<std::uint8_t> EncodeShots(std::span<const Shot> shots) {
    const std::size_t n = shots.size() > kShotsMax ? kShotsMax : shots.size();
    std::vector<std::uint8_t> out(kShotsHeader + n * kShotSize);
    out[0] = kMsgShots;
    out[2] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) {
        const Shot& s = shots[k];
        std::uint8_t* e = out.data() + kShotsHeader + k * kShotSize;
        Put(e, s.id);
        std::memcpy(e + 4, s.head.data(), kShotHeadSize);
        std::memcpy(e + 4 + kShotHeadSize, s.body.data(), kShotBodySize);
    }
    return out;
}

bool DecodeShots(std::span<const std::uint8_t> in, std::vector<Shot>* out) {
    if (in.size() < kShotsHeader || in[0] != kMsgShots || in[1] || in[3]) return false;
    const std::size_t n = in[2];
    if (n == 0 || n > kShotsMax || in.size() != kShotsHeader + n * kShotSize) return false;
    std::vector<Shot> v;
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kShotsHeader + k * kShotSize;
        if (e[2] || e[3]) return false;
        Shot s;
        s.id = Get<std::uint16_t>(e);
        std::memcpy(s.head.data(), e + 4, kShotHeadSize);
        std::memcpy(s.body.data(), e + 4 + kShotHeadSize, kShotBodySize);
        for (int i = 0; i < 3; ++i) {
            const double p = s.Start(i);
            const float vel = s.Velocity(i);
            if (!std::isfinite(p) || std::fabs(p) > 1e7 || !std::isfinite(vel) || std::fabs(vel) > 1e5f) return false;
        }
        v.push_back(s);
    }
    *out = std::move(v);
    return true;
}

}  // namespace ds2coop::net
