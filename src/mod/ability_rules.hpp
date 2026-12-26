#pragma once
// The limits of the characters' powers (#59; the owner, 2026-12-26), without the game: abilities.cpp does the rest.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>

#include "mod/perks.hpp"

namespace ds2coop::abilities {
using perks::Point;
using perks::Time;

// Wire steps (WorldEvent kind power). Only these four transitions have one-shot cues.
enum Step : std::uint8_t { jump_out, jump_in, dive, under, up, rain, kSteps };
struct Cue {
    const char* name;
    const char* alternate;
};
constexpr Cue SoundFor(std::uint8_t step) {
    switch (step) {
    case jump_out: return {"sd_sfx_chr_higgs_effect_warp", "sd_sfx_sam_mvmt_jump_whoosh"};
    case jump_in: return {"sd_sfx_item_sync_warp_in", "sd_sfx_sam_mvmt_jump_double_whoosh"};
    case dive: return {"sd_sfx_gm_effect_tar_dive", "sd_sfx_bt_area_tar_wave_medium"};
    case up: return {"sd_sfx_mvmt_tar_splash_impact", "sd_sfx_bt_area_tar_bubble_boil_plop"};
    default: return {};
    }
}

// Case matters. Prefer a transition-specific resource, then a known player effect.
// Candidate priority is shared by the costume, the underlying player and local Sam.
struct Visual {
    std::array<const char*, 6> names{};
    Time duration{};
};
constexpr Visual VisualFor(std::uint8_t step) {
    switch (step) {
    case jump_out: return {{"DSVehicle_ChiralJump", "Effect_ChiralJump", "effect_ChiralJump"}, 1500};
    case jump_in: return {{"DSVehicle_ChiralLanding", "effect_ChiralLanding", "effect_ChiralJump_reverse", "Effect_ChiralJump", "effect_ChiralJump"}, 1500};
    case dive: return {{"effect_tar_dive", "effect_hide_tar_dive", "effect_dive_tar", "effect_hide_tar", "Effect_HunterDragTar"}, 28000}  /* until she is up; this long if that is lost */;
    case up: return {{"effect_tar_surfacing", "effect_hide_tar_appear", "effect_appear_tar", "effect_coffinboard_down_tar", "Effect_HunterDragTar"}, 2000};
    default: return {};
    }
}

// Wwise's AkWorldTransform. DS2 uses x,z,y for vectors and positions.
struct EmitterTransform {
    float front[3]{0, 0, 1}, top[3]{0, 1, 0};
    double position[3]{};
    explicit EmitterTransform(const double p[3]) : position{p[0], p[2], p[1]} {}
};
static_assert(sizeof(EmitterTransform) == 48 && offsetof(EmitterTransform, position) == 24);

inline float Gain(double distance) {
    if (!(distance >= 0 && distance < 90)) return 0;
    return static_cast<float>(.85 * std::min(1.0, (90 - distance) / 75));
}

// Fragile: a jump to where you look, then one jump back to where you stood.
inline constexpr double kJumpMetres = 30, kBackMetres = 150;
inline constexpr Time kBackMs = 60000, kJumpRestMs = 20000;
// Tomorrow: this long under the ground at most.
inline constexpr Time kUnderMs = 20000, kDiveRestMs = 20000;
// Rainy: rain and repairs, then a rest.
inline constexpr Time kRainMs = 10000, kRainRestMs = 60000;

struct Jumps {
    Point home{};
    Time home_until = 0, ready = 0;
    enum class Press { jump, back, rest };

    void Look(Time now, Point me) {  // the way back is forgotten: too late, or too far for the ground there to be loaded
        if (home_until && (now >= home_until || !(me.Distance(home) <= kBackMetres))) home_until = 0;
    }
    Press Ask(Time now) const { return home_until > now ? Press::back : now < ready ? Press::rest : Press::jump; }
    void Jumped(Time now, Point from) { home = from, home_until = now + kBackMs, ready = now + kJumpRestMs; }
    void Back(Time now) { home_until = 0, ready = now + kJumpRestMs; }
};

// Something that runs for a while and then rests, counted from its end.
struct Spell {
    Time until = 0, ready = 0;
    bool On(Time now) const { return now < until; }
    bool Can(Time now) const { return now >= until && now >= ready; }
    void Start(Time now, Time length, Time rest) { until = now + length, ready = until + rest; }
    void End(Time now, Time rest) { until = now, ready = now + rest; }
};

// Where you look: the first ground the camera's line meets, from beside you on, at most kJumpMetres away. Looking over open
// ground or into the sky: the ground below the line's end. `ground(p, &z)` finds ground within 2 m above or below p.
template <class Ground>
bool FindTarget(Point eye, const float forward[3], Point me, Ground ground, Point* out) {
    const auto at = [&](double s) { return Point{eye.x + forward[0] * s, eye.y + forward[1] * s, eye.z + forward[2] * s}; };
    const double beside = (me.x - eye.x) * forward[0] + (me.y - eye.y) * forward[1] + (me.z - eye.z) * forward[2];
    const auto good = [&](Point p) { return p.Valid() && p.Distance(me) >= 2 && p.Distance(me) <= kJumpMetres + 3; };
    double z = 0, last = std::max(beside, 0.0) + 1;
    for (double s = last; s <= last + 200 && at(s).Distance(me) <= kJumpMetres; s += 0.5) {
        const Point p = at(s);
        if (ground(p, &z) && z >= p.z) return *out = {p.x, p.y, z}, good(*out);
        last = s;
    }
    const Point end = at(last);
    for (double down = 0; down <= 30; down += 3)
        if (ground(Point{end.x, end.y, end.z - down}, &z)) return *out = {end.x, end.y, z}, good(*out);
    return false;
}

// A sampled rain condition is 4*z - 2. DS2 treats values below -0.3 as wet.
// Target -1 (full ordinary rain), staying above the -1.3 heavy threshold.
// Convert the horizontal world location once, before the sampler consumes its input.
struct Shower {
    double x{}, y{}, sx{}, sy{};
    Time until{};

    bool Begin(Time now, Time duration, const double pos[3], double ox, double oy,
               float scaleX, float scaleY, float biasX, float biasY, int width, int height) {
        if (!duration || !std::isfinite(pos[2]) || width <= 1 || height <= 1 ||
            !std::isfinite(scaleX) || !std::isfinite(scaleY) || scaleX == 0 || scaleY == 0) return false;
        x = (pos[0] - ox) * scaleX + biasX;
        y = (pos[1] - oy) * scaleY + biasY;
        if (!(x >= 0 && x <= width && y >= 0 && y <= height)) return false;
        sx = 1.0 / scaleX;
        sy = 1.0 / scaleY;
        until = now + duration;
        return true;
    }
    bool Covers(float u, float v, Time now) const {
        if (now >= until) return false;
        const double dx = (u - x) * sx, dy = (v - y) * sy;
        return dx * dx + dy * dy <= 80.0 * 80.0;
    }
    static float Wet(float value) {
        return std::isfinite(value) && value > .25f ? .25f : value;
    }
};
}  // namespace ds2coop::abilities
