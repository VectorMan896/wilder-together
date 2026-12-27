#include "net/orders.hpp"

#include <cstring>

namespace ds2coop::net {

std::vector<std::uint8_t> EncodeOrder(const OrderNotice& n) {
    std::vector<std::uint8_t> out(kOrderSize, 0);
    out[0] = kMsgOrders;
    out[1] = n.what;
    std::memcpy(&out[2], &n.state, 2);
    std::memcpy(&out[4], &n.event, 4);
    std::memcpy(&out[8], &n.handle, 8);
    std::memcpy(&out[16], n.uuid, 16);
    std::memcpy(&out[32], &n.world, 4);
    return out;
}

bool DecodeOrder(std::span<const std::uint8_t> in, OrderNotice* out) {
    if (in.size() != kOrderSize || in[0] != kMsgOrders || in[1] < 1 || in[1] > kOrderScene) return false;
    out->what = in[1];
    std::memcpy(&out->state, &in[2], 2);
    std::memcpy(&out->event, &in[4], 4);
    std::memcpy(&out->handle, &in[8], 8);
    std::memcpy(out->uuid, &in[16], 16);
    std::memcpy(&out->world, &in[32], 4);
    return true;
}

}  // namespace ds2coop::net
