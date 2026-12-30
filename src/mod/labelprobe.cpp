#include "mod/labelprobe.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::labelprobe {

namespace {

// Cargo record layout (floor.cpp, docs/re/floor-cargo-spec.md): id, order handle, item, state, slot, flags.
constexpr std::size_t kId = 0x18, kOrder = 0x28, kItem = 0x38, kState = 0x83, kSlot = 0x98, kFlags = 0xE8,
                      kFlags2 = 0xEC, kItemName = 0x44;
constexpr unsigned kMaxLookups = 200, kMaxRecords = 120, kMaxDetail = 80, kMaxMenu = 30, kMaxHolo = 60;
constexpr std::uint32_t kDisplayCopy = 1u << 1, kOrderCargo = 1u << 17;  // B+0xE8

// Generic pass-through: every target takes at most 4 integer or pointer arguments (read from their prologues and
// call sites), so forwarding rcx, rdx, r8 and r9 keeps them intact; the result (rax) is returned unchanged.
using Fn4 = void*(__fastcall*)(void*, void*, void*, void*);
Fn4 g_lookup = nullptr, g_porters = nullptr, g_detail = nullptr, g_menu = nullptr, g_holo = nullptr;

SRWLOCK g_lock = SRWLOCK_INIT;
std::unordered_set<std::uint64_t> g_seen;               // (site, key) pairs logged once each, under g_lock
std::unordered_map<std::uintptr_t, unsigned> g_callers;  // user-name lookups per caller, under g_lock
std::atomic<unsigned> g_n_lookup{0}, g_n_rec{0}, g_n_detail{0}, g_n_menu{0}, g_n_holo{0}, g_n_shown{0};
std::atomic<unsigned long long> g_summary_ms{0}, g_holo_ms{0};

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// "DS2.exe+0x1681D21", or the absolute address outside the exe.
std::string Where(const void* at) {
    static const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto a = reinterpret_cast<std::uintptr_t>(at);
    char b[48];
    if (a >= base && a - base < 0x10000000) std::snprintf(b, sizeof(b), "DS2.exe+0x%llX", static_cast<unsigned long long>(a - base));
    else std::snprintf(b, sizeof(b), "%p", at);
    return b;
}

bool FirstTime(std::uint64_t key) {
    AcquireSRWLockExclusive(&g_lock);
    const bool first = g_seen.size() < 4000 && g_seen.insert(key).second;
    ReleaseSRWLockExclusive(&g_lock);
    return first;
}

// One line of facts about a cargo record (reads only; guarded).
std::string RecordText(const void* b) {
    if (!b) return "record (null)";
    const void* item = Rd<const void*>(b, kItem);
    char s[256];
    std::snprintf(s, sizeof(s),
                  "record %p id %016llX name %08X order %016llX state %u slot %p flags E8 %08X (bit 17 porter names %s, "
                  "bits 5+12 lost cargo %s) EC %08X",
                  b, static_cast<unsigned long long>(Rd<std::uint64_t>(b, kId)), item ? Rd<std::uint32_t>(item, kItemName) : 0,
                  static_cast<unsigned long long>(Rd<std::uint64_t>(b, kOrder)), Rd<std::uint8_t>(b, kState),
                  Rd<void*>(b, kSlot), Rd<std::uint32_t>(b, kFlags), (Rd<std::uint32_t>(b, kFlags) >> 17) & 1 ? "on" : "off",
                  (Rd<std::uint32_t>(b, kFlags) & 0x1020) == 0x1020 ? "yes" : "no", Rd<std::uint32_t>(b, kFlags2));
    return s;
}

// 0x1467950 (table, const u32* user id): every UI that shows a player name asks the user-name table for it.
void* __fastcall LookupDetour(void* table, void* id, void* a3, void* a4) {
    void* caller = _ReturnAddress();
    void* r = g_lookup(table, id, a3, a4);
    const std::uint32_t uid = Rd<std::uint32_t>(id, 0);
    const auto site = reinterpret_cast<std::uintptr_t>(caller);
    AcquireSRWLockExclusive(&g_lock);
    const unsigned calls = ++g_callers[site];
    ReleaseSRWLockExclusive(&g_lock);
    if (FirstTime((std::uint64_t{1} << 60) ^ (std::uint64_t{site} << 20) ^ uid) && g_n_lookup.fetch_add(1) < kMaxLookups)
        LOG("[label] user-name lookup: user id %08X from %s (call %u from there), thread %lu", uid, Where(caller).c_str(),
            calls, GetCurrentThreadId());
    const unsigned long long now = GetTickCount64();
    unsigned long long last = g_summary_ms.load();
    if (now - last >= 60000 && g_summary_ms.compare_exchange_strong(last, now)) {
        std::string list;
        AcquireSRWLockExclusive(&g_lock);
        for (const auto& [at, n] : g_callers) list += " " + Where(reinterpret_cast<void*>(at)) + " x" + std::to_string(n);
        ReleaseSRWLockExclusive(&g_lock);
        LOG("[label] user-name lookups so far, by caller:%s", list.c_str());
    }
    return r;
}

// 0x1473960 (record B, out, out): the porter names of a cargo record (from its order: docs/re/cargo-menu.md).
void* __fastcall PortersDetour(void* b, void* out1, void* out2, void* a4) {
    void* caller = _ReturnAddress();
    void* r = g_porters(b, out1, out2, a4);
    const std::uint64_t id = Rd<std::uint64_t>(b, kId);
    if (FirstTime((std::uint64_t{2} << 60) ^ id) && g_n_rec.fetch_add(1) < kMaxRecords)
        LOG("[label] cargo porter names asked for %s, from %s", RecordText(b).c_str(), Where(caller).c_str());
    return r;
}

// Where the host's lost parcel goes, on a guest's copy. The panels ask the order for it, and a lost order's number is per save, so there is
// none here. For the length of one panel call this thread finds a stand-in under the host's number: a lost cargo order of the
// game's own class with nothing in it but that number and the station (docs/re/cargo-menu.md). It is in no list and no save.
struct StandIn {
    std::uint64_t handle = 0;  // 0: none now
    alignas(16) char order[0x100] = {};
    alignas(16) char resource[0x120] = {};
};
thread_local StandIn t_stand_in;
constexpr std::uint64_t kHandleMask = 0xE00FFFFFFFFFFFFFull;
Fn4 g_by_handle = nullptr;

void* __fastcall ByHandleDetour(void* missions, void* handle, void* a3, void* a4) {
    const StandIn& s = t_stand_in;
    if (s.handle && (reinterpret_cast<std::uint64_t>(handle) & kHandleMask) == s.handle) return const_cast<char*>(s.order);
    return g_by_handle(missions, handle, a3, a4);
}

bool Stand(const floor::LostOrder& lost) {
    static void* const s_vtable = [] {
        const char* fn = static_cast<const char*>(game::Get().lost_order_dtor);
        void* vt = fn ? const_cast<char*>(fn) + 0xD + Rd<std::int32_t>(fn, 9) : nullptr;
        const void* const* probe = &vt;  // an object is a pointer to its vtable
        const bool ok = vt && game::IsKindOf(probe, ".?AVDSOfflineLostMissionResource@@");
        LOG("[label] the lost cargo order's class: %s", ok ? "found" : "NOT found, no destination on the host's lost cargo");
        return ok ? vt : nullptr;
    }();
    if (!g_by_handle || !s_vtable) return false;
    StandIn& s = t_stand_in;
    const auto put = [](char* at, auto v) { std::memcpy(at, &v, sizeof(v)); };
    std::memset(s.order, 0, sizeof(s.order)), std::memset(s.resource, 0, sizeof(s.resource));
    put(s.resource, s_vtable), put(s.resource + 8, 0x10000), put(s.resource + 0x30, lost.handle), put(s.resource + 0x7C, lost.dest);
    put(s.order + 0x10, static_cast<void*>(s.resource)), put(s.order + 0x28, lost.handle);
    s.handle = lost.handle;
    return true;
}

// A guest's copy of the host's order piece shows its order's data in the cargo menu ("no data", test 2026-12-23): both
// panel builders show the client and the destination only with B+0xE8 bit 17, which the copy lacks, and find them
// through the order link, which it has only while carried. Both are set for the length of one call, and only on the
// menu's own display copy (bit 1): the real record, the saves and your orders never see them. An order your game does
// not hold gives empty texts, which the panel takes for nothing to show (docs/re/cargo-menu.md).
class ShownAsOrderCargo {
public:
    explicit ShownAsOrderCargo(const void* record) {
        const auto flags = Rd<std::uint32_t>(record, kFlags);
        if (!(flags & kDisplayCopy) || (flags & kOrderCargo)) return;
        const std::uint64_t id = Rd<std::uint64_t>(record, kId);
        std::uint64_t link = floor::OrderLinkOf(id);
        if (const auto lost = link ? floor::LostOrder{} : floor::LostOrderOf(id); lost.dest) {
            // A living animal's panel takes the receiver's name from the order unchecked (0x154CCEC): left as it was.
            if (Rd<std::uint8_t>(Rd<const void*>(record, kItem), 0x49) == 5 || !Stand(lost)) return;
            link = lost.handle;
            if (FirstTime((std::uint64_t{5} << 60) ^ id))
                LOG("[label] your copy %llX of the host's lost cargo: the menu shows station %X as its destination",
                    static_cast<unsigned long long>(id), lost.dest);
        }
        if (!link) return;
        b_ = static_cast<char*>(const_cast<void*>(record));
        auto& order = *reinterpret_cast<std::uint64_t*>(b_ + kOrder);
        if (order == 0) order = link, linked_ = true;
        *reinterpret_cast<std::uint32_t*>(b_ + kFlags) |= kOrderCargo;
        if (FirstTime((std::uint64_t{4} << 60) ^ id) && g_n_shown.fetch_add(1) < kMaxDetail)
            LOG("[label] your copy %llX of the host's order cargo: the menu shows order %016llX's data%s",
                static_cast<unsigned long long>(id), static_cast<unsigned long long>(link),
                linked_ ? " (not linked just now)" : "");
    }
    ~ShownAsOrderCargo() {
        t_stand_in.handle = 0;
        if (!b_) return;
        *reinterpret_cast<std::uint32_t*>(b_ + kFlags) &= ~kOrderCargo;
        if (linked_) *reinterpret_cast<std::uint64_t*>(b_ + kOrder) = 0;
    }
    ShownAsOrderCargo(const ShownAsOrderCargo&) = delete;
    ShownAsOrderCargo& operator=(const ShownAsOrderCargo&) = delete;

private:
    char* b_ = nullptr;
    bool linked_ = false;
};

// 0x154C8C0 (controller): the cargo detail panel; the selected row is [ctrl+0xE0]: index +0xC1C, rows +0x50 (count
// +0x48); a row of kind 3 (+0x30) holds a record at +0x10.
void* __fastcall DetailDetour(void* ctrl, void* a2, void* a3, void* a4) {
    const char* list = Rd<const char*>(ctrl, 0xE0);
    const int idx = Rd<int>(list, 0xC1C), count = Rd<int>(list, 0x48);
    const char* row = idx >= 0 && idx < count ? Rd<const char*>(Rd<const char*>(list, 0x50), std::size_t(idx) * 8) : nullptr;
    const int kind = row ? Rd<std::uint8_t>(row, 0x30) : -1;
    const void* b = kind == 3 ? Rd<const void*>(row, 0x10) : nullptr;
    void* r;
    {
        const ShownAsOrderCargo shown(b);
        r = g_detail(ctrl, a2, a3, a4);
    }
    const std::uint64_t key = (std::uint64_t{3} << 60) ^ (b ? Rd<std::uint64_t>(b, kId) : std::uint64_t(kind & 0xFF));
    if (FirstTime(key) && g_n_detail.fetch_add(1) < kMaxDetail)
        LOG("[label] cargo detail panel: row %d of %d, kind %d%s%s", idx, count, kind, b ? ", " : "",
            b ? RecordText(b).c_str() : "");
    return r;
}

// 0x155BF20 (this, data node, record B, r9): the menu's other cargo text builder (the second caller of 0x1473960).
void* __fastcall MenuDetour(void* self, void* node, void* a3, void* a4) {
    void* caller = _ReturnAddress();
    void* r;
    {
        const ShownAsOrderCargo shown(a3);
        r = g_menu(self, node, a3, a4);
    }
    if (g_n_menu.fetch_add(1) < kMaxMenu) {
        const void* inner = Rd<const void*>(a3, 0x38);
        LOG("[label] menu cargo text: this %s, node %s, arg3 %s (+0x38 %s), from %s", game::ClassName(self),
            game::ClassName(node), game::ClassName(a3), inner ? game::ClassName(inner) : "-", Where(caller).c_str());
    }
    return r;
}

// 0x156B980 (record B): its logo in the cargo lists. The game takes it from the kind of the order B+0x28 names; a guest's copy of
// the host's cargo has none there and got the plain one (the owner, 2026-12-28). Asked with the host's order instead.
using IconFn = void*(__fastcall*)(std::uint8_t kind);
IconFn g_icon_of_kind = nullptr;
Fn4 g_icon = nullptr;
void* __fastcall IconDetour(void* b, void* a2, void* a3, void* a4) {
    if (b && !Rd<std::uint64_t>(b, kOrder) && Rd<std::uint8_t>(Rd<const void*>(b, kItem), 0x48) != 1) {
        const std::uint64_t id = Rd<std::uint64_t>(b, kId);
        std::uint64_t link = floor::OrderLinkOf(id);
        if (!link) link = floor::LostOrderOf(id).handle;
        const std::uint8_t kind = OrderIconKind(link);
        if (void* icon = kind ? g_icon_of_kind(kind) : nullptr) {
            if (FirstTime((std::uint64_t{6} << 60) ^ id) && g_n_shown.fetch_add(1) < kMaxDetail)
                LOG("[label] your copy %llX of the host's cargo: the lists show the logo of order %016llX (kind %u)",
                    static_cast<unsigned long long>(id), static_cast<unsigned long long>(link), kind);
            return icon;
        }
    }
    return g_icon(b, a2, a3, a4);
}

// DSUIHoloName3DHUDLogic, vtable slot 10 (0x1681610): the floating holo names. Its logic resource ([this+8]) has
// parts (+0x88 count, +0x90 array); each part's +0x20 is what it is attached to.
void* __fastcall HoloDetour(void* self, void* a2, void* a3, void* a4) {
    void* r = g_holo(self, a2, a3, a4);
    const unsigned long long now = GetTickCount64();
    unsigned long long last = g_holo_ms.load();
    if (now - last < 5000 || !g_holo_ms.compare_exchange_strong(last, now)) return r;
    if (g_n_holo.fetch_add(1) >= kMaxHolo) return r;
    const char* res = Rd<const char*>(self, 8);
    const int parts = Rd<int>(res, 0x88);
    const char* arr = Rd<const char*>(res, 0x90);
    std::string list;
    for (int i = 0; arr && i < parts && i < 6; ++i) {
        const void* part = Rd<const void*>(arr, std::size_t(i) * 8);
        const void* on = Rd<const void*>(part, 0x20);
        char one[160];
        std::snprintf(one, sizeof(one), " [%d %s on %s]", i, part ? game::ClassName(part) : "-",
                      on ? game::ClassName(on) : "-");
        list += one;
    }
    LOG("[label] holo names update: logic %s, resource %s, %d part(s):%s; thread %lu", game::ClassName(self),
        res ? game::ClassName(res) : "-", parts, list.c_str(), GetCurrentThreadId());
    return r;
}

}  // namespace

