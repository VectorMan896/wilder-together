#pragma once
#include <cstdint>
#include "net/posts.hpp"

namespace ds2coop::posts {
void Tick(void* local_entity, unsigned long long now_ms);
// Game thread only. A loose record awaiting placement is already owned by posts.
void NoteDeposit(std::uint64_t id);
bool PendingPlacement(std::uint64_t id);
void SetMoveHook(bool installed);
// The key a post's node has in this game.
net::PostKey KeyOfNode(const void* node);
// The save's thread: a piece of the host's in a box here, which a guest's save leaves out.
bool NotInSave(std::uint64_t id, std::uint32_t node, std::uint32_t slot_type);
// Whether a built box (its node id) holds cargo that would go with it; `unshared_only`: that the host does not have.
bool KeepsBox(std::uint32_t node, bool unshared_only);
// Called by the menu hook. No engine or network calls under the claims lock.
bool CheckMove(int player, const net::PostKey& post, std::uint64_t local, bool own, bool to_player);
// Guest, game thread, inside the menu's move check: waits for the host's answers to the reservations just made.
bool AwaitGrants(unsigned ms);
}  // namespace ds2coop::posts
