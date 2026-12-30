#pragma once
// Hot springs (public #42, docs/re/hot-springs.md) and sandstorms (public #18): the rules, with no game code, so the tests can check them.
#include <array>
#include <cstdint>
#include <optional>
#include <set>

#include "net/events.hpp"

namespace ds2coop::places {

using Ms = unsigned long long;
using Key = std::array<std::uint8_t, 16>;

// World event kind 13, its flag. guid: the boring point for `dug`, else zero. pos: the point, or the sender. state byte 0 for `storm`: 1 in one.
enum class Step : std::uint8_t { dug = 0, bathes = 1, dressed = 2, storm = 3 };

inline net::WorldEvent ToEvent(Step step, const double (&pos)[3], const Key& point = {}, bool on = false) {
    net::WorldEvent e;
    e.kind = net::EventKind::place, e.flag = static_cast<std::uint8_t>(step), e.guid = point, e.state[0] = on;
    for (int i = 0; i < 3; ++i) e.pos[i] = pos[i];
    return e;
}
inline std::optional<Step> Read(const net::WorldEvent& e) {
    if (e.kind != net::EventKind::place || e.flag > 3 || e.state[0] > 1) return {};
    const Step step = static_cast<Step>(e.flag);
    if ((step == Step::dug) == (e.guid == Key{})) return {};
    return step;
}

// The springs dug in this world, looked at now and then: what is new in it since the last look at the same world is a player's digging.
// Another world (another save) starts anew.
class Dug {
public:
    std::set<Key> Look(std::uint32_t world, const std::set<Key>& now) {
        std::set<Key> fresh;
        if (have_ && world == world_)
            for (const Key& k : now)
                if (!known_.contains(k)) fresh.insert(k);
        have_ = true, world_ = world, known_ = now;
        return fresh;
    }
    void Know(const Key& k) { known_.insert(k); }  // done here for another player: not this player's digging
    void Forget() { have_ = false, known_.clear(); }

private:
    bool have_ = false;
    std::uint32_t world_ = 0;
    std::set<Key> known_;
};

// Whether a sandstorm is the same for two players. Judged only after they stood within kNear for kSteady with one of them in it all that
// time: at its edge, or a moment after it began, one can be in it before the other.
class StormCheck {
public:
    static constexpr double kNear = 60;
    static constexpr Ms kSteady = 30000;
    // `d`: metres between them, negative: not known. An answer once per storm met, again when it changes.
    std::optional<bool> Look(bool mine, bool theirs, double d, Ms now) {
        if (d < 0 || d > kNear || (!mine && !theirs)) return since_ = 0, said_.reset(), std::nullopt;
        const bool same = mine == theirs;
        if (!since_ || same != same_) since_ = now ? now : 1, same_ = same;
        if (now < since_ + kSteady || said_ == same) return {};
        said_ = same;
        return same;
    }

private:
    Ms since_ = 0;
    bool same_ = false;
    std::optional<bool> said_;
};

}  // namespace ds2coop::places
