#pragma once

#include <cstdint>
#include <optional>

#include "net/floor.hpp"

namespace ds2coop::floor {

struct Held {
    void* b = nullptr;
    std::uint32_t name = 0;
    bool mission = false;
    std::uint64_t link = 0;  // B+0x28 (net::GroundEntry::link)
    net::FloorPlace taken_at;
    int owner = 0;  // the guest slot that holds it (1..3)
    bool stored = false;  // guest MULE inventory, reserved without a body attachment
    bool on_back = false;  // moved to the guest's back at least once (logged once)
    void* on_slot = nullptr;  // real cargo on the body (stage 1): the guest's body slot it is in, null while hidden
    int body_tries = 0;  // moves onto the body that failed (3: given up, it stays hidden and follows the guest)
    std::uint64_t body_try_ms = 0;
    bool room_hidden = false;  // on the body, hidden: the guest is in the private room
    int slot_tried = -1;       // the slot type it was last moved to after the guest rearranged (once each)
    std::uint64_t since = 0;  // first seen by HostBodies (it waits up to 3 s for the guest's slot type)
    std::optional<net::FloorClaim> deferred_drop{};
    bool off_bed = false;  // just taken off a truck: `on_slot` is the truck's, out of it next (HostBeds)
    bool to_bed = false;   // its guest put it on a truck, near `bed_at`: onto yours next (HostBeds)
    double bed_at[3] = {};
    bool bed_bike = false;  // a bike, not a truck
    unsigned labels = ~0u;  // probe: the label lists holding it when last logged (baggage.hpp LabelListsHolding)
};
// Keep only logical state during a world transition. Neither the record nor
// its body slot address is stable across a load.
inline void SuspendHeld(Held& h) {
    Held clean{nullptr, h.name, h.mission, h.link, h.taken_at, h.owner, h.stored};
    clean.deferred_drop = h.deferred_drop;
    h = clean;
}

// A host record can stream out before the guest returns it. Its absence is
// not a transfer. A different live identity or carrier must never be moved.
enum class HeldAction { wait, release, bind, drop };

struct HeldIdentity {
    std::uint64_t id;
    std::uint32_t name;
    std::uint64_t link;
};

constexpr HeldAction ResolveHeld(HeldIdentity expected, HeldIdentity live, bool other_slot, bool dropped) {
    if (!live.id || !live.name) return HeldAction::wait;
    if (live.id != expected.id || live.name != expected.name || live.link != expected.link || other_slot)
        return HeldAction::release;
    return dropped ? HeldAction::drop : HeldAction::bind;
}

// The link the live record must have. Bound, it is still the record that was taken, whatever its order became since;
// after a load only the link tells it from another save's piece.
inline std::uint64_t ExpectedLink(const Held& h, const void* b, std::uint64_t live) {
    return h.b && h.b == b ? live : h.link;
}

// The guest used the piece up, or left with it, while the host's record was not in its world (`b` null). When the
// record returns it is put away then (g_left), or both players have the piece. Not one the guest had put down.
inline bool PutAwayOnReturn(const Held& h, const void* b) { return !b && !h.deferred_drop; }

}  // namespace ds2coop::floor
