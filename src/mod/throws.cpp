// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: making the others' grenades and rockets (native/mod/features/throws.cpp). Details: THIRD-PARTY-NOTICES.txt.
// The others' grenades and rockets (public issue 30). Research: docs/re/throws.md.
//
// Everything that is thrown or launched as an object is made by one function of the game (0x1FF17D0). What this
// player launches is sent to the others (type 41, net/throws.hpp); there the game's missile maker (0x1FF1C50) makes
// the same one from the weapon and ammo ids, with that player's copy as its thrower. It flies, smokes and bangs by
// itself. As two games let it bounce a little differently, the thrower also sends where it ended, and there the copy
// is put there and made to end too.
//
// A copy does no harm: the thrower's own game hits the enemies, and enemies.cpp passes that on. Its blast is left out,
// its clouds act on nothing in them, and what damage is left is dropped. If a hook for that is missing, nothing is made.
// But for the boss fought together: only its life in the host's game counts, so there a copy hurts it, and nothing else.
// A copied blood cloud still gives this player's bullets blood: that is the cloud's params +0x80, not +0x4E
// (docs/re/throws.md, "Blood").
//
// Based on Stranded Together 2 v0.3.0 (https://github.com/TrollTaylor/stranded-together-2, native/mod/features/
// throws.cpp, throw_rules.hpp and docs/re/throws.md; Copyright TrollTaylor, GPL-3.0; THIRD-PARTY-NOTICES.txt):
// the function addresses, the parameter offsets, the order of the making (init, fill from ids, then the transform,
// velocity and factors), the checks before it (unknown ids, the "lies and waits" mark, the resource loaded, room in the
// world), the harm hooks and what each does, and the projectile and weapon lists. Changed here: our own patterns,
// message, session and logging; a player's throws only (enemies' are not sent: each game runs its own MULEs); no
// steering of rockets while they fly; damage is dropped only for a copy (theirs also drops what a player's copy does,
// which would take the hits from our copies' bullets); the copy is placed with Entity::PlaceOnWorldTransform.
#include "mod/throws.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/enemies.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/selfcheck.hpp"

