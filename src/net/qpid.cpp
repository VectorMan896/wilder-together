#include "net/qpid.hpp"

#include <cstring>

namespace ds2coop::net {

std::vector<std::vector<std::uint8_t>> EncodeQpid(std::span<const QpidArea> areas) {
    std::vector<std::vector<std::uint8_t>> out;
    const std::size_t total = areas.size() > 255 * kQpidPerMsg ? 255 * kQpidPerMsg : areas.size();
    const std::size_t pages = (total + kQpidPerMsg - 1) / kQpidPerMsg;
    for (std::size_t page = 0; page < pages; ++page) {
        const std::size_t first = page * kQpidPerMsg;
        const std::size_t n = total - first < kQpidPerMsg ? total - first : kQpidPerMsg;
        std::vector<std::uint8_t> m(kQpidHeader + n * kQpidEntry);
        m[0] = kMsgQpid;
        m[1] = static_cast<std::uint8_t>(page);
        m[2] = static_cast<std::uint8_t>(pages);
        m[3] = static_cast<std::uint8_t>(n);
        for (std::size_t k = 0; k < n; ++k) {
            std::uint8_t* e = m.data() + kQpidHeader + k * kQpidEntry;
            std::memcpy(e, &areas[first + k].id, 4);
            e[4] = areas[first + k].state;
            e[5] = areas[first + k].bandwidth;
        }
        out.push_back(std::move(m));
    }
    return out;
}

bool DecodeQpid(std::span<const std::uint8_t> in, std::vector<QpidArea>* out) {
    if (in.size() < kQpidHeader || in[0] != kMsgQpid) return false;
    const std::size_t page = in[1], pages = in[2], n = in[3];
    if (pages == 0 || page >= pages || n == 0 || n > kQpidPerMsg || in.size() != kQpidHeader + n * kQpidEntry) return false;
    std::vector<QpidArea> v(n);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kQpidHeader + k * kQpidEntry;
        if (e[4] > kQpidMaxState || e[5] > kQpidMaxBandwidth) return false;
        std::memcpy(&v[k].id, e, 4);
        v[k].state = e[4];
        v[k].bandwidth = e[5];
    }
    *out = std::move(v);
    return true;
}

}  // namespace ds2coop::net
