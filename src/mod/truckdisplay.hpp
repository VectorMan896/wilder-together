#pragma once

#include <cmath>

#include "net/truck.hpp"

namespace ds2coop::vehicleprobe {
struct Vec4 { float x, y, z, w; };
static_assert(sizeof(Vec4) == 16);

// Native wheel axes are local +Z for steering and -X for roll.
inline Vec4 WheelRotation(float steer, float roll) {
    const float z = std::sin(.5f * steer), w = std::cos(.5f * steer);
    const float x = -std::sin(.5f * roll), c = std::cos(.5f * roll);
    return {w*x, z*x, z*c, w*c};
}

// A share of the charge that gives the game's battery state (0x1F14340: 30, 15 and 10 %); 5, charging, has a flag of its own.
inline float ChargeShare(unsigned state) {
    switch (state) {
    case 0: return 0.0f;
    case 2: return 0.2f;
    case 3: return 0.12f;
    case 4: return 0.05f;
    default: return 0.6f;
    }
}

// A load may reuse exactly the same player address. A temporarily missing player
// during a cutscene alone does not prove the world has changed.
inline bool WorldChanged(bool known, bool loading, const void* previous, const void* current) {
    return !known || loading || (previous && current && previous != current);
}

// A copy's engine as its sound wants it, from its driver's wheels (rad/s, their mean). The throttle is not sent: a truck that moves is
// taken to be driven, harder the faster it goes. The engine turns as at 0x247A402: wheel speed x gear x 60 / 2 pi.
struct EngineSound { float speed, throttle, rpm; };
inline EngineSound EngineOf(float wheels, float radius, float gear) {
    const float speed = wheels * radius, fast = std::fabs(speed);
    const float push = fast < 0.5f ? 0.0f : std::min(1.0f, 0.3f + fast / 25.0f);
    return {speed, speed < 0 ? -push : push, std::fabs(wheels * (gear != 0 ? gear : 1.0f)) * 9.5493f};
}

enum class CopyAction { keep_local, remove, display };
inline CopyAction DecideCopy(bool occupiedHere, bool driverConnected, bool staleRide) {
    if (occupiedHere) return CopyAction::keep_local;
    return !driverConnected || staleRide ? CopyAction::remove : CopyAction::display;
}

// Newer than the last one taken. Far older: their PC started again.
inline bool FreshSample(double incoming, double accepted) {
    return std::isfinite(incoming) && incoming >= 0 && (accepted < 0 || incoming > accepted || accepted - incoming > 5000);
}
}  // namespace ds2coop::vehicleprobe
