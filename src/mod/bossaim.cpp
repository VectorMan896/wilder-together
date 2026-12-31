#include "mod/bossaim.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <mutex>

#include "mod/game.hpp"

namespace ds2coop::bossaim {
namespace {
// What content id 0 leads to: the DSPlayerInfoService of this game's player. Its place, its box, its entity, the point that is looked at.
constexpr std::size_t kRecordSize = 0x570, kPlace = 0x10, kBox = 0x50, kEntity = 0x88, kLookAt = 0x2D0;
// Where the boss keeps the ids it asks for: its gestures' three targets, and the target its NPC ejectors (tar, blasts) take over.
constexpr std::size_t kGestureSize = 0x4A0, kAiTargets = 0x4D00, kTargetsFrom = 0x340, kTargetsTo = 0x3C0;

std::atomic<bool> g_on{false};
std::atomic<unsigned> g_answers{0}, g_shots{0};
std::mutex g_lock;
Aim g_aim;                    // under g_lock
const char* g_spit = nullptr;  // under g_lock: the AI's own object with the target of what it spits
unsigned long long g_ms = 0;  // under g_lock

bool In(const void* p, const void* from, std::size_t size) {
    return from && reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(from) < size;
}

// Functions only this kind of boss has: its threats (0x18D4F90 to 0x18D6C7E), what it aims an attack at, its distance, its target's speed.
bool ItsCode(const void* caller) {
    const auto& a = game::Get();
    return In(caller, a.catcher_threat, 0x1CEE) || In(caller, a.catcher_attack, 0x6AA) || In(caller, a.catcher_facts, 0x560) || In(caller, a.catcher_planner, 0x5B0);
}
}  // namespace

void Set(const Aim* aim) {
    const char* spit = nullptr;
    if (aim && aim->ai) game::ReadMemory(aim->ai + kAiTargets, &spit, sizeof(spit));
    std::lock_guard<std::mutex> l(g_lock);
    g_aim = aim ? *aim : Aim{}, g_spit = spit, g_ms = GetTickCount64();
    g_on = aim && aim->body;
}

char* Answer(char* own, const std::uint64_t* id, const void* caller) {
    if (!g_on.load(std::memory_order_relaxed) || !own || *id != 0) return own;
    const bool code = ItsCode(caller);
    Aim aim;
    bool shot = false;
    {
        std::lock_guard<std::mutex> l(g_lock);
        shot = g_spit && In(id, g_spit + kTargetsFrom, kTargetsTo - kTargetsFrom);
        if (!g_aim.body || GetTickCount64() - g_ms > 500 || (!code && !shot && !In(id, g_aim.gesture, kGestureSize))) return own;
        aim = g_aim;
    }
    // Your own record, moved to the body. The caller reads it at once and keeps none of it but the entity.
    alignas(16) thread_local char t_record[kRecordSize];
    std::memcpy(t_record, own, kRecordSize);
    double at[3];
    std::memcpy(at, own + kPlace, sizeof(at));
    const auto move = [&](std::size_t field, int points) {
        double p[6];
        std::memcpy(p, own + field, sizeof(double) * 3 * points);
        for (int i = 0; i < 3 * points; ++i) p[i] += aim.pos[i % 3] - at[i % 3];
        std::memcpy(t_record + field, p, sizeof(double) * 3 * points);
    };
    move(kPlace, 1), move(kBox, 2), move(kLookAt, 1);
    std::memcpy(t_record + kEntity, &aim.body, sizeof(aim.body));
    ++g_answers, g_shots += shot;
    return t_record;
}

unsigned Answers() { return g_answers; }
unsigned Shots() { return g_shots; }

}  // namespace ds2coop::bossaim
