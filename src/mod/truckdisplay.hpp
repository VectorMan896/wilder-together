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
// taken to be driven, harder the faster it goes. A copy has no gear, so the engine's speed is after logged rides (docs/re/vehicles.md).
struct EngineSound { float speed, throttle, rpm; };
inline EngineSound EngineOf(float wheels, float radius) {
    const float speed = wheels * radius, fast = std::fabs(speed);
    const float push = fast < 0.5f ? 0.0f : std::min(1.0f, 0.3f + fast / 25.0f);
    const float rpm = speed < 0 ? std::min(9000.0f, 1300 * fast) : std::min(5400.0f, 1100 * fast);
    return {speed, speed < 0 ? -push : push, rpm};
}

// A driver for a truck nobody sits in here: what the game's sound asks of a vehicle's driving object (docs/re/vehicles.md, "The engine from
// outside"). Lent only while the sound is worked out. The rest stays 0; big enough for any field of the game's own.
struct LentDriving {
    void* const* table = kTable;       // its functions: 3 whether it drives backwards, 4 how hard it brakes
    float throttle = 0, unread[2] = {};  // +0x8
    float boost = 1;                   // +0x14: above 1 while boosting
    char rest[0x200 - 0x18] = {};

private:
    static void Nothing(void*) {}
    static bool Backwards(const LentDriving* d) { return d->throttle < 0; }
    static float Brakes(const LentDriving*) { return 0; }
    static inline void* const kTable[8] = {
        reinterpret_cast<void*>(&Nothing), reinterpret_cast<void*>(&Nothing), reinterpret_cast<void*>(&Nothing), reinterpret_cast<void*>(&Backwards),
        reinterpret_cast<void*>(&Brakes),  reinterpret_cast<void*>(&Nothing), reinterpret_cast<void*>(&Nothing), reinterpret_cast<void*>(&Nothing)};
};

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
