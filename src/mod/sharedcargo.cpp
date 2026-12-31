#include "mod/sharedcargo.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "mod/baggage.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/cargo.hpp"
#include "mod/floor.hpp"
#include "mod/floor_logic.hpp"
#include "mod/game.hpp"
#include "mod/handinprobe.hpp"
#include "mod/history.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "mod/orders.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "net/ordercargo.hpp"

namespace ds2coop::sharedcargo {
namespace {

constexpr std::uint64_t kLinkMask = 0xE00FFFFFFFFFFFFFull;  // B+0x28 without the piece index (bits 52..60)
constexpr std::size_t kRecCount = 0x80, kRecList = 0x88;     // the manager's records (orderlog.cpp)
constexpr std::size_t kMgrReady = 0x10, kLock = 0x36738;     // floor.cpp
constexpr std::uint64_t kEveryMs = 250, kSettleMs = 3000;
constexpr std::uint64_t kStaleMs = 10000;       // a player's list older than this: that player is gone
constexpr std::uint64_t kHandedKeepMs = 30000;  // a handed-in piece stays in your list this long (sent again and again)
constexpr std::uint64_t kHandInTryMs = 60000;   // a partner's hand-in is tried here this long (busy: next frame)
constexpr int kPlayers = session::kMaxPlayers;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

struct Key {
    std::uint64_t handle = 0;
    std::uint16_t index = 0;
    bool operator==(const Key& o) const { return handle == o.handle && index == o.index; }
};

// This game's copy of a shared piece, read this tick.
struct Piece {
    Key key;
    void* b = nullptr;
    std::uint64_t id = 0;
    bool loose = false;  // on the ground (no slot, state 1)
    std::uint8_t slot = 0;
    game::WorldTransform t{};
};

struct Mine {  // a piece you have (or had: put down, handed in)
    net::OrderPiece p;
    std::uint64_t since = 0;
};
struct Away {  // your copy of a piece another player has, hidden here
    Key key;
    std::uint64_t id = 0;
    int player = 0;
    bool had = false;      // that player told us they carry it, last at `at`
    bool placed = false;   // `at` is known: their last place, or where it lay here
    bool counted = false;  // your order was told that it is picked up
    double at[3] = {};
    bool lost = false;  // its record here left the list: said once
};
struct HandIn {  // a partner's hand-in to repeat here
    Key key;
    int player = 0;
    std::uint32_t terminal = 0;
    std::uint64_t since = 0, next = 0;  // next: not tried again before
};

std::vector<Mine> g_mine;
std::vector<Away> g_away;
std::vector<HandIn> g_handins;
std::vector<Key> g_placed;  // first snapshot can arrive after a partner already dropped it
std::vector<Key> g_done;       // handed in here for a partner (or given up): never again this run
std::vector<Key> g_conflicts;  // logged once each
std::vector<std::uint64_t> g_refused;  // orders whose hand-in the game refused here
net::OrderCargo g_theirs[kPlayers];
std::uint64_t g_theirs_ms[kPlayers] = {};
std::uint64_t g_last_ms = 0, g_settle_until = 0;
void* g_mgr = nullptr;
void* g_entity = nullptr;
struct Shown {
    Key key;
    std::uint64_t since = 0;
    bool told = false;
    bool held = false;  // it fell: put back on every frame
};
bool g_holding = false;      // one of them is held: looked at on every frame
std::vector<Shown> g_shown;  // copies shown again where another player put them down
bool g_was_on = false;

template <class V>
bool Has(const V& v, const Key& k) {
    return std::find_if(v.begin(), v.end(), [&](const auto& x) { return x == k; }) != v.end();
}
Mine* FindMine(const Key& k) {
    for (Mine& m : g_mine)
        if (m.p.handle == k.handle && m.p.index == k.index) return &m;
    return nullptr;
}
Away* FindAway(const Key& k) {
    for (Away& a : g_away)
        if (a.key == k) return &a;
    return nullptr;
}
const Piece* FindPiece(const std::vector<Piece>& ps, const Key& k) {
    for (const Piece& p : ps)
        if (p.key == k) return &p;
    return nullptr;
}

// Every live record of a shared order, read under the manager's lock taken shared (false: busy, next tick).
bool ReadPieces(void* mgr, const std::vector<std::uint64_t>& shared, std::vector<Piece>* out) {
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockShared(lock)) return false;
    const auto n = Rd<std::int32_t>(mgr, kRecCount);
    const char* list = Rd<const char*>(mgr, kRecList);
    for (std::int32_t i = 0; list && n > 0 && n < 50000 && i < n; ++i) {
        const char* b = Rd<const char*>(list, static_cast<std::size_t>(i) * 8);
        const auto st = Rd<std::uint8_t>(b, 0x83);
        if (!b || st == 0 || st == 3 || (Rd<std::uint32_t>(b, 0xE8) & 8)) continue;  // free, dead, or being deleted
        const auto link = Rd<std::uint64_t>(b, 0x28);
        if (!link || std::find(shared.begin(), shared.end(), link & kLinkMask) == shared.end()) continue;
        Piece p;
        p.key = {link & kLinkMask, static_cast<std::uint16_t>((link >> 52) & 0x1FF)};
        p.b = const_cast<char*>(b);
        p.id = Rd<std::uint64_t>(b, 0x18);
        const char* slot = Rd<const char*>(b, 0x98);
        p.loose = !slot && st == 1;
        p.slot = slot ? Rd<std::uint8_t>(slot, 0) : 0;
        game::ReadMemory(b + 0x40, &p.t, sizeof(p.t));
        out->push_back(p);
    }
    ReleaseSRWLockShared(lock);
    return true;
}

bool Move(const Piece& p, floor::PieceMove how, const game::WorldTransform* t, void* node, const char* why) {
    std::string what;
    const bool ok = floor::MovePiece(p.b, how, t, node, &what);
    LOG("[sharedcargo] order %016llX piece %u (id %llX): %s: %s%s", static_cast<unsigned long long>(p.key.handle),
        p.key.index, static_cast<unsigned long long>(p.id), why, what.c_str(), ok ? "" : " (not done)");
    return ok;
}

// A copy put away here that ReadPieces no longer gives: what its record says. 000001010000001E piece 10 went so between 22:53 and 23:06 on 2026-12-30, its
// contents at 0; the shared hand-in waited 10 s for it and was given up.
void LogLost(const Key& k, std::uint64_t id) {
    const void* mgr = nullptr;
    game::ReadMemory(game::Get().baggage_manager, &mgr, 8);
    const auto n = Rd<std::int32_t>(mgr, kRecCount);
    const char* list = Rd<const char*>(mgr, kRecList);
    for (std::int32_t i = 0; list && i < n && i < 50000; ++i) {
        const char* b = Rd<const char*>(list, static_cast<std::size_t>(i) * 8);
        if (!b || Rd<std::uint64_t>(b, 0x18) != id) continue;
        std::string raw;
        char s[12];
        for (std::size_t o = 0x20; o < 0xF0; o += 4) std::snprintf(s, sizeof(s), " %X", Rd<std::uint32_t>(b, o)), raw += s;
        LOG("[sharedcargo] order %016llX piece %u (id %llX): put away here and no longer in the list: state %u, flags %X, from +20:%s",
            static_cast<unsigned long long>(k.handle), k.index, static_cast<unsigned long long>(id), Rd<std::uint8_t>(b, 0x83), Rd<std::uint32_t>(b, 0xE8), raw.c_str());
        return;
    }
    LOG("[sharedcargo] order %016llX piece %u (id %llX): put away here, its record is gone", static_cast<unsigned long long>(k.handle), k.index,
        static_cast<unsigned long long>(id));
}

bool Hide(const Piece& p, const char* why) { return Move(p, floor::PieceMove::away, nullptr, nullptr, why); }
// Where c6882e6 and e666d80 hid them: a save of those may hold one there.
bool FarAway(const Piece& p) { return p.t.pos[0] == 0 && p.t.pos[1] == 0; }
// One that was shown again and falls through the ground: held where it was put down, before the game counts it as ruined. A hidden one is left
// where it lies: every piece that was moved while hidden (to 0 0 0, or along with its carrier) had no ground under it once shown, and the two
// that were not moved stood (2026-12-30 02:05, 03:04, 19:41).
void KeepUp(const Piece& p, const net::OrderPiece& op) {
    const auto it = std::find_if(g_shown.begin(), g_shown.end(), [&](const Shown& s) { return s.key == p.key; });
    if (it == g_shown.end() || !p.loose) return;
    const double fell = op.pos[2] - p.t.pos[2], aside = std::hypot(op.pos[0] - p.t.pos[0], op.pos[1] - p.t.pos[1]);
    if (!it->held && (fell > 3 || (fell > 1 && aside < 0.5))) {
        it->held = it->told = true;
        selfcheck::Auto("order-cargo-stands", false, "order %016llX piece %u fell %.1f m after it was shown again: held where it was put down", static_cast<unsigned long long>(p.key.handle), p.key.index, fell);
    }
    if (it->held) {
        g_holding = true;
        if (std::hypot(fell, aside) < 0.02) return;
        game::WorldTransform t = p.t;
        for (int i = 0; i < 3; ++i) t.pos[i] = op.pos[i];
        std::string what;
        floor::MovePiece(p.b, floor::PieceMove::down, &t, nullptr, &what);
    } else if (!it->told && GetTickCount64() - it->since > 5000) {
        it->told = true;
        selfcheck::Auto("order-cargo-stands", true, "order %016llX piece %u lies where it was put down 5 s after it was shown again", static_cast<unsigned long long>(p.key.handle), p.key.index);
    }
}
Away& Put(const Key& k, const Piece* p, int player) {
    if (Away* a = FindAway(k)) return *a;
    Away a{k, p ? p->id : 0, player};
    if (p && !FarAway(*p)) std::copy(std::begin(p->t.pos), std::end(p->t.pos), a.at), a.placed = true;
    g_away.push_back(a);
    return g_away.back();
}

// 1. Yours: what is on your character, what you put down, what you handed in.
void UpdateMine(const std::vector<Piece>& pieces, void* entity, std::uint64_t now) {
    std::vector<const char*> carried;
    game::CarriedRecords(entity, &carried);
    for (const Piece& p : pieces) {
        if (std::find(carried.begin(), carried.end(), p.b) == carried.end()) continue;
        Mine* m = FindMine(p.key);
        if (m && m->p.place == net::CargoPlace::carried) continue;
        if (!m) g_mine.push_back({}), m = &g_mine.back();
        m->p = {};
        m->p.handle = p.key.handle, m->p.index = p.key.index, m->p.place = net::CargoPlace::carried, m->p.slot = p.slot;
        m->since = now;
        std::erase_if(g_away, [&](const Away& a) { return a.key == p.key; });
        LOG("[sharedcargo] you have order %016llX piece %u (id %llX, slot type %u): the others put theirs away",
            static_cast<unsigned long long>(p.key.handle), p.key.index, static_cast<unsigned long long>(p.id), p.slot);
        history::Note(session::MyPlayer(), "took", history::Order(p.key.handle, p.key.index));
    }
    std::vector<handinprobe::HandedIn> handed;
    handinprobe::TakeHandedIn(&handed);
    for (const handinprobe::HandedIn& h : handed) {
        if (!orders::IsShared(h.handle)) continue;
        Mine* m = FindMine({h.handle, h.index});
        if (!m) g_mine.push_back({}), m = &g_mine.back();
        m->p = {};
        m->p.handle = h.handle, m->p.index = h.index, m->p.place = net::CargoPlace::handed_in, m->p.terminal = h.terminal;
        m->since = now;
        LOG("[sharedcargo] you handed in order %016llX piece %u at terminal %u: the others hand theirs in there too",
            static_cast<unsigned long long>(h.handle), h.index, h.terminal);
        history::Note(session::MyPlayer(), "handed in", history::Order(h.handle, h.index));
    }
    for (auto it = g_mine.begin(); it != g_mine.end();) {
        Mine& m = *it;
        const Key k{m.p.handle, m.p.index};
        const Piece* p = FindPiece(pieces, k);
        if (m.p.place == net::CargoPlace::handed_in) {
            it = now - m.since > kHandedKeepMs ? g_mine.erase(it) : it + 1;
            continue;
        }
        const bool on_you = p && std::find(carried.begin(), carried.end(), p->b) != carried.end();
        if (!p) {  // gone with no hand-in of yours (used up, destroyed): nothing to tell
            LOG("[sharedcargo] order %016llX piece %u is gone here (not handed in): no longer yours",
                static_cast<unsigned long long>(k.handle), k.index);
            it = g_mine.erase(it);
            continue;
        }
        if (m.p.place == net::CargoPlace::carried && !on_you && p->loose) {
            m.p.place = net::CargoPlace::dropped, m.p.slot = 0;
            for (int i = 0; i < 3; ++i) m.p.pos[i] = static_cast<float>(p->t.pos[i]);
            m.since = now;
            LOG("[sharedcargo] you put down order %016llX piece %u at %.1f %.1f %.1f", static_cast<unsigned long long>(k.handle),
                k.index, p->t.pos[0], p->t.pos[1], p->t.pos[2]);
            history::Note(session::MyPlayer(), "put down", history::Order(k.handle, k.index));
        } else if (m.p.place == net::CargoPlace::dropped && p->loose) {  // where it lies now (pushed, thrown)
            for (int i = 0; i < 3; ++i) m.p.pos[i] = static_cast<float>(p->t.pos[i]);
        }
        // Carried but not on you (your vehicle, a box): still yours. Dropped and taken by another player: below.
        ++it;
    }
}

// The parcel of the first delivery is the host's: a guest's own is out of sight while nobody tells where theirs is (the owner, 2026-12-29).
bool KeptForHost(const Key& k, int me) {
    if (!orders::Replica(k.handle) || FindMine(k) || Has(g_placed,k)) return false;
    for (int pl = 0; pl < kPlayers; ++pl)
        if (pl != me && g_theirs_ms[pl] && session::PlayerConnected(pl))
            for (const net::OrderPiece& op : g_theirs[pl].pieces)
                if (op.handle == k.handle && op.index == k.index) return false;
    return true;
}

// Where a piece goes whose carrier left: their last place, several beside each other.
game::WorldTransform LeftAt(const Away& a, const Piece& p, int n) {
    game::WorldTransform t = p.t;
    if (a.placed) std::copy(std::begin(a.at), std::end(a.at), t.pos), t.pos[0] += 0.7 * n;
    return t;
}

// The order's marker and the floating tag stayed on a hidden one, and fell with it (the owner, 2026-12-30).
void HideTags(const std::vector<Piece>& pieces) {
    std::vector<std::uint64_t> unmarked;
    std::vector<const void*> unlabelled;
    for (const Piece& p : pieces) {
        const bool hidden = floor::PieceHidden(p.b);
        if (hidden || FindAway(p.key)) unmarked.push_back(p.id);
        if (hidden) unlabelled.push_back(p.b);
    }
    game::SetUnmarked(std::move(unmarked), true);
    game::SetUnlabelled(std::move(unlabelled), true);
}

// 2. The others': your copies put away, put down, handed in.
void UpdateTheirs(const std::vector<Piece>& pieces, int me, std::uint64_t now) {
    for (int pl = 0; pl < kPlayers; ++pl) {
        if (pl == me) continue;
        net::OrderCargo oc;
        if (session::TakePartnerOrderCargo(pl, &oc) && oc.world==session::World()) g_theirs[pl] = std::move(oc), g_theirs_ms[pl] = now;
        const bool fresh = g_theirs_ms[pl] && now - g_theirs_ms[pl] < kStaleMs && session::PlayerConnected(pl);
        if (!fresh) continue;
        for (const net::OrderPiece& op : g_theirs[pl].pieces) {
            const Key k{op.handle, op.index};
            if (!orders::IsShared(k.handle) || Has(g_done, k)) continue;
            const Piece* p = FindPiece(pieces, k);
            Mine* m = FindMine(k);
            // Your hand-in is the last word: their list has the piece until their game has handed it in too. Taken as "they carry it", your
            // hand-in was forgotten before it was told, and the piece came back out of the terminal (2026-12-30 20:24:39).
            if (m && m->p.place == net::CargoPlace::handed_in && op.place != net::CargoPlace::handed_in) continue;
            if (op.place == net::CargoPlace::carried) {
                const bool both = m && m->p.place == net::CargoPlace::carried;
                if (both && !floor::YieldsTo(me, pl)) {
                    if (!Has(g_conflicts, k)) {
                        g_conflicts.push_back(k);
                        LOG("[sharedcargo] order %016llX piece %u: you and player %d both have it: yours stays yours",
                            static_cast<unsigned long long>(k.handle), k.index, pl + 1);
                    }
                    continue;
                }
                std::erase(g_placed,k);
                if (m) std::erase_if(g_mine, [&](const Mine& x) { return x.p.handle == k.handle && x.p.index == k.index; });
                Away* a = &Put(k, p, pl);
                if (!a->had) history::Note(pl, "took", history::Order(k.handle, k.index));
                a->player = pl, a->had = true;
                if (p) a->id = p->id;
                if (!p && a->id && !a->lost) a->lost = true, LogLost(k, a->id);
                if (const net::Pose pose = session::ReadParty(pl).pose; pose.flags & net::Pose::kHasEntity)
                    std::copy(std::begin(pose.pos), std::end(pose.pos), a->at), a->placed = true;
                if (p && !floor::PieceHidden(p->b)) {
                    char why[64];
                    std::snprintf(why, sizeof(why), both ? "player %d has it too: yours is put away" : "player %d has it: put away here", pl + 1);
                    Hide(*p, why);
                }
                if (p && !a->counted && orders::OwnCopies(k.handle)) {
                    a->counted = true;
                    if (floor::CountPick(p->b))
                        LOG("[sharedcargo] order %016llX piece %u: your order counts player %d's pick-up", static_cast<unsigned long long>(k.handle), k.index, pl + 1);
                }
            } else if (op.place == net::CargoPlace::dropped) {
                Away* a = FindAway(k);
                if (p && !m && !a) KeepUp(*p, op);
                // The first snapshot after the host starts may already be a drop.
                if (!p || m || (a && a->player!=pl && !orders::OwnCopies(k.handle))) continue;
                if (!a && (!orders::OwnCopies(k.handle) || Has(g_placed,k) || !(p->loose || p->slot==0x26 || floor::PieceHidden(p->b)))) continue;
                game::WorldTransform t = p->t;
                for (int i = 0; i < 3; ++i) t.pos[i] = op.pos[i];
                char why[64];
                std::snprintf(why, sizeof(why), "player %d put it down: shown here where they did", pl + 1);
                if (Move(*p, floor::PieceMove::down, &t, nullptr, why)) {
                    if (orders::OwnCopies(k.handle)) floor::CountPick(p->b);  // picked up and put down before this game had the order
                    history::Note(pl, "put down", history::Order(k.handle, k.index));
                    if (!Has(g_placed,k)) g_placed.push_back(k);
                    std::erase_if(g_shown, [&](const Shown& s) { return s.key == k; });
                    g_shown.push_back({k, now});
                    std::erase_if(g_away, [&](const Away& x) { return x.key == k; });
                }
            } else if (!(m && m->p.place == net::CargoPlace::carried)) {  // handed in
                bool queued = false;
                for (const HandIn& h : g_handins) queued |= h.key == k;
                if (!queued) {
                    g_handins.push_back({k, pl, op.terminal, now});
                    history::Note(pl, "handed in", history::Order(k.handle, k.index));
                    LOG("[sharedcargo] player %d handed in order %016llX piece %u at terminal %u: handing it in here too",
                        pl + 1, static_cast<unsigned long long>(k.handle), k.index, op.terminal);
                }
            }
        }
    }
    for (const Piece& p : pieces) {
        if (!KeptForHost(p.key, me) || Has(g_done, p.key)) continue;
        Put(p.key, &p, 0);
        // Not the first delivery's off its shelf: every player's own cargo page opens on that one.
        if ((p.loose || (p.slot==0x26 && p.key.handle != orderlog::kSecondOrder)) && !floor::PieceHidden(p.b)) Hide(p, "reserved for the accepting player");
    }
    HideTags(pieces);
    // Put away for a player whose list no longer has it (they left, or it was used up there): shown again where it lies.
    int left = 0;
    for (auto it = g_away.begin(); it != g_away.end();) {
        const int pl = it->player;
        // Who carried it left and others play on: it lies where they were last, for all. Without this a copy reserved for them stayed hidden.
        if (it->had && !session::PlayerConnected(pl) && orders::OwnCopies(it->key.handle)) {
            if (const Piece* p = FindPiece(pieces, it->key)) {
                const game::WorldTransform t = LeftAt(*it, *p, left);
                if (!Move(*p, floor::PieceMove::down, &t, nullptr, "who carried it left: shown where they were")) {
                    ++it;
                    continue;
                }
                ++left;
                g_placed.push_back(it->key);
            }
            it = g_away.erase(it);
            continue;
        }
        const bool fresh = g_theirs_ms[pl] && now - g_theirs_ms[pl] < kStaleMs && session::PlayerConnected(pl);
        bool listed = false;
        for (const net::OrderPiece& op : g_theirs[pl].pieces) listed |= op.handle == it->key.handle && op.index == it->key.index;
        bool handing = false;
        for (const HandIn& h : g_handins) handing |= h.key == it->key;
        if ((fresh && listed) || handing || KeptForHost(it->key, me)) {
            ++it;
            continue;
        }
        if (const Piece* p = FindPiece(pieces, it->key)) {
            char why[80];
            std::snprintf(why, sizeof(why), "player %d no longer has it (%s): shown again here", pl + 1,
                          fresh ? "not in their list" : "gone");
            const game::WorldTransform t = LeftAt(*it, *p, 0);
            Move(*p, floor::PieceMove::down, orders::OwnCopies(it->key.handle) ? &t : nullptr, nullptr, why);
        }
        it = g_away.erase(it);
    }
}

// 3. A partner's hand-in, repeated here: their pieces (this game's copies) onto their body, handed in from the bodies.
// One terminal and player at a time; busy (a menu, a cutscene): next tick.
void RunHandIns(const std::vector<Piece>& pieces, int me, std::uint64_t now) {
    const auto together = [](const HandIn& a, const HandIn& b) {
        return a.player == b.player && a.terminal == b.terminal && a.key.handle == b.key.handle;
    };
    for (std::size_t i = 0; i < g_handins.size();) {  // too old: given up, the others go on
        const HandIn old = g_handins[i];
        if (now - old.since <= kHandInTryMs) {
            ++i;
            continue;
        }
        std::size_t here = 0, all = 0;
        for (const HandIn& h : g_handins)
            if (together(h, old)) ++all, here += FindPiece(pieces, h.key) != nullptr;
        if (here) selfcheck::Auto("handin-both", false, "local delivery timed out with %zu of %zu records", here, all);
        else LOG("[sharedcargo] player %d's hand-in of order %016llX: none of its pieces was ever here", old.player + 1, static_cast<unsigned long long>(old.key.handle));
        std::erase_if(g_handins, [&](const HandIn& h) { return together(h, old); });
        i = 0;
    }
    std::vector<WaitingPiece> waiting;
    for (const HandIn& h : g_handins) {
        std::size_t g = 0;
        while (!together(g_handins[g], h)) ++g;
        waiting.push_back({g, FindPiece(pieces, h.key) != nullptr, h.next});
    }
    const int pick = NextHandIn(waiting, now);
    if (pick < 0) return;
    const HandIn first = g_handins[static_cast<std::size_t>(pick)];
    std::vector<const Piece*> batch;
    for (const HandIn& h : g_handins)
        if (together(h, first)) batch.push_back(FindPiece(pieces, h.key));
    const std::size_t expected = batch.size();
    auto finish = [&](const char* how) {
        for (const HandIn& h : g_handins)
            if (together(h, first)) {
                g_done.push_back(h.key);
                std::erase_if(g_away, [&](const Away& a) { return a.key == h.key; });
            }
        std::erase_if(g_handins, [&](const HandIn& h) { return together(h, first); });
        LOG("[sharedcargo] player %d's hand-in at terminal %u: %s", first.player + 1, first.terminal, how);
    };
    void* body = game::BodyInSlot(bodies::SlotOfPlayer(first.player + 1, me + 1));
    void* node = body ? Rd<void*>(Rd<const char*>(body, 0x56D8), 0x50) : nullptr;
    if (!node) return;  // no body for that player yet: next tick (up to kHandInTryMs)
    if (handinprobe::HandInBusy()) return;  // a menu, a cutscene: next tick
    std::vector<std::uint64_t> ids;
    for (const Piece* p : batch) {
        if (!Move(*p, floor::PieceMove::onto, nullptr, node, "onto the carrier for delivery")) break;
        ids.push_back(p->id);
    }
    std::string why;
    const handinprobe::HandIn r = ids.size()==expected ? handinprobe::HandInFromBodies(first.terminal, ids, &why, nullptr, nullptr, true) : handinprobe::HandIn::busy;
    LOG("[sharedcargo] player %d's hand-in at terminal %u, %zu piece(s) here: %s", first.player + 1, first.terminal,
        batch.size(), why.c_str());
    if (r == handinprobe::HandIn::done) {
        selfcheck::Auto("handin-both", true, "player %d's hand-in of order %016llX was handed in here too, %zu piece(s)", first.player + 1,
                        static_cast<unsigned long long>(first.key.handle), batch.size());
        return finish("done");
    }
    for (const Piece* p : batch)  // not handed in: back where nobody sees it
        if (std::find(ids.begin(),ids.end(),p->id)!=ids.end() && Rd<void*>(p->b, 0x98)) Move(*p, floor::PieceMove::away, &p->t, nullptr, "the hand-in did not happen: put away again");
    for (HandIn& h : g_handins)  // not at once again: another player's or order's goes first
        if (together(h, first)) h.next = now + 1000;
    if (r == handinprobe::HandIn::refused) {
        selfcheck::Auto("handin-both",false,"native delivery refused: %s",why.c_str());
        g_refused.push_back(first.key.handle);
        finish("refused, quarantined to prevent a second Put");
    }
}

// The parcel of the first delivery is with one player only, 5 s after somebody took it or both did, and out of sight here if it is not you.
void CheckFirst(const std::vector<Piece>& pieces, int me, std::uint64_t now) {
    static int s_was = 0;
    static std::uint64_t s_since = 0;
    int holders = 0;
    bool mine = false;
    for (const Mine& m : g_mine) mine |= m.p.handle == orderlog::kSecondOrder && m.p.place == net::CargoPlace::carried;
    for (int pl = 0; pl < kPlayers; ++pl)
        if (pl != me && g_theirs_ms[pl] && now - g_theirs_ms[pl] < kStaleMs && session::PlayerConnected(pl))
            for (const net::OrderPiece& op : g_theirs[pl].pieces) holders += op.handle == orderlog::kSecondOrder && op.place == net::CargoPlace::carried;
    holders += mine;
    if (holders != s_was) s_was = holders, s_since = now;
    if (!holders || !s_since || now - s_since < 5000) return;
    s_since = 0;
    bool seen = false;
    for (const Piece& p : pieces) seen |= p.key.handle == orderlog::kSecondOrder && !floor::PieceHidden(p.b);
    selfcheck::Auto("first-cargo-once", holders == 1 && seen == mine, "%d player(s) have the parcel of the first delivery, you %s; it is %s", holders,
                    mine ? "do" : "do not", seen ? "in your world" : "out of sight");
}

// The session ended: the first delivery goes on with this game's own parcel. False: the manager is busy, tried again.
bool ShowFirst(void* entity) {
    void* mgr = nullptr;
    game::ReadMemory(game::Get().baggage_manager, &mgr, 8);
    if (g_away.empty() || !entity || !mgr || mgr != g_mgr || entity != g_entity || game::ReadGameState().loading) return true;
    std::vector<Piece> pieces;
    if (!ReadPieces(mgr, {orderlog::kSecondOrder, 0x1010000001Eull, 0x10100000028ull}, &pieces)) return false;
    int left = 0;
    for (const Piece& p : pieces)
        if (const Away* a = FindAway(p.key); a && orders::OwnCopies(p.key.handle) && floor::PieceHidden(p.b)) {
            const game::WorldTransform t = LeftAt(*a, p, left);
            left += a->placed;
            Move(p, floor::PieceMove::down, &t, nullptr, "the session ended: shown again");
        }
    return true;
}

void Publish() {
    net::OrderCargo oc;
    oc.world=session::World();
    for (const Mine& m : g_mine)
        if (oc.pieces.size() < net::kOrderCargoMax) oc.pieces.push_back(m.p);
    session::PublishLocalOrderCargo(oc);
}

}  // namespace

