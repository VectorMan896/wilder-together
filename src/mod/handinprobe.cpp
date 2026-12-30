#include "mod/handinprobe.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "mod/baggage.hpp"
#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/trace.hpp"

namespace ds2coop::handinprobe {
namespace {

// The builder 0x13C8D20 (_, terminal id, list, opts, u8, u8). The top menu calls it as (_, id, [0x619C7D0]+8,
// {00 01 00 00 00 00 00}, 1, 1) from 0x2039660 (deliver-together-spec.md).
using BuildFn = std::uint64_t(__fastcall*)(void*, std::uint32_t, void*, const std::uint8_t*, std::uint8_t, std::uint8_t);
using ClearFn = void(__fastcall*)(void*);
BuildFn g_build = nullptr;
ClearFn g_clear = nullptr;

std::atomic<unsigned long> g_probe_thread{0};  // our own builder call: the detour leaves it alone
std::uint32_t g_terminal = 0;                  // game thread: the terminal whose top menu was opened
std::uint64_t g_opened_ms = 0;
std::uint32_t g_last_terminal = 0;           // kept after the check (LastTerminal)
std::uint64_t g_last_opened_ms = 0;
std::atomic<int> g_menu_logs{0};
int g_probes = 0;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

void* MenuList() {
    const char* g = Rd<const char*>(game::Get().delivery_menu_global, 0);
    return g ? const_cast<char*>(g) + 8 : nullptr;
}

void HereRefs(const void* list, std::vector<HandedIn>* out);

// One line per entry and per ref. Entry (stride 0xB8): +0 handle, +8 instance, +0x10 i32 ref count, +0x18 refs
// (stride 0x28: +8 record id, +0x10 link = handle | index << 52, bytes +0x1A..+0x1F), +0xA8 skip, +0xAD complete,
// +0xB0, +0xB1 partial, +0xB5 mode. The record's node (B+0x98 slot, +8 node, node+0x20 id) says whose it is.
void LogList(const char* what, const void* list) {
    const auto n = Rd<std::int32_t>(list, 0);
    const char* entries = Rd<const char*>(list, 8);
    LOG("[handin] %s: %d entr%s, terminal %u", what, n, n == 1 ? "y" : "ies", Rd<std::uint32_t>(list, 0x30));
    if (n < 0 || n > 64 || !entries) return;
    const char* mgr = Rd<const char*>(game::Get().baggage_manager, 0);
    for (int i = 0; i < n; ++i) {
        const char* e = entries + static_cast<std::size_t>(i) * 0xB8;
        const char* inst = Rd<const char*>(e, 8);
        const auto refs_n = Rd<std::int32_t>(e, 0x10);
        const char* refs = Rd<const char*>(e, 0x18);
        LOG("[handin]   entry %d: order %016llX (state %X), %d piece(s); complete %u (+B0 %u), partial %u, mode %u, +A8 %u",
            i, static_cast<unsigned long long>(Rd<std::uint64_t>(e, 0)), Rd<std::uint16_t>(inst, 0x22), refs_n,
            Rd<std::uint8_t>(e, 0xAD), Rd<std::uint8_t>(e, 0xB0), Rd<std::uint8_t>(e, 0xB1), Rd<std::uint8_t>(e, 0xB5),
            Rd<std::uint8_t>(e, 0xA8));
        for (int r = 0; refs && r < refs_n && r < 32; ++r) {
            const char* ref = refs + static_cast<std::size_t>(r) * 0x28;
            const auto id = Rd<std::uint64_t>(ref, 8);
            const auto link = Rd<std::uint64_t>(ref, 0x10);
            // The record: the manager's list (+0x88, count +0x80) holds them; B+0x18 its u64 id (floor.cpp kId).
            const char* rec = nullptr;
            const auto count = Rd<std::int32_t>(mgr, 0x80);
            const char* all = Rd<const char*>(mgr, 0x88);
            for (int k = 0; all && count > 0 && count < 50000 && k < count && !rec; ++k) {
                const char* b = Rd<const char*>(all, static_cast<std::size_t>(k) * 8);
                if (b && Rd<std::uint64_t>(b, 0x18) == id) rec = b;
            }
            const char* slot = Rd<const char*>(rec, 0x98);
            const char* node = Rd<const char*>(slot, 8);
            const auto node_id = Rd<std::uint32_t>(node, 0x20);
            const char* whose = !rec                                  ? "record not found"
                                : node == Rd<const char*>(mgr, 0x24288) ? "yours"
                                : (node_id & 0x80000000u)             ? "a partner's body"
                                                                       : "elsewhere";
            LOG("[handin]     piece %llu id %llX: %s (slot type %u), bytes 1A..1F %02X %02X %02X %02X %02X %02X",
                static_cast<unsigned long long>((link >> 52) & 0x1FF), static_cast<unsigned long long>(id), whose, slot ? Rd<std::uint8_t>(slot, 0) : 0,
                Rd<std::uint8_t>(ref, 0x1A), Rd<std::uint8_t>(ref, 0x1B), Rd<std::uint8_t>(ref, 0x1C),
                Rd<std::uint8_t>(ref, 0x1D), Rd<std::uint8_t>(ref, 0x1E), Rd<std::uint8_t>(ref, 0x1F));
        }
    }
}

std::uint64_t __fastcall BuildDetour(void* a, std::uint32_t terminal, void* list, const std::uint8_t* opts,
                                     std::uint8_t a5, std::uint8_t a6) {
    // The terminal's own menu: what guests carry beside you counts with yours, or the order is handed in short of it and
    // everyone gets a C (2026-12-27 13:19:27: 1 of 2 pieces, the other on the guest's back).
    const bool shared = g_probe_thread.load(std::memory_order_relaxed) != GetCurrentThreadId() && list && list == MenuList() &&
                        floor::GuestsCarry();
    if (shared) game::SetSharedHandIn(GetCurrentThreadId());
    const std::uint64_t r = g_build(a, terminal, list, opts, a5, a6);
    if (shared) game::SetSharedHandIn(0);
    if (g_probe_thread.load(std::memory_order_relaxed) != GetCurrentThreadId() && list && list == MenuList()) {
        g_terminal = g_last_terminal = terminal, g_opened_ms = g_last_opened_ms = GetTickCount64();
        std::vector<HandedIn> here;
        HereRefs(list, &here);
        std::vector<std::uint64_t> offered;
        for (const HandedIn& h : here) offered.push_back(h.id);
        floor::NoteTerminalOpened(terminal, std::move(offered));
        if (g_menu_logs.fetch_add(1) < 40) LogList("you opened a terminal: its hand-in list (yours)", list);
    }
    return r;
}

bool CallBuild(std::uint32_t terminal, void* list) {
    static const std::uint8_t opts[8] = {0, 1, 0, 0, 0, 0, 0, 0};
    __try {
        g_build(nullptr, terminal, list, opts, 1, 1);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallClear(void* list) {
    __try {
        g_clear(list);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

using VoidFn = void(__fastcall*)(void*, void*);
using ShelveFn = void(__fastcall*)();
// The hand-in itself, 0x13C9950 (this = the menu's list; the game's menu calls it directly, not through the Put
// command's Do, which only we call): hooked, so your own hand-ins are noted. Its other arguments are passed through.
using PutFn = std::uint64_t(__fastcall*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                         std::uint64_t);
PutFn g_put = nullptr;
std::atomic<unsigned long> g_partner_put{0};  // our own Put call (a partner's hand-in): not noted as yours
std::mutex g_handed_mu;
std::vector<HandedIn> g_handed;  // under g_handed_mu

// The pieces a list hands in: in each entry that is complete or partial and not skipped, the refs marked here
// (+0x1A; the others are the order's pieces still out). Their link is +0x10.
void HereRefs(const void* list, std::vector<HandedIn>* out) {
    const auto n = Rd<std::int32_t>(list, 0);
    const char* entries = Rd<const char*>(list, 8);
    const auto terminal = Rd<std::uint32_t>(list, 0x30);
    for (int i = 0; entries && n > 0 && n <= 64 && i < n; ++i) {
        const char* e = entries + static_cast<std::size_t>(i) * 0xB8;
        // +0xA8 is NOT a skip flag here: it was 1 on exactly the entries the game handed in (tests 16:48 and 17:09).
        if (!(Rd<std::uint8_t>(e, 0xAD) || Rd<std::uint8_t>(e, 0xB1)) || Rd<std::uint8_t>(e, 0xB5) == 2) continue;
        const auto refs_n = Rd<std::int32_t>(e, 0x10);
        const char* refs = Rd<const char*>(e, 0x18);
        for (int r = 0; refs && r < refs_n && r < 64; ++r) {
            const char* ref = refs + static_cast<std::size_t>(r) * 0x28;
            if (!Rd<std::uint8_t>(ref, 0x1A)) continue;
            const auto link = Rd<std::uint64_t>(ref, 0x10);
            out->push_back({link & 0xE00FFFFFFFFFFFFFull, static_cast<std::uint16_t>((link >> 52) & 0x1FF),
                            Rd<std::uint64_t>(ref, 8), terminal});
        }
    }
}

std::uint64_t __fastcall PutDetour(std::uint64_t a, std::uint64_t b, std::uint64_t c, std::uint64_t d, std::uint64_t e,
                                   std::uint64_t f) {
    // It reads and resets +0x30 / +0x34 / +0x3F at entry: read before (for the trace's line too).
    const void* self = reinterpret_cast<const void*>(a);
    const auto f30 = Rd<std::uint32_t>(self, 0x30);
    const auto f34 = Rd<std::uint64_t>(self, 0x34);
    const auto f3f = Rd<std::uint8_t>(self, 0x3F);
    if (self && g_partner_put.load(std::memory_order_relaxed) != GetCurrentThreadId()) {
        std::vector<HandedIn> here;
        HereRefs(self, &here);
        if (here.empty()) LOG("[handin] the game hands in at terminal %u, but no piece in its list is marked here", f30);
        g_terminal = 0;  // a hand-in ends this menu visit: no partner check after it (it waited 60 s for nothing)
        if (!here.empty()) {
            LOG("[handin] you hand in %zu piece(s) at terminal %u", here.size(), here[0].terminal);
            std::lock_guard<std::mutex> l(g_handed_mu);
            for (const HandedIn& h : here)
                if (g_handed.size() < 256) g_handed.push_back(h);
        }
        std::vector<std::pair<std::uint64_t, std::uint64_t>> pieces;
        for (const HandedIn& h : here) floor::NoteHandedIn(h.id, h.terminal), pieces.push_back({h.id, h.handle});
        floor::OwnHandIn(pieces);
    }
    const std::uint64_t r = g_put(a, b, c, d, e, f);
    trace::NotePut(self, f30, f34, f3f, r);
    return r;
}

bool CallPutDo() {
    __try {
        g_partner_put = GetCurrentThreadId();
        reinterpret_cast<VoidFn>(game::Get().delivery_put_do)(nullptr, nullptr);
        g_partner_put = 0;
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // a fault inside the hand-in leaves the game half done: its crash handler
        return false;
    }
}
bool CallShelve() {
    __try {
        reinterpret_cast<ShelveFn>(game::Get().delivery_shelve)();
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// The busy rule of spec H0: the menu's own list in use, a menu or pause (bit 30), the result screen (bit 12), a
// cutscene or loading.
// Why a hand-in must wait now, or null (spec H0).
const char* BusyWhy(void* list) {
    const game::GameState st = game::ReadGameState();
    if (!list) return "no hand-in list";
    if (Rd<std::int32_t>(list, 0) != 0) return "a hand-in list is in use (a terminal menu)";
    if (st.loading) return "loading";
    if (st.cutscene) return "a cutscene";
    if (st.lo & (1ull << 30)) return "paused or a menu (game state bit 30; a window in the background pauses)";
    if (st.lo & (1ull << 12)) return "a result screen";
    return nullptr;
}
bool Busy(void* list) { return BusyWhy(list) != nullptr; }

bool EnoughStack() {
    ULONG_PTR lo = 0, hi = 0;
    GetCurrentThreadStackLimits(&lo, &hi);
    return reinterpret_cast<ULONG_PTR>(&lo) - lo >= 0x100000;  // the builder 0x50038 bytes, the hand-in 0x12378
}

// Builds `terminal`'s list with only the bodies' nodes as carriers (our own call: the detour leaves it alone).
bool BuildFromBodies(std::uint32_t terminal, void* list, void* vehicle = nullptr) {
    const unsigned long me = GetCurrentThreadId();
    g_probe_thread = me;
    game::SetPartnerHandIn(me, vehicle);
    const bool built = CallBuild(terminal, list);
    game::SetPartnerHandIn(0);
    g_probe_thread = 0;
    return built;
}

}  // namespace

void TakeHandedIn(std::vector<HandedIn>* out) {
    std::lock_guard<std::mutex> l(g_handed_mu);
    out->insert(out->end(), g_handed.begin(), g_handed.end());
    g_handed.clear();
}

std::uint32_t LastTerminal(std::uint64_t* opened_ms) {
    if (opened_ms) *opened_ms = g_last_opened_ms;
    return g_last_terminal;
}

bool HandInBusy() { return Busy(MenuList()); }
const char* HandInBusyWhy() { return BusyWhy(MenuList()); }

HandIn HandInFromBodies(std::uint32_t terminal, const std::vector<std::uint64_t>& ids, std::string* why,
                        std::vector<std::uint64_t>* handed, void* vehicle, bool exact) {
    void* list = MenuList();
    if (!g_build || !g_clear || !game::Get().delivery_put_do || !game::Get().delivery_shelve)
        return *why = "an address is missing", HandIn::refused;
    if (Busy(list)) return *why = "busy (a menu, pause, cutscene or loading)", HandIn::busy;
    if (!EnoughStack()) return *why = "not enough stack", HandIn::refused;
    if (!BuildFromBodies(terminal, list, vehicle)) {
        CallClear(list);
        return *why = "the builder faulted", HandIn::refused;
    }
    LogList("shared cargo: the hand-in list from the partners' bodies", list);
    // Check (spec H4): every piece the list would hand in (marked here, in a complete or partial entry) is one of ours.
    const auto n = Rd<std::int32_t>(list, 0);
    std::vector<HandedIn> here;
    HereRefs(list, &here);
    const int listed = static_cast<int>(here.size());
    int stranger = 0;
    for (const HandedIn& h : here)
        if (std::find(ids.begin(), ids.end(), h.id) == ids.end()) ++stranger;
    const int ready = listed;
    char b[160];
    const char* entries = Rd<const char*>(list, 8);
    for (int i = 0; vehicle && entries && i < n && i < 64; ++i)
        if (const char* e = entries + static_cast<std::size_t>(i) * 0xB8; !Rd<std::uint8_t>(e, 0xAD) && Rd<std::uint8_t>(e, 0xB1) && Rd<std::uint8_t>(e, 0xB5) != 2) {
            CallClear(list);
            return *why = "an order is not complete with what is here", HandIn::refused;
        }
    if (exact && (ids.size()!=here.size() || !std::all_of(ids.begin(),ids.end(),[&](auto id) {
        return std::count_if(here.begin(),here.end(),[&](const auto& h){return h.id==id;})==1;
    }))) {
        CallClear(list);
        return *why="waiting for the exact set of linked records", HandIn::busy;
    }
    if (n <= 0 || stranger || !ready) {
        CallClear(list);
        std::snprintf(b, sizeof(b), "not handed in: %d entr%s, %d piece(s) listed, %d not ours, %d complete or partial",
                      n, n == 1 ? "y" : "ies", listed, stranger, ready);
        return *why = b, HandIn::refused;
    }
    const bool put = CallPutDo();
    CallClear(list);
    const bool shelved = put && CallShelve();
    if (put && handed)
        for (const HandedIn& h : here) handed->push_back(h.id);
    std::snprintf(b, sizeof(b), "handed in: %d entr%s, %d piece(s); Put %s, delivered shelf %s", n, n == 1 ? "y" : "ies",
                  listed, put ? "ok" : "FAULTED", shelved ? "ok" : "not run");
    *why = b;
    return put ? HandIn::done : HandIn::refused;
}

void Install() {
    const game::Addresses& a = game::Get();
    // Your own hand-ins (shared order cargo, and the trace's line): the pieces the hand-in takes, read at its start.
    const bool put = a.delivery_put && hooks::Create("delivery_put", a.delivery_put, &PutDetour, &g_put);
    if (!put) LOG("[handin] the hand-in could not be hooked: shared order cargo cannot tell your hand-ins");
    if (!a.delivery_list_build || !a.delivery_list_clear || !a.delivery_menu_global || !a.baggage_manager) {
        LOG("[handin] an address is missing: no partner hand-in check");
        return;
    }
    g_clear = reinterpret_cast<ClearFn>(a.delivery_list_clear);
    const bool ok = hooks::Create("delivery_list_build", a.delivery_list_build, &BuildDetour, &g_build);
    LOG("[handin] %s", ok ? "partner hand-in check on (log only): open and close a terminal's menu with a partner "
                            "carrying order cargo beside you"
                          : "hook failed: no partner hand-in check");
}

void Tick(std::uint64_t now) {
    if (!g_terminal || !g_build || !g_clear) return;
    if (now - g_opened_ms > 60000) {
        LOG("[handin] the terminal's menu was not closed within 60 s: no check");
        g_terminal = 0;
        return;
    }
    // Busy (deliver-together-spec H0): the menu's own list still filled, a menu / pause (state bit 30), the result
    // screen (bit 12), a cutscene or loading.
    void* list = MenuList();
    if (Busy(list) || now - g_opened_ms < 1000) return;
    const std::uint32_t terminal = g_terminal;
    g_terminal = 0;
    if (++g_probes > 20) return;
    if (!EnoughStack()) {
        LOG("[handin] not enough stack here: no check");
        return;
    }
    if (!BuildFromBodies(terminal, list)) {
        LOG("[handin] terminal %u: the builder FAULTED with only the partners' bodies as carriers", terminal);
        CallClear(list);
        return;
    }
    LogList("partner check: the same terminal's hand-in list with only the partners' bodies as carriers", list);
    const bool cleared = CallClear(list);
    LOG("[handin] partner check: list %s (nothing handed in), %d entr%s left", cleared ? "cleared" : "clear FAULTED",
        Rd<std::int32_t>(list, 0), Rd<std::int32_t>(list, 0) == 1 ? "y" : "ies");
}

}  // namespace ds2coop::handinprobe
