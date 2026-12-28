#include "mod/sharedcargo.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/cargo.hpp"
#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/handinprobe.hpp"
#include "mod/log.hpp"
#include "mod/orders.hpp"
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
};
struct HandIn {  // a partner's hand-in to repeat here
    Key key;
    int player = 0;
    std::uint32_t terminal = 0;
    std::uint64_t since = 0;
};

std::vector<Mine> g_mine;
std::vector<Away> g_away;
std::vector<HandIn> g_handins;
std::vector<Key> g_done;       // handed in here for a partner (or given up): never again this run
std::vector<Key> g_conflicts;  // logged once each
net::OrderCargo g_theirs[kPlayers];
std::uint64_t g_theirs_ms[kPlayers] = {};
std::uint64_t g_last_ms = 0, g_settle_until = 0;
void* g_mgr = nullptr;
void* g_entity = nullptr;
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

void Move(const Piece& p, floor::PieceMove how, const game::WorldTransform* t, void* node, const char* why) {
    std::string what;
    const bool ok = floor::MovePiece(p.b, how, t, node, &what);
    LOG("[sharedcargo] order %016llX piece %u (id %llX): %s: %s%s", static_cast<unsigned long long>(p.key.handle),
        p.key.index, static_cast<unsigned long long>(p.id), why, what.c_str(), ok ? "" : " (not done)");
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
        } else if (m.p.place == net::CargoPlace::dropped && p->loose) {  // where it lies now (pushed, thrown)
            for (int i = 0; i < 3; ++i) m.p.pos[i] = static_cast<float>(p->t.pos[i]);
        }
        // Carried but not on you (your vehicle, a box): still yours. Dropped and taken by another player: below.
        ++it;
    }
}

// 2. The others': your copies put away, put down, handed in.
void UpdateTheirs(const std::vector<Piece>& pieces, int me, std::uint64_t now) {
    for (int pl = 0; pl < kPlayers; ++pl) {
        if (pl == me) continue;
        net::OrderCargo oc;
        if (session::TakePartnerOrderCargo(pl, &oc)) g_theirs[pl] = std::move(oc), g_theirs_ms[pl] = now;
        const bool fresh = g_theirs_ms[pl] && now - g_theirs_ms[pl] < kStaleMs && session::PlayerConnected(pl);
        if (!fresh) continue;
        for (const net::OrderPiece& op : g_theirs[pl].pieces) {
            const Key k{op.handle, op.index};
            if (!orders::IsShared(k.handle) || Has(g_done, k)) continue;
            const Piece* p = FindPiece(pieces, k);
            Mine* m = FindMine(k);
            if (op.place == net::CargoPlace::carried) {
                if (m && m->p.place == net::CargoPlace::carried) {
                    if (!Has(g_conflicts, k)) {
                        g_conflicts.push_back(k);
                        LOG("[sharedcargo] order %016llX piece %u: you and player %d both have it: yours stays yours",
                            static_cast<unsigned long long>(k.handle), k.index, pl + 1);
                    }
                    continue;
                }
                if (m) std::erase_if(g_mine, [&](const Mine& x) { return x.p.handle == k.handle && x.p.index == k.index; });
                Away* a = FindAway(k);
                if (!a) g_away.push_back({k, p ? p->id : 0, pl}), a = &g_away.back();
                a->player = pl;
                if (p && !floor::PieceHidden(p->b)) {
                    char why[64];
                    std::snprintf(why, sizeof(why), "player %d has it: put away here", pl + 1);
                    Move(*p, floor::PieceMove::away, nullptr, nullptr, why);
                }
            } else if (op.place == net::CargoPlace::dropped) {
                Away* a = FindAway(k);
                if (!a || a->player != pl) continue;  // not put away for this player (yours, or another's now)
                std::erase_if(g_away, [&](const Away& x) { return x.key == k; });
                if (!p) continue;
                game::WorldTransform t = p->t;
                for (int i = 0; i < 3; ++i) t.pos[i] = op.pos[i];
                char why[64];
                std::snprintf(why, sizeof(why), "player %d put it down: shown here where they did", pl + 1);
                Move(*p, floor::PieceMove::down, &t, nullptr, why);
            } else if (!(m && m->p.place == net::CargoPlace::carried)) {  // handed in
                bool queued = false;
                for (const HandIn& h : g_handins) queued |= h.key == k;
                if (!queued) {
                    g_handins.push_back({k, pl, op.terminal, now});
                    LOG("[sharedcargo] player %d handed in order %016llX piece %u at terminal %u: handing it in here too",
                        pl + 1, static_cast<unsigned long long>(k.handle), k.index, op.terminal);
                }
            }
        }
    }
    // Put away for a player whose list no longer has it (they left, or it was used up there): shown again where it lies.
    for (auto it = g_away.begin(); it != g_away.end();) {
        const int pl = it->player;
        const bool fresh = g_theirs_ms[pl] && now - g_theirs_ms[pl] < kStaleMs && session::PlayerConnected(pl);
        bool listed = false;
        for (const net::OrderPiece& op : g_theirs[pl].pieces) listed |= op.handle == it->key.handle && op.index == it->key.index;
        bool handing = false;
        for (const HandIn& h : g_handins) handing |= h.key == it->key;
        if ((fresh && listed) || handing) {
            ++it;
            continue;
        }
        if (const Piece* p = FindPiece(pieces, it->key)) {
            char why[80];
            std::snprintf(why, sizeof(why), "player %d no longer has it (%s): shown again here", pl + 1,
                          fresh ? "not in their list" : "gone");
            Move(*p, floor::PieceMove::down, nullptr, nullptr, why);
        }
        it = g_away.erase(it);
    }
}

