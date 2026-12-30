#pragma once
// Player gear the body's muted logic never drives, copied from a source player (the local player in the one-PC
// tests, F8 / F10): the rain hood and the Odradek arm (docs, "Hood and Odradek").
//
// Hood: DSPlayerModelControlComponent (entity+0x5720) runs a hood state machine (state u32 +0x2D08: 0 off, 1 going
// on, 2 on, 3 going off) that goes on while its request list (+0x2D10 count, +0x2D18 u32 ids) holds a request. The
// player's inventory component (muted on the body) adds or removes the rain request 0x3D517664 through 0xEB9780(mc,
// id, add, instant); component 0xEF2D10 sets bit 32 of the part slots 0x91 / 0x92 (mc+0xA30 / +0xA38) from the hood
// state (copied too, in case it is muted). The body's ModelControl
// update is kept, so given the same request it plays the hood animation and swaps the hood parts itself.
//
// Odradek: the arm is a child entity's DSOdradekArmComponent. The player's equipment manager and states (muted on
// the body) write its inputs every frame: the shared object [arm+0x68] (+0x10 u32 bits, +0x14 u32 mode), arm+0xC8
// bits 0x400 / 0x800 and arm+0x29C (copied every frame), and the scan request, bit 0x10 of arm+0xC8: a one-frame
// pulse, sent to the body's arm when the source's arm state (arm+0x120) turns 2 (UseSensor). The arm's own update
// (kept) runs its state machine and plays the arm and Odradek animations itself.

#include <cstdint>

#include "mod/bodies_logic.hpp"

namespace ds2coop::game {

// Game thread. A player's hood as the partner's copy needs it: up (going up, up, or requested) and its type byte
// (Normal / Otter / Camel / mask suits, below 128). False before its ModelControl is ready.
bool ReadHood(void* player, bool* up, std::uint8_t* type);
// Whether any of the raised hood is still to be seen: as `up`, and also while it folds down.
bool HoodSeen(void* player);
// Whether it covers the head: while the game shows its raised parts.
bool HoodOverHead(void* player);
// Game thread, every frame: while `down`, your own rain hood is not raised (a character who needs none).
void KeepHoodDown(void* player, bool down);
// Game thread, every frame while the body lives and the world is ready: gives the body's hood the rain request (so
// its own ModelControl plays the hood going up or down), the type, and the hood part bits from its own hood state.
// Logs changes.
void ApplyHood(void* body, bool up, std::uint8_t type);
// The oxygen mask as this character's own ModelControl shows it now (wind::MaskLook; -1: going on or off, or not known).
int ShownMask(void* player);
// Game thread, every frame, log only: "[mask] you: ..." when yours changes.
void NoteOwnMask(void* player);
// Game thread, every frame: how many scans the player's Odradek has started (wraps at 256): its arm's state
// (arm+0x120) turning 2. For the local player only (one player is counted; a new one starts from its count). Calling
// it twice in a frame counts nothing twice. False while its arm is not found.
// *yaw: where the newest scan went (atan2(y, x) of the arm's target from its origin, in 1/65536 turns), read on the
// scan's first frames; -1 before any scan of this player has been read.
bool CountScans(void* player, std::uint8_t* scans, std::int32_t* yaw);
// Game thread, each frame: the light colour of a player's Odradek at rest (blue: the game's own). Slot 0 is you, else the
// body's. It shows from the next change of its state on.
void SetOdradekColour(void* player, int slot, bodies::SuitColour colour);
// Game thread: the BT your Odradek points at (the arm CountScans found): its entity id and place. False: none.
bool OdradekBt(std::uint64_t* id, double pos[3]);
// Game thread, every frame while the body lives and the world is ready: the first count is remembered; each change
// after it sends the body's arm one scan request (unless it is scanning). Logs whether its scan started.
// yaw (as CountScans gives it, -1 for none): the body's scan goes that way, not where this PC's camera looks
// (InstallScanAim); without it the game aims it with this PC's camera.
void ApplyScans(void* body, std::uint8_t scans, std::int32_t yaw);
// Hooks the arm's scan start (UseSensor's Enter 0xDD1A00), which aims every arm's scan with the pad-0 player's camera:
// for the body's arm, the target is set again from the partner's direction. Optional (logged).
bool InstallScanAim();
// Game thread: whether your Odradek's flashlight is on (its arm is the one CountScans found).
bool FlashlightOn();
// Game thread, every frame while the body lives: its Odradek flashlight, pointed where the body faces.
// yaw (0..65535, as a scan's) and pitch (degrees): where its player points it; yaw below 0: along the body's facing.
void ApplyFlashlight(void* body, bool on, std::int32_t yaw = -1, std::int8_t pitch = 0);
// Yours, while it is on: where it points (as ApplyFlashlight takes it).
bool FlashlightAim(std::int32_t* yaw, std::int8_t* pitch);
// Game thread, every frame while the body follows the local player (F10, one PC): copies the latched Odradek
// inputs (shared [arm+0x68] +0x10 except bit 0, +0x14; arm+0xC8 bits 0x400 / 0x800; arm+0x29C). Not sent to a
// partner: what they change on screen is unknown. Logs once per body the arms it found.
void MirrorOdradek(void* body, void* source);
// Game thread, every frame mirroring does not run (a load, a cutscene, the partner's gear, the body going): clears
// the body's Odradek input bits on the first few such frames (with 0x400 set its update reads the pad-0 player
// unchecked: none during a load) and a scan request not taken yet. hood_down also takes back the hood request
// ApplyHood added.
void StopMirror(void* body, bool hood_down);
// Game thread, every frame the partner's gear drives the body: clears, on the first few frames after F10 stopped,
// the latched Odradek inputs MirrorOdradek copied from yours (not a scan request: ApplyScans' pulse stays).
void StopCopiedOdradek(void* body);
// Game thread: hides or shows the whole body through a ModelControl hide reason of its own (bit 63 of mc+0x598),
// for cutscenes. Checks the bit every frame, writes (under the body's lock) only when it differs.
void HideBody(void* body, bool hidden);
// A new body: forget what was found for the last one.
void ForgetMirror();

}  // namespace ds2coop::game
