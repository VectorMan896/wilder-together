#include "mod/motion.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "mod/bodies_logic.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"
#include "mod/selfcheck.hpp"

namespace ds2coop::game {

namespace {

using VelocityFn = float*(__fastcall*)(void* mover, float* out);  // returns out: a float4, world m/s, w = 0
VelocityFn g_velocity = nullptr;

// One per body slot (docs/three-player.md; [0] unused). The hook runs on job threads (any player's mover): each slot's
// mover is an atomic and its velocity is behind its own SRW lock; the game thread writes.
struct Mover {
    std::atomic<void*> mover{nullptr};
    std::atomic<std::uint64_t> reads{0};  // velocity reads the hook served for this body
    SRWLOCK lock = SRWLOCK_INIT;
    float velocity_now[4] = {};
};
Mover g_movers[bodies::kSlots];

// The walk smoother, per slot. Game thread only.
struct Walk {
    double last_pos[3] = {};
    LARGE_INTEGER last_at{};  // the last frame
    LARGE_INTEGER pose_at{};  // the last pose
    float raw[3] = {};        // the velocity between the last two poses, held until the next one
    bool has_last = false;
    float smooth[3] = {};
    bool logged_moving = false;
};
Walk g_walk[bodies::kSlots];

constexpr double kSmoothSeconds = 0.15;  // the placed poses step a little unevenly: smooth over this
constexpr double kTeleportSpeed = 30.0;  // m/s: above this it is a jump, not a walk
constexpr double kPoseTimeout = 0.25;    // s without a pose: it has stopped

// The local player's mover while its steps are made longer (Hurry). The steps run on a job thread.
struct {
    std::atomic<void*> mover{nullptr};
    std::atomic<std::uint64_t> until{0};
    std::atomic<double> rate{1}, metres{0}, seconds{0}, told{0};
    bool On(void* m) const { return m && m == mover.load(std::memory_order_acquire) && GetTickCount64() < until; }
} g_hurry;

using StepFn = void*(__fastcall*)(void*, float, void*, float*, void*, void*, void*, float);
StepFn g_step = nullptr;

void* __fastcall StepDetour(void* mover, float dt, void* a3, float* way, void* a5, void* a6, void* a7, float a8) {
    if (way && g_hurry.On(mover)) {
        g_hurry.metres = g_hurry.metres + std::hypot(way[0], way[1]);
        g_hurry.seconds = g_hurry.seconds + dt;
        const float rate = static_cast<float>(g_hurry.rate);
        way[0] *= rate, way[1] *= rate;
    }
    return g_step(mover, dt, a3, way, a5, a6, a7, a8);
}

float* __fastcall VelocityDetour(void* mover, float* out) {
    if (mover)
        for (int s = 1; s <= bodies::kMaxBodies; ++s) {
            Mover& m = g_movers[s];
            if (mover != m.mover.load(std::memory_order_acquire)) continue;
            m.reads.fetch_add(1, std::memory_order_relaxed);
            AcquireSRWLockShared(&m.lock);
            std::memcpy(out, m.velocity_now, sizeof(m.velocity_now));
            ReleaseSRWLockShared(&m.lock);
            return out;
        }
    float* v = g_velocity(mover, out);
    if (v && g_hurry.On(mover)) g_hurry.told = std::max<double>(g_hurry.told, std::hypot(v[0], v[1]));
    return v;
}

void Publish(int slot, const float v[3]) {
    Mover& m = g_movers[slot];
    AcquireSRWLockExclusive(&m.lock);
    m.velocity_now[0] = v[0];
    m.velocity_now[1] = v[1];
    m.velocity_now[2] = v[2];
    m.velocity_now[3] = 0;
    ReleaseSRWLockExclusive(&m.lock);
}

template <class T>
T Read(const void* base, std::size_t off) {
    T v{};
    if (base) ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

using TagFn = bool(__fastcall*)(void* entity, std::uint32_t tag);

int CallTag(void* fn, void* entity, std::uint32_t tag) {
    __try {
        return reinterpret_cast<TagFn>(fn)(entity, tag) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {  // a query: a fault means "unknown", logged
        return -1;
    }
}

struct Var {
    char name[64];
    std::int32_t id;
    std::uint8_t type;
    float v[4];
};

bool ReadVar(const char* entries, std::uint32_t i, Var* out) {
    const char* e = entries + std::size_t{i} * 0x40;
    const char* name = Read<const char*>(e, 0);
    std::memset(out, 0, sizeof(*out));
    if (name) ReadMemory(name, out->name, sizeof(out->name) - 1);
    out->name[sizeof(out->name) - 1] = 0;
    out->id = Read<std::int32_t>(e, 8);
    out->type = Read<std::uint8_t>(e, 0xD);
    return ReadMemory(e + 0x20, out->v, sizeof(out->v));
}

void FormatVar(const Var& v, char* out, std::size_t n) {
    if (v.type <= 1) {
        std::int32_t i;
        std::memcpy(&i, v.v, 4);
        std::snprintf(out, n, "%d", v.type == 0 ? i & 0xFF : i);
    } else if (v.type == 2) {
        std::snprintf(out, n, "%.3f", v.v[0]);
    } else {
        std::snprintf(out, n, "(%.2f %.2f %.2f %.2f)", v.v[0], v.v[1], v.v[2], v.v[3]);
    }
}

using SetBoolFn = void(__fastcall*)(void* am, std::int32_t id, std::uint8_t value);
using SetIntFn = void(__fastcall*)(void* am, std::int32_t id, std::int32_t value);
using SetFloatFn = void(__fastcall*)(void* am, std::int32_t id, float value);
using SetVecFn = void(__fastcall*)(void* am, std::int32_t id, const float* value);

// Under the entity lock; SEH: no C++ objects here. Returns how many were set, or -1 on a fault. `skip` (n bytes, or
// null): indices left alone (held by a pulse).
int ApplyUnguarded(void* body, char* am, std::uint32_t n, char* entries, const std::array<float, 4>* values,
                   const std::uint8_t* skip) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    int set = 0;
    EnterCriticalSection(lock);
    __try {
        void** vt = *reinterpret_cast<void***>(am);
        for (std::uint32_t i = 0; i < n; ++i) {
            if (skip && skip[i]) continue;
            char* e = entries + std::size_t{i} * 0x40;
            const std::uint8_t type = *reinterpret_cast<std::uint8_t*>(e + 0xD);
            if (type > 3) continue;
            const float* want = values[i].data();
            const std::size_t size = type == 3 ? 16 : type == 0 ? 1 : 4;
            if (std::memcmp(e + 0x20, want, size) == 0) continue;
            std::memcpy(e + 0x20, want, size);
            ++set;
            const std::int32_t id = *reinterpret_cast<std::int32_t*>(e + 8);
            if (id == -1) continue;
            if (type == 0) {
                reinterpret_cast<SetBoolFn>(vt[0x170 / 8])(am, id, *reinterpret_cast<const std::uint8_t*>(want));
            } else if (type == 1) {
                std::int32_t v;
                std::memcpy(&v, want, 4);
                reinterpret_cast<SetIntFn>(vt[0x168 / 8])(am, id, v);
            } else if (type == 2) {
                reinterpret_cast<SetFloatFn>(vt[0x160 / 8])(am, id, want[0]);
            } else {
                reinterpret_cast<SetVecFn>(vt[0x158 / 8])(am, id, want);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        set = -1;
    }
    LeaveCriticalSection(lock);
    return set;
}

bool g_vars_off = false;      // a fault: stop for this session (every body)
// Per body slot, found by the body's address (SlotOfBody; [0]: a body not registered). Game thread.
struct Vars {
    AnimVars last_applied;            // what the body was last given (F6 compares against it)
    std::uint64_t mismatch_logged = 0;  // the last size mismatch logged (body count << 32 | source count)
    bool logged = false;              // first apply of this body logged
    std::vector<std::uint8_t> held;   // indices a pulse holds on the body (FirePulse .. EndPulse)
};
Vars g_vars[bodies::kSlots];
Vars& VarsOf(const void* body) { return g_vars[SlotOfBody(body)]; }

// Variable names per table (by hash), for the pulse logs of any thread. Filled when ReadAnimVars first sees a table.
std::mutex g_names_mutex;
struct Names {
    std::uint32_t hash = 0;
    std::vector<std::string> names;
};
Names g_names[2];
unsigned g_names_next = 0;

}  // namespace

bool ReadAnimVars(void* entity, AnimVars* out) {
    void* am = Read<void*>(entity, 0x8A8);
    const auto n = Read<std::uint32_t>(am, 0x50);
    const char* entries = Read<const char*>(am, 0x58);
    if (!am || !entries || n == 0 || n > 4096) return false;
    // The types and the hash (FNV-1a of each name and type) do not change while the table lives: one per entity
    // cached (the local player's and up to three bodies').
    struct Schema {
        const void* am = nullptr;
        const char* entries = nullptr;
        std::uint32_t n = 0, hash = 0;
        std::vector<std::uint8_t> types;
    };
    static Schema s_cache[1 + bodies::kMaxBodies];
    static unsigned s_next = 0;
    Schema* s = nullptr;
    for (Schema& c : s_cache)
        if (c.am == am && c.entries == entries && c.n == n) s = &c;
    if (!s) {
        s = &s_cache[s_next++ % std::size(s_cache)];
        s->am = am, s->entries = entries, s->n = n;
        s->types.resize(n);
        std::uint32_t h = 2166136261u;
        std::vector<std::string> names(n);
        for (std::uint32_t i = 0; i < n; ++i) {
            Var v;
            ReadVar(entries, i, &v);
            s->types[i] = v.type;
            names[i] = v.name;
            for (const char* c = v.name; *c; ++c) h = (h ^ static_cast<std::uint8_t>(*c)) * 16777619u;
            h = (h ^ v.type) * 16777619u;
        }
        s->hash = h;
        std::lock_guard<std::mutex> l(g_names_mutex);
        bool known = false;
        for (const Names& k : g_names) known = known || (k.hash == h && k.names.size() == n);
        if (!known) {
            Names& slot = g_names[g_names_next++ % 2];
            slot.hash = h;
            slot.names = std::move(names);
        }
    }
    out->types = s->types;
    out->hash = s->hash;
    out->values.resize(n);
    for (std::uint32_t i = 0; i < n; ++i)
        if (!ReadMemory(entries + std::size_t{i} * 0x40 + 0x20, out->values[i].data(), 16)) return false;
    return true;
}

void ApplyAnimVars(void* body, const AnimVars& vars) {
    if (g_vars_off || !body || vars.values.empty()) return;
    char* am = static_cast<char*>(Read<void*>(body, 0x8A8));
    const auto n = Read<std::uint32_t>(am, 0x50);
    char* entries = static_cast<char*>(Read<void*>(am, 0x58));
    if (!am || !entries) return;
    Vars& v = VarsOf(body);
    if (n != vars.values.size()) {  // a body still loading its graph has fewer: skipped until they match
        const std::uint64_t key = std::uint64_t{n} << 32 | vars.values.size();
        if (key != v.mismatch_logged)
            LOG("[motion] body %d has %u animation variables, the source %zu: not copied until they match",
                SlotOfBody(body), n, vars.values.size());
        v.mismatch_logged = key;
        return;
    }
    if (v.held.size() < n) v.held.resize(n, 0);
    const int set = ApplyUnguarded(body, am, n, entries, vars.values.data(), v.held.data());
    v.last_applied = vars;
    if (set < 0) {
        LOG("[motion] fault while setting the body's animation variables: stopped for this session");
        g_vars_off = true;
    } else if (!v.logged) {
        v.logged = true;
        LOG("[motion] body %d's animation variables follow the source: %d of %u set on the first copy",
            SlotOfBody(body), set, n);
    }
}

namespace {

struct ChildPair {
    void* body_child;
    void* body_am;
    void* local_am;
    std::uint32_t n;
};
// Per body slot (several bodies follow you with F10: one shared list would re-pair every call).
struct Pairs {
    std::vector<ChildPair> pairs;
    void* body = nullptr;
    void* local = nullptr;
    unsigned age = 0;
};
Pairs g_pair_sets[bodies::kSlots];

}  // namespace

void CopyChildAnims(void* body, void* local) {
    if (g_vars_off || !body || !local) return;
    Pairs& ps = g_pair_sets[SlotOfBody(body)];
    std::vector<ChildPair>& pairs = ps.pairs;
    // The body's children now. A paired child the game deleted since (the body's guns and gear are remade when its
    // cargo changes) must not be touched again: its lock was freed memory (the 2026-12-10 11:30 crash, picking up
    // boots). So every call checks each pair against the children that live now, and re-pairs at once if one is gone.
    const std::vector<void*> its = ChildEntities(body);
    bool gone = false;
    for (const ChildPair& p : pairs)
        gone = gone || std::find(its.begin(), its.end(), p.body_child) == its.end() ||
               FindComponent(p.body_child, "GraphAnimationManager") != p.body_am;
    if (gone) LOG("[motion] a child of body %d with its own graph was removed by the game: paired again", SlotOfBody(body));
    if (gone || body != ps.body || local != ps.local || ++ps.age >= 120) {  // children come and go: re-pair
        const bool first = body != ps.body;
        ps.body = body, ps.local = local, ps.age = 0;
        pairs.clear();
        const std::vector<void*> mine = ChildEntities(local);
        std::vector<bool> used(its.size(), false);
        for (void* m : mine) {
            void* lam = FindComponent(m, "GraphAnimationManager");
            const auto n = Read<std::uint32_t>(lam, 0x50);
            if (!lam || n == 0 || n > 4096) continue;
            void* res = Read<void*>(m, 0x68);
            const std::string sig = PartSignature(m);
            for (std::size_t j = 0; j < its.size(); ++j) {
                if (used[j] || PartSignature(its[j]) != sig) continue;
                used[j] = true;
                void* bam = FindComponent(its[j], "GraphAnimationManager");
                if (bam && Read<std::uint32_t>(bam, 0x50) == n) pairs.push_back({its[j], bam, lam, n});
                if (first)
                    LOG("[motion] child %p (%s, resource %s) has its own graph (%u vars): body's %p %s", m, ClassName(m),
                        ClassName(res), n, its[j], bam && Read<std::uint32_t>(bam, 0x50) == n ? "copied" : "NOT matching");
                break;
            }
        }
        if (first) LOG("[motion] %zu of the body's children get their graph variables from yours", pairs.size());
    }
    std::vector<std::array<float, 4>> values;
    for (const ChildPair& p : pairs) {
        const char* le = Read<const char*>(p.local_am, 0x58);
        char* be = static_cast<char*>(Read<void*>(p.body_am, 0x58));
        if (!le || !be || Read<std::uint32_t>(p.local_am, 0x50) != p.n || Read<std::uint32_t>(p.body_am, 0x50) != p.n)
            continue;
        values.resize(p.n);
        bool ok = true;
        for (std::uint32_t i = 0; i < p.n && ok; ++i) ok = ReadMemory(le + std::size_t{i} * 0x40 + 0x20, values[i].data(), 16);
        if (!ok) continue;
        if (ApplyUnguarded(p.body_child, static_cast<char*>(p.body_am), p.n, be, values.data(), nullptr) < 0) {
            LOG("[motion] fault while setting a body child's animation variables: stopped for this session");
            g_vars_off = true;
            return;
        }
    }
}

void LogBodyAnimation(void* body, void* local) {
    if (!body || !local) return;
    const auto gate = [](void* e) { return Get().anim_tag_active ? CallTag(Get().anim_tag_active, e, 0xC0) : -2; };
    const int slot = SlotOfBody(body);
    Mover& m = g_movers[slot];
    const AnimVars& last_applied = g_vars[slot].last_applied;
    float vel[4];
    AcquireSRWLockShared(&m.lock);
    std::memcpy(vel, m.velocity_now, sizeof(vel));
    ReleaseSRWLockShared(&m.lock);
    void* am_b = Read<void*>(body, 0x8A8);
    void* am_l = Read<void*>(local, 0x8A8);
    const auto n_b = Read<std::uint32_t>(am_b, 0x50), n_l = Read<std::uint32_t>(am_l, 0x50);
    LOG("[motion] F6: body %d's model (animation) updates so far: %llu", slot, BodyModelUpdates(slot));
    LOG("[motion] F6: motion-matching gate 0xC0: body %d, you %d (1 yes, 0 no, -1 fault, -2 no address); velocity "
        "served to the body's mover %llu times, now (%.2f %.2f %.2f); AnimationManager body %p (%s, %u vars), you %p "
        "(%s, %u vars)",
        gate(body), gate(local), static_cast<unsigned long long>(m.reads.load()), vel[0], vel[1], vel[2], am_b,
        ClassName(am_b), n_b, am_l, ClassName(am_l), n_l);
    const char* e_b = Read<const char*>(am_b, 0x58);
    const char* e_l = Read<const char*>(am_l, 0x58);
    if (!e_b || !e_l) return;
    // Against what it was given last frame: a difference is something on the body writing that variable itself.
    if (last_applied.values.size() == n_b) {
        int changed = 0;
        for (std::uint32_t i = 0; i < n_b; ++i) {
            Var b;
            if (!ReadVar(e_b, i, &b)) break;
            const std::size_t size = b.type == 3 ? 16 : b.type == 0 ? 1 : 4;
            if (b.type > 3 || std::memcmp(b.v, last_applied.values[i].data(), size) == 0) continue;
            if (changed++ >= 60) continue;
            Var given = b;
            std::memcpy(given.v, last_applied.values[i].data(), 16);
            char vb[64], vg[64];
            FormatVar(b, vb, sizeof(vb));
            FormatVar(given, vg, sizeof(vg));
            LOG("[motion]   given var %u %s (type %u): body now %s, given %s", i, b.name, b.type, vb, vg);
        }
        LOG("[motion] F6: %d variables changed on the body since they were given (then: vs you, now)", changed);
    }
    int logged = 0, same = 0;
    for (std::uint32_t i = 0; i < n_b && i < n_l && i < 2048; ++i) {
        Var b, l;
        if (!ReadVar(e_b, i, &b) || !ReadVar(e_l, i, &l)) break;
        if (std::strcmp(b.name, l.name) != 0) {
            LOG("[motion]   var %u: names differ (body %s, you %s): stopping", i, b.name, l.name);
            break;
        }
        const std::size_t size = b.type == 3 ? 16 : b.type == 0 ? 1 : 4;
        if (std::memcmp(b.v, l.v, size) == 0 && b.id == l.id) {
            ++same;
            continue;
        }
        if (logged++ >= 150) continue;
        char vb[64], vl[64];
        FormatVar(b, vb, sizeof(vb));
        FormatVar(l, vl, sizeof(vl));
        LOG("[motion]   var %u %s (type %u): body %s (id %d), you %s (id %d)", i, b.name, b.type, vb, b.id, vl, l.id);
    }
    LOG("[motion] F6: %d variables differ (%d logged), %d the same", logged, logged < 150 ? logged : 150, same);
}

void Hurry(void* local, double rate) {
    void* mover = nullptr;
    if (!g_step || !local || !ReadMemory(static_cast<char*>(local) + 0xC0, &mover, sizeof(mover)) || !mover) return;
    if (mover != g_hurry.mover && !IsClass(mover, "DSPlayerMover")) return;
    g_hurry.rate = rate, g_hurry.until = GetTickCount64() + 200;
    g_hurry.mover.store(mover, std::memory_order_release);
}

Steps TakeSteps() {
    g_hurry.mover = nullptr;
    return {g_hurry.metres.exchange(0), g_hurry.seconds.exchange(0), g_hurry.told.exchange(0)};
}

bool InstallBodyMotion() {
    if (!Get().mover_step || !hooks::Create("mover_step", Get().mover_step, &StepDetour, &g_step))
        LOG("[motion] the player's steps cannot be made longer: Tomorrow is no faster under the ground");
    if (!Get().mover_velocity) {
        LOG("[motion] address missing: the partner's body will not walk");
        return false;
    }
    return hooks::Create("mover_velocity", Get().mover_velocity, &VelocityDetour, &g_velocity);
}

void SetBodyMover(int slot, void* body) {
    if (!bodies::ValidSlot(slot)) return;
    void* mover = nullptr;
    if (body) {
        ReadMemory(static_cast<char*>(body) + 0xC0, &mover, sizeof(mover));
        if (!mover || !IsClass(mover, "DSPlayerMover")) {
            LOG("[motion] body %d's mover is %p (%s), not a DSPlayerMover: it will not walk", slot, mover,
                ClassName(mover));
            mover = nullptr;
        }
    }
    if (mover) {  // the trajectory step 0xF7A250 needs [[e+0x5658]+0x7370]; it skips (no walk) when that is null
        void* state = nullptr;
        void* traj = nullptr;
        const std::size_t gate_at = GameBuild() == Build::v1_0_48 ? 0x7370 : 0x73C0;
        ReadMemory(static_cast<char*>(body) + 0x5658, &state, sizeof(state));
        if (state) ReadMemory(static_cast<char*>(state) + gate_at, &traj, sizeof(traj));
        LOG("[motion] body %d mover %p; trajectory gate [[body+0x5658]+0x%zX] = %p%s", slot, mover, gate_at, traj,
            traj ? "" : " (null: it may not walk)");
    }
    g_movers[slot].mover.store(mover, std::memory_order_release);
    g_walk[slot] = Walk{};
    g_vars[slot].logged = false;
    g_vars[slot].mismatch_logged = 0;
    Publish(slot, g_walk[slot].smooth);
}

void TrackBodyMotion(int slot, const double* pos) {
    if (!bodies::ValidSlot(slot) || !g_movers[slot].mover.load(std::memory_order_relaxed)) return;
    Walk& w = g_walk[slot];
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const double dt = w.has_last ? static_cast<double>(now.QuadPart - w.last_at.QuadPart) / freq.QuadPart : 0;
    // Poses may come less often than frames (the network): the velocity is the step between poses over the time
    // between them, held between poses, and 0 once none came for kPoseTimeout.
    bool jump = false;
    if (pos) {
        if (w.has_last) {
            const double since = static_cast<double>(now.QuadPart - w.pose_at.QuadPart) / freq.QuadPart;
            double speed2 = 0;
            for (int i = 0; i < 3; ++i) {
                w.raw[i] = since > 0 ? static_cast<float>((pos[i] - w.last_pos[i]) / since) : w.raw[i];
                speed2 += double{w.raw[i]} * w.raw[i];
            }
            jump = speed2 > kTeleportSpeed * kTeleportSpeed;
        }
        std::memcpy(w.last_pos, pos, sizeof(w.last_pos));
        w.pose_at = now;
        w.has_last = true;
    } else if (w.has_last && static_cast<double>(now.QuadPart - w.pose_at.QuadPart) / freq.QuadPart > kPoseTimeout) {
        std::memset(w.raw, 0, sizeof(w.raw));
    }
    if (jump) {
        std::memset(w.raw, 0, sizeof(w.raw));
        std::memset(w.smooth, 0, sizeof(w.smooth));
    } else if (dt > 0) {
        const float k = static_cast<float>(1.0 - std::exp(-dt / kSmoothSeconds));
        for (int i = 0; i < 3; ++i) w.smooth[i] += (w.raw[i] - w.smooth[i]) * k;
    }
    w.last_at = now;
    Publish(slot, w.smooth);
    const float speed = std::sqrt(w.smooth[0] * w.smooth[0] + w.smooth[1] * w.smooth[1] + w.smooth[2] * w.smooth[2]);
    if (!w.logged_moving && speed > 1.0f) {
        w.logged_moving = true;
        LOG("[motion] body %d moves: %.2f m/s (%.2f, %.2f, %.2f)", slot, speed, w.smooth[0], w.smooth[1], w.smooth[2]);
    }
}

// --- Animation pulses (docs/re/partner-actions-spec.md (5)) ---

namespace {

using FlushFn = void(__fastcall*)(void* state);
FlushFn g_flush = nullptr;

constexpr std::uint32_t kBoolRecords = 0xE7;  // DSPlayerEntity's bool request records: entity+0x8B0 + 0x30 i
constexpr std::size_t kRecordWords = (kBoolRecords + 63) / 64;

std::atomic<void*> g_pulse_entity{nullptr};           // the local player's entity (game thread sets it every tick)
std::atomic<std::uint64_t> g_flush_bits[net::kPulseWords];  // AM indices whose pulse a flush carried out
std::atomic<bool> g_flush_off{false};                 // a fault in the detour: stopped for this game run
std::atomic<std::uint64_t> g_flush_calls{0}, g_flush_ticks{0};

// Job thread, before the flush: which of the local entity's bool records ask for a pulse. 1 (before[] filled), 0 not
// the local player's state, -1 on a fault. SEH: no C++ objects; no lock, no allocation, no log.
int SnapPulseRequests(void* state, void* local, std::uint64_t* before) {
    __try {
        char* ent = *reinterpret_cast<char**>(static_cast<char*>(state) + 0x2B0);
        if (ent != local) return 0;
        for (std::uint32_t i = 0; i < kBoolRecords; ++i)
            if (*reinterpret_cast<std::uint8_t*>(ent + 0x8B0 + std::size_t{i} * 0x30) & 2)
                before[i / 64] |= std::uint64_t{1} << (i % 64);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Job thread, after the flush: a record that asked for a pulse and no longer does had it carried out (the flush
// skips everything when the graph is not ready: those stay asked, and are seen at a later flush). 0, or -1 on a fault.
int NoteCarriedPulses(char* ent, const std::uint64_t* before) {
    __try {
        for (std::size_t w = 0; w < kRecordWords; ++w) {
            for (std::uint64_t bits = before[w]; bits; bits &= bits - 1) {
                unsigned b = 0;
                while (!(bits >> b & 1)) ++b;
                const char* rec = ent + 0x8B0 + (w * 64 + b) * 0x30;
                if (*reinterpret_cast<const std::uint8_t*>(rec) & 2) continue;
                const std::int32_t index = *reinterpret_cast<const std::int32_t*>(rec + 0x20);
                if (index < 0 || static_cast<std::size_t>(index) >= net::kPulseIndices) continue;
                g_flush_bits[index / 64].fetch_or(std::uint64_t{1} << (index % 64), std::memory_order_relaxed);
            }
        }
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

void __fastcall FlushDetour(void* state) {
    void* local = g_pulse_entity.load(std::memory_order_acquire);
    if (!local || g_flush_off.load(std::memory_order_relaxed)) return g_flush(state);
    LARGE_INTEGER t0, t1, t2, t3;
    QueryPerformanceCounter(&t0);
    std::uint64_t before[kRecordWords] = {};
    const int ours = SnapPulseRequests(state, local, before);
    QueryPerformanceCounter(&t1);
    g_flush(state);
    if (ours == 1) {
        QueryPerformanceCounter(&t2);
        if (NoteCarriedPulses(static_cast<char*>(local), before) < 0) g_flush_off.store(true);
        QueryPerformanceCounter(&t3);
        g_flush_calls.fetch_add(1, std::memory_order_relaxed);
        g_flush_ticks.fetch_add(static_cast<std::uint64_t>((t1.QuadPart - t0.QuadPart) + (t3.QuadPart - t2.QuadPart)),
                                std::memory_order_relaxed);
    } else if (ours < 0) {
        g_flush_off.store(true);
    }
}

// Under the body's entity lock, as ApplyUnguarded. 1 set, 0 not a bool (or beyond the table), -1 on a fault.
int SetBoolUnguarded(void* body, std::uint32_t index, std::uint8_t value) {
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(body) + 0x2A8);
    int r = 0;
    EnterCriticalSection(lock);
    __try {
        char* am = *reinterpret_cast<char**>(static_cast<char*>(body) + 0x8A8);
        if (am) {
            const std::uint32_t n = *reinterpret_cast<std::uint32_t*>(am + 0x50);
            char* entries = *reinterpret_cast<char**>(am + 0x58);
            if (entries && index < n) {
                char* e = entries + std::size_t{index} * 0x40;
                if (*reinterpret_cast<std::uint8_t*>(e + 0xD) == 0) {
                    *reinterpret_cast<std::uint8_t*>(e + 0x20) = value;
                    const std::int32_t id = *reinterpret_cast<std::int32_t*>(e + 8);
                    if (id != -1) {
                        void** vt = *reinterpret_cast<void***>(am);
                        reinterpret_cast<SetBoolFn>(vt[0x170 / 8])(am, id, value);
                    }
                    r = 1;
                }
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        r = -1;
    }
    LeaveCriticalSection(lock);
    return r;
}

bool g_tags_off = false;  // the tag query faulted once: no more tag watches

}  // namespace

bool InstallPulseCapture() {
    if (!Get().anim_flush) {
        LOG("[pulse] anim_flush address missing: the partner gets the pulses the tick sampler sees only (Step A)");
        return false;
    }
    const bool ok = hooks::Create("anim_flush", Get().anim_flush, &FlushDetour, &g_flush);
    if (!ok) LOG("[pulse] the anim_flush hook failed: the tick sampler alone gives the pulses (Step A)");
    return ok;
}

void SetPulseEntity(void* local) { g_pulse_entity.store(local, std::memory_order_release); }

unsigned TakeFlushPulses(net::PulseSet* out) {
    unsigned count = 0;
    for (std::size_t w = 0; w < net::kPulseWords; ++w) {
        const std::uint64_t bits = g_flush_bits[w].exchange(0, std::memory_order_relaxed);
        (*out)[w] |= bits;
        for (std::uint64_t b = bits; b; b &= b - 1) ++count;
    }
    return count;
}

void TakeFlushCost(std::uint64_t* calls, double* us, bool* off) {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);
    *calls = g_flush_calls.exchange(0);
    *us = static_cast<double>(g_flush_ticks.exchange(0)) * 1e6 / static_cast<double>(freq.QuadPart);
    *off = g_flush_off.load();
}

void AnimVarName(std::uint32_t hash, std::uint32_t index, char* out, std::size_t n) {
    if (!n) return;
    std::lock_guard<std::mutex> l(g_names_mutex);
    for (const Names& k : g_names)
        if (k.hash == hash && index < k.names.size()) {
            std::snprintf(out, n, "%s", k.names[index].c_str());
            return;
        }
    std::snprintf(out, n, "?");
}

bool FirePulse(void* body, std::uint32_t index) {
    if (g_vars_off || !body) return false;
    const int r = SetBoolUnguarded(body, index, 1);
    if (r < 0) {
        LOG("[pulse] fault while firing a pulse on the body: its animation variables stop for this session");
        g_vars_off = true;
        return false;
    }
    if (r == 0) return false;
    std::vector<std::uint8_t>& held = VarsOf(body).held;
    if (held.size() <= index) held.resize(index + 1, 0);
    held[index] = 1;
    return true;
}

bool EndPulse(void* body, std::uint32_t index, std::uint8_t value) {
    std::vector<std::uint8_t>& held = VarsOf(body).held;
    if (index < held.size()) held[index] = 0;
    if (g_vars_off || !body) return false;
    const int r = SetBoolUnguarded(body, index, value);
    if (r < 0) {
        LOG("[pulse] fault while ending a pulse on the body: its animation variables stop for this session");
        g_vars_off = true;
    }
    return r > 0;
}

void ForgetPulses(int slot) {
    if (!bodies::ValidSlot(slot)) return;
    std::vector<std::uint8_t>& held = g_vars[slot].held;
    std::fill(held.begin(), held.end(), std::uint8_t{0});
}

void TagWatch::Tick(const char* who, void* entity, unsigned long long now) {
    if (!until_) return;
    if (!entity || g_tags_off || !Get().anim_tag_active) {
        until_ = 0;
        return;
    }
    if (now >= until_) {
        LOG("[pulse] %s: tag watch over (%llu ms): Pickup %s, Baggage_Pickup %s, PickupUpper_Pass %s", who,
            now - since_, seen_ & 1 ? "seen" : "not seen", seen_ & 2 ? "seen" : "not seen",
            seen_ & 4 ? "seen" : "not seen");
        until_ = 0;
        return;
    }
    if (!ids_logged_) {  // the tag ids behind the slots (both players' should match: one graph resource)
        ids_logged_ = true;
        std::int32_t ids[3];
        for (int k = 0; k < 3; ++k) ids[k] = Read<std::int32_t>(entity, 0x378 + kPickupTagSlots[k] * 4);
        LOG("[pulse] %s: tag ids Pickup %d, Baggage_Pickup %d, PickupUpper_Pass %d (slots %u %u %u of entity+0x378)",
            who, ids[0], ids[1], ids[2], kPickupTagSlots[0], kPickupTagSlots[1], kPickupTagSlots[2]);
    }
    for (int k = 0; k < 3; ++k) {
        const int on = CallTag(Get().anim_tag_active, entity, kPickupTagSlots[k]);
        if (on < 0) {
            LOG("[pulse] %s: fault in the tag query: tag watches off", who);
            g_tags_off = true;
            until_ = 0;
            return;
        }
        if (on) seen_ |= 1 << k;
        if ((first_ && on) || (!first_ && on != last_[k]))
            LOG("[pulse] %s: tag %s %s at +%llu ms", who, kPickupTagNames[k], on ? "ON" : "off", now - since_);
        last_[k] = on;
    }
    first_ = false;
}

void MeleeWatch::Report(const char* who, unsigned long long now) {
    static int s_logs = 0;
    static std::uint32_t s_you = 0;  // the kinds you played with a tag in this run
    const bool you = std::strcmp(who, "you") == 0;
    const std::uint32_t kind = 1u << (kind_ >= 0 && kind_ < 31 ? static_cast<int>(kind_) : 31);
    if (you && seen_) s_you |= kind;
    // A miss counts only when the kind is known to raise a tag and nothing cut the move short.
    if (!you && (seen_ || (now - since_ >= kWatchMs && (melee::HasTag(kind_) || (s_you & kind)))))
        selfcheck::Auto("melee-shown", seen_ != 0, "%s: %s", who, melee::KindName(kind_));
    if (s_logs++ < 300) {
        char tags[256] = "";
        int len = 0;
        for (std::size_t k = 0; k < std::size(melee::kTags) && len < 200; ++k)
            if (seen_ >> k & 1) len += std::snprintf(tags + len, sizeof(tags) - len, " %s", melee::kTags[k].name);
        if (seen_)
            LOG("[melee] %s: %s %.0f PLAYED, the first tag after %llu ms:%s", who, melee::KindName(kind_), variant_,
                first_ms_ - since_, tags);
        else
            LOG("[melee] %s: %s %.0f NOT PLAYED: no melee tag in %llu ms", who, melee::KindName(kind_), variant_, now - since_);
    }
    since_ = 0;
}

bool WindWatch::Tick(const char* who, void* entity, const AnimVars& vars, unsigned long long now) {
    if (!entity || g_tags_off || !Get().anim_tag_active || vars.values.size() <= wind::kPower) return false;
    static bool s_you = false;  // you leaned with the tag on in this run: the tag does tell
    static int s_logs = 0;
    const float power = vars.values[wind::kPower][0];
    const bool leans = wind::Leans(vars.values[wind::kUpperType][0], power);
    const int tag = leans ? CallTag(Get().anim_tag_active, entity, wind::kUpperOnTag) : 0;
    if (tag < 0) {
        LOG("[wind] %s: fault in the tag query: tag watches off", who);
        g_tags_off = true;
        return false;
    }
    if (gust_.Step(leans, tag > 0, now) != wind::Gust::Say::verdict) return false;
    const bool you = std::strcmp(who, "you") == 0, seen = gust_.Seen();
    if (you && seen) s_you = true;
    if (s_logs++ < 100)
        LOG("[wind] %s: strong wind, power %.2f, lean %.2f at %.0f degrees: the pose %s", who, power, vars.values[wind::kUpperRate][0],
            vars.values[wind::kUpperHeading][0], seen ? "PLAYS" : "does NOT PLAY (no upper body tag)");
    if (you) return false;
    if (seen || s_you) selfcheck::Auto("wind-shown", seen, "%s leans, power %.2f", who, power);
    return seen;
}

void MeleeWatch::Tick(const char* who, void* entity, const AnimVars& vars, bool pulsed, unsigned long long now) {
    if (!entity || g_tags_off || !Get().anim_tag_active || vars.values.size() <= melee::kVariant) return;
    const auto on = [&](std::size_t i) { return *reinterpret_cast<const std::uint8_t*>(vars.values[i].data()) != 0; };
    bool start = starts_.Step(on(melee::kIsTackle), pulsed || on(melee::kRewind));
    if (start && since_ && !seen_ && now - since_ < 150) start = false;  // the held value came first, its pulse now: one move
    if (since_ && (start || now - since_ >= kWatchMs)) Report(who, now);
    if (start) {  // the tags of the last move can still be on in this frame: asked from the next one
        since_ = now, seen_ = 0;
        kind_ = vars.values[melee::kKind][0], variant_ = vars.values[melee::kVariant][0];
        return;
    }
    if (!since_) return;
    for (std::size_t k = 0; k < std::size(melee::kTags); ++k) {
        const int r = CallTag(Get().anim_tag_active, entity, melee::kTags[k].slot);
        if (r < 0) {
            LOG("[melee] %s: fault in the tag query: tag watches off", who);
            g_tags_off = true;
            return;
        }
        if (!r) continue;
        if (!seen_) first_ms_ = now;
        seen_ |= 1u << k;
    }
}

}  // namespace ds2coop::game
