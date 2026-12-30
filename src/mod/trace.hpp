#pragma once
// The play-session logger (trace=1 in ds2coop.ini): what the game does with cargo, menus, missions and pausing, for
// the shared-cargo work (docs/shared-cargo-plan.md). The menu and time hooks also run without diagnostics.
// Other hooks call the game's function
// unchanged. The mod's own work (inside a PartnerScope) and the partner's display copies are left out.
//
// Hooked (docs/re/cargo-menu.md, docs/re/cargo-world-and-pause.md): the cargo menu's session start and its move,
// the pick-up action, a baggage leaving / entering a slot, the baggage manager's create request, delete and consume,
// the delivery-point hand-in and the mission side of a delivery, the mission baggage notify, and the game module's
// pause switch. Polled every frame: the game-state bits and the game module's pause fields, logged when they change.

#include <cstdint>

namespace ds2coop::trace {

// handinprobe.cpp's hook on the delivery-point hand-in 0x13C9950, after the game's: logged once installed. f30 / f34 /
// f3f are this's fields read before the call (it resets them).
void NotePut(const void* self, std::uint32_t f30, std::uint64_t f34, std::uint8_t f3f, std::uint64_t r);

// baggage.cpp's hook on the cargo menu's commit of one slot, before and after the game's: the number logged, -1 for none.
int NoteSlotSync(const void* real, const void* copy);
void NoteSlotSyncDone(int number);

// facts.cpp's hooks on the fact setters, before the game's: logged once installed. kind: 1 bool, 2 int, 3 enum.
void NoteFact(int kind, std::uint64_t context, std::uint64_t fact, std::uint64_t value, const void* caller);

// Whether the pages that scripts open are seen, and when one last opened the ring menu (the route tutorial), 0: never.
bool SeesScriptPages();
std::uint64_t RingPageMs();

// Start-up thread, after game::Resolve and hooks::Init, before hooks::EnableAll. Each hook is optional.
void Install(bool diagnostics);
// Game thread, every frame (only does anything once installed).
void Tick(unsigned long long now_ms);

}  // namespace ds2coop::trace
