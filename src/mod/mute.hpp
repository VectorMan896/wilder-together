#pragma once
#include <cstdint>

#include "mod/game.hpp"
#include "net/pose.hpp"
// Stops the game logic of the partner's body, keeping only what draws and animates it.
//
// The body is a full DSPlayerEntity, but the player logic of its parts (controller, life, param, use-location, model
// control, the entity's own update...) expects things the engine gives only the player on pad 0 (for example the
// controller's +0x7508 object, docs: "Creating an entity"), and reads them unchecked every frame. Muting points those
// parts' per-frame message slots in the body's own message table (entity+0x2D0) at an empty handler. Every part stays
// created, so the pointers the parts cached at init stay valid. Startup and removal messages are not touched.

namespace ds2coop::game {

// Call on the game thread before the entity manager knows the entity (it only takes the entity's own message lock).
// Again after Player::SetEntity (first = false; then the entity is live and the lock serializes with its updates):
// parts made later get new slots. Returns how many slots were muted, or -1 if the table does not look as expected
// or (first) the known-bad slots were not among them.
int MuteBodyLogic(void* entity, bool first);
// Game thread, after MuteBodyLogic (it learns MsgPrepareForRemoval's id), before the entity's removal is asked for:
// wraps only its removal handlers, as MuteBodyLogic does for the body, so they run in a PartnerScope with the player's
// slots restored after; the companions' controllers' removal (which drops the player's weak links) is skipped. For the
// body's child entities (its backpack's removal unregisters "the player's backpack": docs). Returns how many were
// wrapped (0: none), or -1.
int GuardRemoval(void* entity);
// How many times body `slot`'s model update (its animation) ran since start (counted per registered body:
// RegisterBody; updates of a body not registered yet are not counted for any slot).
unsigned long long BodyModelUpdates(int slot);

// Wraps the local player entity's own MsgDamage handler: for the log (what hurt you, #47), and for God mode (testing), where
// it marks every message as dealt with. Game thread, on a live entity (its message lock is taken).
// Returns how many slots were wrapped (0: no such handler), or -1 if the table does not look as expected.
int WrapPlayerDamage(void* entity);
void SetGodMode(bool on);       // any thread
bool GodMode();
// Game thread, each frame: logs what the last damage did to your life.
void HurtTick(void* player, unsigned long long now);

// Game thread, each frame: the body in `slot` sits on `vehicle` at `seat` (null: on none). It is put there again in its own update, after
// the vehicle has moved in that frame. `local`: you, whose vehicle's sway it shares.
void SeatBody(int slot, void* vehicle, void* local, const net::Seat& seat);
bool SeatPlace(int slot, WorldTransform* at);  // where that is now
unsigned GodModeDropped();      // damage messages dropped so far

// The copies' sounds (#60): MuteBodyLogic also wraps the body's sound-starting handlers (SoundComponent,
// DSCustomSoundComponent, MorphemeSoundEventRemapComponent, GearMovementSoundComponent, the footstep Rep), which drop
// the message while the body is more than 40 m from the position given here (your player's, every frame).
void SetSoundListener(const double pos[3]);  // game thread
// Tomorrow under the ground: your player's own steps and gear (with `worn` and what hangs on both) can be silenced too, once
// wrapped. SilenceSounds: nothing of `entity` (a copy's body, or your player for slot 0) is heard until it is given null.
void WrapPlayerSounds(void* player, void* worn);  // game thread
void SilenceSounds(int slot, const void* entity);
// The event and object of a sound the game started a short while ago, by the number the sound engine gave it.
bool PostedAs(unsigned playing, unsigned* event, std::uint64_t* object);
// Start-up thread. Some sounds (the exoskeleton) are started past those messages: while you are silent, nothing the game starts at
// your place is played. Logged by event number (docs/re/catalog/sounds.txt has the names).
void InstallSoundWatch();
unsigned SoundsDropped();
unsigned SoundsPlayed();

}  // namespace ds2coop::game
