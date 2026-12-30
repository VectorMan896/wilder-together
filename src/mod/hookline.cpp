#include "mod/hookline.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hookline_rules.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/truckguns.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/weapons.hpp"

namespace ds2coop::hookline {
namespace {

using Guid = std::array<std::uint8_t, 16>;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}
template <class T>
void Wr(void* p, std::size_t off, const T& v) { game::WriteMemory(static_cast<char*>(p) + off, &v, sizeof(v)); }

constexpr const char* kGunPart = "DSStickyGunBehaviorComponent";
constexpr std::size_t kGunId = 0x2188;                                    // DSWeaponEntity
constexpr std::size_t kPartAmmo = 0x5B0, kPartHook = 0x730;               // of the gun's part: its ammo (+0x10 the definition), the hook that is out (+ 0x20)
// DSStickyGunBulletEntity. kLaunched is what a launch (0x1FE4480) puts there from the gun: null in one that was never launched.
constexpr std::size_t kLines = 0x330, kLaunched = 0x350, kFlight = 0x480, kCaught = 0x558, kAimedAt = 0x560, kLine = 0x598, kGunEnd = 0x5E0;
constexpr std::size_t kPointSize = 0xD0, kPointAt = 0x50;

using UpdateFn = void(__fastcall*)(char* hook, const void* message);
using MoveFn = void(__fastcall*)(char* mover, float dt);
UpdateFn g_update = nullptr;
MoveFn g_move = nullptr;
bool g_on = false;  // both are hooked, and nothing went wrong yet

// A hook that was never launched is one of ours: the game launches its own in the call that makes it (0x1FF7E60). Its update would take it
// away again (it has no gun) or catch cargo; its mover looks for what it hits.
bool Shown(const char* hook) { return !*reinterpret_cast<void* const*>(hook + kLaunched); }
std::atomic<const char*> g_stays{nullptr};  // one that was taken away and is still there: its own update takes a hook without a gun out (0x1FE65B2)
void __fastcall UpdateDetour(char* hook, const void* message) {
    if (!Shown(hook) || hook == g_stays.load(std::memory_order_relaxed)) return g_update(hook, message);
    // All that is left of its update: the marks it sets each frame before anything else, so that it is drawn anew (0x1FE4FD5, 0x1201A0).
    auto* flags = reinterpret_cast<volatile long long*>(hook + 0x98);
    _InterlockedOr64(flags, 0x2000000);
    if (!(*flags & 0x8000000010)) _InterlockedOr64(flags, 0x10);
}
void __fastcall MoveDetour(char* mover, float dt) {
    const char* hook = *reinterpret_cast<const char* const*>(mover + 0x48);
    if (!hook || !Shown(hook)) g_move(mover, dt);
}

void Fault(const char* where) {
    g_on = false;
    LOG("[hook] FAULT %s: off for this game run", where);
    selfcheck::Auto("hook-line", false, "a fault %s", where);
}

// The place of the gun's muzzle: the part's own function, which the game's hook asks for the end of its line (vtable +0x188, 0x2029520).
bool Muzzle(void* part, game::WorldTransform* out) {
    __try {
        (*reinterpret_cast<void*(__fastcall***)(void*, game::WorldTransform*)>(part))[0x188 / 8](part, out);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// The model of the gun's hook: null while it is not loaded.
bool ResourceOf(void* part, void** out) {
    __try {
        void* ammo = Rd<void*>(Rd<void*>(part, kPartAmmo), 0x10);
        *out = ammo ? reinterpret_cast<void*(__fastcall*)(void*)>(game::Get().ammo_resource)(ammo) : nullptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
// Room for the line's points, from the game's own memory: it frees them with the hook.
bool Reserve(char* hook) {
    const char* site = static_cast<const char*>(game::Get().hook_points);  // mov edx, 0x14; lea rcx, [rdi+0x598]; call
    __try {
        return reinterpret_cast<bool(__fastcall*)(void*, int)>(const_cast<char*>(site) + 17 + *reinterpret_cast<const std::int32_t*>(site + 13))(hook + kLine, kPoints);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* PartOf(void* gun) { return gun ? game::FindComponent(gun, kGunPart) : nullptr; }

// Still that entity, and not being removed (as creatures.cpp).
bool Lives(const void* e, const Guid& id) {
    return e && game::IsKindOf(e, ".?AVEntity@@") && Rd<Guid>(e, 0x10) == id && !(Rd<std::uint64_t>(e, 0x98) >> 29 & 1);
}

// ---- Yours ----

void Read(void* gun, int from, std::vector<net::Hook>* out) {
    const char* ref = Rd<const char*>(PartOf(gun), kPartHook);
    void* hook = ref ? const_cast<char*>(ref) - 0x20 : nullptr;
    game::WorldTransform at{};
    if (!hook || !game::IsClass(hook, "DSStickyGunBulletEntity") || Rd<std::uint64_t>(hook, 0x98) >> 29 & 1 || !game::GetWorldTransform(hook, &at)) return;
    net::Hook h;
    h.from = static_cast<std::uint8_t>(from), h.gun = Rd<std::uint16_t>(gun, kGunId);
    std::copy_n(at.pos, 3, h.pos), std::copy_n(at.rot, 9, h.rot);
    if (net::Sound(h)) out->push_back(h);
}

std::vector<net::Hook> g_yours;
std::vector<std::vector<net::Hook>> g_ride;  // alone: those of your truck on the ride "A copy of my truck drives my last ride again" shows

void TellYours(void* you, Time now) {
    static Time s_sent = 0, s_last = 0;
    std::vector<net::Hook> mine;
    if (you) Read(game::HeldWeapon(you), 0, &mine);
    if (void* truck = vehicleprobe::YourTruck())
        for (int side = 0; side < 2; ++side) Read(truckguns::GunOf(truck, side), 1 + side, &mine);
    const bool changed = mine.size() != g_yours.size();
    if (changed) LOG("[hook] yours: %zu out%s", mine.size(), mine.empty() ? "" : (", gun " + std::to_string(mine.back().gun)).c_str());
    g_yours = std::move(mine);
    if (!g_yours.empty()) s_last = now;
    // When it is gone that is told for a while too: a message can be lost.
    if (!s_last || now - s_last > 500 || (!changed && now - s_sent < kEveryMs) || !session::Active() || !session::PartnerConnected()) return;
    s_sent = now;
    session::PublishHooks({0, g_yours});
}

// ---- Another player's ----

struct Theirs {  // one hook
    net::Hook told;
    Time told_ms = 0;
    bool out = false;                  // theirs is out
    double from[3] = {}, at[3] = {};   // drawn: when the newest place came, and now
    void* entity = nullptr;
    Guid id{};
    Time made = 0, removed = 0, try_ms = 0;
    double drawn = 0, real = 0;        // the line's length, as the game drew it and as it is
    bool fits = false, why_told = false, caught = false, gone_told = false;
};
constexpr int kAlone = session::kMaxPlayers;  // your own, on the body that follows you (F10) and on the copy of your truck
Theirs g_theirs[session::kMaxPlayers + 1][net::kHooksMax];

// The body of this slot can be seen: not in the room, nor hidden. Under a worn character it is hidden all the time: that one is seen.
void* SeenBody(int slot) {
    void* body = slot > 0 && !puppet::InRoom(slot) ? game::BodyInSlot(slot) : nullptr;
    std::uint8_t character[16], pieces;
    bool scene = false;
    if (!body || !game::EntityVisible(body)) return nullptr;
    return !game::EntityHiddenOverride(body) || (puppet::WornCharacter(slot, character, &scene, &pieces) && !scene) ? body : nullptr;
}
// That player is here now: not loading, in a scene, on another map or silent.
bool Present(int player, Time now) {
    if (player == session::MyPlayer() || !session::PlayerConnected(player)) return false;
    const session::PartyPeer p = session::ReadParty(player);
    return p.pose_ms && now <= p.pose_ms + 1250 && (p.pose.flags & ~net::Pose::kSeated) == net::Pose::kHasEntity && !p.status.cinematic &&
           !net::OtherMap(p.pose.area, game::CurrentArea());
}
int SlotOf(int player) {
    if (player != kAlone) return session::MyPlayer() >= 0 ? bodies::SlotOfPlayer(player + 1, session::MyPlayer() + 1) : 0;
    for (int slot = 1; slot < bodies::kSlots; ++slot)
        if (puppet::FollowsYou(slot) && game::BodyInSlot(slot)) return slot;
    return 0;
}
// Their gun here, or null.
void* GunOf(int player, const net::Hook& h) {
    void* gun = nullptr;
    if (h.from) {
        bool own = false;
        void* truck = vehicleprobe::TheirTruck(player == kAlone ? vehicleprobe::kPretended : player, &own);
        gun = truck && game::EntityVisible(truck) ? truckguns::GunOf(truck, h.from - 1) : nullptr;
    } else if (const int slot = SlotOf(player); SeenBody(slot)) {
        gun = game::BodyGun(slot, h.gun);
    }
    return gun && Rd<std::uint16_t>(gun, kGunId) == h.gun ? gun : nullptr;
}

const char* Make(Theirs& t, void* part, const game::WorldTransform& at, Time now) {
    void* resource = nullptr;
    if (!ResourceOf(part, &resource)) return Fault("asking for the hook's model"), nullptr;
    if (!resource) return "its model is not loaded";
    game::PlayerSlots slots;  // nothing its start does may stay on your player
    game::SavePlayerSlots(&slots);
    void* e = game::CreateEntity(resource, at);
    game::RestorePlayerSlots(slots, "when a hook was made");
    if (!e) return "it was not made";
    t.entity = e, t.id = Rd<Guid>(e, 0x10), t.made = now, t.drawn = t.real = 0, t.fits = t.caught = false;
    char* hook = static_cast<char*>(e);
    game::SetEntityCollision(e, false);  // it must not push anything
    if (!game::IsClass(e, "DSStickyGunBulletEntity") || Rd<void*>(e, kLaunched) || game::EntityCollision(e) || !Reserve(hook) || !Rd<char*>(e, kLine + 8)) {
        game::RemoveEntity(e, false);
        t.removed = now;
        return Fault("making it"), nullptr;
    }
    static const std::uint8_t kZero[kPoints * kPointSize] = {};
    game::WriteMemory(Rd<char*>(e, kLine + 8), kZero, sizeof(kZero));
    return nullptr;
}

void Place(Theirs& t, const game::WorldTransform& at, const game::WorldTransform& muzzle) {
    game::PlaceEntity(t.entity, at);
    // As the game's: the line ends 0.25 m inside the muzzle (0x1FE5077).
    double end[3];
    for (int i = 0; i < 3; ++i) end[i] = muzzle.pos[i] - 0.25 * muzzle.rot[3 + i];
    float line[kPoints][3];
    Line(at.pos, end, line);
    char* points = Rd<char*>(t.entity, kLine + 8);
    for (int i = 0; i < kPoints; ++i) Wr(points, i * kPointSize + kPointAt, std::array<float, 4>{line[i][0], line[i][1], line[i][2], line[i][2]});
    Wr(t.entity, kGunEnd, std::array<float, 4>{float(end[0]), float(end[1]), float(end[2]), float(end[2])});
    Wr(t.entity, kLine, kPoints);  // last: from now on its pose is made (0x1FE6930)
    t.real = Apart(at.pos, end);
}

// The length of the line in the model's pose, as the game made it from those points: joint 3 on, each its place from the one before.
double Drawn(const void* hook) {
    const char* model = Rd<const char*>(hook, 0xC8);
    const auto which = Rd<std::uint32_t>(model, 0x230);
    if (which > 1) return 0;
    const int joints = std::clamp(Rd<int>(Rd<void*>(model, 0xF0 + 0xB0 * which), 0x30), 0, 256);
    const char* pose = Rd<const char*>(model, 0x100 + 0xB0 * which);
    double sum = 0;
    for (int i = 3; i < joints; ++i) {
        const auto at = Rd<std::array<float, 3>>(pose, 0x30 * std::size_t(i) + 0x10);
        sum += std::hypot(at[0], at[1], at[2]);
    }
    return sum;
}

std::string Whose(int player) { return player == kAlone ? "your own, on the copy" : "player " + std::to_string(player + 1) + "'s"; }

void Remove(int player, Theirs& t, Time now) {
    game::RemoveEntity(t.entity, false);
    t.removed = now;
    const Time life = now - t.made;
    LOG("[hook] %s hook (gun %u) taken away after %llu ms; its line was %.1f m, drawn %.1f m", Whose(player).c_str(), t.told.gun, life, t.real, t.drawn);
    if (t.caught) return;
    selfcheck::Auto("hook-line-idle", true, "%s hook was only shown for %llu ms: it caught nothing", Whose(player).c_str(), life);
    // A line that was drawn, but never as long as it is, is wrong. One the game never drew can have been out of your sight.
    if (t.fits || (t.drawn > 0 && life >= 500))
        selfcheck::Auto("hook-line", t.fits, "%s hook flew here, its line drawn %.1f m long between hook and gun, %.1f m apart", Whose(player).c_str(), t.drawn, t.real);
    if (t.fits) selfcheck::Ask("hook-line", "%s: did you see the hook fly, and the line between it and the gun, until it was back?",
                               player == kAlone ? "The copy fires the sticky gun as you do" : (session::DisplayName(player) + " fired the sticky gun").c_str());
}

void Show(int player, Theirs& t, bool may, Time now) {
    if (t.removed) {  // taken away: is it gone?
        const bool there = Lives(t.entity, t.id);
        if (there && now - t.removed <= 1000) return;
        if (!t.gone_told) selfcheck::Auto("hook-line-gone", !there, "%s hook %s", Whose(player).c_str(), there ? "STAYS here" : "is gone here too");
        if ((t.gone_told = there)) return g_stays.store(static_cast<const char*>(t.entity));
        const char* was = static_cast<const char*>(t.entity);
        g_stays.compare_exchange_strong(was, nullptr);
        t.entity = nullptr, t.removed = 0;
    }
    if (t.entity && !Lives(t.entity, t.id)) t.entity = nullptr;  // a load took it
    game::WorldTransform muzzle{}, at{};
    void* part = may && t.out && g_on ? PartOf(GunOf(player, t.told)) : nullptr;
    if (part && !Muzzle(part, &muzzle)) Fault("asking for the muzzle"), part = nullptr;
    if (!t.entity && part) std::copy_n(muzzle.pos, 3, t.from);  // it comes out of the gun that is seen
    Between(t.from, t.told.pos, now - t.told_ms, t.at);
    std::copy_n(t.at, 3, at.pos), std::copy_n(t.told.rot, 9, at.rot);
    if (!part || Apart(t.told.pos, muzzle.pos) > kFarthest) {
        if (t.entity) Remove(player, t, now);
        else if (t.out && may && g_on && !std::exchange(t.why_told, true))
            LOG("[hook] %s hook (gun %u, from %u) is not shown: %s", Whose(player).c_str(), t.told.gun, t.told.from, part ? "too far from their gun here" : "their gun is not here");
        return;
    }
    if (!t.entity) {
        if (now - t.try_ms < 500) return;
        t.try_ms = now;
        if (const char* why = Make(t, part, at, now)) {
            if (!std::exchange(t.why_told, true)) selfcheck::Auto("hook-line", false, "%s hook (gun %u) is not shown: %s", Whose(player).c_str(), t.told.gun, why);
            return;
        }
        if (!g_on) return;
        LOG("[hook] %s hook (gun %u, from %u) is shown: %p", Whose(player).c_str(), t.told.gun, t.told.from, t.entity);
    }
    if (const double drawn = Drawn(t.entity); drawn > 0 && !t.fits) t.drawn = drawn, t.fits = t.real > 1 && AsLong(drawn, t.real);
    if (Rd<void*>(t.entity, kCaught) || Rd<void*>(t.entity, kAimedAt) || Rd<std::uint64_t>(t.entity, kFlight) || Rd<int>(t.entity, kLines) || game::EntityCollision(t.entity)) {
        t.caught = true, g_on = false;
        selfcheck::Auto("hook-line-idle", false, "%s hook works by itself or is solid here: off for this game run", Whose(player).c_str());
        return Remove(player, t, now);
    }
    Place(t, at, muzzle);
}

void Told(int player, const std::vector<net::Hook>& list, Time now) {
    for (std::uint8_t from = 0; from < net::kHooksMax; ++from) {
        Theirs& t = g_theirs[player][from];
        const auto h = std::find_if(list.begin(), list.end(), [&](const net::Hook& x) { return x.from == from; });
        if (h == list.end()) {
            t.out = t.why_told = false;
            continue;
        }
        std::copy_n(t.at, 3, t.from);
        t.told = *h, t.told_ms = now, t.out = true;
    }
}

}  // namespace

void Install() {
    if constexpr (!kDevTools) return;
    const auto& a = game::Get();
    g_on = a.ammo_resource && a.hook_points && a.hook_update && a.hook_move &&
           hooks::Create("hook_update", reinterpret_cast<UpdateFn>(a.hook_update), &UpdateDetour, &g_update) &&
           hooks::Create("hook_move", reinterpret_cast<MoveFn>(a.hook_move), &MoveDetour, &g_move);
    LOG("[hook] the others' sticky hooks: %s", g_on ? "shown" : "a function was not found, off");
}

void Tick(void* local_entity, Time now) {
    if constexpr (!kDevTools) return;
    const game::GameState state = game::ReadGameState();
    if (!local_entity || state.loading) return;  // a load takes them itself; what is left goes after it
    TellYours(local_entity, now);
    const vehicleprobe::Again again = vehicleprobe::LastRide();
    if (!again.plays) {
        if (again.kept < g_ride.size()) g_ride.clear();  // another ride
        while (vehicleprobe::YourTruck() && g_ride.size() < again.kept) g_ride.push_back(g_yours);
    }
    const bool alone = !session::PartnerConnected();
    static Time s_alone = 0;
    for (int player = 0; player <= kAlone; ++player) {
        bool may = !state.cutscene;
        if (player == kAlone) {
            may = may && alone;
            if (now - s_alone >= kEveryMs) {  // as often as it would be told
                s_alone = now;
                std::vector<net::Hook> list;
                for (const net::Hook& h : g_yours)
                    if (!h.from) list.push_back(h);
                if (again.plays && again.at < g_ride.size())
                    for (const net::Hook& h : g_ride[again.at])
                        if (h.from) list.push_back(h);
                Told(player, list, now);
            }
        } else {
            may = may && Present(player, now);
            if (net::Hooks m; session::TakeHooks(player, &m)) Told(player, m.list, now);
        }
        for (Theirs& t : g_theirs[player]) {
            if (now - t.told_ms > kFreshMs) t.out = false;
            Show(player, t, may, now);
        }
    }
}

}  // namespace ds2coop::hookline
