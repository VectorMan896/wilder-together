#include "mod/scanprobe.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <set>
#include <utility>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::scanprobe {
namespace {

constexpr unsigned long long kWindowMs = 3000;
constexpr int kMaxLinesPerScan = 80, kMaxScans = 40, kMaxPieces = 24;
constexpr std::size_t kOutCount = 0x12000;  // the result array's count (i32), after 0x2400 Baggage* entries

using QueryFn = std::uint64_t(__fastcall*)(void* mgr, void* out, std::uint16_t area, const void* center, float radius,
                                           float f2, std::uint32_t flags, std::uint8_t b);
QueryFn g_query = nullptr;
std::atomic<unsigned long long> g_until{0};
std::atomic<int> g_scans_logged{0};
std::mutex g_mutex;
int g_lines = 0;
std::set<std::pair<std::uintptr_t, std::uint32_t>> g_detailed;  // (caller, flags) with pieces listed this scan
unsigned g_last_scans = 0;
bool g_have_last = false;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

void LogCall(std::uintptr_t rva, void* out, std::uint16_t area, const void* center, float radius, float f2,
             std::uint32_t flags, std::uint8_t b) {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_lines >= kMaxLinesPerScan) return;
    const int n = Rd<std::int32_t>(out, kOutCount);
    const double c[3] = {Rd<double>(center, 0), Rd<double>(center, 8), Rd<double>(center, 16)};
    int in_slot = 0;
    for (int i = 0; i < n && i < 0x2400; ++i) {
        const void* bg = Rd<const void*>(out, 8 * i);
        if (Rd<std::uint64_t>(bg, 0x98)) ++in_slot;
    }
    ++g_lines;
    LOG("[scanq] DS2.exe+%llX flags %08X area %04X b %u radius %.1f/%.1f at %.1f %.1f %.1f: %d piece(s), %d in a "
        "carrier slot", static_cast<unsigned long long>(rva), flags, area, b, radius, f2, c[0], c[1], c[2], n, in_slot);
    if (!n || !g_detailed.insert({rva, flags}).second) return;
    for (int i = 0; i < n && i < kMaxPieces && g_lines < kMaxLinesPerScan; ++i, ++g_lines) {
        const char* bg = Rd<const char*>(out, 8 * i);
        const void* item = Rd<const void*>(bg, 0x38);
        LOG("[scanq]   %p id %u name %u state %u slot %p flags %08X at %.1f %.1f %.1f", static_cast<const void*>(bg),
            Rd<std::uint32_t>(bg, 0x18), Rd<std::uint32_t>(item, 0x44), Rd<std::uint8_t>(bg, 0x83),
            Rd<void*>(bg, 0x98), Rd<std::uint32_t>(bg, 0xE8), Rd<double>(bg, 0x40), Rd<double>(bg, 0x48),
            Rd<double>(bg, 0x50));
    }
}

std::uint64_t __fastcall QueryDetour(void* mgr, void* out, std::uint16_t area, const void* center, float radius,
                                     float f2, std::uint32_t flags, std::uint8_t b) {
    const std::uintptr_t ret = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const std::uint64_t r = g_query(mgr, out, area, center, radius, f2, flags, b);
    if (GetTickCount64() < g_until.load(std::memory_order_relaxed)) {
        static const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        __try {
            LogCall(ret - image, out, area, center, radius, f2, flags, b);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return r;
}

}  // namespace

void Install() {
    void* q = game::Get().baggage_range_query;
    const bool ok = q && hooks::Create("baggage_range_query", reinterpret_cast<QueryFn>(q), &QueryDetour, &g_query);
    LOG("[scanq] probe %s: the baggage range queries are logged for 3 s after each of your scans (issue #39, log only)",
        ok ? "on" : "off (no address)");
}

void NoteScans(unsigned scans) {
    if (g_have_last && scans != g_last_scans && g_scans_logged.fetch_add(1) < kMaxScans) {
        {
            std::lock_guard<std::mutex> l(g_mutex);
            g_lines = 0;
            g_detailed.clear();
        }
        LOG("[scanq] you scanned: the queries of the next 3 s follow");
        g_until.store(GetTickCount64() + kWindowMs);
    }
    g_last_scans = scans, g_have_last = true;
}

}  // namespace ds2coop::scanprobe
