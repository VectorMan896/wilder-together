// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: a passenger is saved on foot beside the truck (world_vehicles.cpp, ride_rules.hpp). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/passenger.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/prompts.hpp"
#include "mod/resthands.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/weapons.hpp"
#include "mod/worldslot.hpp"

namespace ds2coop::passenger {
namespace {

// The player's mover (entity +0xC0) while it is attached to a vehicle. Place = helper x offset x inverse(your own joint), worked out by
// every step from the offset as it stands. While you get out the game sets its own offset again every frame.
constexpr std::size_t kMover = 0xC0, kMode = 0x2E0, kAttach = 0x7F0, kOffsetMove = 0x870, kVehicle = 0x998, kHelper = 0xA70;
constexpr std::uint8_t kAttached = 2;

using Move = std::array<float, 3>;

std::atomic<float> g_shift[3];
std::atomic<void*> g_carried{nullptr};
std::atomic<unsigned long long> g_off_ms{0};  // a passenger began to get out: the hands go back
std::atomic<void*> g_mover{nullptr};  // yours while its seat is moved
std::mutex g_add_lock;
Move g_add{};
bool g_hooked = false;
std::atomic<unsigned long long> g_out_ms{0};  // you asked to get out; 0: not, or you are on your way

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// On a job thread. The offset is moved only for the step itself, so the game never finds another one than its own.
using StepFn = void*(__fastcall*)(void* mover, float dt, void* a3, void* a4);
StepFn g_step = nullptr;
void* __fastcall StepDetour(void* mover, float dt, void* a3, void* a4) {
    if (!mover || mover != g_mover.load(std::memory_order_acquire)) return g_step(mover, dt, a3, a4);
    Move add;
    {
        std::lock_guard<std::mutex> l(g_add_lock);
        add = g_add;
    }
    auto& at = *reinterpret_cast<Move*>(static_cast<char*>(mover) + kOffsetMove);
    const Move own = at;
    for (int k = 0; k < 3; ++k) at[k] += add[k];
    void* out = g_step(mover, dt, a3, a4);
    at = own;
    return out;
}

// What your buttons ask of the vehicle, each frame. A passenger's ask nothing: the step is left out, or a jump would begin.
using DrivingFn = void(__fastcall*)(void* driving, float dt);
DrivingFn g_driving = nullptr;
void __fastcall DrivingDetour(void* driving, float dt) {
    void* const carried = g_carried.load(std::memory_order_acquire);
    if (!carried || *reinterpret_cast<void**>(static_cast<char*>(driving) + 0x30) != carried || OutRefused()) return g_driving(driving, dt);
    reinterpret_cast<void(__fastcall*)(void*)>(game::Get().vehicle_driving_reset)(driving);
    // Its glow, sound and camera while the driver boosts (docs/re/vehicles.md, "The boost"). The throttle stays 0: no push.
    const bool boost = vehicleprobe::Boosts(carried);
    if (boost) *reinterpret_cast<float*>(static_cast<char*>(driving) + 0x14) = 1.5f;
    static std::atomic<bool> s_boost{false};
    if (s_boost.exchange(boost) != boost) LOG("[passenger] the driver's boost: %s", boost ? "on" : "off");
}

// The side you get in from. The way in on the left ends on the passenger's seat without the driver's seat coming down.
using OnSideFn = char(__fastcall*)(void* state, void* vehicle);
OnSideFn g_on_side = nullptr;
char __fastcall OnSideDetour(void* state, void* vehicle) {
    const char side = g_on_side(state, vehicle);
    if (!prompts::RideAsked() && !g_carried.load()) return side;
    LOG("[passenger] getting in: the game says side %d, used 0", side);
    return 0;
}

// The side you get out to: the game's own wish for one, which it still checks for room.
using OffSideFn = char(__fastcall*)(void* plugin);
OffSideFn g_off_side = nullptr;
char** g_player_system = nullptr;
constexpr std::size_t kOutOrder = 0x2264BC, kOutSide = 0x2264C0, kOutHow = 0x2264C4;  // the game's order to get out (0xD9B790)
constexpr unsigned long long kRefusedMs = 600, kGiveUpMs = 2500;
char __fastcall OffSideDetour(void* plugin) {
    char* const system = *g_player_system;
    if (!g_carried.load() || !system) return g_off_side(plugin);
    auto& wished = *reinterpret_cast<std::uint8_t*>(system + kOutOrder);
    auto& wish = *reinterpret_cast<std::int32_t*>(system + kOutSide);
    const auto was_wished = wished;
    const auto was = wish;
    wished = 1, wish = 0;
    const char side = g_off_side(plugin);
    wished = was_wished, wish = was;
    g_out_ms = 0;
    LOG("[passenger] getting out: side %d", side);
    if (side >= 0) g_off_ms = GetTickCount64();
    return side;
}

// The game takes its order back itself once you are out; ours does not stay up when you got out otherwise or not at all.
void TickOut(void* vehicle, unsigned long long now) {
    static bool s_ordered = false, s_told = false;
    char* const system = g_player_system ? *g_player_system : nullptr;
    if (!system) return void(g_out_ms = 0);
    const auto order = [&](bool on) {
        *reinterpret_cast<std::int32_t*>(system + kOutSide) = on ? 0 : -1;
        *reinterpret_cast<std::int32_t*>(system + kOutHow) = on ? 0 : -1;
        *reinterpret_cast<std::uint8_t*>(system + kOutOrder) = on;
        s_ordered = on;
    };
    const auto asked = g_out_ms.load();
    if (!vehicle || (asked && now > asked + kGiveUpMs)) {
        if (asked && vehicle) LOG("[passenger] getting out: given up");
        g_out_ms = 0;
        if (s_ordered) order(false);
        return;
    }
    if (!asked) return;
    if (!s_ordered) order(true), s_told = false;
    if (s_told || !OutRefused()) return;
    s_told = true;
    // What the game looks at before it lets you out (0xF93A30).
    const char* const body = Rd<const char*>(vehicle, 0x340);
    const char* const state = Rd<const char*>(vehicle, 0x21C0);
    LOG("[passenger] getting out: refused for %llu ms; jump %.2f, +B34 %.2f, body +4C8 %d, its speed %.1f, state %d; the truck is left alone", kRefusedMs, Rd<float>(vehicle, 0xBC0),
        Rd<float>(vehicle, 0xB34), Rd<int>(body, 0x4C8), Rd<float>(body, 0x120), Rd<std::uint8_t>(Rd<const char*>(state, 0x60), 0x3B));
}

// Your place in a save. Read back it would put you in the vehicle: a passenger in the driver's seat, and a guest who loads the copy of the
// host's world in the host's own truck.
using WriteFn = void(__fastcall*)(void* system, char* record);
WriteFn g_write = nullptr;
std::atomic<void*> g_sat{nullptr};
void __fastcall WriteDetour(void* system, char* record) {
    g_write(system, record);
    void* const vehicle = g_sat.load(std::memory_order_acquire);
    auto& in = *reinterpret_cast<std::uint64_t*>(record + 0x620);
    game::WorldTransform truck{};
    if (!vehicle || in == ~0ull || !(vehicle == g_carried.load() || worldslot::Copying()) || !game::GetWorldTransform(vehicle, &truck)) return;
    in = ~0ull;
    auto& at = *reinterpret_cast<game::WorldTransform*>(record + 0x28);
    OnFoot(truck.pos, truck.rot, at.pos, at.rot);
    LOG("[passenger] saved on foot beside the vehicle at %.1f %.1f %.1f", at.pos[0], at.pos[1], at.pos[2]);
}

struct Ride {
    unsigned long long in = 0;               // got in
    void* mover = nullptr;
    void* vehicle = nullptr;
    unsigned long long since = 0, line = 0;  // since: the seat is moved
    float moved = 0;                         // to the right, in the last frame
    bool seated = false;                     // was where it should be
    bool held = false, lost = false;         // said
    unsigned long long hands = 0;            // the last look at the hands
    float armed = 0;                         // 0 to 1, in 250 ms: something is in them
} g_ride;

}  // namespace

void* Sits(void* local_entity, game::WorldTransform* vehicle, std::array<float, 3>* sway) {
    char* const mover = Rd<char*>(local_entity, kMover);
    char* const link = Rd<char*>(mover, kVehicle);
    void* const v = link ? link - 0x20 : nullptr;
    const auto attach = Rd<std::uint8_t>(mover, kAttach);
    const bool truck = attach && game::IsKindOf(v, ".?AVDSVehicleTruck@@");
    if (!truck && !(attach && game::IsKindOf(v, ".?AVDSVehicleMotorbike@@"))) return nullptr;
    if (!game::GetWorldTransform(v, vehicle)) return nullptr;
    *sway = {};
    if (truck && attach == kAttached) {
        const auto seat = Rd<game::WorldTransform>(mover, kHelper);
        *sway = Sway(OnTruck(vehicle->pos, vehicle->rot, seat.pos, seat.rot).at);
    }
    return v;
}

void Install() {
    const auto& a = game::Get();
    if (!a.mover_attach_step || !a.vehicle_driving_update || !a.vehicle_driving_reset) return;
    hooks::Create("mover_attach_step", reinterpret_cast<StepFn>(a.mover_attach_step), &StepDetour, &g_step);
    hooks::Create("vehicle_driving_update", reinterpret_cast<DrivingFn>(a.vehicle_driving_update), &DrivingDetour, &g_driving);
    g_hooked = g_step && g_driving;
    // mov rcx, [rip + n]: the player system.
    const auto* load = static_cast<const std::uint8_t*>(a.ride_off_side) + 0x35;
    if (!a.ride_on_side || !a.ride_off_side || std::memcmp(load, "\x48\x8B\x0D", 3) != 0) return void(LOG("[passenger] the side to get in and out is the game's own"));
    std::int32_t n = 0;
    std::memcpy(&n, load + 3, 4);
    g_player_system = reinterpret_cast<char**>(const_cast<std::uint8_t*>(load) + 7 + n);
    hooks::Create("ride_on_side", reinterpret_cast<OnSideFn>(a.ride_on_side), &OnSideDetour, &g_on_side);
    hooks::Create("ride_off_side", reinterpret_cast<OffSideFn>(a.ride_off_side), &OffSideDetour, &g_off_side);
}

void InstallSave() {
    const auto& a = game::Get();
    if (!a.player_write_save || !hooks::Create("player_write_save", reinterpret_cast<WriteFn>(a.player_write_save), &WriteDetour, &g_write))
        LOG("[passenger] who sits in a vehicle is saved in it: no hook");
}
void SetSat(void* vehicle) { g_sat.store(vehicle, std::memory_order_release); }

void SetShift(float right, float forward, float up) { g_shift[0] = right, g_shift[1] = forward, g_shift[2] = up; }
void Shift(float* right, float* forward, float* up) { *right = g_shift[0], *forward = g_shift[1], *up = g_shift[2]; }
void SetCarried(void* vehicle) { g_carried.store(vehicle, std::memory_order_release); }

void GetOut() {
    const unsigned long long now = GetTickCount64();
    if (const auto out = g_off_ms.load(); out && now < out + kGiveUpMs) return;  // climbing down already
    unsigned long long none = 0;
    g_out_ms.compare_exchange_strong(none, now);
}
bool OutRefused() {
    const auto asked = g_out_ms.load();
    return asked && GetTickCount64() >= asked + kRefusedMs;
}

void Tick(void* local_entity, unsigned long long now) {
    Ride& r = g_ride;
    char* mover = Rd<char*>(local_entity, kMover);
    char* link = Rd<char*>(mover, kVehicle);
    void* vehicle = link ? link - 0x20 : nullptr;
    const auto attach = Rd<std::uint8_t>(mover, kAttach);
    game::WorldTransform me{}, truck{};
    if (!g_hooked || !attach || !(game::IsKindOf(vehicle, ".?AVDSVehicleTruck@@") || game::IsKindOf(vehicle, ".?AVDSVehicleMotorbike@@")) ||
        !game::GetWorldTransform(local_entity, &me) || !game::GetWorldTransform(vehicle, &truck)) {
        g_mover = nullptr;
        TickOut(nullptr, now);
        game::SetRestHands(nullptr, 0);
        if (r.mover) LOG("[passenger] ride over");
        r = {};
        return;
    }
    if (r.mover != mover || r.vehicle != vehicle) {
        r = {};
        r.mover = mover, r.vehicle = vehicle, r.in = now, g_off_ms = 0;
        prompts::GotIn();
        LOG("[passenger] you sit on %s: mover mode %u%s", game::ClassName(vehicle), Rd<std::uint32_t>(mover, kMode), vehicle == g_carried.load() ? ", as its passenger" : "");
    }
    TickOut(vehicle, now);
    {   // your hands off the wheel once you sit, and back to the game's own as you get up
        const unsigned long long out = g_off_ms.load();
        const float weight = vehicle != g_carried.load() ? 0 : out ? 1 - resthands::Eased(static_cast<float>(now > out ? now - out : 0), 0, 300)
                                                                   : resthands::Eased(static_cast<float>(now - r.in), 1500, 2300);
        // The game's own arms while they hold something: on the thighs the gun went along (2026-12-28).
        const bool holds = game::HeldWeaponId(local_entity) || game::ToolsInHand(local_entity);
        const float step = r.hands ? static_cast<float>(now - r.hands) / 250 : 1;
        r.hands = now;
        if (vehicle == g_carried.load() && holds != (r.armed > 0) && (r.armed == 0 || r.armed == 1)) LOG("[passenger] hands %s", holds ? "off the thighs: they hold something" : "back on the thighs");
        r.armed = std::clamp(r.armed + (holds ? step : -step), 0.f, 1.f);
        game::SetRestHands(local_entity, weight * (1 - resthands::Eased(r.armed, 0, 1)));
    }
    float right = g_shift[0], forward = g_shift[1], up = g_shift[2];
    const auto helper = Rd<game::WorldTransform>(mover, kHelper);
    // Where a point is in the truck's axes: right, forward, up.
    const auto in_truck = [&](const double* p, float* out) {
        for (int a = 0; a < 3; ++a) {
            out[a] = 0;
            for (int k = 0; k < 3; ++k) out[a] += static_cast<float>(p[k] - truck.pos[k]) * truck.rot[a * 3 + k];
        }
    };
    float root[3], seat[3];
    in_truck(me.pos, root), in_truck(helper.pos, seat);
    const bool passenger = vehicle == g_carried.load() && right == 0 && forward == 0 && up == 0;
    if (passenger && attach == kAttached) right = NextShift(root[0] - seat[0], r.moved);
    r.moved = right;
    if (right != 0 || forward != 0 || up != 0) {
        const Move add = SeatMove(helper.rot, truck.rot, right, forward, up);
        std::lock_guard<std::mutex> l(g_add_lock);
        g_add = add;
        g_mover = mover;
    } else {
        g_mover = nullptr;
        r.since = 0;
    }
    if (g_mover.load() && attach == kAttached) {
        const float place = passenger ? kBesideDriver : right;
        const bool right_place = std::fabs(root[0] - seat[0] - place) < 0.15f;
        r.seated |= right_place;
        if (!r.since) r.since = now;
        if (right_place && !r.held && now - r.since >= 10000) r.held = true, LOG("[passenger] offset held for 10 s");
        if (!r.seated && !r.lost && now - r.since >= 5000) r.lost = true, LOG("[passenger] offset lost: %.2f m from the driver's place, not %.2f", root[0] - seat[0], place);
    }
    if (now - r.line < 1000) return;
    r.line = now;
    LOG("[passenger] root in truck %.2f %.2f %.2f (right, forward, up), helper %.2f %.2f %.2f, shift %.2f %.2f %.2f, attach %u", root[0], root[1], root[2], seat[0], seat[1],
        seat[2], right, forward, up, attach);
}

}  // namespace ds2coop::passenger
