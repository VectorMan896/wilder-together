// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the game functions for a save kept in memory and their order (native/mod/transfer.cpp). Details: THIRD-PARTY-NOTICES.txt.
#pragma once
// The world this game is in, as a save (docs/re/join-leave.md). Every load of a save goes through the game's RequestLoad:
// a save file is another world, so it gets a new number (session::NewWorld). The save kept in memory (slot -2, after a
// death or "load last save") is the same world. The title screen ends a world too.
//
// And that save in memory itself: a copy of the running world is made there without a file, and a world put there is
// loaded. All of it on the game's thread. The game functions, their order and what to watch for follow Stranded Together 2
// (GPL-3.0, THIRD-PARTY-NOTICES.txt), native/mod/transfer.cpp.
#include <cstdint>
#include <memory>
#include <vector>

namespace ds2coop::worldslot {

void Install();  // start-up thread, before hooks::EnableAll
void Tick();     // game thread, every frame

using Save = std::vector<std::uint8_t>;

bool Works();        // every address and hook is there
bool Busy();         // the game saves or loads
bool Title();        // the title screen is up
// Counted since the start: saves of the game that began (a copy for a guest is none), and loads of the save in memory (the same world, as it was then).
std::uint32_t Saves();
std::uint32_t Reloads();
// A copy of the running world. The game may refuse; its own last save stays what it was.
bool GoodMoment();   // no fight, fall, water, vehicle... (the game's own reasons not to save)
bool StartCopy();
bool Copying();  // any thread: a copy for a guest is being written
int PollCopy(Save* out);  // every frame after StartCopy: 0 not yet, 1 done, -1 failed

// While kept in memory, no save of the game goes to a file: it is told that it saved.
void KeepInMemory(bool on);
// Loads `save` in place of the running world.
void Load(std::shared_ptr<const Save> save);
void ToTitle();
// Since the last ClearLoads:
struct Loads {
    bool began = false;   // the load of Load's save
    bool failed = false;  // it began before the save could be put in
    bool file = false;    // a save file was loaded
    bool again = false;   // "load the last save" was asked for and refused (see RefuseMemory)
};
Loads GetLoads();
void ClearLoads();
void RefuseMemory(bool on);  // a load of the save in memory that is not Load's is refused, and Loads::again says so
// What the game's memory held before Load: put back when no file was loaded over it.
void RememberOwn();
void PutOwnBack();

}  // namespace ds2coop::worldslot
