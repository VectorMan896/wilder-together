#pragma once
// Shared order cargo (always on since 2026-12-27; docs/re/shared-orders-design.md). Each game made the same
// pieces for a shared order (orders.cpp starts the host's standard orders WITH their cargo). The pieces are matched by
// their link (B+0x28: the order's handle | piece index << 52), never by record id.
//   - What you take is yours: every piece of a shared order on your character is sent to the others as carried
//     (net/ordercargo.hpp). It stays yours (in your vehicle or a box too) until you put it down on the ground (sent as
//     dropped, with where) or hand it in (sent as handed in, with the terminal whose menu you opened).
//   - Another player's piece: this game's copy is taken off the shelf or the ground and hidden where it is (as the
//     shared floor hides a piece a guest holds). Put down: shown again where that player put it. Handed in: put on
//     that player's body and handed in here too, at the same terminal, from the bodies only
//     (handinprobe::HandInFromBodies). Left the list without either (that player left): shown again where it lay.
//   - Both of you have the same piece (taken at the same moment): logged, nothing moved; your own stays yours.
// Everything it does is logged ([sharedcargo]).
#include <cstdint>
#include <vector>

namespace ds2coop::sharedcargo {

// Game thread, every frame (after floor::Tick). `entity`: the local player's character (null while loading or dead).
void Tick(void* entity, std::uint64_t now);

// Game thread: this game has its own copy of a piece of that order put away for another player, so their hand-in is repeated here (3.) and
// finishes the order with its cargo.
bool HandsInToo(std::uint64_t handle);
// Game thread: the game refused that hand-in here, it is not tried again.
bool HandInRefused(std::uint64_t handle);

// A piece of another player's hand-in that waits here. `group`: what is handed in together (its first piece's number).
struct WaitingPiece {
    std::size_t group = 0;
    bool here = false;           // this game has its record
    std::uint64_t next = 0;      // tried again from then
};
// The first group with all its pieces here that may be tried now, or -1: one that waits for a record or a second try holds up no other.
inline int NextHandIn(const std::vector<WaitingPiece>& all, std::uint64_t now) {
    for (std::size_t g = 0; g < all.size(); ++g) {
        if (all[g].group != g) continue;
        bool ok = true;
        for (const WaitingPiece& w : all) ok &= w.group != g || (w.here && w.next <= now);
        if (ok) return static_cast<int>(g);
    }
    return -1;
}

}  // namespace ds2coop::sharedcargo
