#pragma once
// Placed signs (issue #69). Shared (protocol 36): the host's own signs, and those a guest places while connected, go to
// the others as world events; each makes them as another player's (category 3) through the online system's own request,
// and takes them away when their owner does, or when nobody is connected any more.
// The probe underneath, since step 1: Signs are DSSignboardInfo records kept by the
// DSSignboardManager (global [0x619C790]); every new sign, whoever makes it (you, the online handler for other
// players' signs, a mission), is first queued as a 0x90-byte creation request at manager+0x58 (count) / +0x60
// (array) and made in one batch by 0x129B120(manager) during the manager's update. The probe hooks that batch and
// logs each request (type, owner category, position, the fields the info copies) and every change of the made-sign
// list (manager+0xA8 count, +0xB0 array of DSSignboardInfo*): which category is "yours", and whether a removal shows
// up there. Reads only; capped. Research notes: docs/re/signs.md.

#include "net/events.hpp"

namespace ds2coop::signprobe {

// Start-up thread, before hooks::EnableAll.
void Install();

// Game thread: a partner's sign event.
void Apply(int player, const net::WorldEvent& e);
// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::signprobe
