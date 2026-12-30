#include "mod/trace.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_map>
#include <vector>

#include "mod/cargo.hpp"
#include "mod/playtime.hpp"
#include "mod/puppet.hpp"
#include "mod/session.hpp"
#include <mutex>
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/menucheck.hpp"
#include "mod/orderlog.hpp"
#include "mod/orders.hpp"
#include "mod/selfcheck.hpp"

// Trace lines are not flushed one by one (bursts while the world streams): Tick flushes once a frame.
#define TLOG(...) ::ds2coop::log::WriteQuiet(__VA_ARGS__)

namespace ds2coop::trace {
namespace {

using game::Get;

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

bool g_installed = false;

// Where a hooked function was called from, as an exe offset (0 outside the exe).
unsigned long long Caller(void* ret) {
    static const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto r = reinterpret_cast<std::uintptr_t>(ret);
    return r > base && r - base < 0x8000000 ? r - base : 0;
}

// A function whose arguments are only passed on: up to six integer arguments.
using Pass6 = std::uint64_t(__fastcall*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                         std::uint64_t);

// Lines per hook: at most kPerSecond each second (bursts while the world streams or loads); the line's number counts
// every call, so the gaps show.
constexpr int kPerSecond = 200;
struct Counter {
    std::atomic<unsigned> n{0};
    std::atomic<unsigned long long> window_ms{0};
    std::atomic<int> in_window{0};
    bool Take(int* index) {
        *index = static_cast<int>(++n & 0x7FFFFFFF);
        const unsigned long long now = GetTickCount64();
        if (now - window_ms.load() > 1000) window_ms.store(now), in_window.store(0);
        return ++in_window <= kPerSecond;
    }
};

// The mod's own work, and the partner's display copies (flag bit 1): not the player's.
bool Ours(const void* baggage) {
    return game::InPartnerScope() || (baggage && (Read<std::uint32_t>(baggage, 0xE8) & 2));
}

// One baggage, in one line: id, the item's name code and case type, amount, condition, its slot (and that slot's
// type), state and flags.
struct Desc {
    char text[200];
};
Desc Describe(const void* b) {
    Desc d;
    if (!b) {
        std::snprintf(d.text, sizeof(d.text), "(none)");
        return d;
    }
    const void* item = Read<void*>(b, 0x38);
    const void* slot = Read<void*>(b, 0x98);
    std::snprintf(d.text, sizeof(d.text),
                  "%p id %llX name %08X case-type %u amount %g case %.0f contents %.0f slot %p(type %u) state %u flags %08X",
                  b, static_cast<unsigned long long>(Read<std::uint64_t>(b, 0x18)), Read<std::uint32_t>(item, 0x44),
                  Read<std::uint8_t>(item, 0x49), Read<float>(b, 0x8C), Read<float>(b, 0x84),
                  Read<float>(b, 0x88), slot, Read<std::uint8_t>(slot, 0), Read<std::uint8_t>(b, 0x83),
                  Read<std::uint32_t>(b, 0xE8));
    return d;
}

// --- the cargo menu -------------------------------------------------------------------------------------------------

// BeginBaggageMenuSession 0x11E30B0 (this?, u8 situation, u8 flag): the game's function runs first, with every
// argument as it came, and the line is written after.
using MenuSessionFn = std::uint64_t(__fastcall*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                                 std::uint64_t, std::uint64_t);
MenuSessionFn g_menu_session = nullptr;
Counter c_menu_session;
std::uint64_t __fastcall MenuSessionDetour(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                           std::uint64_t e, std::uint64_t f) {
    const std::uint64_t r = g_menu_session(a, b, c, d, e, f);
    int i = 0;
    if (c_menu_session.Take(&i))
        TLOG("[trace] cargo menu opened #%d: situation %u (0 pause menu, 1 prepare mission, 2 prepare, 3 private box, 4 "
            "public box, 16 check storage, 17 check backpack, 18 check monorail), flag %u; session flags %u %u, cargo "
            "copies free %u of %u, from %llX",
            i, static_cast<unsigned>(b & 0xFF), static_cast<unsigned>(c & 0xFF),
            Read<std::uint8_t>(reinterpret_cast<void*>(a), 0xC7250), Read<std::uint8_t>(reinterpret_cast<void*>(a), 0xC7251),
            Read<std::uint32_t>(Read<const void*>(Get().baggage_manager, 0), 0x24230),
            Read<std::uint32_t>(Read<const void*>(Get().baggage_manager, 0), 0x24220), Caller(_ReturnAddress()));
    return r;
}

// ApplyMove 0x11E65C0 (work object [0x619C6C0], u8 flag): every move the menu makes. Set A (+0x12070, count
// +0x24070) goes to +0x24088, set B (+0x36098, count +0x48098) to +0x60; +0x48128 the situation.
using ApplyMoveFn = std::uint64_t(__fastcall*)(void* ws, std::uint64_t flag);
ApplyMoveFn g_apply_move = nullptr;
Counter c_apply_move;
void LogSet(const char* ws, const char* name, std::size_t list, std::size_t count_at) {
    const int n = Read<int>(ws, count_at);
    TLOG("[trace]   set %s: %d record(s)", name, n);
    for (int k = 0; k < n && k < 24; ++k) TLOG("[trace]     %s", Describe(Read<void*>(ws, list + 8 * k)).text);
}
std::uint64_t __fastcall ApplyMoveDetour(void* ws, std::uint64_t flag) {
    int i = 0;
    const bool log = !game::InPartnerScope() && c_apply_move.Take(&i);
    const char* w = static_cast<const char*>(ws);
    if (log) {
        TLOG("[trace] cargo menu move #%d: flag %u, situation %u, source +0x60 %p, destination +0x24088 %p", i,
            static_cast<unsigned>(flag & 0xFF), Read<std::uint8_t>(w, 0x48128), Read<void*>(w, 0x60),
            Read<void*>(w, 0x24088));
        LogSet(w, "A (to the destination)", 0x12070, 0x24070);
        LogSet(w, "B (to the source)", 0x36098, 0x48098);
    }
    const std::uint64_t r = g_apply_move(ws, flag);
    if (log) {
        TLOG("[trace] cargo menu move #%d done: returned %llX; now:", i, static_cast<unsigned long long>(r));
        LogSet(w, "A", 0x12070, 0x24070);
        LogSet(w, "B", 0x36098, 0x48098);
    }
    return r;
}

// --- picking up, dropping, slots ------------------------------------------------------------------------------------

// The pick-up action plugin 0xFEE430 (plugin, u32 action id, Result*).
using PickupFn = std::uint64_t(__fastcall*)(void* plugin, std::uint64_t action, void* result);
PickupFn g_pickup = nullptr;
Counter c_pickup;
std::uint64_t __fastcall PickupDetour(void* plugin, std::uint64_t action, void* result) {
    const std::uint64_t r = g_pickup(plugin, action, result);
    // It runs every frame (the plugin's check): only a change of its result is logged.
    static std::atomic<std::uint64_t> s_last{~0ull};
    if (s_last.exchange(r & 0xFF) == (r & 0xFF)) return r;
    int i = 0;
    if (c_pickup.Take(&i))
        TLOG("[trace] pick-up check #%d: action %X, returned %llX", i, static_cast<unsigned>(action),
            static_cast<unsigned long long>(r & 0xFF));
    return r;
}

// Detach 0x1185CD0 (slot, baggage, u8 flag, WorldTransform* or null): every way out of a carrier.
using DetachFn = std::uint64_t(__fastcall*)(void* slot, void* baggage, std::uint64_t flag, const double* where);
DetachFn g_detach = nullptr;
Counter c_detach;
std::uint64_t __fastcall DetachDetour(void* slot, void* baggage, std::uint64_t flag, const double* where) {
    int i = 0;
    const bool log = !Ours(baggage) && c_detach.Take(&i);
    Desc before{};
    if (log) before = Describe(baggage);
    const std::uint64_t r = g_detach(slot, baggage, flag, where);
    if (log) {
        // `where` is the drop parameters (0x58 bytes): +0x10 the initial velocity (4 floats).
        TLOG("[trace] out of a slot #%d (slot type %u, flag %u, %s %.1f %.1f %.1f, from %llX): %s -> %s", i,
            Read<std::uint8_t>(slot, 0), static_cast<unsigned>(flag & 0xFF), where ? "thrown at" : "no drop params",
            Read<float>(where, 0x10), Read<float>(where, 0x14), Read<float>(where, 0x18), Caller(_ReturnAddress()),
            before.text, (r & 0xFF) ? "done" : "refused");
    }
    return r;
}

// Attach 0x118C530 (node, baggage, u8 slot type): the slot insert.
using AttachFn = std::uint64_t(__fastcall*)(void* node, void* baggage, std::uint64_t slot_type);
AttachFn g_attach = nullptr;
Counter c_attach;
std::uint64_t __fastcall AttachDetour(void* node, void* baggage, std::uint64_t slot_type) {
    const std::uint64_t r = g_attach(node, baggage, slot_type);
    int i = 0;
    if (!Ours(baggage) && c_attach.Take(&i))
        TLOG("[trace] into a carrier #%d: node %p (type %u), slot type %u: %s: %s", i, node, Read<std::uint8_t>(node, 0x10),
            static_cast<unsigned>(slot_type & 0xFF), (r & 0xFF) ? "done" : "refused", Describe(baggage).text);
    return r;
}

// 0x1187E50 (slot, baggage, u8): moves a baggage into a slot from wherever it is.
using MoveIntoFn = std::uint64_t(__fastcall*)(void* slot, void* baggage, std::uint64_t flag);
MoveIntoFn g_move_into = nullptr;
Counter c_move_into;
std::uint64_t __fastcall MoveIntoDetour(void* slot, void* baggage, std::uint64_t flag) {
    int i = 0;
    const bool log = !Ours(baggage) && c_move_into.Take(&i);
    Desc before{};
    if (log) before = Describe(baggage);
    const std::uint64_t r = g_move_into(slot, baggage, flag);
    if (log)
        TLOG("[trace] moved into a slot #%d (slot type %u, flag %u): %s: %s", i, Read<std::uint8_t>(slot, 0),
            static_cast<unsigned>(flag & 0xFF), (r & 0xFF) ? "done" : "refused", before.text);
    return r;
}

// --- the baggage manager --------------------------------------------------------------------------------------------

// The create request 0x11B9B10 (manager, u64* out id, request 0xF0 bytes): +0x10 name code, +0x18 position (3
// doubles), +0x5C entity id, +0x60 node, +0x68 slot type, +0xB4 / +0xBC case / contents, +0xC4 amount.
using RequestFn = std::uint64_t*(__fastcall*)(void* mgr, std::uint64_t* id, void* req);
RequestFn g_request = nullptr;
Counter c_request;
std::uint64_t* __fastcall RequestDetour(void* mgr, std::uint64_t* id, void* req) {
    std::uint64_t* r = g_request(mgr, id, req);
    int i = 0;
    if (!game::InPartnerScope() && c_request.Take(&i))
        TLOG("[trace] new baggage requested #%d: id %llX, name %08X at %.1f %.1f %.1f, entity id %X, node %p, slot type "
            "%u, case %.0f, contents %.0f, amount %g",
            i, static_cast<unsigned long long>(Read<std::uint64_t>(id, 0)), Read<std::uint32_t>(req, 0x10),
            Read<double>(req, 0x18), Read<double>(req, 0x20), Read<double>(req, 0x28), Read<std::uint32_t>(req, 0x5C),
            Read<void*>(req, 0x60), Read<std::uint8_t>(req, 0x68), Read<float>(req, 0xB4), Read<float>(req, 0xBC),
            Read<float>(req, 0xC4));
    return r;
}

// Delete 0x11B9F40 (manager, baggage): deferred (flag bit 3, pending list).
using DeleteFn = std::uint64_t(__fastcall*)(void* mgr, void* baggage);
DeleteFn g_delete = nullptr;
Counter c_delete;
std::uint64_t __fastcall DeleteDetour(void* mgr, void* baggage) {
    int i = 0;
    if (!Ours(baggage) && c_delete.Take(&i))
        TLOG("[trace] baggage deleted #%d (from %llX): %s", i, Caller(_ReturnAddress()), Describe(baggage).text);
    return g_delete(mgr, baggage);
}

// The "consumed / vanish" path 0x1229ED0 (baggage, float, float): a delivered or used-up baggage.
using ConsumeFn = std::uint64_t(__fastcall*)(void* baggage, float a, float b);
ConsumeFn g_consume = nullptr;
Counter c_consume;
std::uint64_t __fastcall ConsumeDetour(void* baggage, float a, float b) {
    int i = 0;
    if (!Ours(baggage) && c_consume.Take(&i))
        TLOG("[trace] baggage consumed #%d (%.2f, %.2f): %s", i, a, b, Describe(baggage).text);
    return g_consume(baggage, a, b);
}

// --- deliveries and missions ----------------------------------------------------------------------------------------

// The delivery-point hand-in 0x13C9950 (this = [0x619C7D0]+8): hooked by handinprobe.cpp, which calls NotePut.
Counter c_put;

// The mission side of a delivery 0x14077D0 (mission manager, list, float, ?, u8, u8).
using DeliverFn = std::uint64_t(__fastcall*)(void* missions, void* list, float f, std::uint64_t r9, std::uint64_t e,
                                             std::uint64_t g);
DeliverFn g_deliver = nullptr;
Counter c_deliver;
std::uint64_t __fastcall DeliverDetour(void* missions, void* list, float f, std::uint64_t r9, std::uint64_t e,
                                       std::uint64_t g) {
    int i = 0;
    const bool log = c_deliver.Take(&i);
    if (log) {
        TLOG("[trace] mission delivery #%d: missions %p, list %p (%llX %llX %llX %llX), %.2f, %llX, %u, %u", i, missions,
            list, static_cast<unsigned long long>(Read<std::uint64_t>(list, 0)),
            static_cast<unsigned long long>(Read<std::uint64_t>(list, 8)),
            static_cast<unsigned long long>(Read<std::uint64_t>(list, 16)),
            static_cast<unsigned long long>(Read<std::uint64_t>(list, 24)), f, static_cast<unsigned long long>(r9),
            static_cast<unsigned>(e & 0xFF), static_cast<unsigned>(g & 0xFF));
    }
    const std::uint64_t r = g_deliver(missions, list, f, r9, e, g);
    if (log) TLOG("[trace] mission delivery #%d done: returned %llX", i, static_cast<unsigned long long>(r));
    return r;
}

// The mission baggage notify 0x11CBAE0 (?, {baggage, u32 event}).
using NotifyFn = std::uint64_t(__fastcall*)(void* a, void* ev);
NotifyFn g_notify = nullptr;
Counter c_notify;
std::uint64_t __fastcall NotifyDetour(void* a, void* ev) {
    void* b = Read<void*>(ev, 0);
    int i = 0;
    if (!Ours(b) && c_notify.Take(&i))
        TLOG("[trace] mission baggage event #%d: event %X: %s", i, Read<std::uint32_t>(ev, 8), Describe(b).text);
    return g_notify(a, ev);
}

// --- pausing --------------------------------------------------------------------------------------------------------

// MenuModule_PauseGame -> 0x707290 (game module, bool).
using PauseFn = std::uint64_t(__fastcall*)(void* gm, std::uint64_t on);
PauseFn g_pause = nullptr;
std::atomic<void*> g_game_module{nullptr};
Counter c_pause;
std::uint64_t __fastcall PauseDetour(void* gm, std::uint64_t on) {
    g_game_module.store(gm);
    int i = 0;
    if (c_pause.Take(&i))
        TLOG("[trace] game paused by a menu #%d: %s (was %u)", i, (on & 0xFF) ? "on" : "off", Read<std::uint8_t>(gm, 0x1B8));
    return g_pause(gm, on);
}

struct PauseFields {
    int count = 0;
    float scale = 0;
    std::uint8_t b[5] = {};
    bool operator==(const PauseFields& o) const {  // the time scale is smoothed: only a change of 0.05 counts
        const bool nan = scale != scale || o.scale != o.scale;
        return count == o.count &&
               (nan ? (scale != scale) == (o.scale != o.scale) : (scale > o.scale ? scale - o.scale : o.scale - scale) < 0.05f) && b[0] == o.b[0] && b[1] == o.b[1] && b[2] == o.b[2] &&
               b[3] == o.b[3] && b[4] == o.b[4];
    }
};
PauseFields g_pause_fields;
std::uint64_t g_state_lo = 0, g_state_hi = 0;
bool g_state_known = false;
int g_state_logs = 0, g_pause_logs = 0;

void LogBits(const char* what, std::uint64_t before, std::uint64_t now, int base) {
    char on[256] = "", off[256] = "";
    std::size_t a = 0, b = 0;
    for (int k = 0; k < 64; ++k) {
        const std::uint64_t m = std::uint64_t{1} << k;
        if ((now & m) && !(before & m) && a < sizeof(on) - 8) a += std::snprintf(on + a, sizeof(on) - a, " %d", base + k);
        if (!(now & m) && (before & m) && b < sizeof(off) - 8) b += std::snprintf(off + b, sizeof(off) - b, " %d", base + k);
    }
    TLOG("[trace] %s: on%s%s, off%s%s", what, a ? "" : " -", on, b ? "" : " -", off);
}

// --- logger v2 ------------------------------------------------------------------------------------------------------

// A list of records (Baggage*[], int count at +0x12000), skipping display copies; at most 24 lines.
void LogList(const char* what, int i, const void* slot, const void* list) {
    const int n = Read<int>(list, 0x12000);
    int shown = 0;
    for (int k = 0; k < n && shown < 24; ++k) {
        const void* b = Read<void*>(list, 8 * k);
        if (Ours(b)) continue;
        if (!shown++) TLOG("[trace] %s #%d (slot type %u, %d record(s)):", what, i, Read<std::uint8_t>(slot, 0), n);
        TLOG("[trace]     %s", Describe(b).text);
    }
}

Pass6 g_slot_insert = nullptr;
Counter c_slot_insert;
std::uint64_t __fastcall SlotInsertDetour(std::uint64_t slot, std::uint64_t list, std::uint64_t c, std::uint64_t d,
                                          std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (!game::InPartnerScope() && c_slot_insert.Take(&i))
        LogList("records into a slot", i, reinterpret_cast<void*>(slot), reinterpret_cast<void*>(list));
    return g_slot_insert(slot, list, c, d, e, f);
}

Pass6 g_slot_detach_list = nullptr;
Counter c_slot_detach_list;
std::uint64_t __fastcall SlotDetachListDetour(std::uint64_t slot, std::uint64_t list, std::uint64_t c, std::uint64_t d,
                                              std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (!game::InPartnerScope() && c_slot_detach_list.Take(&i))
        LogList("records out of a slot", i, reinterpret_cast<void*>(slot), reinterpret_cast<void*>(list));
    return g_slot_detach_list(slot, list, c, d, e, f);
}

Pass6 g_slot_detach_all = nullptr;
Counter c_slot_detach_all;
std::uint64_t __fastcall SlotDetachAllDetour(std::uint64_t slot, std::uint64_t where, std::uint64_t c, std::uint64_t d,
                                             std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (!game::InPartnerScope() && c_slot_detach_all.Take(&i))
        TLOG("[trace] slot emptied #%d: slot %p (type %u), from %llX", i, reinterpret_cast<void*>(slot),
             Read<std::uint8_t>(reinterpret_cast<void*>(slot), 0), Caller(_ReturnAddress()));
    return g_slot_detach_all(slot, where, c, d, e, f);
}

Counter c_slot_sync;  // hooked by baggage.cpp, which calls NoteSlotSync

Pass6 g_menu_end = nullptr;
Counter c_menu_end;
std::uint64_t __fastcall MenuEndDetour(std::uint64_t ws, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                       std::uint64_t e, std::uint64_t f) {
    int i = 0;
    const bool log = c_menu_end.Take(&i);
    if (log)
        TLOG("[trace] cargo menu closes #%d: situation %u, %u %u: commit starts", i,
             Read<std::uint8_t>(reinterpret_cast<void*>(ws), 0x48128), static_cast<unsigned>(b & 0xFF),
             static_cast<unsigned>(c & 0xFF));
    const std::uint64_t r = g_menu_end(ws, b, c, d, e, f);
    if (log) TLOG("[trace] cargo menu closes #%d: commit done", i);
    return r;
}

// SetTransform (baggage, WorldTransform* (3 doubles first), bool, bool): logged when a free piece (no slot) moves by
// more than a metre at once (a drop's landing place, a piece placed by the game), not its physics.
Pass6 g_set_transform = nullptr;
Counter c_set_transform;
std::uint64_t __fastcall SetTransformDetour(std::uint64_t b, std::uint64_t t, std::uint64_t c, std::uint64_t d,
                                            std::uint64_t e, std::uint64_t f) {
    const void* bag = reinterpret_cast<void*>(b);
    const void* tr = reinterpret_cast<void*>(t);
    const double x0 = Read<double>(bag, 0x40), y0 = Read<double>(bag, 0x48), z0 = Read<double>(bag, 0x50);
    const std::uint64_t r = g_set_transform(b, t, c, d, e, f);
    if (!bag || !tr || Ours(bag) || Read<void*>(bag, 0x98)) return r;
    const double x = Read<double>(tr, 0), y = Read<double>(tr, 8), z = Read<double>(tr, 16);
    const double dx = x - x0, dy = y - y0, dz = z - z0;
    int i = 0;
    if (dx * dx + dy * dy + dz * dz > 1.0 && c_set_transform.Take(&i))
        TLOG("[trace] piece placed #%d at %.1f %.1f %.1f (was %.1f %.1f %.1f), from %llX: %s", i, x, y, z, x0, y0, z0,
             Caller(_ReturnAddress()), Describe(bag).text);
    return r;
}

// The game module's Pause / Unpause (gm, u8 reason): bit 30 SystemPause on the count's 0 -> 1 step.
Pass6 g_game_pause = nullptr, g_game_unpause = nullptr;
Counter c_game_pause;
bool g_pair_hooks = false;
std::mutex g_decision_lock;
playtime::Stack g_menu;

bool CoopWorld(void* gm) {
    if (!gm || !session::PartnerConnected() || Read<void*>(Get().game_module_global, 0) != gm) return false;
    const auto s = game::ReadGameState();
    return playtime::Live(true, s.known, s.loading, s.cutscene, s.lo);
}
bool SkipMenu(void* gm, unsigned reason, bool entering) {
    if (!g_pair_hooks || !playtime::BypassPause(reason) || !gm ||
        Read<void*>(Get().game_module_global, 0) != gm) return false;
    const bool skip = entering && CoopWorld(gm) && Read<int>(gm, 0x20) == 0;
    std::lock_guard<std::mutex> lock(g_decision_lock);
    return entering ? g_menu.Push(skip) : g_menu.Pop();
}

// Keep Esc's native Pause/Unpause pair and SystemPause for input routing.
// At the GameModule call only, request the frame-local world update used by
// live menus. Leave the predicate result and its unrelated subspace work alone.
using MenuWorldFn = bool(__fastcall*)();
MenuWorldFn g_menu_world = nullptr;
std::atomic<unsigned> g_live_frames{0};

bool __fastcall MenuWorldDetour() {
    const auto caller = _ReturnAddress();
    const bool original = g_menu_world();
    if (original || caller != Get().menu_world_return) return original;
    // Also for a moment after the last partner left: their copy and the cargo it held are removed by the running world,
    // and a save from this menu waits for that without end (host freeze, test 23:52:08, 2026-12-19).
    static std::atomic<ULONGLONG> s_live_ms{0};
    const ULONGLONG now = GetTickCount64();
    if (session::PartnerConnected() || puppet::RemovalPending()) s_live_ms.store(now);
    else if (now - s_live_ms.load() > 2000) return original;
    auto* gm = Read<char*>(Get().game_module_global, 0);
    const int pauses = Read<int>(gm, 0x20);
    if (pauses != 1) return original;
    const auto state = game::ReadGameState();
    if (!playtime::Live(true, state.known, state.loading, state.cutscene, state.lo) ||
        !playtime::LiveEsc(state.lo, pauses, Read<unsigned char>(gm, 0x1B8) != 0,
                           Read<unsigned char>(gm, 0x1B9) != 0, Read<unsigned char>(gm, 0x1BB) != 0))
        return original;
    // GameModule consumes this for scale and world mode 2, then clears it at 70E315.
    const unsigned char live = 1;
    if (game::WriteMemory(gm + 0x1BA, &live, sizeof(live)))
        g_live_frames.fetch_add(1, std::memory_order_relaxed);
    return original;
}

using ScaleFn = void(__fastcall*)(char*);
ScaleFn g_recompute = nullptr;
void __fastcall Recompute(char* gm) {
    // Only clamp the mixer's matched slow-motion values. Zero, transitions,
    // pause bookkeeping and the game's unscaled frame delta stay untouched.
    const float scale = Read<float>(gm, 0x1D8);
    if (playtime::Slow(scale, Read<float>(gm, 0x1DC), Read<int>(gm, 0x20)) && CoopWorld(gm)) {
        constexpr float normal[] = {1.f, 1.f};
        static std::atomic<unsigned> reports{0};
        if (game::WriteMemory(gm + 0x1D8, normal, sizeof(normal)) && reports.fetch_add(1) < 12)
            TLOG("[playtime] live gameplay scale %.3f -> 1", scale);
    }
    g_recompute(gm);
}
// The selector sets its capture byte *after* Pause returns. Track the
// actual bypass for this synchronous call only, including nested calls.
using ToggleFn = void(__fastcall*)(void*, unsigned char);
ToggleFn g_toggle = nullptr;
thread_local bool* t_wheel_skip = nullptr;

bool CaptureState(const char* element, unsigned short& state) {
    void* retained = nullptr;
    return element && game::ReadMemory(element + 0x170, &state, sizeof(state)) &&
           game::ReadMemory(element + 0x178, &retained, sizeof(retained)) && !retained;
}

void __fastcall ToggleDetour(void* selector, unsigned char opening) {
    const bool candidate = opening && selector && session::PartnerConnected();
    auto* element = candidate ? Read<char*>(selector, 0x100) : nullptr;
    unsigned short before = 0xffff, after = 0xffff;
    const bool ready = element && game::IsKindOf(element, ".?AVDSUIHUDSceneCaptureElement@@") &&
                       CaptureState(element, before) && before == 0;
    bool skipped = false;
    auto* outer = t_wheel_skip;
    t_wheel_skip = ready ? &skipped : nullptr;
    g_toggle(selector, opening);
    t_wheel_skip = outer;
    if (!candidate) return;

    const bool same = ready && Read<char*>(selector, 0x100) == element &&
                      game::IsKindOf(element, ".?AVDSUIHUDSceneCaptureElement@@");
    const bool idle = same && CaptureState(element, after);
    bool cleared = false;
    if (playtime::CancelCapture(session::PartnerConnected(), skipped, same, before, after, !idle)) {
        const unsigned char off = 0;
        cleared = game::WriteMemory(element + 0x170, &off, sizeof(off));
    }
    LOG("[wheel] capture %s bypass %d same %d before %04X after %04X", cleared ? "suppressed" : "unchanged",
        int(skipped), int(same), unsigned(before), unsigned(after));
}

std::uint64_t __fastcall GamePauseDetour(std::uint64_t gm, std::uint64_t reason, std::uint64_t c, std::uint64_t d,
                                         std::uint64_t e, std::uint64_t f) {
    g_game_module.store(reinterpret_cast<void*>(gm));
    if (SkipMenu(reinterpret_cast<void*>(gm), unsigned(reason & 255), true)) {
        if (t_wheel_skip && _ReturnAddress() == Get().wheel_pause_return) *t_wheel_skip = true;
        TLOG("[playtime] menu reason %u opened without pausing", unsigned(reason & 255));
        return 0;
    }
    const std::uint64_t r = g_game_pause(gm, reason, c, d, e, f);
    int i = 0;
    if (g_installed && c_game_pause.Take(&i))
        TLOG("[trace] game paused #%d: reason %u, count now %d, from %llX", i, static_cast<unsigned>(reason & 0xFF),
             Read<int>(reinterpret_cast<void*>(gm), 0x20), Caller(_ReturnAddress()));
    return r;
}
std::uint64_t __fastcall GameUnpauseDetour(std::uint64_t gm, std::uint64_t reason, std::uint64_t c, std::uint64_t d,
                                           std::uint64_t e, std::uint64_t f) {
    g_game_module.store(reinterpret_cast<void*>(gm));
    if (SkipMenu(reinterpret_cast<void*>(gm), unsigned(reason & 255), false)) {
        TLOG("[playtime] menu reason %u closed without changing pause count", unsigned(reason & 255));
        return 0;
    }
    const std::uint64_t r = g_game_unpause(gm, reason, c, d, e, f);
    int i = 0;
    if (g_installed && c_game_pause.Take(&i))
        TLOG("[trace] game unpaused #%d: reason %u, count now %d, from %llX", i, static_cast<unsigned>(reason & 0xFF),
             Read<int>(reinterpret_cast<void*>(gm), 0x20), Caller(_ReturnAddress()));
    return r;
}

// Delivered baggage onto the terminal shelf's slot 51 (?, baggage).
Pass6 g_shelf_deliver = nullptr;
Counter c_shelf_deliver;
std::uint64_t __fastcall ShelfDeliverDetour(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                            std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (c_shelf_deliver.Take(&i))
        TLOG("[trace] delivered piece onto the shelf #%d: %s", i, Describe(reinterpret_cast<void*>(b)).text);
    return g_shelf_deliver(a, b, c, d, e, f);
}

// The world lifecycle dispatcher (?, int event 0..8): 4 the world unloads, 8 from the pause menu.
Pass6 g_lifecycle = nullptr;
Counter c_lifecycle;
std::uint64_t __fastcall LifecycleDetour(std::uint64_t a, std::uint64_t ev, std::uint64_t c, std::uint64_t d,
                                         std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (c_lifecycle.Take(&i))
        TLOG("[trace] world lifecycle event #%d: %d, from %llX", i, static_cast<int>(ev), Caller(_ReturnAddress()));
    return g_lifecycle(a, ev, c, d, e, f);
}

// The player's cargo into the backup slot and back.
Pass6 g_backup = nullptr, g_restore = nullptr;
Counter c_backup;
std::uint64_t __fastcall BackupDetour(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                      std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (c_backup.Take(&i)) TLOG("[trace] player's cargo backed up #%d, from %llX", i, Caller(_ReturnAddress()));
    return g_backup(a, b, c, d, e, f);
}
std::uint64_t __fastcall RestoreDetour(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                       std::uint64_t e, std::uint64_t f) {
    int i = 0;
    if (c_backup.Take(&i)) TLOG("[trace] player's cargo restored from the backup #%d, from %llX", i, Caller(_ReturnAddress()));
    return g_restore(a, b, c, d, e, f);
}

// --- carried pieces, field by field (logger v3) ---------------------------------------------------------------------

// Every frame, each carried record (0x160 bytes) and the start of its entity ([B+0xF8] - 0x20, 0x600 bytes) are
// compared with the frame before, 4 bytes at a time; a changed word is logged with the player's position when it
// had been still for kQuietMs before (a switch), so words that change all the time (physics, timers) stay out.
constexpr std::size_t kRecordBytes = 0x160, kEntityBytes = 0x600;
constexpr unsigned long long kQuietMs = 2000;
struct PieceSnap {
    std::uint32_t rec[kRecordBytes / 4];
    std::uint32_t ent[kEntityBytes / 4];
    const void* entity;
};
std::unordered_map<const void*, PieceSnap> g_snaps;
std::unordered_map<std::uint64_t, unsigned long long> g_word_changed;  // (piece, region, offset) -> last change ms
int g_piece_logs = 0;
Counter c_piece;

void SnapPiece(const char* b, PieceSnap* s) {
    std::memset(s, 0, sizeof(*s));
    game::ReadMemory(b, s->rec, sizeof(s->rec));
    const char* e = Read<const char*>(b, 0xF8);
    s->entity = e ? e - 0x20 : nullptr;
    if (s->entity) game::ReadMemory(s->entity, s->ent, sizeof(s->ent));
}

void DiffWords(const char* b, const char* region, std::uint32_t tag, const std::uint32_t* was, const std::uint32_t* now,
               std::size_t words, const float pos[3], unsigned long long now_ms) {
    for (std::size_t k = 0; k < words; ++k) {
        if (was[k] == now[k]) continue;
        const std::uint64_t key = (static_cast<std::uint64_t>(Read<std::uint32_t>(b, 0x18)) << 24) |
                                  (static_cast<std::uint64_t>(tag) << 16) | (k * 4);
        unsigned long long& last = g_word_changed[key];
        const bool quiet = !last || now_ms - last >= kQuietMs;
        last = now_ms;
        int i = 0;
        if (!quiet || g_piece_logs >= 20000 || !c_piece.Take(&i)) continue;
        ++g_piece_logs;
        float fw, fn;
        std::memcpy(&fw, &was[k], 4), std::memcpy(&fn, &now[k], 4);
        TLOG("[trace] carried piece %llX %s+0x%03zX: %08X -> %08X (%g -> %g) at %.1f %.1f %.1f",
             static_cast<unsigned long long>(Read<std::uint64_t>(b, 0x18)), region, k * 4, was[k], now[k], fw, fn,
             pos[0], pos[1], pos[2]);
    }
}

void WatchCarried(unsigned long long now_ms) {
    void* player = game::LocalPlayerEntity();
    if (!player) {
        g_snaps.clear();
        return;
    }
    std::vector<const char*> records;
    game::CarriedRecords(player, &records);
    float pos[3] = {};
    game::WorldTransform t;
    if (game::GetWorldTransform(player, &t))
        for (int i = 0; i < 3; ++i) pos[i] = static_cast<float>(t.pos[i]);
    std::unordered_map<const void*, PieceSnap> next;
    next.reserve(records.size());
    for (const char* b : records) {
        PieceSnap& s = next[b];
        SnapPiece(b, &s);
        const auto old = g_snaps.find(b);
        if (old == g_snaps.end()) continue;  // newly carried: the moves are logged by the slot hooks
        DiffWords(b, "record", 1, old->second.rec, s.rec, kRecordBytes / 4, pos, now_ms);
        if (s.entity && s.entity == old->second.entity)
            DiffWords(b, "entity", 2, old->second.ent, s.ent, kEntityBytes / 4, pos, now_ms);
    }
    g_snaps.swap(next);
}

// The delivery glow (docs/re/delivery-glow.md): the player system [0x619C650] +0x226188 the delivery-point area the
// player is in (-1 none), +0x226180 that area, +0x22618E a flag; the baggage manager +0xE0 / +0xE8 the records the
// game makes glow (rebuilt when the area changes). Logged on change, with the listed records.
struct GlowState {
    int area_id = -2;
    const void* area = nullptr;
    std::uint8_t flag = 0;
    int listed = -1;
    bool operator==(const GlowState& o) const {
        return area_id == o.area_id && area == o.area && flag == o.flag && listed == o.listed;
    }
};
GlowState g_glow;

void WatchGlow() {
    const game::Addresses& a = Get();
    const char* g = Read<const char*>(a.player_system_global, 0);
    const char* mgr = Read<const char*>(a.baggage_manager, 0);
    if (!g || !mgr) return;
    GlowState now;
    now.area_id = Read<int>(g, 0x226188);
    now.area = Read<const void*>(g, 0x226180);
    now.flag = Read<std::uint8_t>(g, 0x22618E);
    now.listed = Read<int>(mgr, 0xE0);
    if (now == g_glow) return;
    g_glow = now;
    float pos[3] = {};
    game::WorldTransform t;
    if (void* player = game::LocalPlayerEntity(); player && game::GetWorldTransform(player, &t))
        for (int i = 0; i < 3; ++i) pos[i] = static_cast<float>(t.pos[i]);
    TLOG("[trace] delivery area: id %d, area %p, flag %u; %d piece(s) glowing; at %.1f %.1f %.1f", now.area_id, now.area,
         now.flag, now.listed, pos[0], pos[1], pos[2]);
    const char* list = Read<const char*>(mgr, 0xE8);
    for (int k = 0; k < now.listed && k < 24; ++k) {
        const char* b = Read<const char*>(list, 8 * k);
        TLOG("[trace]     glowing: %s (+28 %llX)", Describe(b).text,
             static_cast<unsigned long long>(Read<std::uint64_t>(b, 0x28)));
    }
}

// ---- v3: the tutorial logger (docs/re/tutorial-steps.md) ----

// A 16-byte GUID as hex (the fact's key at fact+0x10, a context, an entry id).
struct GuidText {
    char text[40];
};
GuidText Guid(const void* p) {
    std::uint8_t g[16] = {};
    if (p) game::ReadMemory(p, g, 16);
    GuidText t;
    for (int k = 0; k < 16; ++k) std::snprintf(t.text + 2 * k, 3, "%02X", g[k]);
    return t;
}

// The last value seen per key (facts, conditions, page results): only changes are logged. Any thread.
SRWLOCK g_seen_lock = SRWLOCK_INIT;
std::unordered_map<std::string, std::uint64_t>* g_seen = nullptr;
// True (and remembers it) when `value` differs from the last one for `key`, or the key is new.
bool Changed(const std::string& key, std::uint64_t value) {
    AcquireSRWLockExclusive(&g_seen_lock);
    if (!g_seen) g_seen = new std::unordered_map<std::string, std::uint64_t>();
    bool changed = false;
    if (g_seen->size() < 200000) {
        auto [it, added] = g_seen->try_emplace(key, value);
        changed = added || it->second != value;
        it->second = value;
    }
    ReleaseSRWLockExclusive(&g_seen_lock);
    return changed;
}

const char* FactClass(const void* fact) {
    if (game::IsKindOf(fact, ".?AVBooleanFact@@")) return "bool";
    if (game::IsKindOf(fact, ".?AVIntegerFact@@")) return "int";
    if (game::IsKindOf(fact, ".?AVEnumFact@@")) return "enum";
    return "?";
}

// SetBooleanFact (store, GUID* context, Fact*, u8), SetIntegerFact (.., i32), SetEnumFact (.., 16-byte value*): facts.cpp's hooks.
Counter c_fact;
void LogFact(const char* kind, std::uint64_t ctx, std::uint64_t fact, std::uint64_t value, void* ret) {
    const GuidText f = Guid(reinterpret_cast<const char*>(fact) + 0x10);
    const GuidText c = Guid(reinterpret_cast<const void*>(ctx));
    if (!Changed(std::string("f") + f.text + c.text, value)) return;
    int i = 0;
    if (c_fact.Take(&i))
        TLOG("[trace] fact #%d %s %s = %lld (context %s, a %s fact), from %llX", i, kind, f.text,
             static_cast<long long>(value), c.text, FactClass(reinterpret_cast<const void*>(fact)), Caller(ret));
}

// The menu work object ([0x619C6C0]): +0x48130 the result mask of the last decided cargo menu, +0x48938 / +0x49140
// the touched slot counts, +0xC7250 / +0xC7251 the session flags.
const char* MenuWork() { return Read<const char*>(Get().menu_work_global, 0); }

// SequenceNetworkDSBaggageMenuResultNode evaluate (nodeInst, list): (mask & CheckResult) ? TrueNode : FalseNode.
Pass6 g_result_eval = nullptr;
Counter c_result_eval;
std::uint64_t __fastcall ResultEvalDetour(std::uint64_t node, std::uint64_t list, std::uint64_t c, std::uint64_t d,
                                          std::uint64_t e, std::uint64_t f) {
    const void* res = Read<const void*>(reinterpret_cast<void*>(node), 8);
    const auto check = Read<std::uint32_t>(res, 0x20);
    const auto mask = Read<std::uint32_t>(MenuWork(), 0x48130);
    int i = 0;
    if (c_result_eval.Take(&i))
        TLOG("[trace] TUTORIAL menu-result check #%d: wants %X, the last cargo menu gave %X: %s (node %p), from %llX", i,
             check, mask, (check & mask) ? "TRUE, goes on" : "FALSE (loops or branches)", res, Caller(_ReturnAddress()));
    return g_result_eval(node, list, c, d, e, f);
}

// DSUIBaggageMenuController close vfunc (controller): +0x1E 1 decided / 2 cancelled, +0xC30 situation, +0xC9A, +0x38 rows.
Pass6 g_menu_close = nullptr;
Counter c_menu_close;
std::uint64_t __fastcall MenuCloseDetour(std::uint64_t ctl, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                         std::uint64_t e, std::uint64_t f) {
    const void* p = reinterpret_cast<void*>(ctl);
    const char* ws = MenuWork();
    int i = 0;
    const bool log = c_menu_close.Take(&i);
    const auto how = Read<std::uint8_t>(p, 0x1E);
    if (log)
        TLOG("[trace] TUTORIAL cargo menu close #%d: %s (+1E %u), situation %u, +C9A %u, rows %u, session flags %u %u, "
             "from %llX", i, how == 1 ? "DECIDED" : how == 2 ? "cancelled" : "?", how, Read<std::uint32_t>(p, 0xC30),
             Read<std::uint8_t>(p, 0xC9A), Read<std::uint32_t>(p, 0x38), Read<std::uint8_t>(ws, 0xC7250),
             Read<std::uint8_t>(ws, 0xC7251), Caller(_ReturnAddress()));
    const std::uint64_t r = g_menu_close(ctl, b, c, d, e, f);
    if (log)
        TLOG("[trace] TUTORIAL cargo menu close #%d done: result mask %X (1 from you, 2 to you, 8 to the ground, 40000 to "
             "your backpack), touched slots %u / %u", i, Read<std::uint32_t>(ws, 0x48130), Read<std::uint32_t>(ws, 0x48938),
             Read<std::uint32_t>(ws, 0x49140));
    return r;
}

// SequenceNetworkOpenMenuPageNode OnEnter (nodeInst): res +0xC0 page type (2 Baggage, 11 RingDevice, 14 Backpack),
// +0xC1 system pause, +0xC8 argument (+0x20 open type), +0xB8 skip condition.
Pass6 g_open_page = nullptr;
Counter c_open_page;
std::atomic<std::uint64_t> g_ring_page_ms{0};
std::uint64_t __fastcall OpenPageDetour(std::uint64_t node, std::uint64_t b, std::uint64_t c, std::uint64_t d,
                                        std::uint64_t e, std::uint64_t f) {
    const void* res = Read<const void*>(reinterpret_cast<void*>(node), 8);
    int i = 0;
    const bool log = c_open_page.Take(&i);
    if (log)
        TLOG("[trace] TUTORIAL script opens a menu page #%d: page type %u (2 cargo, 11 ring device, 14 backpack), system "
             "pause %u, open type %u, skip condition %p, node %p, from %llX", i, Read<std::uint8_t>(res, 0xC0),
             Read<std::uint8_t>(res, 0xC1), Read<std::uint32_t>(Read<const void*>(res, 0xC8), 0x20),
             Read<const void*>(res, 0xB8), res, Caller(_ReturnAddress()));
    const std::uint64_t r = g_open_page(node, b, c, d, e, f);
    if (Read<std::uint8_t>(reinterpret_cast<void*>(node), 0x36) == 11 && !Read<std::uint8_t>(reinterpret_cast<void*>(node), 0x32)) g_ring_page_ms = GetTickCount64();
    if (log)
        TLOG("[trace] TUTORIAL script opens a menu page #%d done: skipped %u, page %u", i,
             Read<std::uint8_t>(reinterpret_cast<void*>(node), 0x32), Read<std::uint8_t>(reinterpret_cast<void*>(node), 0x36));
    return r;
}

// The open-menu-page node's advance (nodeInst, list): logged when its page state changes.
Pass6 g_node_advance = nullptr;
std::uint64_t __fastcall NodeAdvanceDetour(std::uint64_t node, std::uint64_t list, std::uint64_t c, std::uint64_t d,
                                           std::uint64_t e, std::uint64_t f) {
    const std::uint64_t r = g_node_advance(node, list, c, d, e, f);
    const auto state = Read<std::uint8_t>(Read<const void*>(reinterpret_cast<void*>(node), 0x40), 0x58);
    char key[40];
    std::snprintf(key, sizeof(key), "n%llX", static_cast<unsigned long long>(node));
    if (Changed(key, state))
        TLOG("[trace] TUTORIAL menu-page node %llX: page state %u, %u node(s) next", static_cast<unsigned long long>(node),
             state, Read<std::uint32_t>(reinterpret_cast<void*>(list), 0x400));
    return r;
}

// GetPageCloseResult (ui, u8 page type) -> 1 decided, 2 cancelled: logged when it changes per page type.
std::atomic<std::uint64_t> g_ui{0};
Pass6 g_page_result = nullptr;
std::uint64_t __fastcall PageResultDetour(std::uint64_t ui, std::uint64_t type, std::uint64_t c, std::uint64_t d,
                                          std::uint64_t e, std::uint64_t f) {
    g_ui.store(ui);
    const std::uint64_t r = g_page_result(ui, type, c, d, e, f);
    char key[24];
    std::snprintf(key, sizeof(key), "p%u", static_cast<unsigned>(type & 0xFF));
    if (Changed(key, r & 0xFF))
        TLOG("[trace] TUTORIAL page %u close result: %u (1 decided, 2 cancelled), from %llX",
             static_cast<unsigned>(type & 0xFF), static_cast<unsigned>(r & 0xFF), Caller(_ReturnAddress()));
    return r;
}

// EvaluateCondition (condition system, condition, context*) -> bool: logged when the result changes per condition.
Pass6 g_condition = nullptr;
Counter c_condition;
std::uint64_t __fastcall ConditionDetour(std::uint64_t sys, std::uint64_t cond, std::uint64_t ctx, std::uint64_t d,
                                         std::uint64_t e, std::uint64_t f) {
    const std::uint64_t r = g_condition(sys, cond, ctx, d, e, f);
    const GuidText g = Guid(reinterpret_cast<const char*>(cond) + 0x10);
    int i = 0;
    if (Changed(std::string("c") + g.text, r & 0xFF) && c_condition.Take(&i))
        TLOG("[trace] condition #%d %s: %s (from %llX)", i, g.text, (r & 0xFF) ? "true" : "false", Caller(_ReturnAddress()));
    return r;
}

// FindMenuTutorial (list, u8 kind) -> entry: +0x20 its id, +0x74 kind. Logged when the found entry changes.
Pass6 g_find_tutorial = nullptr;
std::uint64_t __fastcall FindTutorialDetour(std::uint64_t list, std::uint64_t kind, std::uint64_t c, std::uint64_t d,
                                            std::uint64_t e, std::uint64_t f) {
    const std::uint64_t r = g_find_tutorial(list, kind, c, d, e, f);
    char key[24];
    std::snprintf(key, sizeof(key), "t%u", static_cast<unsigned>(kind & 0xFF));
    if (Changed(key, r) && r)
        TLOG("[trace] TUTORIAL menu tip for kind %u: entry %s (mode %u)", static_cast<unsigned>(kind & 0xFF),
             Guid(reinterpret_cast<const char*>(r) + 0x20).text, Read<std::uint32_t>(reinterpret_cast<void*>(r), 0x38));
    return r;
}

// Did a script's menu let go of the player? flags +0x64: bit 1 (2) the lock; the byte +0x66 the page on the screen (+0x67 is something else).
void CheckLock(std::uint32_t flags) {
    static menucheck::Lock s_lock;
    const game::GameState gs = game::ReadGameState();
    const std::uint32_t page = flags >> 16 & 0xFF;
    const std::uint64_t now = GetTickCount64();
    const auto say = s_lock.Look(flags & 2, page, !gs.known || gs.loading || gs.cutscene, now);
    if (say == menucheck::Lock::Say::nothing) return;
    const unsigned long long s = s_lock.Held() / 1000;
    if (say == menucheck::Lock::Say::let_go) {  // PASS only for the route tutorial: a terminal's pages lock and let go too
        if (g_ring_page_ms && g_ring_page_ms + 1000 >= now - s_lock.Held()) {
            selfcheck::Auto("menu-stuck", true, "the route tutorial let go after %llu s", s);
            if (orders::IsShared(orderlog::kSecondOrder))
                selfcheck::Ask("first-page", session::MyPlayer() > 0 ? "First delivery: did the cargo page show the extra gear, and NOT the order's cargo?"
                                                                      : "First delivery: did the cargo page show the order's cargo and the extra gear?");
        }
    } else if (say == menucheck::Lock::Say::stuck)
        selfcheck::Auto("menu-stuck", false, "a script's menu locks the input and none is on the screen, for 5 s; locked for %llu s, page flags %X, game state %llX %llX", s,
                        flags, static_cast<unsigned long long>(gs.lo), static_cast<unsigned long long>(gs.hi));
    else {
        LOG("[trace] a script's menu is open for %llu s: page %u, page flags %X, game state %llX %llX", s, page, flags, static_cast<unsigned long long>(gs.lo),
            static_cast<unsigned long long>(gs.hi));
        selfcheck::Ask("menu-stuck", "Can you still use and close the menu that is open?");
    }
}

// Every frame: the menu work's session flags and the UI page stack ([ui+0x1998], 0x19B8 in 1.10.89: +0x20, +0x7C counts, +0x64 flags).
std::uint64_t g_ui_state = ~0ull;
void WatchMenus() {
    const char* ws = MenuWork();
    const char* stack = Read<const char*>(reinterpret_cast<void*>(g_ui.load()),
                                          game::GameBuild() == game::Build::v1_0_48 ? 0x1998 : 0x19B8);
    const std::uint64_t now = Read<std::uint8_t>(ws, 0xC7250) | std::uint64_t{Read<std::uint8_t>(ws, 0xC7251)} << 8 |
                              std::uint64_t{Read<std::uint8_t>(stack, 0x20)} << 16 |
                              std::uint64_t{Read<std::uint8_t>(stack, 0x7C)} << 24 |
                              std::uint64_t{Read<std::uint32_t>(stack, 0x64)} << 32;
    CheckLock(static_cast<std::uint32_t>(now >> 32));
    if (now == g_ui_state) return;
    g_ui_state = now;
    TLOG("[trace] TUTORIAL menus: cargo session flags %u %u; UI pages %u / %u, page flags %X (2 = input locked by a "
         "script page)", static_cast<unsigned>(now & 0xFF), static_cast<unsigned>(now >> 8 & 0xFF),
         static_cast<unsigned>(now >> 16 & 0xFF), static_cast<unsigned>(now >> 24 & 0xFF),
         static_cast<unsigned>(now >> 32));
}

// Cargo on the ground near you (docs/re/floor-cargo.md): the baggage manager's live list (+0x60 count, +0x68
// records); a piece is on the ground when B+0x83 == 1 (free), B+0x98 == 0 (no slot), E8 bits 1 / 3 clear (not a
// display copy, not deleted), B+0x18 != -1. Every 2 s; listed (within 60 m) when the set changes, so the host's and
// the guest's logs show how the two worlds' ground cargo lines up.
unsigned long long g_ground_ms = 0;
std::string g_ground_logged;
void WatchGround(unsigned long long now) {
    if (now - g_ground_ms < 2000) return;
    g_ground_ms = now;
    const char* mgr = Read<const char*>(Get().baggage_manager, 0);
    void* player = game::LocalPlayerEntity();
    game::WorldTransform me{};
    if (!mgr || !player || !game::GetWorldTransform(player, &me)) return;
    const auto n = Read<std::int32_t>(mgr, 0x60);
    const char* const* list = Read<const char* const*>(mgr, 0x68);
    int ground = 0, close_by = 0;
    std::string line;
    for (std::int32_t i = 0; list && i < n && i < 20000; ++i) {
        const char* b = Read<const char*>(list, std::size_t(i) * 8);
        if (!b || Read<std::uint8_t>(b, 0x83) != 1 || Read<const void*>(b, 0x98) ||
            (Read<std::uint32_t>(b, 0xE8) & 0xA) || Read<std::uint64_t>(b, 0x18) == ~0ull)
            continue;
        ++ground;
        const double x = Read<double>(b, 0x40), y = Read<double>(b, 0x48), z = Read<double>(b, 0x50);
        const double dx = x - me.pos[0], dy = y - me.pos[1];
        if (dx * dx + dy * dy > 60.0 * 60.0) continue;
        if (++close_by > 40) continue;
        char buf[160];
        std::snprintf(buf, sizeof(buf), " [%08X at %.1f %.1f %.1f id %llX%s]",
                      Read<std::uint32_t>(Read<const void*>(b, 0x38), 0x44), x, y, z,
                      static_cast<unsigned long long>(Read<std::uint64_t>(b, 0x18)),
                      Read<std::uint64_t>(b, 0x28) ? " mission" : "");
        line += buf;
    }
    if (line == g_ground_logged) return;
    g_ground_logged = line;
    TLOG("[trace] ground cargo: %d on the ground in the world (%d records), %d within 60 m of you:%s", ground, n, close_by,
         line.empty() ? " none" : line.c_str());
}

bool Hook(const char* name, void* target, void* detour, void** original) {
    return target && hooks::CreateRaw(name, target, detour, original);
}

}  // namespace

int NoteSlotSync(const void* real, const void* copy) {
    int i = 0;
    if (!g_installed || game::InPartnerScope() || !c_slot_sync.Take(&i)) return -1;
    TLOG("[trace] menu commits a slot #%d: real %p (type %u) from copy %p", i, real, Read<std::uint8_t>(real, 0), copy);
    return i;
}
void NoteSlotSyncDone(int number) {
    if (number >= 0) TLOG("[trace] menu commits a slot #%d done", number);
}

void NotePut(const void* self, std::uint32_t f30, std::uint64_t f34, std::uint8_t f3f, std::uint64_t r) {
    int i = 0;
    if (g_installed && c_put.Take(&i))
        TLOG("[trace] delivery point hand-in #%d: this %p (+30 %X, +34 %llX, +3F %u), returned %llX", i, self, f30,
             static_cast<unsigned long long>(f34), f3f, static_cast<unsigned long long>(r));
}

void NoteFact(int kind, std::uint64_t context, std::uint64_t fact, std::uint64_t value, const void* caller) {
    if (!g_installed) return;
    void* const ret = const_cast<void*>(caller);
    if (kind == 1) LogFact("bool", context, fact, value & 0xFF, ret);
    if (kind == 2) LogFact("int", context, fact, static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(value))), ret);
    if (kind == 3) LogFact("enum", context, fact, Read<std::uint64_t>(reinterpret_cast<void*>(value), 0), ret);
}

