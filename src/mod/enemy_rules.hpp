// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the BT kill rule (BtKill). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace ds2coop::enemies {
constexpr unsigned long long kLeaseMs = 1500;
// A forced camp stays latched while any reporting partner is still on alert.
// A different player's quiet camp cannot re-arm it. No change to the local phase.
struct AlertSources {
    unsigned mask = 0;
    void Observe(int player, bool alert) {
        if (player < 0 || player >= 4) return;
        const unsigned bit = 1u << player;
        if (alert) mask |= bit;
        else mask &= ~bit;
    }
    bool Keep(unsigned connected) {
        mask &= connected;
        return mask != 0;
    }
};

constexpr bool FreshAlertPose(unsigned long long stamp, unsigned long long now) {
    return stamp && now >= stamp && now - stamp < kLeaseMs;
}

enum class ProbeAction { observe, nudge, restore, release };
constexpr ProbeAction NextProbeAction(unsigned long long elapsed, bool safe, bool attempted, bool moved) {
    if (!safe || elapsed >= kLeaseMs) return ProbeAction::release;
    if (elapsed >= 1050) return moved ? ProbeAction::restore : ProbeAction::observe;
    if (!attempted && elapsed >= 450) return ProbeAction::nudge;
    return ProbeAction::observe;
}

