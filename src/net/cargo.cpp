#include "net/cargo.hpp"

#include <algorithm>

namespace ds2coop::net {

namespace {

void Put16(std::uint8_t* p, std::uint16_t v) {
    p[0] = static_cast<std::uint8_t>(v), p[1] = static_cast<std::uint8_t>(v >> 8);
}
void Put32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint16_t Get16(const std::uint8_t* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }
std::uint32_t Get32(const std::uint8_t* p) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{p[i]} << (8 * i);
    return v;
}

}  // namespace

std::size_t CargoSize(std::size_t count) { return kCargoHeader + std::min(count, kCargoMax) * kCargoPiece; }

std::vector<std::uint8_t> EncodeCargo(const Cargo& cargo) {
    const std::size_t n = std::min(cargo.pieces.size(), kCargoMax);
    std::vector<std::uint8_t> out(CargoSize(n), 0);
    out[0] = kMsgCargo;
    Put32(&out[2], cargo.seq);
    out[6] = static_cast<std::uint8_t>(n);
    for (std::size_t i = 0; i < n; ++i) {
        const CargoPiece& c = cargo.pieces[i];
        std::uint8_t* p = &out[kCargoHeader + i * kCargoPiece];
        Put32(p, c.key);
        Put32(p + 4, c.name);
        p[8] = c.slot, p[9] = c.stack, p[10] = c.level, p[11] = c.flags & kCargoFlags;
        Put16(p + 12, c.case_q);
        Put16(p + 14, c.contents_q);
        Put16(p + 16, c.amount);
    }
    return out;
}

bool DecodeCargo(std::span<const std::uint8_t> in, Cargo* out) {
    if (in.size() < kCargoHeader || in[0] != kMsgCargo || in[1] || in[7]) return false;
    const std::size_t n = in[6];
    if (n > kCargoMax || in.size() != CargoSize(n)) return false;
    Cargo c;
    c.seq = Get32(&in[2]);
    c.pieces.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::uint8_t* p = &in[kCargoHeader + i * kCargoPiece];
        if (p[11] & ~kCargoFlags) return false;
        CargoPiece& x = c.pieces[i];
        x.key = Get32(p);
        x.name = Get32(p + 4);
        x.slot = p[8], x.stack = p[9], x.level = p[10], x.flags = p[11];
        x.case_q = Get16(p + 12);
        x.contents_q = Get16(p + 14);
        x.amount = Get16(p + 16);
    }
    *out = std::move(c);
    return true;
}

}  // namespace ds2coop::net
