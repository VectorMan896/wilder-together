#pragma once
#include "net/posts.hpp"

namespace ds2coop::posts {
// MULE node handles are local to a save. Only bridge a one-to-one match.
inline bool PairMulePost(net::PostKey local, net::PostKey host, std::size_t locals,
                         std::size_t hosts, bool sameSlot, bool complete) {
    return complete && sameSlot && locals == 1 && hosts == 1 && local.id && local.id != 0xffffffffu &&
           local.id == host.id && local.node && host.node && local.node != host.node;
}

inline bool SameMuleFamily(net::PostKey a, net::PostKey b) {
    return a.id == b.id && (a.node >> 32) && (a.node >> 32) == (b.node >> 32);
}
// A box (a postbox, a station) has two lockers the players share, each with a key of its own: the Private one's `node` has this bit too.
inline constexpr std::uint8_t kSlotPrivate = 0x1B, kSlotPublic = 0x1C;
inline constexpr std::uint64_t kPrivateLocker = 0x100;
inline constexpr std::uint8_t kLockers[] = {kSlotPublic, kSlotPrivate};
inline net::PostKey LockerKey(net::PostKey box, std::uint8_t slot_type) {
    if (slot_type == kSlotPrivate) box.node |= kPrivateLocker;
    return box;
}
// Whether this is a locker of a box a player built: `built` is what the box's `node` says (posts.cpp).
inline bool BuiltLocker(net::PostKey key, std::uint64_t built) { return (key.node & ~kPrivateLocker) == built; }

// A piece in a guest's box that mirrors no host piece, in the copy of the host's world. One that came with the copy is the host's: it is
// never free to take, and goes once two complete views of the host's box do not have it (order cargo stays: its order would fail).
// Any other was put or made in here since: the host gets it.
enum class BoxPiece { keep, check_gone, send };
inline BoxPiece Unmatched(bool copied, bool ordered) {
    return !copied ? BoxPiece::send : ordered ? BoxPiece::keep : BoxPiece::check_gone;
}

inline bool MatchStock(std::uint32_t name, float amount, const net::PostPiece& h,
                       bool mule, bool personal, bool stored) {
    return name && name == h.name && !stored && (!mule || (!personal && amount == h.amount));
}
// A lost parcel's order link, made by this save: type 7 (bits 32..37) and a per-save number (bit 28). The same number is
// another order in another save (docs/re/posts-sync.md).
inline bool PerSaveOrder(std::uint64_t link) { return (link & 0x10000000u) != 0; }
// Lost cargo is an order of its own in each save (type 7), so the same parcel of two worlds has two numbers.
inline bool OwnLostParcel(std::uint64_t link) { return ((link >> 32) & 0x3F) == 7 && PerSaveOrder(link); }
// Camp stock that a shared MULE box may lose: in no order, or a lost parcel nobody has carried.
inline bool StockLink(std::uint64_t link) { return !link || OwnLostParcel(link); }
inline bool MissingTwice(bool complete, unsigned long long stamp, unsigned long long& first) {
    if (!complete || !stamp) { first = 0; return false; }
    if (!first) first = stamp;
    return stamp > first && stamp - first >= 500;
}

// A remote snapshot can arrive before the engine has populated the local post.
// Only a known local carrier can introduce a new deposit.
inline bool MayDeposit(bool mule, bool carried, bool floorStored) {
    return !mule && carried && !floorStored;
}
inline bool StockReady(bool populated, unsigned long long elapsed) {
    return populated || elapsed >= 3000;
}
inline bool MayRemoveMirror(bool created, bool listed, std::size_t count, bool stillPresent) {
    return created && listed && count < net::kPostPiecesMax && !stillPresent;
}

// Proof that a piece left its post for a carrier in this player's world: it is in a slot whose node is not a post
// (nor a MULE post) and not a partner's body. The player's root nodes, their child nodes (cargo stacks) and a vehicle
// all count: root nodes only (mgr+0x24288/+0x24290) missed a take into a child node or a vehicle, so no TAKE was sent
// and both players kept the piece (review 2026-12-13). Not in a slot (streamed out, unloaded): no proof.
// A piece that mirrors no host piece: free to take from a shared post when it was there at first sight (only this
// world has it: MULE loot, or cargo a MULE took from the guest), or, for the guest's own, from a post the host does not
// list. A piece put in since waits for its binding (else the guest takes it back while the host makes its copy: both
// have one). One such piece made every "take all" from a MULE box fail (logs 2026-12-19 21:37, both guests).
inline bool MayTakeUnbound(bool own, bool requested, bool shared_post, bool original_here) {
    return !requested && (original_here || (own && !shared_post));
}

inline bool TakenToCarrier(const void* node, bool node_is_post, bool partner_body) {
    return node && !node_is_post && !partner_body;
}
}  // namespace ds2coop::posts
