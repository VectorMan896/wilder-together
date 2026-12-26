#pragma once
// Shared world pick-ups (docs/re/world-pickups-spec.md): a chiral crystal, cryptobiote or other DSCollectibleManager
// object one player picks up vanishes in the other's world too. Only the picker gets the item: the other world's
// object is collected with the manager's own Collect (0x1CFA9C0), which marks it picked (saved by the game) and gives
// nothing. Both players send and apply; no host role (Collect does nothing to an object already collected).

#include <cstdint>
#include <vector>

namespace ds2coop::pickups {

// Start-up thread, before hooks::EnableAll. `on` is the ini's shared_pickups. False (logged) if an address is missing.
bool Install(bool on);
// Game thread, every frame: the local player (null while loading or dead) and where it stands.
void Tick(void* local_entity, unsigned long long now_ms);

// Issue #85, the host's saved pick-ups (net/savedpicks.hpp). Host, network thread: this save's permanent ids
// (manager +0x77818) and group ring (+0x7770C); false while there is no manager or its lock is busy (try again).
bool ReadSavedLists(std::vector<std::uint32_t>* ids, std::vector<std::uint32_t>* groups);
// Guest, network thread: part of the host's lists (list 0 ids, 1 group ids). Each object in it is collected here as it
// streams in, without being sent back. Cleared when the session ends.
void AddHostSaved(std::uint8_t list, const std::vector<std::uint32_t>& ids);
void ClearHostSaved();

}  // namespace ds2coop::pickups
