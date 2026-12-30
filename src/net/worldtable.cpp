#include "net/worldtable.hpp"

#include <algorithm>
#include <cstring>

namespace ds2coop::net {

std::vector<std::vector<std::uint8_t>> EncodeTable(Table kind, std::uint32_t world, std::uint8_t round, std::span<const TableRow> rows) {
    std::vector<std::vector<std::uint8_t>> out;
    const std::size_t total = std::min(rows.size(), 255 * kTableRows);
    const std::size_t pages = std::max<std::size_t>(1, (total + kTableRows - 1) / kTableRows);
    for (std::size_t page = 0; page < pages; ++page) {
        const std::size_t first = page * kTableRows, n = std::min(kTableRows, total - first);
        std::vector<std::uint8_t> m(kTableHeader + n * kTableRow);
        m[0] = kMsgTable, m[1] = static_cast<std::uint8_t>(kind);
        m[2] = static_cast<std::uint8_t>(page), m[3] = static_cast<std::uint8_t>(pages), m[4] = static_cast<std::uint8_t>(n), m[5] = round;
        std::memcpy(&m[6], &world, 4);
        for (std::size_t k = 0; k < n; ++k) {
            std::uint8_t* e = m.data() + kTableHeader + k * kTableRow;
            const TableRow& r = rows[first + k];
            std::memcpy(e, &r.key, 8), std::memcpy(e + 8, &r.value, 4), e[12] = r.level;
        }
        out.push_back(std::move(m));
    }
    return out;
}

bool TableInbox::Add(std::span<const std::uint8_t> in, std::optional<WholeTable>* out) {
    out->reset();
    if (in.size() < kTableHeader || in[0] != kMsgTable || in[1] < 1 || in[1] > 5) return false;
    const std::size_t page = in[2], pages = in[3], n = in[4];
    if (!pages || page >= pages || n > kTableRows || (!n && pages > 1) || in.size() != kTableHeader + n * kTableRow) return false;
    std::uint32_t world = 0;
    std::memcpy(&world, &in[6], 4);
    std::vector<TableRow> rows(n);
    for (std::size_t k = 0; k < n; ++k) {
        const std::uint8_t* e = in.data() + kTableHeader + k * kTableRow;
        TableRow& r = rows[k];
        std::memcpy(&r.key, e, 8), std::memcpy(&r.value, e + 8, 4), r.level = e[12];
        const Table kind = static_cast<Table>(in[1]);
        const bool ok = kind == Table::orders   ? r.value > 0 && r.value <= (kInProgress | kDone) && !r.level
                        : kind == Table::corpus ? !r.level && r.key <= 1u << 27
                        : kind == Table::lost ? LostKey(r.key) && r.value != 0 && r.value != -1 && !r.level
                        : kind == Table::tracks ? r.value >= 0 && r.value <= 10000 && !r.level
                                                : r.value >= 0 && r.level <= 5;
        if (!r.key || !ok) return false;
    }
    Round& r = rounds_[in[1] - 1];
    if (r.round != in[5] || r.world != world || r.pages.size() != pages) r = {in[5], world, {}}, r.pages.resize(pages);
    r.pages[page] = std::move(rows);
    if (!std::all_of(r.pages.begin(), r.pages.end(), [](const auto& p) { return p.has_value(); })) return true;
    WholeTable t{static_cast<Table>(in[1]), world, {}};
    for (const auto& p : r.pages) t.rows.insert(t.rows.end(), p->begin(), p->end());
    r = {};
    if (t.kind == Table::lost) {
        std::sort(t.rows.begin(), t.rows.end(), [](auto a, auto b) { return a.key < b.key; });
        for (std::size_t i = 1; i < t.rows.size(); ++i)
            if (t.rows[i - 1].key == t.rows[i].key) return false;
    }
    *out = std::move(t);
    return true;
}

std::vector<TableDiff> Compare(std::span<const TableRow> here, std::span<const TableRow> host) {
    std::map<std::uint64_t, TableDiff> all;
    for (const TableRow& r : here) all[r.key].here = r;
    for (const TableRow& r : host) all[r.key].host = r;
    std::vector<TableDiff> out;
    for (auto& [key, d] : all) {
        d.key = d.here.key = d.host.key = key;
        if (d.here != d.host) out.push_back(d);
    }
    return out;
}

std::vector<Drift::Due> Drift::Step(std::span<const TableDiff> now_differ, std::uint64_t now) {
    std::map<std::uint64_t, Seen> next;
    std::vector<Due> due;
    for (const TableDiff& d : now_differ) {
        const auto it = seen_.find(d.key);
        // The host's side changed: something is going on there, so it gets its time again.
        Seen s = it != seen_.end() && it->second.diff.host == d.host ? it->second : Seen{d, now + kDriftMs, 0};
        s.diff = d;
        if (now >= s.next && s.tries <= kDriftTries) due.push_back({d, ++s.tries}), s.next = now + kDriftAgainMs;
        next[d.key] = s;
    }
    seen_ = std::move(next);
    return due;
}

}  // namespace ds2coop::net
