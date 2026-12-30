#include "mod/mirror.hpp"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/scanglow.hpp"
#include "mod/wind_rules.hpp"

namespace ds2coop::game {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

constexpr std::uint32_t kRainHoodRequest = 0x3D517664;  // the inventory component's request id (0xE9CE25)
constexpr std::size_t kHoodState = 0x2D08, kHoodCount = 0x2D10, kHoodIds = 0x2D18, kHoodType = 0x2D01,
                      kHoodTypeReady = 0x2D04;
constexpr std::size_t kHoodSlotA = 0xA30, kHoodSlotB = 0xA38;  // slots 0x91 / 0x92, bit 32
constexpr std::uint64_t kHoodSlotBit = 1ull << 32;
constexpr std::uint64_t kCutsceneHide = 1ull << 63;  // our own whole-body hide reason (mc+0x598)
// Latched inputs only: the scan request 0x10 is a one-frame pulse (set in the player's update, cleared by the arm's
// own update at 0xDDD8C7), never seen at our tick; it is sent on the scan's start instead (see kArmScanning).
constexpr std::uint32_t kArmInputBits = 0xC00;
constexpr std::uint32_t kArmScanRequest = 0x10;
// arm+0x120: the arm's exclusive state (state manager at arm+0x100); 2 = OdradekArmStateUseSensor, the scan.
constexpr std::size_t kArmState = 0x120;
constexpr std::uint32_t kArmScanning = 2;
// shared+0x10 bit 0 ("open") is managed by each arm's own states (UseSensor sets it, Sleep clears it): not copied.
constexpr std::uint32_t kSharedOwnBits = 0x1;

// The arm's BT reaction (docs/re/bt-sync.md, static): state 8 = OdradekArmStateSearchEnemy (the head's
// SearchEnemy CanEnter 0xDD8340 follows it), entered (CanEnter 0xDD13C0, 0xDD4980) while the target +0x240 (an entity
// id, top byte the family: 5 catcher, 6 BT; also +0x248) is nearer (+0x24C) than the reaction distance (+0x298).
// The target's place: doubles at +0x250. The arm's update 0xDCF620 fills these every frame from [arm+0x2A8].
constexpr std::size_t kArmEnemy = 0x240, kArmFamily = 0x248, kArmTargetDist = 0x24C, kArmTargetPos = 0x250,
                      kArmReact = 0x298, kArmSource = 0x2A8;
constexpr std::uint8_t kArmSearchEnemy = 8;
bool BtFamily(std::uint8_t f) { return f == 5 || f == 6; }

constexpr int kArmRecheck = 120;
// Per body slot (game::CurrentBodySlot): NewBody keyed one shared record by the body's address, so two bodies
// would reset each other on every call.
struct Seen {
    void* body_seen = nullptr;
    bool hood_logged = false, hood_off = false;
    void* body_arm = nullptr;
    int body_arm_calls = 0;  // the arms are searched again every kArmRecheck calls (children can be rebuilt)
    bool arm_logged = false;
    bool scans_seen = false;  // the first scan count after a (re)start is the baseline, not a scan
    std::uint8_t scans = 0;
    int scan_watch = 0;   // frames left to log whether the body's arm entered the scan
    int light_watch = 0;  // frames left to log how the body's flashlight did
    int stop_frames = 0;  // after mirroring stops, the body's arm inputs are cleared on this many frames
    bool hood_added = false;
    bool hidden = false;
    std::uint8_t react_state = 0xFF, react_family = 0xFF;  // [odradek] log: the body's arm as last logged
    bool source_logged = false;
};
Seen g_seen[bodies::kSlots];
Seen& St() { return g_seen[CurrentBodySlot()]; }
// The counted player's (the local one's) arm and scans.
void* g_counted = nullptr;
void* g_counted_arm = nullptr;
int g_counted_calls = 0;
std::uint8_t g_counted_state = 0, g_counted_scans = 0;
constexpr int kStopFrames = 8;

bool HasRequest(const char* mc, std::uint32_t id) {
    const auto n = Read<std::int32_t>(mc, kHoodCount);
    const char* ids = Read<const char*>(mc, kHoodIds);
    for (std::int32_t i = 0; ids && i < n && i < 64; ++i)
        if (Read<std::uint32_t>(ids, i * 4) == id) return true;
    return false;
}

using HoodRequestFn = void(__fastcall*)(void* mc, std::uint32_t id, std::uint8_t add, std::uint8_t instant);

// Under the body's entity lock, like its own components' updates. SEH only: no C++ objects.
bool CallHoodRequest(void* fn, void* body, void* mc, bool add) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    bool ok = true;
    EnterCriticalSection(lock);
    __try {
        reinterpret_cast<HoodRequestFn>(fn)(mc, kRainHoodRequest, add ? 1 : 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    LeaveCriticalSection(lock);
    return ok;
}

bool SetBits64(char* base, std::size_t off, std::uint64_t bits, bool on) {
    __try {
        auto* p = reinterpret_cast<volatile long long*>(base + off);
        if (on) _InterlockedOr64(p, static_cast<long long>(bits)); else _InterlockedAnd64(p, ~static_cast<long long>(bits));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Write32(char* base, std::size_t off, std::uint32_t v) {
    __try {
        *reinterpret_cast<volatile std::uint32_t*>(base + off) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool OrArmInputs(char* arm, std::uint32_t bits) {
    __try {
        _InterlockedOr(reinterpret_cast<volatile long*>(arm + 0xC8), static_cast<long>(bits));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// arm+0xC8: replace only the bits in `mask` (the arm keeps its own state in the others).
bool SetArmInputs(char* arm, std::uint32_t bits, std::uint32_t mask = kArmInputBits) {
    __try {
        auto* p = reinterpret_cast<volatile long*>(arm + 0xC8);
        long was = *p;
        for (;;) {  // the arm's own update changes the other bits meanwhile
            const long now = static_cast<long>((static_cast<std::uint32_t>(was) & ~mask) | (bits & mask));
            if (now == was) return true;
            const long seen = _InterlockedCompareExchange(p, now, was);
            if (seen == was) return true;
            was = seen;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void NewBody(void* body) {
    if (body == St().body_seen) return;
    St() = Seen{};
    St().body_seen = body;
}

bool IsArm(void* arm) { return arm && IsClass(arm, "DSOdradekArmComponent"); }

// Under the body's entity lock, like the game's own writers of mc+0x598 (plain read-modify-write).
bool SetBodyBit(void* body, char* bm, std::size_t off, std::uint64_t bit, bool on) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    EnterCriticalSection(lock);
    const bool ok = SetBits64(bm, off, bit, on);
    LeaveCriticalSection(lock);
    return ok;
}

void* FindArm(void* entity) {
    for (void* c : ChildEntities(entity))
        if (void* arm = FindComponent(c, "DSOdradekArmComponent")) return arm;
    return nullptr;
}

// The body's arm, found again every kArmRecheck calls or when it no longer is one.
char* BodyArm(void* body) {
    if (St().body_arm_calls++ % kArmRecheck == 0 || !IsArm(St().body_arm)) St().body_arm = FindArm(body);
    return static_cast<char*>(St().body_arm);
}

// A player's arm: its equipment manager's (+0x5718) +0xB90, checked; else searched.
void* PlayerArm(void* player) {
    void* arm = Read<void*>(Read<void*>(player, 0x5718), 0xB90);
    return IsArm(arm) ? arm : FindArm(player);
}

// Slots 0x91 / 0x92 bit 32, the hood parts: what component 0xEF2D10 (0xEE5A20) sets from the hood state each frame
// (on in state 2, in state 1 from progress mc+0x2D4C 0.2336, in state 3 below 0.1001), kept here in case it is muted
// on the body. The same rule, from the body's own state, so it never fights that component.
bool HoodPartsOn(const char* mc) {
    const auto state = Read<std::uint32_t>(mc, kHoodState);
    const auto progress = Read<float>(mc, 0x2D4C);
    return state == 2 || (state == 1 && progress >= 0.23356691f) || (state == 3 && progress < 0.10010010f);
}

void LogHood(const char* who, const char* mc) {
    LOG("[mirror] %s hood: ModelControl %p, +0x50 %u, type %u (ready %u), state %u, requests %d, disabled %u, parts "
        "%u/%u/%u/%u/%u", who, mc, Read<std::uint8_t>(mc, 0x50), Read<std::uint8_t>(mc, kHoodType),
        Read<std::uint8_t>(mc, kHoodTypeReady), Read<std::uint32_t>(mc, kHoodState), Read<std::int32_t>(mc, kHoodCount),
        Read<std::uint32_t>(mc, 0x2D30), Read<std::uint8_t>(mc, 0x2D52), Read<std::uint8_t>(mc, 0x2D53),
        Read<std::uint8_t>(mc, 0x2D54), Read<std::uint8_t>(mc, 0x2D55), Read<std::uint8_t>(mc, 0x2D56));
}

}  // namespace

void ForgetMirror() { NewBody(nullptr); }

bool ReadHood(void* player, bool* up, std::uint8_t* type) {
    const char* mc = static_cast<const char*>(Read<void*>(player, 0x5720));
    if (!mc || Read<std::uint8_t>(mc, kHoodTypeReady) != 4) return false;
    const auto state = Read<std::uint32_t>(mc, kHoodState);
    *up = state == 1 || state == 2 || Read<std::int32_t>(mc, kHoodCount) > 0;
    *type = Read<std::uint8_t>(mc, kHoodType);
    return true;
}

bool HoodSeen(void* player) {
    const char* mc = static_cast<const char*>(Read<void*>(player, 0x5720));
    return mc && Read<std::uint8_t>(mc, kHoodTypeReady) == 4 && (Read<std::uint32_t>(mc, kHoodState) || Read<std::int32_t>(mc, kHoodCount) > 0);
}

bool HoodOverHead(void* player) {
    const char* mc = static_cast<const char*>(Read<void*>(player, 0x5720));
    return mc && Read<std::uint8_t>(mc, kHoodTypeReady) == 4 && HoodPartsOn(mc);
}

// The player's equipment (+0x56D0) asks for the rain hood after a second of rain (0xEA8660): whether it has asked, +0x16CA0, and
// the seconds, +0x16CA4. Kept at 0 it never asks: no sound, and the hat stays on. A suit's mask (types 1 and 3) is left alone.
void KeepHoodDown(void* player, bool down) {
    constexpr std::size_t kAsked = 0x16CA0, kSeconds = 0x16CA4;
    static void* s_kept = nullptr;
    char* const gear = static_cast<char*>(Read<void*>(player, 0x56D0));
    char* const mc = static_cast<char*>(Read<void*>(player, 0x5720));
    if (!gear || !mc || Read<std::uint8_t>(mc, kHoodTypeReady) != 4) return;
    if (!down) {
        if (std::exchange(s_kept, nullptr) == player && !HasRequest(mc, kRainHoodRequest)) Write32(gear, kAsked, 0);  // the game asks again
        return;
    }
    if (const auto type = Read<std::uint8_t>(mc, kHoodType); type == 1 || type == 3) return;
    if (std::exchange(s_kept, player) != player) LOG("[mirror] your rain hood is kept down: this character needs none");
    if (HasRequest(mc, kRainHoodRequest) && Get().hood_request) CallHoodRequest(Get().hood_request, player, mc, false);
    // While it still folds down the game would ask at once: it counts as asked until then.
    const bool folding = Read<std::uint32_t>(mc, kHoodState) != 0;
    Write32(gear, kAsked, folding);
    Write32(gear, kSeconds, folding ? 0x3F800000 : 0);
}

// +0x2D00 is the type the hood's update (0xEC53E0) took over from +0x2D01 when it put it on. For the mask it shows one of two
// shields by bit 10 of slots 0x53 (open) and 0x54 (closed).
int ShownMask(void* player) {
    const char* mc = static_cast<const char*>(Read<void*>(player, 0x5720));
    if (!mc) return -1;
    const auto state = Read<std::uint32_t>(mc, kHoodState);
    if (state == 0) return 0;
    if (state != 2) return -1;
    if (Read<std::uint8_t>(mc, 0x2D00) != 1) return 0;
    const bool open = (Read<std::uint64_t>(mc, 0x840) >> 10 & 1) != 0, closed = (Read<std::uint64_t>(mc, 0x848) >> 10 & 1) != 0;
    return open == closed ? -1 : wind::MaskLook(true, open);
}

void NoteOwnMask(void* player) {
    static int s_last = 0, s_logs = 0;
    const int look = ShownMask(player);
    if (look < 0 || look == s_last || s_logs >= 60) return;
    s_last = look, ++s_logs;
    LOG("[mask] you: %s", look == 0 ? "off" : look == 1 ? "on, shield closed" : "on, shield open");
}

void ApplyHood(void* body, bool up, std::uint8_t type) {
    NewBody(body);
    char* bm = static_cast<char*>(Read<void*>(body, 0x5720));
    if (!bm || St().hood_off) return;
    if (!St().hood_logged) {
        St().hood_logged = true;
        LogHood("body's", bm);
        if (!Get().hood_request) {
            LOG("[mirror] the hood request function was not found: the body's hood stays down");
            St().hood_off = true;
            return;
        }
        if (Read<std::uint8_t>(bm, 0x50) != 0)
            LOG("[mirror] the body's ModelControl +0x50 is not 0: its hood may snap without animation");
    }
    // The hood type (Normal / Otter / Camel / mask suits): the body's state machine re-reads it when it changes.
    if (Read<std::uint8_t>(bm, kHoodTypeReady) == 4 && Read<std::uint8_t>(bm, kHoodType) != type) {
        __try {
            *reinterpret_cast<volatile std::uint8_t*>(bm + kHoodType) = type;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        LOG("[mirror] body's hood type -> %u", type);
    }
    if (up != HasRequest(bm, kRainHoodRequest)) {
        if (!CallHoodRequest(Get().hood_request, body, bm, up)) {
            LOG("[mirror] fault in the hood request: the body's hood is left alone for this body");
            St().hood_off = true;
            return;
        }
        LOG("[mirror] body's hood %s", up ? "up" : "down");
    }
    St().hood_added = up;
    const bool on = HoodPartsOn(bm);
    for (std::size_t off : {kHoodSlotA, kHoodSlotB})
        if (((Read<std::uint64_t>(bm, off) & kHoodSlotBit) != 0) != on) SetBodyBit(body, bm, off, kHoodSlotBit, on);
}

namespace {

// The arm's scan target (doubles x, y, z at arm+0x280) and its origin, [arm+0xD8] (an entity's +0x20) +0xC8: the
// entity's position. Enter sets arm+0xC8 bit 0x80 when it has aimed (docs/re/copy-scan-direction.md).
constexpr std::size_t kArmTarget = 0x280, kArmOrigin = 0xD8;
constexpr double kTwoPi = 6.283185307179586;
std::int32_t g_counted_yaw = -1;
int g_yaw_frames = 0;  // frames left to read the new scan's direction

bool ScanDirection(const char* arm, std::int32_t* yaw) {
    if (!(Read<std::uint32_t>(arm, 0xC8) & 0x80)) return false;
    const char* origin = Read<const char*>(arm, kArmOrigin);
    if (!origin) return false;
    const double dx = Read<double>(arm, kArmTarget) - Read<double>(origin, 0xC8);
    const double dy = Read<double>(arm, kArmTarget + 8) - Read<double>(origin, 0xD0);
    if (!std::isfinite(dx) || !std::isfinite(dy) || dx * dx + dy * dy < 1.0) return false;
    double turns = std::atan2(dy, dx) / kTwoPi;
    if (turns < 0) turns += 1.0;
    *yaw = static_cast<std::int32_t>(std::lround(turns * 65536.0)) & 0xFFFF;
    return true;
}

// The body's scan direction for the Enter hook (it may run off the game thread): the arm and (dx, dy) * 512.
// One per body slot: each body's arm is aimed with its own partner's direction.
struct Aim {
    std::atomic<void*> arm{nullptr};
    std::atomic<float> dx{0}, dy{0};
};
Aim g_aim[bodies::kSlots];
std::atomic<unsigned> g_aim_done{0};
using EnterFn = void(__fastcall*)(void*);
EnterFn g_enter = nullptr;

// A copy's scan must not touch your scanner (owner, 2026-12-14 14:47: the guest's scan showed the host's cooldown).
// The launcher 0xDDA540 writes the one global scan record [0x619C678] +0x28..+0xAF whichever Odradek scans. Cargo, people
// and icons are marked from it, and your HUD shows its progress. So a copy's record stays, for its finds to show here too
// (the owner, 2026-12-25), and only the HUD's number is taken out (HudDetour). While your own scan runs, yours is put back.
using LaunchFn = void(__fastcall*)(void*, std::uint64_t, void*, void*, void*, float);
LaunchFn g_launch = nullptr;
using HudFn = void(__fastcall*)(void*, float);
HudFn g_hud = nullptr;
std::atomic<void*> g_my_odradek_body{nullptr};  // your DSOdradekBodyComponent (found on the game thread)
std::atomic<unsigned long long> g_copy_scan_ms{0};
void** g_scan_record = nullptr;                 // &[0x619C678], read from the launcher's own code
std::atomic<int> g_launch_logs{0};
std::atomic<bool> g_partner_scan{false};        // the record holds a copy's scan, not yours
constexpr std::size_t kRecordFrom = 0x28, kRecordSize = 0x88;

void __fastcall LaunchDetour(void* comp, std::uint64_t kind, void* a, void* b, void* c, float range) {
    void* mine = g_my_odradek_body.load();
    const bool copy_asked = GetTickCount64() - g_copy_scan_ms.load() < 3000;
    char* rec = g_scan_record ? static_cast<char*>(*g_scan_record) : nullptr;
    if (!mine || comp == mine || !copy_asked || !rec) {
        if (copy_asked && g_launch_logs.fetch_add(1) < 20)
            LOG("[mirror] scan launch from %s Odradek (%p, yours %p): the scan record is left as the game wrote it",
                comp == mine ? "your" : "an unknown", comp, mine);
        g_partner_scan = false;
        return g_launch(comp, kind, a, b, c, range);
    }
    std::uint8_t saved[kRecordSize];
    const bool have = ReadMemory(rec + kRecordFrom, saved, sizeof(saved));
    g_launch(comp, kind, a, b, c, range);
    const bool yours_runs = have && saved[0] && !g_partner_scan;
    // Without the HUD hook the partner's scan would show as your cooldown: put back as before.
    const bool back = have && (yours_runs || !g_hud);
    if (back) WriteMemory(rec + kRecordFrom, saved, sizeof(saved));
    else g_partner_scan = true, scanglow::NotePartnerScan();
    if (g_launch_logs.fetch_add(1) < 20)
        LOG("[mirror] a copy's scan launched (Odradek %p): %s", comp,
            !back ? "it marks what it finds here too" : yours_runs ? "yours is running, your scan record put back"
                                                                 : "your scan record put back (no HUD hook)");
}

// The HUD's numbers: [owner+0x2B8]'s vfunc 0x78 gives them, +0x4FC is 1 - the running scan's progress (0xE4CFF3), 0 without one.
void ClearHudScan(void* owner) {
    __try {
        void* source = *reinterpret_cast<void**>(static_cast<char*>(owner) + 0x2B8);
        char* numbers = static_cast<char*>((*reinterpret_cast<void*(__fastcall***)(void*)>(source))[0x78 / 8](source));
        if (numbers) *reinterpret_cast<float*>(numbers + 0x4FC) = 0.0f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall HudDetour(void* owner, float dt) {
    g_hud(owner, dt);
    if (!g_partner_scan) return;
    ClearHudScan(owner);
    // The copy's own Odradek ends its scan (0xDDA417). Gone before that (its player left), nothing would.
    char* rec = GetTickCount64() - g_copy_scan_ms.load() > 15000 ? static_cast<char*>(*g_scan_record) : nullptr;
    const std::uint8_t off = 0;
    if (rec) WriteMemory(rec + kRecordFrom, &off, 1), g_partner_scan = false;
}

void* FindOdradekBody(void* player) {
    if (void* b = FindComponent(player, "DSOdradekBodyComponent")) return b;
    for (void* c : ChildEntities(player))
        if (void* b = FindComponent(c, "DSOdradekBodyComponent")) return b;
    return nullptr;
}

void AimArm(char* arm, float dx, float dy) {
    __try {
        const char* origin = *reinterpret_cast<char**>(arm + kArmOrigin);
        if (!origin) return;
        const double* o = reinterpret_cast<const double*>(origin + 0xC8);
        double* t = reinterpret_cast<double*>(arm + kArmTarget);
        t[0] = o[0] + dx, t[1] = o[1] + dy, t[2] = o[2];
        g_aim_done.fetch_add(1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall EnterDetour(void* state) {
    g_enter(state);
    char* arm = Read<char*>(state, 8);
    if (!arm) return;
    for (int s = 1; s <= bodies::kMaxBodies; ++s)
        if (arm == g_aim[s].arm.load()) return AimArm(arm, g_aim[s].dx.load(), g_aim[s].dy.load());
}

// The Odradek flashlight (docs/re/copy-scan-direction.md, 2026-12-21). An arm's shared +0x10: bit 0x08 the player asks for
// the light, bit 0x10 the arm's own update grants it. While it is on, its state's update aims it with the local player's
// camera, whoever the arm belongs to: a copy's is aimed again along its own player's facing.
constexpr std::uint32_t kLightAsked = 0x08, kLightOn = 0x10;
struct Light {
    std::atomic<void*> arm{nullptr};
    std::atomic<float> dir[3]{};
};
Light g_light[bodies::kSlots];
EnterFn g_light_update = nullptr;

void PointLight(char* arm, const Light& l) {
    __try {
        const char* origin = *reinterpret_cast<char**>(arm + kArmOrigin);
        if (!origin || !(*reinterpret_cast<std::uint32_t*>(*reinterpret_cast<char**>(arm + 0x68) + 0x10) & kLightOn)) return;
        for (int i = 0; i < 3; ++i)
            reinterpret_cast<double*>(arm + kArmTarget)[i] = reinterpret_cast<const double*>(origin + 0xC8)[i] + l.dir[i].load() * 20.0;
        _InterlockedOr(reinterpret_cast<volatile long*>(arm + 0xC8), 0x80);  // aimed
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall LightUpdateDetour(void* state) {
    g_light_update(state);
    char* arm = Read<char*>(state, 8);
    for (int s = 1; arm && s <= bodies::kMaxBodies; ++s)
        if (arm == g_light[s].arm.load()) return PointLight(arm, g_light[s]);
}

// The Odradek's resting colour (docs/re/gear-lights.md, "G"). Its head takes the light colour from its resource, one for
// all Odradeks: +0x70 at rest, +0x90 when it reacts to a BT (never touched). The first is another one only while the game
// reads it for a player's own head.
constexpr std::size_t kHeadArm = 0xF0, kHeadResource = 0x30, kRestColour = 0x70, kAlertColour = 0x90;
struct Head {
    std::atomic<void*> arm{nullptr};
    std::atomic<bodies::SuitColour> colour{bodies::SuitColour::blue};
};
Head g_heads[bodies::kSlots];  // 0: yours
EnterFn g_odradek_colour = nullptr;
std::mutex g_head_lock;

void __fastcall OdradekColourDetour(void* head) {
    std::lock_guard<std::mutex> l(g_head_lock);  // every call: another head must not read a colour changed for this one
    void* arm = Read<void*>(head, kHeadArm);
    char* resource = Read<char*>(head, kHeadResource);
    float was[4]{}, tint[4]{};
    int slot = 0;
    while (slot < bodies::kSlots && g_heads[slot].arm.load() != arm) ++slot;
    const auto colour = arm && slot < bodies::kSlots ? g_heads[slot].colour.load() : bodies::SuitColour::blue;
    bool changed = colour != bodies::SuitColour::blue && resource && ReadMemory(resource + kRestColour, was, sizeof(was));
    for (float f : was) changed = changed && std::isfinite(f) && f >= 0 && f < 1000;
    if (changed) {
        bodies::TintRgb(colour, (std::max)({was[0], was[1], was[2]}), tint);
        tint[3] = was[3];
        changed = WriteMemory(resource + kRestColour, tint, sizeof(tint));
    }
    g_odradek_colour(head);
    if (changed) WriteMemory(resource + kRestColour, was, sizeof(was));
    static int s_logged[bodies::kSlots] = {};
    if (!changed || s_logged[slot] == 1 + int(colour)) return;
    s_logged[slot] = 1 + int(colour);
    float alert[4]{};
    ReadMemory(resource + kAlertColour, alert, sizeof(alert));
    LOG("[odradek] resting colour of %s: %.2f %.2f %.2f, the game's was %.2f %.2f %.2f; its BT colour stays %.2f %.2f %.2f",
        slot ? "a partner's" : "yours", tint[0], tint[1], tint[2], was[0], was[1], was[2], alert[0], alert[1], alert[2]);
}

}  // namespace

void SetOdradekColour(void* player, int slot, bodies::SuitColour colour) {
    g_heads[slot].colour.store(colour);
    g_heads[slot].arm.store(slot ? BodyArm(player) : PlayerArm(player));
}

bool FlashlightOn() { return (Read<std::uint32_t>(Read<void*>(g_counted_arm, 0x68), 0x10) & kLightOn) != 0; }

bool FlashlightAim(std::int32_t* yaw, std::int8_t* pitch) {
    const char* arm = static_cast<const char*>(g_counted_arm);
    const char* origin = arm ? Read<const char*>(arm, kArmOrigin) : nullptr;
    if (!origin || !FlashlightOn()) return false;
    const double d[3] = {Read<double>(arm, kArmTarget) - Read<double>(origin, 0xC8), Read<double>(arm, kArmTarget + 8) - Read<double>(origin, 0xD0),
                         Read<double>(arm, kArmTarget + 16) - Read<double>(origin, 0xD8)};
    const double flat = std::hypot(d[0], d[1]);
    if (!std::isfinite(flat) || !std::isfinite(d[2]) || flat * flat + d[2] * d[2] < 0.01) return false;
    double turns = std::atan2(d[1], d[0]) / kTwoPi;
    if (turns < 0) turns += 1.0;
    *yaw = static_cast<std::int32_t>(std::lround(turns * 65536.0)) & 0xFFFF;
    *pitch = static_cast<std::int8_t>(std::clamp(std::lround(std::atan2(d[2], flat) * 57.29578), -90L, 90L));
    return true;
}

void ApplyFlashlight(void* body, bool on, std::int32_t yaw, std::int8_t pitch) {
    NewBody(body);
    Light& l = g_light[CurrentBodySlot()];
    if (!on && !l.arm.load()) return;
    char* arm = BodyArm(body);
    char* shared = static_cast<char*>(Read<void*>(arm, 0x68));
    WorldTransform t{};
    if (!shared || !GetWorldTransform(body, &t)) return;
    if (yaw >= 0) {  // where its player aims it (protocol 37)
        const double a = yaw / 65536.0 * kTwoPi, p = pitch / 57.29578;
        l.dir[0].store(float(std::cos(a) * std::cos(p))), l.dir[1].store(float(std::sin(a) * std::cos(p))), l.dir[2].store(float(std::sin(p)));
    } else {
        for (int i = 0; i < 3; ++i) l.dir[i].store(t.rot[3 + i]);  // their facing
    }
    const auto bits = Read<std::uint32_t>(shared, 0x10);
    if (((bits & kLightAsked) != 0) != on) {
        __try {
            auto* p = reinterpret_cast<volatile long*>(shared + 0x10);
            if (on) _InterlockedOr(p, kLightAsked); else _InterlockedAnd(p, ~static_cast<long>(kLightAsked));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
    }
    if (on != (l.arm.load() != nullptr)) {
        l.arm.store(on ? arm : nullptr);
        St().light_watch = on ? 90 : 0;
        LOG("[mirror] the body's flashlight %s%s", on ? "on" : "off",
            !on ? "" : yaw >= 0 ? ", aimed where its player points" : ", its player's aim not sent: along its facing");
    }
    if (St().light_watch > 0 && --St().light_watch == 0)
        LOG("[mirror] the body's flashlight, 90 frames later: arm state %u, motion %X, inputs %X, shared %X",
            Read<std::uint8_t>(arm, kArmState), Read<std::uint32_t>(arm, 0x9C), Read<std::uint32_t>(arm, 0xC8), bits);
}

bool InstallScanAim() {
    if (Get().odradek_colour) hooks::Create("odradek_colour", Get().odradek_colour, &OdradekColourDetour, &g_odradek_colour);
    if (Get().manual_light_update) hooks::Create("manual_light_update", Get().manual_light_update, &LightUpdateDetour, &g_light_update);
    if (!Get().use_sensor_enter) return false;
    if (const auto* f = static_cast<const std::uint8_t*>(Get().scan_launch)) {
        // 0xDDA807: mov rbx, [rip+rel32] (48 8B 1D), the scan record global.
        std::uint8_t op[7];
        std::int32_t rel = 0;
        if (ReadMemory(f + 0x2C7, op, sizeof(op)) && op[0] == 0x48 && op[1] == 0x8B && op[2] == 0x1D) {
            std::memcpy(&rel, op + 3, 4);
            g_scan_record = reinterpret_cast<void**>(const_cast<std::uint8_t*>(f) + 0x2C7 + 7 + rel);
            if (Get().hud_status_update) hooks::Create("hud_status_update", Get().hud_status_update, &HudDetour, &g_hud);
            if (!hooks::Create("scan_launch", Get().scan_launch, &LaunchDetour, &g_launch)) g_scan_record = nullptr;
        } else {
            LOG("[mirror] scan launcher: the record load is not where expected; a copy's scan may show your cooldown");
        }
    }
    return hooks::Create("use_sensor_enter", Get().use_sensor_enter, &EnterDetour, &g_enter);
}

namespace {
// [odradek] (log only): an arm's state change into or out of SearchEnemy, or its target turning to a BT, with the
// target and what fills it, so the logs show whether a copy's arm ever reacts to BTs and why not.
void LogReaction(const char* who, const char* arm, std::uint8_t from, std::uint8_t to) {
    const auto id = Read<std::uint64_t>(arm, kArmEnemy);
    const void* src = Read<void*>(arm, kArmSource);
    LOG("[odradek] %s arm: state %u -> %u%s; target %016llX (family %u), %.1f m, reacts within %.1f m, at %.1f %.1f "
        "%.1f; filled from %p %s", who, from, to, to == kArmSearchEnemy ? " (SearchEnemy: the BT reaction)" : "", id,
        Read<std::uint8_t>(arm, kArmFamily), Read<float>(arm, kArmTargetDist), Read<float>(arm, kArmReact),
        Read<double>(arm, kArmTargetPos), Read<double>(arm, kArmTargetPos + 8), Read<double>(arm, kArmTargetPos + 16),
        src, src ? ClassName(src) : "(none)");
}

// Logs when the state enters or leaves SearchEnemy, or the target's family turns to a BT's (at most every 2 s).
void WatchReaction(const char* who, const char* arm, std::uint8_t* last_state, std::uint8_t* last_family,
                   unsigned long long* last_ms) {
    const auto s = Read<std::uint8_t>(arm, kArmState);
    const auto f = Read<std::uint8_t>(arm, kArmFamily);
    const unsigned long long now = GetTickCount64();
    const bool search = s != *last_state && (s == kArmSearchEnemy || *last_state == kArmSearchEnemy);
    const bool bt = f != *last_family && BtFamily(f) && now - *last_ms >= 2000;
    if (search || bt) {
        LogReaction(who, arm, *last_state, s);
        *last_ms = now;
    }
    *last_state = s, *last_family = f;
}
unsigned long long g_react_ms[bodies::kSlots + 1] = {};  // per body slot, and the last for your own arm
std::uint8_t g_my_react_state = 0xFF, g_my_react_family = 0xFF;
}  // namespace

bool CountScans(void* player, std::uint8_t* scans, std::int32_t* yaw) {
    if (player != g_counted)
        g_counted = player, g_counted_arm = nullptr, g_counted_calls = 0, g_counted_state = 0, g_counted_yaw = -1;
    if (!player) return false;
    if (g_counted_calls++ % kArmRecheck == 0 || !IsArm(g_counted_arm)) {
        g_counted_arm = PlayerArm(player);
        g_my_odradek_body = FindOdradekBody(player);
    }
    if (!g_counted_arm) return false;
    // A scan: the arm's state turns 2 (UseSensor). Seen at least once a frame-ish; a scan lasts about a second.
    WatchReaction("your", static_cast<const char*>(g_counted_arm), &g_my_react_state, &g_my_react_family,
                  &g_react_ms[bodies::kSlots]);
    const auto s = Read<std::uint8_t>(g_counted_arm, kArmState);
    if (s == kArmScanning && g_counted_state != kArmScanning) ++g_counted_scans, g_yaw_frames = 10;
    if (g_yaw_frames > 0) {  // the newest read of its first frames (Enter may aim it a frame after the state turns)
        --g_yaw_frames;
        std::int32_t y;
        if (s == kArmScanning && ScanDirection(static_cast<const char*>(g_counted_arm), &y)) g_counted_yaw = y;
    }
    g_counted_state = s;
    *scans = g_counted_scans;
    *yaw = g_counted_yaw;
    return true;
}

bool OdradekBt(std::uint64_t* id, double pos[3]) {
    if (!IsArm(g_counted_arm)) return false;
    *id = Read<std::uint64_t>(g_counted_arm, kArmEnemy);
    if (*id == ~0ull || !BtFamily(static_cast<std::uint8_t>(*id >> 56)) || !BtFamily(Read<std::uint8_t>(g_counted_arm, kArmFamily))) return false;
    for (int i = 0; i < 3; ++i) pos[i] = Read<double>(g_counted_arm, kArmTargetPos + 8 * i);
    return true;
}

void ApplyScans(void* body, std::uint8_t scans, std::int32_t yaw) {
    NewBody(body);
    char* arm = BodyArm(body);
    if (!arm) return;
    {
        char who[24];
        std::snprintf(who, sizeof(who), "body %d's", CurrentBodySlot());
        if (!St().source_logged) {
            St().source_logged = true;
            const void* mine = g_counted_arm ? Read<void*>(g_counted_arm, kArmSource) : nullptr;
            const void* its = Read<void*>(arm, kArmSource);
            LOG("[odradek] %s arm %p is filled from %p %s (yours from %p %s)", who, arm, its, its ? ClassName(its) : "(none)",
                mine, mine ? ClassName(mine) : "(none)");
        }
        WatchReaction(who, arm, &St().react_state, &St().react_family, &g_react_ms[CurrentBodySlot()]);
    }
    if (yaw >= 0) {  // set before the request: Enter runs in the arm's own update
        const double a = yaw / 65536.0 * kTwoPi;
        Aim& aim = g_aim[CurrentBodySlot()];
        aim.dx.store(static_cast<float>(std::cos(a) * 512.0)), aim.dy.store(static_cast<float>(std::sin(a) * 512.0));
        aim.arm.store(arm);
    } else {
        g_aim[CurrentBodySlot()].arm.store(nullptr);
    }
    const auto b = Read<std::uint8_t>(arm, kArmState);
    if (!St().scans_seen) {
        St().scans_seen = true;
        St().scans = scans;
    } else if (scans != St().scans) {
        St().scans = scans;
        // The request pulse its own update takes (UseSensor's CanEnter 0xDD19D0: (c8 & 0x8010) == 0x10 and
        // arm+0x9C != 0x4F), once, unless it is scanning already.
        if (b != kArmScanning) {
            g_copy_scan_ms = GetTickCount64();
            OrArmInputs(arm, kArmScanRequest);
            St().stop_frames = kStopFrames;  // a pulse still pending when a load begins is taken back (StopMirror)
            St().scan_watch = 90;
            LOG("[mirror] a scan: request sent to the body's arm (its state %u, inputs %X, motion %X)", b,
                Read<std::uint32_t>(arm, 0xC8), Read<std::uint32_t>(arm, 0x9C));
        }
    }
    if (St().scan_watch > 0) {
        if (b == kArmScanning) {
            LOG("[mirror] the body's arm is scanning (%d frames after the request; aimed with the partner's direction "
                "%u time(s) so far)", 90 - St().scan_watch, g_aim_done.load());
            St().scan_watch = 0;
        } else if (--St().scan_watch == 0) {
            LOG("[mirror] the body's arm did not start its scan in 90 frames: state %u, inputs %X, motion %X", b,
                Read<std::uint32_t>(arm, 0xC8), Read<std::uint32_t>(arm, 0x9C));
        }
    }
}

void MirrorOdradek(void* body, void* source) {
    NewBody(body);
    char* arm = BodyArm(body);
    void* src = PlayerArm(source);
    if (!St().arm_logged) {
        St().arm_logged = true;
        LOG("[mirror] Odradek arms: yours %p (shared %p, inputs %p %p), body's %p (shared %p, inputs %p %p)%s", src,
            Read<void*>(src, 0x68), Read<void*>(src, 0x2A0), Read<void*>(src, 0x2A8), arm, Read<void*>(arm, 0x68),
            Read<void*>(arm, 0x2A0), Read<void*>(arm, 0x2A8),
            arm && (!Read<void*>(arm, 0x2A0) || !Read<void*>(arm, 0x2A8))
                ? ": the body's arm has no aim inputs, its update may skip the copied state" : "");
    }
    if (!src || !arm) return;
    St().stop_frames = kStopFrames;
    const char* ss = Read<const char*>(src, 0x68);
    char* bs = static_cast<char*>(Read<void*>(arm, 0x68));
    if (ss && bs) {
        const auto bits = (Read<std::uint32_t>(ss, 0x10) & ~kSharedOwnBits) | (Read<std::uint32_t>(bs, 0x10) & kSharedOwnBits);
        if (Read<std::uint32_t>(bs, 0x10) != bits) Write32(bs, 0x10, bits);
        const auto mode = Read<std::uint32_t>(ss, 0x14);
        if (Read<std::uint32_t>(bs, 0x14) != mode) Write32(bs, 0x14, mode);
    }
    SetArmInputs(arm, Read<std::uint32_t>(src, 0xC8));
    const auto v29c = Read<std::uint32_t>(src, 0x29C);
    if (Read<std::uint32_t>(arm, 0x29C) != v29c) Write32(arm, 0x29C, v29c);
}

void StopMirror(void* body, bool hood_down) {
    if (body != St().body_seen) return;
    if (hood_down && St().hood_added && Get().hood_request && !St().hood_off) {
        if (char* bm = static_cast<char*>(Read<void*>(body, 0x5720));
            bm && CallHoodRequest(Get().hood_request, body, bm, false))
            LOG("[mirror] body's hood down (mirroring stopped)");
        St().hood_added = false;
    }
    if (St().stop_frames <= 0) return;  // cleared on a few frames: a clear lost to the arm's own update is redone
    --St().stop_frames;
    St().scans_seen = false;  // scans made meanwhile are not played late
    St().scan_watch = 0;
    if (IsArm(St().body_arm)) SetArmInputs(static_cast<char*>(St().body_arm), 0, kArmInputBits | kArmScanRequest);
}

void StopCopiedOdradek(void* body) {
    if (body != St().body_seen || St().stop_frames <= 0) return;
    --St().stop_frames;
    if (IsArm(St().body_arm)) SetArmInputs(static_cast<char*>(St().body_arm), 0);  // latched bits only: not a scan request
}

void HideBody(void* body, bool hidden) {
    NewBody(body);
    char* bm = static_cast<char*>(Read<void*>(body, 0x5720));
    if (!bm) return;
    // Checked against memory every frame: a game write that lost our bit is redone.
    if (((Read<std::uint64_t>(bm, 0x598) & kCutsceneHide) != 0) != hidden &&
        !SetBodyBit(body, bm, 0x598, kCutsceneHide, hidden))
        return;
    if (hidden == St().hidden) return;
    St().hidden = hidden;
    LOG("[mirror] body %s", hidden ? "hidden (cutscene)" : "shown again");
}

}  // namespace ds2coop::game
