#pragma once
#include <windows.h>

#include "mod/bodies_logic.hpp"

namespace ds2coop::gearlights {
// The lights of the BB pod, the backpack and its cargo grid, the cargo, the PCCs and the exoskeleton in the player's suit colour. Their colour is their model's own, set by
// nobody: one is added to it, as the game does for the suit's strips (docs/re/gear-lights.md, H). slot 0: you. Game thread.
void Tint(void* player, int slot, bodies::SuitColour colour, ULONGLONG now);
}  // namespace ds2coop::gearlights
