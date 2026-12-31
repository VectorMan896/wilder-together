#include "mod/creatures.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/creature_rules.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/swarmtargets.hpp"
#include "net/creatures.hpp"

namespace ds2coop::creatures {
namespace {
using Time = unsigned long long;
using Guid = std::array<std::uint8_t, 16>;

template <class T>
T Rd(const void* p, std::size_t at) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + at, &v, sizeof(v));
    return v;
}

// +0xF0 of a DSPlayerChiralCreatureComponent, in the order its init (0xF9D630) makes the states. "none" does nothing at all.
constexpr const char* kStates[] = {"none", "idle", "follows", "sticks to the camera", "sticks to you", "climbs up you",
                                   "clings to you", "on your head", "on your face", "shaken off"};
constexpr std::uint8_t kNone = 0, kCamera = 3, kFace = 8;
constexpr const char* kKinds[] = {"?", "rat", "spider"};
constexpr std::uint32_t kHeadHelper = 0x1E;  // what the game hangs one on for the head and the face (0xFA0820, 0xFA07A0)
constexpr const char* kComponent = "DSPlayerChiralCreatureComponent";

// The game's own list of what is on you (0xF9F660): +0 its config, +0x2D0 the entities, +0x310 how many.
const char* List() {
    const char* code = static_cast<const char*>(game::Get().player_creatures);
    std::int32_t rel = 0;
    const char* list = nullptr;
    if (!code || !game::ReadMemory(code + 17, &rel, sizeof(rel)) || !game::ReadMemory(code + 21 + rel, &list, sizeof(list))) return nullptr;
    return list;
}
// DSPlayerChiralCreatureConfig: +0x20 the rat's EntityResource, +0x28 the spider's, matrices on the head's helper: +0xB0 on the head,
// +0xF0 on the face. The game takes it from its own settings, so every game has it.
const char* Config() {
    const char* c = Rd<const char*>(List(), 0);
    return c && game::IsKindOf(c, ".?AVDSPlayerChiralCreatureConfig@@") ? c : nullptr;
}
void* ResourceOf(std::uint8_t kind) {  // only these two are ever made, whatever another player says
    void* r = kind == 1 || kind == 2 ? Rd<void*>(Config(), kind == 1 ? 0x20 : 0x28) : nullptr;
    return r && game::IsKindOf(r, ".?AVEntityResource@@") ? r : nullptr;
}
std::uint8_t KindOf(const void* e) {
    void* res = Rd<void*>(Rd<void*>(Rd<void*>(e, 0x68), 0), 0x20);
    for (const std::uint8_t k : {std::uint8_t{1}, std::uint8_t{2}})
        if (res && res == ResourceOf(k)) return k;
    return 0;
}

// Still that entity, and not being removed (as decoys.cpp).
bool Lives(const void* e, const Guid& id) {
    return e && game::IsKindOf(e, ".?AVEntity@@") && Rd<Guid>(e, 0x10) == id && !(Rd<std::uint64_t>(e, 0x98) >> 29 & 1);
}

// Where `e` is from the player or body `who`, along their axes.
bool From(void* who, void* e, float out[3]) {
    game::WorldTransform w{}, t{};
    if (!game::GetWorldTransform(who, &w) || !game::GetWorldTransform(e, &t)) return false;
    for (int k = 0; k < 3; ++k) {
        double v = 0;
        for (int i = 0; i < 3; ++i) v += (t.pos[i] - w.pos[i]) * w.rot[k * 3 + i];
        out[k] = static_cast<float>(v);
    }
    return true;
}

// --- Yours ---

struct OnYou {
    std::uint16_t id = 0;
    std::uint8_t state = 0;
};
std::map<void*, OnYou> g_on_you;
std::vector<net::Creature> g_yours;  // as told

void SetPlace(net::Creature* c, const float m[16]) {
    for (int r = 0; r < 3; ++r) std::memcpy(c->rot + r * 3, m + r * 4, 12);
    std::memcpy(c->pos, m + 12, 12);
}

// The GUID of helper `what` of the player's skeleton, from the list in the player's state component's resource (0xF9E03D).
Guid HelperOf(const void* player, std::uint32_t what) {
    const void* res = Rd<void*>(Rd<void*>(player, 0x56C8), 0x30);
    const char* at = Rd<const char*>(res, 0x38);
    const int n = std::clamp(Rd<std::int32_t>(res, 0x30), 0, 256);
    for (int i = 0; at && i < n; ++i, at += 0x14)
        if (Rd<std::uint32_t>(at, 0x10) == what) return Rd<Guid>(at, 0);
    return {};
}

