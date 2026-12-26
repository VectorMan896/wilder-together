#include "mod/vehicleprobe.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/truckdisplay.hpp"
#include "mod/truckseats.hpp"
#include "net/path.hpp"

#include <map>
#include <mutex>

namespace ds2coop::vehicleprobe {
namespace {

constexpr std::size_t kParent = 0x80;  // Entity::SetParent 0x12FB30 reads the old parent here
constexpr int kMaxDepth = 4;
constexpr unsigned long long kEveryMs = 5000;
constexpr int kMaxLines = 600;

void* g_chain[kMaxDepth] = {};
void* g_vehicle = nullptr;
bool g_started = false;
double g_last_pos[3] = {};
unsigned long long g_last_ms = 0;
int g_lines = 0;

void* ReadPtr(const void* p, std::size_t off) {
    void* v = nullptr;
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

std::string Guid(const void* obj) {
    std::uint64_t q[2] = {};
    if (!obj || !game::ReadMemory(static_cast<const char*>(obj) + 0x10, q, sizeof(q))) return "-";
    char b[40];
    std::snprintf(b, sizeof(b), "%016llX%016llX", static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]));
    return b;
}

const char* Name(const void* p) {
    const char* n = p ? game::ClassName(p) : nullptr;
    return n ? n : "?";
}

bool IsVehicle(const void* e) { return e && std::strstr(Name(e), "Vehicle") != nullptr; }

bool Line() { return g_lines < kMaxLines && ++g_lines; }

void LogVehicle(const char* what, void* v) {
    const void* res = ReadPtr(ReadPtr(ReadPtr(v, 0x68), 0), 0x20);  // resource: Entity+0x68 -> entry -> +0x20
    game::WorldTransform t{};
    const bool pos = game::GetWorldTransform(v, &t);
    if (!Line()) return;
    LOG("[vehicle] %s: %s %p (GUID %s), resource %s (GUID %s), %s %.1f %.1f %.1f", what, Name(v), v, Guid(v).c_str(),
        res ? Name(res) : "-", Guid(res).c_str(), pos ? "at" : "position not known", t.pos[0], t.pos[1], t.pos[2]);
    // Its seats (log only, #43): DSVehicleTruckResource +0x180 is an array (count, capacity, pointer) of joint references.
    if (!res || !std::strstr(Name(res), "VehicleTruckResource")) return;
    std::uint32_t n = 0;
    game::ReadMemory(static_cast<const char*>(res) + 0x180, &n, sizeof(n));
    std::string s;
    for (std::uint32_t i = 0; i < std::min(n, 16u); ++i) {
        const void* joint = ReadPtr(ReadPtr(res, 0x188), i * sizeof(void*));
        char b[96];
        std::snprintf(b, sizeof(b), " %p %s", joint, joint ? Guid(joint).c_str() : "-");
        s += b;
    }
    LOG("[vehicle] its resource lists %u seat joint(s):%s", n, s.c_str());
}

// ---- sharing (#43): your vehicle goes to the others; theirs is shown here as a copy ----
constexpr double kSendMs = 33;
constexpr unsigned long long kStaleMs = 30000;  // no update for this long while riding: the copy goes

std::array<std::uint8_t, 16> Key(const void* vehicle) {
    std::array<std::uint8_t, 16> k{};
    if (const void* entry = ReadPtr(ReadPtr(vehicle, 0x68), 0))
        game::ReadMemory(static_cast<const char*>(entry) + 0x10, k.data(), 16);
    return k;
}

std::string Hex(const std::array<std::uint8_t, 16>& k) {
    char b[40];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", k[i]);
    return b;
}

// The vehicle resources this game has loaded and holds (any vehicle seen in your world): the copies are made from them.
// A type not seen yet is loaded from its file (castload::VehicleResource).
std::map<std::array<std::uint8_t, 16>, void**> g_held;

void Hold(void* vehicle) {
    const auto key = Key(vehicle);
    void**& ref = g_held[key];
    if (game::HeldResource(ref)) return;
    void** got = game::HoldResource(ref, vehicle);
    if (got) ref = got;
    LOG("[vehicle] %s: its resource %s held, so the others' copies of it can be made here", Hex(key).c_str(), got ? "is now" : "could NOT be");
}

struct Copy {
    std::array<std::uint8_t, 16> key{};
    void* entity = nullptr;
    void* hidden = nullptr;  // your own world's same vehicle where theirs stood: hidden while the copy is here
    bool handed = false;     // parked: yours was put where theirs stopped and shown, the copy removed (until they drive again)
    double from[3] = {};     // where it first appeared: your own one stands there
    unsigned long long made_ms = 0, look_ms = 0;  // when it appeared, and when your own one was last looked for
    double stamp = -1;       // their clock at the newest update taken
    int shown = 0;           // frames shown with their wheels and lights (logged at 120)
    double spin = 0, last[3] = {};  // the copy's wheels' turn, from how far it moved
    double last_ms = 0;      // when last[] was taken, for the turning speed
    bool rolled = false;
    int wheel_frames = 0;    // frames the wheels were written (logged at 1 and 120)
    bool riding = false, missing_logged = false;
    game::WorldTransform at{};
    net::Path path;
    unsigned long long at_ms = 0;
};
// GetTickCount64 moves in steps of 15.6 ms, longer than a frame: a place or a step timed with it jumps.
double PreciseMs() {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f), QueryPerformanceCounter(&t);
    return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
}
std::mutex g_in_lock;
struct Incoming {
    int player;
    net::WorldEvent event;
    unsigned long long received;
};
std::vector<Incoming> g_in;  // in arrival order, under g_in_lock
std::map<int, Copy> g_copies;                     // game thread
double g_send_ms = 0;
bool g_copies_off = false;

