#include "mod/clock.hpp"

#include <windows.h>

#include <cmath>
#include <cstdint>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/solo_area.hpp"

namespace ds2coop::clock {
namespace {

using SetHourFn = void(__fastcall*)(float hour);
using GlideFn = void(__fastcall*)(float hour, float seconds);
constexpr int kMaxLogged = 30;

unsigned long long g_checked_ms = 0, g_set_ms = 0, g_glide_end = 0;
int g_logged = 0;
bool g_off = false;  // the setter faulted: the clock is left alone for the rest of the run

// The time object: [game module global] +0x58; +0x20 hour f32 (0..24), +0x28 day.
void* TimeObject() {
    void* gm = nullptr;
    void* tod = nullptr;
    if (!game::ReadMemory(game::Get().game_module_global, &gm, 8) || !gm) return nullptr;
    if (!game::ReadMemory(static_cast<char*>(gm) + 0x58, &tod, 8)) return nullptr;
    return tod;
}

bool ReadHour(float* hour, int* day) {
    void* tod = TimeObject();
    return tod && game::ReadMemory(static_cast<char*>(tod) + 0x20, hour, 4) &&
           game::ReadMemory(static_cast<char*>(tod) + 0x28, day, 4) && *hour >= 0.0f && *hour < 24.0f;
}

bool CallSetHour(float hour) {
    __try {
        reinterpret_cast<SetHourFn>(game::Get().time_of_day_set)(hour);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool CallGlide(float hour) {
    __try {
        reinterpret_cast<GlideFn>(game::Get().time_of_day_glide)(hour, kGlideSeconds);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The shortest way round the clock from `a` to `b`, in hours (-12..12).
float HourGap(float a, float b) {
    float d = std::fmod(b - a, 24.0f);
    if (d > 12.0f) d -= 24.0f;
    if (d < -12.0f) d += 24.0f;
    return d;
}

}  // namespace

void Tick(void* local_entity, unsigned long long now) {
    if (g_off || !game::Get().game_module_global || now - g_checked_ms < 1000) return;
    g_checked_ms = now;
    float hour = 0.0f;
    int day = 0;
    const game::GameState gs = game::ReadGameState();
    // In a fight of its own the story sets the hour: neither the host's from there nor a guest's there.
    const bool have = local_entity && !gs.loading && !solo::OwnPlace(game::CurrentArea()) && ReadHour(&hour, &day);
    if (session::MyPlayer() == 0) {  // the host: its clock goes out with the roster
        session::SetHostHour(have ? hour : -1.0f);
        return;
    }
    static bool s_in_world = false;  // corrected once since the last load: the first one is at once
    if (!have) s_in_world = false;
    float host = 0.0f;
    if (!have || gs.cutscene || !game::Get().time_of_day_set || !session::Active() || !session::PartnerConnected() ||
        !session::HostHour(&host))
        return;
    static HeldClock s_host;
    static HourJump s_jump;
    const bool jumped = s_jump.Recent(host, now);
    static bool s_held = false;
    const bool held = s_host.Held(host, now);
    if (held != s_held && g_logged++ < kMaxLogged)
        LOG("[clock] the host's clock %s at %.2f h", held ? "stands still: yours is held there too" : "runs again", host);
    s_held = held;
    const float gap = HourGap(hour, host);
    if (now < g_glide_end) return;  // on its way
    const bool first = !s_in_world;
    s_in_world = true;
    if (std::fabs(gap) <= (held ? kHeldSlackHours : kClockSlackHours) || now - g_set_ms < (held ? 1000u : 10000u)) return;
    g_set_ms = now;
    const bool glide = !first && std::fabs(gap) > kClockSlackHours && (gap > 0 || jumped) && game::Get().time_of_day_glide;
    if (!(glide ? CallGlide(host) : CallSetHour(host))) {
        g_off = true;
        LOG("[clock] the game's time setter faulted: this world's clock is left alone from now on");
        return;
    }
    if (glide) {
        g_glide_end = now + static_cast<unsigned long long>(kGlideSeconds * 1000) + 500;
        if (g_logged++ < kMaxLogged) LOG("[clock] this world's time runs to the host's in %.0f s: %.2f h -> %.2f h", kGlideSeconds, hour, host);
        return;
    }
    float after = 0.0f;
    int day_after = 0;
    ReadHour(&after, &day_after);
    if (std::fabs(gap) > kClockSlackHours && g_logged++ < kMaxLogged)
        LOG("[clock] this world's time set to the host's: %.2f h -> %.2f h (host %.2f h, %+.2f h off; day %d -> %d)",
            hour, after, host, gap, day, day_after);
}

}  // namespace ds2coop::clock