// How it hangs on you. False while it hangs on nothing: on its way to you, or shaken off.
bool Describe(void* player, void* e, const OnYou& on, int on_camera, net::Creature* c) {
    c->id = on.id, c->state = on.state, c->kind = KindOf(e), c->size = Rd<float>(Rd<void*>(e, 0xC8), 0xA4);
    float m[16];
    if (on.state == kCamera) {
        // Only you see it on your camera. For the others it is where the game puts one on the face, a second one on the head.
        const char* config = Config();
        c->helper = HelperOf(player, kHeadHelper);
        if (on_camera > 1 || c->helper == Guid{} || !config || !game::ReadMemory(config + (on_camera ? 0xB0 : 0xF0), m, sizeof(m))) return false;
    } else {
        void* mover = Rd<void*>(e, 0xC0);
        const char* cls = mover ? game::ClassName(mover) : nullptr;
        if (Rd<void*>(e, 0x80) != player || !cls || !game::ReadMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m))) return false;
        if (std::strstr(cls, "AttachToHelperMover")) c->helper = Rd<Guid>(mover, 0xD0);
        else if (!std::strstr(cls, "AttachToEntityMover")) return false;
        if (!From(player, e, c->at)) return false;
    }
    SetPlace(c, m);
    return net::Sound(*c);
}

void Yours(void* player, Time now) {
    static Time s_ms = 0, s_sent = 0, s_last = 0;
    static int s_logs = 0;
    static std::uint16_t s_id = 0;
    if (now - s_ms < 100) return;
    s_ms = now;
    const char* list = List();
    const int count = Rd<std::int32_t>(list, 0x310);
    std::map<void*, OnYou> on;
    std::vector<net::Creature> tell;
    int on_camera = 0;
    for (int i = 0; player && count <= 8 && i < count; ++i) {
        void* e = Rd<void*>(list, 0x2D0 + i * 8);
        const char* comp = e ? static_cast<const char*>(game::FindComponent(e, kComponent)) : nullptr;
        if (!comp) continue;
        const auto state = Rd<std::uint8_t>(comp, 0xF0);
        if (state >= std::size(kStates)) continue;
        const auto was = g_on_you.find(e);
        if (was == g_on_you.end() && !++s_id) ++s_id;
        OnYou& o = on[e] = {was == g_on_you.end() ? s_id : was->second.id, state};
        net::Creature c;
        const bool told = Describe(player, e, o, on_camera, &c);
        on_camera += state == kCamera;
        if (told) tell.push_back(c);
        if ((was == g_on_you.end() || was->second.state != state) && s_logs++ < 400)
            LOG("[creature] %p on you: %s -> %s (%d in all), a %s, size %.2f, %s", e, was == g_on_you.end() ? "new" : kStates[was->second.state],
                kStates[state], count, kKinds[c.kind], c.size, told ? "told to the others" : "not told: it hangs on nothing they see");
    }
    for (const auto& [e, o] : g_on_you)
        if (!on.contains(e) && s_logs++ < 400) LOG("[creature] %p on you: %s -> gone (%d left)", e, kStates[o.state], count);
    g_on_you.swap(on);
    const bool changed = !std::equal(tell.begin(), tell.end(), g_yours.begin(), g_yours.end(),
                                     [](const net::Creature& a, const net::Creature& b) { return a.id == b.id && a.state == b.state && a.helper == b.helper; });
    g_yours = std::move(tell);
    if (!g_yours.empty() || changed) s_last = now;
    if (!s_last || now - s_last > 2000 || (!changed && now - s_sent < 200) || !session::Active() || !session::PartnerConnected()) return;
    s_sent = now;
    session::PublishCreatures({0, g_yours});
}

// --- Theirs, on their bodies ---

struct Shown {
    net::Creature c;
    void* entity = nullptr;
    void* body = nullptr;
    Guid entity_id{};
    Time made = 0, removed = 0;
    float nearest = 99;  // metres between its place here and its player's, the best so far
    int makes = 0;       // at most 3: one the game keeps taking away is not made for ever
    bool listed = true, told_end = false, checked = false;
};
struct Theirs {
    std::map<std::uint16_t, Shown> shown;
    std::vector<net::Creature> list;
    Time heard = 0;
    void* body = nullptr;
    Time body_since = 0;
};
Theirs g_theirs[bodies::kSlots];  // by body slot

