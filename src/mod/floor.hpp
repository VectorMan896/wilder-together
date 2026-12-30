#pragma once
// Shared floor cargo, milestone M1 (docs/re/floor-cargo-spec.md): the host's floor pieces show in the guest's world
// and either player can pick them up.
//   Host: serves EVERY connected guest (docs/three-player.md, "Shared floor for every guest"): one view of its floor
//   per guest, centred on that guest, sent to it alone (session::PublishGround(slot, ...)). It grants a guest's TAKE
//   claims by putting the record away in its own Warehouse slot 63 (that guest's body shows the piece as a display
//   copy, cargo.cpp); the piece leaves every guest's floor, and another guest's TAKE of it is refused (the first take
//   wins). DROP, SETTLE and GONE count only from the guest that holds the piece. When a guest leaves or reconnects,
//   only the records IT held go back on the ground at its last position.
//   Guest: keeps a mirror per host piece (one of its own pieces nearby with the same name, or a new one), sends a
//   TAKE claim when it picks a mirror up, and puts a mirror away (slot 63) when the host's piece leaves the floor. On
//   disconnect the mirrors it made are deleted unless it carries them.
//   Guest drops of the host's pieces: when the guest puts a held mirror down it sends DROP (where it lies, its wear);
//   the host takes its record out of the stash onto the ground there and marks it guest-placed. Once the piece lies
//   still for 1 s the guest sends SETTLE and the host moves its copy if more than 0.3 m off.
// A host piece a guest takes stays where it lies on the host's floor, hidden (its entity's hidden override): slot 63,
// used before, is the game's delete bin and freed the record within a frame (2026-12-10).
// NEW_DROP: a guest's own piece it puts down (not order cargo) is made on the host's floor too, so every player sees
// it; the guest adopts its own piece as that piece's mirror.
// Not built yet: the sweep of the guest's own pieces that lie on its floor from before.
// The save view is in: the host's save writes a record the guest holds as a ground piece; the guest's save leaves
// out the mirrors it made (unless it carries them), so the guest's game saves as usual (session.cpp).
#include <string>
#include <utility>
#include <vector>

#include "mod/game.hpp"
#include "net/pose.hpp"

