#include "mod/qpid.hpp"
#include "mod/qpid_scope.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <mutex>
#include <set>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/score.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "net/qpid.hpp"

namespace ds2coop::qpid {
namespace {

// The area manager (0xC6B050, 0xC7BCD0): two hash tables at +8 and +0x18 {entries +0, capacity u32 +0xC}; an entry
// is 0xF0 bytes, in use when its hash (+0xE0) is not 0, keyed by the u32 at +0xD0; the lookup returns the entry.
constexpr std::size_t kTables[] = {0x8, 0x18};
constexpr std::size_t kEntry = 0xF0, kHash = 0xE0, kKey = 0xD0, kState = 0x60, kBandwidth = 0x74;
constexpr std::uint32_t kMaxSlots = 1u << 14;
constexpr int kAppliesPerSecond = 4;  // the connect effects of a few areas a second, not all at once

using ByIdFn = void*(__fastcall*)(void*, std::uint32_t);
using SetFn = void(__fastcall*)(std::uint32_t, std::uint8_t);

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

bool g_apply = true;
std::mutex g_opened_lock;
std::set<std::uint32_t> g_opened;  // connected when the terminal was opened
bool g_opened_known = false;
bool g_off = false;  // a game call faulted: off for this run
std::map<std::uint32_t, net::QpidArea> g_host;  // guest: the host's latest, by id
std::set<std::uint32_t> g_told;                 // guest: areas whose "not here / not found here" was logged

void* Manager() {
    const void* holder = game::Get().qpid_global;
    return holder ? Rd<void*>(Rd<void*>(holder, 0), 0) : nullptr;
}

void* ById(void* mgr, std::uint32_t id) {
    __try {
        return reinterpret_cast<ByIdFn>(game::Get().qpid_by_id)(mgr, id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return nullptr;
    }
}

bool Set(void* fn, std::uint32_t id, std::uint8_t value) {
    __try {
        reinterpret_cast<SetFn>(fn)(id, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return false;
    }
}

// Connects an area as the game's own script does: its state, then the blueprints that come with it.
bool ConnectArea(std::uint32_t id) {
    if (!Set(game::Get().qpid_state_by_id, id, 2)) return false;
    score::CheckLevels();  // a level it could not have before
    void* unlock = game::Get().qpid_unlock;
    if (!unlock) return true;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, std::uint32_t)>(unlock)(nullptr, id);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return false;
    }
}

std::vector<net::QpidArea> ReadAreas(void* mgr) {
    std::vector<net::QpidArea> out;
    for (const std::size_t t : kTables) {
        const char* entries = Rd<const char*>(mgr, t);
        const auto slots = Rd<std::uint32_t>(mgr, t + 0xC);
        if (!entries || slots > kMaxSlots) continue;
        for (std::uint32_t i = 0; i < slots && !g_off; ++i) {
            const char* e = entries + std::size_t(i) * kEntry;
            if (!Rd<std::uint32_t>(e, kHash)) continue;
            const auto id = Rd<std::uint32_t>(e, kKey);
            const auto state = Rd<std::uint8_t>(e, kState), bw = Rd<std::uint8_t>(e, kBandwidth);
            if (ById(mgr, id) != e || state > net::kQpidMaxState || bw > net::kQpidMaxBandwidth) continue;
            out.push_back({id, state, bw});
        }
    }
    return out;
}

void SendHost(void* mgr) {
    static std::size_t s_logged_connected = SIZE_MAX, s_logged_total = SIZE_MAX;
    const auto areas = ReadAreas(mgr);
    std::size_t connected = 0;
    for (const auto& a : areas) connected += a.state == 2;
    if (connected != s_logged_connected || areas.size() != s_logged_total) {
        s_logged_connected = connected, s_logged_total = areas.size();
        LOG("[area] yours: %zu area(s), %zu connected: they go to the guests", areas.size(), connected);
    }
    session::SetHostQpid(net::EncodeQpid(areas));
}

void ApplyHost(void* mgr) {
    std::vector<net::QpidArea> in;
    session::TakeHostQpid(&in);
    bool changed = false;
    for (const auto& a : in) {
        auto& h = g_host[a.id];
        changed |= h.state != a.state || h.bandwidth != a.bandwidth || h.id != a.id;
        h = a;
    }
    if (changed) {
        std::size_t connected = 0;
        for (const auto& [id, h] : g_host) connected += h.state == 2;
        LOG("[area] the host's: %zu area(s), %zu connected%s", g_host.size(), connected,
            g_apply ? "" : "; area_sync=0: not applied here");
    }
    if (!g_apply) return;
    int applied = 0;
    for (const auto& [id, h] : g_host) {
        if (applied >= kAppliesPerSecond || g_off) break;
        void* e = ById(mgr, id);
        if (!e) {
            if (g_told.insert(id).second) LOG("[area] %08X: the host's area is not in your world: left", id);
            continue;
        }
        const auto state = Rd<std::uint8_t>(e, kState), bw = Rd<std::uint8_t>(e, kBandwidth);
        if (h.state == 2 && state == 0 && !visit::Here()) {
            if (g_told.insert(id).second) LOG("[area] %08X: connected at the host's, not found yet here: left", id);
        } else if (h.state == 2 && state < 2) {  // in the host's own world also one not found here
            const bool ok = ConnectArea(id);
            LOG("[area] %08X: connected at the host's: connected here too%s (state now %u)", id, ok ? "" : ": FAULTED, area sync off",
                Rd<std::uint8_t>(ById(mgr, id), kState));
            ++applied;
        } else if (state == 2 && h.bandwidth > bw && game::Get().qpid_bandwidth_by_id) {
            const bool ok = Set(game::Get().qpid_bandwidth_by_id, id, h.bandwidth);
            LOG("[area] %08X: network level %u at the host's, %u here: raised%s (now %u)", id, h.bandwidth, bw,
                ok ? "" : ": FAULTED, area sync off", Rd<std::uint8_t>(ById(mgr, id), kBandwidth));
            ++applied;
        }
    }
}

std::set<std::uint32_t> ConnectedNow() {
    std::set<std::uint32_t> out;
    if (void* mgr = !g_off && game::Get().qpid_by_id ? Manager() : nullptr)
        for (const auto& a : ReadAreas(mgr))
            if (a.state == 2) out.insert(a.id);
    return out;
}

}  // namespace

void TerminalOpened() {
    auto now = ConnectedNow();
    std::lock_guard<std::mutex> l(g_opened_lock);
    g_opened_known = !now.empty(), g_opened = std::move(now);
}

std::vector<std::uint32_t> ConnectedSince() {
    std::vector<std::uint32_t> out;
    const auto now = ConnectedNow();
    std::lock_guard<std::mutex> l(g_opened_lock);
    if (!g_opened_known) return out;
    std::set_difference(now.begin(), now.end(), g_opened.begin(), g_opened.end(), std::back_inserter(out));
    return out;
}

bool AnyConnected(const std::vector<std::uint32_t>& areas) {
    const auto now = ConnectedNow();
    return std::any_of(areas.begin(), areas.end(), [&](std::uint32_t id) { return now.count(id) != 0; });
}

void Connect(const std::vector<std::uint32_t>& areas, int player) {
    void* mgr = g_apply && !g_off && game::Get().qpid_by_id && game::Get().qpid_state_by_id ? Manager() : nullptr;
    for (const std::uint32_t id : areas) {
        void* e = mgr ? ById(mgr, id) : nullptr;
        const int state = e ? Rd<std::uint8_t>(e, kState) : -1;
        if (state == 2) continue;
        const bool ok = state == 1 && ConnectArea(id);
        LOG("[area] %08X: connected by player %d's hand-in: %s", id, player + 1,
            ok ? "connected here too" : state == 1 ? "FAULTED, area sync off" : !g_apply ? "area_sync=0: left" : state == 0 ? "not found yet here: left" : "not in your world: left");
    }
}

void Install(bool apply) {
    g_apply = apply;
    const auto& a = game::Get();
    LOG("[area] network areas: %s; a guest %s", a.qpid_global && a.qpid_by_id ? "the host sends its own" : "NOT found (no sync)",
        !apply ? "keeps its own (area_sync=0)" : a.qpid_state_by_id ? "connects the host's connected ones (upgrade only)" : "cannot apply (no setter)");
}

void Tick(unsigned long long now_ms, const void* entity) {
    static AreaScope scope;
    static unsigned long long next = 0;
    const int player = session::MyPlayer();
    const bool active = !g_off && session::Active() && game::Get().qpid_by_id && entity &&
                        (player == 0 || (player > 0 && session::PlayerConnected(0) && !visit::Apart()));
    const auto gs = active ? game::ReadGameState() : game::GameState{};
    void* mgr = active && !gs.loading ? Manager() : nullptr;
    // Check every frame, even between polls. Also discard packets received
    // during loading on entry to the new world, before any permanent setter.
    if (scope.Change({player, player > 0 ? session::FloorConnection() : 0u, mgr, entity, session::World()})) {
        g_host.clear();
        g_told.clear();
        session::SetHostQpid({});
        std::vector<net::QpidArea> discarded;
        session::TakeHostQpid(&discarded);
        next = 0;
        LOG("[area] world or session changed: cleared area cache, %s",
            !mgr ? "suspended" : player == 0 ? "publishing current areas" : "waiting for fresh host areas");
    }
    if (!scope.Ready() || gs.cutscene || now_ms < next) return;
    next = now_ms + (player == 0 ? net::kQpidEveryMs : 1000);
    if (player == 0) SendHost(mgr);
    else if (game::Get().qpid_state_by_id) ApplyHost(mgr);
    if (g_off) LOG("[area] a game call faulted: area sync off for this run");
}

}  // namespace ds2coop::qpid
