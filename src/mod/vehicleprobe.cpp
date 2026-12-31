#include "mod/vehicleprobe.hpp"
#include "mod/visit.hpp"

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

#include "mod/vehicle-variants.hpp"
#include "mod/castload.hpp"
#include "mod/edition.hpp"
#include "mod/feed.hpp"
#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/vehicle-combat.hpp"
#include "mod/passenger.hpp"
#include "mod/prompts.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/vehicle-liveries.hpp"
#include "mod/truckbones.hpp"
#include "mod/truckdisplay.hpp"
#include "mod/truckowner.hpp"
#include "mod/truckseats.hpp"
#include "net/path.hpp"

#include <map>
#include <mutex>
#include <set>

namespace ds2coop::vehicleprobe {
namespace {

constexpr std::size_t kParent = 0x80;  // Entity::SetParent 0x12FB30 reads the old parent here
constexpr int kMaxDepth = 4;
constexpr unsigned long long kEveryMs = 5000;
constexpr int kMaxLines = 600;

void* g_chain[kMaxDepth] = {};
void* g_vehicle = nullptr;
void* g_along = nullptr;  // the empty truck you got into with R: you are its passenger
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

void DecalSample(void* v) {
    const auto id=Guid(v);
    const auto resource=Guid(ReadPtr(ReadPtr(ReadPtr(v,0x68),0),0x20));
    if (id.size()!=32 || resource.size()!=32 || id.find_first_not_of('0')==id.npos ||
        resource.find_first_not_of('0')==resource.npos) return;
    struct History { livery::Sample a{}, b{}; unsigned n=0; };
    static std::map<std::string,History> history;
    livery::Sample current{};
    if (!game::ReadMemory(v,current.data(),current.size())) return;
    const auto key=resource;  // not by the entity: a garage gives a new one each time (15 in 27 rides), so ride the same truck
    if (!history.contains(key) && history.size()>=16) history.clear();
    auto& h=history[key];
    if (h.n>=2) {
        auto hits=livery::Candidates(h.a,h.b,current);
        std::string text;
        for (auto i:hits) {
            if (text.size()>=640) break;
            char part[36];
            std::snprintf(part,sizeof(part)," +%zX=%02X>%02X",i,h.a[i],h.b[i]);
            text+=part;
        }
        LOG("[livery] vehicle %s resource %s, %zu reversible bytes (prefix only)%s",id.c_str(),resource.c_str(),hits.size(),text.c_str());
    } else LOG("[livery] vehicle %s sample %u of 3",id.c_str(),h.n+1);
    h.a=h.b;
    h.b=current;
    if (h.n<2) ++h.n;
}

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

// Copies made of the game's normal vehicle in place of one that cannot be loaded here (a vehicle mod's), and the key of that one (game thread).
std::map<const void*, std::array<std::uint8_t, 16>> g_stand_ins;

// The key the others know it by.
std::array<std::uint8_t, 16> ToldKey(const void* vehicle) {
    const auto it = g_stand_ins.find(vehicle);
    return it != g_stand_ins.end() ? it->second : Key(vehicle);
}

constexpr const char* kTruckClass = ".?AVDSVehicleTruck@@";
constexpr const char* kBikeClass = ".?AVDSVehicleMotorbike@@";
net::VehicleKind KindOf(const void* vehicle) {
    return game::IsKindOf(vehicle, kTruckClass) ? net::VehicleKind::truck : game::IsKindOf(vehicle, kBikeClass) ? net::VehicleKind::bike : net::VehicleKind::unknown;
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
    std::uint64_t name = 0;  // which one it is, for all players (truckowner::Name)
    unsigned long long gone_ms = 0;  // when the game took the copy away
    void* entity = nullptr;
    std::array<std::uint8_t, 16> id{};  // the entity's own GUID, of one made here: another one there is another vehicle
    int owner = -1;          // one that a player parked before taking another (keys from kParked): that player
    bool recheck = false;    // a load since: does it still stand?
    bool passed = false;     // somebody else drove it since: where this player left it is no longer true
    bool own = false;        // it is your own world's same vehicle, which stood where theirs did: never removed
    bool handed = false;     // parked: your own one stands where theirs stopped (until they drive again)
    void* stands = nullptr;  // that one, drawn with theirs until somebody drives it
    net::Truck truck;        // the newest told
    net::VehicleKind kind = net::VehicleKind::unknown;
    double from[3] = {};     // where it first appeared: your own one stands there
    unsigned long long made_ms = 0, look_ms = 0;  // when it appeared, and when your own one was last looked for
    double stamp = -1;       // their clock at the newest update taken
    int engine = 0;          // frames its player drives it (logged at 300)
    int shown = 0;           // frames shown with their wheels and lights (logged at 120)
    double spin = 0, last[3] = {};  // the copy's wheels' turn, from how far it moved
    double last_ms = 0;      // when last[] was taken, for the turning speed
    bool rolled = false;
    int wheel_frames = 0;    // frames the wheels were written (logged at 1 and 120)
    bool riding = false, missing_logged = false;
    bool asked = false;  // whether it looks the same (selfcheck)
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
std::map<int, Copy> g_copies;                     // game thread; by player, and from kParked on what they parked before they took another
constexpr int kParked = 16;
int g_next_parked = kParked;
// The ones made here for the others: not for this world's save (2026-12-31: each load left one more in it, and the host's world had six).
SRWLOCK g_made_lock = SRWLOCK_INIT;
std::vector<std::pair<const void*, std::array<std::uint8_t, 16>>> g_made;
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
constexpr std::size_t kStance = 0x1318, kRaise = 0x1354, kLift = 0x136C;  // in a truck: see SetCabin
constexpr std::size_t kDrawn = 0x1190, kPosed = 0x12E0;  // each wheel's height as drawn; bit 4: they are there

template <class T>
T Get(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// How far wheel k is drawn from its place on the truck. The game puts it on the ground it touches (0x1F91470); a truck that is only
// placed touches none, so there it stays where it is told.
float DrawnLift(const void* vehicle, const char* wheel, int k) { return Get<float>(vehicle, kDrawn + 4 * k) - WheelFloat(wheel, 0x28); }

// Your truck as the others are to draw it. The wheel's height as drawn, else as 0x246A470 works it out: +0xED contact, +0xA4, +0xAC, +0x9C.
net::Truck ReadTruck(void* vehicle) {
    net::Truck t;
    const char* w0 = TruckWheel(vehicle, 0);
    if (!w0) return t;
    t.steer = WheelFloat(w0, 0xBC), t.has_steer = true;
    t.input = WheelFloat(TruckInstance(vehicle), 0xF4), t.has_input = true;
    const bool posed = Get<std::uint32_t>(vehicle, kPosed) & 4;
    for (int k = 0; k < 4; ++k) {
        const char* w = TruckWheel(vehicle, k);
        if (!w) return t;
        t.angle[k] = WheelFloat(w, 0xC0);
        t.travel[k] = net::WheelLift(Get<std::uint8_t>(w, 0xED) != 0, WheelFloat(w, 0xA4), WheelFloat(w, 0xAC), WheelFloat(w, 0x9C));
        if (const float drawn = DrawnLift(vehicle, w, k); posed && std::fabs(drawn) < 1) t.travel[k] = drawn;
        t.speed += WheelFloat(w, 0xB0) / 4;
    }
    t.detailed = true;
    t.lamps = Get<std::uint32_t>(vehicle, 0x4E4) == 2 && Get<float>(vehicle, 0x9B4) <= 0;  // powered
    t.headlights = t.lamps && Get<float>(vehicle, kLights + 0x58) > 0;                     // their level now
    t.battery = Get<std::uint8_t>(vehicle, kLights + 0xA9);
    t.boost = Get<float>(Get<void*>(vehicle, 0x5C0), 0x14) > 1;  // the driving object's boost: 1 without
    t.raise = Get<float>(vehicle, kRaise);
    t.lift = Get<float>(vehicle, kLift);
    t.stance = static_cast<std::uint8_t>(Get<std::uint32_t>(vehicle, kStance) & 3);
    return t;
}

// The cabin's height (docs/re/vehicles.md, "Why a partner's truck stood too deep"). The game raises it only on a truck that its physics
// move, picks the arms' stance only on one you drive, and lifts one whose wheels are in the ground only by its own contacts (0x1F8E950):
// a truck of theirs is given all three.
void SetCabin(void* vehicle, const net::Truck& t) {
    char* v = static_cast<char*>(vehicle);
    game::WriteMemory(v + kRaise, &t.raise, sizeof(t.raise));
    game::WriteMemory(v + kLift, &t.lift, sizeof(t.lift));
    const float hold = 1;  // seconds until the game picks a stance itself
    game::WriteMemory(v + kStance + 0x28, &hold, sizeof(hold));
    if (Get<std::uint32_t>(v, kStance) == t.stance) return;
    // As 0x1F8CFA3 does it: from where the arms are now, over to the new stance's two angles and height.
    constexpr float kTo[4][3] = {{0, 0, 0}, {-0.204203f, 0.174533f, -0.31f}, {-0.610865f, 0.445059f, -0.35f}, {0.157080f, -0.139626f, 0}};
    const float done = Get<float>(v, kStance + 0xC), start = 0;
    for (int k = 0; k < 3; ++k) {
        const float now = Get<float>(v, kStance + 0x10 + 8 * k) * (1 - done) + Get<float>(v, kStance + 0x14 + 8 * k) * done;
        game::WriteMemory(v + kStance + 0x10 + 8 * k, &now, sizeof(now));
        game::WriteMemory(v + kStance + 0x14 + 8 * k, &kTo[t.stance][k], sizeof(float));
    }
    const std::uint32_t stance = t.stance;
    game::WriteMemory(v + kStance + 0xC, &start, sizeof(start));
    game::WriteMemory(v + kStance, &stance, sizeof(stance));
}

// The copies drawn now. The game asks for wheels and lights on its own threads: it only compares these addresses.
struct Shown {
    const void* vehicle;
    const void* instance;
    net::Truck truck;
    bool driven;  // its player is at the wheel
};
std::mutex g_shown_lock;
std::vector<Shown> g_shown;
std::atomic<bool> g_any_shown{false};
std::atomic<int> g_wheel_calls{0}, g_light_calls{0}, g_engine_calls{0};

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

// The truck's sound works out its engine from the vehicle, the driver's throttle and the engine speed (docs/re/vehicles.md, "The truck's
// sound"). A copy is only placed: all of it is 0 there. While the game works it out, the copy has its driver's.
struct Heard {  // the newest values, for the log
    float speed = 0, throttle = 0, rpm = 0, gear = 0, charge = 0;
    std::uint32_t power = 0, driven = 0;
    bool driver = false, copy = false;
};
std::mutex g_heard_lock;
Heard g_heard;
std::atomic<int> g_heard_calls{0};

using TruckSoundFn = void(__fastcall*)(void* sound, float dt, void* vehicle, void* driving, void* instance);
TruckSoundFn g_truck_sound = nullptr;
void __fastcall TruckSoundDetour(void* sound, float dt, void* vehicle, void* driving, void* instance) {
    net::Truck t;
    bool driven = false;
    const bool copy = FindShown(&t, [&](const Shown& s) { return s.vehicle == vehicle && (driven = s.driven, true); });
    Heard h;
    h.copy = copy, h.driver = driving != nullptr;
    h.speed = std::hypot(Get<float>(vehicle, 0x890), Get<float>(vehicle, 0x894), Get<float>(vehicle, 0x898));
    h.throttle = Get<float>(driving, 0x8), h.rpm = Get<float>(instance, 0x11C), h.gear = Get<float>(instance, 0xE8);
    h.charge = Get<float>(vehicle, 0x968), h.power = Get<std::uint32_t>(vehicle, 0x4E4), h.driven = Get<std::uint32_t>(vehicle, 0x4FC);
    if (copy || driving) {
        std::lock_guard<std::mutex> l(g_heard_lock);
        g_heard = h;
        ++g_heard_calls;
    }
    // Without a driving object the game has no engine sound to work out. A copy you do not sit in is lent one while its player drives.
    const bool lend = !driving && driven;
    if (!copy || !instance || !(driving || lend)) return g_truck_sound(sound, dt, vehicle, driving, instance);
    char* v = static_cast<char*>(vehicle);
    static thread_local LentDriving s_lent;
    if (lend) s_lent.boost = t.boost ? 1.5f : 1.0f, driving = &s_lent;
    auto& power = *reinterpret_cast<std::uint32_t*>(v + 0x4E4);
    auto& charge = *reinterpret_cast<float*>(v + 0x968);
    auto& throttle = *reinterpret_cast<float*>(static_cast<char*>(driving) + 0x8);
    auto& rpm = *reinterpret_cast<float*>(static_cast<char*>(instance) + 0x11C);
    auto* velocity = reinterpret_cast<float*>(v + 0x890);
    const auto* forward = reinterpret_cast<const float*>(v + 0x10C);
    const auto power0 = power;
    const float charge0 = charge, throttle0 = throttle, rpm0 = rpm, velocity0[3] = {velocity[0], velocity[1], velocity[2]};
    const EngineSound e = EngineOf(t.speed, WheelFloat(TruckWheel(vehicle, 0), 0x28));
    power = t.lamps ? 2 : 0;
    if (t.battery <= 5) charge = (*reinterpret_cast<float*>(v + 0x96C) - *reinterpret_cast<float*>(v + 0x9B0)) * ChargeShare(t.battery);
    throttle = e.throttle, rpm = e.rpm;
    for (int k = 0; k < 3; ++k) velocity[k] = forward[k] * e.speed;
    auto& at_wheel = *reinterpret_cast<void* volatile*>(v + 0x5C0);
    auto& in_use = *reinterpret_cast<volatile std::uint32_t*>(v + 0x4FC);
    void* const at_wheel0 = at_wheel;
    const std::uint32_t in_use0 = in_use;
    if (lend) at_wheel = driving, in_use = 1, ++g_engine_calls;  // the object first: who sees "driven" finds it
    g_truck_sound(sound, dt, vehicle, driving, instance);
    // Somebody may have got in meanwhile: then both are the game's own.
    if (lend && InterlockedCompareExchangePointer(const_cast<void* volatile*>(&at_wheel), at_wheel0, driving) == driving) in_use = in_use0;
    power = power0, charge = charge0, throttle = throttle0, rpm = rpm0;
    for (int k = 0; k < 3; ++k) velocity[k] = velocity0[k];
}

// Dev edition, once a second while you sit in a truck: what its sound is worked out from.
void LogHeard(void* riding, unsigned long long now) {
    static unsigned long long s_next = 0;
    if (!riding || now < s_next) return;
    s_next = now + 1000;
    const int calls = g_heard_calls.exchange(0);
    Heard h;
    {
        std::lock_guard<std::mutex> l(g_heard_lock);
        h = g_heard;
    }
    LOG("[passenger] sound of %s: %d calls, the game's own speed %.1f m/s, throttle %.2f, engine %.0f, gear %.2f, power %u, driven %u, charge %.0f, driver %d",
        h.copy ? "the copy" : "your truck", calls, h.speed, h.throttle, h.rpm, h.gear, h.power, h.driven, h.charge, h.driver);
}

// While you ride along: do the wheels and the lift that your game drew last frame agree with the driver's? Then one question.
void CheckRide(void* vehicle, const net::Truck& t, bool drives) {
    static float s_wheel = 0, s_lift = 0, s_most = 0;
    static int s_frames = 0;
    if (!t.detailed || !drives || !(Get<std::uint32_t>(vehicle, kPosed) & 4)) return;
    for (int k = 0; k < 4; ++k)
        if (const char* w = TruckWheel(vehicle, k)) s_wheel += std::fabs(DrawnLift(vehicle, w, k) - t.travel[k]) / 4;
    s_lift += std::fabs(Get<float>(vehicle, kLift) - t.lift), s_most = std::max(s_most, t.lift);
    if (++s_frames < 600) return;
    const float wheel = s_wheel / s_frames, lift = s_lift / s_frames;
    selfcheck::Auto("ride-wheels", wheel < 0.05f && lift < 0.03f, "600 frames along: the wheels here are %.3f m from the driver's, the lift %.3f m (theirs at most %.2f)", wheel, lift, s_most);
    selfcheck::Ask("ride-wheels", "You ride along: do the wheels stand on the ground, and do you both sit on your seats?");
    s_wheel = s_lift = s_most = 0, s_frames = 0;
}

void Display(Copy& c, const game::WorldTransform& x, net::Truck t, int player, std::vector<Shown>& shown) {
    if (!t.detailed || !g_wheel_poses) return TurnWheels(c, x, player, t);
    if (!c.riding) t.speed = 0, t.boost = false;
    char* const inst = TruckInstance(c.entity);
    if (inst) SetCabin(c.entity, t);
    shown.push_back({c.entity, inst, t, c.riding});
    if (!c.riding) c.engine = 0;
    else if (++c.engine == 1) g_engine_calls = 0;
    else if (c.engine == 300)
        LOG("[vehicle] player %d drives, 300 frames on: the game worked out their engine for you outside %d times; %.1f rad/s, powered %d, boost %d",
            player, g_engine_calls.load(), t.speed, t.lamps, t.boost);
    if (c.shown == 0) g_wheel_calls = g_light_calls = 0;
    if (++c.shown == 120)
        LOG("[vehicle] player %d's copy, 120 frames on: the game drew its wheels %d times and its lights %d times with theirs; steer %.2f, "
            "turn %.2f, wheel heights %.2f %.2f %.2f %.2f, powered %d, headlights %d (level %.2f here), battery state %u (%u here), raised %.2f m, "
            "stance %u, cabin %.2f m up here",
            player, g_wheel_calls.load(), g_light_calls.load(), t.steer, t.angle[0], t.travel[0], t.travel[1], t.travel[2], t.travel[3],
            t.lamps, t.headlights, Get<float>(c.entity, kLights + 0x58), t.battery, Get<std::uint8_t>(c.entity, kLights + 0xA9),
            t.raise, t.stance, CabinUp(c.entity));
}

std::uint64_t NameOf(const void* vehicle);
bool YoursNow(void* vehicle, bool riding, net::WorldEvent* out) {
    net::WorldEvent& e = *out;
    e.kind = net::EventKind::vehicle, e.flag = riding ? 1 : 0;
    e.guid = ToldKey(vehicle), e.vehicle = NameOf(vehicle);
    game::WorldTransform t{};
    if (!game::GetWorldTransform(vehicle, &t)) return false;
    std::memcpy(e.pos, t.pos, sizeof(e.pos));
    std::memcpy(e.rot, t.rot, sizeof(e.rot));
    const double ms = PreciseMs();
    std::memcpy(e.state.data(), &ms, sizeof(ms));
    net::EncodeTruck(e.state, ReadTruck(vehicle));
    net::EncodeKind(e.state, KindOf(vehicle));
    return true;
}

void SendYours(void* vehicle, bool riding) {
    if (!session::Active() || !session::PartnerConnected()) return;
    if (net::WorldEvent e; YoursNow(vehicle, riding, &e)) session::QueueEvent(e, riding ? 1 : net::kEventSends);
}

// The one you got out of last: it settles, and its lights go on changing (charging, empty). Told again when it did, at most once a
// second, until somebody drives it.
void* g_left = nullptr;
unsigned long long g_left_ms = 0;
net::WorldEvent g_left_told;
bool IsCopy(const void* vehicle);
std::vector<void*> Vehicles();
bool Stands(const void* vehicle);

void TellLeft(const void* riding, unsigned long long now) {
    if (!g_left || now - g_left_ms < 1000) return;
    g_left_ms = now;
    if (g_left == riding || IsCopy(g_left) || !Stands(g_left)) return void(g_left = nullptr);
    net::WorldEvent e;
    if (!session::Active() || !session::PartnerConnected() || !YoursNow(g_left, false, &e)) return;
    const net::WorldEvent& was = g_left_told;
    if (e.guid == was.guid && std::equal(e.state.begin() + 8, e.state.end(), was.state.begin() + 8) &&
        std::hypot(e.pos[0] - was.pos[0], e.pos[1] - was.pos[1], e.pos[2] - was.pos[2]) < 0.02) return;
    g_left_told = e;
    session::QueueEvent(e, net::kEventSends);
}

// The vehicles you made since the others got their copy of the world: told as soon as they stand, not first when somebody gets in (2026-12-31 11:12:31:
// the host's tri-cruiser was not on the pad for the guest), and told as gone when they are taken apart or stored.
struct Fresh {
    void* entity = nullptr;
    unsigned long long since = 0, missing = 0;
    bool told = false;
    net::WorldEvent last;
};
std::map<std::uint64_t, Fresh> g_fresh;  // by name; game thread

unsigned long long g_menu_ms = 0;  // a terminal's menu was open last
bool MenuNow(unsigned long long now) { return g_menu_ms && now - g_menu_ms < 1000; }

void TellGone(net::WorldEvent e) {
    if (!session::Active() || !session::PartnerConnected()) return;
    const double ms = PreciseMs();
    e.flag = 2;
    std::memcpy(e.state.data(), &ms, sizeof(ms));
    session::QueueEvent(e, net::kEventSends);
}

void TellNew(const void* riding, unsigned long long now) {
    static unsigned long long s_ms = 0;
    static int s_players = 0;
    if (now - s_ms < 1000) return;
    s_ms = now;
    int players = 0;
    for (int p = 0; p < session::kMaxPlayers; ++p) players |= session::PlayerConnected(p) << p;
    if (!session::Active() || !session::PartnerConnected()) return g_fresh.clear();
    if (std::exchange(s_players, players) != players)
        for (auto& [name, f] : g_fresh) f.told = false;
    const std::vector<void*> all = Vehicles();
    for (void* v : all) {
        const std::uint64_t name = IsCopy(v) ? 0 : NameOf(v);
        if (!name || !truckowner::New(name)) continue;
        Fresh& f = g_fresh[name];
        if (!f.since) f.since = now;
        f.entity = v;
    }
    for (auto it = g_fresh.begin(); it != g_fresh.end();) {
        Fresh& f = it->second;
        if (std::find(all.begin(), all.end(), f.entity) != all.end()) {
            f.missing = 0;
            // One a second and none while you drive: to the others the newest word is the vehicle you are at.
            // Not while the menu is open, which can still call it off. Then it stands under the floor, and the pad's lift brings it up (1.2 m, 2026-12-31 11:31:04).
            net::WorldEvent e;
            if (!riding && !MenuNow(now) && now - f.since >= 2000 && !IsCopy(f.entity) && YoursNow(f.entity, false, &e)) {
                const double moved = std::hypot(e.pos[0] - f.last.pos[0], e.pos[1] - f.last.pos[1], e.pos[2] - f.last.pos[2]);
                if (!f.told || moved > 0.05) {
                    LOG("[vehicle] your new %016llX stands at %.1f %.1f %.1f: told to the others%s", static_cast<unsigned long long>(it->first), e.pos[0], e.pos[1], e.pos[2], f.told ? " again, it moved" : "");
                    f.told = true, f.last = e;
                    session::QueueEvent(e, net::kEventSends);
                    return;
                }
            }
            ++it;
            continue;
        }
        if (!f.missing) f.missing = now;
        if (now - f.missing < 2000) {
            ++it;
            continue;
        }
        if (f.told) {
            TellGone(f.last);
            LOG("[vehicle] your %016llX is gone, taken apart or stored: told to the others", static_cast<unsigned long long>(it->first));
        }
        it = g_fresh.erase(it);
    }
}

// ---- Riding along, tried alone (dev edition; docs/re/truck-passenger.md, test passenger-copy) ----
// Your own last ride is kept; the button makes a pretended partner of it, whose truck copy drives it again with you in it.
static_assert(kPretended == session::kMaxPlayers - 1);
constexpr unsigned long long kCarryFreshMs = 2000;
struct RideAgain {
    enum { off, waits, drives, stands, left } phase = off;  // left: the driver got out
    std::vector<net::WorldEvent> ride;  // 30 a second
    std::size_t at = 0;
    unsigned long long since = 0, line = 0;
    double sent = 0, kept = 0;
} g_again;
std::atomic<bool> g_again_ask{false};

// The copy that takes you along: its driver is another player.
struct Carry {
    const void* copy = nullptr;
    game::WorldTransform placed{};
    unsigned long long drove = 0, line = 0;  // drove: it went faster than 1 m/s
    double drift = 0;  // the farthest the game moved the copy between two of our placings
} g_carry;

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

bool Stands(const void* vehicle) {
    const std::vector<void*> all = Vehicles();
    return std::find(all.begin(), all.end(), vehicle) != all.end();
}

void* BedNode(const void* vehicle) { return ReadPtr(ReadPtr(vehicle, 0x5F8), 0x50); }

void Under(void* entity, int depth, std::vector<void*>& out) {
    for (void* c = ReadPtr(entity, 0x88); c && depth < 6 && out.size() < 512; c = ReadPtr(c, 0x90)) out.push_back(c), Under(c, depth + 1, out);
}

// Cargo left on a vehicle that is removed keeps its record without an entity, and the game crashes on it (docs/re/vehicles.md, "Cargo on
// the bed, shared"): it comes off first, and loose pieces no longer hang on it.
std::array<std::uint8_t, 16> GuidOf(const void* entity) { return Get<std::array<std::uint8_t, 16>>(entity, 0x10); }
// Not freed, not another one in its place and not being removed (+0x98 bit 29, as decoys.cpp). A change of world takes the copies away before the
// game says it loads (2026-12-31 00:34:08: the guest's game crashed as a copy was placed that was no more).
bool Lives(const Copy& c) { return IsVehicle(c.entity) && GuidOf(c.entity) == c.id && !(Get<std::uint64_t>(c.entity, 0x98) >> 29 & 1); }

using SavedFn = std::uint8_t(__fastcall*)(void*);
SavedFn g_saved = nullptr;
std::uint8_t __fastcall SavedDetour(void* vehicle) {
    AcquireSRWLockShared(&g_made_lock);
    const bool made = std::any_of(g_made.begin(), g_made.end(), [&](const auto& m) { return m.first == vehicle && m.second == GuidOf(vehicle); });
    ReleaseSRWLockShared(&g_made_lock);
    if (!made) return g_saved(vehicle);
    static std::atomic<bool> s_told{false};
    if (!s_told.exchange(true)) selfcheck::Auto("vehicle-copy-save", true, "a vehicle made here for another player is left out of the save");
    return 0;
}
void PublishMade() {
    std::vector<std::pair<const void*, std::array<std::uint8_t, 16>>> made;
    for (const auto& [player, c] : g_copies)
        if (c.entity && !c.own) made.emplace_back(c.entity, c.id);
    AcquireSRWLockExclusive(&g_made_lock);
    g_made.swap(made);
    ReleaseSRWLockExclusive(&g_made_lock);
}

void Drop(Copy& c) {
    if (c.entity && !c.own && Lives(c)) {
        game::WorldTransform t{};
        if (void* node = BedNode(c.entity); node && game::GetWorldTransform(c.entity, &t)) floor::EmptyBed(node, t);
        std::vector<void*> children;
        Under(c.entity, 0, children);
        floor::LetGoOfLoose(children);
        game::RemoveEntity(c.entity, false);
    }
    if (!c.own) g_stand_ins.erase(c.entity);
    c.entity = nullptr, c.own = false;
}

// Host: a guest's vehicle, made here for it, is one of your world from now on: in the save, by its own number, told as any new one of yours.
bool Keep(Copy& c) {
    if (session::MyPlayer() != 0 || !c.entity || c.own || !(c.name >> 41 & 7) || !Lives(c) || g_stand_ins.contains(c.entity)) return false;
    if (net::WorldEvent e; YoursNow(c.entity, false, &e)) TellGone(e);  // by the name that nobody has any more
    LOG("[vehicle] %016llX, made by a guest who left that world, stays in yours as %016llX", static_cast<unsigned long long>(c.name), static_cast<unsigned long long>(net::WheelId(Get<std::uint64_t>(c.entity, 0x320))));
    c.entity = nullptr, c.passed = true;
    PublishMade();
    return true;
}

// By their names (truckowner::Names): the same vehicle wherever it stands, and never another one beside it. While a name is not known, by place:
// Each world has the same parked trucks: theirs, copied here, would stand beside yours (2026-12-22 00:07, "cars got
// duplicated"). Yours of the same kind nearest to where theirs first appeared, within 5 m, is the one that follows them. Until 2026-12-28
// it was hidden and a copy without cargo drove instead: the boxes on its bed stayed behind.
// Looked for again each second: yours may be built after the copy (you come near it later). Not one you drove since: that one
// is where you left it.
bool TakeYours(int player, Copy& c, const void* riding, unsigned long long now, bool first = false) {
    c.look_ms = now;
    void* best = nullptr;
    double best_m = 5.0;
    for (void* v : Vehicles()) {
        if (v == riding || IsCopy(v) || ToldKey(v) != c.key) continue;
        const std::uint64_t mine = NameOf(v);
        const bool same = c.name && mine == c.name;
        if (v == g_driven && g_driven_ms > c.made_ms && !(same && c.riding)) continue;
        game::WorldTransform t{};
        if (!game::GetWorldTransform(v, &t)) continue;
        const double d = std::hypot(t.pos[0] - c.from[0], t.pos[1] - c.from[1], t.pos[2] - c.from[2]);
        if (same) {
            best = v, best_m = d;
            break;
        }
        if (d > best_m) continue;
        if (truckowner::Names::Another(c.name, mine)) {  // each made one of the same kind, side by side (2026-12-31 00:15:36)
            static std::set<std::pair<std::uint64_t, std::uint64_t>> s_told;
            if (s_told.emplace(c.name, mine).second)
                selfcheck::Auto("crafted-apart", true, "player %d's vehicle %016llX and yours %016llX, of the same kind and %.1f m apart, are two: yours stays yours",
                                player, static_cast<unsigned long long>(c.name), static_cast<unsigned long long>(mine), d);
            continue;
        }
        best = v, best_m = d;
    }
    if (!best && first) {
        // A vehicle made in another player's game, which stands here as that one left it: it is the one that is driven now.
        for (auto it = g_copies.begin(); it != g_copies.end(); ++it) {
            Copy& o = it->second;
            if (&o == &c || !o.entity || o.own || o.riding || o.entity == riding || o.key != c.key) continue;
            const bool elsewhere = std::hypot(o.at.pos[0] - c.from[0], o.at.pos[1] - c.from[1], o.at.pos[2] - c.from[2]) > 5;
            if (o.name && c.name ? o.name != c.name : !kDevTools || elsewhere) continue;
            c.entity = o.entity, c.id = o.id, c.shown = 0;
            LOG("[vehicle] what player %d parked is driven by player %d now: no second one", o.owner >= 0 ? o.owner : it->first, player);
            o.entity = nullptr, o.handed = o.passed = true;
            if (it->first >= kParked) g_copies.erase(it);
            return true;
        }
    }
    if (!best) return false;
    Drop(c);
    c.entity = best, c.own = true, c.shown = 0;
    if (Line()) LOG("[vehicle] your own %s %p, %.1f m from where theirs appeared, follows them", Name(best), best, best_m);
    return true;
}

// How what hangs on it (its cargo too) moves with it: the farthest from it.
void LogLoad(const Copy& c, int player) {
    game::WorldTransform t{};
    if (!game::GetWorldTransform(c.entity, &t)) return;
    int n = 0;
    double most = 0;
    const void* who = nullptr;
    for (void* ch = ReadPtr(c.entity, 0x88); ch && n < 200; ch = ReadPtr(ch, 0x90), ++n) {
        game::WorldTransform x{};
        if (!game::GetWorldTransform(ch, &x)) continue;
        const double d = std::hypot(x.pos[0] - t.pos[0], x.pos[1] - t.pos[1], x.pos[2] - t.pos[2]);
        if (d > most) most = d, who = ch;
    }
    LOG("[vehicle] your own one, driven by player %d: %d thing(s) hang on it, the farthest %s at %.1f m", player, n, Name(who), most);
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
        if (e.flag == 2) {  // that one is no more in its maker's game
            c.stamp = point.ms;
            for (auto& [key, o] : g_copies) {
                if (o.name != e.vehicle || !e.vehicle || o.own || o.riding || o.entity == riding) continue;
                if (o.entity) selfcheck::Auto("vehicle-gone", true, "player %d's %016llX was taken apart or stored: gone here too", player, static_cast<unsigned long long>(e.vehicle));
                Drop(o);
                o.passed = true;
            }
            // Yours, and the host took it apart or stored it: gone. The other way round it stays: a guest's garage goes with the guest.
            if (player == 0 && session::MyPlayer() > 0 && e.vehicle >> 41 & 7 && visit::Here() && !truckowner::Waits() && !game::ReadGameState().loading)
                for (void* v : Vehicles()) {
                    if (IsCopy(v) || NameOf(v) != e.vehicle || v == riding) continue;
                    Copy yours;
                    yours.entity = v, yours.id = GuidOf(v);
                    Drop(yours);
                    g_fresh.erase(e.vehicle);
                    if (g_left == v) g_left = nullptr;
                    selfcheck::Auto("vehicle-gone", true, "the host took your %016llX apart or stored it: gone here too", static_cast<unsigned long long>(e.vehicle));
                    break;
                }
            continue;
        }
        const bool other = c.key != e.guid || truckowner::Names::Another(c.name, e.vehicle);
        const bool parks = other && c.name && e.vehicle && player != kPretended;  // it took another one: this one stays where it stands
        if (parks && !c.own && (c.entity || (!c.handed && !c.passed))) {
            LOG("[vehicle] player %d took another one: %016llX stays where it stands", player, static_cast<unsigned long long>(c.name));
            c.riding = false, c.owner = player, c.path.Reset();
            g_copies[g_next_parked++] = std::move(c);
            c.entity = nullptr;
        }
        if (!parks && c.entity && c.entity == riding && player != kPretended && (!e.flag || other)) {  // you are in it, its driver is not
            c.riding = false, c.stamp = point.ms;
            continue;
        }
        if (other) {
            Drop(c);
            c = Copy{};
            c.key = e.guid;
        }
        if (e.vehicle) c.name = e.vehicle;
        c.riding = e.flag != 0;
        if (c.riding) c.handed = c.passed = false;
        std::memcpy(c.at.pos, e.pos, sizeof(c.at.pos));
        std::memcpy(c.at.rot, e.rot, sizeof(c.at.rot));
        c.at_ms = received;
        c.stamp = point.ms;
        point.truck = c.truck = net::DecodeTruck(e.state);
        c.kind = net::DecodeKind(e.state);
        std::memcpy(point.pos, e.pos, sizeof(point.pos));
        std::memcpy(point.rot, e.rot, sizeof(point.rot));
        c.path.Add(point);
    }
    g_in.clear();
}

void RideAgainTick(void* riding, unsigned long long now) {
    RideAgain& a = g_again;
    const bool alone = !session::PartnerConnected(), ask = g_again_ask.exchange(false);
    const bool stop = !alone || (ask && a.phase != RideAgain::off);  // the press that starts it does not stop it
    const double ms = PreciseMs();
    if (a.phase == RideAgain::off) {
        if (alone && riding && riding != g_along && !IsCopy(riding) && std::strstr(Name(riding), "Truck")) {
            if (riding != g_vehicle) a.ride.clear();  // got in
            net::WorldEvent e;
            if (ms - a.kept >= kSendMs && a.ride.size() < 1800 && YoursNow(riding, true, &e)) a.kept = ms, a.ride.push_back(e);
        }
        if (!ask) return;
        if (!alone || riding || a.ride.size() < 300) {
            LOG("[passenger] ride again: not now (alone %d, in a vehicle %d, %zu moments kept)", alone, riding != nullptr, a.ride.size());
            feed::Post(!alone ? "Passenger test: only alone" : riding ? "Passenger test: get out first" : "Passenger test: drive your truck for 10 seconds or more first");
            return;
        }
        for (void* v : Vehicles()) {
            game::WorldTransform t{};
            const double* p = a.ride[0].pos;
            if (game::GetWorldTransform(v, &t) && std::hypot(t.pos[0] - p[0], t.pos[1] - p[1], t.pos[2] - p[2]) < 7) {
                feed::Post("Passenger test: a vehicle stands where the ride began. Drive again and stop farther away");
                return;
            }
        }
        a.phase = RideAgain::waits, a.at = 0, a.since = 0, a.sent = 0;
        LOG("[passenger] ride again: a copy of your truck waits at %.1f %.1f %.1f, %zu moments", a.ride[0].pos[0], a.ride[0].pos[1], a.ride[0].pos[2], a.ride.size());
        feed::Post("Passenger test: a copy of your truck waits where your ride began. Get in");
    }
    const auto it = g_copies.find(kPretended);
    void* const copy = it != g_copies.end() ? it->second.entity : nullptr;
    const bool in_it = copy && copy == riding;
    if (a.phase == RideAgain::waits) {
        if (!in_it) a.since = now;
        else if (now - a.since >= 3000) a.phase = RideAgain::drives, LOG("[passenger] ride again: it drives");
    } else if (a.phase == RideAgain::stands && now - a.since >= 5000) {
        a.phase = RideAgain::left, a.since = now;
    }
    if (stop) a.phase = RideAgain::left, a.since = now;
    if (a.phase == RideAgain::left && !in_it && now - a.since >= (stop ? 0 : 5000)) {
        if (it != g_copies.end()) Drop(it->second), g_copies.erase(it);
        a.phase = RideAgain::off;
        passenger::SetCarried(g_along);
        LOG("[passenger] ride again: over, the copy removed");
        feed::Post("Passenger test: over");
        return;
    }
    if (ms - a.sent < kSendMs) return;
    a.sent = ms;
    if (a.phase == RideAgain::drives && ++a.at + 1 >= a.ride.size()) a.phase = RideAgain::stands, a.since = now, LOG("[passenger] ride again: it stopped");
    if (a.phase == RideAgain::left && it != g_copies.end() && !it->second.riding) return;  // told already
    net::WorldEvent e = a.ride[a.at];
    e.flag = a.phase == RideAgain::left ? 0 : 1;
    std::memcpy(e.state.data(), &ms, sizeof(ms));
    std::lock_guard<std::mutex> l(g_in_lock);
    g_in.push_back({kPretended, e, now});
}

// A copy whose driver sits in it.
bool Driven(const void* vehicle) {
    return std::any_of(g_copies.begin(), g_copies.end(), [&](const auto& pair) { return pair.second.entity == vehicle && pair.second.riding; });
}

// "Ride along" for the nearest vehicle within 6 m, if it is a truck: another player's that they drive. An empty one only alone: to the
// others whoever sits in a truck that nobody else drives is its driver.
void OfferRide(void* local_entity, const void* riding) {
    prompts::Ride ride = prompts::Ride::none;
    game::WorldTransform me{};
    if (!riding && game::GetWorldTransform(local_entity, &me)) {
        const bool alone = kDevTools && !session::PartnerConnected();
        double best = 6;
        for (void* v : Vehicles()) {
            game::WorldTransform t{};
            if (!game::GetWorldTransform(v, &t)) continue;
            const double d = std::hypot(me.pos[0] - t.pos[0], me.pos[1] - t.pos[1], me.pos[2] - t.pos[2]);
            if (d >= best) continue;
            best = d;
            const bool truck = game::IsKindOf(v, ".?AVDSVehicleTruck@@");
            ride = Driven(v) ? truck ? prompts::Ride::driven : prompts::Ride::taken : truck && alone ? prompts::Ride::empty : prompts::Ride::none;
        }
    }
    prompts::OfferRide(ride);
}

// ---- One driver for each truck (truckowner.hpp; docs/re/vehicles.md, "One owner for each truck") ----
constexpr std::size_t kVehicleId = 0x320;  // the game's number of it (net::WheelId)
std::map<void*, std::array<double, 3>> g_stood;  // where each truck and bike stood before somebody drove it
bool g_gave_way = false;                         // the host named another as the driver of the truck you got into
struct OneTruck {                                // for the check: another player drives your truck, or one gave theirs to another
    int gives = -1, drives = -1;
    unsigned long long since = 0;
    bool told = false;
} g_one;
// The bike you got on in the same moment as another player, who keeps it: you get off. A bike has one seat.
struct GiveUp {
    void* bike = nullptr;
    int driver = -1;
    unsigned long long since = 0;
    bool late = false;
} g_give_up;

std::uint64_t IdOf(const void* vehicle) { return net::WheelId(Get<std::uint64_t>(vehicle, kVehicleId)); }
// A copy made here is called what its player calls it.
std::uint64_t NameOf(const void* vehicle) {
    for (const auto& [player, c] : g_copies)
        if (vehicle && c.entity == vehicle && !c.own) return c.name;
    return truckowner::Name(IdOf(vehicle));
}

bool IsBike(const void* v) { return v && KindOf(v) == net::VehicleKind::bike; }

// Host: a guest got into a vehicle of its own copy of your world. The numbers are compared with what stands here.
void CheckNumber(int player, const net::WheelSay& s, bool shared) {
    for (const auto& [v, stood] : g_stood) {
        if (!shared) break;  // made after the copy: its own number, whatever stands beside it
        const bool number = IdOf(v) == s.id, kind = Key(v) == s.kind;
        const double off = std::hypot(stood[0] - s.stood[0], stood[1] - s.stood[1], stood[2] - s.stood[2]);
        if (shared ? !number : number || !kind || off > 6 || IsCopy(v)) continue;
        return selfcheck::Auto("truck-key", shared && kind, "guest %d is in vehicle %016llX, %s; here %016llX is %s kind and stood %.1f m from there", player,
                               static_cast<unsigned long long>(s.id), shared ? "made before the guest joined" : "made after it", static_cast<unsigned long long>(IdOf(v)),
                               kind ? "of the same" : "of another", off);
    }
    LOG("[truck] guest %d is in vehicle %016llX, %s: nothing here to compare it with", player, static_cast<unsigned long long>(s.id),
        shared ? "made before it joined" : "made after it joined");
}

// The bike is the other one's: off it, by the game's own order, asked for again until you are.
void GetOffBike(const void* riding, unsigned long long now) {
    GiveUp& g = g_give_up;
    if (!g.bike) return;
    const auto it = g_copies.find(g.driver);
    if (riding != g.bike && it == g_copies.end()) return void(g = {});  // they left the session: nothing to check
    const bool follows = it != g_copies.end() && (it->second.entity == g.bike || !it->second.riding);  // or they are off it again
    if (riding == g.bike) {
        passenger::GetOut();
        if (g.late || now - g.since < 10000) return;
        g.late = true;
        return selfcheck::Auto("bike-one-owner", false, "you are still on the bike that player %d has, 10 s after both got on", g.driver);
    }
    if (!g.late) selfcheck::Auto("bike-one-owner", follows, "you got off %llu ms after player %d was given the bike; the bike here is %s", now - g.since, g.driver, follows ? "theirs" : "NOT theirs");
    selfcheck::Ask("bike-one-owner", "You and %s got on the same bike and they kept it. Did you get off as usual, and is there only one bike now?", session::DisplayName(g.driver).c_str());
    g = {};
}

// `from`'s truck here is the one `to` drives: it follows `to`, and what was made for one of them goes.
void GiveTo(Copy& from, Copy& to, const void* riding) {
    from.riding = false, from.handed = true, from.stands = nullptr;  // theirs stands nowhere by itself
    if (!from.entity || from.entity == to.entity) return void((from.entity = nullptr, from.own = false));
    if (from.entity == riding || !to.entity || (from.own && !to.own && to.entity != riding)) {
        Drop(to);
        to.entity = from.entity, to.id = from.id, to.own = from.own, to.shown = 0;
        from.entity = nullptr, from.own = false;
    } else {
        Drop(from);
    }
}

// Two got into the same truck in the same moment: the host's word who drives it. The other one is a passenger from here on, in every game.
void OneDriver(void* riding, unsigned long long now) {
    truckowner::AfterLoad();
    if (!session::Active() || !session::PartnerConnected()) {
        g_stood.clear(), g_gave_way = false, g_one = {}, g_give_up = {};
        return truckowner::Reset();
    }
    GetOffBike(riding, now);
    std::vector<void*> all = Vehicles();
    std::erase_if(g_stood, [&](const auto& s) { return std::find(all.begin(), all.end(), s.first) == all.end(); });
    for (void* v : all) {
        game::WorldTransform t{};
        if (KindOf(v) == net::VehicleKind::unknown || !game::GetWorldTransform(v, &t)) continue;
        if (!g_stood.contains(v) || (v != riding && !Driven(v))) g_stood[v] = {t.pos[0], t.pos[1], t.pos[2]};
    }
    const bool carried = g_carry.copy != nullptr;
    if (!riding || !carried) g_gave_way = false;  // out of it, or the wheel is yours now
    net::WheelSay mine;
    if (const auto it = g_stood.find(riding); it != g_stood.end() && !g_along && (!carried || g_gave_way)) {
        // One made here for another player has no number of its own that anybody knows: its name, or what that player drove last.
        for (const auto& [player, c] : g_copies)
            if (c.entity == riding && !c.own) mine.id = c.name, mine.of = c.name ? net::kWheelNamed : static_cast<std::uint8_t>(player + 1);
        if (!mine.of) mine.id = IdOf(riding);
        mine.kind = ToldKey(riding);
        std::copy(it->second.begin(), it->second.end(), mine.stood);
        if (mine.id || mine.of) mine.state = carried || g_give_up.bike ? net::WheelState::gave_way : net::WheelState::drives;
    }
    const auto drivers = truckowner::Tick(mine, &CheckNumber, now);
    const int me = session::MyPlayer();
    int gives = -1;
    for (int p = 0; p < 4; ++p) {
        const int q = drivers[p] == net::kWheelNobody ? p : drivers[p];
        if (q == p) continue;
        const auto to = g_copies.find(q);
        const bool there = q == me || (to != g_copies.end() && to->second.riding && now < to->second.at_ms + kCarryFreshMs);
        if (!there) continue;  // no news of them yet
        gives = p, g_one.drives = q;
        if (p != me) {
            const auto from = g_copies.find(p);
            if (from == g_copies.end()) continue;
            Copy yours;  // you drive it
            yours.entity = riding, yours.own = true;
            GiveTo(from->second, q == me ? yours : to->second, riding);
            continue;
        }
        if (mine.state != net::WheelState::drives || ToldKey(riding) != to->second.key) continue;
        bool own = true;  // or the copy of a truck another player parked
        for (auto& [player, c] : g_copies)
            if (player != q && c.entity == riding) own = c.own, c.entity = nullptr, c.own = false, c.handed = true;
        if (to->second.entity != riding) {
            Drop(to->second);
            to->second.entity = riding, to->second.id = GuidOf(riding), to->second.own = own, to->second.shown = 0;
        }
        if (IsBike(riding)) {
            SendYours(riding, false);
            g_give_up = {riding, q, now};
            LOG("[truck] you and player %d got on the same bike %016llX: they keep it, you get off", q, static_cast<unsigned long long>(mine.id));
            feed::Post("%s was first on this bike", session::DisplayName(q).c_str());
            continue;
        }
        g_gave_way = true;
        LOG("[truck] you and player %d got into the same truck %016llX: they drive it, you are the passenger", q, static_cast<unsigned long long>(mine.id));
    }
    if (gives != g_one.gives) g_one.gives = gives, g_one.since = now, g_one.told = false;
    if (g_one.gives < 0 || g_one.told) return;
    const auto from = g_copies.find(g_one.gives);
    const auto to = g_copies.find(g_one.drives);
    // Who gave a bike away is off it soon, and checks that itself (GetOffBike).
    const bool bike = IsBike(g_one.drives == me ? riding : to != g_copies.end() ? to->second.entity : nullptr);
    if (now - g_one.since < (bike ? 1000 : 3000)) return;
    g_one.told = true;
    if (bike && g_one.gives == me) return;
    // What stands here now: the truck of the one who drives, and nothing for the one who gave way.
    const bool none = g_one.gives == me || from == g_copies.end() || !from->second.entity;
    const bool one = g_one.drives == me ? riding && !carried : to != g_copies.end() && to->second.entity && (g_one.gives != me || (carried && to->second.entity == riding));
    selfcheck::Auto(bike ? "bike-one-owner" : "truck-one-owner", none && one, "player %d gave way to player %d in the same one: %s, %s", g_one.gives, g_one.drives,
                    none ? "no second one here" : "a second one is still here", one ? "and the driver's is" : "but the driver's is not as it should be");
    if (bike) return;
    if (g_one.gives == me || g_one.drives == me)
        selfcheck::Ask("truck-one-owner", "You and %s got into the same truck. Is there one truck, with one of you as the driver and the other beside them?",
                       session::DisplayName(g_one.gives == me ? g_one.drives : g_one.gives).c_str());
}

// The game's normal truck or tri-cruiser, for one of a partner's that cannot be loaded here. Null: not yet, or none (*failed).
void* StandInFor(void* local_entity, net::VehicleKind kind, bool* failed) {
    constexpr std::array<std::uint8_t, 16> kTruck{0x75, 0x4F, 0x6F, 0xBA, 0x03, 0x09, 0x4C, 0x1F, 0x94, 0x0B, 0xCC, 0xF5, 0xB2, 0xB3, 0xC2, 0xFD};
    constexpr std::array<std::uint8_t, 16> kBike{0x95, 0xEC, 0x3F, 0xF3, 0x63, 0xC5, 0x4F, 0x2F, 0xAE, 0xD8, 0x51, 0x34, 0xF0, 0xE3, 0x24, 0xD4};
    *failed = true;
    if (kind == net::VehicleKind::unknown) return nullptr;
    const auto& key = kind == net::VehicleKind::truck ? kTruck : kBike;
    const auto h = g_held.find(key);
    if (void* res = h != g_held.end() ? game::HeldResource(h->second) : nullptr) return res;
    return castload::VehicleResource(local_entity, key, failed);
}

// Every vehicle here by its name, when their number changes: two of one name are one too many.
void LogAll(unsigned long long now) {
    static std::size_t s_count = 0;
    static unsigned long long s_ms = 0;
    if (now - s_ms < 2000) return;
    s_ms = now;
    const std::vector<void*> all = Vehicles();
    if (all.size() == s_count) return;
    s_count = all.size();
    std::map<std::uint64_t, int> names;
    std::string text;
    for (void* v : all) {
        const std::uint64_t name = NameOf(v);
        const bool made = std::any_of(g_copies.begin(), g_copies.end(), [&](const auto& pair) { return pair.second.entity == v && !pair.second.own; });
        if (name) ++names[name];
        game::WorldTransform t{};
        game::GetWorldTransform(v, &t);
        char b[96];
        std::snprintf(b, sizeof(b), " %016llX%s at %.0f %.0f;", static_cast<unsigned long long>(name), made ? " (made for another)" : "", t.pos[0], t.pos[1]);
        if (text.size() < 1500) text += b;
    }
    LOG("[vehicle] %zu stand here:%s", all.size(), text.c_str());
    const auto twice = std::find_if(names.begin(), names.end(), [](const auto& n) { return n.second > 1; });
    if (names.empty()) return;
    selfcheck::Auto("vehicle-once", twice == names.end(), "%zu vehicle(s) with a name here, %016llX stands %d time(s)", names.size(),
                    static_cast<unsigned long long>(twice == names.end() ? 0 : twice->first), twice == names.end() ? 0 : twice->second);
}

// `riding`: the vehicle you are in. A copy you got into stays as it is until you get out (2026-12-19 13:15: the host
// got into a guest's truck copy; it was removed with the player in it when that guest left, and the game crashed reading it).
void TickCopies(void* local_entity, unsigned long long now, const void* riding) {
    static double s_frame = 0;
    const double precise = PreciseMs(), dt = s_frame ? std::min(precise - s_frame, 1000.0) : 0.0;
    s_frame = precise;
    const bool linked = session::Active() && session::PartnerConnected();
    TakeNews(riding);
    if constexpr (kDevTools) OneDriver(const_cast<void*>(riding), now);
    OfferRide(local_entity, riding);
    void* carried = nullptr;
    prompts::Seat sits = g_along ? prompts::Seat::stands : prompts::Seat::none;
    std::vector<Shown> shown;
    for (auto it = g_copies.begin(); it != g_copies.end();) {
        Copy& c = it->second;
        if (it->first >= kParked && !c.entity && (c.handed || c.passed)) {
            it = g_copies.erase(it);
            continue;
        }
        const int who = c.owner >= 0 ? c.owner : it->first;
        // The network thread stamps an update after this frame read the clock: at_ms may be ahead of now (unsigned
        // now - at_ms then wrapped, and every copy was removed as stale right after it was made, 2026-12-19).
        const unsigned long long age = now > c.at_ms ? now - c.at_ms : 0;
        if (c.own && !Stands(c.entity)) c.entity = nullptr, c.own = false;  // gone with its area
        if (c.entity && !c.own && !c.recheck && !Lives(c) && c.name && g_menu_ms && now - g_menu_ms < 5000) {
            LOG("[vehicle] player %d's %016llX was taken apart or stored by you: not made again", who, static_cast<unsigned long long>(c.name));
            net::WorldEvent e;
            e.kind = net::EventKind::vehicle, e.guid = c.key, e.vehicle = c.name;
            std::memcpy(e.pos, c.at.pos, sizeof(e.pos)), std::memcpy(e.rot, c.at.rot, sizeof(e.rot));
            net::EncodeTruck(e.state, c.truck), net::EncodeKind(e.state, c.kind);
            if (session::MyPlayer() == 0) TellGone(e);
            Drop(c);
            c.passed = true;
        }
        if (c.entity && !c.own && (!Lives(c) || (c.recheck && !Stands(c.entity)))) {
            selfcheck::Auto("vehicle-copy-gone", true, "the game took player %d's vehicle copy away: let go of, made again later", who);
            Drop(c);
            c.gone_ms = now;
        } else if (c.entity && !c.own && c.recheck) {
            selfcheck::Auto("vehicle-copy-kept", true, "player %d's vehicle copy stands after the load: kept, no second one", who);
        }
        c.recheck = false;
        const bool pretended = it->first == kPretended && g_again.phase != RideAgain::off;
        const bool present = pretended || (linked && session::PlayerConnected(who));
        // Its driver takes you along: it goes on following them with you in it.
        const bool carries = present && c.entity && c.entity == riding && c.riding && age < kCarryFreshMs && game::IsKindOf(c.entity, ".?AVDSVehicleTruck@@");
        if (carries) carried = c.entity;
        const auto action = carries ? CopyAction::display : DecideCopy(c.entity && c.entity == riding, present, c.riding && age > kStaleMs);
        if (action == CopyAction::keep_local) {
            static bool s_logged = false;
            game::GetWorldTransform(c.entity, &c.at);  // where you leave it, it stays (it went back to where they had parked it)
            c.path.Reset();
            if (!s_logged && Line()) LOG("[vehicle] you are in player %d's vehicle copy: kept, not moved, until you get out", it->first);
            s_logged = true;
            if (c.own && !c.riding) c.entity = nullptr, c.own = false, c.handed = true;  // yours again: you drive it
            ++it;
            continue;
        }
        if (action == CopyAction::remove) {
            if (!present) Keep(c);
            if (c.entity) LOG("[vehicle] player %d's vehicle copy removed (%s)", who, present ? "no news" : "driver disconnected");
            Drop(c);
            it = g_copies.erase(it);
            continue;
        }
        // They got out and it stands still: your own one stays where theirs stopped.
        if (c.own && !c.riding && age > 1500) {
            LOG("[vehicle] player %d parked: your own %p %s there", it->first, c.entity, game::PlaceEntity(c.entity, c.at) ? "stands" : "could NOT be put");
            c.stands = c.entity, c.entity = nullptr, c.own = false, c.handed = true;
        }
        if (c.stands) {
            game::WorldTransform t{};
            if (c.riding || c.stands == riding || IsCopy(c.stands) || !Stands(c.stands) || !game::GetWorldTransform(c.stands, &t) ||
                std::hypot(t.pos[0] - c.at.pos[0], t.pos[1] - c.at.pos[1], t.pos[2] - c.at.pos[2]) > 1) {
                c.stands = nullptr;
            } else if (char* const inst = TruckInstance(c.stands); inst && c.truck.detailed) {
                SetCabin(c.stands, c.truck);
                shown.push_back({c.stands, inst, c.truck});
            }
        }
        // Two have told of the same one: the newest word is where it stands.
        if (!c.entity && c.name && !c.riding)
            c.passed |= std::any_of(g_copies.begin(), g_copies.end(), [&](const auto& pair) { return pair.second.name == c.name && pair.second.at_ms > c.at_ms; });
        // The one you sit in, told by another who sat in it too for a moment: no second one on top of it (2026-12-28 18:46:57).
        game::WorldTransform mine{};
        const bool sits_in_it = !c.entity && riding && c.name && NameOf(riding) == c.name;
        if (sits_in_it || (!c.entity && riding && !IsCopy(riding) && ToldKey(riding) == c.key && !truckowner::Names::Another(c.name, NameOf(riding)) && game::GetWorldTransform(const_cast<void*>(riding), &mine) &&
            std::hypot(mine.pos[0] - c.at.pos[0], mine.pos[1] - c.at.pos[1], mine.pos[2] - c.at.pos[2]) < 5)) {
            if (!c.riding) c.handed = true, c.passed = sits_in_it;
            ++it;
            continue;
        }
        if (!c.entity && !c.handed && !c.passed && !pretended) {
            std::memcpy(c.from, c.at.pos, sizeof(c.from)), c.made_ms = now;
            TakeYours(who, c, riding, now, true);
        }
        if (!c.entity && !c.handed && !c.passed && !g_copies_off && (!c.gone_ms || now - c.gone_ms > 3000)) {
            auto h = g_held.find(c.key);
            void* res = h != g_held.end() ? game::HeldResource(h->second) : nullptr;
            bool failed = false;
            if (!res) {
                // No negative cache entry for a peer's unknown add-on. Hold can supply it later.
                if (variants::Resolve(Hex(c.key),false)==variants::Source::unavailable) failed=true;
                else res = castload::VehicleResource(local_entity, c.key, &failed);
            }
            const bool stand_in = kDevTools && !res && failed && (res = StandInFor(local_entity, c.kind, &failed));
            if (!res) {
                if (failed && !c.missing_logged) {
                    c.missing_logged = true;
                    LOG("[vehicle] player %d rides %s: that vehicle cannot be loaded here: not shown",
                        it->first, Hex(c.key).c_str());
                    selfcheck::Auto("vehicle-same", false, "player %d rides %s, which this game cannot load", it->first, Hex(c.key).c_str());
                }
            } else {
                c.entity = game::CreateEntity(res, c.at), c.id = GuidOf(c.entity);
                LOG("[vehicle] player %d's vehicle %s: copy %s at %.1f %.1f %.1f", it->first, Hex(c.key).c_str(),
                    c.entity ? "made" : "NOT made (CreateEntity failed: copies off)", c.at.pos[0], c.at.pos[1], c.at.pos[2]);
                if (!c.entity) g_copies_off = true;
                if (c.entity && stand_in) {
                    g_stand_ins[c.entity] = c.key;
                    c.asked = true;  // it does not look the same
                    static std::set<std::pair<int, std::array<std::uint8_t, 16>>> s_said;
                    if (s_said.emplace(it->first, c.key).second) {
                        const bool truck = c.kind == net::VehicleKind::truck;
                        LOG("[vehicle] player %d rides %s, which this game does not have: the game's normal %s stands in for it", it->first, Hex(c.key).c_str(), truck ? "truck" : "tri-cruiser");
                        feed::Post("%s drives a vehicle your game does not have: you see a normal %s", session::DisplayName(it->first).c_str(), truck ? "truck" : "tri-cruiser");
                        selfcheck::Auto("vehicle-stand-in", KindOf(c.entity) == c.kind, "player %d's %s is shown as %s %s", it->first, truck ? "truck" : "bike", Name(c.entity), Hex(Key(c.entity)).c_str());
                    }
                }
                if (c.entity && !stand_in) {
                    if (!c.riding) selfcheck::Auto("vehicle-new", true, "player %d's %016llX stands here before anybody sat in it, or parked", who, static_cast<unsigned long long>(c.name));
                    selfcheck::Auto("vehicle-same", Key(c.entity) == c.key, "player %d rides %s, the copy is %s", it->first, Hex(c.key).c_str(), Hex(Key(c.entity)).c_str());
                    std::string near_it;
                    for (void* v : Vehicles()) {
                        game::WorldTransform t{};
                        if (v == c.entity || !game::GetWorldTransform(v, &t)) continue;
                        const double d = std::hypot(t.pos[0] - c.at.pos[0], t.pos[1] - c.at.pos[1], t.pos[2] - c.at.pos[2]);
                        char b[96];
                        std::snprintf(b, sizeof(b), " %s %.0f m;", Hex(Key(v)).c_str(), d);
                        if (d < 60) near_it += b;
                    }
                    LOG("[vehicle] your own one is not there: looked for each second; within 60 m stand:%s", near_it.empty() ? " none" : near_it.c_str());
                }
            }
        }
        if (c.entity && !c.own && !pretended && c.entity != riding && now - c.look_ms >= 1000) TakeYours(who, c, riding, now);
        if (c.entity) {
            game::WorldTransform x = c.at;
            net::PathPoint p;
            if (c.path.Sample(dt, &p)) std::memcpy(x.pos, p.pos, sizeof(x.pos)), std::memcpy(x.rot, p.rot, sizeof(x.rot));
            if (game::WorldTransform is{}; carries && game::GetWorldTransform(c.entity, &is)) {
                Carry& a = g_carry;
                if (a.copy != c.entity) a = {c.entity, x};
                const double* put = a.placed.pos;
                a.drift = std::max(a.drift, std::hypot(is.pos[0] - put[0], is.pos[1] - put[1], is.pos[2] - put[2]));
                if (std::hypot(x.pos[0] - put[0], x.pos[1] - put[1], x.pos[2] - put[2]) * 1000 > dt) a.drove = now;
                sits = now - a.drove < 500 ? prompts::Seat::drives : prompts::Seat::stands;
                a.placed = x;
                if (now - a.line >= 1000) {
                    a.line = now;
                    LOG("[passenger] copy %s: the game moved it at most %.2f m between two placings", a.drift < 0.5 ? "on its path" : "off its path", a.drift);
                    a.drift = 0;
                }
            }
            if (carries && passenger::OutRefused()) {
                // Not held in place while you get out: it stands.
            } else if (!game::PlaceEntity(c.entity, x)) {
                LOG("[vehicle] player %d's vehicle copy could not be placed: removed, copies off", it->first);
                Drop(c);
                g_copies_off = true;
            } else {
                if (carries) CheckRide(c.entity, p.truck, sits == prompts::Seat::drives);
                Display(c, x, p.truck, it->first, shown);
                if (c.own && c.shown == 120) LogLoad(c, it->first);
                if (game::WorldTransform me{}; !c.asked && !pretended && c.shown >= 120 && game::GetWorldTransform(local_entity, &me) &&
                    std::hypot(me.pos[0] - x.pos[0], me.pos[1] - x.pos[1], me.pos[2] - x.pos[2]) < 40) {
                    c.asked = true;
                    selfcheck::Ask("vehicle-same", "%s rides a vehicle near you: does it look the same on their own screen (type, colour, parts)?", session::DisplayName(it->first).c_str());
                }
            }
        }
        ++it;
    }
    if (!carried) g_carry = {};
    passenger::SetCarried(carried ? carried : g_along);
    prompts::SetSeat(sits);
    SetShown(std::move(shown));
    PublishMade();
    if (linked) LogAll(now);
}

}  // namespace

std::vector<Bed> Beds() {
    std::vector<Bed> out;
    for (void* v : Vehicles()) {
        game::WorldTransform t{};
        Bed bed;
        bed.node = BedNode(v);
        bed.bike = kDevTools && std::strstr(Name(v), "Motorbike");  // not run in the game yet
        if (!bed.node || !(bed.bike || std::strstr(Name(v), "Truck")) || !game::GetWorldTransform(v, &t)) continue;
        std::memcpy(bed.pos, t.pos, sizeof(bed.pos));
        bed.copy = std::any_of(g_copies.begin(), g_copies.end(), [&](const auto& pair) { return pair.second.entity == v && !pair.second.own; });
        bed.theirs = Driven(v);
        out.push_back(bed);
    }
    return out;
}

void* YourTruck() {
    return g_vehicle && !g_carry.copy && game::IsKindOf(g_vehicle, ".?AVDSVehicleTruck@@") ? g_vehicle : nullptr;
}

void* TheirTruck(int player, bool* own) {
    const auto it = g_copies.find(player);
    if (it == g_copies.end() || !it->second.riding || !it->second.entity || !game::IsKindOf(it->second.entity, ".?AVDSVehicleTruck@@")) return nullptr;
    *own = it->second.own;
    return it->second.entity;
}

Again LastRide() { return {g_again.ride.size(), g_again.at, g_again.phase != RideAgain::off}; }

bool Boosts(const void* vehicle) {
    net::Truck t;
    return FindShown(&t, [&](const Shown& s) { return s.vehicle == vehicle; }) && t.boost;
}

float CabinUp(const void* vehicle) {
    if (!vehicle || !game::IsKindOf(vehicle, ".?AVDSVehicleTruck@@")) return 0;
    // The model's pose now and the one it starts from (0x1F91470): joint 1, the cabin; 0x30 bytes a joint, its place at +0x10.
    const char* model = static_cast<const char*>(ReadPtr(vehicle, 0xC8));
    const auto which = Get<std::uint32_t>(model, 0x230);
    if (which > 1) return 0;
    const void* const now = ReadPtr(model, 0x100 + 0xB0 * which);
    const void* const rest = ReadPtr(ReadPtr(vehicle, 0x12F8), 0xD0);
    if (!now || !rest) return 0;
    const float up = Get<float>(now, 0x48) - Get<float>(rest, 0x48) - 0.20f;  // awake it is raised by 0.20
    return std::isfinite(up) && std::fabs(up) < 0.7f ? up : 0;
}

void Install() {
    if (!(game::Get().vehicle_saved && hooks::Create("vehicle_saved", reinterpret_cast<SavedFn>(game::Get().vehicle_saved), &SavedDetour, &g_saved)))
        LOG("[vehicle] what goes into the save could not be guarded: a vehicle made here for another player can stay in it");
    const auto& a = game::Get();
    if (a.vehicle_wheel_poses) hooks::Create("vehicle_wheel_poses", reinterpret_cast<WheelPosesFn>(a.vehicle_wheel_poses), &WheelPosesDetour, &g_wheel_poses);
    if (a.vehicle_truck_sound) hooks::Create("vehicle_truck_sound", reinterpret_cast<TruckSoundFn>(a.vehicle_truck_sound), &TruckSoundDetour, &g_truck_sound);
    if (a.vehicle_lights) hooks::Create("vehicle_lights", reinterpret_cast<LightsFn>(a.vehicle_lights), &LightsDetour, &g_lights);
}

void Apply(int player, const net::WorldEvent& e) {
    if (e.kind != net::EventKind::vehicle || e.flag > 2 || player < 0 || player >= session::kMaxPlayers) return;
    std::lock_guard<std::mutex> l(g_in_lock);
    if (g_in.size() < 256) g_in.push_back({player, e, GetTickCount64()});
}

void RequestRideAgain() { g_again_ask = true; }

void* DrivenNear(const double* pos) {
    void* best = nullptr;
    double best_m = 30;  // their place is up to a third of a second old
    const auto look = [&](void* v) {
        game::WorldTransform t{};
        if (!v || !game::GetWorldTransform(v, &t)) return;
        const double d = std::hypot(t.pos[0] - pos[0], t.pos[1] - pos[1], t.pos[2] - pos[2]);
        if (d < best_m) best = v, best_m = d;
    };
    look(g_vehicle);
    for (const auto& [player, c] : g_copies) look(c.entity);
    return best;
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
    // Where theirs stand is still true. Not every load takes the ones made here away: whether they still stand is looked at after it.
    for (auto& [player, c] : g_copies) {
        if (c.own) c.entity = nullptr;
        c.stands = nullptr, c.own = c.handed = false, c.recheck = c.entity != nullptr;
    }
    if (g_again.phase != RideAgain::off) g_copies.erase(kPretended);
    g_again = {}, g_carry = {};
    g_stood.clear(), g_gave_way = false, g_one = {}, g_give_up = {}, g_fresh.clear();
    passenger::SetCarried(nullptr), passenger::SetSat(nullptr);
    prompts::OfferRide(prompts::Ride::none), prompts::SetSeat(prompts::Seat::none);
    g_wheels = {};
    g_vehicle = g_driven = g_along = g_left = nullptr;
    g_last_ms = g_driven_ms = 0;
    g_send_ms = 0;
    truckowner::WorldGone();
    std::fill(std::begin(g_chain), std::end(g_chain), nullptr);
}

bool GuestLoadsWorld(int player) {
    bool any = false;
    for (auto& [key, c] : g_copies)
        if ((c.name >> 41 & 7) == static_cast<unsigned>(player + 1) && c.entity != g_vehicle) any |= Keep(c);
    return any;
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
        ridefire::parent.store(nullptr);
        SetShown({});
        truckseats::Reset();
        TakeNews(nullptr);
        return;
    }
    world = local_entity;
    truckowner::Count();
    if (truckowner::Waits()) return TakeNews(nullptr);  // the first frame of a new world: the numbers are still counted from the old one
    if (state.lo & 1) g_menu_ms = now;  // TerminalOperation
    // The body's parent chain: parent, grandparent... (a seat may sit between the body and the vehicle).
    void* chain[kMaxDepth] = {};
    void* vehicle = nullptr;
    for (int i = 0; i < kMaxDepth; ++i) {
        chain[i] = ReadPtr(i ? chain[i - 1] : local_entity, kParent);
        if (!chain[i]) break;
        if (!vehicle && IsVehicle(chain[i])) vehicle = chain[i];
    }
    if constexpr (kDevTools) {
        if (vehicle && vehicle != g_vehicle) DecalSample(vehicle);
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
    ridefire::parent.store(vehicle);
    passenger::SetSat(vehicle);
    // A borrowed copy may be removed inside TickCopies as soon as we dismount.
    const bool was_carried = g_carry.copy != nullptr;
    if (g_vehicle && vehicle != g_vehicle) {
        LogVehicle("got out of", g_vehicle);
        if (!was_carried && g_vehicle != g_give_up.bike) SendYours(g_vehicle, false), g_left = g_vehicle, g_left_ms = now;
    }
    if (vehicle != g_vehicle) {
        g_along = vehicle && prompts::TakeRide() && !Driven(vehicle) && game::IsKindOf(vehicle, ".?AVDSVehicleTruck@@") ? vehicle : nullptr;
        passenger::SetCarried(g_along);
        if (g_along) LOG("[passenger] you ride along in an empty truck");
    }
    if constexpr (kDevTools) RideAgainTick(vehicle, now), LogHeard(vehicle, now), truckbones::Tick(vehicle, now);
    TickCopies(local_entity, now, vehicle);
    if (state.cutscene || game::PrivateRoom(state)) truckseats::Reset();
    else SurveySeats(local_entity, vehicle, now);
    // A partner's copy you drive is sent as yours (2026-12-22 00:39: the host drove the guest's truck copy and the guest saw
    // only the host's body move): there, it is copied again and their own truck where it stood is hidden. Not one that they drive: it was
    // a second truck on top of theirs (2026-12-28 18:46:57).
    const bool is_carried = g_carry.copy != nullptr;
    if (is_carried != was_carried) LOG("[passenger] %s", is_carried ? "you ride along in another player's truck" : "you no longer ride along");
    if (is_carried && !was_carried && vehicle == g_vehicle) SendYours(vehicle, false);  // you had the wheel until now
    if (vehicle != g_vehicle) {
        if (vehicle) {
            LogVehicle("got in", vehicle);
            const auto resource=Hex(Key(vehicle));
            const auto route=variants::Resolve(resource,false);
            LOG("[variant] entity=%s resource=%s source=%s",Guid(vehicle).c_str(),resource.c_str(),
                route==variants::Source::file?"file":route==variants::Source::resident?"resident":"unmapped");
            Hold(vehicle);
        }
        g_vehicle = vehicle;
        g_last_ms = 0;
    }
    TellLeft(vehicle, now);
    TellNew(vehicle, now);
    if (const double ms = PreciseMs(); vehicle && !is_carried && vehicle != g_give_up.bike && ms - g_send_ms >= kSendMs) g_send_ms = ms, SendYours(vehicle, true);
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
