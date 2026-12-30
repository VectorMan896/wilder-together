#include "mod/decoys.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mod/decoy_rules.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::decoys {
namespace {

// The device's component (docs/re/decoy-sync.md): +0x50 the DSThrowable, +0x110 the projection's resource (+0x28 the hologram's
// EntityResource), +0x118 the hologram, +0x1D0 state (2, 3: ending), +0x1D4 why it ends. The throwable: +0x4F8 its projectile's
// parameters (+0x20 u16 id), +0x1C0 / +0x1A0 who threw it. An entity: +0x10 its own
// GUID, +0x98 flags (bit 29: being removed), +0xE8 its place, +0x320 its content id.
template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

using Guid = std::array<std::uint8_t, 16>;

struct Device {
    void* component = nullptr;
    void* vtable = nullptr;
    void* throwable = nullptr;
    void* hologram = nullptr;
    Guid hologram_id{};
    std::uint64_t content = 0;  // the hologram's content id
    unsigned long long since = 0;
    std::uint16_t id = 0;  // 0: not yours (a copy of another player's throw, or the game's)
    std::uint16_t projectile = 0;
    Guid resource{};
    game::WorldTransform at{};
    unsigned long long moved_ms = 0;
    bool rest_logged = false;
};

struct Shown {  // one hologram of another player
    net::Hologram h;
    std::uint32_t first_age = 0;
    unsigned long long known_ms = 0, made_ms = 0, removed_ms = 0;
    void* entity = nullptr;
    Guid entity_id{};
    int makes = 0;  // at most 3: one the game keeps taking away is not made for ever
    bool listed = true, checked = false, asked = false, by_game = false, missing_logged = false;
};
struct Player {
    std::uint16_t area = 0;
    unsigned long long heard_ms = 0;
    std::map<std::uint16_t, Shown> shown;
};

using ProjectFn = void(__fastcall*)(void* component);
ProjectFn g_project = nullptr;
std::mutex g_lock;             // g_started: the hook may run on another thread
std::vector<void*> g_started;  // components that just projected
std::vector<Device> g_devices;
std::map<int, Player> g_players;
std::uint16_t g_next_id = 0;
unsigned long long g_sent_ms = 0, g_last_yours_ms = 0;

void __fastcall ProjectDetour(void* component) {
    g_project(component);
    std::lock_guard<std::mutex> l(g_lock);
    if (g_started.size() < 64) g_started.push_back(component);
}

void* Thrower(const void* throwable) {
    if (char* p = Rd<char*>(throwable, 0x1C0)) return p - 0x20;
    return Rd<void*>(Rd<void*>(throwable, 0x1A0), 0x28);
}

// The object the game has in memory under this GUID, or null.
void* ObjectByGuid(const Guid& guid) {
    if (!game::Get().object_by_guid) return nullptr;
    return reinterpret_cast<void*(__fastcall*)(void*, const void*)>(game::Get().object_by_guid)(nullptr, guid.data());
}

// Still that entity, and not being removed (0x176A40 sets the bit as it takes it out of the world). Not by its content id (+0x320):
// an entity made with CreateEntity has none.
bool Lives(const void* entity, const Guid& id) {
    return entity && game::IsKindOf(entity, ".?AVEntity@@") && Rd<Guid>(entity, 0x10) == id && !(Rd<std::uint64_t>(entity, 0x98) >> 29 & 1);
}

double Apart(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

const char* Kind(std::uint16_t projectile) {
    switch (projectile) {
        case 215: return "plain";
        case 216: return "decoy";
        case 217: return "BT";
        case 218: return "stealth";
    }
    return "other";
}

game::WorldTransform PlaceOf(const net::Hologram& h) {
    game::WorldTransform t{};
    std::copy(h.pos, h.pos + 3, t.pos);
    std::copy(h.rot, h.rot + 9, t.rot);
    return t;
}

void Started(void* component, void* me, unsigned long long now) {
    Device d;
    d.component = component, d.vtable = Rd<void*>(component, 0);
    d.throwable = Rd<void*>(component, 0x50), d.hologram = Rd<void*>(component, 0x118);
    d.hologram_id = Rd<Guid>(d.hologram, 0x10);
    if (!Lives(d.hologram, d.hologram_id)) return LOG("[decoy] a device started and projects nothing (component %p)", component);
    d.content = Rd<std::uint64_t>(d.hologram, 0x320);
    d.since = d.moved_ms = now;
    d.projectile = Rd<std::uint16_t>(Rd<void*>(d.throwable, 0x4F8), 0x20);
    d.at = Rd<game::WorldTransform>(d.hologram, 0xE8);
    void* res = Rd<void*>(Rd<void*>(component, 0x110), 0x28);
    d.resource = Rd<Guid>(res, 0x10);
    void* who = Thrower(d.throwable);
    if (who && who == me) {
        if (!++g_next_id) ++g_next_id;
        d.id = g_next_id;
    }
    LOG("[decoy] %s (%s, projectile %u) projects at %.1f %.1f %.1f, id %u, life %.1f s; its hologram's resource %s by its GUID; content id %s",
        d.id ? "yours" : game::SlotOfBody(who) ? "a partner's copy" : "one not yours", Kind(d.projectile), d.projectile, d.at.pos[0], d.at.pos[1],
        d.at.pos[2], d.id, Rd<float>(d.throwable, 0x440), ObjectByGuid(d.resource) == res ? "is found" : "is NOT found",
        Rd<void*>(d.hologram, 0x190) ? "and an AI entity" : "without an AI entity");
    g_devices.push_back(d);
}

// False once it ended.
bool Follow(Device& d, unsigned long long now) {
    const bool same = Rd<void*>(d.component, 0) == d.vtable && Rd<void*>(d.component, 0x50) == d.throwable &&
                      Rd<void*>(d.component, 0x118) == d.hologram;
    const int state = same ? Rd<std::int32_t>(d.component, 0x1D0) : 3;
    if (state >= 2 || !Lives(d.hologram, d.hologram_id)) {
        const int why = same ? Rd<std::int32_t>(d.component, 0x1D4) : 0;
        LOG("[decoy] %s %s id %u ended after %.1f s: %s", d.id ? "your" : "another's", Kind(d.projectile), d.id, (now - d.since) / 1000.0,
            why == 1 ? "its time was up" : why == 2 ? "a player touched it" : why == 3 ? "it was hit" : "taken away or switched to another picture");
        return false;
    }
    const auto at = Rd<game::WorldTransform>(d.hologram, 0xE8);
    if (Apart(at.pos, d.at.pos) > 0.02) d.moved_ms = now;
    d.at = at;
    if (!d.rest_logged && now - d.moved_ms > 500) {
        d.rest_logged = true;
        LOG("[decoy] %s id %u lies still at %.1f %.1f %.1f, %.1f s after it began", Kind(d.projectile), d.id, at.pos[0], at.pos[1], at.pos[2],
            (d.moved_ms - d.since) / 1000.0);
    }
    return true;
}

void Tell(unsigned long long now) {
    net::Holograms m;
    for (const Device& d : g_devices) {
        if (!d.id || d.resource == Guid{}) continue;
        net::Hologram h;
        h.id = d.id, h.projectile = d.projectile, h.age_ms = static_cast<std::uint32_t>(now - d.since), h.resource = d.resource;
        for (int i = 0; i < 3; ++i) h.pos[i] = static_cast<float>(d.at.pos[i]);
        std::copy(d.at.rot, d.at.rot + 9, h.rot);
        m.list.push_back(h);
    }
    // The newest, if there are more than fit.
    if (m.list.size() > net::kHologramsMax) m.list.erase(m.list.begin(), m.list.end() - net::kHologramsMax);
    if (!m.list.empty()) g_last_yours_ms = now;
    if (!g_last_yours_ms || now - g_last_yours_ms > 2000 || now - g_sent_ms < 100) return;
    g_sent_ms = now;
    m.area = game::CurrentArea();
    session::PublishHolograms(std::move(m));
}

void Hear(int p, net::Holograms got, unsigned long long now) {
    Player& who = g_players[p];
    who.area = got.area, who.heard_ms = now;
    for (auto& [id, s] : who.shown) s.listed = false;
    for (const net::Hologram& h : got.list) {
        auto [it, fresh] = who.shown.try_emplace(h.id);
        Shown& s = it->second;
        if (fresh) {
            s.known_ms = now, s.first_age = h.age_ms;
            LOG("[decoy] player %d's %s hologram %u: told, %.1f s old", p, Kind(h.projectile), h.id, h.age_ms / 1000.0);
        }
        s.h = h, s.listed = true;
    }
}

void Make(int p, Shown& s, unsigned long long now) {
    void* res = ObjectByGuid(s.h.resource);
    if (!res) {
        if (!std::exchange(s.missing_logged, true)) {
            LOG("[decoy] player %d's %s hologram %u: its resource is not in memory here, tried again", p, Kind(s.h.projectile), s.h.id);
            selfcheck::Auto("decoy-shared", false, "player %d's %s hologram is not in this game's memory", p, Kind(s.h.projectile));
        }
        return;
    }
    // The GUID comes from another player: only an entity may be made from it.
    if (!game::IsKindOf(res, ".?AVEntityResource@@")) {
        if (!std::exchange(s.missing_logged, true)) LOG("[decoy] player %d's hologram %u: %s is no entity's resource, not made", p, s.h.id, game::ClassName(res));
        return;
    }
    s.entity = game::CreateEntity(res, PlaceOf(s.h));
    s.entity_id = Rd<Guid>(s.entity, 0x10);
    s.made_ms = now, s.first_age = s.h.age_ms, s.checked = false, ++s.makes;
    LOG("[decoy] player %d's %s hologram %u: %s at %.1f %.1f %.1f", p, Kind(s.h.projectile), s.h.id, s.entity ? "made" : "NOT made", s.h.pos[0],
        s.h.pos[1], s.h.pos[2]);
}

// One hologram of player p. False once there is nothing left of it.
bool Show(int p, const Player& who, Shown& s, const double* me, bool loading, unsigned long long now) {
    if (s.removed_ms) {  // taken away: is it gone?
        const bool there = Lives(s.entity, s.entity_id);
        const unsigned long long took = now - s.removed_ms;
        if (there && took <= 1000) return true;
        const std::uint32_t last = s.h.age_ms;
        const bool ok = !there && SameLife(now - s.made_ms, s.first_age, last);
        LOG("[decoy] player %d's hologram %u: %s after %.1f s here, %.1f s there", p, s.h.id, there ? "STILL THERE" : "gone",
            (now - s.made_ms) / 1000.0, (last - s.first_age) / 1000.0);
        if (!s.listed && now - who.heard_ms < 1000)  // they told of the end (not: they left)
            selfcheck::Auto("decoy-ends", ok, "it stood %.1f s here, %.1f s at the thrower's%s", (now - s.made_ms) / 1000.0,
                            (last - s.first_age) / 1000.0, there ? ", and is still here" : "");
        s.entity = nullptr, s.entity_id = {}, s.removed_ms = 0;
        return s.listed;
    }
    if (s.entity && !Lives(s.entity, s.entity_id)) {
        LOG("[decoy] player %d's hologram %u: the game took it away after %.1f s", p, s.h.id, (now - s.made_ms) / 1000.0);
        if (!loading) selfcheck::Auto("decoy-shared", false, "the game took player %d's %s hologram away here", p, Kind(s.h.projectile));
        s.entity = nullptr, s.entity_id = {};
    }
    const game::WorldTransform at = PlaceOf(s.h);
    Seen seen;
    seen.listed = s.listed, seen.same_area = !loading && who.area == game::CurrentArea();
    seen.silent_ms = now - who.heard_ms, seen.known_ms = now - s.known_ms;
    seen.from_you = me ? Apart(me, at.pos) : 1e9;
    seen.projectile = s.h.projectile, seen.stands = s.entity != nullptr;
    for (const Device& d : g_devices)
        if (!d.id && Apart(d.at.pos, at.pos) < kSamePlace) {
            seen.projected = true;
            if (!std::exchange(s.by_game, true)) {
                LOG("[decoy] player %d's hologram %u: the copied device projects it itself, %.2f m off", p, s.h.id, Apart(d.at.pos, at.pos));
                selfcheck::Auto("decoy-shared", Apart(d.at.pos, at.pos) <= 1, "the copied device projects it, %.2f m from the thrower's",
                                Apart(d.at.pos, at.pos));
            }
        }
    if (!Shows(seen)) {
        if (s.entity) {
            game::RemoveEntity(s.entity, false);
            s.removed_ms = now;
            return true;
        }
        return s.listed && seen.silent_ms <= kSilentMs;
    }
    if (!s.entity) {
        if (s.makes < 3) Make(p, s, now);
        return true;
    }
    const auto here = Rd<game::WorldTransform>(s.entity, 0xE8);
    const double off = Apart(here.pos, at.pos);
    if (!s.checked && now - s.made_ms > 1000) {
        s.checked = true;
        selfcheck::Auto("decoy-shared", off <= 1 && game::EntityVisible(s.entity), "player %d's %s hologram stands %.2f m from the thrower's, %s", p,
                        Kind(s.h.projectile), off, game::EntityVisible(s.entity) ? "visible" : "HIDDEN");
    }
    if (!s.asked && now - s.made_ms > 3000 && seen.from_you < 60) {
        s.asked = true;
        selfcheck::Ask("decoy-shared", "Did you see the hologram %s threw?", session::PlayerName(p).c_str());
    }
    if (off > 0.02) game::PlaceEntity(s.entity, at);
    return true;
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    const bool ok = a.hologram_project && hooks::Create("hologram_project", reinterpret_cast<ProjectFn>(a.hologram_project), &ProjectDetour, &g_project);
    LOG("[decoy] the start of a hologram: %s; objects by GUID: %s", ok ? "hooked" : "NOT hooked", a.object_by_guid ? "found" : "missing");
}

std::vector<Yours> YourHolograms() {
    std::vector<Yours> out;
    for (const Device& d : g_devices)
        if (d.id && d.content && d.content != ~0ull) out.push_back({d.id, d.content, {d.at.pos[0], d.at.pos[1], d.at.pos[2]}});
    return out;
}

void Tick(void* local_entity, unsigned long long now) {
    std::vector<void*> started;
    {
        std::lock_guard<std::mutex> l(g_lock);
        started.swap(g_started);
    }
    for (void* c : started) Started(c, local_entity, now);
    std::erase_if(g_devices, [&](Device& d) { return !Follow(d, now); });

    const bool on = session::Active() && session::PartnerConnected();
    if (on) Tell(now);
    if (!on && g_players.empty()) return;
    const bool loading = !local_entity || game::ReadGameState().loading;
    game::WorldTransform me{};
    const bool placed = !loading && game::GetWorldTransform(local_entity, &me);
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        net::Holograms got;
        if (on && p != session::MyPlayer() && session::TakeHolograms(p, &got)) Hear(p, std::move(got), now);
        const auto it = g_players.find(p);
        if (it == g_players.end()) continue;
        Player& who = it->second;
        if (!on || !session::PlayerConnected(p))
            for (auto& [id, s] : who.shown) s.listed = false;
        std::erase_if(who.shown, [&](auto& e) { return !Show(p, who, e.second, placed ? me.pos : nullptr, loading, now); });
        if (who.shown.empty()) g_players.erase(it);
    }
}

}  // namespace ds2coop::decoys
