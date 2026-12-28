#pragma once
// Shared floor cargo (docs/re/floor-cargo-spec.md): the parts of floor.cpp that never touch game memory, header-only
// so the unit tests can use them. Every time is GetTickCount64 milliseconds (one clock).
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <vector>

#include "net/floor.hpp"

namespace ds2coop::floor {

// A MULE post is a reservation for this guest. A new request, an old
// snapshot or a missing owner flag is never withdrawal authority.
inline bool StoredGrant(bool in_snapshot, std::uint8_t flags, bool pending) {
    constexpr auto required = net::kGroundHeldByGuest | net::kGroundStored;
    return in_snapshot && (flags & required) == required && !pending;
}

inline bool MayPutAway(bool in_snapshot, bool drop_pending) {
    return !in_snapshot && !drop_pending;
}


// Guest, at a terminal: whether to ask the host to hand in this copy of its order cargo: yes when the guest's own
// hand-in list there does not offer it (a lost parcel's order is numbered per save, so it is never in the guest's game;
// a story order may not be running there).
inline bool AskHostToDeliver(std::uint64_t host_link, std::uint64_t local_id, const std::vector<std::uint64_t>& offered) {
    return host_link && std::find(offered.begin(), offered.end(), local_id) == offered.end();
}

// A pending detach may already have succeeded before lock contention postponed
// the transform. Never take a record out of a different carrier on retry.
inline bool CanFinishDetach(const void* expected, const void* actual) {
    return !actual || (expected && expected == actual);
}

// A yes/no seen in game memory that only counts once it held for `need` polls in a row (spec (4): pick-ups run on
// worker threads without the manager lock, so one poll can see a half-done move).
struct Debounce {
    bool state = false;
    int streak = 0;
    // Feeds one poll. True when the settled state changed with this one.
    bool Update(bool observed, int need = 2) {
        if (observed == state) {
            streak = 0;
            return false;
        }
        if (++streak < need) return false;
        state = observed;
        streak = 0;
        return true;
    }
};

// Host: an entry enters the snapshot after being seen in 2 polls running and leaves after missing in 2 (spec, host
// step 4). Returns +1 when it becomes present, -1 when it goes, 0 otherwise.
struct Presence {
    int seen = 0, missing = 0;
    bool present = false;
    int Update(bool here) {
        if (here) {
            missing = 0;
            if (!present && ++seen >= 2) return present = true, seen = 0, 1;
        } else {
            seen = 0;
            if (present && ++missing >= 2) return present = false, missing = 0, -1;
        }
        return 0;
    }
};

// Host: the guest's claims arrive repeated (every 250 ms until answered). Each req is handled once; its answer rides
// in the snapshots for kAnswerMs, and the req is remembered longer so a late repeat is not handled again.
class ClaimLedger {
public:
    static constexpr std::uint64_t kAnswerMs = 5000, kRememberMs = 60000;
    static constexpr std::size_t kTellMax = 4;  // of the kGroundResultsMax places in a snapshot
    // Whether this req was handled already (then nothing to do).
    bool Handled(std::uint32_t req) const { return answers_.count(req) != 0; }
    void Answer(std::uint32_t req, net::ClaimResult result, std::uint64_t host_id, std::uint64_t now) {
        answers_[req] = {result, host_id, now};
    }
    // Tells the guest that the host's game handed in this piece from its body: in the snapshots for kAnswerMs, first told
    // first, kTellMax at a time.
    void Tell(std::uint64_t host_id) { told_.push_back({host_id, 0}); }
    // What to tell, then the answers given within kAnswerMs, newest first, at most net::kGroundResultsMax. Forgets old reqs.
    std::vector<net::GroundResult> Results(std::uint64_t now) {
        std::vector<std::pair<std::uint64_t, net::GroundResult>> fresh;
        for (auto it = answers_.begin(); it != answers_.end();) {
            const std::uint64_t age = now - it->second.ms;
            if (age >= kRememberMs) {
                it = answers_.erase(it);
                continue;
            }
            if (age < kAnswerMs) fresh.push_back({it->second.ms, {it->first, it->second.result, it->second.host_id}});
            ++it;
        }
        std::stable_sort(fresh.begin(), fresh.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        std::vector<net::GroundResult> out;
        std::erase_if(told_, [&](const Told& t) { return t.ms && now - t.ms >= kAnswerMs; });
        for (Told& t : told_) {
            if (out.size() >= kTellMax) break;
            if (!t.ms) t.ms = now;
            out.push_back({0, net::ClaimResult::delivered, t.host_id});
        }
        for (const auto& f : fresh) {
            if (out.size() >= net::kGroundResultsMax) break;
            out.push_back(f.second);
        }
        return out;
    }
    // A repeat of a handled req: its guest has not seen the answer yet, so it rides in the snapshots again.
    void Touch(std::uint32_t req, std::uint64_t now) {
        if (auto it = answers_.find(req); it != answers_.end()) it->second.ms = now;
    }
    void Clear() { answers_.clear(), told_.clear(); }
    std::size_t Size() const { return answers_.size(); }

private:
    struct A {
        net::ClaimResult result;
        std::uint64_t host_id;
        std::uint64_t ms;
    };
    std::map<std::uint32_t, A> answers_;
    struct Told {
        std::uint64_t host_id;
        std::uint64_t ms;  // first sent (0: not yet)
    };
    std::vector<Told> told_;
};

// Guest: the open claims, published in full every tick (the session repeats them). Closed by the host's answer or
// given up after kGiveUpMs.
struct OpenClaim {
    net::FloorClaim claim;
    std::uint64_t sent_ms = 0;
};
class ClaimBook {
public:
    static constexpr std::uint64_t kGiveUpMs = 10000;
    // Open claims kept; the sender sends them net::kClaimsMax a message. It was kClaimsMax, the oldest dropped: a guest
    // who put 19 of the host's pieces down at once lost 11 drops, and the host kept drawing them on its copy
    // (2026-12-14 13:58:25).
    static constexpr std::size_t kOpenMax = 64;
    // A new connection: numbers start at `base` (random per connection, so old answers never match).
    void Reset(std::uint32_t base) {
        open_.clear();
        next_ = base;
    }
    std::uint32_t Open(net::FloorClaim c, std::uint64_t now) {
        c.req = next_++;
        if (open_.size() >= kOpenMax) open_.erase(open_.begin());  // the oldest goes (64 open: should not happen)
        open_.push_back({c, now});
        return c.req;
    }
    // The claim answered by `r`, removed from the open list; false if none is open with that req.
    bool Close(const net::GroundResult& r, OpenClaim* out) {
        for (auto it = open_.begin(); it != open_.end(); ++it) {
            if (it->claim.req != r.req) continue;
            if (out) *out = *it;
            open_.erase(it);
            return true;
        }
        return false;
    }
    // Claims open for kGiveUpMs: removed and returned (the caller logs them).
    std::vector<OpenClaim> Expire(std::uint64_t now) {
        std::vector<OpenClaim> out;
        for (auto it = open_.begin(); it != open_.end();) {
            if (now - it->sent_ms >= kGiveUpMs) out.push_back(*it), it = open_.erase(it);
            else ++it;
        }
        return out;
    }
    bool HasOpen(std::uint64_t host_id, net::ClaimOp op) const {
        for (const OpenClaim& c : open_)
            if (c.claim.host_id == host_id && c.claim.op == op) return true;
        return false;
    }
    // The newest open claim's op for this piece; false if none is open. The host handles claims in the order they
    // were opened, so only the newest one says what the guest wants now (take, drop, take again: a take is needed
    // again even though an older take is still open).
    bool LastOpen(std::uint64_t host_id, net::ClaimOp* op) const {
        for (auto it = open_.rbegin(); it != open_.rend(); ++it)
            if (it->claim.host_id == host_id) {
                if (op) *op = it->claim.op;
                return true;
            }
        return false;
    }
    std::vector<net::FloorClaim> List() const {
        std::vector<net::FloorClaim> out;
        for (const OpenClaim& c : open_) out.push_back(c.claim);
        return out;
    }
    std::size_t Size() const { return open_.size(); }

private:
    std::vector<OpenClaim> open_;
    std::uint32_t next_ = 1;
};

inline double Distance(const double a[3], const double b[3]) {
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Guest drops (spec, guest step 3 "slot -> ground"; host steps DROP and SETTLE).
// A drop the host places only near where its floor guest stands: a claim further away (a stale pose, a teleport, a
// bad value) is put back at the guest's last spot instead.
inline constexpr double kDropNearM = 10.0;
// The host moves a piece the guest placed only when the guest's settled spot is this far from its own.
inline constexpr double kSettleMoveM = 0.3;
// The guest sends SETTLE once its dropped piece has lain still this long (and not before this long after the drop).
inline constexpr std::uint64_t kSettleStillMs = 1000;

// A guest's own piece put down is sent once it lies still, up to 8 s later: the guest may have walked on. At 10 m such drops were
// refused and stayed in the guest's world only (2026-12-24 01:43:19, 01:53:36).
inline constexpr double kNewDropNearM = 100.0;

// Guest: a MULE down in both games drops its cargo in both. The host's piece can come before ours has landed (or ours falls
// much later: its knock-out came in a cutscene), so a copy was made for it and ours lay there too: doubled (2026-12-24, 5 of 10
// MULEs). Each host piece a copy was made for stands for one of our own MULE drops of that name near it.
struct MadeFor {
    std::uint32_t name = 0;
    double pos[3] = {};
    std::uint64_t ms = 0;
    bool used = false;  // one of our own went for it already
};
inline constexpr double kTwinM = 40.0;
inline constexpr std::uint64_t kTwinMs = 600000;
// The nearest unused one for our drop `name` at `pos`, or null.
template <class Map>
MadeFor* TwinOf(Map& made, std::uint32_t name, const double pos[3], std::uint64_t now) {
    MadeFor* best = nullptr;
    double at = kTwinM;
    for (auto& [host, m] : made) {
        if (m.used || m.name != name || now - m.ms > kTwinMs) continue;
        const double dx = m.pos[0] - pos[0], dy = m.pos[1] - pos[1], dz = m.pos[2] - pos[2];
        if (const double d = std::sqrt(dx * dx + dy * dy + dz * dz); d <= at) best = &m, at = d;
    }
    return best;
}

inline bool DropSpotNear(const double drop[3], const double guest[3], bool have_guest, double max_m = kDropNearM) {
    return !have_guest || Distance(drop, guest) <= max_m;
}
inline bool SettleMoves(const double host_pos[3], const double guest_pos[3]) {
    return Distance(host_pos, guest_pos) > kSettleMoveM;
}

// Guest: one SETTLE per drop, once the piece has been still for kSettleStillMs, counted from the later of the drop
// and its last move (a carried record's position may not follow the hands, so its "still since" can predate the drop).
struct SettleTimer {
    bool armed = false;
    std::uint64_t armed_ms = 0;
    void Arm(std::uint64_t now) { armed = true, armed_ms = now; }
    void Disarm() { armed = false; }
    // True once, when the SETTLE is due (then disarmed).
    bool Due(std::uint64_t still_since, std::uint64_t now) {
        if (!armed) return false;
        const std::uint64_t from = still_since > armed_ms ? still_since : armed_ms;
        if (now < from || now - from < kSettleStillMs) return false;
        armed = false;
        return true;
    }
};

// Several guests on one shared floor (docs/three-player.md, "Shared floor for every guest"): each host record is held
// by at most one guest at a time. `holder`: the guest slot that holds the record now (0: nobody, it is on the floor).
enum class Owner { free, yours, other };
inline Owner OwnerOf(int holder, int slot) { return holder == 0 ? Owner::free : holder == slot ? Owner::yours : Owner::other; }
// TAKE: a free piece can be taken; one this guest holds is "already yours" (ok); one another guest holds is refused
// (the first take wins).
inline bool TakeAllowed(int holder, int slot) { return OwnerOf(holder, slot) != Owner::other; }
// DROP and GONE: only from the guest that holds it.
inline bool HolderOnly(int holder, int slot) { return OwnerOf(holder, slot) == Owner::yours; }
// A bit per guest slot: the slots whose floor view must start over (gone from the mask, or a new connection count).
inline unsigned ViewsToEnd(unsigned served_before, unsigned served_now, const std::uint32_t conn_before[4],
                           const std::uint32_t conn_now[4]) {
    unsigned out = 0;
    for (int s = 1; s <= 3; ++s)
        if ((served_before & (1u << s)) && (!(served_now & (1u << s)) || conn_before[s] != conn_now[s])) out |= 1u << s;
    return out;
}

// Guest adoption (spec, guest step 5): each host entry with no mirror takes the nearest unmapped local piece with the
// same name and the same mission flag within kAdoptM, greedy by distance, one to one.
inline constexpr double kAdoptM = 5.0;
struct Spot {
    std::uint32_t name = 0;
    bool mission = false;
    double pos[3] = {};
    std::uint64_t order = 0;  // the story order's piece it is (its link), the same in every save; 0: another piece
    std::uint64_t id = 0;     // in a copy of the host's world: the number a piece had when it was copied, the same in both games
};
struct Match {
    std::size_t entry, candidate;
    double distance;
    bool same = false;  // the very same piece of an order: before any other, and from farther away
    bool copied = false;  // the same number in a copied world: before those, from anywhere
};
inline constexpr double kSameParcelM = 150;  // the host's list covers this much around a guest
inline std::vector<Match> MatchPieces(const std::vector<Spot>& entries, const std::vector<Spot>& candidates,
                                      double max_m = kAdoptM) {
    std::vector<Match> all;
    for (std::size_t e = 0; e < entries.size(); ++e)
        for (std::size_t c = 0; c < candidates.size(); ++c) {
            if (entries[e].name != candidates[c].name || entries[e].mission != candidates[c].mission) continue;
            const double d = Distance(entries[e].pos, candidates[c].pos);
            const bool copied = entries[e].id && entries[e].id == candidates[c].id;
            const bool same = copied || (entries[e].order && entries[e].order == candidates[c].order);
            if (copied || d <= (same ? kSameParcelM : max_m)) all.push_back({e, c, d, same, copied});
        }
    std::stable_sort(all.begin(), all.end(), [](const Match& a, const Match& b) {
        return a.copied != b.copied ? a.copied : a.same != b.same ? a.same : a.distance < b.distance;
    });
    std::vector<bool> e_used(entries.size()), c_used(candidates.size());
    std::vector<Match> out;
    for (const Match& m : all) {
        if (e_used[m.entry] || c_used[m.candidate]) continue;
        e_used[m.entry] = c_used[m.candidate] = true;
        out.push_back(m);
    }
    return out;
}

// Guest: a piece of its own world that the host's floor does not have is put aside while the host is near enough to have loaded that
// ground too (the owner, 2026-12-26: 500 m), and shown again when the host is well away. `radius`: what the host's list covers.
inline constexpr double kHostNearM = 500, kHostAwayM = 600, kListMarginM = 30;
inline bool KeepAside(bool aside, double host_m, double center_m, double radius) {
    return aside ? host_m <= kHostAwayM : host_m <= kHostNearM && center_m <= radius - kListMarginM;
}

}  // namespace ds2coop::floor
