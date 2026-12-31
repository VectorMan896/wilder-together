#pragma once
// Vehicle event 4.
// Playback uses the same two samples as the chassis, including during a turn.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <numbers>

namespace ds2coop::net {

struct Truck {
    float steer{}, input{};
    bool has_steer{}, has_input{};
    bool detailed{}, lamps{}, headlights{};
    bool boost{};
    std::uint8_t battery = 7; // 0..5 native colour state, 7 unavailable
    float angle[4]{}, travel[4]{};
    float speed{}; // mean rad/s, used only to disambiguate wrap between samples
    float raise{}; // metres the cabin stands above its rest on the suspension
    float lift{};  // metres the game lifts the truck because its wheels would be in the ground
    std::uint8_t stance{}; // how the arms stand for the ground, 0..3
};

using VehicleBytes = std::array<std::uint8_t, 24>;
inline constexpr float kWheelPi = std::numbers::pi_v<float>;

inline bool InRange(float x, float limit) {
    return std::isfinite(x) && std::abs(x) <= limit;
}

inline float WheelLift(bool contact, float limit, float offset, float distance) {
    return contact ? std::min(limit, limit + 2 * offset - distance) : 0.0f;
}

// Keep a usable legacy steering sample even if a wheel has yet to initialise.
inline void EncodeTruck(VehicleBytes& b, const Truck& t) {
    std::fill(b.begin() + 8, b.end(), std::uint8_t{});
    if (!t.has_steer || !InRange(t.steer, 1.5f)) return;
    std::memcpy(b.data() + 8, &t.steer, 4);
    b[12] = 1;
    if (!t.has_input || !InRange(t.input, 1)) return;
    std::memcpy(b.data() + 13, &t.input, 4);
    b[17] = 1;
    if (!t.detailed || !InRange(t.speed, 127)) return;
    for (int k = 0; k < 4; ++k)
        if (!InRange(t.angle[k], kWheelPi + .001f) || !InRange(t.travel[k], 1)) return;
    for (int k = 0; k < 4; ++k) {
        b[13+k] = static_cast<std::uint8_t>(128 + std::lround(t.angle[k] * (128 / kWheelPi)));
        b[18+k] = static_cast<std::uint8_t>(127 + std::lround(t.travel[k] * 127));
    }
    const auto steer = static_cast<std::int16_t>(std::lround(t.steer * 20000));  // a full truck's: the two bytes after it are the lift and 0
    std::memcpy(b.data() + 8, &steer, 2);
    b[10] = static_cast<std::uint8_t>(std::lround((t.lift > 0 ? std::min(t.lift, 1.f) : 0.f) * 200));
    b[11] = 0;
    b[12] = static_cast<std::uint8_t>(1 | (t.stance & 3) << 1 | std::lround(std::clamp(t.raise, 0.f, .31f) * 100) << 3);
    b[17] = static_cast<std::uint8_t>(0xA0 | (t.lamps ? 16 : 0) | (t.lamps && t.headlights ? 8 : 0) |
                                     (t.battery <= 5 ? t.battery : 7));
    b[22] = static_cast<std::uint8_t>((t.boost ? 128 : 0) | (63 + std::lround(t.input * 63)));  // never 255
    b[23] = static_cast<std::uint8_t>(127 + std::lround(t.speed));
}

inline Truck DecodeTruck(const VehicleBytes& b) {
    Truck t{};
    const bool full = (b[17] & 0xE0) == 0xA0;
    if ((b[12] & 1) && full) {
        std::int16_t steer = 0;
        std::memcpy(&steer, b.data() + 8, 2);
        t.steer = steer / 20000.f;
        t.has_steer = InRange(t.steer, 1.5f) && b[10] <= 200;
        if (!t.has_steer) t.steer = 0;
    } else if (b[12] & 1) {
        std::memcpy(&t.steer, b.data() + 8, 4);
        t.has_steer = InRange(t.steer, 1.5f);
        if (!t.has_steer) t.steer = 0;
    }
    if (b[17] == 1) {
        std::memcpy(&t.input, b.data() + 13, 4);
        t.has_input = InRange(t.input, 1);
        if (!t.has_input) t.input = 0;
    }
    if (!t.has_steer || !full || (b[17] & 7) == 6 ||
        (b[17] & 24) == 8 || std::find(b.begin()+18, b.end(), 255) != b.end()) return t;
    t.has_input = t.detailed = true;
    t.stance = b[12] >> 1 & 3;
    t.raise = (b[12] >> 3) / 100.f;
    t.lift = b[10] / 200.f;
    t.lamps = (b[17] & 16) != 0;
    t.headlights = (b[17] & 8) != 0;
    t.battery = b[17] & 7;
    for (int k = 0; k < 4; ++k) {
        t.angle[k] = (int(b[13+k]) - 128) * (kWheelPi / 128);
        t.travel[k] = (int(b[18+k]) - 127) / 127.f;
    }
    t.boost = (b[22] & 128) != 0;
    t.input = (int(b[22] & 127) - 63) / 63.f;
    t.speed = float(int(b[23]) - 127);
    return t;
}

// What kind of vehicle it is, for a game that does not have this very one: byte 13, while byte 12 (a truck's steering) and 17 are 0.
enum class VehicleKind : std::uint8_t { unknown = 0, truck = 1, bike = 2 };
inline void EncodeKind(VehicleBytes& b, VehicleKind kind) {
    if (!b[12] && !b[17]) b[13] = static_cast<std::uint8_t>(kind);
}
inline VehicleKind DecodeKind(const VehicleBytes& b) {
    if (b[12] & 1) return VehicleKind::truck;  // only a truck's steering is sent
    return !b[12] && !b[17] && b[13] <= 2 ? static_cast<VehicleKind>(b[13]) : VehicleKind::unknown;
}

inline Truck BlendTruck(const Truck& a, const Truck& b, float t, double gap_ms) {
    if (t >= 1) return b;
    if (t <= 0) return a;
    Truck out = a; // switch the lights only when playback reaches the event
    if (a.has_steer && b.has_steer) out.steer += (b.steer - a.steer)*t;
    if (a.has_input && b.has_input) out.input += (b.input - a.input)*t;
    if (!a.detailed || !b.detailed) return out;
    constexpr float tau = 2*kWheelPi;
    const float expected = gap_ms > 0 && gap_ms <= 200 ? (a.speed + b.speed)*.0005f*float(gap_ms) : 0;
    for (int k = 0; k < 4; ++k) {
        float delta = std::remainder(b.angle[k] - a.angle[k], tau);
        // Never spin up an unchanged (possibly locked) wheel to follow its neighbours.
        if (delta != 0) delta += tau * std::round((expected - delta)/tau);
        out.angle[k] = std::remainder(a.angle[k] + delta*t, tau);
        out.travel[k] += (b.travel[k] - a.travel[k])*t;
    }
    out.speed += (b.speed - a.speed)*t;
    out.raise += (b.raise - a.raise)*t;
    out.lift += (b.lift - a.lift)*t;
    return out;
}

} // namespace ds2coop::net
