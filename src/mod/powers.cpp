#include "mod/powers.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::powers {
namespace {

std::mutex g_lock;  // the request and the note
int g_request = 0;  // 0 none, 1 / 3 levitate variant, -1 stop
bool g_dive_request = false;
std::string g_note;

void SetNote(const char* text) {
    std::lock_guard<std::mutex> l(g_lock);
    g_note = text;
}

bool CallNoArgs(void* fn) {
    if (!fn) return false;
    __try {
        reinterpret_cast<void(__fastcall*)()>(fn)();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The component's live request: +0x50 active, +0x54/+0x58/+0x5C the info's three floats, +0x60 its id.
struct State {
    std::uint8_t active = 0;
    float f[3] = {};
    std::uint32_t id = 0;
    bool operator!=(const State& o) const {
        return active != o.active || id != o.id || f[0] != o.f[0] || f[1] != o.f[1] || f[2] != o.f[2];
    }
};

bool ReadState(void* comp, State* s) {
    const char* c = static_cast<const char*>(comp);
    return game::ReadMemory(c + 0x50, &s->active, 1) && game::ReadMemory(c + 0x54, s->f, sizeof(s->f)) &&
           game::ReadMemory(c + 0x60, &s->id, 4);
}

// The resource's infos (+0x30 resource, +0x20 count, +0x28 entries; each: +0x20 id, +0x24..+0x2C floats), once.
void LogInfos(void* comp) {
    const char* res = nullptr;
    std::int32_t n = 0;
    const char* entries = nullptr;
    if (!game::ReadMemory(static_cast<const char*>(comp) + 0x30, &res, 8) || !res ||
        !game::ReadMemory(res + 0x20, &n, 4) || !game::ReadMemory(res + 0x28, &entries, 8) || !entries) {
        LOG("[powers] levitate: the component's resource could not be read");
        return;
    }
    LOG("[powers] levitate: the resource has %d infos", n);
    for (std::int32_t i = 0; i < n && i < 16; ++i) {
        const char* e = nullptr;
        std::uint32_t id = 0;
        float f[3] = {};
        if (game::ReadMemory(entries + std::size_t(i) * 8, &e, 8) && e && game::ReadMemory(e + 0x20, &id, 4) &&
            game::ReadMemory(e + 0x24, f, sizeof(f)))
            LOG("[powers]   info %d: id 0x%08X  %.3f %.3f %.3f", i, id, f[0], f[1], f[2]);
    }
}

// ---- Tar dive ----
// Starts 1 s after the button. 0-500 ms: sink 2 m (placed each frame). Hidden, 500-900 ms: travel 2 m under the
// ground to the target, in small steps (one 15 m jump made the game hold the player: test 12-12 09:33). Then the
// ground probe: the game's own PlaceOnGround is an empty stub in the release (0xA0BF0 `ret`) and its ray casts are
// batched Jolt jobs, but a body placed partly inside the ground is pushed out on the next frame (seen uphill), and
// one placed fully under it is not (test 12-12 09:40: ended 3 m under, walked there). So the hidden body is placed
// 8 m above the start height at the target and lowered 0.4 m a frame; the first frame it is found higher than it was
// placed, the ground is there. Shown, it rises from 1.2 m under that height over 0.4 s. No ground within 8 m below
// the start height: back to the start.
constexpr double kDiveDistance = 15.0, kSink = 2.0, kProbeTop = 8.0, kProbeStep = 0.4, kRiseFrom = 1.2;
enum class Phase { wait, sink, travel, probe, rise };
struct Dive {
    bool on = false;
    void* entity = nullptr;
    ULONGLONG t0 = 0, phase_t0 = 0;
    Phase phase = Phase::wait;
    game::WorldTransform from{}, to{};
    bool hidden = false;
    double probe = 0;     // the last probe height (offset from the start height)
    bool probed = false;  // a probe was placed last frame
    int steps = 0;
    double ground = 0;    // the found ground (offset from the start height)
    ULONGLONG last_tick = 0, worst_gap = 0;  // frame gaps while diving: a real stall, or the body held?
};
Dive g_dive;

// k: 0 at the start, 1 at the target (along the line); z_offset from the start height.
void DivePlace(double k, double z_offset) {
    game::WorldTransform t = g_dive.from;
    for (int i = 0; i < 2; ++i) t.pos[i] += (g_dive.to.pos[i] - g_dive.from.pos[i]) * k;
    t.pos[2] += z_offset;
    game::PlaceEntity(g_dive.entity, t);
}

void DiveEnd(const char* how) {
    if (g_dive.hidden) game::SetEntityHidden(g_dive.entity, false);
    g_dive = {};
    LOG("[powers] tar dive %s", how);
    SetNote((std::string("Tar dive ") + how).c_str());
}

void DiveStart(void* entity) {
    game::WorldTransform t{};
    if (!entity || !game::GetWorldTransform(entity, &t)) return SetNote("Tar dive: your position is not known now.");
    double fx = t.rot[3], fy = t.rot[4];
    const double len = std::sqrt(fx * fx + fy * fy);
    if (len < 0.01) return SetNote("Tar dive: your facing is not known now.");
    fx /= len, fy /= len;
    g_dive = {};
    g_dive.on = true, g_dive.entity = entity, g_dive.t0 = GetTickCount64() + 1000;  // 1 s to close the menu
    g_dive.from = g_dive.to = t;
    g_dive.to.pos[0] += fx * kDiveDistance;
    g_dive.to.pos[1] += fy * kDiveDistance;
    LOG("[powers] tar dive from %.1f %.1f %.1f to %.1f %.1f", t.pos[0], t.pos[1], t.pos[2], g_dive.to.pos[0], g_dive.to.pos[1]);
}

void DiveTick(void* entity) {
    if (!g_dive.on) return;
    if (entity != g_dive.entity) {
        g_dive.entity = nullptr, g_dive.hidden = false;  // the old body is gone: nothing to unhide
        return DiveEnd("stopped: your body changed.");
    }
    const ULONGLONG tick = GetTickCount64();
    if (g_dive.last_tick && tick - g_dive.last_tick > g_dive.worst_gap) g_dive.worst_gap = tick - g_dive.last_tick;
    g_dive.last_tick = tick;
    if (tick < g_dive.t0) return;
    auto next = [&](Phase p) { g_dive.phase = p, g_dive.phase_t0 = tick; };
    if (g_dive.phase == Phase::wait) next(Phase::sink);
    const double ms = double(tick - g_dive.phase_t0);
    switch (g_dive.phase) {
    case Phase::wait:
        return;
    case Phase::sink:
        if (ms < 500) return DivePlace(0, -kSink * ms / 500.0);
        g_dive.hidden = game::SetEntityHidden(entity, true);
        next(Phase::travel);
        return DivePlace(0, -kSink);
    case Phase::travel:
        if (ms < 400) return DivePlace(ms / 400.0, -kSink);
        next(Phase::probe);
        g_dive.probe = kProbeTop, g_dive.probed = false;
        return DivePlace(1, -kSink);
    case Phase::probe: {
        if (g_dive.probed) {
            game::WorldTransform now{};
            if (game::GetWorldTransform(entity, &now) && now.pos[2] - g_dive.from.pos[2] > g_dive.probe + 0.05) {
                g_dive.ground = now.pos[2] - g_dive.from.pos[2];
                if (g_dive.hidden) game::SetEntityHidden(entity, false), g_dive.hidden = false;
                LOG("[powers] tar dive: ground found %+.1f m from the start height after %d steps (placed %+.1f, pushed to %+.2f)",
                    g_dive.ground, g_dive.steps, g_dive.probe, g_dive.ground);
                next(Phase::rise);
                return DivePlace(1, g_dive.ground - kRiseFrom);
            }
            g_dive.probe -= kProbeStep;
        }
        if (g_dive.probe < -kProbeTop) {
            game::PlaceEntity(entity, g_dive.from);
            return DiveEnd("found no ground near the target; put back at the start.");
        }
        ++g_dive.steps, g_dive.probed = true;
        return DivePlace(1, g_dive.probe);
    }
    case Phase::rise: {
        if (ms < 400) return DivePlace(1, g_dive.ground - kRiseFrom + (kRiseFrom + 0.05) * ms / 400.0);
        DivePlace(1, g_dive.ground + 0.05);
        char how[200];
        std::snprintf(how, sizeof(how), "done: height change %+.1f m (ground found after %d steps; longest frame %llu ms).",
                      g_dive.ground, g_dive.steps, g_dive.worst_gap);
        return DiveEnd(how);
    }
    }
}

}  // namespace

void RequestLevitate(int variant) {
    std::lock_guard<std::mutex> l(g_lock);
    g_request = variant == 3 ? 3 : 1;
}
void RequestTarDive() {
    std::lock_guard<std::mutex> l(g_lock);
    g_dive_request = true;
}
void RequestStopLevitate() {
    std::lock_guard<std::mutex> l(g_lock);
    g_request = -1;
}
std::string LastNote() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}

void Tick(void* local_entity) {
    static void* s_entity = nullptr;
    static void* s_comp = nullptr;
    static bool s_infos = false;
    static State s_last;
    static int s_changes = 0;
    if (local_entity != s_entity) {
        s_entity = local_entity;
        s_comp = local_entity ? game::FindComponent(local_entity, "DSPlayerLevitateControlComponent") : nullptr;
        s_infos = false;
        s_last = {};
        if (local_entity) LOG("[powers] your levitate component: %p", s_comp);
    }

    int request;
    bool dive;
    {
        std::lock_guard<std::mutex> l(g_lock);
        request = g_request, g_request = 0;
        dive = g_dive_request, g_dive_request = false;
    }
    if (dive && !g_dive.on) DiveStart(local_entity);
    DiveTick(local_entity);
    if (request) {
        const game::Addresses& a = game::Get();
        void* fn = request == -1 ? a.levitate_cancel : request == 3 ? a.levitate_request3 : a.levitate_request;
        if (s_comp && !s_infos) LogInfos(s_comp), s_infos = true;
        const bool ok = local_entity && CallNoArgs(fn);
        State now;
        const bool read = s_comp && ReadState(s_comp, &now);
        char note[200];
        if (!ok)
            std::snprintf(note, sizeof(note), "Levitate: the game command is not available now.");
        else if (!s_comp)
            std::snprintf(note, sizeof(note), "Levitate: asked, but your player has no levitate component.");
        else if (request == -1)
            std::snprintf(note, sizeof(note), "Levitate stopped (active %d).", read ? now.active : -1);
        else
            std::snprintf(note, sizeof(note), "Levitate %s asked: active %d, id 0x%08X.", request == 3 ? "(battle 3)" : "",
                          read ? now.active : -1, read ? now.id : 0);
        LOG("[powers] %s", note);
        SetNote(note);
    }

    // Log every change of the request state (someone else, a mission script, may turn it on or off too).
    State now;
    if (s_comp && ReadState(s_comp, &now) && now != s_last) {
        if (s_changes < 60) {
            ++s_changes;
            LOG("[powers] levitate state: active %d id 0x%08X  %.3f %.3f %.3f", now.active, now.id, now.f[0], now.f[1],
                now.f[2]);
        }
        s_last = now;
    }
}

}  // namespace ds2coop::powers
