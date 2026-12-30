// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the game functions for a save kept in memory and their order (native/mod/transfer.cpp). Details: THIRD-PARTY-NOTICES.txt.
#include "mod/worldslot.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <utility>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/saves.hpp"
#include "mod/session.hpp"
#include "net/worldcopy.hpp"

namespace ds2coop::worldslot {
namespace {

using game::Get;

constexpr std::int8_t kMemory = -2;
constexpr std::uint8_t kCheckpoint = 8, kContinue = 2;
constexpr std::size_t kSaves = 0x298;  // in the GameModule: its SaveGameSystem
constexpr std::size_t kCount = 0xA8, kEntries = 0xB0, kJobs = 0xC0, kFileSlot = 0xD0, kBuffer = 0xD8, kResult = 0x193;
constexpr std::size_t kState = 0x10, kSlot = 0x19;     // of an entry; state 5 to 0x13: a load
constexpr std::size_t kLastSave = 0x220, kWaits = 0x130;  // in the coordinator: type u8 and slot i8; a save that waits for its turn
// EDSUnsaveReason: BTs, a fall, water, a boss, a vehicle and the like. The rest are places where a save is only not allowed.
constexpr std::uint64_t Bits(std::initializer_list<int> list) {
    std::uint64_t m = 0;
    for (const int b : list) m |= 1ull << b;
    return m;
}
constexpr std::uint64_t kBadMoment = Bits({1, 5, 6, 7, 8, 16, 17, 18, 19, 20, 22, 25, 27, 28, 29, 31, 33, 36, 37, 38, 41});

using LoadFn = std::uint64_t(__fastcall*)(char*, std::uint32_t, std::uint8_t, std::int8_t, std::uint8_t, std::uint8_t, std::uint8_t,
                                          std::uint32_t);
using SaveFn = std::uint64_t(__fastcall*)(char*, std::uint8_t, std::int8_t, std::uint32_t, char, void*, std::uint64_t*, void*, char, void*);
using ExistsFn = std::uint8_t(__fastcall*)(void*, std::uint8_t, std::uint8_t, std::int8_t, std::uint8_t);
LoadFn g_load = nullptr;
SaveFn g_save = nullptr;
ExistsFn g_exists = nullptr;
bool g_works = false;

std::uint32_t g_saves = 0, g_reloads = 0;
bool g_ours = false;       // the save being started is a copy for a guest
std::atomic<bool> g_copying{false};
bool g_keep = false;       // KeepInMemory
bool g_refuse = false;     // RefuseMemory
std::shared_ptr<const Save> g_wanted, g_pour;  // Load's, until its load begins; then until the game takes it
Loads g_loads;
Save g_own;                // RememberOwn
struct Copy {
    bool on = false, spoiled = false;  // spoiled: the game saved or loaded meanwhile
    std::uint8_t last[2] = {};
    std::uint64_t since = 0;
    Save before;
} g_copy;

template <class T>
T Rd(const void* at, std::size_t off = 0) {
    T v{};
    if (at) game::ReadMemory(static_cast<const char*>(at) + off, &v, sizeof(v));
    return v;
}

char* Sgs() {
    char* gm = Rd<char*>(Get().game_module_global);
    return gm ? gm + kSaves : nullptr;
}
std::uint8_t* Buffer() { return Rd<std::uint8_t*>(Sgs(), kBuffer); }
char* Coordinator() { return Rd<char*>(Get().save_coordinator_global); }

const char* LoadEntry() {
    const char* sgs = Sgs();
    const char* const* all = Rd<const char* const*>(sgs, kEntries);
    for (std::uint32_t i = 0, n = std::min(Rd<std::uint32_t>(sgs, kCount), 64u); all && i < n; ++i)
        if (const char* e = Rd<const char*>(all + i))
            if (const auto state = Rd<std::int32_t>(e, kState); state >= 5 && state < 0x14) return e;
    return nullptr;
}

bool Holds(Save* out) {  // what stands in the buffer now, as it is
    const std::uint8_t* b = Buffer();
    if (!b) return false;
    out->resize(net::kSaveMax);
    return game::ReadMemory(b, out->data(), out->size()) || (out->clear(), false);
}

// A load takes what is in the buffer when its turn comes. Before that a save may still be on its way from the same buffer to its file.
void Pour() {
    if (!g_pour) return;
    const char* sgs = Sgs();
    const char* load = LoadEntry();
    if (load && (Rd<const char*>(Rd<void*>(sgs, kEntries)) != load || Rd<void*>(sgs, kFileSlot) || Rd<std::uint32_t>(sgs, kJobs))) return;
    std::uint8_t* to = Buffer();
    static const std::uint8_t kEnd[net::kSaveHead] = {};
    const bool in = load && to && Rd<std::int32_t>(load, kState) == 5 && game::WriteMemory(to, g_pour->data(), g_pour->size()) &&
                    game::WriteMemory(to + g_pour->size(), kEnd, std::min(sizeof(kEnd), net::kSaveMax - g_pour->size()));
    LOG("[visit] the world to load is %s", in ? "in the game's memory" : "NOT in the game's memory: the load went on without it");
    g_loads.failed |= !in;
    g_pour.reset();
}

std::uint64_t __fastcall LoadDetour(char* sgs, std::uint32_t mask, std::uint8_t type, std::int8_t slot, std::uint8_t reason,
                                    std::uint8_t sub, std::uint8_t one, std::uint32_t last) {
    const bool ours = g_wanted && slot == kMemory;
    if (g_refuse && slot == kMemory && !ours) {
        LOG("[visit] load of the last save (type %u, reason %u, %u): the host's world as it is now is asked for instead", type, reason, sub);
        g_loads.again = true;
        return 0;
    }
    const bool busy = LoadEntry() != nullptr;
    const std::uint64_t r = g_load(sgs, mask, type, slot, reason, sub, one, last);
    const bool began = !busy && LoadEntry();  // it may refuse without a word
    LOG("[world] load: type %u, slot %d, reason %u, %u, %u: %s", type, slot, reason, sub, one, began ? "begins" : busy ? "another is under way" : "refused");
    if (!began) return r;
    g_copy.spoiled = true;
    if (slot != kMemory) g_loads.file = true, session::NewWorld("a save file is loaded");
    else if (!ours) ++g_reloads;
    if (ours) g_loads.began = true, g_pour = std::exchange(g_wanted, nullptr), Pour();
    return r;
}

std::uint64_t __fastcall SaveDetour(char* sgs, std::uint8_t type, std::int8_t slot, std::uint32_t one, char zero, void* title, std::uint64_t* id,
                                    void* request, char mode, void* more) {
    if (g_keep && !g_ours) {
        if (g_wanted || LoadEntry()) return LOG("[visit] a save (type %u) while a world loads: skipped", type), 0;
        if (slot != kMemory) LOG("[visit] the game saves (type %u, slot %d): kept in memory, no file", type, slot);
        slot = kMemory;
    }
    if (!g_ours) g_copy.spoiled = true;
    const auto before = Rd<std::uint32_t>(sgs, kCount);
    const std::uint64_t r = g_save(sgs, type, slot, one, zero, title, id, request, mode, more);
    if (!g_ours && Rd<std::uint32_t>(sgs, kCount) > before) ++g_saves;  // it may refuse without a word
    return r;
}

// The game answers for the save in memory from a flag of its own.
std::uint8_t __fastcall ExistsDetour(void* self, std::uint8_t mask, std::uint8_t type, std::int8_t slot, std::uint8_t zero) {
    if (slot == kMemory && (g_wanted || g_keep)) return 1;
    return g_exists(self, mask, type, slot, zero);
}

bool CallCopy(char* sgs) {
    __try {
        void* title = Get().empty_string;
        reinterpret_cast<void(__fastcall*)(void**)>(Get().save_title_text)(&title);
        static std::uint64_t id[2];
        reinterpret_cast<SaveFn>(Get().start_save)(sgs, kCheckpoint, kMemory, 1, 0, &title, id, nullptr, 3, nullptr);
        reinterpret_cast<void(__fastcall*)(void**)>(Get().string_release)(&title);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallReasons(std::uint64_t* mask) {
    __try {
        alignas(8) const char options[0x28] = {};
        reinterpret_cast<void(__fastcall*)(void*, std::uint64_t*, const void*)>(Get().save_refusal)(nullptr, mask, options);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallReload() {
    __try {
        reinterpret_cast<void(__fastcall*)(float, std::uint8_t)>(Get().reload_last_save)(0.4f, kContinue);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool CallTitle() {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, bool, bool)>(Get().return_to_title)(nullptr, true, false);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

void Install() {
    const auto& a = Get();
    const bool load = a.request_load && hooks::Create("request_load", reinterpret_cast<LoadFn>(a.request_load), &LoadDetour, &g_load);
    if (!load) LOG("[world] loads are not seen: only the title screen starts a new world for the others");
    g_works = load && saves::Installed() && a.game_module_global && a.save_coordinator_global && a.save_title_text && a.string_release &&
              a.empty_string && a.save_refusal && a.reload_last_save && a.return_to_title && a.start_save && a.save_exists &&
              hooks::Create("start_save", reinterpret_cast<SaveFn>(a.start_save), &SaveDetour, &g_save) &&
              hooks::Create("save_exists", reinterpret_cast<ExistsFn>(a.save_exists), &ExistsDetour, &g_exists);
    LOG("[visit] visiting the host's world %s", g_works ? "is possible" : "is NOT possible: a game address is missing");
}

bool Title() { return (game::ReadGameState().hi & (1ull << 3)) != 0; }

void Tick() {
    static bool s_title = false;
    const bool title = Title();
    if (title && !s_title) session::NewWorld("the title screen");
    s_title = title;
    Pour();
}

bool Works() { return g_works; }
std::uint32_t Saves() { return g_saves; }
std::uint32_t Reloads() { return g_reloads; }

bool Busy() {
    const char* sgs = Sgs();
    return !sgs || Rd<std::uint32_t>(sgs, kCount) || Rd<std::uint32_t>(sgs, kJobs) || Rd<void*>(sgs, kFileSlot);
}

bool GoodMoment() {
    std::uint64_t mask = 0;
    return CallReasons(&mask) && !(mask & kBadMoment);
}

bool StartCopy() {
    char* sgs = Sgs();
    char* c = Coordinator();
    if (!g_works || g_copy.on || g_wanted || g_pour || !c || Busy() || Rd<std::int8_t>(c, kWaits) != -1) return false;
    g_copy = {};
    if (!Holds(&g_copy.before)) return false;
    game::ReadMemory(c + kLastSave, g_copy.last, 2);
    g_ours = g_copying = true;
    const bool called = CallCopy(sgs);
    g_ours = false;
    if (!called || !Rd<std::uint32_t>(sgs, kCount)) return g_copy = {}, g_copying = false, false;
    const std::uint8_t none = 0;
    game::WriteMemory(sgs + kResult, &none, 1);
    g_copy.on = true, g_copy.since = GetTickCount64();
    return true;
}

bool Copying() { return g_copying.load(); }

int PollCopy(Save* out) {
    if (!g_copy.on) return -1;
    if (Busy() && !g_copy.spoiled) {
        if (GetTickCount64() - g_copy.since < 30000) return 0;
        LOG("[visit] the copy of this world does not finish");
        return g_copy = {}, g_copying = false, -1;
    }
    const auto result = Rd<std::uint8_t>(Sgs(), kResult);
    int done = -1;
    if (g_copy.spoiled) {
        LOG("[visit] the game saved or loaded while the copy was made: it is not used");
    } else {
        if (result == 1 && Holds(out)) {
            const std::size_t n = net::SaveSize(*out);
            out->resize(n);
            done = n ? 1 : -1;
        }
        LOG("[visit] a copy of this world: %s, result %u, %zu KB, %llu ms", done > 0 ? "made" : "FAILED", result, done > 0 ? out->size() / 1024 : 0,
            GetTickCount64() - g_copy.since);
        // It is no save of the player's: "load the last save" leads where it did before.
        game::WriteMemory(Buffer(), g_copy.before.data(), g_copy.before.size());
        if (char* c = Coordinator()) game::WriteMemory(c + kLastSave, g_copy.last, 2);
    }
    g_copy = {}, g_copying = false;
    return done;
}

void KeepInMemory(bool on) {
    if (on == g_keep) return;
    g_keep = on;
    saves::Hold(on);
}

void Load(std::shared_ptr<const Save> save) {
    g_loads = {};
    g_wanted = std::move(save);
    const bool ok = CallReload();
    LOG("[visit] loading a world of %zu KB%s", g_wanted ? g_wanted->size() / 1024 : g_pour ? g_pour->size() / 1024 : 0, ok ? "" : ": the game's call FAILED");
}

void ToTitle() {
    g_wanted.reset();
    LOG("[visit] back to the title screen%s", CallTitle() ? "" : ": the game's call FAILED");
}

Loads GetLoads() { return g_loads; }
void ClearLoads() { g_loads = {}, g_wanted.reset(); }
void RefuseMemory(bool on) { g_refuse = on; }

void RememberOwn() {
    if (!Holds(&g_own)) LOG("[visit] what the game's memory holds could not be read");
}
void PutOwnBack() {
    if (!g_own.empty() && !g_loads.file) LOG("[visit] the game's memory holds what it did before the visit: %s", game::WriteMemory(Buffer(), g_own.data(), g_own.size()) ? "yes" : "NO");
    g_own = {};
}

}  // namespace ds2coop::worldslot
