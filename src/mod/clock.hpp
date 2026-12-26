#pragma once
// One clock for every world (issue #25): each game kept its own time of day, so a player who slept moved only their
// own. The host's clock counts: the host sends its hour in its roster (every 2 s), and a guest whose clock is more
// than kClockSlackHours off sets its own to the host's with the game's own setter (Game_SetTimeOfDayTimeOnly
// 0x74D390, docs/re/enemy-sync-spec.md section 8), never in a load or a cutscene. Only the hour: each save keeps its
// own day count. A guest who sleeps is set back to the host's hour within seconds; the guest's save stores the host's
// clock. A story moment can hold the host's clock (at 7.50 h for 12 minutes, 2026-12-24): the guest's is then held too, in
// small steps, instead of running on and jumping back a quarter of an hour every 30 s.
// When the host rested, or is only ahead, the guest's clock runs there in kGlideSeconds with the game's own glide (0x74D370): it
// jumped from night to day at once (the owner, 2026-12-23). It only runs forward: a guest who is ahead is still set back at once.

namespace ds2coop::clock {

inline constexpr float kClockSlackHours = 0.25f, kHeldSlackHours = 0.02f;

inline constexpr float kGlideSeconds = 5.0f;

// Whether the host's hour has just jumped (a rest): then the way there is forward, however long it is.
struct HourJump {
    float hour = -1.0f;
    unsigned long long at = 0;
    bool Recent(float host, unsigned long long now) {
        const float d = host - hour, step = d < 0 ? d + 24.0f : d;
        if (hour >= 0 && step > kClockSlackHours) at = now;
        hour = host;
        return at && now - at < 15000;
    }
};

// Whether the host's hour stands still: the same for 5 s (a running clock moves 0.01 h in about 1.2 s).
struct HeldClock {
    float hour = -1.0f;
    unsigned long long since = 0;
    bool Held(float host, unsigned long long now) {
        if (host != hour) hour = host, since = now;
        return now - since >= 5000;
    }
};

// Game thread, every frame.
void Tick(void* local_entity, unsigned long long now);

}  // namespace ds2coop::clock