// Who runs a MULE: the player nearest to it, each measured in its own world. A player sends a claim only for the MULEs
// it runs; one older than kLeaseMs counts no more. You take one from its runner only when you are kTakeBack nearer and
// `held_ms` (how long that player has run it) is over kHoldMs, so it does not go to and fro (2026-12-20: 181 changes in
// 45 minutes with 3 m and no hold, 53 of them within 5 s of the last). kTakeBack is also more than a MULE or a player
// moves in kLeaseMs: the old runner's last claim cannot win it back.
constexpr double kTakeBack = 15.0;
constexpr unsigned long long kHoldMs = 15000;
struct MuleClaim {
    double dist = -1;  // below 0: none
    unsigned long long ms = 0;
};
// One that noticed a player's hologram is claimed by that player at this distance, whoever is nearer: only the game the hologram was
// thrown in has the MULE's reason to go there (docs/re/decoy-sync.md). Every other game hands it over by the rule it always had.
constexpr double kLured = 0.0;
inline int MuleRunner(int current, int me, double mine, const std::array<MuleClaim, 4>& claims, unsigned long long now,
                      unsigned long long held_ms) {
    int best = -1;
    for (int p = 0; p < 4; ++p) {
        if (p == me || claims[p].dist < 0 || now < claims[p].ms || now - claims[p].ms >= kLeaseMs) continue;
        if (best < 0 || claims[p].dist < claims[best].dist) best = p;
    }
    if (best < 0) return me;
    const double theirs = claims[best].dist;
    if (mine == kLured && theirs != kLured) return me;
    if (current == me) return theirs < mine || (theirs == mine && best < me) ? best : me;
    return held_ms >= kHoldMs && mine + kTakeBack < theirs ? me : best;
}
// Whether this game claims a MULE at kLured. Kept for kLureKeepMs after the MULE last had the hologram in mind: longer than kLeaseMs, so
// the old runner's last claim is over by then and cannot win it back. Once lost (over, or further from you than positions are
// sent for) it is not claimed so again for kHoldMs, and only from kLureStart on, or it would go to and fro.
constexpr double kRunWithin = 150.0, kLureStart = 120.0;  // metres from you: positions are sent for those within the first
constexpr unsigned long long kLureKeepMs = 3000;
struct LureClaim {
    unsigned long long seen = 0, lost = 0;
    bool on = false;
    bool Update(bool noticed, double dist, unsigned long long now) {
        if (noticed) seen = now;
        const bool want = dist <= (on ? kRunWithin : kLureStart) && seen && now - seen < kLureKeepMs;
        if (on && !want) lost = now;
        on = want && (on || !lost || now - lost >= kHoldMs);
        return on;
    }
};
// BTs other players killed, until each is gone here too. A BT may only be loaded here when you come nearer, so a kill is
// kept for kBtKillMs; not longer, because BTs come back by themselves. (The idea and the 15 minutes: Stranded Together 2.)
constexpr unsigned long long kBtKillMs = 15 * 60 * 1000;
struct BtKill {
    int player = -1;
    std::uint32_t event = 0;
    std::array<std::uint8_t, 16> guid{};
    unsigned long long ms = 0;
    bool Alive(unsigned long long now) const { return now >= ms && now - ms < kBtKillMs; }
};
// False if that BT is in the list already (or the list is full).
inline bool NoteBtKill(std::vector<BtKill>& list, const BtKill& k) {
    for (const BtKill& x : list)
        if (x.guid == k.guid) return false;
    if (list.size() >= 128) return false;
    list.push_back(k);
    return true;
}
// The one entry with this id: -1 for none, -2 for more than one (nobody could say which is meant).
inline int OnlyOne(const std::array<std::uint8_t, 16>& guid, const std::vector<std::array<std::uint8_t, 16>>& here) {
    int at = -1;
    for (std::size_t i = 0; i < here.size(); ++i)
        if (here[i] == guid) {
            if (at >= 0) return -2;
            at = static_cast<int>(i);
        }
    return at;
}
// The BT boss areas that are on in other players' worlds, and whether each was joined here. Joined once: not again until
// nobody reports it any more, or after your own death or a load (Again).
struct BossAreas {
    struct One {
        std::array<std::uint8_t, 16> guid{};
        unsigned who = 0;  // the players it is on for, a bit each
        bool done = false;
    };
    std::vector<One> list;
    // What player `p` reports now: one area, or null for none (or one that is not shared).
    void Report(int p, const std::array<std::uint8_t, 16>* guid) {
        const unsigned bit = 1u << p;
        bool known = false;
        for (One& o : list) {
            const bool his = guid && o.guid == *guid;
            o.who = his ? o.who | bit : o.who & ~bit;
            known |= his;
        }
        std::erase_if(list, [](const One& o) { return !o.who; });
        if (guid && !known) list.push_back({*guid, bit, false});
    }
    void Mine(const std::array<std::uint8_t, 16>& guid) {
        for (One& o : list)
            if (o.guid == guid) o.done = true;
    }
    void Again() {
        for (One& o : list) o.done = false;
    }
};
// How much of the way to its runner's place a followed MULE goes this frame: nothing for a tiny drift, all for a big one.
// Small drifts are closed too, a little every frame: left alone up to 0.25 m they were closed in visible steps.
inline double FollowShare(double drift, double dt) {
    if (!(drift >= 0.03)) return 0;
    return drift > 15.0 ? 1.0 : 1.0 - std::exp(-6.0 * std::clamp(dt, 0.0, 0.1));
}
// A MULE that fell here. Its faint gauge fills again while it still lies there, so the gauge can't say it got up: it lies
// until it has left the place. Walking away, it is seen just past kLieWithin; further off at once, the game moved it.
// The game does that to the MULEs that are down when its player faints (2026-12-20 01:02:30): those go down again.
constexpr double kLieWithin = 2.0, kWalkWithin = 3.0;
constexpr unsigned long long kFaintResetMs = 60000;
enum class Fallen { lies, got_up, reset };
inline Fallen FallenMule(double moved, unsigned long long since_faint_ms) {
    if (moved < kLieWithin) return Fallen::lies;
    return moved > kWalkWithin && since_faint_ms < kFaintResetMs ? Fallen::reset : Fallen::got_up;
}
inline double TurnBy(double from, double to) { return std::remainder(to - from, 6.283185307179586); }

