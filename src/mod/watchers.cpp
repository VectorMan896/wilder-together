#include "mod/watchers.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "mod/edition.hpp"
#include "mod/enemies.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/watcher_rules.hpp"

namespace ds2coop::watchers {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

constexpr std::size_t kEntityGuid = 0x10, kEntityFlags = 0x98;
constexpr double kTellWithin = 200;  // m
constexpr unsigned long long kTellDeathMs = 30000;

struct Alive {
    Here here;
    void* entity = nullptr;
    unsigned long long first = 0;
    std::uint8_t life = 255;
};
struct Death {
    net::WatcherDeath d;
    unsigned long long ms = 0;
};
std::map<Id, Alive> g_alive;
std::set<Id> g_dead;  // the game's own two lists, floating BTs and hunters, and Watchers without life
std::vector<Death> g_deaths;  // here, to tell
std::vector<Kill> g_kills;    // elsewhere, to do here
struct Player {
    Compare compare;
    std::set<std::uint32_t> events;
};
std::array<Player, session::kMaxPlayers> g_players;
std::uint32_t g_event = std::random_device{}();

std::string Hex(const Id& id) {
    std::string s;
    char b[3];
    for (std::uint8_t x : id) std::snprintf(b, sizeof(b), "%02X", x), s += b;
    return s;
}
const char* Text(net::WatcherKind k) { return k == net::WatcherKind::hunter ? "hunting" : "floating"; }

// The game's BT managers: the living (count, then pointers to records with the entity's id at +8) and the list of the dead, sorted,
// 0x14 bytes each: the entity's GUID and the day it may come back. A BT that starts looks itself up there (0x19CAC00, 0x1B396E0).
struct Pool {
    void* global;
    std::size_t living, dead;
    net::WatcherKind kind;
    const char* component;
};

void ReadPool(const Pool& p, unsigned long long now, std::map<Id, Alive>* alive, std::set<Id>* dead) {
    const void* mgr = Rd<const void*>(p.global, 0);
    if (!mgr) return;
    const int d = std::clamp(Rd<int>(mgr, p.dead), 0, 4096);
    std::vector<std::uint8_t> raw(std::size_t(d) * 0x14);
    if (d && game::ReadMemory(Rd<const void*>(mgr, p.dead + 8), raw.data(), raw.size()))
        for (int i = 0; i < d; ++i) {
            Id id;
            std::memcpy(id.data(), &raw[std::size_t(i) * 0x14], 16);
            dead->insert(id);
        }
    const int n = std::clamp(Rd<int>(mgr, p.living), 0, 512);
    const char* records = Rd<const char*>(mgr, p.living + 8);
    for (int i = 0; records && i < n; ++i) {
        const auto cid = Rd<std::uint64_t>(Rd<const void*>(records, std::size_t(i) * 8), 8);
        void* e = cid && cid != ~0ull ? game::EntityFromId(cid) : nullptr;
        if (!e || !game::FindComponent(e, p.component)) continue;
        Alive a;
        a.entity = e, a.here.id = Rd<Id>(e, kEntityGuid), a.here.kind = p.kind;
        const float life = enemies::BtLife(e);
        a.life = life < 0 ? 255 : static_cast<std::uint8_t>(std::min(life, 1.f) * 100);
        if (life > 0 && !a.life) a.life = 1;
        if (!a.life) dead->insert(a.here.id);  // it falls now; the game's list has it a little later
        game::WorldTransform t{};
        // Bit 8: it started as one that is dead already.
        if (a.here.id == Id{} || !a.life || Rd<std::uint64_t>(e, kEntityFlags) >> 8 & 1 || !game::GetWorldTransform(e, &t)) continue;
        std::copy_n(t.pos, 3, a.here.pos);
        const auto was = g_alive.find(a.here.id);
        a.first = was == g_alive.end() ? now : was->second.first;
        if (was == g_alive.end())
            LOG("[watcher] a %s Watcher %s at %.1f %.1f %.1f, life %u %%, content id %016llX", Text(p.kind), Hex(a.here.id).c_str(), t.pos[0],
                t.pos[1], t.pos[2], a.life, cid);
        alive->insert_or_assign(a.here.id, a);
    }
}

// The hunters that come out of the tar to grab you are in your game only: the others see you caught, no tar, no hunters (the owner,
// 2026-12-30). What there is to share: each one's coming and going, with its model and place.
void LogHunters(const double* me) {
    static std::map<std::uint64_t, std::string> s_here;
    const void* mgr = Rd<const void*>(game::Get().hunter_manager, 0);
    const int n = mgr ? std::clamp(Rd<int>(mgr, 0x18), 0, 512) : 0;
    const char* records = Rd<const char*>(mgr, 0x20);
    std::map<std::uint64_t, std::string> here;
    for (int i = 0; records && i < n; ++i) {
        const auto cid = Rd<std::uint64_t>(Rd<const void*>(records, std::size_t(i) * 8), 8);
        void* e = cid && cid != ~0ull ? game::EntityFromId(cid) : nullptr;
        game::WorldTransform t{};
        if (!e || !game::GetWorldTransform(e, &t)) continue;
        std::string& text = here[cid];
        text = Hex(Rd<Id>(Rd<void*>(Rd<void*>(e, 0x68), 0), 0x10));  // its resource
        if (s_here.contains(cid)) continue;
        std::string parts;
        const auto count = Rd<std::uint32_t>(e, 0xA0);
        for (std::uint32_t c = 0; c < count && c < 256; ++c)
            if (const std::string name = game::ClassName(Rd<void*>(Rd<const char*>(e, 0xA8), std::size_t(c) * 8)); name.find("DSHunter") != std::string::npos) parts += " " + name;
        LOG("[hunter] %016llX %s came, %.1f m from you at %.1f %.1f %.1f, facing %.2f %.2f, %d in this world, parts%s", cid, text.c_str(),
            std::hypot(t.pos[0] - me[0], t.pos[1] - me[1], t.pos[2] - me[2]), t.pos[0], t.pos[1], t.pos[2], t.rot[1], t.rot[4], n, parts.c_str());
    }
    for (const auto& [cid, text] : s_here)
        if (!here.contains(cid)) LOG("[hunter] %016llX %s is gone, %zu left", cid, text.c_str(), here.size());
    s_here = std::move(here);
}

bool ToldDead(const Id& id) {
    return std::any_of(g_kills.begin(), g_kills.end(), [&](const Kill& k) { return k.id == id; });
}

void ReadWorld(unsigned long long now) {
    const Pool pools[] = {
        {game::Get().gazer_manager, 0x20, 0x70, net::WatcherKind::floating, "DSGazerWatcherComponent"},
        {game::Get().hunter_manager, 0x18, 0x38, net::WatcherKind::hunter, "DSHunterWatcherComponent"},
    };
    std::map<Id, Alive> alive;
    std::set<Id> dead;
    for (const Pool& p : pools)
        if (p.global) ReadPool(p, now, &alive, &dead);
    for (const auto& [id, was] : g_alive) {
        if (alive.contains(id)) continue;
        const bool died = dead.contains(id) && !g_dead.contains(id);
        LOG("[watcher] the %s Watcher %s %s", Text(was.here.kind), Hex(id).c_str(), died ? "died" : "is gone, not dead");
        if (died && !ToldDead(id)) g_deaths.push_back({{id, was.here.kind, ++g_event}, now});
    }
    g_alive = std::move(alive), g_dead = std::move(dead);
}

bool Stands(const Id& id) {
    return g_alive.contains(id);
}

void Tell(const double* me, unsigned long long now) {
    std::erase_if(g_deaths, [&](const Death& d) { return now - d.ms > kTellDeathMs; });
    net::Watchers m;
    m.area = game::CurrentArea();
    std::vector<std::pair<double, net::Watcher>> near_me;
    for (const auto& [id, a] : g_alive) {
        const double d = std::hypot(a.here.pos[0] - me[0], a.here.pos[1] - me[1], a.here.pos[2] - me[2]);
        if (d > kTellWithin) continue;
        net::Watcher w;
        w.id = id, w.kind = a.here.kind, w.life = a.life;
        w.seen_s = static_cast<std::uint16_t>(std::min<unsigned long long>((now - a.first) / 1000, 65535));
        for (int i = 0; i < 3; ++i) w.pos[i] = static_cast<float>(a.here.pos[i]);
        near_me.push_back({d, w});
    }
    std::sort(near_me.begin(), near_me.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [d, w] : near_me)
        if (m.alive.size() < net::kWatchersMax) m.alive.push_back(w);
    for (auto it = g_deaths.rbegin(); it != g_deaths.rend() && m.died.size() < net::kWatcherDeathsMax; ++it) m.died.push_back(it->d);
    if (!m.alive.empty() || !m.died.empty()) session::PublishWatchers(std::move(m));
}

void Hear(int p, const net::Watchers& got, const double* me, unsigned long long now, bool settled) {
    if (got.area != game::CurrentArea()) return;
    Player& who = g_players[p];
    for (const net::WatcherDeath& d : got.died) {
        if (!who.events.insert(d.event).second || ToldDead(d.id) || g_kills.size() >= 64) continue;
        Kill k;
        k.id = d.id, k.kind = d.kind, k.player = p, k.since = now;
        LOG("[watcher] the %s Watcher %s died in player %d's world; here it %s", Text(d.kind), Hex(d.id).c_str(), p,
            Stands(d.id) ? "stands" : g_dead.contains(d.id) ? "is dead too" : "is not loaded");
        // Dead here a moment earlier or by the BT kills of enemies.cpp in the same second: it stood until then.
        k.stood = Stands(d.id);
        g_kills.push_back(k);
    }
    if (!settled) return;
    std::vector<Here> mine;
    for (const auto& [id, a] : g_alive) mine.push_back(a.here);
    const Compare::Result r = who.compare.Look(got.alive, mine, me, now, [](const Id& id) { return g_dead.contains(id); });
    if (!r.Decided()) return;
    if (r.Ok()) {
        selfcheck::Auto("watchers-match", true, "%d of player %d's Watchers near you are here by the same id, at most %.0f m apart; %d more are dead here", r.same,
                        p, r.worst, r.dead);
    } else if (r.nearest >= 0) {
        selfcheck::Auto("watchers-match", false, "%d of player %d's Watchers near you are not here by their id, %d are; the nearest of that kind here is %.0f m off",
                        r.missing, p, r.same, r.nearest);
    } else {
        selfcheck::Auto("watchers-match", false, "%d of player %d's Watchers near you are not here by their id, %d are; none of that kind is here", r.missing, p,
                        r.same);
    }
}

void DoKills(bool may, unsigned long long now) {
    std::erase_if(g_kills, [&](Kill& k) {
        if (!session::PlayerConnected(k.player)) return true;
        const bool stands = Stands(k.id);
        k.stood |= stands;
        switch (WhatNext(k, stands, g_dead.contains(k.id), may, now)) {
            case Next::wait: return false;
            case Next::forget: return now - k.since > kTellDeathMs;  // not before the other stops telling
            case Next::hit: {
                k.given = now;
                const bool given = enemies::GiveBtDeadlyHit(g_alive[k.id].entity);
                LOG("[watcher] %s: the deadly hit %s", Hex(k.id).c_str(), given ? "is given" : "FAILED");
                return false;
            }
            case Next::gone:
                selfcheck::Auto("watcher-killed", true, "the %s Watcher that died in player %d's world is gone here too", Text(k.kind), k.player);
                selfcheck::Ask("watcher-killed", "Did a Watcher just go away in your game too, as %s killed it?", session::PlayerName(k.player).c_str());
                k.stood = false;  // said; kept until the other stops telling
                return false;
            case Next::stays:
                selfcheck::Auto("watcher-killed", false, "the %s Watcher that died in player %d's world still stands here, 5 s after the hit", Text(k.kind),
                                k.player);
                return true;
        }
        return true;
    });
}

}  // namespace

void Tick(void* local_entity, unsigned long long now) {
    static unsigned long long s_read = 0, s_told = 0, s_settled = 0;
    if (now - s_read < 250) return;
    s_read = now;
    const game::GameState gs = game::ReadGameState();
    game::WorldTransform me{};
    if (!local_entity || gs.loading || !game::GetWorldTransform(local_entity, &me)) {  // another world may come: what died is not known
        g_alive.clear(), g_dead.clear(), g_deaths.clear();
        s_settled = 0;
        return;
    }
    if (!s_settled) s_settled = now;
    ReadWorld(now);
    if constexpr (kDevTools) LogHunters(me.pos);
    const bool on = session::Active() && session::PartnerConnected();
    if (!on) {
        g_kills.clear(), g_deaths.clear(), g_players = {};
        return;
    }
    const bool out = !game::PrivateRoom(gs);
    if (out && now - s_told >= 500) s_told = now, Tell(me.pos, now);
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        net::Watchers got;
        if (p != session::MyPlayer() && session::TakeWatchers(p, &got)) Hear(p, got, me.pos, now, out && now - s_settled > 15000);
    }
    DoKills(out && !gs.cutscene, now);
}

}  // namespace ds2coop::watchers
