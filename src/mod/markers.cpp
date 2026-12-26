#include "mod/markers.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "net/markers.hpp"

namespace ds2coop::markers {
namespace {

// The pool (docs/re/map-markers.md): manager +0x7620 -> 100 DSUserMarkers of 0x70 bytes, slot = set * 20 + n.
// +0x10 f32 x y z (z again at +0x1C), +0x20 u64 serial, +0x30 bit 0 in use, +0x60 set, +0x61 point, +0x62 kind.
constexpr std::size_t kSize = 0x70, kPoolPtr = 0x7620;
constexpr int kSlots = 100;
using Bytes = std::array<std::uint8_t, kSize>;
using Pool = std::array<Bytes, kSlots>;

bool Used(const Bytes& b) { return (b[0x30] & 1) != 0; }
std::uint64_t Serial(const Bytes& b) {
    std::uint64_t v;
    std::memcpy(&v, b.data() + 0x20, 8);
    return v;
}
void PosOf(const Bytes& b, float out[3]) { std::memcpy(out, b.data() + 0x10, 12); }
bool Near(const float a[3], const float b[3]) {
    return std::fabs(a[0] - b[0]) < 0.05f && std::fabs(a[1] - b[1]) < 0.05f && std::fabs(a[2] - b[2]) < 0.05f;
}

struct Shown {
    int player = 0;
    std::uint8_t their_set = 0;
    std::vector<net::MarkerPoint> pts;  // as received, by point
    int my_set = -1;                    // -1: not placed (no free set)
    std::vector<std::uint64_t> serials;
    bool user_cleared = false;
};
std::vector<Shown> g_shown;
std::vector<net::MarkerPoint> g_want[4];
std::vector<std::array<float, 3>> g_foreign;  // every partner point placed here this game run (also after a load)
std::vector<std::array<float, 4>> g_announced;  // (player, marked spot): told in the feed once per game run
char* g_pool_seen = nullptr;
unsigned long long g_tick_ms = 0;
std::size_t g_own_count = ~std::size_t{0};
int g_lines = 0;
bool g_off_logged = false, g_fault = false;

bool Foreign(const float p[3]) {
    for (const auto& f : g_foreign)
        if (Near(p, f.data())) return true;
    return false;
}

bool ReadPool(char** mgr, char** pool, Pool* out) {
    *mgr = nullptr, *pool = nullptr;
    if (!game::Get().marker_manager || !game::ReadMemory(game::Get().marker_manager, mgr, 8) || !*mgr) return false;
    if (!game::ReadMemory(*mgr + kPoolPtr, pool, 8) || !*pool) return false;
    const char* cls = game::ClassName(*pool);
    if (!cls || std::strcmp(cls, ".?AVDSUserMarker@@") != 0) return false;
    return game::ReadMemory(*pool, out->data(), sizeof(Pool));
}

using AddFn = bool(__fastcall*)(void*, const float*, std::uint8_t, int, int, int, std::uint8_t, std::uint8_t);
using RemoveFn = bool(__fastcall*)(void*, void*, bool);

int CallAdd(char* mgr, const float pos4[4], int set, int point) {
    __try {
        return reinterpret_cast<AddFn>(game::Get().user_marker_add)(mgr, pos4, 0, set, point, -1, 0, 0) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
int CallRemove(char* mgr, void* slot) {
    __try {
        return reinterpret_cast<RemoveFn>(game::Get().user_marker_remove)(mgr, slot, false) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void Fault(const char* what) {
    g_fault = true;
    LOG("[markers] FAULT in the game's marker %s: partner markers off for this game run", what);
    feed::Post("Co-op: partner map markers turned off (a fault)");
}

bool Owned(const Bytes& b) {  // a slot of the local player's own (not a partner's shown here)
    if (!Used(b)) return false;
    const std::uint64_t s = Serial(b);
    for (const Shown& sh : g_shown)
        if (std::find(sh.serials.begin(), sh.serials.end(), s) != sh.serials.end()) return false;
    float p[3];
    PosOf(b, p);
    return !Foreign(p);
}

void SendOwn(const Pool& pool) {
    net::Markers m;
    for (const Bytes& b : pool) {
        if (!Owned(b) || b[0x60] >= net::kMarkerSets || b[0x61] >= net::kMarkerPoints) continue;
        net::MarkerPoint p;
        p.set = b[0x60], p.point = b[0x61], p.kind = b[0x62];
        PosOf(b, p.pos);
        m.points.push_back(p);
    }
    std::sort(m.points.begin(), m.points.end(), [](const auto& a, const auto& b) {
        return a.set != b.set ? a.set < b.set : a.point < b.point;
    });
    if (m.points.size() != g_own_count && g_lines++ < 300)
        LOG("[markers] your map markers: %zu point(s)%s", m.points.size(),
            m.points.size() > net::kMarkersMax ? " (only the first 40 are sent)" : "");
    g_own_count = m.points.size();
    if (session::MyPlayer() >= 0) session::PublishLocalMarkers(m);
}

bool SameSet(const Pool& pool, int set, const std::vector<net::MarkerPoint>& pts, std::vector<std::uint64_t>* serials) {
    std::vector<const Bytes*> in;
    for (const Bytes& b : pool)
        if (Used(b) && b[0x60] == set) in.push_back(&b);
    if (in.size() != pts.size() || in.empty()) return false;
    serials->clear();
    for (const net::MarkerPoint& p : pts) {
        bool found = false;
        for (const Bytes* b : in) {
            float q[3];
            PosOf(*b, q);
            if (Near(q, p.pos)) {
                serials->push_back(Serial(*b));
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    return true;
}

void Remove(char* mgr, char* pool_ptr, const Pool& pool, const Shown& s, const char* why) {
    int removed = 0;
    for (int i = 0; i < kSlots; ++i) {
        if (!Used(pool[i]) || std::find(s.serials.begin(), s.serials.end(), Serial(pool[i])) == s.serials.end()) continue;
        const int r = CallRemove(mgr, pool_ptr + i * kSize);
        if (r < 0) return Fault("remove");
        removed += r;
    }
    if (g_lines++ < 300)
        LOG("[markers] %s's set %u taken off your map (%s): %d point(s) removed from your set %d",
            session::DisplayName(s.player).c_str(), s.their_set, why, removed, s.my_set);
}

void Place(char* mgr, const Pool& pool, Shown& s, bool announce) {
    for (int k = 0; k < net::kMarkerSets; ++k)  // already on the map (restored by a load): adopted
        if (SameSet(pool, k, s.pts, &s.serials)) {
            s.my_set = k;
            if (g_lines++ < 300)
                LOG("[markers] %s's set %u is already on your map (your set %d): kept", session::DisplayName(s.player).c_str(),
                    s.their_set, k);
            return;
        }
    int free_set = -1;
    for (int k = net::kMarkerSets - 1; k >= 0 && free_set < 0; --k) {
        bool used = false;
        for (const Bytes& b : pool) used |= Used(b) && b[0x60] == k;
        if (!used) free_set = k;
    }
    if (free_set < 0) {
        if (s.my_set != -2 && g_lines++ < 300)
            LOG("[markers] %s's set %u not shown: all 5 of your marker sets are in use", session::DisplayName(s.player).c_str(),
                s.their_set);
        s.my_set = -2;  // retried each tick, logged once
        return;
    }
    int added = 0;
    for (std::size_t i = 0; i < s.pts.size() && i < net::kMarkerPoints; ++i) {
        const float pos4[4] = {s.pts[i].pos[0], s.pts[i].pos[1], s.pts[i].pos[2], s.pts[i].pos[2]};
        const int r = CallAdd(mgr, pos4, free_set, static_cast<int>(i));
        if (r < 0) return Fault("add");
        added += r;
        if (g_foreign.size() < 512) g_foreign.push_back({s.pts[i].pos[0], s.pts[i].pos[1], s.pts[i].pos[2]});
    }
    s.my_set = free_set;
    Pool now{};
    char *m2 = nullptr, *p2 = nullptr;
    s.serials.clear();
    if (ReadPool(&m2, &p2, &now))
        for (const Bytes& b : now)
            if (Used(b) && b[0x60] == free_set) s.serials.push_back(Serial(b));
    if (g_lines++ < 300)
        LOG("[markers] %s's set %u shown on your map as your set %d: %d of %zu point(s) added (last at %.1f %.1f %.1f)",
            session::DisplayName(s.player).c_str(), s.their_set, free_set, added, s.pts.size(), s.pts.back().pos[0],
            s.pts.back().pos[1], s.pts.back().pos[2]);
    const std::array<float, 4> key{static_cast<float>(s.player), s.pts.back().pos[0], s.pts.back().pos[1], s.pts.back().pos[2]};
    if (std::find(g_announced.begin(), g_announced.end(), key) != g_announced.end()) announce = false;
    else if (g_announced.size() < 256) g_announced.push_back(key);
    if (announce && added) feed::Post("%s placed a map marker", session::DisplayName(s.player).c_str());
}

}  // namespace

void Tick(unsigned long long now) {
    const game::Addresses& g = game::Get();
    if (g_fault) return;
    if (!g.user_marker_add || !g.user_marker_remove || !g.marker_manager) {
        if (!g_off_logged) LOG("[markers] off: the game's marker add or remove was not found");
        g_off_logged = true;
        return;
    }
    if (now - g_tick_ms < 500) return;
    g_tick_ms = now;
    char *mgr = nullptr, *pool_ptr = nullptr;
    Pool pool{};
    if (!ReadPool(&mgr, &pool_ptr, &pool)) return;
    if (pool_ptr != g_pool_seen) {  // a load remade the pool: what was shown is gone or restored (adopted below)
        if (g_pool_seen && !g_shown.empty() && g_lines++ < 300)
            LOG("[markers] the marker pool was remade (a load): partner markers placed again or kept");
        g_shown.clear();
        g_pool_seen = pool_ptr;
    }
    // 1. The partners' lists (all cleared when they leave or the session ends).
    const int me = session::MyPlayer();
    for (int p = 0; p < 4; ++p) {
        net::Markers m;
        if (me >= 0 && p != me && session::TakePartnerMarkers(p, &m)) g_want[p] = std::move(m.points);
        if (me < 0 || p == me || !session::PlayerConnected(p)) g_want[p].clear();
    }
    std::map<std::pair<int, int>, std::vector<net::MarkerPoint>> want;
    for (int p = 0; p < 4; ++p)
        for (const net::MarkerPoint& pt : g_want[p]) want[{p, pt.set}].push_back(pt);
    for (auto& [k, v] : want)
        std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.point < b.point; });
    // 2. What is shown and no longer wanted (or changed) comes off; a set you cleared yourself stays off.
    for (auto it = g_shown.begin(); it != g_shown.end();) {
        const auto w = want.find({it->player, it->their_set});
        const bool same = w != want.end() && w->second == it->pts;
        if (it->my_set >= 0 && !it->user_cleared) {
            bool any = false;
            for (const Bytes& b : pool)
                any |= Used(b) && std::find(it->serials.begin(), it->serials.end(), Serial(b)) != it->serials.end();
            if (!any) {
                it->user_cleared = true;
                if (g_lines++ < 300)
                    LOG("[markers] %s's set %u was cleared from your map: kept off until they change it",
                        session::DisplayName(it->player).c_str(), it->their_set);
            }
        }
        if (same) {
            ++it;
            continue;
        }
        if (it->my_set >= 0 && !it->user_cleared) Remove(mgr, pool_ptr, pool, *it, w == want.end() ? "cleared or left" : "changed");
        if (g_fault) return;
        it = g_shown.erase(it);
    }
    // 3. New or changed partner sets go on (the pool read again: step 2 may have freed sets).
    if (!ReadPool(&mgr, &pool_ptr, &pool)) return;
    bool placed = false;
    for (const auto& [k, pts] : want) {
        auto it = std::find_if(g_shown.begin(), g_shown.end(),
                               [&](const Shown& s) { return s.player == k.first && s.their_set == k.second; });
        if (it == g_shown.end()) {
            Shown s;
            s.player = k.first, s.their_set = static_cast<std::uint8_t>(k.second), s.pts = pts;
            g_shown.push_back(std::move(s));
            it = std::prev(g_shown.end());
            Place(mgr, pool, *it, true);
            placed = true;
        } else if (it->my_set == -2) {
            Place(mgr, pool, *it, true);
            placed = true;
        }
        if (g_fault) return;
        if (placed && !ReadPool(&mgr, &pool_ptr, &pool)) return;
        placed = false;
    }
    // 4. Yours to the others (partner markers shown here are left out).
    SendOwn(pool);
}

}  // namespace ds2coop::markers
