#include "mod/handprobe.hpp"
#include "mod/hand_windows.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <algorithm>
#include <vector>
#include <map>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#include <deque>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/combatprobe.hpp"
#include "mod/motion.hpp"

namespace ds2coop::handprobe {
namespace {

using AttachFn = void(__fastcall*)(void* part, const void* helper, void* parent, const void* helper2, const void* mat,
                                   int mode);
AttachFn g_attach = nullptr;
std::atomic<int> g_logged{0};
std::atomic<void*> g_you{nullptr};
HandWindows g_windows;  // g_mutex, including the weapon ID and timestamp together
constexpr int kMaxLogged = 300;

std::mutex g_mutex;
std::unordered_set<std::uintptr_t> g_seen;  // part ^ helper first bytes ^ caller: each attach kind logged once

void Note(void* part, const void* helper, int mode) {
    const char* cls = game::ClassName(part);
    unsigned id = 0;
    bool hand = false;
    if (cls && std::strcmp(cls, ".?AVDSWeaponEntity@@") == 0) {
        const char* def = nullptr;
        game::ReadMemory(static_cast<char*>(part) + 0x2180, &def, sizeof(def));
        std::uint16_t v = 0;
        unsigned char want[16] = {}, got[16] = {};
        if (def && game::ReadMemory(def + 0x20, &v, 2)) id = v;
        hand = def && game::ReadMemory(def + 0x136, want, 16) && game::ReadMemory(helper, got, 16) &&
               std::memcmp(want, got, 16) == 0;
    }
    // The stack census is deduplicated and capped. It must not suppress
    // another equip of the same weapon or overwrite a pending window.
    if (hand) {
        std::lock_guard<std::mutex> l(g_mutex);
        g_windows.Add(GetTickCount64(), id);
    }
    if (g_logged.load(std::memory_order_relaxed) >= kMaxLogged) return;
    void* frames[10] = {};
    const USHORT n = RtlCaptureStackBackTrace(2, 8, frames, nullptr);
    std::uint64_t joint[2]{};
    if (helper) game::ReadMemory(helper, joint, sizeof(joint));
    {
        std::lock_guard<std::mutex> l(g_mutex);
        const std::uintptr_t key = reinterpret_cast<std::uintptr_t>(part) * 31 ^ static_cast<std::uintptr_t>(joint[0] ^ joint[1]) ^
                                   (n ? reinterpret_cast<std::uintptr_t>(frames[0]) << 1 : 0);
        if (g_seen.size() >= 4096 || !g_seen.insert(key).second) return;
    }
    g_logged.fetch_add(1);
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    std::string chain;
    char b[24];
    for (USHORT i = 0; i < n; ++i) {
        const auto a = reinterpret_cast<std::uintptr_t>(frames[i]);
        std::snprintf(b, sizeof(b), " %llX", static_cast<unsigned long long>(a >= base && a - base < 0x10000000 ? a - base : a));
        chain += b;
    }
    // Same streamed part lookup as puppet::PartResource. Keep the values,
    // never a pointer to a temporary case, handle or piece of debris.
    auto field = [](const void* p, std::size_t offset) -> const char* {
        const char* value = nullptr;
        return p && game::ReadMemory(static_cast<const char*>(p) + offset, &value, sizeof(value)) ? value : nullptr;
    };
    const char* resource = field(field(field(part, 0x68), 0), 0x20);
    std::uint64_t guid[2]{};
    if (resource) game::ReadMemory(resource + 0x10, guid, sizeof(guid));
    LOG("[hand] attached to you: %s (%p), weapon id %u, %s, mode %d; from%s; helper %016llX%016llX resource %016llX%016llX",
        cls ? cls : "?", part, id, hand ? "to its hand helper (now held)" : "to another helper", mode, chain.c_str(),
        joint[0], joint[1], guid[0], guid[1]);
}

void __fastcall AttachDetour(void* part, const void* helper, void* parent, const void* helper2, const void* mat, int mode) {
    if (parent && parent == g_you.load(std::memory_order_relaxed)) Note(part, helper, mode);
    g_attach(part, helper, parent, helper2, mat, mode);
}

}  // namespace

struct Rise {
    unsigned long long ms;
    std::uint16_t index;
};
std::deque<Rise> g_rises;            // game thread only
std::uint32_t g_rise_hash = 0;
int g_window_logs = 0;

// [anim] every animation bool of yours that rises: its first 4 rises by name, then a count every 2 minutes (falls,
// climbing, BB, the spray, fights... for the solo "use everything" test: what the copies should play).
std::map<std::string, unsigned> g_anim_counts;
unsigned long long g_anim_summary_ms = 0;
int g_anim_lines = 0;

void NoteAnim(std::uint32_t hash, std::uint16_t index, unsigned long long now) {
    char name[64];
    game::AnimVarName(hash, index, name, sizeof(name));
    if (std::strcmp(name, "Is_Melee_Attack") == 0) combatprobe::Melee("Is_Melee_Attack", nullptr);
    const unsigned n = ++g_anim_counts[name];
    if (n <= 4 && g_anim_lines++ < 3000) {
        game::WorldTransform t{};
        void* me = You();
        const bool pos = me && game::GetWorldTransform(me, &t);
        LOG("[anim] rose: %s (%u)%s", name, n,
            pos ? (" at " + std::to_string(int(t.pos[0])) + " " + std::to_string(int(t.pos[1])) + " " +
                   std::to_string(int(t.pos[2]))).c_str()
                : "");
    }
    if (now - g_anim_summary_ms >= 120000) {
        g_anim_summary_ms = now;
        std::vector<std::pair<unsigned, std::string>> top;
        for (const auto& [k, v] : g_anim_counts) top.push_back({v, k});
        std::sort(top.rbegin(), top.rend());
        std::string line;
        for (std::size_t i = 0; i < top.size() && i < 40; ++i) line += " " + top[i].second + " " + std::to_string(top[i].first) + ";";
        LOG("[anim] rises so far (%zu names, the 40 most):%s", g_anim_counts.size(), line.c_str());
    }
}

void NoteRises(const net::PulseSet& rises, std::uint32_t hash, unsigned long long now) {
    if (hash != g_rise_hash) {
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_rise_hash) g_windows.Clear();
        g_rises.clear();
        g_rise_hash = hash;
    }
    for (std::size_t w = 0; w < rises.size(); ++w)
        for (std::uint64_t bits = rises[w]; bits; bits &= bits - 1) {
            unsigned long i;
            _BitScanForward64(&i, bits);
            g_rises.push_back({now, static_cast<std::uint16_t>(w * 64 + i)});
            NoteAnim(hash, static_cast<std::uint16_t>(w * 64 + i), now);
        }
    while (!g_rises.empty() && (now - g_rises.front().ms > 9000 || g_rises.size() > 2000)) g_rises.pop_front();
    while (g_window_logs < 40) {
        HandWindows::Equip equip{};
        {
            std::lock_guard<std::mutex> l(g_mutex);
            if (!g_windows.Take(now, &equip)) break;
        }
        const auto hand = equip.ms;
        ++g_window_logs;
        std::string line;
        char b[96];
        for (const Rise& r : g_rises) {
            if (r.ms + 3000 < hand || r.ms > hand + 3000) continue;
            char name[64];
            game::AnimVarName(hash, r.index, name, sizeof(name));
            std::snprintf(b, sizeof(b), " %s (%+.2f s);", name, (static_cast<double>(r.ms) - static_cast<double>(hand)) / 1000.0);
            if (line.size() < 3500) line += b;
        }
        LOG("[hand] weapon id %u reached your hand; animation bools that rose 3 s around it:%s", equip.id,
            line.empty() ? " none" : line.c_str());
    }
}

void NoteYou(void* entity) { g_you.store(entity, std::memory_order_relaxed); }
void* You() { return g_you.load(std::memory_order_relaxed); }

void Install() {
    const auto& a = game::Get();
    const bool ok = a.equip_attach_helper &&
                    hooks::Create("equip_attach_helper", reinterpret_cast<AttachFn>(a.equip_attach_helper), &AttachDetour, &g_attach);
    LOG("[hand] attach watch %s", ok ? "made" : "not made (address missing)");
}

}  // namespace ds2coop::handprobe
