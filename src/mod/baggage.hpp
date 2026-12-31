#pragma once
// DSBaggageManager's baggage tree (docs, "Creating an entity", tenth test). Each carrier registers a node; a new node is
// linked under the first registered node whose id (+0x20) equals its parent id (+0x38), or takes such a node as its
// child. The partner's body is made from the local player's resource, so its nodes can link into the local player's
// tree; a node freed with the body while still linked there crashes the local player's update.
#include <vector>

namespace ds2coop::game {

// Hooks the node register (0x11CD040): a node registered inside a PartnerScope (the partner's body being made) gets
// the top bit of its id and parent id set first, so it links only with the body's own nodes (real ids never have it);
// bits 29-30 are flipped by which body (bodies_logic.hpp), so two bodies' nodes do not link with each other either.
// And the world index insert (0x11CD730): baggage the body's carriers drop into the world is recorded (see below).
bool InstallBaggageGuard();
// While `thread` (a thread id, 0 = off) runs a carrier search, the filter turns around: only the bodies' nodes
// qualify, the local player's and vehicles do not (the partner hand-in check, handinprobe.cpp), but for the one node `vehicle`.
void SetPartnerHandIn(unsigned long thread, void* vehicle = nullptr);
// The same, but the bodies' nodes besides the usual ones.
void SetSharedHandIn(unsigned long thread);
// Set around the body's removal (F9 until the game has removed it): drops recorded meanwhile are "at removal" (as are
// those made inside its removal handlers, whoever removes it: InRemovalScope).
// Per body slot (docs/three-player.md): each body's drops are its own.
void SetRemovingBody(int slot, bool removing);
// Game thread: clears a record's "my place is my entity's" flag when it has no entity (the game would read null).
void ClearStaleEntityFlag(void* baggage);
// Game thread, after the body's removal: the baggage its carriers dropped while it was removed (its worn boots) has no
// entity any more (the entity went with the body), and a world query reading it would crash (docs). Each one still
// loose and with its entity link cleared is given to the game's delete (0x11B9F40). One whose entity link is not
// cleared yet is kept for the next call (last_try: left as it is). Drops made while the body was made are only
// logged. Returns how many are kept.
int DeleteBodyDrops(int slot, bool last_try);
// Game thread, every frame. The game's delete only queues a baggage (its manager resets it later): this logs, for each
// drop given to it, when the reset happened (its id becomes -1), or that it had not happened 600 frames later (it
// may then still be in the world, and in the next save: the boots found where a body was removed).
void WatchDeletedDrops();
// The nodes registered with the manager now (empty if the addresses are missing).
std::vector<void*> BaggageNodes();
// Which of the cargo labels' four record lists (manager +0x70/+0xF0/+0x110/+0x100, read by the pass hooked as
// baggage_label_pass) hold `b`: bit i for list i. Read only; under the manager's lock (context L).
unsigned LabelListsHolding(const void* mgr, const void* b);
// The records that must show no floating tag (host: the pieces a guest holds, hidden where they lay; issue #34). The
// label pass takes its first candidates from the manager's list +0x70/+0x78 and labels each one whose entity has the
// label component, hidden or not: these are left out of that list for the pass and put back after it. Any thread.
void SetUnlabelled(std::vector<const void*> records, bool shared = false);  // `shared`: sharedcargo's list, beside the floor's
// The ids of the pieces another player carries: their order's marker is not shown, or it follows that player all the
// time (the owner, 2026-12-27). Any thread.
void SetUnmarked(std::vector<std::uint64_t> ids, bool shared = false);  // `shared`: sharedcargo's list, beside the floor's
// Logs every registered node, its ids, parent and children; nodes in `ours` are marked. Reads only.
void LogBaggage(const char* when, const std::vector<void*>& ours);
// Logs what the body's nodes hold, slot by slot (item at slot+8, weight at +0x28), next to the local player's node
// with the same original id: shows whether the body's cargo is a copy or the same objects. Reads only.
void LogBaggageSlots(const char* when, const std::vector<void*>& ours);
// Game thread. Unlinks every link between a node in `ours` and one that is not (the engine's own set-parent with
// null, which takes the node's lock). Returns how many links were cut.
int CutBaggageCrossLinks(const std::vector<void*>& ours);

}  // namespace ds2coop::game