bool HandsInToo(std::uint64_t handle) {
    return std::any_of(g_away.begin(), g_away.end(), [&](const Away& a) { return a.key.handle == handle && a.id && !Has(g_done, a.key); });
}

bool HandInRefused(std::uint64_t handle) { return std::find(g_refused.begin(), g_refused.end(), handle) != g_refused.end(); }

void Tick(void* entity, std::uint64_t now) {
    static std::uint32_t world{};
    if (world!=session::World()) {
        if (g_was_on && !session::World() && !ShowFirst(entity)) return;
        world=session::World();
        g_mgr=nullptr;
        g_mine.clear(); g_away.clear(); g_handins.clear(); g_done.clear(); g_conflicts.clear(); g_placed.clear(); g_shown.clear(); g_refused.clear();
        for (auto& list:g_theirs) list={};
        for (auto& at:g_theirs_ms) at=0;
        session::PublishLocalOrderCargo({});
    }
    const bool on = world && orders::OrderCargoOn() && session::Active() && session::PartnerConnected() && !visit::Apart();
    if (!on) {
        if (g_was_on) {
            if (!ShowFirst(entity)) return;
            g_was_on = false;
            game::SetUnmarked({}, true);
            game::SetUnlabelled({}, true);
            g_done.clear(); g_conflicts.clear(); g_placed.clear(); g_shown.clear(); g_refused.clear();
            session::PublishLocalOrderCargo({});
            LOG("[sharedcargo] off (no partner): %zu piece(s) put away here stay where they are", g_away.size());
            g_mine.clear(), g_away.clear(), g_handins.clear();
            for (auto& t : g_theirs) t = {};
            std::fill(std::begin(g_theirs_ms), std::end(g_theirs_ms), 0);
        }
        return;
    }
    if (now - g_last_ms < kEveryMs && !g_holding) return;
    g_last_ms = now;
    const std::vector<std::uint64_t> shared = orders::SharedHandles();
    const int me = session::MyPlayer();
    if (shared.empty() || me < 0) return;
    if (!g_was_on) g_was_on = true, LOG("[sharedcargo] on: %zu shared order(s), you are player %d", shared.size(), me + 1);
    void* mgr = nullptr;
    game::ReadMemory(game::Get().baggage_manager, &mgr, 8);
    const game::GameState st = game::ReadGameState();
    if (!entity || !mgr || st.loading || !Rd<void*>(mgr, kMgrReady)) return;
    if (mgr != g_mgr || entity != g_entity) {  // a load: what was moved here is read again from the world
        g_mgr = mgr, g_entity = entity;
        g_settle_until = now + kSettleMs;
        g_mine.clear(), g_away.clear(), g_handins.clear();
    }
    if (game::InPartnerScope()) return;
    if (now < g_settle_until) {  // the tags at once: the copies hidden on joining lie there without their carrier for these 3 s
        if (std::vector<Piece> early; ReadPieces(mgr, shared, &early)) HideTags(early);
        return;
    }
    const char* ws = Rd<const char*>(game::Get().menu_work_global, 0);
    if (ws && Rd<std::uint8_t>(ws, 0xC7250)) return;  // the cargo menu's copy world (floor.cpp)
    std::vector<Piece> pieces;
    if (!ReadPieces(mgr, shared, &pieces)) return;
    UpdateMine(pieces, entity, now);
    g_holding = false;
    UpdateTheirs(pieces, me, now);
    CheckFirst(pieces, me, now);
    RunHandIns(pieces, me, now);
    Publish();
}

}  // namespace ds2coop::sharedcargo