// The truck's wheels ([R] 2026-12-22 01:01, docs/re/vehicles.md): part +0xE0 -> +0x8 PhysicsVehicleAction -> +0x28
// DSPhysicsTruckInstance -> +0x80 the first of 4 PhysicsVehicleWheel, 0x100 bytes apart. In each: +0x24 its place along the
// truck (front > 0), +0x28 radius, +0xB0 the turning speed (rad/s), +0xC0 the turn (radians, within
// +-pi; [R] the wheel turn step 0x2468800 adds +0xB0 * dt to it), +0xBC the steer angle (front wheels, +-0.61). +0x4C, written
// by builds e589a4b..c6e90ac, is not the turn ([I] ground contact). Null if it is not a truck's.
char* TruckInstance(void* vehicle) {
    char* inst = static_cast<char*>(ReadPtr(ReadPtr(ReadPtr(vehicle, 0xE0), 0x8), 0x28));
    return inst && std::strstr(game::ClassName(inst), "PhysicsTruckInstance") ? inst : nullptr;
}

char* TruckWheel(void* vehicle, int k) {
    char* inst = TruckInstance(vehicle);
    if (!inst) return nullptr;
    char* w0 = static_cast<char*>(ReadPtr(inst, 0x80));
    if (!w0 || !std::strstr(game::ClassName(w0), "PhysicsVehicleWheel")) return nullptr;
    char* w = w0 + 0x100 * k;
    return k == 0 || ReadPtr(w, 0) == ReadPtr(w0, 0) ? w : nullptr;
}

float WheelFloat(const char* w, std::size_t off) {
    float f = 0;
    if (w) game::ReadMemory(w + off, &f, sizeof(f));
    return f;
}

// Fallback for older drivers and builds without the native pose hook.
void TurnWheels(Copy& c, const game::WorldTransform& x, int player, const net::Truck& sample) {
    char* w0 = TruckWheel(c.entity, 0);
    if (!w0) return;
    const double now = PreciseMs();
    float speed = 0;
    if (c.rolled) {
        const double d = (x.pos[0] - c.last[0]) * x.rot[3] + (x.pos[1] - c.last[1]) * x.rot[4] + (x.pos[2] - c.last[2]) * x.rot[5];
        const float r = WheelFloat(w0, 0x28);
        if (std::fabs(d) < 5.0 && r > 0.1f) {
            c.spin += d / r;
            if (now - c.last_ms > 0.5) speed = float(d / r / ((now - c.last_ms) / 1000.0));
        }
    }
    std::memcpy(c.last, x.pos, sizeof(c.last));
    c.last_ms = now;
    c.rolled = true;
    constexpr double kPi = 3.14159265358979323846;
    double a = std::fmod(c.spin + kPi, 2 * kPi);
    if (a < 0) a += 2 * kPi;
    const float turn = float(a - kPi);
    char* inst = TruckInstance(c.entity);
    if (c.wheel_frames == 0)
        LOG("[vehicle] player %d's copy's wheels before: turn %.3f, speed %.2f, steer %.3f, steering %.3f; written from now on",
            player, WheelFloat(w0, 0xC0), WheelFloat(w0, 0xB0), WheelFloat(w0, 0xBC), WheelFloat(inst, 0xF4));
    if (c.wheel_frames == 120)
        LOG("[vehicle] player %d's copy's wheels 120 frames on: turn %.3f (last written %.3f), speed %.2f (written %.2f), steer "
            "%.3f (sent %.3f%s), steering %.3f (sent %.3f%s)", player, WheelFloat(w0, 0xC0), turn, WheelFloat(w0, 0xB0), speed,
            WheelFloat(w0, 0xBC), sample.steer, sample.has_steer ? "" : ", none sent", WheelFloat(inst, 0xF4), sample.input,
            sample.has_input ? "" : ", none sent");
    ++c.wheel_frames;
    if (inst && sample.has_input) game::WriteMemory(inst + 0xF4, &sample.input, sizeof(sample.input));
    for (int k = 0; k < 4; ++k) {
        char* w = TruckWheel(c.entity, k);
        if (!w) break;
        game::WriteMemory(w + 0xC0, &turn, sizeof(turn));
        game::WriteMemory(w + 0xB0, &speed, sizeof(speed));
        if (sample.has_steer && WheelFloat(w, 0x24) > 0) game::WriteMemory(w + 0xBC, &sample.steer, sizeof(sample.steer));
    }
}

// ---- their wheels and lights on the copy (Codex's findings, checked 2026-12-25, docs/re/vehicles.md) ----
constexpr std::size_t kLights = 0xCF0;  // in a vehicle: what runs its lights

