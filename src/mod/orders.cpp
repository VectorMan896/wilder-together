#include "mod/orders.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

#include "mod/edition.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/mission_start.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"

namespace ds2coop::orders {

namespace {

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

std::atomic<bool> g_on{false};
std::atomic<long> g_refused{0};
std::atomic<int> g_my_player{-1};  // NoteSession
std::atomic<int> g_others{0};
std::atomic<long> g_host_logged{0};

// Logger (three players): a standard order the host's game starts while guests are connected.
bool g_order_cargo = false;  // ini order_cargo (start-up thread, read on the game thread)
std::mutex g_shared_mu;
std::vector<std::uint64_t> g_shared;  // under g_shared_mu
std::vector<std::uint64_t> g_replicas;
void AddShared(std::uint64_t handle, bool replica=false) {
    std::lock_guard<std::mutex> l(g_shared_mu);
    if (std::find(g_shared.begin(), g_shared.end(), handle) == g_shared.end() && g_shared.size() < 64) {
        g_shared.push_back(handle);
        if (replica && LinkedDelivery(handle)) g_replicas.push_back(handle);  // a placed one is seen by everyone where it lies
        LOG("[orders] %016llX is shared with split cargo (order_cargo=1)", static_cast<unsigned long long>(handle));
    }
}
void LogHostOrder(const char* how, std::uint64_t handle);
// With order_cargo=1, the host's story orders are shared too (the owner, 2026-12-13: "if its a coop game every
// delivery should be linked. we are meant to experience the story together"): Main and Sub, not free missions.
// The guest's game gets the order only, no cargo: the cargo is the host's, and the host drops pieces on the shared
// floor for the guest to help carry (the owner: "guest gets the order only and no cargo. host can decide to drop
// cargo to let guest help carry"). So a story order is never split cargo (not in g_shared, its pieces stay on the
// floor).
bool SharedStory(std::uint64_t handle) {
    const unsigned t = static_cast<unsigned>(handle >> 32) & 0x3F;
    return g_order_cargo && (t == 1 || t == 2);
}

// Give every terminal its own linked record. Only the accepting player gets usable cargo.
bool SplitStory(std::uint64_t handle) { return kSharedStory && g_order_cargo && OwnCopies(handle); }

// A mission handle: bits 32..37 its EDSMissionType (1 Main, 2 Sub, 3 StaticSimpleDelivery, 4 Collect, 5.. online,
// lost, free, aid requests, beat enemy...).
unsigned TypeOf(std::uint64_t handle) { return static_cast<unsigned>(handle >> 32) & 0x3F; }
// A mission the guest's own game keeps while connected: story (Main, Sub) and free missions. A free mission is the
// game's own scaffolding, not an order (a new game's opening one is what makes the first story order appear: refused,
// the guest who joined before loading had no orders at all, 2026-12-10).
bool Story(std::uint64_t handle) {
    const unsigned t = TypeOf(handle);
    return t == 1 || t == 2 || t == 8;
}
const char* TypeName(unsigned t) {
    switch (t) {
        case 3: return "standard delivery";
        case 4: return "collect";
        case 8: return "free";
        case 9: return "aid request";
        case 0xC: return "firing range (VR)";  // DSFiringRangeMissionResource (mission catalog, 2026-12-13)
        case 0x11: return "beat enemies";
        case 0x12: return "collect from enemies";
        case 0x13: return "break cargo";
        default: return t >= 5 && t <= 0x10 ? "online / lost" : "other";
    }
}

// ReservedStartMission Do (command, context): the orders just accepted at a terminal, from the list
// [[[0x619C7B8]+0x10]+0x240] (16-byte entries {u64 handle, u32, u32}, count u32 at +0x280): each one's cargo is made
// here and its start queued at Fix. The guest's standard orders are taken out of the list first.
using DoFn = std::uint64_t(__fastcall*)(void*, void*);
DoFn g_do = nullptr;
std::uint64_t __fastcall DoDetour(void* cmd, void* ctx) {
    {  // the orders logger: every accepted mission, before anything is taken out
        const char* sys = Read<const char*>(game::Get().mission_system_global, 0);
        const char* list = Read<const char*>(Read<const char*>(sys, 0x10), 0x240);
        const auto count = Read<std::int32_t>(list, 0x280);
        const bool guest = g_on.load(std::memory_order_relaxed);
        for (int i = 0; list && count > 0 && count <= 40 && i < count; ++i) {
            const auto handle = Read<std::uint64_t>(list, static_cast<std::size_t>(i) * 16);
            const bool refused = guest && !Story(handle);
            if (!refused && g_others.load()>0) ShareFirstCargo(handle);
            orderlog::NoteStarted(handle, refused ? "accepted (refused: the host takes orders)" : "accepted at a terminal",
                                  !refused, !refused);
        }
    }
    if (g_on.load(std::memory_order_relaxed)) {
        const char* sys = Read<const char*>(game::Get().mission_system_global, 0);
        char* list = Read<char*>(Read<const char*>(sys, 0x10), 0x240);
        const auto count = Read<std::int32_t>(list, 0x280);
        if (list && count > 0 && count <= 40) {
            int kept = 0;
            for (int i = 0; i < count; ++i) {
                std::uint8_t entry[16];
                std::memcpy(entry, list + i * 16, 16);
                std::uint64_t handle;
                std::memcpy(&handle, entry, 8);
                if (Story(handle)) {
                    std::memmove(list + kept * 16, entry, 16);
                    ++kept;
                    continue;
                }
                if (g_refused.fetch_add(1) < 100)
                    LOG("[orders] the guest (guest %d) accepted a %s order (%016llX): not taken (the host takes orders)",
                        g_my_player.load(), TypeName(TypeOf(handle)), static_cast<unsigned long long>(handle));
            }
            if (kept != count) *reinterpret_cast<std::int32_t*>(list + 0x280) = kept;
        }
    } else if (g_my_player.load(std::memory_order_relaxed) == 0 && g_others.load(std::memory_order_relaxed) > 0) {
        // The host accepted orders at a terminal: read the same list, change nothing.
        const char* sys = Read<const char*>(game::Get().mission_system_global, 0);
        const char* list = Read<const char*>(Read<const char*>(sys, 0x10), 0x240);
        const auto count = Read<std::int32_t>(list, 0x280);
        for (int i = 0; list && count > 0 && count <= 40 && i < count; ++i) {
            const auto handle = Read<std::uint64_t>(list, static_cast<std::size_t>(i) * 16);
            if (!Story(handle) || SharedStory(handle)) LogHostOrder("accepted at a terminal", handle);
        }
    }
    return g_do(cmd, ctx);
}

// RequestStartMission (start controller, mission instance (+0x28 its handle), params): every other way an order
// starts (scripts, remote terminals). Refused for the guest's standard orders.
using RequestFn = std::uint64_t(__fastcall*)(void*, void*, void*);
RequestFn g_request = nullptr;
std::uint64_t __fastcall RequestDetour(void* ctrl, void* inst, void* params) {
    const auto handle = Read<std::uint64_t>(inst, 0x28);
    const auto type = TypeOf(handle);
    const bool guest = g_on.load(std::memory_order_relaxed);
    if (guest && type && !Story(handle)) {
        if (g_refused.fetch_add(1) < 100)
            LOG("[orders] guest %d requested %s order %016llX: refused (the host takes orders)",
                g_my_player.load(), TypeName(type), static_cast<unsigned long long>(handle));
        return 0;
    }
    // NoteStarted also populates the taken list and the resend debounce.
    // Do neither on rejection, so a genuine retry can be shared immediately.
    const auto result = g_request(ctrl, inst, params);
    if (!type) return result;
    if (!StartAccepted(result)) {
        if (g_refused.fetch_add(1) < 100)
            LOG("[orders] game declined start %016llX: no notice sent", static_cast<unsigned long long>(handle));
        return result;
    }
    if (g_others.load(std::memory_order_relaxed) > 0) ShareFirstCargo(handle);
    orderlog::NoteStarted(handle, "start queued", true);
    if (!guest && g_my_player.load(std::memory_order_relaxed) == 0 && g_others.load(std::memory_order_relaxed) > 0 &&
        (!Story(handle) || SharedStory(handle)))
        LogHostOrder("queued", handle);
    return result;
}

void LogHostOrder(const char* how, std::uint64_t handle) {
    if (g_order_cargo && !SharedStory(handle)) AddShared(handle);  // split cargo: standard orders only
    if (g_host_logged.fetch_add(1) >= 100) return;
    LOG("[orders] the host %s a %s order (%016llX) with %d guest(s) connected: the guests are told by the order "
        "notice once it is taken here (orderlog); each guest's own standard orders are refused in its own game", how, TypeName(TypeOf(handle)), static_cast<unsigned long long>(handle),
        g_others.load());
}

}  // namespace

void Install(bool order_cargo) {
    g_order_cargo = order_cargo;
    if (order_cargo) LOG("[orders] order_cargo=1: the host's standard orders start in a guest's game with its own cargo (experiment)");
    const game::Addresses& a = game::Get();
    if (!a.reserved_start_do || !a.request_start_mission || !a.mission_system_global) {
        LOG("[orders] an address is missing: the guest can take orders");
        return;
    }
    const bool ok = hooks::Create("reserved_start_do", a.reserved_start_do, &DoDetour, &g_do) &&
                    hooks::Create("request_start_mission", a.request_start_mission, &RequestDetour, &g_request);
    LOG("[orders] %s", ok ? "the host takes orders: a connected guest's game starts only story missions"
                          : "hooks failed: the guest can take orders");
}

void NoteSession(int my_player, int others) {
    const int was = g_my_player.exchange(my_player), was_others = g_others.exchange(others);
    if (was_others > 0 && others == 0) {  // alone again: who comes next has a copy of this world, or starts it anew
        std::lock_guard<std::mutex> l(g_shared_mu);
        if constexpr (kSharedStory) g_shared.clear();  // RestoreShared finds them again
        else std::erase(g_shared, orderlog::kSecondOrder);
        g_replicas.clear();
    }
    if (was != my_player || (was_others > 1) != (others > 1))
        LOG("[orders] this game is %s with %d other player(s): %s",
            my_player == 0 ? "the host" : my_player > 0 ? "a guest" : "not in a session", others,
            my_player == 0 && others > 1 ? "every guest's standard orders are refused in its own game; the host's "
                                           "taken orders are sent to them"
            : my_player > 0              ? "this game's standard orders are refused while connected"
                                         : "orders as usual");
}

bool StartShared(void* inst) {
    const std::uint64_t handle = Read<std::uint64_t>(inst, 0x28);
    const char* sys = Read<const char*>(game::Get().mission_system_global, 0);
    char* s = Read<char*>(sys, 0x10);
    if (!g_request || !s || !inst) {
        LOG("[orders] the host's order %016llX: the start request is not hooked here: not started",
            static_cast<unsigned long long>(handle));
        return false;
    }
    if ((Story(handle) && !SharedStory(handle)) || (handle & 0x10000000)) return false;
    const auto state = Read<std::uint16_t>(inst, 0x22);
    if (state != 0xA) {
        LOG("[orders] the host's order %016llX is in state 0x%X here, not available: not started",
            static_cast<unsigned long long>(handle), state);
        return false;
    }
    // Bit 0x40000: "cargo made" (ReservedStartMission's Do sets it after making the cargo); StartMission (0x138A340)
    // then skips the resource's cargo maker, so the order starts here with no cargo: the cargo is the host's.
    // With order_cargo the bit stays clear: StartMission runs the cargo maker here too, so this game makes the same
    // pieces, linked to the order (step 1 of docs/re/shared-orders-design.md; orderlog logs them 2 s and 12 s later).
    auto* flags = reinterpret_cast<volatile LONG*>(static_cast<char*>(inst) + 0x24);
    std::uint32_t before = 0;
    if (!game::ReadMemory(static_cast<char*>(inst) + 0x24, &before, sizeof(before))) return false;
    if (before & kCargoMade) {
        LOG("[orders] the host's order %016llX is already taken here: not started again",
            static_cast<unsigned long long>(handle));
        return false;
    }
    const bool with_cargo = g_order_cargo && (!SharedStory(handle) || SplitStory(handle));
    std::uint32_t params[2] = {0, 0xFFFFFFFFu};
    bool ok = false, suppressed = false;
    __try {
        if (!with_cargo) {
            const auto old = InterlockedCompareExchange(flags, static_cast<LONG>(before | kCargoMade),
                                                        static_cast<LONG>(before));
            if (static_cast<std::uint32_t>(old) != before) return false;
            suppressed = true;
        }
        ok = StartAccepted(g_request(s + 0x210, inst, params));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("[orders] start request faulted for %016llX", static_cast<unsigned long long>(handle));
    }
    if (!ok && suppressed) {
        __try {
            if (CanUndoSuppression(handle, Read<std::uint64_t>(inst, 0x28), Read<std::uint16_t>(inst, 0x22),
                                   before, static_cast<std::uint32_t>(*flags)))
                InterlockedCompareExchange(flags, static_cast<LONG>(before), static_cast<LONG>(before | kCargoMade));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LOG("[orders] unavailable instance during start rollback %016llX", static_cast<unsigned long long>(handle));
        }
    }
    if (ok && with_cargo) AddShared(handle, SplitStory(handle));
    LOG("[orders] the host's %s order %016llX: %s here, %s", TypeName(TypeOf(handle)),
        static_cast<unsigned long long>(handle), ok ? "start requested" : "NOT started (refused or faulted)",
        with_cargo ? "WITH its own cargo (order_cargo=1)" : "the order only, no cargo (the cargo is the host's)");
    return ok != 0;
}

bool OrderCargoOn() { return g_order_cargo; }

void ShareFirstCargo(std::uint64_t handle) {
    if (SplitStory(handle)) AddShared(handle, handle==orderlog::kSecondOrder && g_my_player.load()>0);
}

void ResetShared() {
    if constexpr (!kSharedStory) return;
    std::lock_guard<std::mutex> lock(g_shared_mu);
    g_shared.clear();
    g_replicas.clear();
}
void RestoreShared(std::uint64_t handle,bool guest) {
    if (kSharedStory && g_order_cargo) AddShared(handle,guest && LinkedDelivery(handle));
}
bool Replica(std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(g_shared_mu);
    return std::find(g_replicas.begin(),g_replicas.end(),handle)!=g_replicas.end();
}

bool IsShared(std::uint64_t handle) {
    std::lock_guard<std::mutex> l(g_shared_mu);
    return std::find(g_shared.begin(), g_shared.end(), handle) != g_shared.end();
}

std::vector<std::uint64_t> SharedHandles() {
    std::lock_guard<std::mutex> l(g_shared_mu);
    return g_shared;
}

void SetGuestConnected(bool on) {
    if (g_on.exchange(on) != on)
        LOG("[orders] %s", on ? "connected as the guest: standard orders are the host's from now on"
                              : "standard orders are yours again");
}

}  // namespace ds2coop::orders
