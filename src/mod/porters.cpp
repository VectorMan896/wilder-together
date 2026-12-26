#include "mod/porters.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"

namespace ds2coop::porters {

namespace {

// DSBaggageMarker (docs/re/cargo-labels.md): +0x20 the record id, +0x28 the marker category (4 = cargo), +0x30 bit 0
// active, +0x4E bit 8 (the owner-row check refuses those; kept).
constexpr std::size_t kMarkerId = 0x20, kMarkerCategory = 0x28, kMarkerActive = 0x30, kMarkerFlags = 0x4E;
constexpr std::uint8_t kCargoMarker = 4;
// DSNetUserManager: 0x4000 + 0x800 entries (0x60 bytes each, 0x68 in 1.10.89), then 8 bytes and its lock (a
// CRITICAL_SECTION). An entry: +0 its
// handle, +8 the account id, +0x10 its reference count, +0x14 the name lookup's state (3: done, set here), +0x28 the
// name. A handle with bit 30 is in the second block.
constexpr std::size_t kUserEntries = 0x4800, kUserRefs = 0x10, kUserState = 0x14, kUserName = 0x28;
constexpr std::uint8_t kNameDone = 3;
constexpr int kMaxLabels = 64;
constexpr unsigned kMaxLogged = 24;

std::size_t UserStride() {
    static const std::size_t stride = game::GameBuild() == game::Build::v1_0_48 ? 0x60 : 0x68;
    return stride;
}

using RowFn = bool(__fastcall*)(void*, void*);
using HandleFn = void(__fastcall*)(void*, int*);
using FindOrAddFn = void*(__fastcall*)(void*, void**, bool*);
using HandleRefFn = void(__fastcall*)(int*);
using FromCharsFn = void*(__fastcall*)(void**, const char*, int);
using AssignFn = void*(__fastcall*)(void*, void**);
using ReleaseFn = void(__fastcall*)(void**);

RowFn g_row = nullptr;
HandleFn g_handle = nullptr;

// The marker whose owner row this thread just forced, and whose piece it is: the label asks 0xC03B00 for that same
// marker right after 0x163B1F0 (both calls in its update 0x1648620).
thread_local void* t_marker = nullptr;
thread_local int t_owner = -1, t_handle = 0;
thread_local std::uint64_t t_record = 0;
thread_local std::string t_name;
thread_local void* t_manager = nullptr;

struct Player {
    int handle = 0;    // the mod's DSNetUserManager entry for this player (one reference held for the game run)
    std::string name;  // the name it carries now
};
SRWLOCK g_lock = SRWLOCK_INIT;  // g_players
Player g_players[kMaxLabels];
std::map<std::string, int> g_named;
void* g_manager = nullptr;
std::atomic<unsigned> g_logged{0};
std::atomic<bool> g_faulted{false};

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

bool Eligible(const void* marker) {
    return marker && (Rd<std::uint8_t>(marker, kMarkerActive) & 1) &&
           Rd<std::uint8_t>(marker, kMarkerCategory) == kCargoMarker &&
           !(Rd<std::uint16_t>(marker, kMarkerFlags) & 0x100);
}

char* EntryOf(char* mgr, int handle) {
    if (handle >= 0 || !mgr) return nullptr;
    const std::size_t index = (handle & (1 << 30)) ? std::size_t(handle & 0x7FF) + 0x4000 : std::size_t(handle & 0x3FFF);
    char* e = mgr + index * UserStride();
    return *reinterpret_cast<int*>(e) == handle ? e : nullptr;
}

std::atomic<bool> g_on{false};

// Under the manager's lock: find or make the entry for `account`, take one reference. Its handle, 0 on failure.
int AddEntryLocked(char* mgr, const char* account, bool* added) {
    const auto& a = game::Get();
    void* id = nullptr;
    reinterpret_cast<FromCharsFn>(a.string_from_chars)(&id, account, static_cast<int>(std::strlen(account)));
    char* e = static_cast<char*>(reinterpret_cast<FindOrAddFn>(a.net_user_find_or_add)(mgr, &id, added));
    reinterpret_cast<ReleaseFn>(a.string_release)(&id);
    if (!e) return 0;
    ++*reinterpret_cast<int*>(e + kUserRefs);
    return *reinterpret_cast<int*>(e);
}

// Under the manager's lock: the entry's name, marked as looked up (the game then never asks a server for it).
bool SetNameLocked(char* mgr, int handle, const char* name) {
    const auto& a = game::Get();
    char* e = EntryOf(mgr, handle);
    if (!e) return false;
    void* s = nullptr;
    reinterpret_cast<FromCharsFn>(a.string_from_chars)(&s, name, static_cast<int>(std::strlen(name)));
    reinterpret_cast<AssignFn>(a.string_assign)(e + kUserName, &s);
    reinterpret_cast<ReleaseFn>(a.string_release)(&s);
    e[kUserState] = static_cast<char>(kNameDone);
    return true;
}

// A separate immutable entry for each displayed name. A new guest in the
// same slot cannot rename an old parcel. Never hold the cache lock while
// waiting on the game's user manager.
int EnsureEntry(char* mgr, const char* account, const char* name) {
    if (!mgr) return 0;
    __try {
        auto* cs = reinterpret_cast<CRITICAL_SECTION*>(mgr + kUserEntries * UserStride() + 8);
        EnterCriticalSection(cs);
        __try {
            bool added = false;
            const int handle = AddEntryLocked(mgr, account, &added);
            return handle && SetNameLocked(mgr, handle, name) ? handle : 0;
        } __finally {
            LeaveCriticalSection(cs);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        return 0;
    }
}

int HandleOf(char* mgr, const std::string& name) {
    if (!mgr || name.empty() || g_faulted) return 0;
    const std::string text = "Dropped by " + name;
    AcquireSRWLockExclusive(&g_lock);
    if (mgr != g_manager) {
        for (auto& p : g_players) p = {};
        g_manager = mgr;
    }
    int i = kMaxLabels;
    for (int j = 0; j < kMaxLabels; ++j) {
        if (i == kMaxLabels && g_players[j].name.empty()) i = j;
        if (g_players[j].name == text) {
            const int h = g_players[j].handle;
            ReleaseSRWLockExclusive(&g_lock);
            return h;
        }
    }
    if (i == kMaxLabels) {
        ReleaseSRWLockExclusive(&g_lock);
        return 0;
    }
    g_players[i].name = text;
    ReleaseSRWLockExclusive(&g_lock);
    char account[48];
    std::snprintf(account, sizeof(account), "identity_ds2coop_drop_%d", i);
    int h = EnsureEntry(mgr, account, text.c_str());
    AcquireSRWLockExclusive(&g_lock);
    if (g_manager == mgr) {
        g_players[i].handle = h;
        if (!h) g_players[i].name.clear();
    } else h = 0;
    ReleaseSRWLockExclusive(&g_lock);
    return h;
}

// *out = handle, the game's way (0xC4E4E0): let go of the old one, hold the new one.
void AssignHandle(int* out, int handle) {
    const auto& a = game::Get();
    __try {
        if (*out == handle) return;
        reinterpret_cast<HandleRefFn>(a.net_user_release)(out);
        *out = handle;
        reinterpret_cast<HandleRefFn>(a.net_user_add_ref)(out);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
    }
}

// 0x163B1F0 (?, marker): whether the cargo label shows its owner row. Yes for another player's piece, once that
// player's entry exists (without it the label would fall back to the local player's name).
// Probe (2026-12-12 test: no "[porters] player N's name" line on either PC, so no label ever got a name): the first
// markers this check sees, with what the floor says of their record, and a count every 30 s.
std::atomic<unsigned> g_row_calls{0}, g_row_logged{0}, g_row_owned{0};
std::atomic<unsigned long long> g_row_summary_ms{0};
void ProbeRow(const void* marker, bool shown) {
    const unsigned n = ++g_row_calls;
    const std::uint64_t id = Rd<std::uint64_t>(marker, kMarkerId);
    const int owner = floor::OwnerOf(id);
    if (owner >= 0) ++g_row_owned;
    if (g_row_logged.load() < 16 && (owner >= 0 || n <= 4) && g_row_logged.fetch_add(1) < 16)
        LOG("[porters] probe: owner-row check for marker %p: record %016llX, category %u, active %u, flags %04X, game's "
            "answer %d; the floor's owner of it: %d (you are player %d)", marker, static_cast<unsigned long long>(id),
            Rd<std::uint8_t>(marker, kMarkerCategory), Rd<std::uint8_t>(marker, kMarkerActive) & 1,
            Rd<std::uint16_t>(marker, kMarkerFlags), shown ? 1 : 0, owner, session::MyPlayer());
    const unsigned long long now = GetTickCount64();
    unsigned long long last = g_row_summary_ms.load();
    if (now - last >= 30000 && g_row_summary_ms.compare_exchange_strong(last, now))
        LOG("[porters] probe: %u owner-row checks so far, %u of them for a piece the floor knows an owner of",
            g_row_calls.load(), g_row_owned.load());
}

bool __fastcall RowDetour(void* a, void* marker) {
    const bool shown = g_row(a, marker);
    t_marker = nullptr;
    ProbeRow(marker, shown);
    if (shown || g_faulted || !Eligible(marker)) return shown;
    t_record = Rd<std::uint64_t>(marker, kMarkerId);
    const int owner = floor::OwnerOf(t_record, &t_name);
    if (owner < 0) return false;
    auto* mgr = Rd<char*>(game::Get().net_user_manager, 0);
    const int handle = HandleOf(mgr, t_name);
    t_manager = mgr;
    if (!handle) return false;
    t_marker = marker;
    t_owner = owner;
    t_handle = handle;
    return true;
}

// 0xC03B00 (marker, int* handle): the owner's user handle for the label. The game's answer first (it lets go of the
// old handle), then, for the marker whose row was just forced, that player's entry.
void __fastcall HandleDetour(void* marker, int* out) {
    g_handle(marker, out);
    const bool matched = out && t_marker && t_marker == marker;
    t_marker = nullptr;
    std::string current;
    if (!matched || Rd<void*>(game::Get().net_user_manager, 0) != t_manager || !Eligible(marker) || Rd<std::uint64_t>(marker, kMarkerId) != t_record ||
        floor::OwnerOf(t_record, &current) != t_owner || current != t_name || g_faulted) return;
    AssignHandle(out, t_handle);
    if (!g_faulted && g_logged.fetch_add(1) < kMaxLogged)
        LOG("[porters] Dropped by row assigned record %016llX slot %d",
            static_cast<unsigned long long>(t_record), t_owner);
}

bool HaveEntries() {
    const auto& a = game::Get();
    return a.net_user_manager && a.net_user_find_or_add && a.net_user_add_ref && a.net_user_release && a.string_from_chars &&
           a.string_assign && a.string_release;
}

}  // namespace

bool SetOwner(int* handle, const std::string& name) {
    if (g_faulted || !handle || name.empty() || !HaveEntries()) return false;
    AcquireSRWLockExclusive(&g_lock);
    int& mine = g_named[name];
    if (!mine) {
        std::uint32_t h = 2166136261u;  // an account of its own for each name (FNV-1a)
        for (unsigned char c : name) h = (h ^ c) * 16777619u;
        char account[40];
        std::snprintf(account, sizeof(account), "identity_ds2coop_s%08X", h);
        mine = EnsureEntry(Rd<char*>(game::Get().net_user_manager, 0), account, name.c_str());
        LOG("[porters] owner \"%s\" of structures: handle %08X", name.c_str(), static_cast<unsigned>(mine));
    }
    const int to = mine;
    ReleaseSRWLockExclusive(&g_lock);
    int now = 0;
    if (!to || !game::ReadMemory(handle, &now, 4) || now == to) return false;
    AssignHandle(handle, to);
    return !g_faulted;
}

bool On() { return g_on; }

void Install(bool on) {
    g_on = on;
    if (!on) {
        LOG("[porters] off (porter_names=0): cargo labels show no co-op names");
        return;
    }
    const auto& a = game::Get();
    if (!HaveEntries() || !a.label_owner_row || !a.label_owner_handle) {
        LOG("[porters] an address is missing: cargo labels show no co-op names");
        return;
    }
    // The handle hook first: the row is forced only when the handle hook is in to answer for it.
    const bool handle = hooks::Create("label_owner_handle", a.label_owner_handle, &HandleDetour, &g_handle);
    const bool row = handle && hooks::Create("label_owner_row", a.label_owner_row, &RowDetour, &g_row);
    LOG("[porters] %s", row && handle ? "on: a piece another player put down shows their name on its label"
                                      : "a hook failed: cargo labels show no co-op names");
}

}  // namespace ds2coop::porters
