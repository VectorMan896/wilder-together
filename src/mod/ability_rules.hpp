#pragma once
// The limits of the characters' powers (#59; the owner, 2026-12-26), without the game: abilities.cpp does the rest.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

#include "mod/perks.hpp"

namespace ds2coop::abilities {
using perks::Point;
using perks::Time;

// Wire steps (WorldEvent kind power). Only these four transitions have one-shot cues.
enum Step : std::uint8_t { jump_out, jump_in, dive, under, up, rain, kSteps };
struct Cue {
    const char* name;
    const char* alternate;
    const char* last = nullptr;
};
constexpr Cue SoundFor(std::uint8_t step) {
    switch (step) {
    case jump_out: return {"sd_sfx_chr_higgs_effect_warp", "sd_sfx_sam_mvmt_jump_whoosh"};
    case jump_in: return {"sd_sfx_item_sync_warp_in", "sd_sfx_sam_mvmt_jump_double_whoosh"};
    case dive: return {"sd_sfx_gm_effect_tar_dive", "sd_sfx_bt_area_tar_wave_medium"};
    // A BT's hands coming through the tar; its sounds may be loaded only near BTs, then the tar's own.
    case under: return {"sd_sfx_hunter_pt_tar_mov_short", "sd_sfx_bt_area_tar_bubble_boil_plop", "sd_sfx_mvmt_tar_splash_impact"};
    case up: return {"sd_sfx_mvmt_tar_splash_impact", "sd_sfx_bt_area_tar_bubble_boil_plop"};
    default: return {};
    }
}

// Case matters. Prefer a transition-specific resource, then a known player effect.
// Candidate priority is shared by the costume, the underlying player and local Sam.
struct Visual {
    std::array<const char*, 6> names{};
    Time duration{};
    float scale = 1;
};
constexpr Visual VisualFor(std::uint8_t step) {
    switch (step) {
    case jump_out: return {{"DSVehicle_ChiralJump"}, 2500};  // the jumps' are the owner's picks of 2026-12-26, seen in the try-out
    case jump_in: return {{"Effect_PowerGloveElectricAttackSmall"}, 2500};
    case dive: return {{"effect_tar_dive", "effect_hide_tar_dive", "effect_dive_tar", "Effect_HunterDragTar"}, 2000};
    case under:  // one splash of many along her way
    case up: return {{"effect_tar_surfacing", "effect_hide_tar_appear", "effect_appear_tar", "effect_coffinboard_down_tar", "Effect_HunterDragTar"}, 2000};
    default: return {};
    }
}
inline constexpr Visual kPuddle{{"effect_hide_tar"}, 2000};  // beside the splash where she comes up, and where she stands under the ground
// Beside those of a jump. Too small as the game has them, on a body.
inline constexpr Visual kBubbles{{"Effect_BodyBubble"}, 2500, 3}, kDust{{"Effect_FewGravityUnitChiralDust", "Effect_BodyBubble"}, 2500, 3};

// What shows over her while she is under: splashes along her way, never more than fit in kSplashes, and a still pool where she stands,
// until the next splash.
struct Splashes {
    static constexpr int kSplashes = 9;
    static constexpr Time kSoonest = 250, kStill = 600;
    static constexpr double kApart = 1.5, kStep = 0.3;
    Time until = 0, last = 0, still_since = 0;
    Point at{}, still_at{};
    int count = 0;
    bool pool = false;

    void Begin(Time now, Time length, Point me) { *this = {}, until = now + length, last = still_since = now, at = still_at = me; }
    bool Due(Time now, Point me) {
        if (now >= until || now < last + kSoonest || me.Distance(at) < kApart) return false;
        last = now, at = me, ++count, pool = false;
        return true;
    }
    bool Rests(Time now, Point me) {
        if (me.Distance(still_at) >= kStep) still_at = me, still_since = now;
        if (pool || now >= until || now < still_since + kStill) return false;
        at = me;
        return pool = true;
    }
};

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
inline constexpr double kLandAbove = 0.15;  // she arrives this far over the ground, so that the game plays its landing
inline constexpr Time kBackMs = 10000, kJumpRestMs = 5000;
inline constexpr Time kSoftMs = 3000;  // after a jump or a dive: a fall does no harm
inline constexpr Time kTrailMs = 400;  // the jump's trail
// Tomorrow: this long under the ground at most.
inline constexpr Time kUnderMs = 20000, kDiveRestMs = 5000;
inline constexpr double kUnderRate = 2;  // times her own speed
// Rainy: rain and repairs, then a rest.
inline constexpr Time kRainMs = 10000, kRainRestMs = 60000;

struct Jumps {
    static constexpr int kKept = 8;
    std::array<Point, kKept> homes{};  // where her jumps began, the last one last
    int count = 0;
    Time back_until = 0, ready = 0;
    enum class Press { jump, back, rest };

    Point Home() const { return count ? homes[count - 1] : Point{}; }
    void Look(Time now, Point me) {
        if (count && !(me.Distance(Home()) <= kBackMetres)) Forget();  // too far for the ground there to be loaded
        if (now >= back_until) back_until = 0;
    }
    Press Ask(Time now) const { return back_until > now ? Press::back : now < ready ? Press::rest : Press::jump; }
    void Jumped(Time now, Point from) {
        if (count == kKept) std::copy(homes.begin() + 1, homes.end(), homes.begin()), --count;
        homes[count++] = from, back_until = now + kBackMs, ready = now + kJumpRestMs;
    }
    // The jump before that one can be taken back too, while she rests.
    void Back(Time now) {
        if (count) --count;
        ready = now + kJumpRestMs, back_until = count ? ready : 0;
    }
    void Forget() { count = 0, back_until = 0; }
};

// In front of the game's question whether a stabilizer catches a fall (rcx: its state, the player at +0x30): yes for the player at
// `*spared`. Its callers count on every register but rax, rcx, xmm0 and xmm1, so no C++ function can stand there.
inline std::vector<std::uint8_t> FallGate(const void* spared, const void* original) {
    std::vector<std::uint8_t> c;
    const auto load = [&](const void* p) {  // mov rax, p
        const auto v = reinterpret_cast<std::uint64_t>(p);
        c.insert(c.end(), {0x48, 0xB8});
        for (int i = 0; i < 8; ++i) c.push_back(static_cast<std::uint8_t>(v >> i * 8));
    };
    load(spared);
    c.insert(c.end(), {0x48, 0x8B, 0x00, 0x48, 0x85, 0xC0, 0x74, 0x09,  // mov rax, [rax]; test rax, rax; je game
                       0x48, 0x3B, 0x41, 0x30, 0x75, 0x03,              // cmp rax, [rcx+30h]; jne game
                       0xB0, 0x01, 0xC3});                              // mov al, 1; ret
    load(original);
    c.insert(c.end(), {0xFF, 0x20});  // game: jmp [rax]
    return c;
}

// Tomorrow's dive: how far under her place the character is seen, `ms` into going down and into coming up. The player's own body
// stays on the ground (sunk itself, the game had it fall and land). Under, she waits far below, not hidden: the game draws
// no effect whose owner is hidden.
inline constexpr Time kSinkMs = 900, kRiseMs = 700;
inline constexpr double kDeep = 2.0, kUnderDeep = 15.0;
inline double SunkDown(Time ms) { return ms < kSinkMs ? std::max(kDeep * ms / kSinkMs, 0.001) : kUnderDeep; }
inline double SunkUp(Time ms) { return ms < kRiseMs ? kDeep * (kRiseMs - ms) / kRiseMs : 0; }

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
