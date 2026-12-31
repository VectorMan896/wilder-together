#pragma once
#include <cstdint>
#include "net/posts.hpp"
#include "net/worldtable.hpp"

namespace ds2coop::posts {
void Destinations(std::uint32_t world, std::span<const net::TableRow> rows);
std::uint64_t DisplayLink(std::uint64_t local);
std::uint32_t Destination(std::uint64_t handle);

void Tick(void* local_entity, unsigned long long now_ms);
// Game thread only. A loose record awaiting placement is already owned by posts.
void NoteDeposit(std::uint64_t id);
bool PendingPlacement(std::uint64_t id);
// Host: guest `slot` was granted piece `id` in a post, and its take is not done here yet.
bool Takes(int slot, std::uint64_t id);
void SetMoveHook(bool installed);
// Whether the players share this slot: a MULE post, or a box's Public or Private locker. The key its post has in this game.
bool Shared(const void* slot);
net::PostKey KeyOfSlot(const void* slot);
// The save's thread: a piece of the host's in a box here, which a guest's save leaves out.
bool NotInSave(std::uint64_t id, std::uint32_t node, std::uint32_t slot_type);
// Whether a built box (its node id) holds cargo that would go with it; `unshared_only`: that the host does not have.
bool KeepsBox(std::uint32_t node, bool unshared_only);
// Called by the menu hook. No engine or network calls under the claims lock.
// Guest: this shared piece goes into the terminal's bin. Gone from its locker once the menu is closed, it was taken.
void NoteBinned(std::uint64_t local);
bool CheckMove(int player, const net::PostKey& post, std::uint64_t local, bool own, bool to_player);
// Guest, game thread, inside the menu's move check: waits for the host's answers to the reservations just made.
bool AwaitGrants(unsigned ms);
// Test tools, guest: what the host has on a mine's shelf (its cargo node's id).
void HostShelf(std::uint32_t node, int pieces, int sum);
}  // namespace ds2coop::posts
