#pragma once
// Makes an entity of the game as a picture only: from its own resource, but of its parts just the model and its animation are made
// (IsLook in grabhunter_rules.hpp). The others never exist, so none of them can act (docs/re/grab-hunters.md, "A picture of it").
#include <string>

#include "mod/game.hpp"

namespace ds2coop::looksonly {

void Install();  // start-up thread, before hooks::EnableAll
bool Ready();
struct Made {
    void* entity = nullptr;
    std::string left_out, why;  // the parts not made; why there is no entity
};
Made Make(void* resource, const game::WorldTransform& at);  // game thread
std::string Acting(const void* entity);  // the parts it has that are more than looks: must be ""
// Any thread, from the hook on component_add (fxprobe.cpp): this part is not to be made.
bool LeavesOut(void* resource);

}  // namespace ds2coop::looksonly
