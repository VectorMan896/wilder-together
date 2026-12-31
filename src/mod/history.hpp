#pragma once
// The host's record of which player did what in its world (the owner, 2026-12-30): ds2coop-history.txt beside the game, one line each,
// "time <tab> name <tab> what <tab> of what". It is written, never read back: the save itself holds what is done, and a line may belong to a
// save that was not kept. A line "loaded a world" says where that may be.
#include <string>

namespace ds2coop::history {

// Host only, else nothing. The same line again within 2 minutes is left out (notices come more than once). Any thread.
void Note(int player, const char* what, const std::string& of);
std::string Order(unsigned long long handle, int piece = -1);

}  // namespace ds2coop::history