template <class T>
T Get(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// Your truck as the others are to draw it. The wheel's height as 0x246A470 works it out: +0xED contact, +0xA4, +0xAC, +0x9C.
net::Truck ReadTruck(void* vehicle) {
    net::Truck t;
    const char* w0 = TruckWheel(vehicle, 0);
    if (!w0) return t;
    t.steer = WheelFloat(w0, 0xBC), t.has_steer = true;
    t.input = WheelFloat(TruckInstance(vehicle), 0xF4), t.has_input = true;
    for (int k = 0; k < 4; ++k) {
        const char* w = TruckWheel(vehicle, k);
        if (!w) return t;
        t.angle[k] = WheelFloat(w, 0xC0);
        t.travel[k] = net::WheelLift(Get<std::uint8_t>(w, 0xED) != 0, WheelFloat(w, 0xA4), WheelFloat(w, 0xAC), WheelFloat(w, 0x9C));
        t.speed += WheelFloat(w, 0xB0) / 4;
    }
    t.detailed = true;
    t.lamps = Get<std::uint32_t>(vehicle, 0x4E4) == 2 && Get<float>(vehicle, 0x9B4) <= 0;  // powered
    t.headlights = t.lamps && Get<float>(vehicle, kLights + 0x58) > 0;                     // their level now
    t.battery = Get<std::uint8_t>(vehicle, kLights + 0xA9);
    return t;
}

// The copies drawn now. The game asks for wheels and lights on its own threads: it only compares these addresses.
struct Shown {
    const void* vehicle;
    const void* instance;
    net::Truck truck;
};
std::mutex g_shown_lock;
std::vector<Shown> g_shown;
std::atomic<bool> g_any_shown{false};
std::atomic<int> g_wheel_calls{0}, g_light_calls{0};

void SetShown(std::vector<Shown> now) {
    std::lock_guard<std::mutex> l(g_shown_lock);
    g_shown = std::move(now);
    g_any_shown = !g_shown.empty();
}

template <class Match>
bool FindShown(net::Truck* out, Match match) {
    if (!g_any_shown) return false;
    std::lock_guard<std::mutex> l(g_shown_lock);
    for (const Shown& s : g_shown)
        if (match(s)) return *out = s.truck, true;
    return false;
}

using WheelPosesFn = void(__fastcall*)(void* instance, Vec4* positions, Vec4* rotations);
WheelPosesFn g_wheel_poses = nullptr;
void __fastcall WheelPosesDetour(void* instance, Vec4* positions, Vec4* rotations) {
    g_wheel_poses(instance, positions, rotations);
    net::Truck t;
    if (!FindShown(&t, [&](const Shown& s) { return s.instance == instance; }) || Get<std::int32_t>(instance, 0x78) != 4) return;
    const char* w0 = static_cast<const char*>(ReadPtr(instance, 0x80));
    for (int k = 0; w0 && k < 4; ++k) {
        const char* w = w0 + 0x100 * k;
        const float up = WheelFloat(w, 0x28) + t.travel[k] - positions[k].z;  // the wheel's place on the truck (+0x20) and its height
        positions[k].z += up, positions[k].w += up;
        rotations[k] = WheelRotation(WheelFloat(w, 0x24) > 0 ? t.steer : 0.0f, t.angle[k]);
    }
    ++g_wheel_calls;
}

// The game works out both kinds of lights from the vehicle. For a copy it finds its driver's values while it does, and the
// copy's own after: power +0x4E4, no pause +0x9B4, a player at the wheel +0x4B0 with the switch +0xD98 bit 0x40, the charge.
using LightsFn = void(__fastcall*)(void* lights, float dt);
LightsFn g_lights = nullptr;
void __fastcall LightsDetour(void* lights, float dt) {
    char* v = static_cast<char*>(lights) - kLights;
    net::Truck t;
    if (!FindShown(&t, [&](const Shown& s) { return s.vehicle == v; }) || t.battery > 5) return g_lights(lights, dt);
    auto& power = *reinterpret_cast<std::uint32_t*>(v + 0x4E4);
    auto& pause = *reinterpret_cast<float*>(v + 0x9B4);
    auto& rider = *reinterpret_cast<std::uint64_t*>(v + 0x4B0);
    auto& charge = *reinterpret_cast<float*>(v + 0x968);
    auto& battery = *reinterpret_cast<std::uint8_t*>(v + 0x9E0);
    auto& flags = *reinterpret_cast<std::uint8_t*>(v + 0xD98);
    const float full = *reinterpret_cast<float*>(v + 0x96C) - *reinterpret_cast<float*>(v + 0x9B0);
    const auto power0 = power;
    const auto pause0 = pause, charge0 = charge;
    const auto rider0 = rider;
    const auto battery0 = battery, flags0 = flags;
    power = t.lamps ? 2 : power0 == 2 ? 0 : power0;
    pause = 0, rider = 0;
    charge = full * ChargeShare(t.battery);
    battery = static_cast<std::uint8_t>(t.battery == 5 ? battery0 | 0x10 : battery0 & ~0x10);
    flags = static_cast<std::uint8_t>(t.headlights ? flags0 | 0x40 : flags0 & ~0x40);
    g_lights(lights, dt);
    power = power0, pause = pause0, rider = rider0, charge = charge0, battery = battery0;
    flags = static_cast<std::uint8_t>((flags & ~0x40) | (flags0 & 0x40));  // its other bits are the lights' own state
    ++g_light_calls;
}

void Display(Copy& c, const game::WorldTransform& x, net::Truck t, int player, std::vector<Shown>& shown) {
    if (!t.detailed || !g_wheel_poses) return TurnWheels(c, x, player, t);
    if (!c.riding) t.lamps = t.headlights = false, t.speed = 0;
    shown.push_back({c.entity, TruckInstance(c.entity), t});
    if (c.shown == 0) g_wheel_calls = g_light_calls = 0;
    if (++c.shown == 120)
        LOG("[vehicle] player %d's copy, 120 frames on: the game drew its wheels %d times and its lights %d times with theirs; steer %.2f, "
            "turn %.2f, wheel heights %.2f %.2f %.2f %.2f, powered %d, headlights %d (level %.2f here), battery state %u (%u here)",
            player, g_wheel_calls.load(), g_light_calls.load(), t.steer, t.angle[0], t.travel[0], t.travel[1], t.travel[2], t.travel[3],
            t.lamps, t.headlights, Get<float>(c.entity, kLights + 0x58), t.battery, Get<std::uint8_t>(c.entity, kLights + 0xA9));
}

void SendYours(void* vehicle, bool riding) {
    if (!session::Active() || !session::PartnerConnected()) return;
    net::WorldEvent e;
    e.kind = net::EventKind::vehicle, e.flag = riding ? 1 : 0;
    e.guid = Key(vehicle);
    game::WorldTransform t{};
    if (!game::GetWorldTransform(vehicle, &t)) return;
    std::memcpy(e.pos, t.pos, sizeof(e.pos));
    std::memcpy(e.rot, t.rot, sizeof(e.rot));
    const double ms = PreciseMs();
    std::memcpy(e.state.data(), &ms, sizeof(ms));
    net::EncodeTruck(e.state, ReadTruck(vehicle));
    session::QueueEvent(e, riding ? 1 : net::kEventSends);
}

void* g_driven = nullptr;  // the vehicle you drove last, and when (game thread)
unsigned long long g_driven_ms = 0;

// The vehicles that stand in your world now, copies too: the game's own list (docs/re/vehicles.md, "The game's list of vehicles").
// It adds one when it starts and takes it out when it ends, so none is missed or already freed.
std::vector<void*> Vehicles() {
    constexpr std::size_t kRecords = 0x30, kRecordSize = 0x110, kEntity = 0xA0, kCount = 0x7950;
    std::vector<void*> out;
    const char* m = static_cast<const char*>(ReadPtr(game::Get().vehicle_manager_global, 0));
    std::int32_t n = 0;
    if (!m || !game::ReadMemory(m + kCount, &n, sizeof(n)) || n < 0 || n > int((kCount - kRecords) / kRecordSize)) return out;
    for (int i = 0; i < n; ++i)
        if (void* v = ReadPtr(m, kRecords + i * kRecordSize + kEntity); IsVehicle(v)) out.push_back(v);
    return out;
}

bool IsCopy(const void* vehicle);
bool Stands(const void* vehicle) {
    const std::vector<void*> all = Vehicles();
    return std::find(all.begin(), all.end(), vehicle) != all.end();
}

void Drop(Copy& c) {
    if (c.entity) game::RemoveEntity(c.entity, false);
    c.entity = nullptr;
    if (c.hidden && Stands(c.hidden)) game::SetEntityHidden(c.hidden, false);
    c.hidden = nullptr;
}

// Each world has the same parked trucks: theirs, copied here, would stand beside yours (2026-12-22 00:07, "cars got
// duplicated"). Yours of the same kind nearest to where their copy first appeared, within 5 m, is hidden while the copy is here.
// Looked for again each second: yours may be built after the copy (you come near it later). Not one you drove since: that one
// is where you left it.
void HideYours(Copy& c, const void* riding, unsigned long long now) {
    c.look_ms = now;
    void* best = nullptr;
    double best_m = 5.0;
    for (void* v : Vehicles()) {
        if (v == riding || IsCopy(v) || Key(v) != c.key) continue;
        // Each local vehicle can stand in for only one partner, even in a crowded garage.
        if (std::any_of(g_copies.begin(), g_copies.end(), [v](const auto& pair) { return pair.second.hidden == v; })) continue;
        if (v == g_driven && g_driven_ms > c.made_ms) continue;
        game::WorldTransform t{};
        if (!game::GetWorldTransform(v, &t)) continue;
        const double d = std::hypot(t.pos[0] - c.from[0], t.pos[1] - c.from[1], t.pos[2] - c.from[2]);
        if (d <= best_m) best = v, best_m = d;
    }
    if (!best) return;
    c.hidden = game::SetEntityHidden(best, true) ? best : nullptr;
    if (Line())
        LOG("[vehicle] your own %s %p, %.1f m from where their copy appeared: %s", Name(best), best, best_m,
            c.hidden ? "hidden while the copy is here" : "could NOT be hidden");
}

bool IsCopy(const void* vehicle) {
    if (!vehicle) return false;
    for (const auto& [player, c] : g_copies)
        if (c.entity == vehicle) return true;
    return false;
}

// The others' vehicle news into their records. During a load too: a parked vehicle is told only once.
void TakeNews(const void* riding) {
    std::lock_guard<std::mutex> l(g_in_lock);
    for (auto& [player, e, received] : g_in) {
        net::PathPoint point;
        std::memcpy(&point.ms, e.state.data(), sizeof(point.ms));
        Copy& c = g_copies[player];
        if (!FreshSample(point.ms, c.stamp)) continue;
        if (c.entity && c.entity == riding) continue;  // you are in it: left as it is
        if (c.key != e.guid) {
            Drop(c);
            c = Copy{};
            c.key = e.guid;
        }
        c.riding = e.flag != 0;
        if (c.riding) c.handed = false;
        std::memcpy(c.at.pos, e.pos, sizeof(c.at.pos));
        std::memcpy(c.at.rot, e.rot, sizeof(c.at.rot));
        c.at_ms = received;
        c.stamp = point.ms;
        point.truck = net::DecodeTruck(e.state);
        std::memcpy(point.pos, e.pos, sizeof(point.pos));
        std::memcpy(point.rot, e.rot, sizeof(point.rot));
        c.path.Add(point);
    }
    g_in.clear();
}

// `riding`: the vehicle you are in. A copy you got into stays as it is until you get out (2026-12-19 13:15: the host
// got into a guest's truck copy; it was removed with the player in it when that guest left, and the game crashed reading it).
void TickCopies(void* local_entity, unsigned long long now, const void* riding) {
    static double s_frame = 0;
    const double precise = PreciseMs(), dt = s_frame ? std::min(precise - s_frame, 1000.0) : 0.0;
    s_frame = precise;
    const bool linked = session::Active() && session::PartnerConnected();
    TakeNews(riding);
    std::vector<Shown> shown;
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        Copy& c = it->second;
        // The network thread stamps an update after this frame read the clock: at_ms may be ahead of now (unsigned
        // now - at_ms then wrapped, and every copy was removed as stale right after it was made, 2026-12-19).
        const unsigned long long age = now > c.at_ms ? now - c.at_ms : 0;
        const bool present = linked && session::PlayerConnected(it->first);
        const auto action = DecideCopy(c.entity && c.entity == riding, present, c.riding && age > kStaleMs);
        if (action == CopyAction::keep_local) {
            static bool s_logged = false;
            game::GetWorldTransform(c.entity, &c.at);  // where you leave it, it stays (it went back to where they had parked it)
            c.path.Reset();
            if (!s_logged && Line()) LOG("[vehicle] you are in player %d's vehicle copy: kept, not moved, until you get out", it->first);
            s_logged = true;
            ++it;
            continue;
        }
        if (action == CopyAction::remove) {
            if (c.entity) LOG("[vehicle] player %d's vehicle copy removed (%s)", it->first, present ? "no news" : "driver disconnected");
            Drop(c);
            it = g_copies.erase(it);
            continue;
        }
        // They got out and their copy stands still: your own truck, hidden where theirs first stood, is put where theirs
        // stopped and shown, and the copy goes (2026-12-22 00:47: the guest got into its own hidden truck beside the host's
        // parked copy and drove an invisible truck). Yours is then the one you see, get into and drive.
        if (c.entity && !c.riding && c.hidden && age > 1500 && Stands(c.hidden) && c.hidden != riding) {
            void* own = c.hidden;
            c.hidden = nullptr;
            const bool placed = game::PlaceEntity(own, c.at);
            game::SetEntityHidden(own, false);
            Drop(c);
            c.handed = true;
            LOG("[vehicle] player %d parked their copy: your own %p %s there and shown, the copy removed", it->first, own,
                placed ? "put" : "could NOT be put");
        }
        if (!c.entity && !c.handed && !g_copies_off) {
            auto h = g_held.find(c.key);
            void* res = h != g_held.end() ? game::HeldResource(h->second) : nullptr;
            bool failed = false;
            if (!res) res = castload::VehicleResource(local_entity, c.key, &failed);
            if (!res) {
                if (failed && !c.missing_logged) {
                    c.missing_logged = true;
                    LOG("[vehicle] player %d rides %s: that vehicle cannot be loaded here: not shown",
                        it->first, Hex(c.key).c_str());
                }
            } else {
                c.entity = game::CreateEntity(res, c.at);
                LOG("[vehicle] player %d's vehicle %s: copy %s at %.1f %.1f %.1f", it->first, Hex(c.key).c_str(),
                    c.entity ? "made" : "NOT made (CreateEntity failed: copies off)", c.at.pos[0], c.at.pos[1], c.at.pos[2]);
                if (!c.entity) g_copies_off = true;
                else std::memcpy(c.from, c.at.pos, sizeof(c.from)), c.made_ms = now, HideYours(c, riding, now);
                if (c.entity && !c.hidden) LOG("[vehicle] your own one is not there (%zu vehicles stand here): looked for each second", Vehicles().size());
            }
        }
        if (c.hidden && !Stands(c.hidden)) c.hidden = nullptr;  // gone with its area; built again when you are back
        if (c.entity && !c.hidden && now - c.look_ms >= 1000) HideYours(c, riding, now);
        if (c.entity) {
            game::WorldTransform x = c.at;
            net::PathPoint p;
            if (c.path.Sample(dt, &p)) std::memcpy(x.pos, p.pos, sizeof(x.pos)), std::memcpy(x.rot, p.rot, sizeof(x.rot));
            if (!game::PlaceEntity(c.entity, x)) {
                LOG("[vehicle] player %d's vehicle copy could not be placed: removed, copies off", it->first);
                Drop(c);
                g_copies_off = true;
            } else {
                Display(c, x, p.truck, it->first, shown);
            }
        }
        ++it;
    }
    SetShown(std::move(shown));
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    if (a.vehicle_wheel_poses) hooks::Create("vehicle_wheel_poses", reinterpret_cast<WheelPosesFn>(a.vehicle_wheel_poses), &WheelPosesDetour, &g_wheel_poses);
    if (a.vehicle_lights) hooks::Create("vehicle_lights", reinterpret_cast<LightsFn>(a.vehicle_lights), &LightsDetour, &g_lights);
}

