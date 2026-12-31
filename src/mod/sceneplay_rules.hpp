#pragma once
// The debug "play scene" button's decisions (sceneplay.cpp), without the game: when it may start one, and what to log
// about the scene it started.

#include <cstdint>
#include <initializer_list>
#include <map>

namespace ds2coop::sceneplay {

struct Situation {
    bool known = false;      // the game state was read and you have a body
    bool session = false;    // co-op is on
    bool loading = false;
    bool cutscene = false;
    std::uint64_t lo = 0;    // DSGameState's low word (docs/re/room-scenes.md)
};

// Why a scene must not be started now, or null when it may.
inline const char* Refusal(const Situation& s) {
    const auto any = [&](std::initializer_list<int> bits) {
        for (int b : bits)
            if (s.lo >> b & 1) return true;
        return false;
    };
    if (!s.known) return "you are not in the game world";
    if (s.session) return "co-op is on: disconnect first";
    if (s.loading) return "the game is loading";
    if (s.cutscene || any({22})) return "a scene is playing";
    if (any({0, 1, 2, 30})) return "a game menu is open";
    if (any({3, 32, 38})) return "you are in a private room";
    if (any({14, 15, 41, 42})) return "you are down";
    return nullptr;
}

enum class Event { none, started, not_started, movie_on, movie_off, ended };

// Follows the one scene the button asked for. The game starts it from its own queue, a frame or so later.
class Watch {
public:
    static constexpr unsigned long long kStartMs = 5000;

    void Asked(unsigned long long now) { *this = {}, phase_ = Phase::asked, since_ = last_ = now; }
    bool Busy() const { return phase_ != Phase::idle; }
    bool Running() const { return phase_ == Phase::running; }
    unsigned long long RunMs() const { return last_ - since_; }
    unsigned long long MovieMs() const { return movie_ms_; }

    // Each frame. Call again while it answers something: a start with a video at once is two events.
    Event Step(unsigned long long now, bool running, bool movie) {
        if (phase_ == Phase::idle) return Event::none;
        if (phase_ == Phase::asked) {
            if (running) {
                phase_ = Phase::running, since_ = last_ = now;
                return Event::started;
            }
            if (now - since_ < kStartMs) return Event::none;
            phase_ = Phase::idle;
            return Event::not_started;
        }
        if (movie_) movie_ms_ += now - last_;
        last_ = now;
        if (!running) {
            phase_ = Phase::idle, movie_ = false;
            return Event::ended;
        }
        if (movie == movie_) return Event::none;
        movie_ = movie;
        return movie ? Event::movie_on : Event::movie_off;
    }

private:
    enum class Phase { idle, asked, running };
    Phase phase_ = Phase::idle;
    bool movie_ = false;
    unsigned long long since_ = 0, last_ = 0, movie_ms_ = 0;
};

// Follows the cutscene joined with another player, whose network runs on afterwards. Stranded Together (DS1) met guests
// whose copy never showed a picture while their game stayed in its cutscene state (docs/re/ds1-mod-update-2026-12-23.md).
class JoinWatch {
public:
    enum class Event { none, playing, late, stuck, over };
    static constexpr unsigned long long kLateMs = 10000, kStuckMs = 15000, kOverMs = 3000, kMaxMs = 600000;

    void Asked(unsigned long long now) { *this = {}, busy_ = true, asked_ = none_since_ = busy_since_ = now; }
    bool Busy() const { return busy_; }
    bool Played() const { return played_; }
    unsigned long long Ms(unsigned long long now) const { return now - asked_; }

    // mine: the joined network plays a cutscene; any: some network does; state: the game is in its cutscene state.
    Event Step(unsigned long long now, bool mine, bool any, bool state) {
        if (!busy_) return Event::none;
        if (any || !state) none_since_ = now;  // else: the state without a cutscene, since then
        if (any || state) busy_since_ = now;   // else: neither, since then
        if (mine && !played_) return played_ = true, Event::playing;
        if (!played_ && !late_ && now - asked_ >= kLateMs) return late_ = true, Event::late;
        if (!stuck_ && now - none_since_ >= kStuckMs) return stuck_ = true, Event::stuck;
        if (((played_ || late_) && now - busy_since_ >= kOverMs) || now - asked_ >= kMaxMs) return busy_ = false, Event::over;
        return Event::none;
    }

private:
    bool busy_ = false, played_ = false, late_ = false, stuck_ = false;
    unsigned long long asked_ = 0, none_since_ = 0, busy_since_ = 0;
};

// A network that ran before a join (idle, waiting to be asked for) and may be left stopped by it: when it is to be started again.
class Rerun {
public:
    static constexpr unsigned long long kIdleMs = 3000, kGiveUpMs = 300000;
    enum class Next { wait, start, done };
    // free: no scene, room or load here. Done: a minute after the join it ran all the time, or it was given up.
    Next Step(unsigned long long now, bool running, bool free) {
        if (!since_) since_ = now;
        if (!free) return idle_ = 0, now - since_ >= kGiveUpMs ? Next::done : Next::wait;
        if (running) return idle_ = 0, now - since_ >= 60000 ? Next::done : Next::wait;
        if (!idle_) idle_ = now;
        return now - idle_ >= kIdleMs ? Next::start : Next::wait;
    }

private:
    unsigned long long since_ = 0, idle_ = 0;
};

// A cutscene the game dropped within a second of its start, with no skip: it is played once more, as soon as you are free again.
class Retry {
public:
    static constexpr unsigned long long kSoonMs = 1000, kLateMs = 10000, kAgainMs = 60000;
    enum class Next { none, wait, play };
    // Whether it is to be played again: not when the same one was a minute ago.
    bool Lost(bool same, unsigned long long now) {
        if (same && lost_ && now - lost_ < kAgainMs) return false;
        lost_ = now;
        return waits_ = true;
    }
    Next Step(unsigned long long now, bool free) {
        if (!waits_) return Next::none;
        if (now - lost_ > kLateMs) return waits_ = false, Next::none;
        if (now - lost_ < kSoonMs || !free) return Next::wait;
        return waits_ = false, Next::play;
    }
    bool Waits() const { return waits_; }

private:
    bool waits_ = false;
    unsigned long long lost_ = 0;
};

// The cutscenes joined to their end, each a network's key and a node: its next start here is passed over, once (the host's own
// hand-in at that terminal, after the rest, played it again, 2026-12-26 23:37:09).
template <class Key>
class Watched {
public:
    void Over(const Key& key, int node) { at_[key] = node; }
    // It is joined again: the terminals use the same network and node for many orders.
    void Joined(const Key& key) { at_.erase(key); }
    // Whether this start is passed over. `own`: the cutscene of a story order handed in here, or nobody else is here.
    bool Take(const Key& key, int node, bool own) {
        const auto it = at_.find(key);
        if (it == at_.end() || it->second != node) return false;
        at_.erase(it);
        return !own;
    }

private:
    std::map<Key, int> at_;
};

}  // namespace ds2coop::sceneplay
