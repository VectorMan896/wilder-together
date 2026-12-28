#pragma once
// Vehicles: the probe that finds what you ride, and the sharing of it (below). The game's vehicle entities are DSVehicleTruck / DSVehicleMotorbike
// (VehicleEntity), and riding is a set of player states (DSPlayerVehicleRideOnState, DriveState, RideOffState...).
// [I] The rider's body hangs on the vehicle while riding (Entity+0x80 is the parent, as Entity::SetParent 0x12FB30
// reads it). The probe watches your body's parent chain each frame and logs:
//   [vehicle] your body's parents changed: <chain>          (every change, whatever the parent is)
//   [vehicle] got in / got out: <class> <ptr> (GUID ..., resource <class> GUID ...) at x y z
//   [vehicle] driving <class>: at x y z, <speed> km/h, heading <deg>; your body visible <0/1>   (every 5 s)
// so a test shows how riding looks in memory, which vehicle it is, and whether the same vehicle has the same GUID in
// every world (docs/re/vehicles.md).

// Sharing (#43, build after 75b6d09): while you ride, your vehicle's resource key and transform go to the others 30
// times a second; each shows a copy made from its own resource of that vehicle (held once you rode one, else loaded from
// the vehicle's file when a partner drives it: castload::VehicleResource), placed from the updates (a little ahead between them). When you get out the
// copy stays parked where you left it; it goes when the link drops or after 30 s with no news while riding.

#include "net/events.hpp"

namespace ds2coop::vehicleprobe {

// Start-up thread, before hooks::EnableAll: a copy's wheels and lights are drawn as its driver's are.
void Install();

// Any thread: a partner's vehicle event (the newest per player is kept).
void Apply(int player, const net::WorldEvent& e);

// Game thread, after Tick: the vehicle nearest to `pos` that somebody drives here, you or another player. Null: none within 30 m.
void* DrivenNear(const double* pos);

// Dev edition, alone, any thread: a copy of your truck waits where your last ride began, and drives it again once you sit in it, as
// if a partner drove. Pressed again: the driver gets out, and an empty copy goes.
void RequestRideAgain();

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::vehicleprobe