void Apply(int player, const net::WorldEvent& e) {
    if (e.kind != net::EventKind::vehicle || e.flag > 1 || player < 0 || player >= session::kMaxPlayers) return;
    std::lock_guard<std::mutex> l(g_in_lock);
    if (g_in.size() < 256) g_in.push_back({player, e, GetTickCount64()});
}

// Where the wheels are (the copy's wheels do not turn or steer, 2026-12-22: only its transform is sent). [I] The game drives
// wheels with Jolt (JPH::WheelWV: suspension length, angular velocity, angle, steer angle); the model follows them. Once per
// vehicle you drive: the objects with a class name reached from its components (3 deep, 0x600 bytes each) whose name has
// Wheel, Vehicle or Constraint, and arrays of such pointers; then while driving, every 2 s the first 0x80 bytes of up to two
// wheels as floats, to tell which turn with speed and steering.
struct WheelProbe {
    void* vehicle = nullptr;
    std::vector<void*> wheels;
    std::vector<void*> watch;  // light, battery and look objects of the truck
    std::vector<std::vector<std::uint32_t>> last;
    unsigned long long ms = 0;
    int lines = 0;
} g_wheels;

bool Interesting(const char* n) {
    return std::strstr(n, "Wheel") || std::strstr(n, "Vehicle") || std::strstr(n, "Constraint");
}