void Install(bool on) {
    const auto& a = game::Get();
    int n = 0;
    auto hook = [&](const char* name, void* target, Fn4 detour, Fn4* orig) {
        if (!target) {
            LOG("[label] %s not found: not probed", name);
            return;
        }
        if (hooks::Create(name, target, detour, orig)) ++n;
    };
    if (a.lost_order_dtor) hook("mission_by_handle", a.mission_by_handle, &ByHandleDetour, &g_by_handle);
    hook("label_cargo_detail", a.label_cargo_detail, &DetailDetour, &g_detail);
    hook("label_menu_text", a.label_menu_text, &MenuDetour, &g_menu);
    // Its last call, "jmp the logo of a kind", at +0xE9.
    if (const char* at = static_cast<const char*>(a.cargo_icon); at && Rd<std::uint8_t>(at, 0xE9) == 0xE9) {
        g_icon_of_kind = reinterpret_cast<IconFn>(const_cast<char*>(at) + 0xEE + Rd<std::int32_t>(at, 0xEA));
        hook("cargo_icon", a.cargo_icon, &IconDetour, &g_icon);
    }
    if (!on) {
        LOG("[label] label_probe=0: the label probe is off (%d of 4 hooks stay on: the host's order cargo in the menu)", n);
        return;
    }
    hook("label_username_lookup", a.label_username_lookup, &LookupDetour, &g_lookup);
    hook("label_cargo_porters", a.label_cargo_porters, &PortersDetour, &g_porters);
    hook("label_holo_names", a.label_holo_names, &HoloDetour, &g_holo);
    LOG("[label] label probe on: %d of 7 hooks (who shows player names, and what a cargo record carries)", n);
}

}  // namespace ds2coop::labelprobe
