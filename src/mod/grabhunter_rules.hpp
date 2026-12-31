#pragma once
// The rules of what a caught player's tar puddle and hunters look like for the others, without the game (docs/re/grab-hunters.md).
#include <algorithm>
#include <cmath>
#include <array>
#include <cstdint>
#include <set>
#include <string_view>

namespace ds2coop::looksonly {

// A part that is only looks: a model, or what plays the animation of its joints. By the exact name of its class (of the part or of its
// resource); all others are left out, also ones not known: the game's own DS parts hunt, hold, hurt, count for missions and are saved,
// and many with Animation in their name attack, pick up or move the entity.
inline bool IsLook(std::string_view cls) {
    if (cls.starts_with(".?AV")) cls.remove_prefix(4);
    for (const std::string_view end : {"@@", "Resource", "Component"})
        if (cls.ends_with(end)) cls.remove_suffix(end.size());
    for (const std::string_view look : {"Model", "SkinnedModel", "StaticModel", "StaticMultiModel", "HairModel", "GraphAnimationManager",
                                        "MorphemeAnimationManager", "SkeletonHelpers"})
        if (cls == look) return true;
    return false;
}

}  // namespace ds2coop::looksonly

namespace ds2coop::grabhunters {

// The resources other players named so far: each may cost the loading of a file, so only so many are taken in one run.
class Named {
public:
    static constexpr std::size_t kMost = 24;
    bool Take(const std::array<std::uint8_t, 16>& resource) { return seen_.contains(resource) || (seen_.size() < kMost && seen_.insert(resource).second); }

private:
    std::set<std::array<std::uint8_t, 16>> seen_;
};

inline constexpr double kJump = 3;  // metres: farther than this it is put there at once

// One step from where it is shown to where it was told to be: told ten times a second, shown every frame.
inline void Follow(double pos[3], float rot[9], const float to_pos[3], const float to_rot[9], double ms) {
    const double off = std::hypot(to_pos[0] - pos[0], to_pos[1] - pos[1], to_pos[2] - pos[2]);
    const double k = off > kJump ? 1 : 1 - std::exp(-std::max(ms, 0.0) / 80);
    for (int i = 0; i < 3; ++i) pos[i] += (to_pos[i] - pos[i]) * k;
    float r[9];
    for (int i = 0; i < 6; ++i) r[i] = static_cast<float>(rot[i] + (to_rot[i] - rot[i]) * k);
    // Axes again: the first made one long, the second square to it, the third from both.
    const float a = std::hypot(r[0], r[1], r[2]);
    const float d = a > 0.1f ? (r[0] * r[3] + r[1] * r[4] + r[2] * r[5]) / (a * a) : 0;
    for (int i = 0; i < 3; ++i) r[3 + i] -= d * r[i];
    const float b = std::hypot(r[3], r[4], r[5]);
    if (a <= 0.1f || b <= 0.1f) return void(std::copy_n(to_rot, 9, rot));  // it turned right round
    for (int i = 0; i < 3; ++i) r[i] /= a, r[3 + i] /= b;
    r[6] = r[1] * r[5] - r[2] * r[4], r[7] = r[2] * r[3] - r[0] * r[5], r[8] = r[0] * r[4] - r[1] * r[3];
    std::copy_n(r, 9, rot);
}

}  // namespace ds2coop::grabhunters