namespace ds2coop::floor {

// Start-up thread, before hooks::EnableAll: the host's save view (baggage_save_record). Without it the host refuses
// the guest's pick-ups (a held record would be saved in the stash and lost from the floor for good).
void Install(const std::wstring& ini);

// Game thread, once per frame, before the local cargo is read and published (spec (7)). Does nothing unless a
// partner is connected with shared_floor on; skips the frame while the world loads, the cargo menu's copy world is
// up, or the manager's lock is busy.
void Tick(void* local_entity, unsigned long long now_ms);
// Guest, game thread: the host's newest pose.
void NotePartnerPose(const net::Pose& pose);
// Host, game thread: guest `slot`'s newest pose. Its floor view is centred on it, its drops are checked against it,
// and what it held goes back there when it leaves.
void NoteGuestPose(int slot, const net::Pose& pose);
// Whether the save view hook is in: then a guest's saves keep its world as its own (mirrors left out) and the guest
// may save during a session. Without it, the guest's saves are blocked in floor mode.
bool GuestSavesSafe();
// Game thread. Which order pieces you hold for which host is kept in a file, for your own world. False while you visit the host's
// (visit.cpp): what happens there is not written into it.
void OwnReceipts(bool own);
// Guest, game thread, on arrival in the host's world (visit.cpp): this game is the host's Sam there, with copies of what the host
// carries. Its parcels and materials go: an order's out of sight, for the order still needs its own, the rest deleted. Weapons, tools,
// clothes and the backpack stay, or a guest would stand there with nothing. True once done, else call it again next frame.
bool LeaveCopies(void* player, unsigned long long now_ms);
// Forgets every floor map without touching the game (a new connection does this by itself). Guest: before the host's world is loaded
// (again), for nothing of the world that stands here is in it; no claim of it is sent any more.
void Reset();
// Host, game thread: guest `slot` asks for a copy of this world, so it has nothing of the last one any more: what it held is back on
// the floor.
void GuestLoadsWorld(int slot);
// Who put a loose piece down last, by this world's record id (B+0x18): 0 the host, 1..3 a guest (net::GroundOwner);
// -1 if not known (a piece of the world, or no session). The piece's floating label shows it with
// the name captured at drop (porters.cpp). Any thread: a table the floor code republishes at every poll.
int OwnerOf(std::uint64_t record_id, std::string* dropper = nullptr);
// Those pieces with the place they lie at, as of the last poll. Any thread.
struct DroppedPiece {
    double pos[3];
    std::string name;
};
std::vector<DroppedPiece> DroppedPieces();
// Guest: the order link of the host's order piece that `record_id` is your copy of, 0 for any other record and for a
// lost parcel (its order number is per save). For display only (labelprobe.cpp). Any thread, as OwnerOf.
std::uint64_t OrderLinkOf(std::uint64_t record_id);
// Guest: for your copy of a lost parcel of the host's, the host's order number (no order of yours) and the station it goes to.
struct LostOrder {
    std::uint64_t handle = 0;
    std::uint32_t dest = 0;
};
LostOrder LostOrderOf(std::uint64_t record_id);

// Shared order cargo (sharedcargo.cpp, order_cargo=1): moves this game's copy of a piece another player has, under the
// baggage manager's lock (false, nothing done, if it is busy). Game thread. *what says what happened.
//   away: out of its slot (a terminal shelf) if in one, at *t if given, hidden and out of the spatial index (as a
//     piece a guest holds lies on the host's floor)
//   down: out of its slot if in one, at *t if given, given an entity if it has none, shown and indexed again
//   onto: into `node`'s slot of type `slot_type` (a body's root carrier node; 1 the backpack), without the lock
// A piece whose detach would consume it (flags bits 5 and 12) is left in its slot. Out of a slot other than the
// host's stash: detached without the lock (a body's slot; the game's own calls run without it, and the mission code
// they reach takes it itself: the 18:59 freeze).
enum class PieceMove { away, down, onto };
bool MovePiece(void* b, PieceMove how, const game::WorldTransform* t, void* node, std::string* what,
               std::uint8_t slot_type = 1);
// Host: a host piece a guest holds (key: the low 32 bits of its id) is in that guest's body's slot now (real cargo on
// the body, stage 1): the body shows no display copy of it. The slot's type, or -1 when it is not there. Game thread.
int HostPieceSlot(std::uint32_t key);
// The piece's record while it is there, or null. Game thread.
void* HostPieceOnBody(std::uint32_t key);
// Host: record `record_id` is a host piece the floor keeps (a guest holds it, or it waits hidden for an order): never
// deleted by a body's removal (baggage.cpp DeleteBodyDrops). Game thread.
bool HostTracks(std::uint64_t record_id);
// Host, frame thread, before a guest's body is removed: your pieces it carries come off it, hidden. Left on it they
// were dropped without an entity but in the world index: crash DS2.exe+0x11D2156, 2026-12-19 22:17.
void TakeOffBody(int slot);
// The same, of a body's child entities: those of loose pieces hang on nothing from now on. They went with the body, their
// records stayed on the ground without an entity: crash DS2.exe+0x11DE2B6, 2026-12-28 22:53. How many.
int LetGoOfLoose(const std::vector<void*>& children);
// Before a truck is removed (game thread): what is on its carrier `node` lies on the ground at `at`. Left on it, the records would stay
// without an entity, as those on a body.
void EmptyBed(void* node, const game::WorldTransform& at);
// Guest: `local_id` is your copy of host piece *host_id (cargo messages mark it). Game thread.
// Thread-safe published state for the storage menu.
enum class StorageAccess { untracked, pending, granted };
StorageAccess StoredMirror(std::uint64_t local_id);
bool MirrorHostId(std::uint64_t local_id, std::uint64_t* host_id);
// Cargo in MULE posts (posts.cpp; game thread, without the manager lock).
// Host: your piece `host_id`, which MULEs took from guest `slot`, goes from its hiding place into your MULE post.
bool StowHeld(std::uint64_t host_id, int slot, void* node, std::uint8_t slot_type);
// Host: your order piece `host_id` in a post is guest `slot`'s now: hidden, then on its body, as one taken from the floor.
bool HoldFromPost(std::uint64_t host_id, int slot);
bool IsHost();
// Host, game thread: a guest carries cargo of your orders on its body now.
bool GuestsCarry();
// Host, game thread, right before your own hand-in: its pieces (record id, order). A guest's lost cargo among them is noted
// as that guest's (score.hpp).
void OwnHandIn(const std::vector<std::pair<std::uint64_t, std::uint64_t>>& pieces);
// Guest: your copy `local_id` in a MULE post follows the post from now on, not the floor.
void ForgetStored(std::uint64_t local_id);
// Guest: you took host order piece `host_id` out of a post; `local_id` is your copy of it.
void AdoptTaken(std::uint64_t host_id, std::uint64_t local_id, std::uint64_t link);
// Your hand-in (handinprobe's Put hook, any thread): record `record_id` was handed in at `terminal`. On a guest, a
// host piece's copy handed in is told to the host (GONE with the terminal), whose game hands its own piece in there.
void NoteHandedIn(std::uint64_t record_id, std::uint32_t terminal);
// You opened a terminal's menu (handinprobe's builder hook, any thread); `offered`: the records your game can hand in
// there. A guest carrying other order pieces of the host's asks the host (DELIVER), whose game hands them in from the
// guest's body.
void NoteTerminalOpened(std::uint32_t terminal, std::vector<std::uint64_t> offered);
// Loose and hidden (its entity has the hidden override, or none, and it is out of the index).
bool PieceHidden(const void* b);
// Your copy of an order's piece another player picked up: the game's first pick-up step runs on it, so your order counts it and its marker shows
// once it lies on the ground. False: it was counted before, or cannot be. Without the manager lock.
bool CountPick(void* b);

}  // namespace ds2coop::floor
