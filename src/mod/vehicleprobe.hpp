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

#include <vector>

#include "net/events.hpp"

namespace ds2coop::vehicleprobe {

// Start-up thread, before hooks::EnableAll: a copy's wheels and lights are drawn as its driver's are.
void Install();

// Any thread: a partner's vehicle event (the newest per player is kept).
void Apply(int player, const net::WorldEvent& e);

// Game thread, after Tick: the vehicle nearest to `pos` that somebody drives here, you or another player. Null: none within 30 m.
void* DrivenNear(const double* pos);

// Game thread: the trucks and bikes that stand in your world and can carry cargo.
struct Bed {
    void* node = nullptr;  // its own baggage carrier (vehicle +0x5F8 -> +0x50)
    double pos[3] = {};    // the vehicle's
    bool bike = false;
    bool copy = false;     // another player's, only shown here: it is removed when they leave
    bool theirs = false;   // another player drives it now
};
std::vector<Bed> Beds();

// Game thread, after Tick: the truck you sit in and tell the others about, or null (a truck another player drives with you in it too).
void* YourTruck();
// The truck that player (0 the host) drives here, or null. *own: it is one of your own world that stands in for theirs.
inline constexpr int kPretended = 3;  // the pretended partner of "A copy of my truck drives my last ride again"
void* TheirTruck(int player, bool* own);
// That ride, alone: how many moments of yours are kept, and which one is shown again now.
struct Again {
    std::size_t kept = 0, at = 0;
    bool plays = false;
};
Again LastRide();

// Any thread: it is a copy whose driver boosts now.
bool Boosts(const void* vehicle);

// Any thread: how far a truck's cabin is above where it stands on a level road with the truck awake (metres). A bike: 0.
float CabinUp(const void* vehicle);

// Dev edition, alone, any thread: a copy of your truck waits where your last ride began, and drives it again once you sit in it, as
// if a partner drove. Pressed again: the driver gets out, and an empty copy goes.
void RequestRideAgain();

// Game thread, each frame (the player entity, or null).
// Host: this guest gets the world anew. What it made in the one it leaves stays in yours, as yours. True: there was something.
bool GuestLoadsWorld(int player);
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::vehicleprobe
