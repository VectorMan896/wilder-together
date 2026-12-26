#pragma once
// The game's own scan glow on teammates and the cargo they carry, for some seconds after your scan (#39,
// docs/re/scan-cargo.md). Bodies have their player's suit colour (a scanned porter is blue, a MULE red), cargo has the
// look the game gives cargo.

#include <cmath>
#include <cstdint>
#include <vector>

namespace ds2coop::scanglow {

// When your scan's wave is this far, after the button. Measured (2026-12-25, 14 glows the game put on): 29 m 1.10 s, 90 m 1.55 s, 172 m 2.15 s.
inline unsigned long long WaveMs(double metres) {
    return static_cast<unsigned long long>(890 + metres * 7.35);
}

// Your scan goes where the camera looks, `yaw` as CountScans reads it (1/65536 turns, -1 unknown: everywhere), and is 135 degrees
// wide: what the game gives its launcher 0xDDA540 (docs/re/copy-scan-direction.md).
inline constexpr double kScanDegrees = 135;
inline bool InScan(double dx, double dy, std::int32_t yaw) {
    if (yaw < 0) return true;
    const double off = std::remainder(std::atan2(dy, dx) - yaw / 65536.0 * 6.283185307179586, 6.283185307179586);
    return std::fabs(off) <= kScanDegrees / 360 * 3.141592653589793;
}
// Who a scan found, decided once for each when its wave comes by: walking into its place afterwards does not count.
struct ScanReach {
    unsigned passed = 0, hit = 0;
    bool At(int who, const double from[3], const double at[3], std::int32_t yaw, unsigned long long since_scan) {
        const double dx = at[0] - from[0], dy = at[1] - from[1];
        if (const unsigned bit = 1u << who; !(passed & bit) && since_scan >= WaveMs(std::hypot(dx, dy, at[2] - from[2])))
            passed |= bit, hit |= InScan(dx, dy, yaw) ? bit : 0;
        return hit >> who & 1;
    }
};

// The glow fades in: a name shown with it waits this long more (the owner, 2026-12-25: the name came slightly sooner).
inline constexpr unsigned long long kFadeInMs = 300;

// Game thread: the outline the game has on this piece of cargo now, in white (Rainy mends it). False: it has none.
bool Whiten(void* entity);
// Game thread: the BTs (entity ids) that have a red outline from now on, whether you can see them or not; the others lose it.
void MarkBts(const std::vector<std::uint64_t>& ids);
// Start-up thread.
void Install();
// Game thread: a new entity; those with a glow of their own are kept, to log it after a scan.
void NoteEntity(void* entity);
// Any thread: a teammate's scan was just launched here and marks what it finds; logs what that was.
void NotePartnerScan();
// Game thread, each frame. `on`: teammates glow now; `scanned`: you scanned in this frame; `yaw`: where to (InScan).
void Tick(bool on, bool scanned, std::int32_t yaw, unsigned long long now);

}  // namespace ds2coop::scanglow