namespace ds2coop::throws {
namespace {

using U8 = std::uint8_t;
struct Guid {
    U8 b[16];
    bool operator==(const Guid& o) const { return std::memcmp(b, o.b, 16) == 0; }
};

// Of a throwable: +0x10 its GUID; +0xE8 its world transform; +0x558 0 flying, 1 exploded, 2 taken away; +0x580 where it
// went off; +0xB18 it is one of those that lie and wait (the game keeps a list per weapon and ends the oldest).
constexpr unsigned kGuid = 0x10, kPos = 0xE8, kRot = 0x100, kState = 0x558, kPlace = 0x580, kPlaced = 0xB18;
constexpr std::size_t kParams = 0x414;
constexpr double kSight = 300, kReach = 400;  // m: from you; from the thrower's copy (a rocket splits far from him)
constexpr unsigned kMostCopies = 32, kMostEach = 12;
constexpr unsigned long long kCopyLifeMs = 20000;
constexpr int kMostLogged = 200;

template <class T>
T Read(const void* p, unsigned off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof v);
    return v;
}
Guid GuidOf(const void* e) { return Read<Guid>(e, kGuid); }
std::uint16_t IdOf(const void* params, unsigned at) { return Read<std::uint16_t>(Read<void*>(params, at), 0x20); }

// ---- shared with the detours (any thread)
SRWLOCK g_lock = SRWLOCK_INIT;
struct Made {
    void* e;
    Guid id;
};
std::vector<Made> g_made;  // copies, and the helpers their clouds attack as (under g_lock)
std::atomic<void*> g_sam{nullptr};
std::atomic<bool> g_on{false};
std::atomic<long long> g_harmless{0}, g_on_boss{0}, g_blasts{0}, g_clouds{0}, g_children{0};
thread_local bool t_making = false, t_bang = false;  // a copy is being made, one goes off, on this thread

struct Effect { const char* type; const char* name; const char* test; };
constexpr Effect effects[] = {
    {"DSBloodExplosiveBehaviorComponent","blood","throw-audit-blood"},
    {"DSSmokeExplosiveBehaviorComponent","smoke","throw-audit-smoke"},
    {"DSSlipExplosiveBehaviorComponent","slip","throw-audit-slip"},
    {"DSTranquilizerExplosiveBehaviorComponent","tranquilizer","throw-audit-tranquilizer"},
    {"DSHazyGasExplosiveBehaviorComponent","hazy-gas","throw-audit-hazy-gas"},
    {"DSMultiExplosiveBehaviorComponent","multi","throw-audit-multi"},
    {"DSElectricExplosiveBehaviorComponent","electric","throw-audit-electric"},
    {"DSFreezeExplosiveBehaviorComponent","freeze","throw-audit-freeze"},
    {"DSDarkParticleExplosiveBehaviorComponent","dark-particle","throw-audit-dark-particle"},
    {"DSExGrenadeExplosiveBehaviorComponent","ex","throw-audit-ex"},
    {"DSThrowableDecoyHologramDeviceBehaviorComponent","decoy",nullptr},
    {"DSThrowableStealthHologramDeviceBehaviorComponent","stealth",nullptr},
    {"DSThrowableHologramDeviceBehaviorComponent","hologram",nullptr},
    {"DSHandGrenadeBehaviorComponent","hand","throw-audit-hand"},
    {"DSProjectileExplosiveBehaviorComponent","projectile","throw-audit-projectile"},
    {"DSThrowableExplosiveBehaviorComponent","throwable","throw-audit-throwable"},
};
constexpr Effect unknown{nullptr,"unknown",nullptr};
const Effect* Classify(void* entity) {
    if (entity) for (const auto& effect:effects)
        if (game::FindComponent(entity,effect.type)) return &effect;
    return &unknown;
}
void Audit(const char* action,int player,const net::Throw& t,const Effect* effect) {
    static std::atomic<unsigned> lines{};
    if (lines.fetch_add(1)>=1024) return;
    LOG("[throw-check] %s player=%d seq=%u variant=%s weapon=%u ammo=%u projectile=%u",
        action,player,unsigned(t.seq),effect->name,unsigned(t.weapon),unsigned(t.ammo),unsigned(t.projectile));
}

struct Seen {
    const Effect* effect=&unknown;
    Guid id;
    net::Throw t;
};
struct Ended {
    Guid id;
    double pos[3];
    float rot[9];
};
std::mutex g_mutex;
std::vector<Seen> g_seen;     // this player's launches (under g_mutex)
std::vector<Ended> g_ended;   // what went off (under g_mutex)

using CreateFn = void*(__fastcall*)(void*);
using ExplodeFn = void(__fastcall*)(void*);
using AreaFn = int(__fastcall*)(void*, void*);
using DamageFn = void(__fastcall*)(void*, void*, const void*);
ExplodeFn o_explode = nullptr, o_attack = nullptr;
AreaFn o_range = nullptr, o_smoke = nullptr;
CreateFn o_attacker = nullptr;
DamageFn o_damage = nullptr;
bool g_ready = false;  // every harm hook and every address: copies may be made

bool IsCopy(const void* e) {
    if (!e) return false;
    bool found = false;
    Guid id{};
    AcquireSRWLockShared(&g_lock);
    for (const Made& m : g_made)
        if (m.e == e) { found = true, id = m.id; break; }
    ReleaseSRWLockShared(&g_lock);
    return found && GuidOf(e) == id;  // the same address, made again for something else, is not one
}
void Remember(void* e) {
    const Guid id = GuidOf(e);
    AcquireSRWLockExclusive(&g_lock);
    if (g_made.size() < 512) g_made.push_back({e, id});
    ReleaseSRWLockExclusive(&g_lock);
}

// ---- the detours
// t_bang is put back however the bang ends: a fault inside it unwinds through here to a handler further out (Call, or
// the game's), and t_bang left on would drop every damage on this thread from then on.
void Bang(ExplodeFn original, void* e, bool copy) {
    const bool was = t_bang;
    __try {
        t_bang = copy;
        original(e);
    } __finally {
        t_bang = was;
    }
}
void __fastcall OnExplode(void* e) {
    const bool copy = IsCopy(e);
    Bang(o_explode, e, copy);
    if (copy || !g_on || Read<std::uint32_t>(e, kState) != 1) return;
    Ended d{GuidOf(e), {}, {}};
    game::ReadMemory(static_cast<char*>(e) + kPlace, d.pos, sizeof d.pos);
    game::ReadMemory(static_cast<char*>(e) + kRot, d.rot, sizeof d.rot);
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_ended.size() < 256) g_ended.push_back(d);
}
// The bang's damage; also called later, from the update, so it goes by the throwable, not by t_bang.
void __fastcall OnAreaAttack(void* behaviour) {
    if (IsCopy(Read<void*>(behaviour, 0x50))) {
        if (enemies::SharedBoss()) return Bang(o_attack, behaviour, true);  // OnDamage leaves the boss's
        const U8 done = 1;
        game::WriteMemory(static_cast<char*>(behaviour) + 0xD0, &done, 1);
        ++g_blasts;
        return;
    }
    o_attack(behaviour);
}
// +0x4E: the cloud acts on what is in it. Never clear the attack id (+0): its update then reads through null.
void Calm(void* params) {
    if (!t_bang || !Read<U8>(params, 0x4E)) return;
    const U8 off = 0;
    game::WriteMemory(static_cast<char*>(params) + 0x4E, &off, 1);
    ++g_clouds;
}
int __fastcall OnRangeArea(void* c, void* p) { Calm(p); return o_range(c, p); }
int __fastcall OnSmokeArea(void* c, void* p) { Calm(p); return o_smoke(c, p); }
void* __fastcall OnAttacker(void* a) {
    void* e = o_attacker(a);
    if (e && t_bang) Remember(e);
    return e;
}
// All damage by events: params +0x20 a weak pointer whose +0x18 is the attack event; its source is [+0x50] - 0x20, the
// one behind it [+0x90] - 0x20 or [[+0x70] + 0x28].
void __fastcall OnDamage(void* world, void* victim, const void* params) {
    bool copy = t_bang;
    const void* event = Read<void*>(Read<void*>(params, 0x20), 0x18);
    if (event && !copy) {
        char* s = Read<char*>(event, 0x50);
        char* w = Read<char*>(event, 0x90);
        const void* source = s ? s - 0x20 : nullptr;
        const void* who = w ? w - 0x20 : Read<void*>(Read<void*>(event, 0x70), 0x28);
        copy = IsCopy(source) || IsCopy(who);
    }
    const bool boss = copy && victim && enemies::SharedBoss(victim);
    if (copy) ++(boss ? g_on_boss : g_harmless);
    if (copy && !boss) return;
    o_damage(world, victim, params);
}

