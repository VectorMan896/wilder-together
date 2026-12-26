#pragma once
// A table of every cargo piece the player picks up in this run, one row each, with everything known about it
// (docs/re/cargo-table.md): ds2coop-logs\ds2coop-cargo-<when the run started>.csv, next to the run's log. Reads only.
#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ds2coop::cargotable {

// What changed between two looks at what is carried.
struct Piece {
    std::uint64_t id = 0;
    std::uint32_t name = 0;
    float amount = 0;
    const char* record = nullptr;
};
enum class Event { carried, picked_up, more, gone };
struct Change {
    Event event;
    Piece piece;
    float before = 0;  // more: the amount it had
};
class Tracker {
public:
    // `settling`: just after a load. What is new then was carried already, and what is missing belongs to the game
    // that was loaded over. A piece counts as gone only after kGoneLooks looks without it: a move between slots is none.
    static constexpr int kGoneLooks = 4;
    std::vector<Change> Look(const std::vector<Piece>& now, bool settling) {
        std::vector<Change> out;
        for (Known& k : known_) ++k.missing;
        for (const Piece& p : now) {
            const auto k = std::find_if(known_.begin(), known_.end(),
                                        [&](const Known& o) { return o.piece.id == p.id && o.piece.name == p.name; });
            if (k == known_.end()) {
                known_.push_back({p, 0});
                out.push_back({settling ? Event::carried : Event::picked_up, p});
                continue;
            }
            // Materials and supplies picked up join a stack already carried: no new piece, only more in it.
            if (!settling && p.amount >= k->piece.amount + 0.5f) out.push_back({Event::more, p, k->piece.amount});
            *k = {p, 0};
        }
        std::erase_if(known_, [&](const Known& k) {
            if (k.missing == 0 || (!settling && k.missing < kGoneLooks)) return false;
            if (!settling) out.push_back({Event::gone, k.piece});
            return true;
        });
        return out;
    }

private:
    struct Known {
        Piece piece;
        int missing = 0;
    };
    std::vector<Known> known_;
};

// One cell: in quotes when it has the separator, a quote or a line break.
inline std::string Cell(std::string_view text, char separator) {
    if (text.find_first_of("\"\r\n") == text.npos && text.find(separator) == text.npos) return std::string(text);
    std::string s = "\"";
    for (char c : text) {
        if (c == '"') s += '"';
        s += c;
    }
    return s + '"';
}

// Game thread, every frame. `ready`: in the world, not loading.
void Tick(void* player, bool ready, std::uint64_t now_ms);

}  // namespace ds2coop::cargotable
