#include "mod/signprobe.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/likes.hpp"
#include "mod/log.hpp"
#include "mod/porters.hpp"
#include "mod/session.hpp"
#include "mod/worldsync.hpp"
#include "net/structures.hpp"

namespace ds2coop::signprobe {
namespace {

// DSSignboardManager (docs/re/signs.md). [R] static: 0x129B120 walks the requests at +0x60 (count +0x58, 0x90 bytes
// each) and makes a DSSignboardInfo for each; the made signs are at +0xB0 (count +0xA8, at most 0x276).
constexpr std::size_t kReqCount = 0x58, kReqArray = 0x60, kReqSize = 0x90;
constexpr std::size_t kListCount = 0xA8, kListArray = 0xB0;
constexpr int kMaxList = 0x276, kMaxRequestsLogged = 40, kMaxLines = 200;

using BatchFn = void(__fastcall*)(void* mgr);
BatchFn g_batch = nullptr;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

struct Known {
    const void* info;
    int id;
    unsigned type, category;
    double pos[3];
};

std::mutex g_mutex;
Known g_known[kMaxList];
int g_known_n = -1;  // -1: the list was not read yet
int g_lines = 0, g_requests_logged = 0;

Known Read(const void* info) {
    Known k{};
    k.info = info;
    k.id = Rd<std::int32_t>(info, 0x60);
    k.type = Rd<std::uint8_t>(info, 0x58);
    k.category = Rd<std::uint8_t>(info, 0x59);
    for (int i = 0; i < 3; ++i) k.pos[i] = Rd<double>(info, 0x08 + 8 * i);
    return k;
}

void LogRequests(const void* mgr) {
    const int n = Rd<std::int32_t>(mgr, kReqCount);
    if (n <= 0) return;
    const char* arr = Rd<const char*>(mgr, kReqArray);
    for (int i = 0; i < n && i < 16 && g_requests_logged < kMaxRequestsLogged && g_lines < kMaxLines; ++i) {
        const char* d = arr + kReqSize * i;
        ++g_requests_logged, ++g_lines;
        LOG("[signboard] request %d/%d: type %u category %u at %.1f %.1f %.1f, area %u, +0x50 %016llX, +0x60 %d, "
            "+0x70 %u +0x72 %u +0x73 %u +0x74 %u, +0x78 %.2f, +0x7C %d, +0x80 %p",
            i + 1, n, Rd<std::uint8_t>(d, 0), Rd<std::uint8_t>(d, 1), Rd<double>(d, 0x08), Rd<double>(d, 0x10),
            Rd<double>(d, 0x18), Rd<std::uint16_t>(d, 0x48), static_cast<unsigned long long>(Rd<std::uint64_t>(d, 0x50)),
            Rd<std::int32_t>(d, 0x60), Rd<std::uint8_t>(d, 0x70), Rd<std::uint8_t>(d, 0x72), Rd<std::uint8_t>(d, 0x73),
            Rd<std::uint8_t>(d, 0x74), Rd<float>(d, 0x78), Rd<std::int32_t>(d, 0x7C), Rd<void*>(d, 0x80));
    }
}

void LogListChanges(const void* mgr) {
    const int n = Rd<std::int32_t>(mgr, kListCount);
    if (n < 0 || n > kMaxList) return;
    if (n == g_known_n) return;  // a removal and an add in the same frame is missed; fine for a probe
    const void* const* arr = Rd<const void* const*>(mgr, kListArray);
    static Known now[kMaxList];
    for (int i = 0; i < n; ++i) now[i] = Read(Rd<const void*>(arr, 8 * i));
    if (g_known_n < 0) {
        int by_category[8] = {};
        for (int i = 0; i < n; ++i) ++by_category[now[i].category & 7];
        LOG("[signboard] probe: %d sign(s) at the first look (category 0-7: %d %d %d %d %d %d %d %d)", n,
            by_category[0], by_category[1], by_category[2], by_category[3], by_category[4], by_category[5],
            by_category[6], by_category[7]);
    } else {
        for (int i = 0; i < n && g_lines < kMaxLines; ++i) {
            bool old = false;
            for (int j = 0; j < g_known_n && !old; ++j) old = g_known[j].info == now[i].info && g_known[j].id == now[i].id;
            if (old) continue;
            ++g_lines;
            LOG("[signboard] made: id %d type %u category %u at %.1f %.1f %.1f (%d sign(s))", now[i].id, now[i].type,
                now[i].category, now[i].pos[0], now[i].pos[1], now[i].pos[2], n);
        }
        for (int j = 0; j < g_known_n && g_lines < kMaxLines; ++j) {
            bool still = false;
            for (int i = 0; i < n && !still; ++i) still = g_known[j].info == now[i].info && g_known[j].id == now[i].id;
            if (still) continue;
            ++g_lines;
            LOG("[signboard] gone: id %d type %u category %u at %.1f %.1f %.1f (%d sign(s))", g_known[j].id,
                g_known[j].type, g_known[j].category, g_known[j].pos[0], g_known[j].pos[1], g_known[j].pos[2], n);
        }
    }
    for (int i = 0; i < n; ++i) g_known[i] = now[i];
    g_known_n = n;
}

// __try cannot share a function with objects that need unwinding (MSVC C2712), so the guards sit here, alone.
void GuardedRequests(const void* mgr) {
    __try {
        LogRequests(mgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void GuardedListChanges(const void* mgr) {
    __try {
        LogListChanges(mgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// ---- sharing ----
// info +0x59. Yours have 1 as their owner (+0x64); others' are the same category with an owner entry (porters::SetOwner):
// [R] 2026-12-22 00:09: requests of category 3 were never made (no `made` line on either side, 3 tries each).
constexpr std::uint8_t kLocalSign = 2, kOthersSign = 2;
struct Sign {
    const void* info = nullptr;
    bool mine = false, others = false;
    std::uint8_t type = 0;
    std::uint16_t area = 0;
    std::uint32_t record = 0;  // its likes' (+0x5C, docs/re/likes.md): every made sign has one
    game::WorldTransform at{};
};
// The manager's list as it was at the last look, twice a second, read under its lock (under g_mutex).
Sign g_look[kMaxList];
int g_look_n = 0;
unsigned g_look_seq = 0;
unsigned long long g_look_ms = 0;

void Look(const void* mgr) {
    const int n = Rd<std::int32_t>(mgr, kListCount);
    if (n < 0 || n > kMaxList) return;
    const void* const* arr = Rd<const void* const*>(mgr, kListArray);
    g_look_n = 0;
    for (int i = 0; i < n; ++i) {
        Sign& s = g_look[g_look_n];
        s.info = Rd<const void*>(arr, 8 * i);
        const auto category = Rd<std::uint8_t>(s.info, 0x59);
        const bool own = Rd<std::int32_t>(s.info, 0x64) == 1;
        s.mine = category == kLocalSign && own, s.others = category == kOthersSign && !own;
        if (!s.mine && !s.others) continue;
        s.type = Rd<std::uint8_t>(s.info, 0x58), s.area = Rd<std::uint16_t>(s.info, 0x5A);
        s.record = Rd<std::uint32_t>(s.info, 0x5C);
        s.at = Rd<game::WorldTransform>(s.info, 0x08);
        ++g_look_n;
    }
    ++g_look_seq;
}

void GuardedLook(const void* mgr) {
    __try {
        Look(mgr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool Same(const Sign& a, const Sign& b) {
    return a.type == b.type && a.area == b.area && std::fabs(a.at.pos[0] - b.at.pos[0]) < 0.3 &&
           std::fabs(a.at.pos[1] - b.at.pos[1]) < 0.3 && std::fabs(a.at.pos[2] - b.at.pos[2]) < 0.3;
}

struct Shared : Sign {
    std::uint32_t list_id = 0;             // host: its id in the shared list
    std::int32_t likes = 0, likes_had = 0;  // with everyone's; what it had here at the last look (net::CountLikes)
    bool likes_counted = false;
};
struct Yours : Shared {
    int missing = 0;    // looks in a row without it
    bool seen = false;  // since the last load
};
struct Theirs : Shared {  // on a guest: every sign of the host's list, its own too
    int player = 0, tries = 0;
    unsigned long long try_ms = 0;
};
// Game thread only.
std::vector<Yours> g_yours;                 // sent
std::vector<Sign> g_before;                 // a guest's own from before: they stay in its own world
std::vector<Theirs> g_theirs, g_removing;
unsigned g_worlds = 0, g_seen_seq = 0;
unsigned long long g_ready_ms = 0;
bool g_first = true, g_title = false;

net::WorldEvent ToEvent(const Sign& s, bool removed) {
    net::WorldEvent e;
    e.kind = net::EventKind::sign, e.flag = removed ? 1 : 0;
    e.guid[0] = s.type;
    std::memcpy(e.guid.data() + 1, &s.area, 2);
    std::memcpy(e.pos, s.at.pos, sizeof(e.pos));
    std::memcpy(e.rot, s.at.rot, sizeof(e.rot));
    return e;
}

// As a building's likes (constructprobe): the host has the total, a guest tells it what its own game added.
void ShareLikes(Shared& x, const std::vector<Sign>& look, bool hosting) {
    const auto here = std::find_if(look.begin(), look.end(), [&](const Sign& s) { return Same(s, x); });
    std::int32_t now = 0, gained = 0;
    if (here == look.end() || !likes::ReadRecord(here->record, &now)) return;
    const bool first = !x.likes_counted;
    const std::int32_t put = net::CountLikes(now, &x.likes, &x.likes_had, &x.likes_counted, &gained);
    if (gained || (first && x.likes))
        LOG("[signs] the sign at %.1f %.1f: %d like(s) here (%d more), %d with everyone's", x.at.pos[0], x.at.pos[1], now, gained, x.likes);
    if (!hosting && gained) worldsync::Ask(net::AskOp::change, {net::SignLikes(ToEvent(x, false), 3, gained)});
    if (put <= 0 || !likes::AddToRecord(here->record, put)) return;
    net::AddLikes(&x.likes_had, put);
    const bool read = likes::ReadRecord(here->record, &now);
    LOG("[signs] the sign at %.1f %.1f: the others' %d like(s) added, the game has %d now%s", x.at.pos[0], x.at.pos[1], put, now,
        read ? "" : " (NOT read)");
}

// As the online handler fills it for another player's sign (0xC42220; docs/re/signs.md).
struct Request {
    std::uint8_t type = 0, category = kOthersSign, pad02[6]{};
    game::WorldTransform at{};
    std::uint16_t area = 0;
    std::uint8_t pad4a[6]{};
    std::uint64_t id50 = 0, u58 = 0;
    std::int32_t owner = 0;
    std::uint32_t pad64 = 0;
    void* text = nullptr;  // a String
    std::uint8_t flags70[8]{};
    float power = 0;
    std::int32_t i7c = -1;
    void* p80 = nullptr;
    void* p88 = nullptr;
};
static_assert(sizeof(Request) == kReqSize && offsetof(Request, area) == 0x48 && offsetof(Request, owner) == 0x60 &&
              offsetof(Request, text) == 0x68 && offsetof(Request, power) == 0x78 && offsetof(Request, p80) == 0x80);

bool CallRequest(Request* r) {
    const auto& a = game::Get();
    __try {
        reinterpret_cast<void(__fastcall*)(void**, const char*, int)>(a.string_from_chars)(&r->text, "", 0);
        reinterpret_cast<void(__fastcall*)(void*, const void*)>(a.signboard_request)(nullptr, r);
        reinterpret_cast<void(__fastcall*)(void**)>(a.string_release)(&r->text);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallRemove(const void* info) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, const void*, bool, bool)>(game::Get().signboard_remove)(nullptr, info, false, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void __fastcall BatchDetour(void* mgr) {
    bool logging = false;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        logging = g_lines < kMaxLines;
        if (logging) GuardedRequests(mgr);
    }
    g_batch(mgr);
    std::lock_guard<std::mutex> l(g_mutex);
    if (const unsigned long long now = GetTickCount64(); now - g_look_ms >= 500) g_look_ms = now, GuardedLook(mgr);
    if (!logging) return;
    GuardedListChanges(mgr);
}

void Make(Theirs& t, unsigned long long now) {
    ++t.tries, t.try_ms = now;
    Request r;
    r.type = t.type, r.at = t.at, r.area = t.area;
    r.flags70[2] = session::MyPlayer() != 0;  // info +0xA2 bit 1: the save's writer 0x1294B80 leaves it out. A guest's save only
    porters::SetOwner(&r.owner, session::DisplayName(t.player));  // the reference it takes stays with the sign
    const bool ok = r.owner && CallRequest(&r);
    LOG("[signs] player %d's sign (type %u) at %.1f %.1f %.1f, area %u: %s (try %d)", t.player, t.type, t.at.pos[0],
        t.at.pos[1], t.at.pos[2], t.area, ok ? "asked for here" : r.owner ? "the request FAULTED" : "no owner entry", t.tries);
}

}  // namespace

void Apply(int player, const net::WorldEvent& e) {
    Theirs t;
    t.player = player, t.type = e.guid[0];
    std::memcpy(&t.area, e.guid.data() + 1, 2);
    std::memcpy(t.at.pos, e.pos, sizeof(t.at.pos));
    std::memcpy(t.at.rot, e.rot, sizeof(t.at.rot));
    const auto it = std::find_if(g_theirs.begin(), g_theirs.end(), [&](const Theirs& x) { return Same(x, t); });
    if (std::int32_t likes = 0; net::ReadSignLikes(e, &likes)) {
        const auto mine = std::find_if(g_yours.begin(), g_yours.end(), [&](const Yours& x) { return Same(x, t); });
        const bool hosting = session::MyPlayer() == 0;
        Shared* x = it != g_theirs.end() ? static_cast<Shared*>(&*it) : hosting && mine != g_yours.end() ? &*mine : nullptr;
        if (!x || hosting != (e.flag == 3)) return;
        if (hosting) net::AddLikes(&x->likes, likes);
        else x->likes = std::max(x->likes, likes);
        LOG("[signs] the sign at %.1f %.1f: %s %d like(s), %d with everyone's", e.pos[0], e.pos[1],
            hosting ? "a guest's game gave" : "the host says", likes, x->likes);
        return;
    }
    if (e.flag == 0) {
        if (it == g_theirs.end() && g_theirs.size() < kMaxList) g_theirs.push_back(t);
    } else if (it != g_theirs.end()) {
        g_removing.push_back(*it);
        g_theirs.erase(it);
        LOG("[signs] player %d took their sign at %.1f %.1f %.1f away", player, e.pos[0], e.pos[1], e.pos[2]);
    }
}

void Tick(void* local_entity, unsigned long long now) {
    const auto& a = game::Get();
    if (!a.signboard_request || !a.signboard_remove || !a.string_from_chars || !a.string_release) return;
    const auto state = game::ReadGameState();
    if (state.loading) {  // the list is made again for the world that comes
        g_ready_ms = 0, g_first = true;
        if (state.hi & (1ull << 3)) g_title = true;
        return;
    }
    if (!local_entity) return;
    if (!g_ready_ms) g_ready_ms = now;
    if (now - g_ready_ms < 5000) return;

    const bool hosting = session::Active() && session::MyPlayer() == 0;
    // A guest in no host's world: what it places is its own. In a new host's: so is all it placed before.
    const bool shared = hosting || (session::Active() && worldsync::HostWorld());
    if (!shared || worldsync::HostWorlds() != g_worlds) g_yours.clear(), g_first = true;
    g_worlds = worldsync::HostWorlds();

    static std::vector<Sign> look;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_look_seq == g_seen_seq || g_look_ms < g_ready_ms) return;
        g_seen_seq = g_look_seq;
        look.assign(g_look, g_look + g_look_n);
    }
    std::erase_if(g_removing, [&](const Theirs& t) {
        for (const Sign& s : look)
            if (s.others && Same(s, t)) LOG("[signs] taking it away here: %s", CallRemove(s.info) ? "asked" : "FAULTED");
        return true;
    });
    if (!shared) return;
    const auto has = [&](const Sign& t, bool mine) {
        return std::any_of(look.begin(), look.end(), [&](const Sign& s) { return (!mine || s.mine) && Same(s, t); });
    };
    if (g_first) {
        g_before.clear();
        for (Yours& y : g_yours) y.seen = false, y.missing = 0;
        for (Theirs& t : g_theirs) t.tries = 0;
        const auto again = [&](Shared& x) {  // what the host's loaded save has on it counts
            x.likes_counted = false;
            if (hosting) x.likes = 0;
        };
        for (Yours& y : g_yours) again(y);
        for (Theirs& t : g_theirs) again(t);
        if (!hosting)
            for (const Sign& s : look)
                if (s.mine) g_before.push_back(s);
        LOG("[signs] in the world: %zu of yours and others' in the list, %zu of yours stay in your own world, %zu sent before, %zu of theirs",
            look.size(), g_before.size(), g_yours.size(), g_theirs.size());
    }
    for (const Sign& s : look) {
        if (!s.mine) continue;
        const auto same = [&](const Sign& x) { return Same(x, s); };
        if (std::any_of(g_before.begin(), g_before.end(), same) || std::any_of(g_yours.begin(), g_yours.end(), same)) continue;
        Yours y;
        static_cast<Sign&>(y) = s;
        g_yours.push_back(y);
        if (!hosting) worldsync::Ask(net::AskOp::add, {ToEvent(s, false)});
        LOG("[signs] your sign (type %u) at %.1f %.1f %.1f, area %u: goes to the others", s.type, s.at.pos[0], s.at.pos[1],
            s.at.pos[2], s.area);
    }
    // One not seen since a load may be in another area (the list holds one area's) or, from the title, of another save.
    const bool other_save = g_first && g_title;
    std::erase_if(g_yours, [&](Yours& y) {
        if (has(y, true)) {
            y.seen = true, y.missing = 0;
            return false;
        }
        if (!other_save && (!y.seen || ++y.missing < 3)) return false;
        if (!hosting) worldsync::Ask(net::AskOp::remove, {ToEvent(y, true)});
        LOG("[signs] your sign at %.1f %.1f %.1f is gone: the others are told", y.at.pos[0], y.at.pos[1], y.at.pos[2]);
        return true;
    });
    if (other_save && hosting) std::erase_if(g_theirs, [&](const Theirs& t) { return !has(t, false); });
    if (g_first) g_title = false;
    g_first = false;
    for (Theirs& t : g_theirs)
        if (t.tries < 3 && now - t.try_ms > 3000 && !has(t, false)) Make(t, now);
    if (hosting)
        for (Yours& y : g_yours) ShareLikes(y, look, true);
    for (Theirs& t : g_theirs) ShareLikes(t, look, hosting);
    if (!hosting) return;
    std::vector<net::ListItem> items;
    const auto put = [&](Shared& s, int player) {
        if (!s.list_id) s.list_id = worldsync::NewId();
        items.push_back({s.list_id, static_cast<std::uint8_t>(player), {ToEvent(s, false)}});
        if (s.likes) items.back().events.push_back(net::SignLikes(ToEvent(s, false), 2, s.likes));
    };
    for (Yours& y : g_yours) put(y, 0);
    for (Theirs& t : g_theirs) put(t, t.player);
    worldsync::Publish(worldsync::kSigns, items);
}

void Install() {
    void* at = game::Get().signboard_create_batch;
    const bool ok = at && hooks::Create("signboard_create_batch", at, &BatchDetour, &g_batch);
    LOG("[signboard] probe %s: new and removed placed signs are logged (issue #69, log only)",
        ok ? "on" : (at ? "off (the hook failed)" : "off (no address)"));
}

}  // namespace ds2coop::signprobe
