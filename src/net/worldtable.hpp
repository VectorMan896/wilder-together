#pragma once
// The host's orders and facilities as tables, for guests who visit its world (docs/re/join-leave.md): each game has the same
// world there, so a difference that stays is a fault, and the guest's game is corrected. Pure logic, no sockets.
// Message type 43, host -> guests only, not relayed, the whole table every kTableEveryMs. Little endian:
//   [0] 43  [1] kind (1 orders, 2 facilities, 3 corpus, 4 roads and monorails, 5 lost destinations)  [2] page  [3] pages (1..)  [4] rows (0..kTableRows)  [5] round u8  [6..9] world u32
//   then rows x 13 bytes: key u64, value i32, level u8
//   orders: key the handle, value kInProgress | kDone, level 0; one that is neither is left out
//   corpus: key number / 32 + 1, value 32 entries, a set bit is open, level 0
//   roads and monorails: key the section (mod/worldshare.cpp), value its condition 0..10000, level 0; only those worn since the copy
//   facilities: key the facility's number, value its points, level its stars (0..5)
// A round counts only when all its pages came: what the host does not list matters too. A lost page: the next round.
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgTable = 43;
inline constexpr std::size_t kTableHeader = 10, kTableRow = 13, kTableRows = 83;
inline constexpr std::uint64_t kTableEveryMs = 5000;
inline constexpr std::int32_t kInProgress = 1, kDone = 2;
enum class Table : std::uint8_t { orders = 1, facilities = 2, corpus = 3, tracks = 4, lost = 5 };

// Optional display metadata. Never resolve a host per-save handle in the guest's mission registry.
inline bool LostKey(std::uint64_t key) {
    return ((key >> 32) & 63) == 7 && (key & 0x10000000u) && !(key & (0x1ffull << 52));
}

struct TableRow {
    std::uint64_t key = 0;
    std::int32_t value = 0;
    std::uint8_t level = 0;
    bool operator==(const TableRow&) const = default;
};

// An empty table is one page without rows.
std::vector<std::vector<std::uint8_t>> EncodeTable(Table kind, std::uint32_t world, std::uint8_t round, std::span<const TableRow> rows);

struct WholeTable {
    Table kind = Table::orders;
    std::uint32_t world = 0;
    std::vector<TableRow> rows;
};
class TableInbox {
public:
    // False: malformed. *out is set once a round is whole.
    bool Add(std::span<const std::uint8_t> in, std::optional<WholeTable>* out);

private:
    struct Round {
        int round = -1;
        std::uint32_t world = 0;
        std::vector<std::optional<std::vector<TableRow>>> pages;
    };
    std::array<Round, 5> rounds_;
};

// The keys whose rows differ, or that only one side has (a missing row is value 0, level 0).
struct TableDiff {
    std::uint64_t key = 0;
    TableRow here, host;
};
std::vector<TableDiff> Compare(std::span<const TableRow> here, std::span<const TableRow> host);

// When to act on a difference: the usual messages get kDriftMs to settle it, then it is corrected, again each kDriftAgainMs,
// kDriftTries times at most.
inline constexpr std::uint64_t kDriftMs = 20000, kDriftAgainMs = 30000;
inline constexpr int kDriftTries = 3;
class Drift {
public:
    struct Due {
        TableDiff diff;
        int tries = 0;     // 1..kDriftTries: correct it now; kDriftTries + 1, once: it could not be corrected
    };
    // `now_differ`: all that differ in this round. One that is gone is forgotten.
    std::vector<Due> Step(std::span<const TableDiff> now_differ, std::uint64_t now);
    std::size_t Known() const { return seen_.size(); }
    void Clear() { seen_.clear(); }

private:
    struct Seen {
        TableDiff diff;
        std::uint64_t next = 0;
        int tries = 0;
    };
    std::map<std::uint64_t, Seen> seen_;
};

}  // namespace ds2coop::net
