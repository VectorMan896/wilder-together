#pragma once
#include <cstdint>

namespace ds2coop::floor {

// A missing guest copy is ambiguous while a scene or load changes the world.
// Only a local terminal event (handled before polling) proves delivery then.
enum class GuestCarryAction { live, wait, unrelated, consumed };
struct GuestCarry {
    std::uint64_t link = 0;  // local, possibly different from the host's order
    bool waiting = false;
    bool was_transition = false;
    bool loaded = false;  // a load since it was last seen: the same ID may be another save's piece

    constexpr GuestCarryAction Check(bool scene, bool load, bool stored, bool present,
                                     std::uint32_t expected_name, std::uint32_t name, std::uint64_t live_link) {
        const bool transition = scene || load;
        const bool guarded = transition || was_transition;
        loaded = loaded || load;
        was_transition = transition;
        if (!present) {
            if (!guarded && !waiting && !stored) return GuestCarryAction::consumed;
            waiting = true;
            return GuestCarryAction::wait;
        }
        if (!name) {
            waiting = true;
            return GuestCarryAction::wait;
        }
        // Without a load it is the same piece, whatever its order became.
        if (name != expected_name || (loaded && live_link != link))
            return GuestCarryAction::unrelated;
        waiting = loaded = false;
        link = live_link;
        return GuestCarryAction::live;
    }
};

}  // namespace ds2coop::floor
