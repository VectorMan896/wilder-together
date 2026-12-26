#pragma once
#include <cstdint>

namespace ds2coop::playtime {

// Pair releases with their original decision even if a peer disconnects or
// a load starts inside the menu. The game's jobs may switch threads.
struct Stack {
    unsigned depth = 0;
    std::uint64_t bypass = 0;
    bool Push(bool skip) {
        if (depth++ > 63) return false;  // overflow passes through in both directions
        bypass = (bypass << 1) | unsigned(skip);
        return skip;
    }
    bool Pop() {
        if (!depth || --depth >= 64) return false;
        const bool skip = (bypass & 1) != 0;
        bypass >>= 1;
        return skip;
    }
};

// Only the radial selector bypasses Pause. Esc keeps the game's own input capture.
constexpr bool BypassPause(unsigned reason) { return reason == 2; }
constexpr bool LiveEsc(std::uint64_t bits, int count, bool menu, bool blocked, bool other) {
    constexpr auto esc = 1ull << 2;
    constexpr auto special = (1ull << 4) | (1ull << 5) | (1ull << 8) | (1ull << 9) |
                             (1ull << 12) | (1ull << 45);
    return (bits & (esc | special)) == esc && count == 1 && menu && !blocked && !other;
}
// A selector opening is the only point where the capture request may be
// cancelled. Never interrupt an active capture or its resource cleanup.
constexpr bool CancelCapture(bool connected, bool bypassed, bool sameElement, unsigned before,
                             unsigned after, bool retained) {
    // Two bytes at +170: requested (low), capture state (high).
    return connected && bypassed && sameElement && before == 0 && after == 1 && !retained;
}
constexpr bool Live(bool active, bool known, bool loading, bool cinematic, std::uint64_t lo) {
    constexpr auto transition = (1ull << 14) | (1ull << 15) | (1ull << 41) | (1ull << 42);
    return active && known && !loading && !cinematic && !(lo & transition);
}
constexpr bool Slow(float current, float target, int pauses) {
    return !pauses && current > 0 && current < 1 && current == target;
}

}  // namespace ds2coop::playtime