// Every object with a class name in the first 0x300 bytes of `obj`, and of those, one step more (2026-12-22 00:46: the
// physics action held nothing with Wheel, Vehicle or Constraint in its name within reach).
void ListAll(void* obj, const std::string& path, int depth) {
    for (std::size_t off = 8; off < 0x300 && g_wheels.lines < 200; off += 8) {
        void* p = ReadPtr(obj, off);
        const char* n = p ? game::ClassName(p) : "?";
        if (std::strncmp(n, ".?A", 3) != 0) continue;
        char at[24];
        std::snprintf(at, sizeof(at), "+%zX", off);
        ++g_wheels.lines;
        LOG("[vehicle] wheels probe (all): %s%s -> %s %p", path.c_str(), at, n, p);
        if (depth < 2) ListAll(p, path + at + " ", depth + 1);
    }
}

void FindWheels(void* obj, const std::string& path, int depth, std::vector<void*>& seen) {
    if (depth > 6 || seen.size() > 300 || g_wheels.lines > 160) return;
    for (std::size_t off = 8; off < 0x600; off += 8) {
        void* p = ReadPtr(obj, off);
        if (!p || std::find(seen.begin(), seen.end(), p) != seen.end()) continue;
        const char* n = game::ClassName(p);
        char at[24];
        std::snprintf(at, sizeof(at), "+%zX", off);
        if (std::strncmp(n, ".?A", 3) == 0) {
            if (!Interesting(n)) continue;
            seen.push_back(p);
            ++g_wheels.lines;
            LOG("[vehicle] wheels probe: %s%s -> %s %p", path.c_str(), at, n, p);
            if (std::strstr(n, "PhysicsVehicleAction")) ListAll(p, path + at + " ", 1);
            if (std::strstr(n, "Wheel") && !std::strstr(n, "Settings") && !std::strstr(n, "Controller") &&
                !std::strstr(n, "Component") && !std::strstr(n, "Instance") && g_wheels.wheels.size() < 8)
                g_wheels.wheels.push_back(p);
            FindWheels(p, path + at + " ", depth + 1, seen);
            continue;
        }
        // An array of objects: the first two elements have a class name with Wheel.
        void* e0 = ReadPtr(p, 0);
        const char* n0 = e0 ? game::ClassName(e0) : "?";
        if (std::strncmp(n0, ".?A", 3) != 0 || !std::strstr(n0, "Wheel") || std::find(seen.begin(), seen.end(), e0) != seen.end()) continue;
        std::uint32_t count = 0;
        game::ReadMemory(static_cast<char*>(obj) + off - 8, &count, sizeof(count));
        ++g_wheels.lines;
        LOG("[vehicle] wheels probe: %s%s -> array of %s (count before it %u)", path.c_str(), at, n0, count);
        for (int i = 0; i < 8; ++i) {
            void* e = ReadPtr(p, 8 * i);
            if (!e || std::strncmp(game::ClassName(e), ".?A", 3) != 0) break;
            seen.push_back(e);
            if (g_wheels.wheels.size() < 8) g_wheels.wheels.push_back(e);
        }
    }
}