// ---- guarded calls into the game (only plain data in these: __try)
using ByIdFn = void*(__fastcall*)(void*, std::uint16_t);
using FillFn = void(__fastcall*)(void*, void*, std::uint16_t, std::uint64_t, std::uint16_t);
using FindFn = void*(__fastcall*)(void*, const Guid*);
using PlaceFn = void(__fastcall*)(void*, const game::WorldTransform*, bool, U8);

void* Find(const Guid& id) {
    __try {
        return reinterpret_cast<FindFn>(game::Get().entity_from_guid)(nullptr, &id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
void* ById(void* fn, std::uint16_t id) {
    __try {
        return reinterpret_cast<ByIdFn>(fn)(nullptr, id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
void* ResourceOf(void* projectile) {
    __try {
        return reinterpret_cast<CreateFn>(game::Get().projectile_resource)(projectile);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
// Fills the params from the ids with `thrower`; false on a fault.
bool Fill(U8* p, void* thrower, std::uint16_t weapon, std::uint16_t ammo) {
    const game::Addresses& g = game::Get();
    __try {
        reinterpret_cast<CreateFn>(g.throw_params_init)(p);
        std::memset(p + 0x130, 0xFF, 8);  // no target
        *reinterpret_cast<std::uint32_t*>(p + 0x150) = ~0u;
        *reinterpret_cast<float*>(p + 0x178) = 1;
        reinterpret_cast<FillFn>(g.throw_params_fill)(p, thrower, weapon, 0, ammo);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool MakeMissile(U8* p, void** out) {
    __try {
        t_making = true;
        *out = reinterpret_cast<CreateFn>(game::Get().throw_missile_create)(p);
        t_making = false;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        t_making = false;
        return false;
    }
}
bool Call(void* fn, void* e) {
    __try {
        reinterpret_cast<ExplodeFn>(fn)(e);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool Place(void* e, const game::WorldTransform* t) {
    __try {
        reinterpret_cast<PlaceFn>(game::Get().entity_place)(e, t, false, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- the game thread's lists
struct Sent {
    Guid id;
    std::uint16_t seq;
};
struct Copy {
    int player;
    std::uint16_t seq;
    Guid id;
    unsigned long long ms;
    net::Throw launch;
    const Effect* effect;
};
void Outcome(const Copy& c,void* e) {
    const auto state=Read<std::uint32_t>(e,kState);
    Audit(state==1?"exploded":state==2?"reset":"lost",c.player,c.launch,c.effect);
    if (state==1 && c.effect->test)
        selfcheck::Ask(c.effect->test,"Did the partner's %s effect show correctly?",c.effect->name);
}
std::vector<Sent> g_sent;
std::vector<Copy> g_copies;
std::uint16_t g_seq = 0;
int g_logged = 0;
unsigned long long g_summary_ms = 0;
unsigned g_count_sent = 0, g_count_made = 0, g_count_ended = 0, g_count_refused = 0;

#define TLOG(...)                                \
    do {                                         \
        if (g_logged < kMostLogged) {            \
            ++g_logged;                          \
            LOG(__VA_ARGS__);                    \
        }                                        \
    } while (0)

double Dist(const double* a, const double* b) {
    double s = 0;
    for (int i = 0; i < 3; ++i) s += (a[i] - b[i]) * (a[i] - b[i]);
    return std::sqrt(s);
}
double Speed(const float* v) { return std::sqrt(double(v[0]) * v[0] + double(v[1]) * v[1] + double(v[2]) * v[2]); }

void TurnOff(const char* why) {
    g_ready = false;
    LOG("[throws] FAULT %s: the others' throws are off for this game run", why);
}

// Why a partner's launch is not made here, or null; `thrower` gets their copy.
const char* Refuse(const session::PartnerThrow& p, void*& thrower) {
    const net::Throw& t = p.t;
    if (!g_ready) return "a hook or address is missing";
    if (const game::GameState gs = game::ReadGameState(); gs.cutscene || gs.loading) return "a cutscene or loading";
    const int me = session::MyPlayer();
    const int slot = me >= 0 ? bodies::SlotOfPlayer(p.player + 1, me + 1) : 0;
    thrower = slot > 0 ? game::BodyInSlot(slot) : nullptr;
    game::WorldTransform body{}, you{};
    if (!thrower || !game::GetWorldTransform(thrower, &body)) return "no copy of that player here";
    if (Dist(t.start, body.pos) > kReach) return "too far from their copy";
    if (!game::GetWorldTransform(game::LocalPlayerEntity(), &you) || Dist(t.start, you.pos) > kSight) return "far from you";
    const game::Addresses& g = game::Get();
    void* weapon = ById(g.weapon_param_by_id, t.weapon);
    void* sets = Read<void*>(weapon, 0x48);
    void* set = Read<void*>(sets, 0);
    void* ammo = ById(g.ammo_param_by_id, t.ammo);
    if (!set || !ammo || Read<std::uint16_t>(ammo, 0x22) != t.projectile) return "unknown ids";
    if (Read<U8>(set, 0x3B) || Read<U8>(ammo, 0x162)) return "it lies and waits";
    void* projectile = ById(g.projectile_param_by_id, t.projectile);
    void* resource = projectile ? ResourceOf(projectile) : nullptr;
    if (!game::IsKindOf(resource, ".?AVDSThrowableResource@@")) return "not loaded here";
    void* world = Read<void*>(g.throw_world, 0);
    if (!world || std::llabs(static_cast<long long>(Read<std::uint32_t>(world, 0x4AB0)) -
                             static_cast<long long>(Read<std::uint32_t>(world, 0x4B68))) < 200)
        return "no room in the world";
    unsigned theirs = 0;
    for (const Copy& c : g_copies) theirs += c.player == p.player;
    if (g_copies.size() >= kMostCopies || theirs >= kMostEach) return "too many";
    return nullptr;
}

void Make(const session::PartnerThrow& p, unsigned long long now) {
    const net::Throw& t = p.t;
    void* thrower = nullptr;
    if (const char* why = Refuse(p, thrower)) {
        Audit("refused",p.player,t,&unknown);
        ++g_count_refused;
        TLOG("[throws] refused player %d's launch %u (weapon %u ammo %u projectile %u): %s", p.player, t.seq, t.weapon,
             t.ammo, t.projectile, why);
        return;
    }
    alignas(16) U8 params[kParams + 12] = {};
    if (!Fill(params, thrower, t.weapon, t.ammo)) return TurnOff("filling a throw's parameters");
    if (!Read<void*>(params, 0) || !Read<void*>(params, 0x10) || !Read<void*>(params, 0x18)) {
        Audit("refused",p.player,t,&unknown);
        ++g_count_refused;
        TLOG("[throws] refused player %d's launch %u: the game did not fill its ids", p.player, t.seq);
        return;
    }
    std::memcpy(params + 0x30, t.start, sizeof t.start);
    std::memcpy(params + 0x48, t.rot, sizeof t.rot);
    std::memcpy(params + 0x70, t.v, sizeof t.v);
    std::memcpy(params + 0x84, t.factors, sizeof t.factors);
    const std::uint32_t level = t.level;
    std::memcpy(params + 0x90, &level, 4);
    std::memcpy(params + 0x94, &t.abc[0], 4);
    std::memcpy(params + 0x98, &t.abc[1], 4);
    std::memcpy(params + 0xA0, &t.abc[2], 4);
    params[0xA4] = 1;  // thrown by a player (0: the game marks it as one to run from)
    params[0xA8] = params[0xA9] = 0;
    void* e = nullptr;
    if (!MakeMissile(params, &e)) return TurnOff("making a copy");
    if (!e) {
        Audit("refused",p.player,t,&unknown);
        ++g_count_refused;
        TLOG("[throws] refused player %d's launch %u: the game made none (no room)", p.player, t.seq);
        return;
    }
    if (!IsCopy(e)) Remember(e);
    auto* effect=Classify(e);
    g_copies.push_back({p.player, t.seq, GuidOf(e), now,t,effect});
    Audit("received",p.player,t,effect);
    ++g_count_made;
    TLOG("[throws] made player %d's launch %u: weapon %u ammo %u projectile %u at %.0f m/s from their copy", p.player,
         t.seq, t.weapon, t.ammo, t.projectile, Speed(t.v));
}

void End(const session::PartnerThrow& p) {
    const net::Throw& t = p.t;
    const auto it = std::find_if(g_copies.begin(), g_copies.end(),
                                 [&](const Copy& c) { return c.player == p.player && c.seq == t.seq; });
    if (it == g_copies.end()) {
        TLOG("[throws] player %d's throw %u ended; none here", p.player, t.seq);
        return;
    }
    const Copy copy=*it;
    void* e = Find(it->id);
    g_copies.erase(it);
    if (!e || Read<std::uint32_t>(e, kState) != 0) {
        Outcome(copy,e);
        TLOG("[throws] player %d's throw %u ended; it was already over here", p.player, t.seq);
        return;
    }
    const game::Addresses& g = game::Get();
    ++g_count_ended;
    if (!t.bang) {
        if (!Call(g.throw_reset, e)) return TurnOff("taking a copy away");
        Outcome(copy,Find(copy.id));
        TLOG("[throws] ended player %d's throw %u: taken away, as theirs was", p.player, t.seq);
        return;
    }
    game::WorldTransform at{};
    const bool have = game::GetWorldTransform(e, &at);
    const double off = have ? Dist(at.pos, t.start) : -1;
    std::memcpy(at.pos, t.start, sizeof at.pos);
    std::memcpy(at.rot, t.rot, sizeof at.rot);
    if (have && !Place(e, &at)) return TurnOff("placing a copy where it went off");
    if (!Call(g.throw_explode, e)) return TurnOff("setting a copy off");  // through OnExplode: harmless
    Outcome(copy,Find(copy.id));
    TLOG("[throws] ended player %d's throw %u: went off where theirs did (%.2f m from where it was here)", p.player,
         t.seq, off);
}

// What came to its end here without a message, or whose thrower left: taken away.
void Tidy(unsigned long long now) {
    std::erase_if(g_copies, [&](const Copy& c) {
        void* e = Find(c.id);
        if (!e || Read<std::uint32_t>(e, kState) != 0) { Outcome(c,e); return true; }
        if (now - c.ms < kCopyLifeMs && session::PlayerConnected(c.player)) return false;
        Audit("timeout",c.player,c.launch,c.effect);
        if (g_ready && !Call(game::Get().throw_reset, e)) TurnOff("taking a silent copy away");
        TLOG("[throws] player %d's throw %u: no end came, taken away", c.player, c.seq);
        return true;
    });
    AcquireSRWLockExclusive(&g_lock);
    std::vector<Made> made;
    made.swap(g_made);
    ReleaseSRWLockExclusive(&g_lock);
    std::vector<Made> keep;
    for (const Made& m : made)
        if (Find(m.id) == m.e) keep.push_back(m);
    AcquireSRWLockExclusive(&g_lock);
    keep.insert(keep.end(), g_made.begin(), g_made.end());  // remembered meanwhile
    g_made.swap(keep);
    ReleaseSRWLockExclusive(&g_lock);
}

void SendOwn() {
    std::vector<Seen> seen;
    std::vector<Ended> ended;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        seen.swap(g_seen);
        ended.swap(g_ended);
    }
    for (Seen& s : seen) {
        net::Throw& t = s.t;
        t.seq = ++g_seq;
        Audit(net::ThrowSane(t)?"sent":"excluded",session::MyPlayer(),t,s.effect);
        if (!net::ThrowSane(t)) {
            TLOG("[throws] not sent: your launch (weapon %u ammo %u projectile %u) is not one that is shared", t.weapon,
                 t.ammo, t.projectile);
            continue;
        }
        session::QueueThrow(t);
        if (g_sent.size() >= 64) g_sent.erase(g_sent.begin());
        g_sent.push_back({s.id, t.seq});
        ++g_count_sent;
        TLOG("[throws] sent your launch %u: weapon %u ammo %u projectile %u at %.0f m/s", t.seq, t.weapon, t.ammo,
             t.projectile, Speed(t.v));
    }
    const auto send_end = [](const Sent& s, U8 bang, const double* pos, const float* rot) {
        net::Throw t;
        t.what = net::Throw::kEnd;
        t.seq = s.seq;
        t.bang = bang;
        std::memcpy(t.start, pos, sizeof t.start);
        std::memcpy(t.rot, rot, sizeof t.rot);
        if (!net::ThrowSane(t)) return;
        session::QueueThrow(t);
        TLOG("[throws] sent the end of your throw %u: %s", s.seq, bang ? "it went off" : "taken away");
    };
    for (const Ended& d : ended) {
        const auto it = std::find_if(g_sent.begin(), g_sent.end(), [&](const Sent& s) { return s.id == d.id; });
        if (it == g_sent.end()) continue;
        send_end(*it, 1, d.pos, d.rot);
        g_sent.erase(it);
    }
    // Gone, or taken away, without a bang. Exploded (state 1) waits for its OnExplode line.
    std::erase_if(g_sent, [&](const Sent& s) {
        void* e = Find(s.id);
        const std::uint32_t state = e ? Read<std::uint32_t>(e, kState) : 2;
        if (state != 2) return false;
        game::WorldTransform at{};
        if (e) game::GetWorldTransform(e, &at);
        send_end(s, 0, at.pos, at.rot);
        return true;
    });
}

}  // namespace

void* OnCreate(void* params, void* (*original)(void*)) {
    if (t_making) {
        void* e = original(params);
        if (e) Remember(e);
        return e;
    }
    void* who = Read<void*>(params, 0x20);
    if (!who) return nullptr;  // a rocket splits whose thrower is gone: the game would read through him
    if (!g_on) return original(params);
    if (game::SlotOfBody(who)) {
        // What a copy scatters: its thrower's game sends each. The rods' own maker does not take a null back.
        if (net::ThrowRod(IdOf(params, 0x18))) {
            void* e = original(params);
            if (e) Remember(e);
            return e;
        }
        ++g_children;
        return nullptr;
    }
    if (who != g_sam.load()) return original(params);
    Seen s{};
    net::Throw& t = s.t;
    t.weapon = IdOf(params, 0);
    t.ammo = IdOf(params, 0x10);
    t.projectile = IdOf(params, 0x18);
    const char* p = static_cast<const char*>(params);
    std::memcpy(t.start, p + 0x30, sizeof t.start);
    std::memcpy(t.rot, p + 0x48, sizeof t.rot);
    std::memcpy(t.v, p + 0x70, sizeof t.v);
    std::memcpy(t.factors, p + 0x84, sizeof t.factors);
    t.level = static_cast<U8>(*reinterpret_cast<const std::uint32_t*>(p + 0x90));
    std::memcpy(&t.abc[0], p + 0x94, 4);
    std::memcpy(&t.abc[1], p + 0x98, 4);
    std::memcpy(&t.abc[2], p + 0xA0, 4);
    void* e = original(params);
    s.effect=Classify(e);
    if (!e || Read<U8>(e,kPlaced)) {
        Audit(e?"placed":"failed",session::MyPlayer(),t,s.effect);
    } else {
        s.id = GuidOf(e);
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_seen.size() < 64) g_seen.push_back(s);
    }
    return e;
}

void Install() {
    const game::Addresses& g = game::Get();
    void* const needed[] = {g.probe_throw_create, g.throw_world, g.throw_missile_create, g.throw_params_init,
        g.throw_params_fill, g.weapon_param_by_id, g.ammo_param_by_id, g.projectile_param_by_id, g.projectile_resource,
        g.throw_reset, g.entity_from_guid, g.entity_place};
    for (void* a : needed)
        if (!a) {
            LOG("[throws] an address was not found: the others' throws are off");
            return;
        }
    // Explode first: without it nothing is seen ending, and the rest would make copies that cannot be ended.
    const bool hooked = hooks::Create("throw_explode", g.throw_explode, &OnExplode, &o_explode) &&
                        hooks::Create("explosive_area_attack", g.explosive_area_attack, &OnAreaAttack, &o_attack) &&
                        hooks::Create("range_area_add", g.range_area_add, &OnRangeArea, &o_range) &&
                        hooks::Create("smoke_area_add", g.smoke_area_add, &OnSmokeArea, &o_smoke) &&
                        hooks::Create("area_make_attacker", g.area_make_attacker, &OnAttacker, &o_attacker) &&
                        hooks::Create("world_damage", g.world_damage, &OnDamage, &o_damage);
    g_ready = hooked;
    LOG("[throws] %s", hooked ? "hooks made: your throws are sent, the others' are made without harm"
                              : "a hook is missing: the others' throws are off (nothing is made)");
}

void Tick(unsigned long long now) {
    void* me = game::LocalPlayerEntity();
    g_sam = me;
    // Seen and sent only while connected, in the world (the detours do nothing else otherwise).
    const bool on = o_explode && session::Active() && session::PartnerConnected() && me;
    g_on = on;
    if (!on) {
        g_sent.clear();
        std::lock_guard<std::mutex> l(g_mutex);
        g_seen.clear();
        g_ended.clear();
    } else {
        SendOwn();
    }
    std::vector<session::PartnerThrow> in;
    session::TakePartnerThrows(&in);
    for (const session::PartnerThrow& p : in) {
        if (p.t.what == net::Throw::kLaunch) Make(p, now);
        else End(p);
    }
    Tidy(now);
    if (now - g_summary_ms >= 30000 && (g_count_sent || g_count_made || g_count_refused)) {
        g_summary_ms = now;
        LOG("[throws] so far: sent %u, made %u, ended %u, refused %u; dropped: damage %lld, blasts %lld, clouds calmed "
            "%lld, a copy's scattered pieces %lld; hits let through to the shared boss %lld",
            g_count_sent, g_count_made, g_count_ended, g_count_refused, g_harmless.load(), g_blasts.load(),
            g_clouds.load(), g_children.load(), g_on_boss.load());
    }
}

}  // namespace ds2coop::throws
