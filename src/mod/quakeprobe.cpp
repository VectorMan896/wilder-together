#include "mod/quakeprobe.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>

#include "mod/game.hpp"
#include "mod/handprobe.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"

namespace ds2coop::quakeprobe {
namespace {

using QuakeFn = void(__fastcall*)(const void* guid, bool flag);
using FarFn = void(__fastcall*)(const void* guid);
using PlayFn = void(__fastcall*)(void* self, const void* guid, bool flag);
PlayFn g_play = nullptr;
QuakeFn g_quake = nullptr;
FarFn g_far = nullptr;
std::atomic<int> g_logged{0};
constexpr int kMaxLogged = 200;

void Note(const char* what, const void* guid, int flag) {
    if (g_logged.fetch_add(1) >= kMaxLogged) return;
    unsigned char g[16] = {};
    game::ReadMemory(guid, g, sizeof(g));
    char hex[40];
    for (int i = 0; i < 16; ++i) std::snprintf(hex + 2 * i, 3, "%02X", g[i]);
    double pos[3] = {};
    game::WorldTransform t{};
    if (void* me = handprobe::You(); me && game::GetWorldTransform(me, &t))
        for (int k = 0; k < 3; ++k) pos[k] = t.pos[k];
    if (flag < 0)
        LOG("[quake] %s: resource %s; you at %.0f %.0f %.0f", what, hex, pos[0], pos[1], pos[2]);
    else
        LOG("[quake] %s: resource %s, flag %d; you at %.0f %.0f %.0f", what, hex, flag, pos[0], pos[1], pos[2]);
}

void __fastcall QuakeDetour(const void* guid, bool flag) {
    Note("StartEarthquake", guid, flag ? 1 : 0);
    // Which script calls it: the same script slides the player down the slope on the first order (2026-12-19), and a
    // guest's slide still ran with its quake dropped. Its other calls are the next thing to find.
    if (g_logged.load() < kMaxLogged)
        LOG("[quake]   called from exe+0x%llX", static_cast<unsigned long long>(
                reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr))));
    g_quake(guid, flag);
}
thread_local bool t_applying = false;  // starting the host's quake here
thread_local bool t_guests = false;    // on the host: starting a guest's quake
RepeatFilter g_recent;  // the host's: game thread
MainShock g_main;       // the same

bool Connected() { return session::Active() && session::PartnerConnected() && session::MyPlayer() >= 0; }

void __fastcall PlayDetour(void* self, const void* guid, bool flag) {
    Note("DSEarthquake start (any source)", guid, flag ? 1 : 0);
    if (!t_applying && Connected()) {
        net::WorldEvent e;
        e.kind = net::EventKind::quake, e.flag = flag ? 1 : 0;
        game::ReadMemory(guid, e.guid.data(), 16);
        if (void* me = handprobe::You()) {
            game::WorldTransform t{};
            if (game::GetWorldTransform(me, &t))
                for (int k = 0; k < 3; ++k) e.pos[k] = t.pos[k];
        }
        if (session::MyPlayer() > 0) {  // a guest: the host decides when the ground shakes, so it is asked to
            session::QueueEvent(e);
            LOG("[quake] a guest's own quake while connected: not played here, sent to the host");
            return;
        }
        if (!g_recent.Allow(e.guid, e.flag, GetTickCount64())) {
            LOG("[quake] dropped: the same quake played less than %llu s ago",
                static_cast<unsigned long long>(kQuakeRepeatMs / 1000));
            return;
        }
        g_main.Played(e.guid, e.flag, t_guests, GetTickCount64());
        session::QueueEvent(e);
        LOG("[quake] sent to the guests");
    }
    g_play(self, guid, flag);
}

void __fastcall FarDetour(const void* guid) {
    Note("StartFarEarthquake", guid, -1);
    g_far(guid);
}

void Start(const void* guid, bool flag) {
    __try {
        reinterpret_cast<QuakeFn>(g_quake ? reinterpret_cast<void*>(g_quake) : game::Get().quake_start)(guid, flag);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("[quake] a fault starting a quake");
    }
}

}  // namespace

void Tick(std::uint64_t now) {
    const auto state = game::ReadGameState();
    if (state.loading || state.cutscene || !g_main.Due(now) || !Connected() || session::MyPlayer() != 0) return;
    LOG("[quake] no main shock 15 s after a guest's warning: played now");
    Start(g_main.guid.data(), false);
}

void Apply(int player, const net::WorldEvent& e) {
    if (e.kind != net::EventKind::quake) return;
    const bool host = session::MyPlayer() == 0;
    if (host ? player <= 0 : player != 0) return;  // on a guest only the host's; on the host a guest's
    void* start = g_quake ? reinterpret_cast<void*>(g_quake) : game::Get().quake_start;
    const char* whose = host ? "a guest's" : "the host's";
    if (!start) {
        LOG("[quake] %s quake came, but StartEarthquake was not found here: not played", whose);
        return;
    }
    if (game::ReadGameState().cutscene) {
        LOG("[quake] %s quake came during a cutscene here: not played", whose);
        return;
    }
    if (host) LOG("[quake] guest %d's quake: played here and sent to everyone, unless a repeat", player);
    // On the host it goes through PlayDetour as the host's own (the repeat check, then sent to all, the guest too).
    t_applying = !host, t_guests = host;
    Start(e.guid.data(), e.flag != 0);
    t_applying = t_guests = false;
    Note(host ? "a guest's quake started here" : "the host's quake played here", e.guid.data(), e.flag);
}

void Install() {
    const auto& a = game::Get();
    int n = 0;
    n += a.quake_start && hooks::Create("quake_start", reinterpret_cast<QuakeFn>(a.quake_start), &QuakeDetour, &g_quake);
    n += a.quake_start_far && hooks::Create("quake_start_far", reinterpret_cast<FarFn>(a.quake_start_far), &FarDetour, &g_far);
    n += a.quake_play && hooks::Create("quake_play", reinterpret_cast<PlayFn>(a.quake_play), &PlayDetour, &g_play);
    LOG("[quake] %d of 3 earthquake hooks made", n);
}

}  // namespace ds2coop::quakeprobe