void ProbeWheels(void* vehicle, unsigned long long now) {
    if (vehicle != g_wheels.vehicle) {
        g_wheels = WheelProbe{};
        g_wheels.vehicle = vehicle;
        if (!vehicle) return;
        static int s_vehicles = 0;
        if (++s_vehicles > 3) return;
        std::vector<void*> seen{vehicle};
        FindWheels(vehicle, "truck ", 1, seen);  // its own fields too: the physics action hangs off a part of it
        const std::uint32_t n = [&] { std::uint32_t c = 0; game::ReadMemory(static_cast<char*>(vehicle) + 0xA0, &c, 4); return c; }();
        void* comps = ReadPtr(vehicle, 0xA8);
        for (std::uint32_t i = 0; comps && i < n && i < 64; ++i) {
            void* c = ReadPtr(comps, 8 * i);
            const char* cn = c ? game::ClassName(c) : "?";
            if (!Interesting(cn)) continue;
            LOG("[vehicle] wheels probe: component %s %p", cn, c);
            FindWheels(c, std::string(cn + 4).substr(0, 24) + " ", 1, seen);
        }
        LOG("[vehicle] wheels probe: %zu wheel object(s) found", g_wheels.wheels.size());
        // Its look: every component of it and of its children, by name; those about lights, the battery, shaders or parts
        // are watched.
        const auto look = [&](void* e, const char* whose) {
            std::uint32_t cn = 0;
            game::ReadMemory(static_cast<char*>(e) + 0xA0, &cn, 4);
            void* cs = ReadPtr(e, 0xA8);
            std::string names;
            for (std::uint32_t i = 0; cs && i < cn && i < 64; ++i) {
                void* c = ReadPtr(cs, 8 * i);
                const char* name = c ? game::ClassName(c) : "?";
                names += " ";
                names += name + (std::strncmp(name, ".?AV", 4) == 0 ? 4 : 0);
                if ((std::strstr(name, "Light") || std::strstr(name, "Battery") || std::strstr(name, "Shader") ||
                     std::strstr(name, "Parts") || std::strstr(name, "Custom") || std::strstr(name, "Emissive")) &&
                    g_wheels.watch.size() < 16)
                    g_wheels.watch.push_back(c);
            }
            ++g_wheels.lines;
            LOG("[vehicle] look probe: %s %s %p:%s", whose, game::ClassName(e), e, names.c_str());
        };
        look(vehicle, "truck");
        // Its direct parts only, not you riding in it (yours are under your body).
        for (void* ch = ReadPtr(vehicle, 0x88); ch && g_wheels.lines < 60; ch = ReadPtr(ch, 0x90))
            if (!std::strstr(game::ClassName(ch), "Player")) look(ch, "part");
        g_wheels.last.assign(g_wheels.watch.size(), {});
        LOG("[vehicle] look probe: %zu object(s) watched", g_wheels.watch.size());
        // [R] 2026-12-22 00:55: truck +0xE0 -> +0x8 PhysicsVehicleAction -> +0x28 DSPhysicsTruckInstance -> +0x80
        // PhysicsVehicleWheel. Its neighbours, and the other wheels: inline after it (the same vtable) or pointers beside it.
        char* inst = static_cast<char*>(ReadPtr(ReadPtr(ReadPtr(vehicle, 0xE0), 0x8), 0x28));
        if (inst && std::strstr(game::ClassName(inst), "PhysicsTruckInstance")) {
            std::uint64_t q[8] = {};
            game::ReadMemory(inst + 0x70, q, sizeof(q));
            LOG("[vehicle] wheels probe: truck instance %p +0x70..+0xA8: %llX %llX %llX %llX %llX %llX %llX %llX", inst,
                (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3],
                (unsigned long long)q[4], (unsigned long long)q[5], (unsigned long long)q[6], (unsigned long long)q[7]);
            char* w0 = static_cast<char*>(ReadPtr(inst, 0x80));
            void* vt = ReadPtr(w0, 0);
            g_wheels.wheels.clear();
            if (w0) g_wheels.wheels.push_back(w0);
            for (std::size_t off = 0x10; w0 && off < 0x2000 && g_wheels.wheels.size() < 8; off += 0x10)
                if (ReadPtr(w0, off) == vt) g_wheels.wheels.push_back(w0 + off);
            for (int k = 1; g_wheels.wheels.size() == 1 && k < 8; ++k)  // or an array of pointers
                if (void* w = ReadPtr(inst, 0x80 + 8 * k); w && ReadPtr(w, 0) == vt) g_wheels.wheels.push_back(w);
            std::string at;
            for (void* w : g_wheels.wheels) {
                char b[24];
                std::snprintf(b, sizeof(b), " +%llX", (unsigned long long)(static_cast<char*>(w) - w0));
                at += b;
            }
            LOG("[vehicle] wheels probe: %zu wheel(s) of class %s at wheel 0%s", g_wheels.wheels.size(), game::ClassName(w0), at.c_str());
        }
        return;
    }
    // Every second while in it: what changed in the truck's light, battery and look objects (the owner, 2026-12-22: its
    // headlights and its battery lights, coloured like the suit's, are still to share). 0x300 bytes each, as dwords.
    if (!vehicle || g_wheels.watch.empty() || now - g_wheels.ms < 1000 || g_wheels.lines > 700) return;
    g_wheels.ms = now;
    for (std::size_t k = 0; k < g_wheels.watch.size(); ++k) {
        std::uint32_t d[0xC0] = {};
        if (!game::ReadMemory(g_wheels.watch[k], d, sizeof(d))) continue;
        auto& last = g_wheels.last[k];
        std::string s;
        if (!last.empty())
            for (int i = 2; i < 0xC0 && s.size() < 700; ++i) {
                if (d[i] == last[i]) continue;
                float f;
                std::memcpy(&f, &d[i], 4);
                char b[48];
                if (std::isfinite(f) && std::fabs(f) > 1e-6f && std::fabs(f) < 1e7f) std::snprintf(b, sizeof(b), " +%X=%.4g", i * 4, f);
                else std::snprintf(b, sizeof(b), " +%X=%X", i * 4, d[i]);
                s += b;
            }
        last.assign(d, d + 0xC0);
        if (s.empty()) continue;
        ++g_wheels.lines;
        LOG("[vehicle] look %zu (%s) changed:%s", k, game::ClassName(g_wheels.watch[k]), s.c_str());
    }
}

