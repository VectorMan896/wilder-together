#pragma once
// What Tomorrow leaves above while she is under the ground (abilities.cpp): the weight she carries, her balance, and everything by which
// enemies notice her. docs/re/teleport-and-tar.md, "Under the ground".

namespace ds2coop::game {

// Start-up thread, after Resolve and hooks::Init. What is missing is logged; the rest works without it.
void InstallUnderground();

// Game thread, every frame: the local player while she is under, else null. The change back is logged with what was kept from her.
void Underground(void* player);

// Game thread, every frame: the local player while a fall does them no harm (after a jump or a dive), else null.
void SoftLanding(void* player);

}  // namespace ds2coop::game
