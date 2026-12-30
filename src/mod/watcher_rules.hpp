#pragma once
// Whether two worlds have the same Watchers, and what becomes of one that died in another (watchers.cpp, docs/re/watchers.md).
// Without the game, for the tests.
#include <algorithm>
#include <cmath>
#include <map>
#include <vector>

#include "net/watchers.hpp"

namespace ds2coop::watchers {

using Id = net::WatcherId;
struct Here {  // one alive in this world
    Id id{};
    net::WatcherKind kind = net::WatcherKind::floating;
    double pos[3] = {};
};

inline double Apart(const double* a, const float* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

// One other player's Watchers against yours. A Watcher counts only near you, once it has been there for a while in their world, and as
// missing only after it has been missing for a while in yours: worlds load at different times.
class Compare {
public:
    static constexpr double kNear = 100;                 // m from you
    static constexpr int kSeenS = 10;                    // in their world
    static constexpr unsigned long long kMissingMs = 10000;
    struct Result {
        int same = 0, missing = 0, dead = 0;  // dead: known here by its id, but dead
        double worst = 0;                     // of the same ones, how far apart the two stand
        double nearest = -1;                  // to a missing one's place, the nearest of its kind here; -1 none
        bool Decided() const { return same || missing; }
        bool Ok() const { return same && !missing; }
    };
    template <class IsDead>
    Result Look(const std::vector<net::Watcher>& theirs, const std::vector<Here>& mine, const double* me, unsigned long long now, IsDead dead) {
        Result r;
        std::map<Id, unsigned long long> still;
        for (const net::Watcher& w : theirs) {
            if (w.seen_s < kSeenS || Apart(me, w.pos) > kNear) continue;
            const auto it = std::find_if(mine.begin(), mine.end(), [&](const Here& h) { return h.id == w.id && h.kind == w.kind; });
            if (it != mine.end()) {
                ++r.same, r.worst = std::max(r.worst, Apart(it->pos, w.pos));
                continue;
            }
            if (dead(w.id)) {
                ++r.dead;
                continue;
            }
            const auto was = missing_.find(w.id);
            const unsigned long long since = was == missing_.end() ? now : was->second;
            still[w.id] = since;
            if (now - since < kMissingMs) continue;
            ++r.missing;
            for (const Here& h : mine)
                if (const double d = Apart(h.pos, w.pos); h.kind == w.kind && (r.nearest < 0 || d < r.nearest)) r.nearest = d;
        }
        missing_ = std::move(still);
        return r;
    }

private:
    std::map<Id, unsigned long long> missing_;
};

// One that died in another player's world, until it is gone here too.
struct Kill {
    Id id{};
    net::WatcherKind kind = net::WatcherKind::floating;
    int player = -1;
    unsigned long long since = 0, given = 0;  // told; the hit given here
    bool stood = false;                       // alive here at some time since it was told
};
enum class Next { wait, hit, gone, stays, forget };
// alive, dead: here, now. A floating one also dies by the BT kills of enemies.cpp: they go first.
inline Next WhatNext(const Kill& k, bool alive, bool dead, bool may, unsigned long long now) {
    constexpr unsigned long long kKeepMs = 10 * 60 * 1000, kOthersFirstMs = 3000, kFallMs = 5000;
    if (!alive && (dead || k.given)) return k.stood ? Next::gone : Next::forget;
    if (k.given) return now - k.given >= kFallMs ? Next::stays : Next::wait;
    if (now - k.since >= kKeepMs) return Next::forget;  // by then it may have come back by itself
    if (!alive || !may) return Next::wait;
    return k.kind == net::WatcherKind::floating && now - k.since < kOthersFirstMs ? Next::wait : Next::hit;
}

}  // namespace ds2coop::watchers