// A world change invalidates every previous address, even when the player pointer
// is reused. Forget, never remove, the old world's entities. In particular don't
// synthesize a got-out packet by reading a truck that the load already freed.
static void ForgetWorld() {
    SetShown({});
    truckseats::Reset();
    if (!g_copies.empty() || g_vehicle)
        LOG("[vehicle] world reset: %zu vehicle(s) of the others made again after it, local ride %d", g_copies.size(), int(g_vehicle != nullptr));
    for (auto& [player, c] : g_copies) c.entity = c.hidden = nullptr, c.handed = false;  // where theirs stand is still true
    g_wheels = {};
    g_vehicle = g_driven = nullptr;
    g_last_ms = g_driven_ms = 0;
    g_send_ms = 0;
    std::fill(std::begin(g_chain), std::end(g_chain), nullptr);
}

// Prefer the local ride, otherwise the nearest partner truck or bike in reach.
static void SurveySeats(void* local, void* riding, unsigned long long now) {
    void* target = riding;
    if (!riding && truckseats::Enabled()) {
        game::WorldTransform me{};
        if (game::GetWorldTransform(local, &me)) {
            double best = 15;
            for (const auto& [player, c] : g_copies) {
                if (!c.entity || (!game::IsKindOf(c.entity, ".?AVDSVehicleTruck@@") &&
                                  !game::IsKindOf(c.entity, ".?AVDSVehicleMotorbike@@"))) continue;
                const double distance = std::hypot(me.pos[0]-c.at.pos[0], me.pos[1]-c.at.pos[1], me.pos[2]-c.at.pos[2]);
                if (distance < best) best = distance, target = c.entity;
            }
        }
    }
    truckseats::Tick(target, riding ? local : nullptr, now);
}