bool SeesScriptPages() { return g_open_page != nullptr; }
std::uint64_t RingPageMs() { return g_ring_page_ms; }

void Install(bool diagnostics) {
    const game::Addresses& a = Get();
    const bool enter = Hook("game_pause", a.game_pause, reinterpret_cast<void*>(&GamePauseDetour),
                            reinterpret_cast<void**>(&g_game_pause));
    const bool leave = Hook("game_unpause", a.game_unpause, reinterpret_cast<void*>(&GameUnpauseDetour),
                            reinterpret_cast<void**>(&g_game_unpause));
    g_pair_hooks = enter && leave;
    const bool toggle = g_pair_hooks && a.wheel_toggle &&
        a.wheel_pause_return == static_cast<char*>(a.wheel_toggle) + 0x62 &&
        Hook("wheel_toggle", a.wheel_toggle, reinterpret_cast<void*>(&ToggleDetour), reinterpret_cast<void**>(&g_toggle));
    LOG("[wheel] selector capture hook %d", int(toggle));
    const bool world = a.menu_world_return && Hook("menu_world_predicate", a.menu_world_predicate,
        reinterpret_cast<void*>(&MenuWorldDetour), reinterpret_cast<void**>(&g_menu_world));
    LOG("[playtime] native Esc world hook %d", int(world));
    const bool scale = Hook("game_time_scale", a.game_time_scale, reinterpret_cast<void*>(&Recompute),
                            reinterpret_cast<void**>(&g_recompute));
    LOG("[playtime] live menu hooks %d, time scale hook %d", int(g_pair_hooks), int(scale));
    if (!diagnostics) return;
    int n = 0;
    n += Hook("trace menu_session", a.menu_session, reinterpret_cast<void*>(&MenuSessionDetour),
              reinterpret_cast<void**>(&g_menu_session));
    n += Hook("trace menu_apply_move", a.menu_apply_move, reinterpret_cast<void*>(&ApplyMoveDetour),
              reinterpret_cast<void**>(&g_apply_move));
    n += Hook("trace pickup_action", a.pickup_action, reinterpret_cast<void*>(&PickupDetour),
              reinterpret_cast<void**>(&g_pickup));
    n += Hook("trace baggage_detach", a.baggage_detach, reinterpret_cast<void*>(&DetachDetour),
              reinterpret_cast<void**>(&g_detach));
    n += Hook("trace baggage_attach", a.baggage_attach, reinterpret_cast<void*>(&AttachDetour),
              reinterpret_cast<void**>(&g_attach));
    n += Hook("trace baggage_move_into", a.baggage_move_into, reinterpret_cast<void*>(&MoveIntoDetour),
              reinterpret_cast<void**>(&g_move_into));
    n += Hook("trace baggage_request", a.baggage_request, reinterpret_cast<void*>(&RequestDetour),
              reinterpret_cast<void**>(&g_request));
    n += Hook("trace baggage_delete", a.baggage_delete, reinterpret_cast<void*>(&DeleteDetour),
              reinterpret_cast<void**>(&g_delete));
    n += Hook("trace baggage_consume", a.baggage_consume, reinterpret_cast<void*>(&ConsumeDetour),
              reinterpret_cast<void**>(&g_consume));
    n += Hook("trace mission_deliver", a.mission_deliver, reinterpret_cast<void*>(&DeliverDetour),
              reinterpret_cast<void**>(&g_deliver));
    n += Hook("trace mission_notify", a.mission_notify, reinterpret_cast<void*>(&NotifyDetour),
              reinterpret_cast<void**>(&g_notify));
    n += Hook("trace game_pause_set", a.game_pause_set, reinterpret_cast<void*>(&PauseDetour),
              reinterpret_cast<void**>(&g_pause));
    const struct {
        const char* name;
        void* target;
        void* detour;
        Pass6* original;
    } v2[] = {
        {"trace menu_end", a.menu_end, reinterpret_cast<void*>(&MenuEndDetour), &g_menu_end},
        {"trace slot_insert", a.slot_insert, reinterpret_cast<void*>(&SlotInsertDetour), &g_slot_insert},
        {"trace slot_detach_list", a.slot_detach_list, reinterpret_cast<void*>(&SlotDetachListDetour), &g_slot_detach_list},
        {"trace slot_detach_all", a.slot_detach_all, reinterpret_cast<void*>(&SlotDetachAllDetour), &g_slot_detach_all},
        {"trace baggage_set_transform", a.baggage_set_transform, reinterpret_cast<void*>(&SetTransformDetour),
         &g_set_transform},
        {"trace shelf_deliver", a.shelf_deliver, reinterpret_cast<void*>(&ShelfDeliverDetour), &g_shelf_deliver},
        {"trace lifecycle_event", a.lifecycle_event, reinterpret_cast<void*>(&LifecycleDetour), &g_lifecycle},
        {"trace backup_player", a.backup_player, reinterpret_cast<void*>(&BackupDetour), &g_backup},
        {"trace restore_backup", a.restore_backup, reinterpret_cast<void*>(&RestoreDetour), &g_restore},
        // v3: the tutorial logger
        {"trace menu_result_eval", a.menu_result_eval, reinterpret_cast<void*>(&ResultEvalDetour), &g_result_eval},
        {"trace menu_close", a.menu_close, reinterpret_cast<void*>(&MenuCloseDetour), &g_menu_close},
        {"trace open_page_enter", a.open_page_enter, reinterpret_cast<void*>(&OpenPageDetour), &g_open_page},
        {"trace node_advance", a.node_advance, reinterpret_cast<void*>(&NodeAdvanceDetour), &g_node_advance},
        {"trace page_close_result", a.page_close_result, reinterpret_cast<void*>(&PageResultDetour), &g_page_result},
        {"trace condition_eval", a.condition_eval, reinterpret_cast<void*>(&ConditionDetour), &g_condition},
        {"trace find_menu_tutorial", a.find_menu_tutorial, reinterpret_cast<void*>(&FindTutorialDetour), &g_find_tutorial},
    };
    for (const auto& h : v2) n += Hook(h.name, h.target, h.detour, reinterpret_cast<void**>(h.original));
    g_installed = true;
    LOG("[trace] the play-session logger (v3) is on: %d of %d hooks", n, 13 + static_cast<int>(std::size(v2)));
}

