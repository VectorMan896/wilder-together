#include "mod/places.hpp"

#include <windows.h>
#include <nmmintrin.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/featureprobe.hpp"
#include "mod/log.hpp"
#include "mod/outfit.hpp"
#include "mod/place_rules.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"

namespace ds2coop::places {
namespace {

template <class T>
T Rd(const void* p, std::size_t at) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + at, &v, sizeof(v));
    return v;
}
double Metres(const double (&a)[3], const double (&b)[3]) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
std::string Name(int player) { return session::DisplayName(player); }
std::string Text(const Key& k) {
    char b[40];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", k[i]);
    return b;
}
// A guest speaks of the host's world only.
bool Shared() { return session::Active() && session::PartnerConnected() && (session::MyPlayer() == 0 || (session::MyPlayer() > 0 && visit::Here())); }

// ---- the game's boring points ----
// The manager: +0 count and +8 list of DSBoringPointLocator*, +0x10 the hash set of those dug (entries, +8 count, +0xC room; an entry is
// 0x14: hash, GUID), which the game saves. A locator: +0x10 GUID, +0x20 place, +0x80 count and +0x88 list of what is found there, +0x95 open
// from the start, +0x1C0 count and +0x1C8 the GUIDs of what covers it.
char* Manager() { return Rd<char*>(game::Get().boring_points_global, 0); }

struct Point {
    void* at = nullptr;
    Key id{};
    double pos[3] = {};
    bool open = false;
};
std::vector<Point> Points(const char* mgr) {
    std::vector<Point> v;
    const auto n = std::clamp(Rd<std::int32_t>(mgr, 0), 0, 256);
    const auto* list = Rd<const char*>(mgr, 8);
    for (std::int32_t i = 0; list && i < n; ++i) {
        Point p;
        p.at = Rd<void*>(list, i * 8);
        if (!p.at) continue;
        p.id = Rd<Key>(p.at, 0x10), p.open = Rd<std::uint8_t>(p.at, 0x95) != 0;
        for (int k = 0; k < 3; ++k) p.pos[k] = Rd<double>(p.at, 0x20 + 8 * k);
        v.push_back(p);
    }
    return v;
}
std::set<Key> ReadDug(const char* mgr) {
    std::set<Key> dug;
    const auto* entries = Rd<const char*>(mgr, 0x10);
    const auto room = std::clamp(Rd<std::int32_t>(mgr, 0x1C), 0, 4096);
    for (std::int32_t i = 0; entries && Rd<std::int32_t>(mgr, 0x18) > 0 && i < room; ++i)
        if (Rd<std::uint32_t>(entries, i * 0x14)) dug.insert(Rd<Key>(entries, i * 0x14 + 4));
    return dug;
}

