#pragma once
#include <atomic>
// The partners' bodies in this game: entities made from the local player's own resource (copies of the local
// character, each with a Player of its own), moved to a received pose every frame. Up to three, in slots 1..3
// (docs/three-player.md, "Bodies" and "Network"): each other player of the session has the body in their slot
// (bodies::SlotOfPlayer: on the host guest N is slot N; on a guest the host is slot 1, the other guests follow), made
// when they connect and have a character and removed when they leave or load, exactly as the two-player body. Debug
// keys (ds2coop.ini debug_keys=1): F8 makes a new body each press (slot 1 if free, else a stand-in that mirrors the
// partner beside them, or follows your own pose with no partner; a slot whose player is connected gets that player's
// body), F9 removes the newest (a player's body: held off while that player stays connected), F10 makes every body
// follow you.
#include <windows.h>

#include "mod/bodies_logic.hpp"
#include "net/anim.hpp"
#include "net/cargo.hpp"
#include "net/backpack.hpp"
#include "net/dirt.hpp"
#include "net/gear.hpp"
#include "net/pose.hpp"
#include "net/worn.hpp"

namespace ds2coop::puppet {

// One body slot's player this frame (frame.cpp fills one per slot from the session).
struct PartnerIn {
    const net::Pose* pose = nullptr;       // their newest pose, or null if none arrived this frame
    const net::AnimBlock* anim = nullptr;  // the animation entries that came with it (and any skipped poses), or null
    const net::Gear* gear = nullptr;       // their gear if it changed this frame, or null
    bool connected = false;                // the session has this player now
    int player = -1;                       // the session's player number (0 the host, 1..3 guests), -1 none
};

// Game thread, every frame. `partners[slot]` for slots 1..3 ([0] unused).
void Tick(ULONGLONG now, void* local_entity, const PartnerIn (&partners)[bodies::kSlots], bool debug_keys);

// Game thread: what body `slot` carries. `partner`: its player's newest list (shown from then on, while they are
// connected); `yours`: the local player's (shown with no partner: F8 / F10 tests; the same for every slot). Either may
// be null.
void SetCargo(int slot, const net::Cargo* partner, const net::Cargo* yours);
// The slot type body `slot`'s player carries host piece `key` in (its newest cargo message, kCargoHostPiece).
bool HostPieceSlotType(int slot, std::uint32_t key, std::uint8_t* type);
// The same for the backpack's look.
void SetBackpack(int slot, const net::Backpack* partner, const net::Backpack* yours);
// Only for local test copies. Partner dirt is taken after AutoBody resets the slot.
void SetLocalDirt(const net::Dirt& yours);
// The same for the worn parts (issue #36).
void SetWorn(int slot, const net::Worn* partner, const net::Worn* yours);
// Game thread: the worn parts on `player` (the local player), for the worn-parts message and the test copies.
bool ReadWorn(void* player, net::Worn* out, net::MeshSet* meshes);

// Any thread (the co-op window): puts the local player next to another player's character on the game thread's next
// frame: 1.5 m to their right, facing their way. `player`: the session's player number (0 the host, 1..3 a guest), or
// bodies::kGoNearest (any negative) for the nearest one with a character (bodies::ChooseGoToSlot). Not while either
// game loads or plays a cutscene, nor before that player has a character. Logged with every player's distance.
void RequestGoToPartner(int player = bodies::kGoNearest);

// Any thread: whether body slot `slot` (1..3) has a live body now (the game-side table, game::BodyInSlot).
bool HasBody(int slot);
// The game was asked to remove a body less than 15 s ago and has not yet: it needs a running world to do it.
bool RemovalPending();
// The player of this slot is in the private room and wears the room clothes there.
bool InRoom(int slot);
// What body `slot` really wears now, for the self checks (places.cpp).
struct Dress {
    bool body = false, shown = false;
    int suit = -1, told = -1;     // on the body (-1: changing), on its player
    int drawn = 0, hidden = 0;    // of its equipment (the cap left out): drawn, and held hidden as in the private room
    double apart = 0;             // from where its player is
    int cargo = 0, cargo_told = 0;  // pieces on the body, and those its player carries
};
Dress DressOf(int slot);

// Game thread: the body of this slot does what you do (the test keys), not what a partner does.
bool FollowsYou(int slot);

// Game thread: whether `p` is a part made for a body (WearSet, Body::worn), e.g. a copy's BB pod (#80), or a creature on it.
bool IsWornPart(const void* p);
// The character the player of body `slot` wears over their own (#58): its resource's GUID. `scene`: the body is hidden
// for a cutscene; `pieces`: which of Sam's things stay on it. False: none, or no body.
bool WornCharacter(int slot, std::uint8_t (&key)[16], bool* scene, std::uint8_t* pieces);
// Game thread: the suit colour of the player body `slot` shows, the one they picked or their number's.
bodies::SuitColour ColourInSlot(int slot);
// Every entity hung on this one (its gear, weapons, model parts), and on those.
void ChildEntities(void* entity, std::vector<void*>& out);
// Game thread: a body itself or a part made for one (the companion link guard walks a linked entity's parents to it).
bool IsCopyPart(const void* p);

}  // namespace ds2coop::puppet
