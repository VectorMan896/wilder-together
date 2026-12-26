#pragma once
#include <bitset>
#include <cstdint>

namespace ds2coop::pairfocus {

// Windows may report a null receiving HWND for a cross-thread transfer. Accept an
// unknown destination only during a verified handoff, never over a known other app.
enum class Destination { unknown, peer, other };
constexpr bool KeepPlaying(bool visible, bool fresh, bool handoff, Destination to) {
    return visible && to != Destination::other &&
           (handoff || (fresh && to == Destination::peer));
}

// An Alt+Tab transition may visit the shell before the destination window.
// Once started, finish the same loss even if the foreground sample expires.
constexpr bool MayGrab(bool tracked, bool away, bool foreground) {
    return !tracked || (foreground && !away);
}

constexpr bool KeepCoop(bool active, bool visible, bool fresh, bool started) {
    return active && visible && (fresh || started);
}

// Only remember the two Alt modifiers DS2 actually received. Windows can
// route the matching release to a different window during Alt+Tab.
struct AltState {
    bool down[2]{};
    void Observe(bool right, bool pressed) { down[right] = pressed; }
    bool Take(bool right) {
        const bool held = down[right];
        down[right] = false;
        return held;
    }
};

// What the game saw go down and not come up yet: keys (by code, 0..511) and mouse buttons (bits). The menu keeps input
// from the game while it is open, so the release of something held when it opened never reached the game, which went on
// holding it (the owner, 2026-12-24). Those releases, and only those, are passed on.
struct HeldInput {
    std::bitset<512> keys;
    unsigned buttons = 0;
    void Key(unsigned code, bool down) { keys.set(code & 511, down); }
    void Buttons(unsigned down, unsigned up) { buttons = (buttons | down) & ~up; }
    bool ReleasesKey(unsigned code, bool down) const { return !down && keys.test(code & 511); }
    bool ReleasesButton(unsigned up) const { return (buttons & up) != 0; }
};

// A raw mouse packet's button flags: bits 0, 2, 4, 6, 8 a press and the bit above each its release, as one bit a button.
constexpr unsigned RawButtons(unsigned flags, bool up) {
    unsigned out = 0;
    for (int i = 0; i < 5; ++i) out |= ((flags >> (2 * i + (up ? 1 : 0))) & 1u) << i;
    return out;
}

constexpr bool Recent(std::uint64_t now, std::uint64_t at) {
    return at && now >= at && now - at <= 250;
}

}  // namespace ds2coop::pairfocus
