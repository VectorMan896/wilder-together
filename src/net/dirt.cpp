#include "net/dirt.hpp"

namespace ds2coop::net {

std::uint16_t Dirt::Mask() const {
    std::uint16_t mask = 0;
    for (std::size_t t = 0; t < kDirtTypes; ++t)
        for (std::size_t s = 0; s < kDirtSpheres; ++s)
            if (level[t][s]) {
                mask |= static_cast<std::uint16_t>(1u << t);
                break;
            }
    return mask;
}

bool Dirt::SameAs(const Dirt& o) const {
    for (std::size_t t = 0; t < kDirtTypes; ++t)
        for (std::size_t s = 0; s < kDirtSpheres; ++s) {
            const int d = int{level[t][s]} - int{o.level[t][s]};
            if (d > kDirtTolerance || d < -kDirtTolerance) return false;
        }
    return true;
}

std::vector<std::uint8_t> EncodeDirt(const Dirt& d) {
    const std::uint16_t mask = d.Mask();
    std::vector<std::uint8_t> out(kDirtHeader, 0);
    out[0] = kMsgDirt;
    for (int i = 0; i < 4; ++i) out[2 + i] = static_cast<std::uint8_t>(d.seq >> (8 * i));
    out[6] = static_cast<std::uint8_t>(mask), out[7] = static_cast<std::uint8_t>(mask >> 8);
    for (std::size_t t = 0; t < kDirtTypes; ++t)
        if (mask & (1u << t)) out.insert(out.end(), d.level[t], d.level[t] + kDirtSpheres);
    return out;
}

bool DecodeDirt(std::span<const std::uint8_t> in, Dirt* out) {
    if (in.size() < kDirtHeader || in[0] != kMsgDirt || in[1]) return false;
    const std::uint16_t mask = static_cast<std::uint16_t>(in[6] | (in[7] << 8));
    if (mask >> kDirtTypes) return false;
    std::size_t types = 0;
    for (std::size_t t = 0; t < kDirtTypes; ++t) types += (mask >> t) & 1;
    if (in.size() != kDirtHeader + types * kDirtSpheres) return false;
    Dirt d;
    for (int i = 0; i < 4; ++i) d.seq |= std::uint32_t{in[2 + i]} << (8 * i);
    std::size_t at = kDirtHeader;
    for (std::size_t t = 0; t < kDirtTypes; ++t)
        if (mask & (1u << t)) {
            for (std::size_t s = 0; s < kDirtSpheres; ++s) d.level[t][s] = in[at + s];
            at += kDirtSpheres;
        }
    *out = d;
    return true;
}

}  // namespace ds2coop::net
