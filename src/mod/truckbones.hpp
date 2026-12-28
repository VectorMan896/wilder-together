#pragma once
// Dev edition, log only: every joint of the truck you sit in, once per game start, the passenger's one among them if the game names it, and
// which joints moved against the truck while you got in, drove and got out (docs/re/truck-passenger.md).

namespace ds2coop::truckbones {

// Game thread, each frame: the vehicle you sit in, or null.
void Tick(void* riding, unsigned long long now_ms);

}  // namespace ds2coop::truckbones
