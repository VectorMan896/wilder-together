#pragma once
// The rules of the chiral creatures without the game (docs/re/chiral-creatures.md): the swarms told to the others and compared.
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>

#include "net/events.hpp"

namespace ds2coop::creatures {

struct Swarm {
    std::uint64_t id = 0;     // the entity's content id
    std::uint32_t kind = 0;   // the first bytes of its resource's GUID
    std::uint16_t number = 0; // the creatures in it
    std::uint16_t area = 0;   // the map
    bool single = false;      // one big creature, not a swarm
    double pos[3] = {};
};

inline net::WorldEvent ToEvent(const Swarm& s) {
    net::WorldEvent e;
    e.kind = net::EventKind::swarm, e.flag = s.single;
    std::memcpy(e.guid.data(), &s.id, 8), std::memcpy(e.guid.data() + 8, &s.kind, 4), std::memcpy(e.guid.data() + 12, &s.number, 2);
    std::memcpy(e.guid.data() + 14, &s.area, 2);
    std::memcpy(e.pos, s.pos, sizeof(e.pos));
    return e;
}
inline bool FromEvent(const net::WorldEvent& e, Swarm* s) {
    if (e.kind != net::EventKind::swarm || e.flag > 1) return false;
    s->single = e.flag != 0;
    std::memcpy(&s->id, e.guid.data(), 8), std::memcpy(&s->kind, e.guid.data() + 8, 4), std::memcpy(&s->number, e.guid.data() + 12, 2);
    std::memcpy(&s->area, e.guid.data() + 14, 2);
    std::memcpy(s->pos, e.pos, sizeof(s->pos));
    return s->id != 0 && s->kind != 0;
}

inline double Apart(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

// How another player's swarm is found in this world. A swarm runs after its own world's player, so its place says little once it
// has seen them: the number first, else the same kind within 25 m.
enum class Found { no, by_place, by_number };
inline Found Match(const Swarm& theirs, const Swarm& here) {
    if (theirs.kind != here.kind || theirs.single != here.single) return Found::no;
    if (theirs.id == here.id) return Found::by_number;
    return Apart(theirs.pos, here.pos) <= 25 ? Found::by_place : Found::no;
}

// Whether the same swarms stand in both games: each of the other's within your reach, looked for here every time it is told. It is
// missing only after three times, as one may still be loading here.
class Compare {
public:
    void Note(std::uint64_t id, Found f) {
        Seen& s = seen_[id];
        if (f == Found::no) ++s.missed;
        else if (f > s.found) s.found = f;
    }
    std::optional<bool> Same() const {
        if (missing()) return false;
        if (count(Found::by_number) + count(Found::by_place)) return true;
        return {};
    }
    int count(Found f) const {
        int n = 0;
        for (const auto& [id, s] : seen_) n += s.found == f && f != Found::no;
        return n;
    }
    int missing() const {
        int n = 0;
        for (const auto& [id, s] : seen_) n += s.found == Found::no && s.missed >= 3;
        return n;
    }

private:
    struct Seen {
        Found found = Found::no;
        int missed = 0;
    };
    std::map<std::uint64_t, Seen> seen_;
};

// A swarm that chases in one game is roused in the others (event 15 with this flag, once a second; public #47).
inline constexpr std::uint8_t kChasing = 2;
inline constexpr unsigned long long kChasingFreshMs = 2500;
// Only a chase that began by itself is told, never one that was told to this game: else two games would keep each other's swarm awake.
class Alarm {
public:
    // `chases`: the swarm here. `told`: another game's swarm of the same number chases now. Returns whether to tell this one.
    bool Step(bool chases, bool told) {
        if (!chases) theirs_ = told;
        return chases && !theirs_;
    }
    bool theirs() const { return theirs_; }

private:
    bool theirs_ = false;
};

// Whom a swarm goes for: the body slot nearer to it than you are, or 0 for you, which is the game's own choice.
struct Target {
    int slot = 0;
    double pos[3] = {};
};
inline int Nearest(const double* swarm, const double* you, const Target* others, int count) {
    int slot = 0;
    double best = Apart(swarm, you);
    for (int i = 0; i < count; ++i)
        if (const double d = Apart(swarm, others[i].pos); d < best) best = d, slot = others[i].slot;
    return slot;
}

// What a swarm did while it was given a body, from its places. It says something only while the swarm chases.
class Chase {
public:
    void Step(const double* from, const double* to, const double* body, const double* you, double reach, double seconds) {
        if (Apart(from, body) <= reach) return;  // there already: it circles
        body_ += Toward(from, to, body), you_ += Toward(from, to, you), seconds_ += seconds;
    }
    std::optional<bool> Verdict() const {
        if (body_ >= 3 && body_ > you_) return true;
        if (seconds_ >= 10) return false;
        return {};
    }
    double body() const { return body_; }
    double you() const { return you_; }

private:
    static double Toward(const double* from, const double* to, const double* at) { return Apart(from, at) - Apart(to, at); }
    double body_ = 0, you_ = 0, seconds_ = 0;  // metres nearer to each
};

}  // namespace ds2coop::creatures
