#include "mod/specials.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/edition.hpp"
#include "mod/enemies.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/shots.hpp"
#include "mod/special_rules.hpp"
#include "mod/weapons.hpp"

namespace ds2coop::specials {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// A weapon's behaviour component: +0x50 its weapon entity (+0x338 the user + 0x20, +0x2180 its definition, whose +0x20 is the id).
constexpr std::size_t kCompWeapon = 0x50, kWeaponUser = 0x338, kWeaponDef = 0x2180, kDefId = 0x20;
// The beam weapon's: +0x788 0 off, 1 charging, 2 held, 3 the beam is on, 4 ending; +0x809 the trigger, which the component lets go by itself
// once +0x784 (seconds since the last shot) has grown; +0x946 the ammo of its bullet record: 0 as made, and then its beam hits nothing.
constexpr std::size_t kBeamState = 0x788, kBeamTrigger = 0x809, kBeamSince = 0x784, kBeamAmmo = 0x946;
constexpr double kNearCopy = 30, kNearYou = 300;  // m, where a bola starts
constexpr unsigned long long kBolaLifeMs = 20000, kShotSeenMs = 60000;

using LaunchFn = void(__fastcall*)(void*, const game::WorldTransform*);
using HitFn = void(__fastcall*)(void*, void*);
LaunchFn o_launch = nullptr;
HitFn o_hit = nullptr;
bool g_bola_on = false;  // both hooks are there, and no fault yet
std::atomic<void*> g_me{nullptr};
std::atomic<unsigned long long> g_bola_until{0};
std::atomic<unsigned> g_dropped{0};

SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<net::Special> g_mine;  // your bolas, any thread

void __fastcall OnLaunch(void* comp, const game::WorldTransform* at) {
    o_launch(comp, at);
    const void* weapon = Rd<const void*>(comp, kCompWeapon);
    const char* user = Rd<const char*>(weapon, kWeaponUser);
    if (!user || user - 0x20 != g_me.load()) return;
    net::Special s;
    s.what = net::Special::kBola;
    s.weapon = Rd<std::uint16_t>(Rd<const void*>(weapon, kWeaponDef), kDefId);
    game::WorldTransform t{};
    if (!game::ReadMemory(at, &t, sizeof(t))) return;
    std::copy_n(t.pos, 3, s.pos), std::copy_n(t.rot, 9, s.rot);
    AcquireSRWLockExclusive(&g_lock);
    if (g_mine.size() < 16) g_mine.push_back(s);
    ReleaseSRWLockExclusive(&g_lock);
}

// Every enemy's "receive a hit". The hits of a copy's bola are left out: its player's own game decides whom it ties.
void __fastcall OnHit(void* comp, void* info) {
    if (g_bola_until.load(std::memory_order_relaxed) > GetTickCount64() &&
        CopysBola(Rd<std::uint16_t>(info, 0xA8), Rd<std::uint64_t>(info, 0xB0))) {
        ++g_dropped;
        return;
    }
    o_hit(comp, info);
}

bool Launch(void* comp, const game::WorldTransform* at) {
    __try {
        o_launch(comp, at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Beam {
    std::uint16_t gun = 0;
    unsigned long long first = 0, last = 0, fired = 0;  // fired: since when theirs is on
    bool shown = false;
};
struct Down {
    int player;
    net::Special s;
    unsigned long long since;
};
Beam g_beams[session::kMaxPlayers];
unsigned long long g_shot_ms[session::kMaxPlayers][kWeapons] = {};  // when such a shot of theirs was last shown here
std::vector<Down> g_downs;

int SlotOf(int player) {
    const int me = session::MyPlayer();
    return me >= 0 ? bodies::SlotOfPlayer(player + 1, me + 1) : 0;
}
double Dist(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

void ShowBola(int p, const net::Special& s, unsigned long long now) {
    if (OfGun(s.weapon) != Weapon::bola) return;
    const int slot = SlotOf(p);
    void* body = slot > 0 ? game::BodyInSlot(slot) : nullptr;
    const game::GameState gs = game::ReadGameState();
    game::WorldTransform copy{}, you{}, at{};
    if (!body || gs.cutscene || gs.loading || !game::GetWorldTransform(body, &copy) || !game::GetWorldTransform(g_me, &you) ||
        Dist(s.pos, copy.pos) > kNearCopy || Dist(s.pos, you.pos) > kNearYou) {
        LOG("[special] player %d's bola is not shown: no copy near its start, or a scene", p);
        return;
    }
    void* weapon = game::BodyGun(slot, s.weapon);
    void* comp = weapon ? game::FindComponent(weapon, "DSBolaGunBehaviorComponent") : nullptr;
    if (!g_bola_on || !comp) {
        selfcheck::Auto("weapon-bola", false, "player %d's bola (gun %u) cannot be shown: %s", p, s.weapon,
                        g_bola_on ? "their copy has no such gun" : "a function was not found, or a fault");
        return;
    }
    std::copy_n(s.pos, 3, at.pos), std::copy_n(s.rot, 9, at.rot);
    g_bola_until = now + kBolaLifeMs;
    if (!Launch(comp, &at)) {
        g_bola_on = false;
        selfcheck::Auto("weapon-bola", false, "FAULT making player %d's bola: off for this game run", p);
        return;
    }
    shots::FireEffects(slot, s.weapon);
    NoteShot(p, s.weapon);
    LOG("[special] player %d's bola (gun %u) flies here from %.1f %.1f %.1f", p, s.weapon, s.pos[0], s.pos[1], s.pos[2]);
}

void ShowBeam(int p, const net::Special& s, unsigned long long now) {
    if (OfGun(s.weapon) != Weapon::maser) return;
    Beam& b = g_beams[p];
    const int slot = SlotOf(p);
    const bool fresh = !b.last || b.gun != s.weapon;
    if (fresh) b = {s.weapon, now, now, 0, false};
    b.last = now;
    if (s.state && !b.fired) b.fired = now;
    void* weapon = slot > 0 && game::BodyInSlot(slot) ? game::BodyGun(slot, s.weapon) : nullptr;
    void* comp = weapon ? game::FindComponent(weapon, "DSBeamWeaponBehaviorComponent") : nullptr;
    if (!comp || Rd<std::uint16_t>(comp, kBeamAmmo)) {  // with ammo in its record it would hit
        if (fresh) LOG("[special] player %d's maser: %s", p, comp ? "their copy's gun is loaded, left alone" : "no such gun on their copy");
        return;
    }
    const std::uint8_t on = 1;
    const float zero = 0;
    game::WriteMemory(static_cast<char*>(comp) + kBeamSince, &zero, sizeof(zero));
    game::WriteMemory(static_cast<char*>(comp) + kBeamTrigger, &on, sizeof(on));
    if (fresh) shots::FireEffects(slot, s.weapon);
    if (Rd<int>(comp, kBeamState) == 3 && !b.shown) {
        b.shown = true;
        LOG("[special] player %d's maser beam is on here, %llu ms after its trigger", p, now - b.first);
    }
    if (b.shown) NoteShot(p, s.weapon);
}

void EndBeams(unsigned long long now) {
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        Beam& b = g_beams[p];
        if (!b.last || now - b.last < 500) continue;
        if (!b.shown && b.fired && b.last - b.fired >= 1000)
            selfcheck::Auto("weapon-maser", false, "player %d's beam was on for %llu ms and never came on here", p, b.last - b.fired);
        b = {};
    }
}

void JudgeDowns(unsigned long long now) {
    std::erase_if(g_downs, [&](const Down& d) {
        const Weapon w = OfAttack(d.s.weapon);
        const int here = enemies::MuleState(d.s.uuid);
        const Verdict v = Judge(d.s.state, here, now - d.since);
        if (v == Verdict::wait) return false;
        if (v == Verdict::unknown) {
            LOG("[special] the MULE player %d downed with the %s is not loaded here: no verdict", d.player, Name(w));
            return true;
        }
        if (v == Verdict::other) {
            selfcheck::Auto(CheckId(w), false, "player %d's %s (attack %u): the MULE is %s there, %s here", d.player, Name(w), d.s.weapon,
                            StateName(d.s.state), StateName(here));
            return true;
        }
        const unsigned long long shot = g_shot_ms[d.player][static_cast<int>(w)];
        const bool seen = w == Weapon::rod || (shot && now - shot < kShotSeenMs);
        selfcheck::Auto(CheckId(w), seen, "player %d's %s (attack %u): the MULE is %s in both worlds%s", d.player, Name(w), d.s.weapon, StateName(here),
                        w == Weapon::rod ? "" : seen ? ", the shot was shown here" : ", but no shot of it was shown here");
        if (seen)
            selfcheck::Ask(CheckId(w), "%s used the %s on a MULE: did you see it, and the MULE go down %s?", session::DisplayName(d.player).c_str(),
                           Name(w), StateName(here));
        return true;
    });
}

void SendMine(unsigned long long now) {
    std::vector<net::Special> mine;
    AcquireSRWLockExclusive(&g_lock);
    mine.swap(g_mine);
    ReleaseSRWLockExclusive(&g_lock);
    for (const net::Special& s : mine) {
        session::QueueSpecial(s, net::kSpecialSends);
        LOG("[special] your bola (gun %u) is told to the others", s.weapon);
    }
    static unsigned long long s_beam = 0;
    static bool s_was = false;
    if (now - s_beam < 100) return;
    s_beam = now;
    void* weapon = game::HeldWeapon(g_me);
    void* comp = weapon ? game::FindComponent(weapon, "DSBeamWeaponBehaviorComponent") : nullptr;
    const int state = comp ? Rd<int>(comp, kBeamState) : 0;
    const bool on = state >= 1 && state <= 3;
    if (on) {
        net::Special s;
        s.weapon = Rd<std::uint16_t>(Rd<const void*>(weapon, kWeaponDef), kDefId);
        s.state = state == 3;
        session::QueueSpecial(s, 1);
    }
    if (on != s_was) LOG("[special] your maser: %s", on ? "the trigger is pulled" : "off");
    s_was = on;
}

}  // namespace

void NoteDown(const std::array<std::uint8_t, 16>& uuid, int type, std::uint16_t attack, std::uint64_t attacker) {
    if constexpr (!kDevTools) return;
    if (attacker >> 56 || type < 0 || type > 3 || OfAttack(attack) == Weapon::none || !session::PartnerConnected()) return;
    net::Special s;
    s.what = net::Special::kDown, s.weapon = attack, s.state = static_cast<std::uint8_t>(type), s.uuid = uuid;
    session::QueueSpecial(s, net::kSpecialSends);
    LOG("[special] your %s (attack %u) left a MULE %s: told to the others", Name(OfAttack(attack)), attack, StateName(type));
}

void NoteShot(int player, std::uint16_t gun) {
    if (player >= 0 && player < session::kMaxPlayers) g_shot_ms[player][static_cast<int>(OfGun(gun))] = GetTickCount64();
}

void Install() {
    const game::Addresses& g = game::Get();
    // The hit guard first: without it no bola of a copy is made.
    g_bola_on = g.npc_receive_hit && g.bola_launch && hooks::Create("npc_receive_hit", g.npc_receive_hit, &OnHit, &o_hit) &&
                hooks::Create("bola_launch", g.bola_launch, &OnLaunch, &o_launch);
    LOG("[special] the bola gun: %s", g_bola_on ? "shots are told and shown" : "a function was not found, off");
}

void Tick(void* local_entity, unsigned long long now) {
    const bool on = local_entity && session::Active() && session::PartnerConnected();
    g_me = on ? local_entity : nullptr;
    std::vector<session::PartnerSpecial> in;
    session::TakePartnerSpecials(&in);
    if (!on) {
        g_downs.clear();
        return;
    }
    SendMine(now);
    for (const session::PartnerSpecial& p : in) {
        if (p.player < 0 || p.player >= session::kMaxPlayers) continue;
        if (p.s.what == net::Special::kBola) ShowBola(p.player, p.s, now);
        else if (p.s.what == net::Special::kBeam) ShowBeam(p.player, p.s, now);
        else if (OfAttack(p.s.weapon) != Weapon::none && g_downs.size() < 32) g_downs.push_back({p.player, p.s, now});
    }
    EndBeams(now);
    static unsigned long long s_judged = 0;
    if (now - s_judged >= 250) s_judged = now, JudgeDowns(now);
    static unsigned s_dropped = 0;
    if (const unsigned n = g_dropped; n != s_dropped) {
        LOG("[special] hits of a copy's bola left out: %u", n);
        s_dropped = n;
    }
}

}  // namespace ds2coop::specials