// What the game does when a machine stands on a point (0x130CC20), without the machine: the point's fact, the set, and the cover away (as after
// a load, 0x124F150). Cargo found there is left to who dug: it is one piece in the world.
bool CallDig(char* mgr, void* point, void* const* finds, int n, std::uint32_t hash) {
    __try {
        for (int i = 0; i < n; ++i)
            (*reinterpret_cast<void(__fastcall***)(void*, void*, const void*)>(finds[i]))[4](finds[i], point, static_cast<char*>(point) + 0x20);
        reinterpret_cast<void*(__fastcall*)(void*, std::uint32_t, const void*)>(game::Get().guid_set_add)(mgr + 0x10, hash, static_cast<char*>(point) + 0x10);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(game::Get().boring_point_cover)(mgr, point, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
std::uint32_t Hash(const Key& k) {  // the game's: crc32c of the two halves, the top bit set
    std::uint64_t half[2];
    std::memcpy(half, k.data(), 16);
    return static_cast<std::uint32_t>(_mm_crc32_u64(static_cast<std::uint32_t>(_mm_crc32_u64(0, half[0])), half[1])) | 0x80000000u;
}

// ---- the springs that stand in this world ----
struct Pool {
    void* entity = nullptr;
    Ms since = 0;
};
std::vector<Pool> g_pools;
bool IsPool(void* e) {
    return game::FindComponent(e, "DSConstructionCustomizeHotSpringComponent") || game::FindComponent(e, "DSConstructionHotSpringObjectComponent");
}
// The nearest within 40 m: metres, or -1. `since`: when the game built it.
double NearestPool(const double (&pos)[3], Ms* since = nullptr) {
    double best = -1;
    std::erase_if(g_pools, [](const Pool& p) { return !game::IsKindOf(p.entity, ".?AVEntity@@") || !IsPool(p.entity); });
    for (const Pool& p : g_pools) {
        game::WorldTransform t{};
        if (!game::GetWorldTransform(p.entity, &t)) continue;
        const double d = Metres(t.pos, pos);
        if (d > 40 || (best >= 0 && d >= best)) continue;
        best = d;
        if (since) *since = p.since;
    }
    return best;
}

Dug g_dug;
std::map<Key, int> g_told;  // dug by others: by whom
std::set<Key> g_refused;    // told, and not to be done here: said once
struct Judge {
    Point point;
    int by = -1;  // -1: you
    Ms told = 0, near_since = 0;
};
std::vector<Judge> g_judge;
bool g_off = false;

void DoTold(char* mgr, const std::vector<Point>& points, std::set<Key>* dug, Ms now) {
    for (const auto& [id, by] : g_told) {
        if (g_off || dug->contains(id) || g_refused.contains(id)) continue;
        const auto p = std::find_if(points.begin(), points.end(), [&](const Point& q) { return q.id == id; });
        if (p == points.end() || p->open) {
            g_refused.insert(id);
            LOG("[spring] %s's spring %s: %s", Name(by).c_str(), Text(id).c_str(), p == points.end() ? "no such place in this game" : "open here from the start");
            continue;
        }
        void* finds[8];
        int n = 0, cargo = 0;
        const auto* list = Rd<const char*>(p->at, 0x88);
        for (std::int32_t i = 0, all = std::clamp(Rd<std::int32_t>(p->at, 0x80), 0, 8); list && i < all; ++i) {
            void* f = Rd<void*>(list, i * 8);
            if (f && game::IsClass(f, "DSBoringPointContentFact")) finds[n++] = f;
            else ++cargo;
        }
        const bool ok = CallDig(mgr, p->at, finds, n, Hash(id));
        *dug = ReadDug(mgr);
        if (!ok || !dug->contains(id)) {
            g_off = true;
            LOG("[spring] %s's spring %s could not be opened here (%s): no more in this run", Name(by).c_str(), Text(id).c_str(), ok ? "not in the game's list after it" : "a fault");
            return;
        }
        LOG("[spring] %s's spring %s opened here at %.1f %.1f %.1f: %d fact(s), %d other find(s) left to them", Name(by).c_str(), Text(id).c_str(), p->pos[0], p->pos[1], p->pos[2], n, cargo);
        g_dug.Know(id);
        g_judge.push_back({*p, by, now});
    }
}

void Springs(const double (&me)[3], Ms now) {
    static Ms s_next = 0, s_tell = 0;
    static std::uint32_t s_world = 0;
    if (now < s_next || !game::Get().guid_set_add || !game::Get().boring_point_cover) return;
    s_next = now + 1000;
    char* mgr = Manager();
    if (!mgr) return;
    const auto points = Points(mgr);
    if (points.empty()) return;
    auto dug = ReadDug(mgr);
    const std::uint32_t world = session::World();
    const std::set<Key> fresh = g_dug.Look(world, dug);
    static bool s_said = false;
    if (!s_said || world != s_world) {
        s_said = true, s_world = world, g_judge.clear(), g_refused.clear(), g_told.clear();  // the host tells again
        LOG("[spring] this world has %zu places to dig, %zu dug", points.size(), dug.size());
        for (const Point& p : points)
            LOG("[spring]   %s at %.0f %.0f %.0f: %s", Text(p.id).c_str(), p.pos[0], p.pos[1], p.pos[2], p.open ? "open from the start" : dug.contains(p.id) ? "dug" : "not dug");
    }
    const bool shared = Shared();
    for (const Point& p : points)
        if (fresh.contains(p.id)) {
            LOG("[spring] you dug %s at %.1f %.1f %.1f%s", Text(p.id).c_str(), p.pos[0], p.pos[1], p.pos[2], shared ? ": the others are told" : "");
            if (shared) session::QueueEvent(ToEvent(Step::dug, p.pos, p.id));
            g_judge.push_back({p, -1, now});
        }
    if (!shared) g_told.clear(), g_refused.clear();
    else DoTold(mgr, points, &dug, now);
    // The host says all of them now and then, for who joined later or was loading.
    if (shared && session::MyPlayer() == 0 && now >= s_tell) {
        s_tell = now + 60000;
        for (const Point& p : points)
            if (dug.contains(p.id)) session::QueueEvent(ToEvent(Step::dug, p.pos, p.id));
    }
    // Does the game make the spring? Seen only from close by. Where you dug it yourself this shows whether it can be told this way at all.
    std::erase_if(g_judge, [&](Judge& j) {
        if (Metres(j.point.pos, me) > 60) return j.near_since = 0, false;
        if (!j.near_since) j.near_since = now;
        if (now - j.near_since < (j.by < 0 ? 60000u : 20000u)) return false;
        Ms since = 0;
        const double d = NearestPool(j.point.pos, &since);
        if (j.by < 0) {
            LOG("[spring] the spring you dug: %s", d < 0 ? "none of the game's spring objects within 40 m of it" : "it stands there");
        } else if (d >= 0 && since < j.told) {
            LOG("[spring] %s's spring stood here before they told of it", Name(j.by).c_str());
        } else {
            selfcheck::Auto("spring-shared", d >= 0, "%s's spring %s: %s", Name(j.by).c_str(), Text(j.point.id).c_str(), d >= 0 ? "the game has made it here too" : "the game has made none within 40 m");
            if (d >= 0) selfcheck::Ask("spring-shared", "%s dug a hot spring near you. Is it there, open and with water in it?", Name(j.by).c_str());
        }
        return true;
    });
}

// ---- the bath ----
constexpr std::uint64_t kOnsen = 1ull << 27;
constexpr std::uint8_t kNaked = 5;
bool g_bath = false;  // yours

struct Theirs {
    bool on = false, seen = false, checked = true;
    Ms at = 0;  // of the last change; put off while you cannot see
    int storm = -1;
    Ms storm_ms = 0;
    StormCheck check;
};
Theirs g_theirs[session::kMaxPlayers];

void YourBath(void* entity, const game::GameState& world, const double (&me)[3], Ms now) {
    static Ms s_began = 0;
    static std::string s_was;
    const bool on = entity && world.known && !world.loading && (world.lo & kOnsen);
    if (on != g_bath) {
        g_bath = on;
        if (on) s_began = now, s_was.clear();
        LOG("[bath] you %s at %.1f %.1f %.1f, %.1f m from the nearest spring%s", on ? "get in" : "are out", me[0], me[1], me[2], NearestPool(me),
            on ? "" : world.loading ? " (a load)" : "");
        if (Shared()) session::QueueEvent(ToEvent(on ? Step::bathes : Step::dressed, me));
    }
    if (!on) return;
    game::Look look;
    const bool have = game::ReadLook(entity, &look);
    std::uint32_t shown = 0;
    game::EquipmentShown(entity, &shown);
    void* parent = Rd<void*>(entity, 0x80);
    char b[160];
    std::snprintf(b, sizeof(b), "suit %d, scene %d, equipment shown %X, on %s, state bits %llX %llX", have ? look.suit : -1, world.cutscene, shown, parent ? game::ClassName(parent) : "nothing",
                  static_cast<unsigned long long>(world.lo), static_cast<unsigned long long>(world.hi));
    static int s_lines = 0;
    if (s_was != b && s_lines < 300) ++s_lines, s_was = b, LOG("[bath] +%.1f s: %s; at %.2f %.2f %.2f", (now - s_began) / 1000.0, b, me[0], me[1], me[2]);
}

void TheirBaths(const double (&me)[3], bool free, Ms now) {
    const int my = session::MyPlayer();
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        Theirs& t = g_theirs[p];
        if (p == my || my < 0 || !session::PlayerConnected(p)) { t = {}; continue; }
        const session::PartyPeer peer = session::ReadParty(p);
        const bool fresh = peer.pose_ms && now < peer.pose_ms + 1500 && (peer.pose.flags & net::Pose::kHasEntity);
        const double d = fresh ? Metres(peer.pose.pos, me) : -1;
        const int storm = featureprobe::Sandstorm();
        if (storm >= 0 && t.storm >= 0 && now < t.storm_ms + 50000)
            if (const auto same = t.check.Look(storm == 1, t.storm == 1, d, now))
                selfcheck::Auto("sandstorm-same", *same, "%s %.0f m from you: %s, for 30 s", Name(p).c_str(), d,
                                *same ? "both of you in the sandstorm" : storm ? "you are in a sandstorm and they are not" : "they are in a sandstorm and you are not");
        if (t.checked) continue;
        const bool scene = (peer.pose.flags & net::Pose::kInCutscene) != 0;
        if (!free || !fresh || scene) { t.at = now; continue; }
        if (now - t.at < (t.on ? 6000u : 8000u)) continue;
        t.checked = true;
        const puppet::Dress dress = puppet::DressOf(bodies::SlotOfPlayer(p + 1, my + 1));
        if (d > 60 || !dress.body) {
            LOG("[bath] %s %s %.0f m from you: not looked at", Name(p).c_str(), t.on ? "bathes" : "is out again", d);
            continue;
        }
        LOG("[bath] %s's body here: suit %d (theirs %d), %d piece(s) of gear drawn, %d held hidden, %.1f m from where they are", Name(p).c_str(), dress.suit, dress.told, dress.drawn, dress.hidden, dress.apart);
        if (t.on) {
            t.seen = true;
            selfcheck::Auto("bath-seen", dress.shown && dress.suit == dress.told && dress.drawn == 0, "%s bathes: their body is %s, suit %d (theirs %d), %d piece(s) of gear drawn", Name(p).c_str(),
                            dress.shown ? "shown" : "hidden", dress.suit, dress.told, dress.drawn);
            if (dress.shown) selfcheck::Ask("bath-seen", "%s is in a hot spring near you. Do they sit in the water, with nothing hanging in the air?", Name(p).c_str());
            if (g_bath) selfcheck::Auto("bath-two", d < 15, "you and %s bathe at the same time, %.1f m apart", Name(p).c_str(), d);
        } else if (t.seen) {
            t.seen = false;
            selfcheck::Auto("bath-back", dress.shown && dress.suit == dress.told && dress.suit != kNaked && dress.hidden == 0, "%s is out of the water: their body is %s, suit %d (theirs %d), %d piece(s) of gear still held hidden",
                            Name(p).c_str(), dress.shown ? "shown" : "hidden", dress.suit, dress.told, dress.hidden);
        }
    }
}

void TellStorm(const double (&me)[3], Ms now) {
    static int s_told = -1;
    static Ms s_ms = 0;
    const int storm = featureprobe::Sandstorm();
    if (storm < 0 || !session::PartnerConnected() || (storm == s_told && now < s_ms + 20000)) return;
    s_told = storm, s_ms = now;
    session::QueueEvent(ToEvent(Step::storm, me, {}, storm == 1));
}

}  // namespace

void NoteEntity(void* entity) {
    if (!IsPool(entity) || g_pools.size() >= 256) return;
    std::erase_if(g_pools, [&](const Pool& p) { return p.entity == entity; });
    g_pools.push_back({entity, GetTickCount64()});
}

bool Bathing(int player) { return player >= 0 && player < session::kMaxPlayers && g_theirs[player].on; }

void Apply(int player, const net::WorldEvent& e, unsigned long long now) {
    const auto step = Read(e);
    if (!step || player < 0 || player >= session::kMaxPlayers || player == session::MyPlayer()) return;
    Theirs& t = g_theirs[player];
    switch (*step) {
        case Step::dug:
            if (Shared() && g_told.size() < 256 && g_told.emplace(e.guid, player).second)
                LOG("[spring] %s has the spring %s at %.0f %.0f %.0f", Name(player).c_str(), Text(e.guid).c_str(), e.pos[0], e.pos[1], e.pos[2]);
            break;
        case Step::bathes:
        case Step::dressed:
            if (const bool on = *step == Step::bathes; on != t.on) {
                t.on = on, t.at = now, t.checked = false;
                LOG("[bath] %s %s at %.1f %.1f %.1f", Name(player).c_str(), on ? "gets in" : "is out", e.pos[0], e.pos[1], e.pos[2]);
            }
            break;
        case Step::storm:
            if (t.storm != e.state[0]) LOG("[sandstorm] %s is %s a sandstorm at %.0f %.0f %.0f", Name(player).c_str(), e.state[0] ? "in" : "not in", e.pos[0], e.pos[1], e.pos[2]);
            t.storm = e.state[0], t.storm_ms = now;
            break;
    }
}

void Tick(void* entity, const game::GameState& world, unsigned long long now) {
    static bool s_loading = false;
    static std::uint32_t s_host_world = 0;
    if (world.loading && !s_loading) g_pools.clear();  // the load frees them
    s_loading = world.loading;
    if (const auto w = session::HostWorld(); w != s_host_world) s_host_world = w, g_told.clear();  // what was dug in the world before
    game::WorldTransform me{};
    const bool have = entity && game::GetWorldTransform(entity, &me);
    YourBath(have ? entity : nullptr, world, me.pos, now);
    if (!have || !world.known || world.loading) return TheirBaths(me.pos, false, now);
    Springs(me.pos, now);
    TellStorm(me.pos, now);
    TheirBaths(me.pos, !world.cutscene, now);
}

}  // namespace ds2coop::places