void Tick(void* local_entity, unsigned long long now) {
    static void* world = nullptr;
    const auto state = game::ReadGameState();
    if (WorldChanged(state.known, state.loading, world, local_entity)) {
        if (world) ForgetWorld();
        world = nullptr;
    }
    if (!state.known || state.loading || !local_entity) {
        SetShown({});
        truckseats::Reset();
        TakeNews(nullptr);
        return;
    }
    world = local_entity;
    // The body's parent chain: parent, grandparent... (a seat may sit between the body and the vehicle).
    void* chain[kMaxDepth] = {};
    void* vehicle = nullptr;
    for (int i = 0; i < kMaxDepth; ++i) {
        chain[i] = ReadPtr(i ? chain[i - 1] : local_entity, kParent);
        if (!chain[i]) break;
        if (!vehicle && IsVehicle(chain[i])) vehicle = chain[i];
    }
    if (std::memcmp(chain, g_chain, sizeof(chain)) != 0) {
        std::memcpy(g_chain, chain, sizeof(chain));
        if (g_started && Line()) {
            std::string s;
            for (int i = 0; i < kMaxDepth && chain[i]; ++i) {
                char b[96];
                std::snprintf(b, sizeof(b), "%s%s %p", i ? " < " : "", Name(chain[i]), chain[i]);
                s += b;
            }
            LOG("[vehicle] your body's parents changed: %s", s.empty() ? "none" : s.c_str());
        }
    }
    if (!g_started) {
        g_started = true;
        LOG("[vehicle] probe on: your body's parents and the vehicle you ride are logged (vehicles, log only)");
    }
    if (vehicle) g_driven = vehicle, g_driven_ms = now;
    // A borrowed copy may be removed inside TickCopies as soon as we dismount.
    if (g_vehicle && vehicle != g_vehicle) {
        LogVehicle("got out of", g_vehicle);
        SendYours(g_vehicle, false);
    }
    TickCopies(local_entity, now, vehicle);
    if (state.cutscene || game::PrivateRoom(state)) truckseats::Reset();
    else SurveySeats(local_entity, vehicle, now);
    // A partner's copy you drive is sent as yours (2026-12-22 00:39: the host drove the guest's truck copy and the guest saw
    // only the host's body move): there, it is copied again and their own truck where it stood is hidden.
    if (vehicle != g_vehicle) {
        if (vehicle) {
            LogVehicle("got in", vehicle);
            Hold(vehicle);
        }
        g_vehicle = vehicle;
        g_last_ms = 0;
    }
    if (const double ms = PreciseMs(); vehicle && ms - g_send_ms >= kSendMs) g_send_ms = ms, SendYours(vehicle, true);
    ProbeWheels(vehicle, now);
    if (!vehicle || now - g_last_ms < kEveryMs) return;
    game::WorldTransform t{};
    if (!game::GetWorldTransform(vehicle, &t)) return;
    if (g_last_ms && Line()) {
        const double dt = (now - g_last_ms) / 1000.0;
        const double dx = t.pos[0] - g_last_pos[0], dy = t.pos[1] - g_last_pos[1], dz = t.pos[2] - g_last_pos[2];
        const double kmh = std::sqrt(dx * dx + dy * dy + dz * dz) / dt * 3.6;
        const double heading = std::atan2(dx, dy) * 57.29578;  // direction of travel in the ground plane (x, y)
        LOG("[vehicle] driving %s: at %.1f %.1f %.1f, %.0f km/h, heading %.0f deg; your body visible %d", Name(vehicle),
            t.pos[0], t.pos[1], t.pos[2], kmh, heading, local_entity && game::EntityVisible(local_entity) ? 1 : 0);
    }
    std::memcpy(g_last_pos, t.pos, sizeof(g_last_pos));
    g_last_ms = now;
}

}  // namespace ds2coop::vehicleprobe
