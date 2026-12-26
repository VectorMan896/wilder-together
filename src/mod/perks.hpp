#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace ds2coop::perks {
using Time = std::uint64_t;
enum class Character { none, fragile, tomorrow, rainy, higgs, mama, lockne, count };

constexpr Character For(std::string_view name) {
    if (name == "Fragile") return Character::fragile;
    if (name == "Tomorrow") return Character::tomorrow;
    if (name == "Rainy") return Character::rainy;
    if (name == "Higgs") return Character::higgs;
    if (name == "M\xC3\xA5lingen") return Character::mama;
    if (name == "Lockne") return Character::lockne;
    return Character::none;
}

struct Point {
    double x{}, y{}, z{};
    bool Valid() const { return std::isfinite(x) && std::isfinite(y) && std::isfinite(z); }
    double Distance(Point p) const { return std::hypot(x - p.x, y - p.y, z - p.z); }
};

constexpr bool Twins(Character a, Character b) {
    return (a == Character::mama && b == Character::lockne) ||
           (a == Character::lockne && b == Character::mama);
}

constexpr bool SensesBTs(Character who) {
    return who == Character::tomorrow || who == Character::fragile || who == Character::higgs;
}

constexpr bool Fresh(Time now, Time pose, Time status, Time worn) {
    return pose && status && worn && now >= pose && now - pose <= 500 &&
           now >= status && now - status <= 1000 && now >= worn && now - worn <= 1750;
}

inline bool InCorefall(Point me, Point source) {
    return me.Distance(source) <= 1.5;
}

// One pulse per continuous second of exposure, even with multiple sources.
// Stalls never bank pulses. Case HP is a float, its maximum is a whole number.
struct Exposure {
    Time last{}, since{};
    bool active{};
    bool Pulse(Time now, bool inside) {
        if (!active || now < last || now - last > 500) since = now;
        active = inside;
        last = now;
        if (!active || now - since < 1000) return false;
        since = now;
        return true;
    }
};

inline float Mend(float hp, std::uint32_t maximum) {
    const float capacity = static_cast<float>(maximum);
    if (maximum == UINT32_MAX || !(hp > 0 && hp < capacity)) return hp;
    const float next = hp + capacity * .02f;
    return next < capacity ? next : capacity;
}

// Local axes, independent of camera movement. A contact directly overhead has no bearing.
inline constexpr double kSenseMetres = 150;  // the owner, 2026-12-26: 60 was too short to be of use

struct Sense {
    int count{};
    double metres{}, right{}, forward{}, height{};
    // Keep a bounded set for Higgs. The nearest bearing and count still include every contact.
    struct Dot { float x{}, y{}; };
    std::array<Dot, 32> dots{};
    // False: out of range.
    bool Include(Point me, Point target, double fx, double fy, double range = kSenseMetres) {
        const double d = me.Distance(target);
        const double len = std::hypot(fx, fy);
        if (!std::isfinite(d) || d > range || !std::isfinite(len) || len < 0.01) return false;
        const double x = target.x - me.x, y = target.y - me.y;
        const double horizontal = std::hypot(x, y);
        const double r = horizontal < 0.1 ? 0 : (x * fy - y * fx) / (horizontal * len);
        const double f = horizontal < 0.1 ? 0 : (x * fx + y * fy) / (horizontal * len);
        if (count < static_cast<int>(dots.size()) && range > 0)
            dots[count] = {float(r * d / range), float(f * d / range)};
        if (++count > 1 && d >= metres) return true;
        metres = d;
        height = target.z - me.z;
        right = r;
        forward = f;
        return true;
    }
};

void Tick(void* entity, Time now);
void Options(std::string_view name);
bool Visible();
void Draw();
}  // namespace ds2coop::perks
