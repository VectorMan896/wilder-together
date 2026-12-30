#pragma once
// Orders in co-op (docs/re/orders-and-handout.md): the host takes the orders. While the guest is connected, its game
// does not start standard orders (deliveries, collects, online, aid requests...): they are taken out of the accepted
// list before the game makes their cargo (ReservedStartMission's Do, 0x13E4CA0), and refused at the mission start
// request (0x13E3F50) for any other route. Story missions (Main, Sub) still start, so the guest's story goes on.

#include <cstdint>
#include <vector>

namespace ds2coop::orders {

// Start-up thread, before hooks::EnableAll. Logged.
void Install(bool order_cargo = false);
// Game thread, every frame: whether this game is a connected guest (the rule applies only then).
void SetGuestConnected(bool on);
// Game thread, every frame: this game's player number (0 the host, 1..3 a guest, -1 none) and how many other players
// are connected. Three players (docs/three-player.md, "Orders and saves"): the rule above is per guest already (each
// guest's own game refuses its own standard orders), so nothing is shared or merged. Logger only: on the host, every
// standard order it starts while guests are connected is logged with their count (the order, its cargo, its rewards
// and its progress are the host's alone: no guest game hears of it); on a guest the refusals say which guest.
void NoteSession(int my_player, int others);
// Shared orders (#4, build after 75b6d09): on a guest, the host's standard order (its handle is data, bit 28 clear)
// is started in this game too, without cargo (the cargo goes only to the taker; each world earns its own rewards).
// With order_cargo (ini, guest) it starts WITH this game's own cargo (shared-orders-design.md step 1).
// Game thread; `inst` is this game's instance of that mission. False (logged) when not started.
bool StartShared(void* inst);
// order_cargo (ini): shared orders with split cargo (sharedcargo.cpp). Any thread.
bool OrderCargoOn();
// The orders shared with split cargo this game run (order_cargo=1): on the host, each standard order it starts while
// others are connected; on a guest, each of the host's it started with its own cargo. Any thread.
bool IsShared(std::uint64_t handle);
// The one story order with split cargo: the second one (orderlog::kSecondOrder). Its terminal page opens in every player's game, one after
// the other: the parcel is the host's, a guest finds the extra gear only (the owner, 2026-12-29; sharedcargo.cpp). Shared here from now on.
constexpr bool LinkedDelivery(std::uint64_t handle) {
    // Confirmed terminal deliveries. Recovery and scripted orders can place their cargo in the world.
    return handle == 0x0000010100000014ull || handle == 0x000001010000001Eull;
}
// Its cargo lies at two fixed places in a camp, the same in every game: everyone sees it there, nobody's is reserved.
constexpr bool PlacedOrder(std::uint64_t handle) { return handle == 0x0000010100000028ull; }
constexpr bool OwnCopies(std::uint64_t handle) { return LinkedDelivery(handle) || PlacedOrder(handle); }
constexpr bool Restorable(std::uint64_t handle,unsigned state) {
    return state==0x14 && !(handle&0x10000000ull) &&
           (OwnCopies(handle) || ((handle>>32)&63)==3);
}
void ResetShared();
void RestoreShared(std::uint64_t handle,bool guest);
bool Replica(std::uint64_t handle);
void ShareFirstCargo(std::uint64_t handle);
std::vector<std::uint64_t> SharedHandles();

}  // namespace ds2coop::orders
