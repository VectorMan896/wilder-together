#pragma once
// A story order's pieces that were picked up in the host's world (docs/link-protocol.md type 39, docs/re/posts-sync.md
// "IsAllBaggagesCarriedByPlayer"). Host -> guests only, not relayed, the whole list every kPicksEveryMs:
//   [0] 39  [1] count (0..kPicksMax)  then count x 9 bytes: u64 order link of the piece (its number in bits 52..60),
//   u8 1 when that was the last one the order asks for.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgPicks = 39;
inline constexpr std::size_t kPicksMax = 64, kPickEntry = 9;
inline constexpr std::uint64_t kPicksEveryMs = 1000;
inline constexpr std::uint64_t kOrderOfLink = 0xE00FFFFFFFFFFFFFull;  // without the piece's number

struct Pick {
    std::uint64_t link = 0;
    bool all = false;
    bool operator==(const Pick&) const = default;
};

inline std::vector<std::uint8_t> EncodePicks(std::span<const Pick> picks) {
    const std::size_t n = std::min(picks.size(), kPicksMax);
    std::vector<std::uint8_t> m(2 + n * kPickEntry);
    m[0] = kMsgPicks, m[1] = static_cast<std::uint8_t>(n);
    for (std::size_t i = 0; i < n; ++i) {
        std::memcpy(&m[2 + i * kPickEntry], &picks[i].link, 8);
        m[2 + i * kPickEntry + 8] = picks[i].all;
    }
    return m;
}

inline bool DecodePicks(std::span<const std::uint8_t> in, std::vector<Pick>* out) {
    if (in.size() < 2 || in[0] != kMsgPicks || in[1] > kPicksMax || in.size() != 2 + in[1] * kPickEntry) return false;
    std::vector<Pick> v(in[1]);
    for (std::size_t i = 0; i < v.size(); ++i) {
        std::memcpy(&v[i].link, &in[2 + i * kPickEntry], 8);
        if (!v[i].link || in[2 + i * kPickEntry + 8] > 1) return false;
        v[i].all = in[2 + i * kPickEntry + 8] != 0;
    }
    *out = std::move(v);
    return true;
}

// A guest's side: what the host's order pieces are, and which of them this game's order is still to be told about.
class PickBook {
public:
    void Set(std::vector<Pick> picks) {
        now_ = std::move(picks);
        std::erase_if(told_, [&](const auto& t) {  // the order ended or began anew
            return std::none_of(now_.begin(), now_.end(), [&](const Pick& p) { return p.link == t.first; });
        });
    }
    void Clear() { now_.clear(), told_.clear(); }
    bool Has(std::uint64_t link) const {
        return std::any_of(now_.begin(), now_.end(), [&](const Pick& p) { return p.link == link; });
    }
    bool All(std::uint64_t order) const {
        return std::any_of(now_.begin(), now_.end(), [&](const Pick& p) { return p.all && (p.link & kOrderOfLink) == order; });
    }
    int Count(std::uint64_t order) const {
        return static_cast<int>(std::count_if(now_.begin(), now_.end(), [&](const Pick& p) { return (p.link & kOrderOfLink) == order; }));
    }
    // The pieces to tell now, once each; and one of them again when the order became complete after they were told,
    // because the order asks "all of them?" only as it hears of a piece.
    template <class Running>
    std::vector<std::uint64_t> Due(Running&& running) {
        std::vector<std::uint64_t> due;
        for (const Pick& p : now_) {
            const std::uint64_t order = p.link & kOrderOfLink;
            const auto told = told_.find(p.link);
            if ((told != told_.end() && (told->second || !p.all)) || !running(order)) continue;
            const bool again = told != told_.end();
            told_[p.link] = p.all;
            if (again && std::any_of(due.begin(), due.end(), [&](std::uint64_t l) { return (l & kOrderOfLink) == order; })) continue;
            due.push_back(p.link);
        }
        return due;
    }

private:
    std::vector<Pick> now_;
    std::map<std::uint64_t, bool> told_;  // link -> told while the order was complete
};

}  // namespace ds2coop::net
