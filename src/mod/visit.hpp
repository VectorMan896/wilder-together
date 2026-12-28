#pragma once
// Visiting the host's world (docs/re/join-leave.md, visit_rules.hpp): this game loads the host's world as it is now, from memory, and
// goes back to the title screen at the end. Every guest plays so (the owner, 2026-12-28). The player's own save files are closed from just before that load until their own world
// or the title stands again.
//
// The test (Debug & testing, the dev edition) does the same alone: copy this world, load the copy, back to the title.
#include <cstdint>
#include <string>

namespace ds2coop::visit {

// Game thread, every frame, after worldslot::Tick. `ready`: a world stands and you are in it; `cutscene`: a scene plays.
void Tick(unsigned long long now, bool ready, bool cutscene);
std::string Status();  // for the menu, "" when there is nothing to say
// Likes this game was given, before the difficulty: those of a visit are kept in ds2coop-visit-likes.txt and given again, once, when the
// player's own world stands. Any thread.
void NoteLikes(const std::uint64_t (&likes)[5]);
// This game stands in, loads or leaves another player's world: nothing of it belongs in this player's own files. Any thread.
bool Visiting();
// A guest whose world is not the host's yet, or is on its way in or out: nothing of the host's is put into the world that stands here.
// False for one who plays in their own world because the host's could not be loaded. Any thread.
bool Apart();

// You stand in the host's world, and it is the one the host plays. Any thread.
bool Here();
// Any thread: load the host's world again, as it is now.
void RequestAgain();

enum class Test { none, copy, load, title };
void RequestTest(Test t);   // any thread
std::string TestNote();     // any thread

}  // namespace ds2coop::visit
