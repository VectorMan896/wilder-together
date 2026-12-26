#pragma once

#include <array>
#include <cmath>
#include <cstdint>

namespace ds2coop::truckseats {

using Point = std::array<double, 3>;
inline constexpr unsigned kSeats = 16;

inline bool Valid(Point p) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) &&
           std::hypot(p[0], p[1], p[2]) < 12;
}

inline Point ToWorld(const double* origin, const float* axes, Point p) {
    Point out{};
    for (int i = 0; i < 3; ++i)
        out[i] = origin[i] + axes[i]*p[0] + axes[i+3]*p[1] + axes[i+6]*p[2];
    return out;
}

inline double Distance(Point a, Point b) {
    return std::hypot(a[0]-b[0], a[1]-b[1], a[2]-b[2]);
}

using Id = std::array<std::uint8_t, 16>;

// A name is only a fallback for missing IDs. Never override contradictory GUIDs.
inline bool SameJoint(const Id& ref, const Id& bone, bool sameNonemptyName) {
    if (ref != Id{} && bone != Id{}) return ref == bone;
    return sameNonemptyName;
}

// Multiple slots can point to one joint, or to different joints in the same place.
struct Locations {
    std::array<Point, kSeats> points{};
    unsigned size{};
    bool Add(Point p) {
        if (size == kSeats || !Valid(p)) return false;
        for (unsigned i = 0; i < size; ++i)
            if (Distance(p, points[i]) < .15) return false;
        points[size++] = p;
        return true;
    }
};

// Game thread, no changes to player, vehicle or seat ownership.
void Reset();
bool Enabled();
void Tick(void* vehicle, void* driver, std::uint64_t now);
// Render thread. Only reads a snapshot.
void Options();
bool Visible();
void Draw();
}  // namespace ds2coop::truckseats
