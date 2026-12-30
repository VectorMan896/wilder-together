#include "mod/dirt.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"

namespace ds2coop::game {

namespace {

// DSPlayerMeshPaintComponent (docs/re/suit-dirt.md): +0x30 its resource (+0x2C4 f32 the maximum power, +0x1C8 the
// sphere configs, 0x20 each: +0 u8 enabled), the records at +0x4740 + (type * 24 + sphere) * 0x50 (+0xC f32 power),
// +0x2B0 the DSPlayerParamComponent, +0x2A8 / +0x2B8 the paint target (entity+0xD8, DynamicMeshPaintComponent),
// +0x156 target ready, +0x155 the head is there (without it its spheres 2 and 6 wait for ever, 0xEBD56A), +0x15D the suit
// (EDSPlayerModelType, 9 none: which parts besides the suit's body are painted, 0xEBB3B0), +0x154 the lists of model parts are out of date, +0x2A5 brushes pending, +0x3730 + sphere * 0xB0 +
// mode a sphere's pending flags.
// The body's own update (which paints from the world and flushes) is muted: brushes and flushes are made here.
constexpr std::size_t kRes = 0x30, kMaxPower = 0x2C4, kSphereCfg = 0x1C8, kSphereCfgSize = 0x20;
constexpr std::size_t kRecords = 0x4740, kRecordSize = 0x50, kPower = 0xC;
constexpr std::size_t kParamComp = 0x2B0, kTargetHolder = 0x2A8, kTarget = 0x2B8;
constexpr std::size_t kHeadReady = 0x155, kSuitKind = 0x15D;
constexpr std::size_t kReady = 0x156, kPartsOld = 0x154, kPending = 0x2A5, kSphereFlags = 0x3730, kSphereStride = 0xB0;
constexpr std::size_t kTypes = net::kDirtTypes, kSpheres = net::kDirtSpheres;
constexpr int kMaxBrushes = 96;  // per apply: the rest waits for the next one
constexpr int kMaxFlushes = 50;

using PaintSphereFn = bool(__fastcall*)(void* comp, int sphere, std::uint8_t flag, const float* offset,
                                        std::uint8_t type, int mode, float power, std::uint8_t unused);
using WashFn = void(__fastcall*)(void* comp, int sphere, int type, std::uint8_t flag);
using FlushFn = bool(__fastcall*)(void* comp);
using ReadyFn = bool(__fastcall*)(void* component);

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

bool Have() {
    const auto& a = Get();
    return a.paint_sphere && a.paint_flush && a.paint_parts && a.component_ready_a && a.component_ready_b;
}

// The component, its resource's maximum power and its sphere configs; false if any is missing.
bool Parts(void* player, char** comp, float* max, const char** cfg) {
    *comp = static_cast<char*>(FindComponent(player, "DSPlayerMeshPaintComponent"));
    if (!*comp || !IsClass(*comp, "DSPlayerMeshPaintComponent")) return false;
    const char* res = Read<const char*>(*comp, kRes);
    *max = Read<float>(res, kMaxPower);
    *cfg = Read<const char*>(res, kSphereCfg);
    return res && *cfg && std::isfinite(*max) && *max > 0;
}

// Per body slot (game::CurrentBodySlot): one shared record would make two bodies forget each other every frame.
struct Applied {
    void* body = nullptr;
    unsigned long long ms = 0;
    std::uint32_t seq = 0;
    PaintTarget target;
    int repaints = 0;
    bool target_logged = false, not_ready_logged = false, parts_logged = false;
    net::Dirt last;                 // the check below: what it is to look like, and since when
    unsigned long long since = 0;
};
Applied g_applied[bodies::kSlots];
Applied& St() { return g_applied[CurrentBodySlot()]; }
bool g_missing_logged = false;
int g_apply_logs = 0;
unsigned long long g_apply_log_ms = 0;

// The body's paint target, set up as the muted update would (0xEA7B7B..0xEA7BF5). False if not ready yet.
bool EnsureTarget(void* body, char* comp) {
    if (!Read<void*>(comp, kParamComp)) {
        void* param = FindComponent(body, "DSPlayerParamComponent");
        if (!param) return false;
        std::memcpy(comp + kParamComp, &param, sizeof(param));
    }
    char* x = Read<char*>(body, 0xD8);
    char* r = Read<char*>(x, 0x30);
    if (!x || !r || Read<std::uint8_t>(r, 0xB0)) return false;
    void* dmp = FindComponent(body, "DynamicMeshPaintComponent");
    if (!dmp) return false;
    const PaintTarget target{r, x, dmp};
    if (target == St().target && comp[kReady] && Read<void*>(comp, kTarget) == dmp &&
        Read<void*>(comp, kTargetHolder) == x) return true;
    std::memcpy(comp + kTargetHolder, &x, sizeof(x));
    std::memcpy(comp + kTarget, &dmp, sizeof(dmp));
    comp[kReady] = reinterpret_cast<ReadyFn>(Get().component_ready_a)(dmp) &&
                   reinterpret_cast<ReadyFn>(Get().component_ready_b)(dmp);
    // Another suit's model has its own, clean paint, but the records still said it was painted: they start at 0 again,
    // so the whole dirt goes on it.
    if (comp[kReady]) {
        if (target.Replaces(St().target)) {
            for (std::size_t i = 0; i < kTypes * kSpheres; ++i) std::memset(comp + kRecords + i * kRecordSize + kPower, 0, 4);
            if (++St().repaints <= 20)
                LOG("[dirt] body %d paint target changed, repainting (same art: %s)", CurrentBodySlot(),
                    St().target.art == r ? "yes" : "no");
        }
        if (St().target != target) comp[kPartsOld] = 1;
        St().target = target;
    }
    if (!St().target_logged && comp[kReady]) {
        St().target_logged = true;
        LOG("[dirt] the body: target ready (component %p, param %p, target %p, holder %p)", comp,
            Read<void*>(comp, kParamComp), dmp, x);
    }
    return comp[kReady] != 0;
}

int Drain(char* comp) {
    int n = 0;
    for (; n < kMaxFlushes && comp[kPending]; ++n) reinterpret_cast<FlushFn>(Get().paint_flush)(comp);
    return n;
}

}  // namespace

// [R] 1.10.89, docs/re/suit-dirt.md: DSPlayerStreamingControlComponent (entity+0x5700) stays in state 3 (+0x68) until the paint
// component's +0x153 is set. Its update (0xEB34C0) sets that when the layer is ready, or when the seconds it counts at +0x130
// pass 60; both the suit's update and its own count, so 30 s. The count starts at 0 again with each suit.
void EndSuitWait(void* player, unsigned long long now) {
    static unsigned long long s_since = 0;
    static int s_logs = 0;
    const char* suit = Read<const char*>(player, 0x5700);
    if (!suit || Read<std::uint32_t>(suit, 0x68) != 3) {
        if (s_since && s_logs++ < 60) LOG("[dirt] your suit change was done %.1f s later", double(now - s_since) / 1000);
        s_since = 0;
        return;
    }
    char* comp = Read<char*>(suit, 0x60);
    if (!comp || !IsClass(comp, "DSPlayerMeshPaintComponent") || comp[0x153]) return;
    const float over = 61.f;
    if (Read<float>(comp, 0x130) < over) std::memcpy(comp + 0x130, &over, sizeof(over));
    if (s_since) return;
    s_since = now;
    if (s_logs < 60) LOG("[dirt] suit %u is on while you are hidden: its dirt layer is not waited for", Read<std::uint8_t>(suit, 0x6C));
}

bool ReadDirt(void* player, net::Dirt* out) {
    char* comp = nullptr;
    float max = 0;
    const char* cfg = nullptr;
    if (!player || !Parts(player, &comp, &max, &cfg)) return false;
    net::Dirt d;
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(player) + 0x2A8);
    EnterCriticalSection(lock);
    __try {
        for (std::size_t s = 0; s < kSpheres; ++s) {
            if (!cfg[s * kSphereCfgSize]) continue;
            for (std::size_t t = 0; t < kTypes; ++t) {
                float p = 0;
                std::memcpy(&p, comp + kRecords + (t * kSpheres + s) * kRecordSize + kPower, sizeof(p));
                d.level[t][s] = net::DirtLevel(p, max);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LeaveCriticalSection(lock);
        return false;
    }
    LeaveCriticalSection(lock);
    *out = d;
    return true;
}

// #16, log only: a copy looked dirty when its player was clean. Its own paint against its player's, per type (summed over the
// spheres, 255 = one full), and the spheres whose flush never ends. Both near 0 on a dirty copy: the dirt is not this paint.
void LogLevels(const char* comp, const char* cfg, float max, const net::Dirt& dirt, unsigned long long now) {
    static unsigned long long s_ms[bodies::kSlots] = {};
    unsigned long long& ms = s_ms[CurrentBodySlot()];
    if (now - ms < 30000) return;
    ms = now;
    char line[256] = {};
    int len = 0, stuck = 0;
    for (std::size_t t = 0; t < kTypes; ++t) {
        int theirs = 0;
        int ours = 0;
        for (std::size_t s = 0; s < kSpheres; ++s) {
            if (!cfg[s * kSphereCfgSize]) continue;
            theirs += dirt.level[t][s];
            ours += net::DirtLevel(Read<float>(comp, kRecords + (t * kSpheres + s) * kRecordSize + kPower), max);
        }
        if ((theirs || ours) && len < 220)
            len += std::snprintf(line + len, sizeof(line) - len, " type %d %d/%d", static_cast<int>(t), ours, theirs);
    }
    for (std::size_t s = 0; s < kSpheres; ++s)
        stuck += comp[kSphereFlags + s * kSphereStride] || comp[kSphereFlags + s * kSphereStride + 1];
    LOG("[dirt] body %d, copy/player:%s; %d sphere(s) pending", CurrentBodySlot(), len ? line : " both clean", stuck);
}

// The copy's own records against what its player told, once that has not changed for 6 s. They go up only when the game has painted.
// Light: what an even step of 1/255 with its tolerance lost before (under 0.15 of 15).
void CheckLight(const char* comp, const char* cfg, float max, const net::Dirt& dirt, unsigned long long now) {
    if (!dirt.SameAs(St().last) || !St().since) {
        St().last = dirt, St().since = now;
        return;
    }
    if (now - St().since < 6000) return;
    int light = 0, wrong = 0, type = -1, sphere = -1;
    float have = 0;
    for (std::size_t t = 0; t < kTypes; ++t)
        for (std::size_t s = 0; s < kSpheres; ++s) {
            const std::uint8_t level = dirt.level[t][s];
            if (!cfg[s * kSphereCfgSize] || !level || net::DirtPower(level, max) >= 0.15f) continue;
            ++light;
            const float h = Read<float>(comp, kRecords + (t * kSpheres + s) * kRecordSize + kPower);
            if (net::DirtMissing(level, h, max) != 0) ++wrong, type = static_cast<int>(t), sphere = static_cast<int>(s), have = h;
        }
    if (!light) return;
    if (wrong) selfcheck::Auto("dirt-light", false, "body %d: %d of %d light stains are not right; type %d on sphere %d has %.3f, not %.3f", CurrentBodySlot(), wrong,
                               light, type, sphere, have, net::DirtPower(dirt.level[type][sphere], max));
    else selfcheck::Auto("dirt-light", true, "body %d has all %d light stains of its player", CurrentBodySlot(), light);
}

void ApplyDirt(void* body, const net::Dirt& dirt, unsigned long long now) {
    if (!body) return;
    if (!Have()) {
        if (!g_missing_logged) g_missing_logged = true, LOG("[dirt] an address is missing: the body's suit stays clean");
        return;
    }
    const auto state = ReadGameState();
    if (!state.known || state.loading || state.cutscene || PrivateRoom(state) || (state.lo & (1ull << 30))) return;
    if (body != St().body) ForgetDirt(), St().body = body;
    if (dirt.seq == St().seq && now - St().ms < 250) return;
    St().ms = now, St().seq = dirt.seq;
    char* comp = nullptr;
    float max = 0;
    const char* cfg = nullptr;
    if (!Parts(body, &comp, &max, &cfg)) return;
    LogLevels(comp, cfg, max, dirt, now);
    alignas(16) static const float kZero[4] = {0, 0, 0, 0};
    int washes = 0, removes = 0, adds = 0, refused = 0, waiting = 0, drained = 0;
    std::uint16_t types = 0;
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    EnterCriticalSection(lock);
    __try {
        if (!EnsureTarget(body, comp)) {
            if (!St().not_ready_logged) St().not_ready_logged = true, LOG("[dirt] the body's paint target is not ready yet");
            return;
        }
        // Both come with messages that are muted on a copy (0xEB1FB1, 0xEB20C4): its boots and gloves stayed clean, and its head.
        // The flush still looks for the head's own paint, and passes over a head that has none.
        const auto suit = Read<std::uint8_t>(Read<void*>(body, 0x5700), 0x6C);
        if (suit <= 8 && static_cast<std::uint8_t>(comp[kSuitKind]) != suit) comp[kSuitKind] = static_cast<char>(suit), comp[kPartsOld] = 1, St().parts_logged = false;
        comp[kHeadReady] = 1;
        // The muted update also lists the model's parts (0xEA7C1A). Without the lists a flush raises the records and paints
        // nothing: every copy so far stayed clean. The game clears the flag once it has found them.
        if (comp[kPartsOld]) {
            reinterpret_cast<void(__fastcall*)(void*)>(Get().paint_parts)(comp);
            if (!St().parts_logged || !comp[kPartsOld]) {
                St().parts_logged = true;
                LOG("[dirt] body %d, parts to paint: %d, %d, %d, %d, more %d, %d, %d (suit kind %d)%s", CurrentBodySlot(), Read<int>(comp, 0x6D8),
                    Read<int>(comp, 0xADC), Read<int>(comp, 0xEE0), Read<int>(comp, 0x16E8), Read<int>(comp, 0x26F8), Read<int>(comp, 0x2AFC),
                    Read<int>(comp, 0x2F00), Read<std::uint8_t>(comp, kSuitKind),
                    comp[kPartsOld] ? ": not all found, not painted yet" : "");
            }
            if (comp[kPartsOld]) return;
        }
        drained = Drain(comp);
        // Removals first, then the adds; the types that clean others when added (blood 5, tar 6, snow 7, 11) last.
        static const std::uint8_t kOrder[kTypes] = {0, 1, 2, 3, 4, 8, 9, 10, 5, 6, 7, 11};
        for (int mode = 1; mode >= 0; --mode)
            for (std::size_t s = 0; s < kSpheres; ++s) {
                if (!cfg[s * kSphereCfgSize]) continue;
                if (comp[kSphereFlags + s * kSphereStride] || comp[kSphereFlags + s * kSphereStride + 1]) {
                    if (mode == 1) ++waiting;
                    continue;
                }
                for (std::uint8_t t : kOrder) {
                    if (washes + removes + adds >= kMaxBrushes) break;
                    float have = 0;
                    std::memcpy(&have, comp + kRecords + (t * kSpheres + s) * kRecordSize + kPower, sizeof(have));
                    if (!std::isfinite(have)) continue;
                    // Clean on their player: the game's own wash. The remove brush left stains, and none was made for a last bit
                    // under the tolerance (the owner, 2026-12-25: dirt in some places after washing).
                    if (mode == 1 && have > 0 && !dirt.level[t][s] && Get().paint_wash) {
                        reinterpret_cast<WashFn>(Get().paint_wash)(comp, static_cast<int>(s), t, 1);
                        types |= static_cast<std::uint16_t>(1u << t);
                        ++washes;
                        continue;
                    }
                    const float d = net::DirtMissing(dirt.level[t][s], have, max);
                    if (mode == 1 ? d >= 0 : d <= 0) continue;
                    if (!reinterpret_cast<PaintSphereFn>(Get().paint_sphere)(comp, static_cast<int>(s), 0, kZero, t,
                                                                             mode, mode ? -d : d, 0)) {
                        ++refused;
                        continue;
                    }
                    types |= static_cast<std::uint16_t>(1u << t);
                    ++(mode ? removes : adds);
                }
            }
        drained += Drain(comp);
        CheckLight(comp, cfg, max, dirt, now);
    } __finally {
        LeaveCriticalSection(lock);
    }
    if ((washes || removes || adds || refused) && (g_apply_logs < 40 || now - g_apply_log_ms >= 30000)) {
        ++g_apply_logs, g_apply_log_ms = now;
        LOG("[dirt] applied: %d washes, %d removes, %d adds (types %03X), %d flushes, %d refused, %d sphere(s) still pending",
            washes, removes, adds, types, drained, refused, waiting);
    }
}

void ForgetDirt() { St() = Applied{}; }

}  // namespace ds2coop::game
