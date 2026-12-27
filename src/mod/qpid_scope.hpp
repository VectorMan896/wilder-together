#pragma once

#include <cstdint>

namespace ds2coop::qpid {

// Valid only for a continuous stretch of play with the same host and world.
// A missing frame invalidates the old scope even if DS2 reuses its pointers.
struct AreaScope {
    int player = -1;
    std::uint32_t connection = 0;
    const void* manager = nullptr;
    const void* entity = nullptr;
    std::uint32_t world = 0;  // the host's (session::World)

    constexpr bool Ready() const { return player >= 0 && manager && entity; }
    constexpr bool Change(AreaScope next) {
        if (!next.Ready()) next = {};
        if (player == next.player && connection == next.connection &&
            manager == next.manager && entity == next.entity && world == next.world) return false;
        *this = next;
        return true;
    }
};

}  // namespace ds2coop::qpid
