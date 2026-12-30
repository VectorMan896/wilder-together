#include "mod/truckguns.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/shots.hpp"
#include "mod/vehicleprobe.hpp"

namespace ds2coop::truckguns {
namespace {

using Time = unsigned long long;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// DSVehicleTruck and its DSVehicleWeaponParts (docs/re/truck-weapons.md, vehicle-combat.md).
constexpr std::size_t kModel = 0x490, kFitted = 0x494, kPartSlots = 0xDA8, kPartsReady = 0xDFC;
constexpr std::size_t kPartSide = 0x8, kPartKind = 0xC, kPartTruck = 0x10, kPartArmEntity = 0x110, kPartGun = 0x118, kPartArm = 0x120,
                      kPartState = 0x128, kPartTarget = 0x148;
constexpr std::size_t kArmAt = 0x50, kArmAims = 0x98, kArmThere = 0x9A;  // DSVehicleWeaponArmComponent: where to, whether, "it points there"
constexpr std::size_t kGunId = 0x2188;                                   // DSWeaponEntity
constexpr std::size_t kFitSlot = 0xC0 / 8;  // the truck's own "fit these parts" (0x1F8C380 on a truck: 0x1F5B360 alone leaves its own part out)

void* PartOf(const void* truck, int side) {
    void* p = Rd<void*>(truck, kPartSlots + 8 * std::size_t(side));
    return p && game::IsClass(p, "DSVehicleWeaponParts") ? p : nullptr;
}

// ---- Your truck, told to the others ----
std::atomic<const char*> g_yours{nullptr};  // the truck you drive: only its address is compared off the game thread
net::TruckGuns g_last;
Time g_sent_ms = 0;
int g_lines = 0;
bool Line() { return g_lines < 400 && ++g_lines; }

net::TruckGuns ReadYours(const void* truck) {
    net::TruckGuns m;
    m.fitted = static_cast<std::uint8_t>(Rd<std::uint32_t>(truck, kFitted));
    game::WorldTransform t{};
    if (!game::GetWorldTransform(const_cast<void*>(truck), &t)) return m;
    for (int side = 0; side < 2; ++side) {
        const void* p = PartOf(truck, side);
        const void* arm = Rd<const void*>(p, kPartArm);
        if (!arm) continue;
        net::TruckGun g;
        g.side = static_cast<std::uint8_t>(side), g.kind = static_cast<std::uint8_t>(Rd<std::uint32_t>(p, kPartKind));
        g.state = static_cast<std::uint8_t>(Rd<std::uint32_t>(p, kPartState));
        const auto at = Rd<std::array<double, 3>>(arm, kArmAt);
        g.aims = Rd<std::uint8_t>(arm, kArmAims) != 0;
        if (g.aims) ToTruck(t.pos, t.rot, at.data(), g.at);
        if (g.aims && !net::Sound(g, m.fitted)) g.aims = false, std::fill(g.at, g.at + 3, 0.f);
        if (net::Sound(g, m.fitted)) m.list.push_back(g);
    }
    return m;
}

const char* StateText(int s) {
    constexpr const char* kText[] = {"folded", "idle", "fires", "hook out", "pulls in"};
    return s >= 0 && s < 5 ? kText[s] : "?";
}

bool TellYours(const void* truck, Time now) {
    const net::TruckGuns m = ReadYours(truck);
    bool changed = m.fitted != g_last.fitted || m.list.size() != g_last.list.size();
    if (changed && Line()) LOG("[truck-gun] your truck %p: fitted %02X, model %u, %zu weapon(s) with an arm", truck, m.fitted, Rd<std::uint32_t>(truck, kModel), m.list.size());
    for (std::size_t i = 0; i < m.list.size(); ++i) {
        const net::TruckGun& g = m.list[i];
        const int was = i < g_last.list.size() ? g_last.list[i].state : 0;
        if (was == g.state) continue;
        changed = true;
        const void* p = PartOf(truck, g.side);
        const auto target = Rd<std::uint64_t>(p, kPartTarget);
        if (Line())
            LOG("[truck-gun] yours, %s side, kind %u, weapon %u: %s -> %s, target %016llX (type %u), points %s %.1f %.1f %.1f from the truck, there %u",
                g.side ? "right" : "left", g.kind, Rd<std::uint16_t>(Rd<const void*>(p, kPartGun), kGunId), StateText(was), StateText(g.state),
                static_cast<unsigned long long>(target), static_cast<unsigned>(target >> 56), g.aims ? "at" : "nowhere", g.at[0], g.at[1], g.at[2],
                Rd<std::uint8_t>(Rd<const void*>(p, kPartArm), kArmThere));
    }
    g_last = m;
    if (session::Active() && session::PartnerConnected() && (changed || now - g_sent_ms >= (m.list.empty() ? 1000u : 100u)))
        g_sent_ms = now, session::PublishTruckGuns(m);
    return changed;
}

// Alone: what your truck did on the ride that the button "A copy of my truck drives my last ride again" shows again, by its moments.
struct Again {
    std::vector<net::TruckGuns> moments;
    std::vector<std::pair<std::size_t, net::Shot>> shots;
    std::size_t next_shot = 0;
};
std::mutex g_again_lock;  // its shots come from the game's bullet threads
Again g_again;
std::atomic<bool> g_alone{false};

// ---- Another player's truck ----
struct ShownArm {
    const void* part = nullptr;
    bool works = false, aims = false;
    double at[3] = {};
};
struct ShownTruck {
    const char* vehicle = nullptr;
    ShownArm arm[2];
};
std::mutex g_shown_lock;
std::vector<ShownTruck> g_shown;
std::atomic<bool> g_any{false};
std::atomic<unsigned> g_held_back{0};
bool g_harmless = false;  // both damage functions are hooked
bool g_quiet = false;     // the weapon part's two decisions are ours
bool g_off = false;       // a fault: nothing more is fitted in this game run

struct Theirs {
    net::TruckGuns told;
    Time told_ms = 0;
    bool have = false;
    const void* truck = nullptr;
    Time try_ms = 0, aim_ms[2] = {}, work_ms = 0, frame_ms = 0;
    int tries = 0;
    bool fitted_told = false, aim_told = false, idle_told = false, broke = false;
};
std::map<int, Theirs> g_theirs;

bool FindArm(const void* part, ShownArm* out) {
    if (!g_any.load(std::memory_order_relaxed)) return false;
    const char* truck = *reinterpret_cast<const char* const*>(static_cast<const char*>(part) + kPartTruck);
    std::lock_guard<std::mutex> l(g_shown_lock);
    for (const ShownTruck& s : g_shown) {
        if (s.vehicle != truck) continue;
        for (const ShownArm& a : s.arm)
            if (a.part == part) return *out = a, true;
        return *out = {}, true;  // a weapon that its driver's truck has not
    }
    return false;
}

// The weapon part asks each frame whether it may work, and while idle for a target. For another player's truck the first answer is its
// driver's and the second is always no: so it unfolds and folds as theirs, and never fires or hooks. The order an enemy's driver can give it
// (+0x178) is never given here.
using MayFn = bool(__fastcall*)(void* part);
using SearchFn = bool(__fastcall*)(void* part);
MayFn g_may = nullptr;
SearchFn g_search = nullptr;
bool __fastcall MayDetour(void* part) {
    ShownArm a;
    return FindArm(part, &a) ? a.works : g_may(part);
}
bool __fastcall SearchDetour(void* part) {
    ShownArm a;
    if (!FindArm(part, &a)) return g_search(part);
    // The arm turns by itself to the place it is given, at its own speed (0x1F98EC0).
    if (char* arm = Rd<char*>(part, kPartArm)) {
        if (a.aims) std::memcpy(arm + kArmAt, a.at, sizeof(a.at));
        arm[kArmAims] = a.aims;
    }
    return false;
}

// A bullet's damage and its "hit" messages (record, who, where, how much; the shooter is at +8, his entity + 0x20). One fired by another
// player's truck is only shown: its driver's game has judged it.
using DamageFn = void(__fastcall*)(const char* record, void* target, void* hit, float amount);
DamageFn g_damage = nullptr, g_damage_through = nullptr;
bool FromShown(const char* record) {
    if (!g_any.load(std::memory_order_relaxed)) return false;
    const char* shooter = *reinterpret_cast<const char* const*>(record + 8);
    std::lock_guard<std::mutex> l(g_shown_lock);
    if (!shooter || std::none_of(g_shown.begin(), g_shown.end(), [&](const ShownTruck& s) { return s.vehicle + 0x20 == shooter; })) return false;
    ++g_held_back;
    return true;
}
void __fastcall DamageDetour(const char* record, void* target, void* hit, float amount) {
    if (!FromShown(record)) g_damage(record, target, hit, amount);
}
void __fastcall DamageThroughDetour(const char* record, void* target, void* hit, float amount) {
    if (!FromShown(record)) g_damage_through(record, target, hit, amount);
}

// The model of weapon `id` is in memory. The truck's own maker does not ask, and faults without it.
void* CallResource(void* def) {
    __try {
        return reinterpret_cast<void*(__fastcall*)(void*)>(game::Get().weapon_resource)(def);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
bool Loaded(std::uint16_t id) {
    // The list of weapons, as weapon_create_by_id finds it: mov rbx, [rip + ...] at +2, the count at +0x30, the definitions at +0x38.
    const char* code = static_cast<const char*>(game::Get().weapon_create_by_id);
    if (!id || !code) return false;
    const void* list = Rd<const void*>(code + 9 + Rd<std::int32_t>(code, 5), 0);
    const auto n = Rd<std::int32_t>(list, 0x30);
    void* const* defs = Rd<void* const*>(list, 0x38);
    for (std::int32_t i = 0; defs && i < n && i < 4096; ++i)
        if (void* def = Rd<void*>(defs, 8 * std::size_t(i)); Rd<std::uint16_t>(def, 0x20) == id) return CallResource(def) != nullptr;
    return false;
}

// Why weapon `kind` cannot go on that side of this truck, or null. As the game's maker reads it (0x1F38550, 0x1F542F0).
const char* CannotFit(const void* truck, int side, int kind, std::uint16_t* id) {
    const void* ref = Rd<const void*>(truck, 0x68);
    const void* res = Rd<const void*>(Rd<const void*>(ref, 0), 0x20);
    if (Rd<std::uint32_t>(truck, kModel) != 1 || !Rd<const void*>(res, 0x198 + 8 * std::size_t(side))) return "a truck of this kind has no arms";
    const void* table = Rd<const void*>(res, 0xC0);
    const void* list = Rd<const void*>(table, 0x140);
    if (!list || kind + 4 >= Rd<std::int32_t>(table, 0x138)) return "its table has no such weapon";
    const void* part = Rd<const void*>(list, 8 * std::size_t(kind + 4));
    if (!game::IsClass(part, "DSVehicleWeaponPartsResource")) return "its table has something else there";
    *id = side ? Rd<std::uint16_t>(part, 0x32) : 0;
    if (!*id) *id = Rd<std::uint16_t>(part, 0x30);
    return Loaded(*id) ? nullptr : "that weapon is not loaded here";
}

bool CallFit(void* truck, std::uint32_t fitted) {
    __try {
        (*reinterpret_cast<void(__fastcall***)(void*, std::uint32_t)>(truck))[kFitSlot](truck, fitted);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Their truck gets the weapons its driver has. Only one made for them: a truck of your own world that follows them keeps what is on it.
void Fit(Theirs& t, void* truck, int player, Time now) {
    const auto have = Rd<std::uint32_t>(truck, kFitted), want = WithWeapons(have, t.told.fitted);
    if (have != want) {
        if (g_off || now - t.try_ms < 1000 || Rd<std::uint8_t>(truck, kPartsReady) != 1) return;
        t.try_ms = now;
        for (int side = 0; side < 2; ++side) {
            const int kind = net::FittedKind(t.told.fitted, side);
            std::uint16_t id = 0;
            const char* why = kind && kind != net::FittedKind(static_cast<std::uint8_t>(have), side) ? CannotFit(truck, side, kind, &id) : nullptr;
            if (!why) continue;
            if (++t.tries == 5) {
                LOG("[truck-gun] player %d's truck %p: weapon kind %d (%u) on side %d is not shown: %s", player + 1, truck, kind, id, side, why);
                selfcheck::Auto("truck-gun-fitted", false, "weapon kind %d (%u) on side %d: %s", kind, id, side, why);
            }
            return;
        }
        if (!CallFit(truck, want)) {
            g_off = true;
            LOG("[truck-gun] FAULT fitting %08X to player %d's truck %p: off for this game run", want, player + 1, truck);
            selfcheck::Auto("truck-gun-fitted", false, "a fault fitting %08X", want);
            return;
        }
        LOG("[truck-gun] player %d's truck %p: fitted %08X -> %08X", player + 1, truck, have, Rd<std::uint32_t>(truck, kFitted));
    }
    if (t.fitted_told || !t.told.fitted) return;
    t.fitted_told = true;
    bool ok = true;
    for (int side = 0; side < 2; ++side) {
        const int kind = net::FittedKind(t.told.fitted, side);
        const void* p = PartOf(truck, side);
        ok = ok && (kind ? p && Rd<int>(p, kPartKind) == kind && Rd<const void*>(p, kPartArmEntity) && Rd<const void*>(p, kPartGun) : !p);
    }
    selfcheck::Auto("truck-gun-fitted", ok, "player %d's truck has weapons %02X, here %02X, each with its arm and gun: %d", player + 1, t.told.fitted,
                    Rd<std::uint8_t>(truck, kFitted), ok);
}

// What the truck here does, against its driver's.
void Check(Theirs& t, const ShownTruck& s, int player, Time now) {
    const Time step = t.frame_ms ? std::min<Time>(now - t.frame_ms, 100) : 0;
    t.frame_ms = now;
    bool theirs_works = false;
    for (int side = 0; side < 2; ++side) {
        const ShownArm& a = s.arm[side];
        if (!a.part) continue;
        const int state = Rd<int>(a.part, kPartState);
        if (state > 1 && !std::exchange(t.broke, true))
            selfcheck::Auto("truck-gun-idle", false, "the weapon on player %d's truck here works by itself: %s", player + 1, StateText(state));
        for (const net::TruckGun& g : t.told.list) theirs_works |= a.works && g.side == side && g.state >= 2;
        t.aim_ms[side] = a.works && a.aims && state == 1 ? t.aim_ms[side] + step : 0;
        if (t.aim_told || t.aim_ms[side] < 500) continue;
        const bool there = Rd<std::uint8_t>(Rd<const void*>(a.part, kPartArm), kArmThere) != 0;
        if (!there && t.aim_ms[side] < 6000) continue;
        t.aim_told = true;
        selfcheck::Auto("truck-gun-aim", there, "player %d's %s arm %s where its driver's points, after %.1f s", player + 1, side ? "right" : "left",
                        there ? "points" : "does not point", t.aim_ms[side] / 1000.0);
    }
    if (theirs_works) t.work_ms += step;
    if (t.idle_told || t.broke || t.work_ms < 2000) return;
    t.idle_told = true;
    selfcheck::Auto("truck-gun-idle", true, "player %d's weapon worked for 2 s, the one here only showed it", player + 1);
}

void ShowTheirs(int player, Theirs& t, void* truck, bool own, Time now, std::vector<ShownTruck>& out) {
    if (truck != t.truck) {
        net::TruckGuns told = std::move(t.told);
        const Time ms = t.told_ms;
        t = Theirs{};
        t.told = std::move(told), t.told_ms = ms, t.have = true, t.truck = truck;
    }
    if (!own && t.have) Fit(t, truck, player, now);
    ShownTruck s;
    s.vehicle = static_cast<const char*>(truck);
    game::WorldTransform at{};
    const bool placed = game::GetWorldTransform(truck, &at);
    for (int side = 0; side < 2; ++side) {
        const void* p = PartOf(truck, side);
        if (!p) continue;
        ShownArm& a = s.arm[side];
        a.part = p;
        const net::TruckGun* g = Told(t.told, now > t.told_ms ? now - t.told_ms : 0, side, Rd<int>(p, kPartKind));
        a.works = placed && t.have && g;
        a.aims = a.works && g->aims;
        if (a.aims) FromTruck(at.pos, at.rot, g->at, a.at);
    }
    Check(t, s, player, now);
    out.push_back(s);
}

}  // namespace

void* GunOf(const void* truck, int side) { return Rd<void*>(PartOf(truck, side), kPartGun); }

void Install() {
    if constexpr (!kDevTools) return;
    const auto& a = game::Get();
    g_quiet = a.truck_weapon_may && a.truck_weapon_search && hooks::Create("truck_weapon_may", reinterpret_cast<MayFn>(a.truck_weapon_may), &MayDetour, &g_may) &&
              hooks::Create("truck_weapon_search", reinterpret_cast<SearchFn>(a.truck_weapon_search), &SearchDetour, &g_search);
    g_harmless = a.bullet_damage && a.bullet_damage_through &&
                 hooks::Create("bullet_damage", reinterpret_cast<DamageFn>(a.bullet_damage), &DamageDetour, &g_damage) &&
                 hooks::Create("bullet_damage_through", reinterpret_cast<DamageFn>(a.bullet_damage_through), &DamageThroughDetour, &g_damage_through);
    LOG("[truck-gun] weapons on trucks: shown on the others' trucks %d, their shots %d", g_quiet, g_harmless);
}

void Tick(Time now) {
    if constexpr (!kDevTools) return;
    void* const yours = vehicleprobe::YourTruck();
    g_yours = static_cast<const char*>(yours);
    g_alone = !session::PartnerConnected();
    if (yours) TellYours(yours, now);
    else g_last = {};
    if (!g_quiet) return;
    const vehicleprobe::Again again = vehicleprobe::LastRide();
    const int me = session::MyPlayer();
    std::vector<ShownTruck> shown;
    std::vector<net::Shot> due;
    if (!again.plays) {
        std::lock_guard<std::mutex> l(g_again_lock);
        if (again.kept < g_again.moments.size()) g_again = {};  // another ride
        while (yours && g_again.moments.size() < again.kept) g_again.moments.push_back(g_last);
        g_again.next_shot = 0;
    }
    for (int player = 0; player < session::kMaxPlayers; ++player) {
        const bool pretended = again.plays && player == vehicleprobe::kPretended;
        if (!pretended && player == me) continue;
        Theirs& t = g_theirs[player];
        if (net::TruckGuns m; session::TakeTruckGuns(player, &m)) t.told = std::move(m), t.told_ms = now, t.have = true;
        if (pretended) {
            std::lock_guard<std::mutex> l(g_again_lock);
            if (again.at < g_again.moments.size()) t.told = g_again.moments[again.at], t.told_ms = now, t.have = true;
            while (g_again.next_shot < g_again.shots.size() && g_again.shots[g_again.next_shot].first <= again.at)
                due.push_back(g_again.shots[g_again.next_shot++].second);
        }
        bool own = false;
        void* truck = vehicleprobe::TheirTruck(player, &own);
        if (truck) ShowTheirs(player, t, truck, own, now, shown);
        else if (t.truck) t = Theirs{};
    }
    {
        std::lock_guard<std::mutex> l(g_shown_lock);
        g_shown = std::move(shown);
        g_any = !g_shown.empty();
    }
    for (const net::Shot& s : due) Shot(vehicleprobe::kPretended, s);
}

bool OnBullet(const void* shooter, unsigned gun, const void* record) {
    if constexpr (!kDevTools) return false;
    const char* yours = g_yours.load();
    if (!yours || shooter != yours + 0x20) return false;
    if (!Mounted(static_cast<std::uint16_t>(gun))) {
        static std::atomic<unsigned> s_last{0};
        if (s_last.exchange(gun) != gun) LOG("[truck-gun] your truck fired weapon %u: not one the others are shown", gun);
        return false;
    }
    static std::atomic<unsigned> s_n{0};
    if (const unsigned n = ++s_n; n <= 3 || n % 100 == 0) LOG("[truck-gun] bullet %u of your truck's weapon %u: the truck is its shooter", n, gun);
    if (net::Shot s; g_alone && shots::ReadShot(record, &s)) {
        std::lock_guard<std::mutex> l(g_again_lock);
        if (!g_again.moments.empty() && g_again.moments.size() < 1800)  // the ride is kept for a minute (vehicleprobe.cpp)
            g_again.shots.push_back({g_again.moments.size() - 1, s});
    }
    return true;
}

void Shot(int player, const net::Shot& told) {
    if constexpr (!kDevTools) return;
    static int s_logs = 0;
    const char* what = nullptr;
    bool own = false;
    void* truck = vehicleprobe::TheirTruck(player, &own);
    void* part = truck ? PartOf(truck, SideOf(told.Gun())) : nullptr;
    void* gun = Rd<void*>(part, kPartGun);
    game::WorldTransform at{}, muzzle{};
    const auto state = game::ReadGameState();
    if (!truck) what = "their truck is not here";
    else if (state.cutscene || state.loading) return;
    else if (!g_harmless) what = "a shown shot could hurt: a function of the game was not found";
    else if (!gun || Rd<std::uint16_t>(gun, kGunId) != told.Gun()) what = own ? "your own truck stands in for theirs and has not that gun" : "their truck has not that gun here";
    else if (!game::GetWorldTransform(truck, &at) || !game::GetWorldTransform(gun, &muzzle)) what = "their gun has no place";
    else if (std::hypot(told.Start(0) - at.pos[0], told.Start(1) - at.pos[1], told.Start(2) - at.pos[2]) > 60) what = "their truck is elsewhere here";
    net::Shot s = told;
    double start[3] = {told.Start(0), told.Start(1), told.Start(2)};
    if (!what) {
        // Out of the gun that is seen, one metre along its way: the truck here is a little behind its driver's.
        const double v = std::hypot(told.Velocity(0), told.Velocity(1), told.Velocity(2));
        for (int i = 0; i < 3 && v > 1; ++i) s.Set<double>(0x78 + 8 * i, start[i] = muzzle.pos[i] + told.Velocity(i) / v);
        what = shots::FireFrom(s, truck, gun);
    }
    const bool fired = std::strcmp(what, shots::kFired) == 0;
    if (s_logs++ < 40) LOG("[truck-gun] player %d's truck fired weapon %u from %.1f %.1f %.1f: %s; %u hit(s) held back so far", player + 1, told.Gun(), start[0], start[1], start[2], what, g_held_back.load());
    selfcheck::Auto("truck-gun-shots", fired, "player %d's truck, weapon %u: %s", player + 1, told.Gun(), what);
    if (fired) selfcheck::Ask("truck-gun-shots", "%s fires its machine gun: do you see it turn and shoot, and hear it?",
                              player == vehicleprobe::kPretended && !session::PartnerConnected() ? "The copy of your truck" : (session::DisplayName(player) + "'s truck").c_str());
}

}  // namespace ds2coop::truckguns
