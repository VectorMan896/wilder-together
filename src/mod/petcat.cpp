#include "mod/petcat.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include <windows.h>

#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/selfcheck.hpp"

namespace ds2coop::petcat {
namespace {

using Guid = std::array<std::uint8_t, 16>;

std::atomic<bool> g_wanted{false};
void* g_cat = nullptr;
Guid g_cat_id{};
unsigned long long g_made_ms = 0, g_placed_ms = 0;
double g_at[3]{};
bool g_checked = false, g_asked = false;
bool g_moving = false;
double g_ahead[2]{0, 1};  // where it looks, level

// Its animations, each shown once in turn, then the longest one stays.
void* g_anim = nullptr;
int g_clips = 0, g_clip = -1, g_longest = 0;
float g_longest_s = 0, g_clip_from = 0;
unsigned long long g_clip_ms = 0;
bool g_clip_checked = false, g_all_shown = false;
constexpr unsigned long long kClipMs = 6000;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// An entity: +0x10 its own GUID, +0x98 flags (bit 29: being removed).
bool Lives() {
    return game::IsKindOf(g_cat, ".?AVEntity@@") && Rd<Guid>(g_cat, 0x10) == g_cat_id && !(Rd<std::uint64_t>(g_cat, 0x98) >> 29 & 1);
}

// The photo mode's cat hangs on your equipment manager's resource (+0x30) as a plain reference, so it is in memory whenever you are:
// +0x170 the cat, +0x178 its tongue.
void* CatResource(void* me) {
    void* res = Rd<void*>(game::FindComponent(me, "DSPlayerEquipmentManageComponent"), 0x30);
    if (!game::IsKindOf(res, ".?AVDSPlayerEquipmentManageComponentResource@@")) return nullptr;
    void* cat = Rd<void*>(res, 0x170);
    static void* s_logged = nullptr;
    if (s_logged != res) {
        s_logged = res;
        for (const std::size_t off : {std::size_t{0x170}, std::size_t{0x178}}) {
            void* r = Rd<void*>(res, off);
            char key[33]{};
            const Guid id = Rd<Guid>(r, 0x10);
            for (int i = 0; i < 16; ++i) std::snprintf(key + 2 * i, 3, "%02X", id[i]);
            LOG("[cat] %s: %s, key %s", off == 0x170 ? "the cat" : "its tongue", r ? game::ClassName(r) : "none", key);
        }
        selfcheck::Auto("cat-model", game::IsKindOf(cat, ".?AVEntityResource@@"), "the cat's resource is %s", cat ? game::ClassName(cat) : "missing");
    }
    return game::IsKindOf(cat, ".?AVEntityResource@@") ? cat : nullptr;
}

void LogParts() {
    std::string names;
    const auto n = Rd<std::uint32_t>(g_cat, 0xA0);
    const char* comps = Rd<const char*>(g_cat, 0xA8);
    for (std::uint32_t i = 0; comps && i < n && i < 64; ++i) names += std::string(i ? " " : "") + game::ClassName(Rd<void*>(comps, std::size_t{i} * 8));
    LOG("[cat] %u components: %.900s", n, names.c_str());
}

// DSSimpleAnimationComponent: vf+0x68 (0x36F900) plays clip `n`; how 1: over and over. +0x30 its resource: vf+0x38 how many clips, +0x30 the
// clips (each +0x3C its seconds). +0x50 what plays now: +0xC the time in it.
int ClipCount(void* anim) {
    __try {
        void* const res = *reinterpret_cast<void**>(static_cast<char*>(anim) + 0x30);
        return res ? (*reinterpret_cast<int(__fastcall***)(void*)>(res))[0x38 / 8](res) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}
bool Play(void* anim, int n) {
    using Fn = void(__fastcall*)(void*, int, std::uint8_t how, float speed, float blend, float start);
    __try {
        reinterpret_cast<Fn>((*static_cast<void***>(anim))[0x68 / 8])(anim, n, 1, 1.f, 0.f, 0.f);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
float ClipSeconds(int n) { return Rd<float>(Rd<void*>(Rd<void*>(Rd<void*>(g_anim, 0x30), 0x30), std::size_t(n) * 8), 0x3C); }
float ClipTime() { return Rd<float>(Rd<void*>(g_anim, 0x50), 0xC); }

void StartClip(int n, unsigned long long now) {
    if (!Play(g_anim, n)) {
        selfcheck::Auto("cat-animates", false, "animation %d of %d could not be started", n, g_clips);
        g_anim = nullptr;
        return;
    }
    g_clip = n, g_clip_ms = now, g_clip_checked = false, g_clip_from = ClipTime();
    LOG("[cat] animation %d of %d, %.2f s long", n, g_clips, ClipSeconds(n));
    if (!g_all_shown) feed::Post("Cat animation %d of %d", n + 1, g_clips);
}

void Animate(unsigned long long now) {
    if (!g_anim) return;
    if (g_clip < 0) return StartClip(0, now);
    if (!g_clip_checked && now - g_clip_ms > 400) {
        g_clip_checked = true;
        const float at = ClipTime(), length = ClipSeconds(g_clip);
        if (length > 0.1f) selfcheck::Auto("cat-animates", at != g_clip_from, "animation %d is at %.2f of %.2f s after %llu ms", g_clip, at, length, now - g_clip_ms);
        if (length > g_longest_s) g_longest_s = length, g_longest = g_clip;
    }
    if (g_all_shown || now - g_clip_ms < kClipMs) return;
    if (g_clip + 1 < g_clips) return StartClip(g_clip + 1, now);
    g_all_shown = true;
    StartClip(g_longest, now);
    selfcheck::Ask("cat-moves", "Did the cat move by itself (tail, legs), not stiff like a statue?");
}

// By your right shoulder, a little behind. A transform's rows: right, ahead, up.
void Target(const game::WorldTransform& me, double (&to)[3]) {
    for (int k = 0; k < 3; ++k) to[k] = me.pos[k] + 0.9 * me.rot[k] - 0.3 * me.rot[3 + k];
    to[2] += 1.5;
}

}  // namespace

bool Wanted() { return g_wanted; }
void SetWanted(bool on) { g_wanted = on; }

void Tick(void* local_entity, bool loading, unsigned long long now) {
    if (g_cat && !Lives()) {
        LOG("[cat] the game took it away after %.1f s%s", (now - g_made_ms) / 1000.0, loading ? " (a load)" : "");
        g_cat = nullptr;
    }
    if (!local_entity || loading) return;
    void* res = CatResource(local_entity);
    const game::GameState state = game::ReadGameState();
    game::WorldTransform me{};
    const bool show = g_wanted && res && !state.cutscene && !game::PrivateRoom(state) && game::GetWorldTransform(local_entity, &me);
    if (!show) {
        if (g_cat) {
            LOG("[cat] taken away");
            game::RemoveEntity(g_cat, false);
            g_cat = nullptr;
        }
        return;
    }
    double to[3];
    Target(me, to);
    if (!g_cat) {
        std::copy(to, to + 3, g_at);
        game::WorldTransform at = me;
        std::copy(to, to + 3, at.pos);
        LOG("[cat] making it at %.1f %.1f %.1f", to[0], to[1], to[2]);
        g_cat = game::CreateEntity(res, at);
        if (!g_cat) {
            selfcheck::Auto("cat-shown", false, "the game did not make the cat");
            g_wanted = false;
            return;
        }
        g_cat_id = Rd<Guid>(g_cat, 0x10);
        g_made_ms = g_placed_ms = now, g_checked = g_asked = g_moving = false;
        g_anim = game::FindComponent(g_cat, "DSSimpleAnimationComponent");
        g_clips = g_anim ? std::clamp(ClipCount(g_anim), 0, 64) : 0;
        g_clip = -1, g_longest = 0, g_longest_s = 0, g_all_shown = false;
        LOG("[cat] %d animation(s)", g_clips);
        if (!g_clips) g_anim = nullptr;
        if (game::EntityCollision(g_cat)) game::SetEntityCollision(g_cat, false);
        LogParts();
        return;
    }
    // It floats where it is until you are 1.5 m from it, then comes after you, looking where it goes; at rest it looks at you. Put beside you
    // when you are suddenly far away.
    const double apart = std::hypot(to[0] - g_at[0], to[1] - g_at[1], to[2] - g_at[2]);
    const double step_ms = static_cast<double>(now - g_placed_ms);
    g_placed_ms = now;
    g_moving = apart > (g_moving ? 0.3 : 1.5);
    const double part = apart > 15 ? 1 : g_moving ? 1 - std::exp(-step_ms / 500) : 0;
    double look[2] = {(g_moving ? to[0] : me.pos[0]) - g_at[0], (g_moving ? to[1] : me.pos[1]) - g_at[1]};
    for (int k = 0; k < 3; ++k) g_at[k] += (to[k] - g_at[k]) * part;
    if (const double length = std::hypot(look[0], look[1]); length > 0.1) {
        const double turn = 1 - std::exp(-step_ms / 300);
        for (int k = 0; k < 2; ++k) g_ahead[k] += (look[k] / length - g_ahead[k]) * turn;
    }
    if (const double length = std::hypot(g_ahead[0], g_ahead[1]); length > 0.01) g_ahead[0] /= length, g_ahead[1] /= length;
    else g_ahead[0] = 0, g_ahead[1] = 1;  // turned right round
    const float ahead[2] = {static_cast<float>(g_ahead[0]), static_cast<float>(g_ahead[1])};
    game::WorldTransform at{};
    std::copy(g_at, g_at + 3, at.pos);
    at.pos[2] += 0.08 * std::sin(now % 6283 / 1000.0);
    at.rot[0] = ahead[1], at.rot[1] = -ahead[0], at.rot[3] = ahead[0], at.rot[4] = ahead[1], at.rot[8] = 1;
    game::PlaceEntity(g_cat, at);
    Animate(now);
    if (!g_checked && now - g_made_ms > 1000) {
        g_checked = true;
        const bool visible = game::EntityVisible(g_cat);
        const auto here = Rd<game::WorldTransform>(g_cat, 0xE8);
        const double off = std::hypot(here.pos[0] - g_at[0], here.pos[1] - g_at[1], here.pos[2] - g_at[2]);
        selfcheck::Auto("cat-shown", visible && off < 1, "the cat is %s, %.2f m from where it was put", visible ? "visible" : "HIDDEN", off);
    }
    if (!g_asked && now - g_made_ms > 5000) {
        g_asked = true;
        selfcheck::Ask("cat-shown", "Is a cat floating near you, by itself, not stuck to your body?");
    }
}

}  // namespace ds2coop::petcat
