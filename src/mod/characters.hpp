#pragma once
// The game's playable characters (#58, docs/re/playable-characters.md): its own list (the player resource's
// PlayerCharacters) and its own switch (SwitchPlayerCharacter, 0x750EF0), for the F12 menu's "Characters" section.
// Requests come from any thread; Tick reads the list and runs the switch on the game thread and logs `[chars]`.

#include <string>
#include <vector>

namespace ds2coop::characters {

struct Entry {
    std::string id;     // the entry's ID string
    std::string what;   // the character object's class and GUID, or "not loaded"
    bool loaded = false;
    bool current = false;
};

std::vector<Entry> List();     // the last list read (empty before your player is in the world)
void RequestSwitch(int index);
std::string LastNote();

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity);

}  // namespace ds2coop::characters