// Each owner sends at 100 ms intervals. Interpolate within the last two
// observations. A dropped update must not pull the follower into a predicted wall.
struct WalkTrack {
    struct Sample { double pos[3]{}, heading = 0; };
    Sample previous{}, latest{};
    unsigned long long stamp = 0, gap = 0;
    double vel[2]{};  // how fast its owner's MULE walks, m/s, smoothed over a few reports
    void Push(const float (&pos)[3], double heading, unsigned long long now) {
        gap = stamp && now > stamp ? now - stamp : 0;
        previous = latest;
        stamp = now;
        latest = {{pos[0], pos[1], pos[2]}, heading};
        // Do not interpolate teleports, stale samples or a burst of queued packets.
        const double speed_limit = 0.012 * gap;
        if (gap < 40 || gap > 250 || std::hypot(latest.pos[0] - previous.pos[0],
                 latest.pos[1] - previous.pos[1], latest.pos[2] - previous.pos[2]) > speed_limit) gap = 0;
        for (int i = 0; i < 2; ++i)
            vel[i] = gap ? vel[i] + 0.5 * ((latest.pos[i] - previous.pos[i]) * 1000 / gap - vel[i]) : 0;
    }
    bool Read(unsigned long long now, Sample& out) const {
        if (!stamp || now < stamp || now - stamp > 350) return false;
        out = latest;
        if (!gap) return true;
        const double t = std::min(1.0, double(now - stamp) / std::min(100.0, double(gap)));
        for (int i = 0; i < 3; ++i) out.pos[i] = previous.pos[i] + t * (latest.pos[i] - previous.pos[i]);
        out.heading = previous.heading + t * TurnBy(previous.heading, latest.heading);
        return true;
    }
    // The observed step starts at the position AFTER our last correction.
    // Never count our own movement as evidence of native walking.
    bool InStep(const double* last, const double* actual, double dt, double drift) const {
        if (!gap || dt <= 0 || dt > 0.1 || drift > 0.25) return false;
        const double dx = latest.pos[0] - previous.pos[0], dy = latest.pos[1] - previous.pos[1];
        const double ax = actual[0] - last[0], ay = actual[1] - last[1];
        const double owner = std::hypot(dx, dy), local = std::hypot(ax, ay);
        const double expected = owner * 1000 * dt / gap;
        return owner > 0.0004 * gap && local >= expected * 0.6 && local <= expected * 1.4 &&
               ax * dx + ay * dy >= 0.94 * owner * local;
    }
};

