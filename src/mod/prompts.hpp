#pragma once
// The game's own list of prompts beside the crosshair (docs/re/truck-passenger.md): "Ride along" beside a truck, on R or the
// controller's button for "Repair Vehicle". While somebody
// drives it, the line stands in place of "Use Vehicle" and that one's key does nothing. Dev edition for now.

namespace ds2coop::prompts {

// Start-up thread, before hooks::EnableAll.
void Install();

// Any thread, each frame: what you stand beside.
enum class Ride { none, empty, driven, taken };  // taken: another player rides it and it has one seat: no getting in
void OfferRide(Ride ride);

// Any thread, each frame: you sit in a truck as its passenger. R gets you out as well as its own key; neither does while it drives.
enum class Seat { none, stands, drives };
void SetSeat(Seat seat);

// Game thread, as you get in: whether it was with R. Asked once.
bool TakeRide();
bool RideAsked();  // the same without forgetting it; any thread

// Game thread: you began to get into a vehicle. Logs what you pressed for it.
void GotIn();

}  // namespace ds2coop::prompts
