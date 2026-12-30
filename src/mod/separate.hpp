#pragma once
// A player the story takes to a fight or a place of their own (public #21, docs/re/separate-fights.md): the others are told when they
// go and when they are back, and asked whether to go to them if that is far away. Never moved without a yes. Dev edition until tested.
#include "mod/game.hpp"

namespace ds2coop::separate {

void Tick(void* local_entity, const game::GameState& world, unsigned long long now);  // game thread, each frame, before travel::Tick

}  // namespace ds2coop::separate
