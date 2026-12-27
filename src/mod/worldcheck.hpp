#pragma once
// While a guest visits the host's world (visit.hpp), both games have the same world. Every few seconds the host sends its orders and
// facilities (net/worldtable.hpp); a difference that stays is corrected in the guest's game (docs/re/join-leave.md). Network areas
// have a list of their own (qpid.cpp).
namespace ds2coop::worldcheck {

// Game thread, every frame. `ready`: a world stands and you are in it.
void Tick(unsigned long long now, bool ready);

}  // namespace ds2coop::worldcheck
