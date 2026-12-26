#pragma once
// The name and distance of each teammate over their head (#39, docs/re/scan-cargo.md); the glow is scanglow's. After a scan also
// who dropped the cargo it found (#19): the game asks for a name only on one label it seldom shows (docs/re/cargo-labels.md). Shown for some seconds
// after your own Odradek scan, always, or never (co-op menu, Settings, Party).
#include <atomic>
#include <cmath>

#include "mod/game.hpp"
#include "net/pose.hpp"

namespace ds2coop::nametag {

enum Mode : int { kOff = 0, kAfterScan = 1, kAlways = 2 };
inline constexpr unsigned long long kScanMs = 10000;
extern std::atomic<int> g_mode;

struct Spot {
    float x = 0, y = 0;  // 0..1 across the screen, from the top left
    bool inside = false;  // false: the point is out of view, and x, y are the nearest place at the edge
};
// Where a world point is on the screen. The camera's rotation has its right, forward and up in rows, as every transform
// of the game; `hfov` in degrees across the whole width.
inline Spot Project(const game::WorldTransform& cam, float hfov, float width, float height, const double point[3]) {
    double d[3], v[3]{};
    for (int i = 0; i < 3; ++i) d[i] = point[i] - cam.pos[i];
    for (int row = 0; row < 3; ++row)
        for (int i = 0; i < 3; ++i) v[row] += d[i] * cam.rot[row * 3 + i];
    const double t = std::tan(hfov * 3.14159265358979 / 360), depth = std::fabs(v[1]) > 0.01 ? std::fabs(v[1]) : 0.01;
    double x = v[0] / (depth * t), y = v[2] / (depth * t) * (width / height);
    constexpr double kX = 0.92, kY = 0.86;
    Spot s;
    s.inside = v[1] > 0.01 && std::fabs(x) <= kX && std::fabs(y) <= kY;
    if (!s.inside) {
        if (v[1] <= 0.01 && std::fabs(x) < 0.01) x = 0.01;  // straight behind: any side will do
        const double k = std::fmax(std::fabs(x) / kX, std::fabs(y) / kY);
        // Behind you it goes to the left or right edge, never the middle of the screen.
        if (v[1] <= 0.01) y = std::fmax(-kY, std::fmin(kY, y)), x = x < 0 ? -kX : kX;
        else x /= k, y /= k;
    }
    s.x = static_cast<float>(0.5 + x / 2), s.y = static_cast<float>(0.5 - y / 2);
    return s;
}

// Game thread, every frame, after the bodies are placed. `scans`: your scan counter, another value after each scan, -1 unknown;
// `yaw`: where the last one went (scanglow::InScan).
void Tick(const game::GameState& w, const net::Pose& mine, int scans, std::int32_t yaw, unsigned long long now);
// Game thread only. Uses the same camera and horizontal field of view as the name tags.
bool Camera(game::WorldTransform* at, float* hfov);

bool Visible();
void Draw();  // the overlay's frame

}  // namespace ds2coop::nametag
