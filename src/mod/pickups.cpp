#include "mod/pickups.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "net/pickups.hpp"
#include "net/savedpicks.hpp"

namespace ds2coop::pickups {

namespace {

// DSCollectibleManager (spec sections 2 and 4): the singleton at [collectible_manager], +0xC98 its config, the SRW
// lock at +0x776F0 (not recursive; Collect takes it itself), the records at +0xCA0 (0x800 of 0xA8), the pending
// pick-up at +0x77E58 (record*). Record: +2 type, +3 state (1 in the world, 2 collected), +0x0A realized index,
// +0x18 position f64[3], +0x58 id.
constexpr std::size_t kConfig = 0xC98, kLock = 0x776F0, kRecords = 0xCA0, kPending = 0x77E58;
constexpr std::size_t kRecordCount = 0x800, kRecordSize = 0xA8;
constexpr std::size_t kType = 2, kState = 3, kRealized = 0x0A, kPos = 0x18, kId = 0x58;
// The save's lists (issue #85) [R MarkPicked 0x1D0C220]: the permanent ids are an array (count i32 +0x77818, capacity
// +0x7781C, data u32* +0x77820); the group ring is 64 u32 at +0x7770C (write index +0x77708, filled +0x7780C). A record
// is grouped when +0x98 bit 5 is set, its type is not 24 and its group id (+0x84) is not 0.
constexpr std::size_t kSavedCount = 0x77818, kSavedData = 0x77820, kGroupRing = 0x7770C, kGroupFilled = 0x7780C;
constexpr std::size_t kFlags = 0x98, kGroup = 0x84;
constexpr std::size_t kSavedReadMax = 16384, kGroupRingSize = 64;
constexpr unsigned long long kSavedEveryMs = 1000;
constexpr unsigned long long kReadyMs = 5000;     // after a load: MarkPicked's own gate (+0x77810), the world streams in
constexpr unsigned long long kExpireMs = 600000;  // a partner's pick-up whose object never shows here
constexpr double kNearMs = 3000, kSameSpot = 2.0, kNearPlayer = 3.0;

using CollectFn = float(__fastcall*)(void* record);
using UpdateFn = void(__fastcall*)(void* arg);
using KindFn = std::uint8_t(__fastcall*)(const void* record);
CollectFn g_collect = nullptr;
UpdateFn g_update = nullptr;
bool g_on = false;
thread_local bool t_applying = false;  // a Collect the mod makes is not sent back

// The game thread's view, read by the update hook (which may run elsewhere).
std::mutex g_mutex;
double g_me[3] = {};
bool g_have_me = false;
unsigned long long g_ready_since = 0;  // 0: not ready

struct Remote {
    net::Pickup p;
    unsigned long long arrived;
    unsigned long long near_since = 0;  // the local player stood by it: wait (it may be picking it now)
};
std::vector<Remote> g_remote;  // the update hook's own (one thread at a time: the game's update)
std::atomic<bool> g_thread_logged{false};
int g_sent_logs = 0, g_applied_logs = 0;

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

void* Manager() { return Rd<void*>(game::Get().collectible_manager, 0); }

std::uint8_t Kind(const void* record) {
    __try {
        return reinterpret_cast<KindFn>(game::Get().collectible_kind)(record);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 5;
    }
}

// Shared: crystals that exist in both worlds, every cryptobiote, the soles' grass, the collectors item. Not the BT
// drops (21-23), BT core crystals (58, 59), the private room's bonsai (60) or animal droppings (61): one world's own.
bool Shared(std::uint8_t type, std::uint8_t kind) {
    switch (type) {
    case 0: case 1: case 2: case 3: case 18: case 19: case 20: case 24: case 25: case 26: case 27: return true;
    case 21: case 22: case 23: case 58: case 59: case 60: case 61: return false;
    default: return kind <= 4;
    }
}

float __fastcall CollectDetour(void* record) {
    if (!t_applying && g_on && record && session::Active() && Rd<std::uint8_t>(record, kState) == 1) {
        net::Pickup p;
        p.id = Rd<std::uint32_t>(record, kId);
        p.type = Rd<std::uint8_t>(record, kType);
        p.kind = Kind(record);
        double pos[3] = {};
        game::ReadMemory(static_cast<const char*>(record) + kPos, pos, sizeof(pos));
        for (int i = 0; i < 3; ++i) p.pos[i] = static_cast<float>(pos[i]);
        const bool shared = p.id && p.type < net::kPickupTypes && Shared(p.type, p.kind);
        if (shared && !visit::Apart()) session::QueuePickup(p);
        if (g_sent_logs++ < 100)
            LOG("[pickups] you picked up id %08X (type %u, kind %u) at %.1f %.1f %.1f: %s (thread %lu)", p.id, p.type,
                p.kind, pos[0], pos[1], pos[2], shared ? "sent" : "not shared", GetCurrentThreadId());
    }
    return g_collect(record);
}

// Under the manager's lock (shared: only reads): for each wanted id (`ids` sorted), the record with it in the world
// (state 1) in `live`, or one already collected here (state 2) in `gone`. False if the lock was busy or the records
// could not be read. No C++ objects here (SEH).
bool Scan(void* mgr, const std::uint32_t* ids, std::size_t n, char** live, bool* gone) {
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockShared(lock)) return false;
    bool ok = true;
    __try {
        char* records = static_cast<char*>(mgr) + kRecords;
        for (std::size_t i = 0; i < kRecordCount; ++i) {
            char* rec = records + i * kRecordSize;
            const char state = rec[kState];
            if (state != 1 && state != 2) continue;
            std::uint32_t id;
            std::memcpy(&id, rec + kId, 4);
            const std::uint32_t* at = std::lower_bound(ids, ids + n, id);
            if (at == ids + n || *at != id) continue;
            if (state == 1) live[at - ids] = rec;
            else gone[at - ids] = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    ReleaseSRWLockShared(lock);
    return ok;
}

float CallCollect(char* rec) {
    float value = 0;
    __try {
        value = g_collect(rec);
    } __except (EXCEPTION_CONTINUE_SEARCH) {
    }
    return value;
}

// The partner's pick-ups: each found by id and type among this world's objects (state 1, within 2 m of the sent
// spot) and collected. Runs right after the manager's own update, with its lock free.
unsigned long long g_scan_ms = 0, g_busy_log_ms = 0;
unsigned g_scan_busy = 0;
bool g_new_remote = false;

void ApplyRemote(void* mgr, void* pending, unsigned long long now) {
    if (g_remote.empty()) return;
    if (!g_new_remote && now - g_scan_ms < 250) return;  // a new pick-up at once, otherwise 4 times a second
    std::vector<std::uint32_t> ids;
    for (const Remote& r : g_remote) ids.push_back(r.p.id);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<char*> recs(ids.size(), nullptr);
    std::unique_ptr<bool[]> gone_here(new bool[ids.size()]());
    if (!Scan(mgr, ids.data(), ids.size(), recs.data(), gone_here.get())) {
        ++g_scan_busy;
        if (now - g_busy_log_ms >= 10000) {
            g_busy_log_ms = now;
            LOG("[pickups] the collectible lock was busy %u time(s); %zu partner pick-up(s) waiting", g_scan_busy,
                g_remote.size());
            g_scan_busy = 0;
        }
        return;
    }
    g_scan_ms = now, g_new_remote = false;
    std::unordered_map<std::uint32_t, char*> found;
    std::unordered_map<std::uint32_t, bool> collected;
    for (std::size_t k = 0; k < ids.size(); ++k) {
        if (recs[k]) found[ids[k]] = recs[k];
        else if (gone_here[k]) collected[ids[k]] = true;
    }
    double me[3];
    bool have_me;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        std::memcpy(me, g_me, sizeof(me));
        have_me = g_have_me;
    }
    int applied = 0;
    for (auto it = g_remote.begin(); it != g_remote.end();) {
        const net::Pickup& p = it->p;
        auto f = found.find(p.id);
        if (f == found.end() && collected.count(p.id)) {  // taken here already (by you, or an earlier message)
            if (g_applied_logs++ < 200) LOG("[pickups] partner's %08X (type %u): already gone here", p.id, p.type);
            it = g_remote.erase(it);
            continue;
        }
        if (f == found.end()) {  // not in this world now (out of range, not grown, already gone): kept a while
            if (now - it->arrived >= kExpireMs) {
                LOG("[pickups] partner's %08X (type %u) never showed here in 10 min: forgotten", p.id, p.type);
                it = g_remote.erase(it);
            } else {
                ++it;
            }
            continue;
        }
        char* rec = f->second;
        double pos[3];
        std::memcpy(pos, rec + kPos, sizeof(pos));
        const double d = std::hypot(pos[0] - p.pos[0], pos[1] - p.pos[1], pos[2] - p.pos[2]);
        if (rec[kType] != static_cast<char>(p.type) || d > kSameSpot) {
            LOG("[pickups] partner's %08X: here it is type %u, %.1f m away (sent type %u): not the same object, left",
                p.id, static_cast<unsigned>(static_cast<std::uint8_t>(rec[kType])), d, p.type);
            it = g_remote.erase(it);
            continue;
        }
        if (rec == pending) {  // you were picking it up this very frame: both keep it
            LOG("[pickups] partner's %08X: you are picking it up too: both keep one", p.id);
            it = g_remote.erase(it);
            continue;
        }
        const double dme = have_me ? std::hypot(pos[0] - me[0], pos[1] - me[1], pos[2] - me[2]) : 1e9;
        if (dme < kNearPlayer && (!it->near_since || now - it->near_since < kNearMs)) {
            if (!it->near_since) it->near_since = now;  // you may be reaching for it: wait a little
            ++it;
            continue;
        }
        if (applied >= 8) break;
        std::int16_t realized;
        std::memcpy(&realized, rec + kRealized, 2);
        t_applying = true;
        const float value = CallCollect(rec);
        t_applying = false;
        ++applied;
        if (g_applied_logs++ < 200)
            LOG("[pickups] partner picked up %08X (type %u) %.1f m from you: gone here too (state now %u, was shown %s, "
                "value %.0f)", p.id, p.type, dme, static_cast<unsigned>(static_cast<std::uint8_t>(rec[kState])),
                realized >= 0 ? "yes" : "no", value);
        it = g_remote.erase(it);
    }
}

// Issue #85: the host's saved lists, on a guest (the network thread adds, the update hook reads).
std::mutex g_saved_mutex;
net::SavedSet g_host_ids, g_host_groups;
bool g_saved_changed = false;
unsigned long long g_saved_ms = 0;
int g_saved_logs = 0;

// Under the manager's lock (shared): the records in the world (state 1) whose id is in `ids` or whose group is in
// `groups` (both sorted), at most `max` into `out`. No C++ objects here (SEH).
std::size_t ScanSaved(void* mgr, const std::uint32_t* ids, std::size_t n_ids, const std::uint32_t* groups,
                      std::size_t n_groups, char** out, std::size_t max) {
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockShared(lock)) return 0;
    std::size_t found = 0;
    __try {
        char* records = static_cast<char*>(mgr) + kRecords;
        for (std::size_t i = 0; i < kRecordCount && found < max; ++i) {
            char* rec = records + i * kRecordSize;
            if (rec[kState] != 1) continue;
            std::uint32_t id, group;
            std::memcpy(&id, rec + kId, 4);
            std::memcpy(&group, rec + kGroup, 4);
            const bool grouped = (rec[kFlags] & 0x20) && rec[kType] != 24 && group;
            if (std::binary_search(ids, ids + n_ids, id) ||
                (grouped && std::binary_search(groups, groups + n_groups, group)))
                out[found++] = rec;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = 0;
    }
    ReleaseSRWLockShared(lock);
    return found;
}

// A guest: the host took these in an earlier session, so they are not in its world; collected here too (saved by the
// game in this world, like any Collect; a guest's own save is not written while it is a guest).
void ApplySaved(void* mgr, void* pending, unsigned long long now) {
    std::vector<std::uint32_t> ids, groups;
    {
        std::lock_guard<std::mutex> l(g_saved_mutex);
        if (!g_host_ids.size() && !g_host_groups.size()) return;
        if (!g_saved_changed && now - g_saved_ms < kSavedEveryMs) return;
        g_saved_changed = false;
        ids = g_host_ids.Ids(), groups = g_host_groups.Ids();
    }
    g_saved_ms = now;
    char* found[16];
    const std::size_t n = ScanSaved(mgr, ids.data(), ids.size(), groups.data(), groups.size(), found, 16);
    int applied = 0;
    for (std::size_t i = 0; i < n && applied < 8; ++i) {
        char* rec = found[i];
        if (rec == pending) continue;  // you are picking it up this very frame: yours
        const std::uint8_t type = static_cast<std::uint8_t>(rec[kType]);
        if (!Shared(type, Kind(rec))) continue;
        std::uint32_t id;
        std::memcpy(&id, rec + kId, 4);
        t_applying = true;
        CallCollect(rec);
        t_applying = false;
        ++applied;
        if (g_saved_logs++ < 100)
            LOG("[pickups] %08X (type %u) is in the host's saved pick-ups: gone here too (state now %u)", id, type,
                static_cast<unsigned>(static_cast<std::uint8_t>(rec[kState])));
    }
}

void __fastcall UpdateDetour(void* arg) {
    // Your own pick-up this frame, read before the update consumes and clears it (spec step 6).
    void* mgr_before = g_on ? Manager() : nullptr;
    void* pending = mgr_before ? Rd<void*>(mgr_before, kPending) : nullptr;
    g_update(arg);
    if (!g_on) return;
    if (!g_thread_logged.exchange(true)) LOG("[pickups] the collectible update runs on thread %lu", GetCurrentThreadId());
    std::vector<net::Pickup> in;
    session::TakePartnerPickups(&in);
    const unsigned long long now = GetTickCount64();
    for (const net::Pickup& p : in) {
        if (g_remote.size() >= 1024) break;
        g_remote.push_back({p, now});
        g_new_remote = true;
    }
    if (visit::Apart()) return;  // kept for the host's world
    unsigned long long ready;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        ready = g_ready_since;
    }
    if (!ready || now - ready < kReadyMs) return;  // loading, or just loaded
    void* mgr = Manager();
    if (!mgr || !Rd<void*>(mgr, kConfig)) return;
    ApplyRemote(mgr, pending, now);
    ApplySaved(mgr, pending, now);
}

// Host side of ReadSavedLists: copies under the manager's lock (shared; MarkPicked writes under it). No C++ objects
// here (SEH). The ids buffer holds kSavedReadMax.
bool CopySaved(void* mgr, std::uint32_t* ids, std::size_t* n_ids, std::uint32_t* groups, std::size_t* n_groups) {
    auto* lock = reinterpret_cast<PSRWLOCK>(static_cast<char*>(mgr) + kLock);
    if (!TryAcquireSRWLockShared(lock)) return false;
    bool ok = true;
    __try {
        const char* m = static_cast<const char*>(mgr);
        std::int32_t count, filled;
        const std::uint32_t* data;
        std::memcpy(&count, m + kSavedCount, 4);
        std::memcpy(&data, m + kSavedData, 8);
        std::memcpy(&filled, m + kGroupFilled, 4);
        if (count < 0 || filled < 0 || filled > static_cast<std::int32_t>(kGroupRingSize) || (count && !data)) {
            ok = false;
        } else {
            *n_ids = std::min<std::size_t>(static_cast<std::size_t>(count), kSavedReadMax);
            if (*n_ids) std::memcpy(ids, data, *n_ids * 4);
            *n_groups = static_cast<std::size_t>(filled);
            std::memcpy(groups, m + kGroupRing, *n_groups * 4);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    ReleaseSRWLockShared(lock);
    return ok;
}

}  // namespace

bool Install(bool on) {
    const auto& a = game::Get();
    if (!a.collectible_collect || !a.collectible_manager || !a.collectible_post_update || !a.collectible_kind) {
        LOG("[pickups] an address is missing: world pick-ups are not shared");
        return false;
    }
    if (!on) {
        LOG("[pickups] shared_pickups=0: world pick-ups are not shared");
        return false;
    }
    g_on = hooks::Create("collectible_collect", a.collectible_collect, &CollectDetour, &g_collect) &&
           hooks::Create("collectible_post_update", a.collectible_post_update, &UpdateDetour, &g_update);
    return g_on;
}

void Tick(void* local_entity, unsigned long long now) {
    if (!g_on) return;
    game::WorldTransform t{};
    const bool ok = local_entity && !game::ReadGameState().loading && game::GetWorldTransform(local_entity, &t);
    std::lock_guard<std::mutex> l(g_mutex);
    g_have_me = ok;
    if (ok) std::memcpy(g_me, t.pos, sizeof(g_me));
    if (!ok) g_ready_since = 0;
    else if (!g_ready_since) g_ready_since = now;
}

}  // namespace ds2coop::pickups

namespace ds2coop::pickups {

bool ReadSavedLists(std::vector<std::uint32_t>* ids, std::vector<std::uint32_t>* groups) {
    if (!g_on) return false;
    void* mgr = Manager();
    if (!mgr || !Rd<void*>(mgr, kConfig)) return false;
    static std::uint32_t s_ids[kSavedReadMax];  // the network thread's only
    std::uint32_t grp[kGroupRingSize];
    std::size_t n_ids = 0, n_groups = 0;
    if (!CopySaved(mgr, s_ids, &n_ids, grp, &n_groups)) return false;
    ids->assign(s_ids, s_ids + n_ids);
    groups->assign(grp, grp + n_groups);
    return true;
}

void AddHostSaved(std::uint8_t list, const std::vector<std::uint32_t>& ids) {
    std::lock_guard<std::mutex> l(g_saved_mutex);
    (list ? g_host_groups : g_host_ids).Add(ids);
    g_saved_changed = true;
}

void ClearHostSaved() {
    std::lock_guard<std::mutex> l(g_saved_mutex);
    g_host_ids.Clear(), g_host_groups.Clear();
    g_saved_changed = false;
}

}  // namespace ds2coop::pickups
