#include "net/ordercargo.hpp"

#include <cmath>
#include <cstring>

namespace ds2coop::net {

bool OrderPiece::operator==(const OrderPiece& o) const {
    return handle == o.handle && index == o.index && place == o.place && slot == o.slot && terminal == o.terminal &&
           std::memcmp(pos, o.pos, sizeof(pos)) == 0;
}

std::vector<std::uint8_t> EncodeOrderCargo(const OrderCargo& c) {
    const std::size_t n = c.pieces.size() > kOrderCargoMax ? kOrderCargoMax : c.pieces.size();
    std::vector<std::uint8_t> out(kOrderCargoHeader + n * kOrderCargoEntry);
    out[0] = kMsgOrderCargo;
    std::memcpy(out.data() + 2, &c.seq, 4);
    std::memcpy(out.data()+8,&c.world,4);
    out[6] = static_cast<std::uint8_t>(n);
    for (std::size_t k = 0; k < n; ++k) {
        std::uint8_t* e = out.data() + kOrderCargoHeader + k * kOrderCargoEntry;
        const OrderPiece& p = c.pieces[k];
        std::memcpy(e, &p.handle, 8);
        std::memcpy(e + 8, &p.index, 2);
        e[10] = static_cast<std::uint8_t>(p.place);
        e[11] = p.place == CargoPlace::carried ? p.slot : 0;
        if (p.place == CargoPlace::dropped) std::memcpy(e + 12, p.pos, 12);
        if (p.place == CargoPlace::handed_in) std::memcpy(e + 12, &p.terminal, 4);
    }
    return out;
}

bool DecodeOrderCargo(std::span<const std::uint8_t> in, OrderCargo* out) {
    if (in.size() < kOrderCargoHeader || in[0] != kMsgOrderCargo || in[1] || in[7]) return false;
    const std::size_t n = in[6];
    if (n > kOrderCargoMax || in.size() != kOrderCargoHeader + n * kOrderCargoEntry) return false;
    OrderCargo c;
    std::memcpy(&c.seq, in.data() + 2, 4);
    std::memcpy(&c.world,in.data()+8,4);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kOrderCargoHeader + k * kOrderCargoEntry;
        OrderPiece p;
        std::memcpy(&p.handle, e, 8);
        std::memcpy(&p.index, e + 8, 2);
        if (p.index > 511 || e[10] < 1 || e[10] > 3) return false;
        p.place = static_cast<CargoPlace>(e[10]);
        p.slot = e[11];
        if (p.place != CargoPlace::carried && p.slot) return false;
        if (p.place == CargoPlace::dropped) {
            std::memcpy(p.pos, e + 12, 12);
            for (float f : p.pos)
                if (!std::isfinite(f) || std::fabs(f) > 1e6f) return false;
        } else {
            const std::size_t from = p.place == CargoPlace::handed_in ? 16 : 12;
            if (p.place == CargoPlace::handed_in) std::memcpy(&p.terminal, e + 12, 4);
            for (std::size_t i = from; i < kOrderCargoEntry; ++i)
                if (e[i]) return false;
        }
        c.pieces.push_back(p);
    }
    *out = std::move(c);
    return true;
}

}  // namespace ds2coop::net
