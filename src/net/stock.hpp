#pragma once
// The materials kept in the game's stations (type 50, not relayed; docs/re/stations-sync.md): one stock, the host's. Little endian:
//   an order, guest -> host, repeated until answered: u8 50, u8 1, u16 0, u32 world, u32 serial, u32 station, u32 take[6], u32 give[6].
//     What the guest confirmed in the station's menu. All of it is done, or nothing.
//   its answer, host -> guest: u8 50, u8 2, u8 granted, u8 0, u32 world, u32 serial, u32 station, u32 before[6], u32 after[6]: the host's
//     stock around the order.
//   the stocks, host -> guest, all of them every second: u8 50, u8 3, u8 count, u8 0, u32 world, u32 seq, u32 answered (the last serial
//     of this guest the host answered: these amounts have it in), per station u32 id, u32 amount[6].
//   the same of the Post Boxes and safehouses players built: u8 50, u8 4, the rest as above, per box u32 the host's id, u32 kind, f32 place[3],
//     u32 amount[6]. A box built during a visit has another id in each game: the guest finds its own by kind and place, and orders with the host's id.
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ds2coop::net {
inline constexpr std::uint8_t kMsgStock = 50;
inline constexpr std::size_t kStockOrderSize = 64, kStockHeader = 16, kStockEntry = 28, kStocksMax = 32, kStockBoxEntry = 44, kStockBoxesMax = 24;
inline constexpr std::uint32_t kStockMost = 1000000;  // of one material: far above what a station holds
using StockAmounts = std::array<std::uint32_t, 6>;
struct StockOrder {
    std::uint32_t world = 0, serial = 0, station = 0;
    StockAmounts take{}, give{};
};
struct StockAnswer {
    bool granted = false;
    std::uint32_t world = 0, serial = 0, station = 0;
    StockAmounts before{}, after{};
};
struct Stock {
    std::uint32_t station = 0;
    StockAmounts amounts{};
};
struct Stocks {
    std::uint32_t world = 0, seq = 0, answered = 0;
    std::vector<Stock> list;
};
struct StockBox {
    std::uint32_t id = 0, kind = 0;
    std::array<float, 3> pos{};
    StockAmounts amounts{};
};
struct StockBoxes {
    std::uint32_t world = 0, seq = 0, answered = 0;
    std::vector<StockBox> list;
};
inline bool StockStationOk(std::uint32_t id) { return id && id != 0xFFFFFFFFu; }
inline bool StockAmountsOk(const StockAmounts& a) {
    for (std::uint32_t n : a)
        if (n > kStockMost) return false;
    return true;
}

inline std::vector<std::uint8_t> StockMessage(std::uint8_t what, bool granted, std::uint32_t world, std::uint32_t serial, std::uint32_t station,
                                              const StockAmounts& a, const StockAmounts& b) {
    std::vector<std::uint8_t> m(kStockOrderSize);
    m[0] = kMsgStock, m[1] = what, m[2] = granted;
    std::memcpy(&m[4], &world, 4), std::memcpy(&m[8], &serial, 4), std::memcpy(&m[12], &station, 4);
    std::memcpy(&m[16], a.data(), 24), std::memcpy(&m[40], b.data(), 24);
    return m;
}
inline std::vector<std::uint8_t> EncodeStockOrder(const StockOrder& o) { return StockMessage(1, false, o.world, o.serial, o.station, o.take, o.give); }
inline std::vector<std::uint8_t> EncodeStockAnswer(const StockAnswer& a) {
    return StockMessage(2, a.granted, a.world, a.serial, a.station, a.before, a.after);
}
inline bool DecodeStockOrder(std::span<const std::uint8_t> m, StockOrder* out) {
    if (m.size() != kStockOrderSize || m[0] != kMsgStock || m[1] != 1 || m[2] || m[3]) return false;
    StockOrder o;
    std::memcpy(&o.world, &m[4], 4), std::memcpy(&o.serial, &m[8], 4), std::memcpy(&o.station, &m[12], 4);
    std::memcpy(o.take.data(), &m[16], 24), std::memcpy(o.give.data(), &m[40], 24);
    if (!o.world || !o.serial || !StockStationOk(o.station) || !StockAmountsOk(o.take) || !StockAmountsOk(o.give)) return false;
    if (o.take == StockAmounts{} && o.give == StockAmounts{}) return false;
    *out = o;
    return true;
}
inline bool DecodeStockAnswer(std::span<const std::uint8_t> m, StockAnswer* out) {
    if (m.size() != kStockOrderSize || m[0] != kMsgStock || m[1] != 2 || m[2] > 1 || m[3]) return false;
    StockAnswer a;
    a.granted = m[2];
    std::memcpy(&a.world, &m[4], 4), std::memcpy(&a.serial, &m[8], 4), std::memcpy(&a.station, &m[12], 4);
    std::memcpy(a.before.data(), &m[16], 24), std::memcpy(a.after.data(), &m[40], 24);
    if (!a.world || !a.serial || !StockStationOk(a.station) || !StockAmountsOk(a.before) || !StockAmountsOk(a.after)) return false;
    *out = a;
    return true;
}
inline std::vector<std::uint8_t> EncodeStocks(const Stocks& s) {
    const std::size_t n = s.list.size() < kStocksMax ? s.list.size() : kStocksMax;
    std::vector<std::uint8_t> m(kStockHeader + n * kStockEntry);
    m[0] = kMsgStock, m[1] = 3, m[2] = static_cast<std::uint8_t>(n);
    std::memcpy(&m[4], &s.world, 4), std::memcpy(&m[8], &s.seq, 4), std::memcpy(&m[12], &s.answered, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = m.data() + kStockHeader + i * kStockEntry;
        std::memcpy(e, &s.list[i].station, 4), std::memcpy(e + 4, s.list[i].amounts.data(), 24);
    }
    return m;
}
inline bool DecodeStocks(std::span<const std::uint8_t> m, Stocks* out) {
    if (m.size() < kStockHeader || m[0] != kMsgStock || m[1] != 3 || !m[2] || m[2] > kStocksMax || m[3] ||
        m.size() != kStockHeader + m[2] * kStockEntry)
        return false;
    Stocks s;
    std::memcpy(&s.world, &m[4], 4), std::memcpy(&s.seq, &m[8], 4), std::memcpy(&s.answered, &m[12], 4);
    if (!s.world || !s.seq) return false;
    for (std::size_t i = 0; i < m[2]; ++i) {
        const std::uint8_t* e = m.data() + kStockHeader + i * kStockEntry;
        Stock x;
        std::memcpy(&x.station, e, 4), std::memcpy(x.amounts.data(), e + 4, 24);
        if (!StockStationOk(x.station) || !StockAmountsOk(x.amounts)) return false;
        s.list.push_back(x);
    }
    *out = std::move(s);
    return true;
}
inline std::vector<std::uint8_t> EncodeStockBoxes(const StockBoxes& s) {
    const std::size_t n = s.list.size() < kStockBoxesMax ? s.list.size() : kStockBoxesMax;
    std::vector<std::uint8_t> m(kStockHeader + n * kStockBoxEntry);
    m[0] = kMsgStock, m[1] = 4, m[2] = static_cast<std::uint8_t>(n);
    std::memcpy(&m[4], &s.world, 4), std::memcpy(&m[8], &s.seq, 4), std::memcpy(&m[12], &s.answered, 4);
    for (std::size_t i = 0; i < n; ++i) {
        std::uint8_t* e = m.data() + kStockHeader + i * kStockBoxEntry;
        const StockBox& x = s.list[i];
        std::memcpy(e, &x.id, 4), std::memcpy(e + 4, &x.kind, 4), std::memcpy(e + 8, x.pos.data(), 12), std::memcpy(e + 20, x.amounts.data(), 24);
    }
    return m;
}
inline bool DecodeStockBoxes(std::span<const std::uint8_t> m, StockBoxes* out) {
    if (m.size() < kStockHeader || m[0] != kMsgStock || m[1] != 4 || !m[2] || m[2] > kStockBoxesMax || m[3] ||
        m.size() != kStockHeader + m[2] * kStockBoxEntry)
        return false;
    StockBoxes s;
    std::memcpy(&s.world, &m[4], 4), std::memcpy(&s.seq, &m[8], 4), std::memcpy(&s.answered, &m[12], 4);
    if (!s.world || !s.seq) return false;
    for (std::size_t i = 0; i < m[2]; ++i) {
        const std::uint8_t* e = m.data() + kStockHeader + i * kStockBoxEntry;
        StockBox x;
        std::memcpy(&x.id, e, 4), std::memcpy(&x.kind, e + 4, 4), std::memcpy(x.pos.data(), e + 8, 12), std::memcpy(x.amounts.data(), e + 20, 24);
        if (!StockStationOk(x.id) || x.kind < 2 || x.kind > 3 || !StockAmountsOk(x.amounts)) return false;
        for (float f : x.pos)
            if (!(f > -1e7f && f < 1e7f)) return false;
        s.list.push_back(x);
    }
    *out = std::move(s);
    return true;
}
}  // namespace ds2coop::net
