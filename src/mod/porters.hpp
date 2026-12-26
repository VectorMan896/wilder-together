#pragma once
#include <string>

// Porter names on the floating cargo labels (docs/re/cargo-labels.md, "The owner row"). The game's own label already
// has an owner row: for another porter's cargo (online cargo) it shows "<username hash=...>", resolved through
// DSNetUserManager to that porter's name. A piece that another co-op player put down (floor::OwnerOf) gets that row
// too, with the frozen dropper name, without touching the cargo record (nothing changes in any save):
//   - each distinct dropper label has a DSNetUserManager entry made by the mod ("identity_ds2coop_drop_<n>", its name set by the mod and
//     marked resolved, so the game never asks a server for it);
//   - the label's owner-row check (0x163B1F0) says yes for such a piece's marker;
//   - the marker's owner query (0xC03B00), asked by the label right after, answers that player's entry.

namespace ds2coop::porters {

// Start-up thread, before hooks::EnableAll. `on` is the ini's porter_names. Logs whether the hooks are in.
void Install(bool on);
bool On();  // porter_names of the ini

// Game thread: the owner of a thing in the world (`handle`: its user handle, e.g. a structure's) becomes `name`, so the
// game's own label shows it. Works for players who are not here. True if it was changed.
bool SetOwner(int* handle, const std::string& name);

}  // namespace ds2coop::porters
