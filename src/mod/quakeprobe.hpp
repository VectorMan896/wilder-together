#pragma once
// World events (issue #14), step 1: a log-only probe (docs/re/world-events.md). Earthquakes are started by the game's
// script natives StartEarthquake (0x1EA21A0: const GGUUID* resource, bool) and StartFarEarthquake (its worker
// 0x1E95AB0: const GGUUID* resource), each with the DSEarthquakeResource's GUID. Logging them in every player's game
// shows whether the same quakes start in each (then the host can send its own) or each world rolls its own.
// Sync (build after 75b6d09): the host decides. While connected, every near quake the host's game starts (any source:
// DSEarthquake slot +8) goes to the guests as a world event; a guest's game starts it with StartEarthquake, and the
// quakes its own game starts are dropped. Far quakes are not synced (their worker cannot be hooked:
// MH_ERROR_UNSUPPORTED_FUNCTION).
// Guests' quakes (the owner, 2026-12-24: "share guest quakes, ignore repeats for a few minutes"): each world's script
// starts an area's gate quake when its own player gets there (log 12-23 01:50:34 host, 01:51:18 a guest, same resource,
// 20 m apart). A guest's own quake is still not played there, but goes to the host, whose game plays it and sends it to
// everyone as its own. The host plays a resource at most once in kQuakeRepeatMs, whoever started it.

#include <array>
#include <cstdint>

#include "net/events.hpp"

namespace ds2coop::quakeprobe {

inline constexpr std::uint64_t kQuakeRepeatMs = 3 * 60 * 1000;

// The quakes played lately: Allow is true (and notes it) unless the same resource with the same flag played less than
// kQuakeRepeatMs ago. The flag counts: each quake starts twice, flag 1 then flag 0 some 6-10 s later (log 2026-12-24
// 01:43:46 / 01:43:56; [I] the warning, then the main shock), and the first build dropped the second as a repeat.
struct RepeatFilter {
    struct Seen {
        std::array<std::uint8_t, 16> guid{};
        std::uint8_t flag = 0;
        std::uint64_t ms = 0;
        bool used = false;
    };
    Seen seen[8];
    bool Allow(const std::array<std::uint8_t, 16>& guid, std::uint8_t flag, std::uint64_t now) {
        Seen* slot = nullptr;
        for (Seen& s : seen)
            if (s.used && s.guid == guid && s.flag == flag) slot = &s;
        if (slot && now - slot->ms < kQuakeRepeatMs) return false;
        if (!slot) {  // an unused entry, else the oldest
            slot = &seen[0];
            for (Seen& s : seen)
                if (!s.used || (slot->used && s.ms < slot->ms)) slot = &s;
        }
        *slot = {guid, flag, now, true};
        return true;
    }
};

// The main shock after a guest's warning: that guest's script may never ask for it (logs 2026-12-24 and 12-26). It comes 4.9 to 13.3 s
// after the warning (15 pairs, docs/re/world-events.md), so after 15 s without one the host plays it.
inline constexpr std::uint64_t kMainShockMs = 15 * 1000;
struct MainShock {
    std::array<std::uint8_t, 16> guid{};
    std::uint64_t due = 0;
    void Played(const std::array<std::uint8_t, 16>& g, std::uint8_t flag, bool guests, std::uint64_t now) {
        if (flag && guests) guid = g, due = now + kMainShockMs;
        else if (!flag && g == guid) due = 0;
    }
    bool Due(std::uint64_t now) {
        if (!due || now < due) return false;
        due = 0;
        return true;
    }
};

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame.
void Tick(std::uint64_t now);
// Game thread: a partner's earthquake event: on a guest the host's are played; on the host a guest's is played (and so
// sent to everyone) unless it is a repeat.
void Apply(int player, const net::WorldEvent& e);

}  // namespace ds2coop::quakeprobe