void Tick(unsigned long long now) {
    // Measure effective world speed separately from the visible menu flag.
    static unsigned previous = 0;
    static unsigned long long next = 0;
    const auto bits = session::PartnerConnected() ? game::ReadGameState().lo : 0;
    const unsigned menu = bits & (1ull << 8) ? 2 : bits & (1ull << 2) ? 5 : 0;
    if (menu != previous) previous = menu, next = now + 300;
    if (menu && now >= next) {
        next = now + 1000;
        auto* module = Read<void*>(Get().game_module_global, 0);
        if (CoopWorld(module)) {
            TLOG("[playtime] menu %u sample scale %.3f count %d", menu, Read<float>(module, 0x94), Read<int>(module, 0x20));
            if (menu == 5) TLOG("[playtime] Esc world frames total %u", g_live_frames.load());
        }
    }
    if (!g_installed) return;
    log::Flush();  // the hooks' lines since the last frame
    WatchCarried(GetTickCount64());
    WatchGlow();
    WatchMenus();
    WatchGround(GetTickCount64());
    const game::GameState gs = game::ReadGameState();
    if (gs.known) {
        if (!g_state_known) {
            TLOG("[trace] game state bits at start: %llX %llX", static_cast<unsigned long long>(gs.lo),
                static_cast<unsigned long long>(gs.hi));
        } else if ((gs.lo != g_state_lo || gs.hi != g_state_hi) && g_state_logs < 20000) {
            ++g_state_logs;
            if (gs.lo != g_state_lo) LogBits("game state bits", g_state_lo, gs.lo, 0);
            if (gs.hi != g_state_hi) LogBits("game state bits (high)", g_state_hi, gs.hi, 64);
        }
        g_state_known = true, g_state_lo = gs.lo, g_state_hi = gs.hi;
    }
    // The game module's pause fields (+0x20 pause count, +0x94 time scale, +0x1B8..+0x1BC), once a menu pause has
    // shown where the module is.
    if (void* gm = g_game_module.load()) {
        PauseFields f;
        f.count = Read<int>(gm, 0x20);
        f.scale = Read<float>(gm, 0x94);
        for (int k = 0; k < 5; ++k) f.b[k] = Read<std::uint8_t>(gm, 0x1B8 + k);
        if (f == g_pause_fields) return;
        if (g_pause_logs < 20000) {
            ++g_pause_logs;
            TLOG("[trace] game module: pause count %d, time scale %.3f, +1B8 %u +1B9 %u +1BA %u +1BB %u +1BC %u", f.count,
                f.scale, f.b[0], f.b[1], f.b[2], f.b[3], f.b[4]);
        }
        g_pause_fields = f;
    }
}

}  // namespace ds2coop::trace
