#pragma once
// A guest plays in a copy of the host's save (visit.hpp), and the copy has the host's look on Sam. Yours, as the game's Customize Look page
// has it (suit pattern and colour, hat, glasses, mask and their colours, hair), is put back on once that world stands.
namespace ds2coop::ownlook {

// Game thread. Before another world is loaded: what you have on. Null (dead, no world): what was remembered before.
void Remember(void* player);
// Game thread, every frame. `here`: the host's world stands and you can play in it.
void Tick(void* player, bool here, unsigned long long now);

}  // namespace ds2coop::ownlook