// 3. A partner's hand-in, repeated here: their pieces (this game's copies) onto their body, handed in from the bodies.
// One terminal and player at a time; busy (a menu, a cutscene): next tick.
void RunHandIns(const std::vector<Piece>& pieces, int me, std::uint64_t now) {
    if (g_handins.empty()) return;
    const HandIn first = g_handins.front();
    std::vector<const Piece*> batch;
    for (const HandIn& h : g_handins)
        if (h.player == first.player && h.terminal == first.terminal)
            if (const Piece* p = FindPiece(pieces, h.key)) batch.push_back(p);
    auto finish = [&](const char* how) {
        for (const HandIn& h : g_handins)
            if (h.player == first.player && h.terminal == first.terminal) {
                g_done.push_back(h.key);
                std::erase_if(g_away, [&](const Away& a) { return a.key == h.key; });
            }
        std::erase_if(g_handins, [&](const HandIn& h) { return h.player == first.player && h.terminal == first.terminal; });
        LOG("[sharedcargo] player %d's hand-in at terminal %u: %s", first.player + 1, first.terminal, how);
    };
    if (batch.empty()) return finish("none of its pieces is here (already handed in, or never made): nothing to do");
    if (now - first.since > kHandInTryMs) return finish("still busy after 60 s: given up (the pieces stay hidden)");
    void* body = game::BodyInSlot(bodies::SlotOfPlayer(first.player + 1, me + 1));
    void* node = body ? Rd<void*>(Rd<const char*>(body, 0x56D8), 0x50) : nullptr;
    if (!node) return;  // no body for that player yet: next tick (up to kHandInTryMs)
    if (handinprobe::HandInBusy()) return;  // a menu, a cutscene: next tick
    std::vector<std::uint64_t> ids;
    for (const Piece* p : batch) {
        Move(*p, floor::PieceMove::onto, nullptr, node, "onto its player's body for the hand-in");
        ids.push_back(p->id);
    }
    std::string why;
    const handinprobe::HandIn r = handinprobe::HandInFromBodies(first.terminal, ids, &why);
    LOG("[sharedcargo] player %d's hand-in at terminal %u, %zu piece(s) here: %s", first.player + 1, first.terminal,
        batch.size(), why.c_str());
    if (r == handinprobe::HandIn::done) return finish("done");
    for (const Piece* p : batch)  // not handed in: back where nobody sees it
        if (Rd<void*>(p->b, 0x98)) Move(*p, floor::PieceMove::away, &p->t, nullptr, "the hand-in did not happen: put away again");
    if (r == handinprobe::HandIn::refused) finish("refused: given up (the pieces stay hidden)");
}

void Publish() {
    net::OrderCargo oc;
    for (const Mine& m : g_mine)
        if (oc.pieces.size() < net::kOrderCargoMax) oc.pieces.push_back(m.p);
    session::PublishLocalOrderCargo(oc);
}

}  // namespace

void Tick(void* entity, std::uint64_t now) {
    const bool on = orders::OrderCargoOn() && session::Active() && session::PartnerConnected() && !visit::Apart();
    if (!on) {
        if (g_was_on) {
            g_was_on = false;
            LOG("[sharedcargo] off (no partner): %zu piece(s) put away here stay where they are", g_away.size());
            g_mine.clear(), g_away.clear(), g_handins.clear();
            for (auto& t : g_theirs) t = {};
            std::fill(std::begin(g_theirs_ms), std::end(g_theirs_ms), 0);
        }
        return;
    }
    if (now - g_last_ms < kEveryMs) return;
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
        return;
    }
    if (now < g_settle_until || game::InPartnerScope()) return;
    const char* ws = Rd<const char*>(game::Get().menu_work_global, 0);
    if (ws && Rd<std::uint8_t>(ws, 0xC7250)) return;  // the cargo menu's copy world (floor.cpp)
    std::vector<Piece> pieces;
    if (!ReadPieces(mgr, shared, &pieces)) return;
    UpdateMine(pieces, entity, now);
    UpdateTheirs(pieces, me, now);
    RunHandIns(pieces, me, now);
    Publish();
}

}  // namespace ds2coop::sharedcargo