// Entity vf+0x30 (0x130280): makes the component of a mover's resource on the entity, which moves by it from then on.
void* MakeMover(void* entity, void* resource) {
    using Fn = void*(__fastcall*)(void*, void*);
    __try {
        return (*reinterpret_cast<Fn**>(entity))[6](entity, resource);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Hung on the body the way the game hangs one on you (0xF9DD00): its own helper mover, the helper, the place on it.
bool Hang(void* e, const char* comp, void* body, const net::Creature& c) {
    if (!Rd<void*>(e, 0xC0)) {
        void* mover = Rd<void*>(Rd<void*>(comp, 0x30), 0x28);
        const char* cls = mover ? game::ClassName(mover) : nullptr;
        if (!cls || !std::strstr(cls, "AttachToHelperMoverResource") || !MakeMover(e, mover) || !Rd<void*>(e, 0xC0)) return false;
    }
    static const std::uint8_t kNoHelper[16] = {};
    const float m[16] = {c.rot[0], c.rot[1], c.rot[2], 0, c.rot[3], c.rot[4], c.rot[5], 0,
                         c.rot[6], c.rot[7], c.rot[8], 0, c.pos[0], c.pos[1], c.pos[2], 1};
    return game::AttachToHelper(e, c.helper.data(), body, kNoHelper, m);
}

void Make(int slot, void* body, Shown& s, Time now) {
    ++s.makes;
    void* res = ResourceOf(s.c.kind);
    game::WorldTransform at{};
    if (!res || !game::GetWorldTransform(body, &at)) {
        selfcheck::Auto("creatures-shown", false, "this game has no %s to make for body %d", kKinds[s.c.kind], slot);
        return;
    }
    {
        game::PlayerSlots slots;  // as for a worn part: nothing its start does may stay on your player
        game::SavePlayerSlots(&slots);
        s.entity = game::CreateEntity(res, at);
        game::RestorePlayerSlots(slots, "when a creature was made for it");
    }
    s.entity_id = Rd<Guid>(s.entity, 0x10), s.body = body;
    s.made = now, s.checked = false, s.nearest = 99;
    char* comp = s.entity ? static_cast<char*>(game::FindComponent(s.entity, kComponent)) : nullptr;
    bool hung = false;
    if (comp) {
        // Its own logic goes for the local player (it runs to you from 2 m on, 0xFA1200): the state that does nothing.
        const std::uint8_t none = kNone;
        game::WriteMemory(comp + 0xF0, &none, 1);
        if (char* model = Rd<char*>(s.entity, 0xC8)) game::WriteMemory(model + 0xA4, &s.c.size, 4), game::WriteMemory(model + 0xA8, &s.c.size, 4);
        hung = Hang(s.entity, comp, body, s.c);
    }
    LOG("[creature] body %d: a %s (%s) of its player: %s%s", slot, kKinds[s.c.kind], kStates[s.c.state], s.entity ? "made" : "NOT made",
        !s.entity ? "" : hung ? " and hung on the body" : ", but NOT hung on it");
    if (s.entity && !hung) game::RemoveEntity(s.entity, false), s.entity = nullptr;
    if (!s.entity) selfcheck::Auto("creatures-shown", false, "a %s for body %d could not be made or hung on it", kKinds[s.c.kind], slot);
}

// Does it hang where it hangs on its player? Told by them, read here from the game.
void Check(int slot, Shown& s, Time now) {
    if (s.checked || now - s.made < 500) return;
    float at[3];
    if (From(s.body, s.entity, at)) {
        const bool known = s.c.at[0] || s.c.at[1] || s.c.at[2];  // the one on their camera hangs elsewhere here: only near the body
        const float off = known ? std::hypot(at[0] - s.c.at[0], at[1] - s.c.at[1], at[2] - s.c.at[2]) : std::hypot(at[0], at[1], at[2]) - 2;
        s.nearest = std::min(s.nearest, std::max(off, 0.f));
    }
    if (now - s.made < 1500) return;
    s.checked = true;
    const bool seen = game::EntityVisible(s.entity) && !game::EntityHiddenOverride(s.entity), on = Rd<void*>(s.entity, 0x80) == s.body;
    selfcheck::Auto("creatures-shown", seen && on && s.nearest <= 0.5f, "a %s (%s) on body %d, %.2f m from its place on its player, %s, %s", kKinds[s.c.kind],
                    kStates[s.c.state], slot, s.nearest, seen ? "visible" : "HIDDEN", on ? "hung on the body" : "NOT on the body");
    game::WorldTransform me{}, there{};
    if (seen && on && game::GetWorldTransform(game::LocalPlayerEntity(), &me) && game::GetWorldTransform(s.body, &there) && Apart(me.pos, there.pos) < 20)
        selfcheck::Ask("creatures-shown", "The other player has chiral creatures on them. Do you see them on their body?");
}

// False once there is nothing left of it.
bool Show(int slot, void* body, Shown& s, Time now) {
    if (s.removed) {  // taken away: is it gone?
        const bool there = Lives(s.entity, s.entity_id);
        if (there && now - s.removed <= 1000) return true;
        if (s.told_end) selfcheck::Auto("creatures-gone", !there, "a %s of body %d went from its player and %s here", kKinds[s.c.kind], slot, there ? "STAYS" : "is gone");
        s.entity = nullptr, s.entity_id = {}, s.removed = 0;
        return s.listed;
    }
    if (s.entity && !Lives(s.entity, s.entity_id)) s.entity = nullptr;  // a load, or it went with its body
    if (s.entity && (!s.listed || s.body != body)) {
        game::RemoveEntity(s.entity, false);
        s.removed = now, s.told_end = !s.listed && body;
        return true;
    }
    if (!s.listed || !body) return s.listed;
    if (!s.entity) {
        if (s.makes < 3) Make(slot, body, s, now);
        return true;
    }
    Check(slot, s, now);
    return true;
}

void Bodies(void* player, bool loading, Time now) {
    if (!player || loading) return;  // a load takes them itself: nothing is removed while it runs, what is left goes after it
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        Theirs& t = g_theirs[slot];
        const int p = bodies::PlayerOfSlot(slot, session::MyPlayer() + 1) - 1;
        net::Creatures got;
        if (puppet::FollowsYou(slot)) t.list = g_yours, t.heard = now;  // a test body
        else if (session::Active() && session::TakeCreatures(p, &got)) t.list = std::move(got.list), t.heard = now;
        void* body = !puppet::InRoom(slot) ? game::BodyInSlot(slot) : nullptr;
        if (body != t.body) t.body = body, t.body_since = now;
        if (now - t.body_since < 3000) body = nullptr;  // as for its other parts: not while the game still builds it
        if (now - t.heard > 3000) t.list.clear();       // told five times a second: they are gone, or cannot be heard
        for (auto& [id, s] : t.shown) s.listed = false;
        for (const net::Creature& c : t.list) {
            Shown& s = t.shown[c.id];
            const bool moved = s.entity && !s.removed && (c.helper != s.c.helper || std::memcmp(c.pos, s.c.pos, 12) || std::memcmp(c.rot, s.c.rot, 36));
            s.c = c, s.listed = true;
            if (moved && Lives(s.entity, s.entity_id) && s.body == body)
                if (const char* comp = static_cast<const char*>(game::FindComponent(s.entity, kComponent))) Hang(s.entity, comp, body, c);
        }
        std::erase_if(t.shown, [&](auto& e) { return !Show(slot, body, e.second, now); });
    }
}

// --- The swarms of the world: each an entity with one of these ---

std::vector<void*> g_swarms;
Compare g_compare;
const char* SwarmPart(void* e, bool* single) {
    const void* c = game::FindComponent(e, "DSChiralCreatureComponent");
    *single = !c;
    return static_cast<const char*>(c ? c : game::FindComponent(e, "DSSingleChiralCreatureComponent"));
}
bool ReadSwarm(void* e, Swarm* s) {
    game::WorldTransform t{};
    const char* c = game::IsKindOf(e, ".?AVEntity@@") ? SwarmPart(e, &s->single) : nullptr;
    if (!c || !game::GetWorldTransform(e, &t)) return false;
    std::copy_n(t.pos, 3, s->pos);
    s->id = Rd<std::uint64_t>(e, 0x320), s->area = game::CurrentArea();
    s->kind = Rd<std::uint32_t>(Rd<void*>(Rd<void*>(Rd<void*>(e, 0x68), 0), 0x20), 0x10);
    // Its DSImpostorUpdateComponent: +0x70 the places for its creatures.
    s->number = static_cast<std::uint16_t>(s->single ? 1 : std::clamp(Rd<std::int32_t>(Rd<void*>(c, 0xD8), 0x70), 0, 65535));
    return true;
}

void Swarms(void* player, bool loading, Time now) {
    static bool s_loading = false, s_near = false;
    static Time s_ms = 0;
    static int s_logs = 0;
    if (loading && !s_loading) g_swarms.clear(), g_compare = {};  // the load frees them
    s_loading = loading;
    game::WorldTransform me{};
    if (!player || loading || now - s_ms < 10000 || !game::GetWorldTransform(player, &me)) return;
    s_ms = now;
    std::vector<std::pair<double, Swarm>> near_you;
    std::map<std::uint64_t, bool> shown;
    std::erase_if(g_swarms, [&](void* e) {
        Swarm s;
        bool single;
        if (!game::IsKindOf(e, ".?AVEntity@@") || !SwarmPart(e, &single)) return true;
        if (!ReadSwarm(e, &s)) return false;
        if (const double d = Apart(s.pos, me.pos); d <= 80) near_you.push_back({d, s}), shown[s.id] = game::EntityVisible(e);
        return false;
    });
    std::sort(near_you.begin(), near_you.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (kDevTools && session::Active() && session::PartnerConnected())
        for (std::size_t i = 0; i < near_you.size() && i < 5; ++i)
            if (const Swarm& s = near_you[i].second; s.id && s.kind) session::QueueEvent(ToEvent(s), 2);
    if (near_you.empty() && !s_near) return;
    s_near = !near_you.empty();
    std::string line;
    for (std::size_t i = 0; i < near_you.size() && i < 10; ++i) {
        const Swarm& s = near_you[i].second;
        char b[160];
        std::snprintf(b, sizeof(b), "; %s of %u at %.0f %.0f %.0f, %s, number %llX, kind %08X", s.single ? "single" : "swarm", s.number, s.pos[0], s.pos[1], s.pos[2],
                      shown[s.id] ? "shown" : "not shown", static_cast<unsigned long long>(s.id), s.kind);
        line += b;
    }
    if (s_logs++ < 400)
        LOG("[swarm] %zu within 80 m of you at %.0f %.0f %.0f (%zu in the world)%s", near_you.size(), me.pos[0], me.pos[1], me.pos[2], g_swarms.size(), line.c_str());
}

}  // namespace

void NoteEntity(void* entity) {
    bool single;
    if (SwarmPart(entity, &single) && g_swarms.size() < 1024 && std::find(g_swarms.begin(), g_swarms.end(), entity) == g_swarms.end()) g_swarms.push_back(entity);
}

void Apply(int player, const net::WorldEvent& e) {
    if constexpr (kDevTools) {
        if (e.flag == kChasing) return swarmtargets::Chasing(player, e);
        Swarm theirs, best;
        game::WorldTransform me{};
        // Farther away it need not be loaded here: that says nothing.
        if (!FromEvent(e, &theirs) || theirs.area != game::CurrentArea() || game::ReadGameState().loading ||
            !game::GetWorldTransform(game::LocalPlayerEntity(), &me) || Apart(me.pos, theirs.pos) > 40)
            return;
        Found found = Found::no;
        for (void* s : g_swarms) {
            Swarm here;
            if (!ReadSwarm(s, &here)) continue;
            if (const Found f = Match(theirs, here); f > found) found = f, best = here;
        }
        g_compare.Note(theirs.id, found);
        static int s_logs = 0;
        if (s_logs++ < 300) {
            if (found == Found::no)
                LOG("[swarm] player %d's %s number %llX, kind %08X at %.0f %.0f %.0f: there is none here", player + 1, theirs.single ? "single" : "swarm",
                    static_cast<unsigned long long>(theirs.id), theirs.kind, theirs.pos[0], theirs.pos[1], theirs.pos[2]);
            else
                LOG("[swarm] player %d's %s number %llX is here too (%s, number %llX): %.0f m apart, %u creatures there, %u here", player + 1,
                    theirs.single ? "single" : "swarm", static_cast<unsigned long long>(theirs.id), found == Found::by_number ? "the same number" : "by its place",
                    static_cast<unsigned long long>(best.id), Apart(theirs.pos, best.pos), theirs.number, best.number);
        }
        if (const auto same = g_compare.Same())
            selfcheck::Auto("swarms-match", *same, "of player %d's swarms %d are here under the same number, %d only by place, %d are not here", player + 1,
                            g_compare.count(Found::by_number), g_compare.count(Found::by_place), g_compare.missing());
    }
}

void Tick(void* local_entity, bool loading, Time now) {
    Yours(loading ? nullptr : local_entity, now);
    Bodies(local_entity, loading, now);
    Swarms(local_entity, loading, now);
}

bool IsOurs(const void* entity) {
    for (const Theirs& t : g_theirs)
        for (const auto& [id, s] : t.shown)
            if (entity && s.entity == entity) return true;
    return false;
}

}  // namespace ds2coop::creatures
