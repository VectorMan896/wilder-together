#pragma once
// The rules of hookline.cpp without the game (tests/test_main.cpp, TestHooks).
#include <algorithm>
#include <cmath>

namespace ds2coop::hookline {

using Time = unsigned long long;
inline constexpr Time kEveryMs = 50, kFreshMs = 1000;  // told this often; without news for this long it is gone
inline constexpr int kPoints = 20;                     // the line of the game's own hook (0x1FE4AC6)
inline constexpr double kStep = 2, kFarthest = 60;     // m between two of its points at most (0x1FE7560); a hook farther from its gun is not shown

inline double Apart(const double* a, const double* b) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }

// Where the hook is drawn `age` ms after its newest place came: on its way there from where it was drawn then.
inline void Between(const double from[3], const double to[3], Time age, double out[3]) {
    const double t = std::min(1.0, double(age) / kEveryMs);
    for (int i = 0; i < 3; ++i) out[i] = from[i] + (to[i] - from[i]) * t;
}

// The line's points, straight from the hook to the gun, those that are not needed at the gun: as the game lays a pulled one. Its model has
// joints for that many and no more.
inline void Line(const double hook[3], const double gun[3], float out[kPoints][3]) {
    const double length = Apart(hook, gun), step = std::max(kStep, length / (kPoints - 1));
    for (int i = 0; i < kPoints; ++i) {
        const double t = length > 0 ? std::min(1.0, i * step / length) : 1;
        for (int k = 0; k < 3; ++k) out[i][k] = static_cast<float>(hook[k] + (gun[k] - hook[k]) * t);
    }
}

// The line the game drew (the sum of its joints' lengths) is the one between hook and gun. It can be a frame old: the hook flies.
inline bool AsLong(double drawn, double real) { return drawn > 0 && std::fabs(drawn - real) <= 1 + 0.2 * real; }

}  // namespace ds2coop::hookline
