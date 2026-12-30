#pragma once
// The cargo a player carries, read from its baggage carrier tree (docs/reverse-engineering.md, "Carried cargo"):
// entity -> [e+0x56D8] carrier component -> [+0x50] root node -> slots ([node+0x30], 0x1D0 each, count node+0x28;
// u8 slot type at +0) -> stacks ([slot+0x18], count slot+0x10) -> baggage ([stack+0x110], count stack+0x108), and
// the node's children (+0x48 count, +0x50 list).
#include <utility>
#include <vector>

#include "net/cargo.hpp"
#include "net/repair.hpp"

namespace ds2coop::game {

// Game thread: every piece the player carries except its worn and spare boots (the gear message has those), in tree
// order, then what is in a backpack they took off. Reads only (guarded). False if the carrier tree is not found.
bool ReadCarried(void* player, net::Cargo* out);
// One Corefall pulse on this player's carried cases. Returns the number actually repaired.
int ApplyCorefall(void* player);
// Every frame: the cases mended in the last 1.5 s glow (the game's delivery glow), here and on this player's copies.
void GlowMended(void* player, unsigned long long now);
// Game thread, every frame: shows `cargo` on the body (the partner's, or yours with no partner) as display copies
// from the baggage manager's copy pool, put in the body's carrier slots with the game's own slot insert. Copies are
// never saved, never in missions or orders, and cannot be picked up (docs, "Carried cargo"). A new layout (pieces,
// slots, order) rebuilds them all; a changed condition or amount is written to the copies in place. Pieces the game
// does not know, or no slot of the body takes, are left out (logged).
// `owner`: the session player number whose cargo it is (-1: your own, shown with no partner): a piece your repair
// spray mends on the body is then reported to that player (issue #28).
void ShowCargo(void* body, const net::Cargo& cargo, int owner = -1);
// Game thread: other players' repairs of your cargo (session::TakeRepairs): each piece's case raised to the level
// given, never lowered. Logged.
void ApplyRepairs(void* player, const std::vector<net::Repair>& repairs);
// The pieces on the body now: each display copy and the piece it shows (weapons.cpp makes guns for some).
void ShownPieces(std::vector<std::pair<void*, net::CargoPiece>>* out);
// Game thread. Takes every copy back to the pool. body_alive: detached from the body first: call it BEFORE the body
// is removed. Otherwise (the game removed the body itself) only copies still in the pool's live list are released.
void ForgetShownCargo(bool body_alive);
// The records the player carries (not deleted, worn boots left out), in tree order. Reads only.
void CarriedRecords(void* player, std::vector<const char*>* out);
// Every piece the player carries, boots and hidden slots too (the private room hides some), each with its record. False
// if the carrier tree is not found. Reads only.
bool AllCarried(void* player, net::Cargo* pieces, std::vector<const char*>* records);
// The entities of the pieces in the hands (slot 8 right, 9 left), in tree order; copies_only: display copies. Reads only.
void HeldEntities(void* player, bool copies_only, std::vector<std::pair<std::uint8_t, void*>>* out);
// Logs the raw fields of every record the player carries (to compare with the body's copies). Reads only.
void LogCarriedRecords(void* player);
// Logs a cargo list, one line per piece.
void LogCargo(const char* who, const net::Cargo& cargo);

}  // namespace ds2coop::game
