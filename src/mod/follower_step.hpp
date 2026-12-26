#pragma once

#include <cstdint>

namespace ds2coop::castload {

// Follower hit counters belong to the entity in a slot. On replacement its new
// rest pose is registered this frame, and the first captured pose comes next.
inline float FollowerStep(bool same_entity, std::uint64_t before, std::uint64_t hits, float dt) {
    if (!same_entity || hits < before) return 0;
    // One update a frame: each one swaps the model's this-frame and last-frame poses, so a second one on top of the game's
    // leaves both the same (the worn character flickered, 2026-12-24).
    return hits == before ? dt : 0;
}

}  // namespace ds2coop::castload
