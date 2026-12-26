#pragma once

#include <cstdint>
#include <string>
#include "net/floor.hpp"

namespace ds2coop::floor {
// Attribution is cosmetic. The floor grant, never this record, determines custody.
struct Dropper {
    int slot = -1;
    std::uint32_t connection = 0;
    std::string name;
    bool operator==(const Dropper&) const = default;

    bool VisibleTo(int viewer, std::uint32_t generation) const {
        return slot >= 0 && slot < 4 && !name.empty() &&
               (viewer != slot || (slot != 0 && generation != connection));
    }
};
struct DropHistory {
    Dropper first, last;
    void Dropped(const Dropper& who) {
        if (first.slot < 0) first = who;
        last = who;
    }
    void Label(net::GroundEntry& e, int viewer, std::uint32_t generation) const {
        if (!last.VisibleTo(viewer, generation) || (e.flags & net::kGroundHeldByGuest)) return;
        e.flags |= net::GroundOwnerFlags(last.slot);
        e.dropper = last.name;
    }
};
}  // namespace ds2coop::floor
