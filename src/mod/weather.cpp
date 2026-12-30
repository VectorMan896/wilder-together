#include "mod/weather.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "mod/ability_rules.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "net/weather.hpp"
#include "net/roster.hpp"

namespace ds2coop::weather {
namespace {

// DSWeatherManager (docs/re/weather.md)
constexpr std::size_t kEntries = 0x8C0;   // 4 slots x 64 regions x 0x60 bytes
constexpr std::size_t kEntrySize = 0x60;
constexpr std::size_t kSlot = 0x68C0;     // int: the current slot
constexpr std::size_t kTimers = 0x68C4;   // floats +0x68C4..+0x68D8 (ResetForecastTime: +0x68C4 = 30.0)
constexpr std::size_t kFlags = 0x6B44;    // bytes +0x6B44, +0x6B45 (reset), +0x6B50 (a script setter)
constexpr int kRegions = 64;
constexpr unsigned long long kEveryMs = 10000;
constexpr int kMaxCalls = 2000;           // setter calls logged per run (repeats are not logged)

const char* const kForecast[] = {"Rainy", "Cloudy", "Average", "RainyOnly", "CloudyOnly", "HeavyRainOnly",
                                 "SunnyOnly", "RainyNotHeavyRain", "AverageNotHeavyRain", "RainyForMule",
                                 "AverageForMule", "CloudyForMule", "RainyNotHeavyRainForMule"};
const char* Forecast(unsigned v) { return v < sizeof(kForecast) / sizeof(*kForecast) ? kForecast[v] : "?"; }

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

std::atomic<int> g_calls{0};
bool Count() { return g_calls.fetch_add(1) < kMaxCalls; }

// The manager global: reset_forecast begins with mov rax,[rip+disp32] (48 8B 05), read in Install BEFORE the hook
// overwrites those bytes (2026-12-12, ab8a85b: read after, it never found the manager).
const void* g_manager_global = nullptr;
char* Manager() { return g_manager_global ? Rd<char*>(g_manager_global, 0) : nullptr; }

// Repeats are not logged: on loading the game sets every region's forecast several times and calls ResetForecastTime
// about 200 times in a second (ab8a85b, 00:13:32-41). Direct calls are logged when a region's type changes; resets
// are counted and logged with the state.
std::atomic<int> g_last_direct[256];
std::atomic<int> g_resets[2];

// ---- the setters (none take float arguments: pass-through as integers) ----
using ResetFn = void(__fastcall*)(std::uint8_t);
using DirectFn = void(__fastcall*)(std::uint8_t region, std::uint8_t type);
using ByNameFn = void(__fastcall*)(const char* region, int type);
using DirectTypeFn = void(__fastcall*)(std::uint8_t region, int a, int b, int c, int d, int e, int f, int g, int h);
using DirectExFn = void(__fastcall*)(std::uint16_t a, std::uint8_t b, std::uint8_t c);
ResetFn g_reset = nullptr;
DirectFn g_direct = nullptr;
ByNameFn g_by_name = nullptr;
DirectTypeFn g_direct_type = nullptr;
DirectExFn g_direct_ex = nullptr;

void __fastcall ResetDetour(std::uint8_t a) {
    g_resets[a ? 1 : 0].fetch_add(1);
    g_reset(a);
}
void __fastcall DirectDetour(std::uint8_t region, std::uint8_t type) {
    if (g_last_direct[region].exchange(type + 1) != type + 1 && Count())
        LOG("[weather] script: SetForecastTypeOfRegionDirect(region %u, %u %s)", region, type, Forecast(type));
    g_direct(region, type);
}
void __fastcall ByNameDetour(const char* region, int type) {
    if (Count()) {
        char name[64] = "?";
        if (region) {
            game::ReadMemory(region, name, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
        }
        LOG("[weather] script: SetForecastTypeOfRegion(\"%s\", %d %s)", name, type, Forecast(static_cast<unsigned>(type)));
    }
    g_by_name(region, type);
}
void __fastcall DirectTypeDetour(std::uint8_t region, int a, int b, int c, int d, int e, int f, int g, int h) {
    if (Count())
        LOG("[weather] script: SetDirectWeatherTypeOfRegion(region %u, %d %d %d %d %d %d %d %d)", region, a, b, c, d, e,
            f, g, h);
    g_direct_type(region, a, b, c, d, e, f, g, h);
}
void __fastcall DirectExDetour(std::uint16_t a, std::uint8_t b, std::uint8_t c) {
    if (Count()) LOG("[weather] script: SetForecastTypeOfRegionDirectEx(%u, %u, %u)", a, b, c);
    g_direct_ex(a, b, c);
}

// ---- the state ----
using RegionFn = int(__fastcall*)();
int PlayerRegion() {
    void* fn = game::Get().weather_region_of_player;
    if (!fn) return -1;
    __try {
        return reinterpret_cast<RegionFn>(fn)() & 0xFF;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -2;
    }
}

std::string g_last_table;
int g_last_slot = -1, g_last_region = -1;
unsigned long long g_next_ms = 0;
bool g_told_missing = false;

void Snapshot(unsigned long long now) {
    char* mgr = Manager();
    if (!mgr) {
        if (!g_told_missing) LOG("[weather] no weather manager yet (or its address is missing)"), g_told_missing = true;
        return;
    }
    g_told_missing = false;
    if (const int r0 = g_resets[0].exchange(0), r1 = g_resets[1].exchange(0); r0 || r1)
        LOG("[weather] script: ResetForecastTime called %d time(s) with 1, %d with 0 since the last line", r1, r0);
    const int slot = Rd<int>(mgr, kSlot);
    const int region = PlayerRegion();
    // the current slot's 64 forecast types, as hex digits
    std::string table;
    if (slot >= 0 && slot < 4)
        for (int r = 0; r < kRegions; ++r) {
            const unsigned t = Rd<std::uint8_t>(mgr, kEntries + (static_cast<std::size_t>(slot) * kRegions + r) * kEntrySize);
            table += t < 16 ? "0123456789ABCDEF"[t] : '?';
        }
    const bool changed = table != g_last_table || slot != g_last_slot || region != g_last_region;
    if (!changed && now < g_next_ms) return;
    g_next_ms = now + kEveryMs;
    float tm[6];
    for (int i = 0; i < 6; ++i) tm[i] = Rd<float>(mgr, kTimers + 4 * i);
    LOG("[weather] %s: manager %p slot %d, timers %.2f %.2f %.2f %.2f %.2f %.2f, flags %02X %02X %02X; your region %d",
        changed ? "changed" : "10 s", static_cast<void*>(mgr), slot, tm[0], tm[1], tm[2], tm[3], tm[4], tm[5],
        Rd<std::uint8_t>(mgr, kFlags), Rd<std::uint8_t>(mgr, kFlags + 1), Rd<std::uint8_t>(mgr, 0x6B50), region);
    if (table != g_last_table) LOG("[weather]   forecast per region (slot %d, region 0 first): %s", slot, table.c_str());
    if (region > 0 && region < kRegions && slot >= 0 && slot < 4) {
        const char* e = mgr + kEntries + (static_cast<std::size_t>(slot) * kRegions + region) * kEntrySize;
        std::uint8_t b[kEntrySize] = {};
        game::ReadMemory(e, b, sizeof(b));
        char hex[kEntrySize * 3 + 1];
        for (std::size_t i = 0; i < kEntrySize; ++i) std::snprintf(hex + 3 * i, 4, "%02X ", b[i]);
        LOG("[weather]   region %d entry (%s): %s", region, Forecast(b[0]), hex);
    }
    g_last_table = table, g_last_slot = slot, g_last_region = region;
}

// ---- the sync ----
constexpr unsigned long long kStaleMs = 10000;  // a host entry older than this is not applied
constexpr float kWindowSlack = 30.0f;           // game seconds a window may be off before it is written again
constexpr int kMaxSyncLogs = 60;
int g_sync_logs = 0;
unsigned long long g_sync_logged_ms = 0;
bool g_write_failed = false;

net::WeatherEntry* EntryAt(char* mgr, int map, int region) {
    return reinterpret_cast<net::WeatherEntry*>(
        mgr + kEntries + (static_cast<std::size_t>(map) * kRegions + region) * kEntrySize);
}

// Every reader gets its own result buffer. Keep the original grid, forecast
// and all of the game's blending and shelter logic intact.
using SampleFn = float*(__fastcall*)(void*, float*, float*);
SampleFn g_sample{};
struct Patch {
    abilities::Shower area;
    void* manager{};
    int map{};
    LONG hits{}, changed{};  // counted by any thread that samples
};
std::array<Patch, net::kMaxPlayers + 1> g_patches;
SRWLOCK g_patch_lock = SRWLOCK_INIT;
std::atomic<bool> g_active{};

float* __fastcall SampleDetour(void* mgr, float* out, float* uv) {
    if (!g_active.load(std::memory_order_relaxed)) return g_sample(mgr, out, uv);
    // The game rescales uv in place, so save these two before the call.
    const float u = uv[0], v = uv[1];
    float* result = g_sample(mgr, out, uv);
    if (result != out || !TryAcquireSRWLockShared(&g_patch_lock)) return result;
    const auto now = GetTickCount64();
    for (auto& patch : g_patches) {
        if (patch.manager != mgr || !patch.area.Covers(u, v, now)) continue;
        const float wet = abilities::Shower::Wet(out[2]);
        if (wet < out[2]) {
            out[2] = wet;
            InterlockedIncrement(&patch.changed);
        }
        InterlockedIncrement(&patch.hits);
    }
    ReleaseSRWLockShared(&g_patch_lock);
    return result;
}

void ExpireShowers(char* mgr, unsigned long long now) {
    if (!g_active.load()) return;
    const auto state = game::ReadGameState();
    const int map = mgr && state.known && !state.loading && !state.cutscene && !game::PrivateRoom(state)
                      ? Rd<int>(mgr, kSlot) : -1;
    bool active = false;
    std::array<Patch, g_patches.size()> ended{};
    AcquireSRWLockExclusive(&g_patch_lock);
    for (std::size_t i = 0; i < g_patches.size(); ++i) {
        auto& p = g_patches[i];
        if (!p.manager) continue;
        if (p.manager != mgr || p.map != map || now >= p.area.until) {
            ended[i] = p;
            p = {};
        } else active = true;
    }
    g_active.store(active);
    ReleaseSRWLockExclusive(&g_patch_lock);
    for (const auto& p : ended)
        if (p.manager)
            LOG("[weather] shower ended on map %d, %ld live samples in range, %ld changed", p.map, p.hits, p.changed);
}

void SendHost(char* mgr) {
    const int map = Rd<int>(mgr, kSlot);
    if (map < 0 || map > 3) {
        session::SetHostWeather({});
        return;
    }
    std::vector<net::WeatherEntry> table(kRegions);
    for (int r = 0; r < kRegions; ++r)
        if (!game::ReadMemory(EntryAt(mgr, map, r), table[r].data(), kEntrySize)) {
            session::SetHostWeather({});
            return;
        }
    session::SetHostWeather(net::EncodeWeather(static_cast<std::uint8_t>(map), Rd<float>(mgr, kTimers + 4), table));
}

float F(const net::WeatherEntry& e, std::size_t off) {
    float f;
    std::memcpy(&f, e.data() + off, 4);
    return f;
}

void ApplyHost(char* mgr, unsigned long long now) {
    static std::array<session::HostWeatherRegion, net::kWeatherRegions> host;
    if (g_write_failed || !session::PartnerConnected() || !session::HostWeather(&host)) return;
    const int map = Rd<int>(mgr, kSlot);
    const float mine = Rd<float>(mgr, kTimers + 4);  // this world's game seconds
    const int yours = PlayerRegion();
    int written = 0, other_map = 0, region_written = -1;
    char which[160] = "";
    for (int r = 0; r < kRegions; ++r) {
        const session::HostWeatherRegion& h = host[r];
        if (!h.have || now - h.received_ms > kStaleMs) continue;
        if (h.map != map) {
            ++other_map;
            continue;
        }
        // the host's window in this world's seconds: as far into it as the host was, plus the time since it came
        const float shift = mine - (h.host_seconds + (now - h.received_ms) / 1000.0f);
        net::WeatherEntry want = h.entry;
        const float start = F(want, 4) + shift, end = F(want, 8) + shift;
        std::memcpy(want.data() + 4, &start, 4);
        std::memcpy(want.data() + 8, &end, 4);
        net::WeatherEntry have{};
        if (!game::ReadMemory(EntryAt(mgr, map, r), have.data(), kEntrySize)) continue;
        const bool same = std::memcmp(have.data(), want.data(), 4) == 0 &&
                          std::memcmp(have.data() + net::kWeatherTimeline, want.data() + net::kWeatherTimeline,
                                      kEntrySize - net::kWeatherTimeline) == 0 &&
                          std::fabs(F(have, 4) - start) <= kWindowSlack && std::fabs(F(have, 8) - end) <= kWindowSlack;
        if (same) continue;
        if (!game::WriteMemory(EntryAt(mgr, map, r), want.data(), kEntrySize)) {
            g_write_failed = true;
            LOG("[weather] writing the host's weather faulted: this world's weather is left alone from now on");
            return;
        }
        ++written;
        const std::size_t len = std::strlen(which);
        if (len < sizeof(which) - 12)
            std::snprintf(which + len, sizeof(which) - len, "%s%d:%s>%s", len ? " " : "", r,
                          Forecast(have[0]), Forecast(want[0]));
        if (r == yours) region_written = r;
    }
    if ((written || other_map) && g_sync_logs < kMaxSyncLogs && (written || now - g_sync_logged_ms > 30000)) {
        ++g_sync_logs, g_sync_logged_ms = now;
        if (written)
            LOG("[weather] sync: %d region(s) set to the host's (map %d%s): %s", written, map,
                region_written >= 0 ? ", yours among them" : "", which);
        else
            LOG("[weather] sync: the host is on another map (%d regions of map %u, you are on map %d): left alone",
                other_map, unsigned(host[0].map), map);
    }
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    if (const auto* fn = static_cast<const unsigned char*>(a.weather_reset_forecast);
        fn && fn[0] == 0x48 && fn[1] == 0x8B && fn[2] == 0x05) {
        std::int32_t disp;
        std::memcpy(&disp, fn + 3, 4);
        g_manager_global = fn + 7 + disp;
    }
    if (!g_manager_global) LOG("[weather] the manager global was not found: no state lines");
    if (!a.weather_sample || !hooks::Create("weather_sample", reinterpret_cast<SampleFn>(a.weather_sample), &SampleDetour, &g_sample))
        LOG("[weather] live rain unavailable");
    int n = 0;
    n += a.weather_reset_forecast && hooks::Create("weather_reset_forecast", reinterpret_cast<ResetFn>(a.weather_reset_forecast), &ResetDetour, &g_reset);
    n += a.weather_set_forecast_direct && hooks::Create("weather_set_forecast_direct", reinterpret_cast<DirectFn>(a.weather_set_forecast_direct), &DirectDetour, &g_direct);
    n += a.weather_set_forecast && hooks::Create("weather_set_forecast", reinterpret_cast<ByNameFn>(a.weather_set_forecast), &ByNameDetour, &g_by_name);
    n += a.weather_set_direct_type && hooks::Create("weather_set_direct_type", reinterpret_cast<DirectTypeFn>(a.weather_set_direct_type), &DirectTypeDetour, &g_direct_type);
    n += a.weather_set_direct_ex && hooks::Create("weather_set_direct_ex", reinterpret_cast<DirectExFn>(a.weather_set_direct_ex), &DirectExDetour, &g_direct_ex);
    LOG("[weather] probe on (log only): %d of 5 setters hooked; the state every 10 s and on change", n);
}

bool Rain(int player, const double pos[3], int map, unsigned long long ms) {
    char* mgr = Manager();
    const auto state = game::ReadGameState();
    if (!g_sample || !mgr || !state.known || state.loading || state.cutscene || game::PrivateRoom(state) ||
        player < -1 || player >= net::kMaxPlayers || map < 0 || map > 3 || Rd<int>(mgr, kSlot) != map) return false;
    Patch p;
    p.manager = mgr;
    p.map = map;
    if (!p.area.Begin(GetTickCount64(), ms, pos, Rd<double>(mgr, 0x10), Rd<double>(mgr, 0x18),
                      Rd<float>(mgr, 0x80), Rd<float>(mgr, 0x84), Rd<float>(mgr, 0x90), Rd<float>(mgr, 0x94),
                      Rd<int>(mgr, 0x48), Rd<int>(mgr, 0x4C))) return false;
    AcquireSRWLockExclusive(&g_patch_lock);
    g_patches[player + 1] = p;
    g_active.store(true);
    ReleaseSRWLockExclusive(&g_patch_lock);
    LOG("[weather] shower armed on map %d for %llu ms at %.1f %.1f (grid %.2f %.2f)", map, ms, pos[0], pos[1], p.area.x, p.area.y);
    return true;
}

int ActiveMap() {
    char* mgr=Manager();
    return mgr ? Rd<int>(mgr,kSlot) : -1;
}

bool RainHere(const double pos[3], unsigned long long ms, int* region, int* map) {
    char* mgr = Manager();
    *region = std::max(PlayerRegion(), 0);
    *map = mgr ? Rd<int>(mgr, kSlot) : -1;
    return Rain(-1, pos, *map, ms);
}

void Tick(unsigned long long now_ms) {
    ExpireShowers(Manager(), now_ms);
    static unsigned long long s_next = 0;  // read once a second (a change is logged within a second)
    if (now_ms < s_next) return;
    s_next = now_ms + 1000;
    Snapshot(now_ms);
    if (!session::Active()) return;
    char* mgr = Manager();
    const game::GameState gs = game::ReadGameState();
    if (!mgr || gs.loading) return;
    if (session::MyPlayer() == 0)
        SendHost(mgr);
    else if (session::MyPlayer() > 0)
        ApplyHost(mgr, now_ms);
}

}  // namespace ds2coop::weather