// What a followed MULE is told to do, so that it walks to its owner's place itself (docs/re/mule-walk.md).
enum class Step { none, walk, stand, turn };  // none: it is not told anything, only pulled
struct WalkOrder {
    Step step = Step::none;
    double to[2]{};    // walk: the point it heads for
    double speed = 0;  // walk: m/s
};
constexpr double kOrderWithin = 8.0;     // further off it is only pulled
constexpr double kOwnerWalks = 0.3;      // m/s
constexpr double kLead = 1.0;            // s: it heads for where its owner's MULE will be then, and is there at the same time
constexpr double kSideways = 0.8;        // rad: a MULE that steps sideways or back (it fights) is only pulled
constexpr double kStartOff = 0.6, kStopOff = 0.3;  // m: beside a standing one it starts to walk, and stops
// `walking`: the last order was a walk. `heading`: this MULE's own; both headings are atan2(y, x) of where it faces.
inline WalkOrder NextStep(bool walking, const double* at, double heading, const WalkTrack::Sample& goal, const double* vel) {
    WalkOrder o;
    const double dx = goal.pos[0] - at[0], dy = goal.pos[1] - at[1], off = std::hypot(dx, dy), speed = std::hypot(vel[0], vel[1]);
    if (!std::isfinite(off) || !std::isfinite(speed) || off > kOrderWithin) return o;
    if (speed >= kOwnerWalks) {
        if (std::abs(TurnBy(std::atan2(vel[1], vel[0]), goal.heading)) > kSideways) return o;
        const double lx = dx + vel[0] * kLead, ly = dy + vel[1] * kLead;
        if (lx * vel[0] + ly * vel[1] <= 0) {  // well ahead of it: waits
            o.step = Step::stand;
            return o;
        }
        o.step = Step::walk, o.to[0] = at[0] + lx, o.to[1] = at[1] + ly;
        o.speed = std::clamp(std::hypot(lx, ly) / kLead, 0.6 * speed, 1.5 * speed);
    } else if (off > (walking ? kStopOff : kStartOff)) {
        o.step = Step::walk, o.to[0] = goal.pos[0], o.to[1] = goal.pos[1], o.speed = std::clamp(off, 0.8, 1.5);
    } else {
        o.step = std::abs(TurnBy(heading, goal.heading)) > 0.35 ? Step::turn : Step::stand;
    }
    return o;
}
// Whether it does what it was told, from what the game itself moved it, smoothed over about a third of a second: the game moves one
// that is further off in steps, only every few frames.
struct Obeys {
    double told = 0, does = 0;  // m/s, towards its point; told to stand: does is its speed
    double since = 0;           // s
    bool walk = false;
    void Add(const WalkOrder& o, double mx, double my, const double* at, double dt) {
        if (o.step == Step::none || dt <= 0 || dt > 0.1) {
            *this = {};
            return;
        }
        walk = o.step == Step::walk;
        double moved = std::hypot(mx, my);
        if (walk) {
            const double x = o.to[0] - at[0], y = o.to[1] - at[1], dist = std::hypot(x, y);
            moved = dist > 0 ? (mx * x + my * y) / dist : 0;
        }
        const double share = std::min(1.0, 3 * dt);
        told += ((walk ? o.speed : 0) - told) * share, does += (moved / dt - does) * share;
        since += dt;
    }
    bool Yes() const { return since > 0.25 && (walk ? does >= 0.4 * told : does < 0.2); }
};
// The pull is only a safety net for one that walks itself: nothing within 0.35 m, all of it from 1 m.
inline double NetShare(double drift, double dt) { return FollowShare(drift, dt) * std::clamp((drift - 0.35) / 0.65, 0.0, 1.0); }

// The positional dead zone must not prevent a guard turning on the spot.
// Ignore sub-degree jitter. Larger positional corrections retain the original gain.
inline double FollowTurn(double from, double to, double share, double dt) {
    const double delta = TurnBy(from, to);
    if (!std::isfinite(delta) || !std::isfinite(dt)) return 0;
    if (share > 0) return delta * share;
    if (std::abs(delta) < 0.017453292519943295) return 0;
    return delta * (1.0 - std::exp(-6.0 * std::clamp(dt, 0.0, 0.1)));
}

// Pure host election rule. A negative distance indicates an unavailable or simplified camp.
// Keep ownership during combat unless the current simulator disappears.
struct CampChoice {
    int player = -1;
    unsigned long long since = 0;
};
inline CampChoice ChooseCamp(CampChoice current, unsigned long long now, unsigned phase, double radius,
                             const std::array<double, 4>& distances) {
    const double enter = std::clamp(radius + 30.0, 40.0, 150.0);
    const double margin = std::clamp(0.3 * radius + 10.0, 15.0, 40.0);
    auto valid = [&](int i) {
        return i >= 0 && i < 4 && std::isfinite(distances[i]) && distances[i] >= 0;
    };
    int best = -1;
    for (int i = 0; i < 4; ++i)
        if (valid(i) && distances[i] <= enter && (best < 0 || distances[i] < distances[best])) best = i;
    if (valid(current.player)) {
        if (phase > 2 || now < current.since || now - current.since < 15000) return current;
        const double d = distances[current.player];
        if (best == current.player || (best < 0 ? d <= enter + margin : distances[best] + margin >= d))
            return current;
    }
    return {best, now};
}
}  // namespace ds2coop::enemies
