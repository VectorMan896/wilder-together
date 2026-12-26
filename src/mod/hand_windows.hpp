#pragma once

#include <cstdint>
#include <deque>

namespace ds2coop::handprobe {

// Protected by the attach probe mutex. Only retain timestamps and weapon IDs.
class HandWindows {
public:
    struct Equip {
        std::uint64_t ms;
        unsigned id;
    };

    void Add(std::uint64_t ms, unsigned id) {
        // Coalesce repeated callbacks for one draw, but keep quick weapon changes.
        if (!pending_.empty() && pending_.back().id == id && ms - pending_.back().ms < 250) return;
        if (pending_.size() == 16) pending_.pop_front();
        pending_.push_back({ms, id});
    }

    bool Take(std::uint64_t now, Equip* ready) {
        while (!pending_.empty()) {
            const auto event = pending_.front();
            if (now < event.ms || now - event.ms < 3000) return false;
            pending_.pop_front();
            if (now - event.ms >= 6000) continue;
            *ready = event;
            return true;
        }
        return false;
    }

    void Clear() { pending_.clear(); }

private:
    std::deque<Equip> pending_;
};

}  // namespace ds2coop::handprobe
