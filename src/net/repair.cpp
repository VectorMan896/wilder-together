#include "net/repair.hpp"

namespace ds2coop::net {

std::vector<std::uint8_t> EncodeRepair(const Repair& r) {
    const std::size_t n = r.pieces.size() > kRepairMax ? kRepairMax : r.pieces.size();
    std::vector<std::uint8_t> out(kRepairHeader + n * kRepairEntry);
    out[0] = kMsgRepair;
    out[1] = r.target;
    out[2] = static_cast<std::uint8_t>(n);
    for (int i = 0; i < 4; ++i) out[4 + i] = static_cast<std::uint8_t>(r.event >> (8 * i));
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + kRepairHeader + k * kRepairEntry;
        for (int i = 0; i < 4; ++i) e[i] = static_cast<std::uint8_t>(r.pieces[k].key >> (8 * i));
        e[4] = static_cast<std::uint8_t>(r.pieces[k].case_q), e[5] = static_cast<std::uint8_t>(r.pieces[k].case_q >> 8);
    }
    return out;
}

bool DecodeRepair(std::span<const std::uint8_t> in, Repair* out) {
    if (in.size() < kRepairHeader || in[0] != kMsgRepair || in[1] > 3 || in[3] != 0) return false;
    const std::size_t n = in[2];
    if (n == 0 || n > kRepairMax || in.size() != kRepairHeader + n * kRepairEntry) return false;
    Repair r;
    r.target = in[1];
    for (int i = 0; i < 4; ++i) r.event |= static_cast<std::uint32_t>(in[4 + i]) << (8 * i);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kRepairHeader + k * kRepairEntry;
        if (e[6] || e[7]) return false;
        RepairPiece p;
        for (int i = 0; i < 4; ++i) p.key |= static_cast<std::uint32_t>(e[i]) << (8 * i);
        p.case_q = static_cast<std::uint16_t>(e[4] | e[5] << 8);
        r.pieces.push_back(p);
    }
    *out = std::move(r);
    return true;
}

}  // namespace ds2coop::net
