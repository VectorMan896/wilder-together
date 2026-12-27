#pragma once
// The game's facts (its script variables) that its scene graphs set: noted as they are written, so that another
// player's game can be given the same ones (docs/re/party-vote.md, #99). Only the three contexts that are the same for
// every player; a terminal's or a door's own facts stay its own. trace.cpp logs every write from here.

#include <cstdint>
#include <vector>

#include "net/scenesteps.hpp"

namespace ds2coop::facts {

// Start-up thread, after hooks::Init, before hooks::EnableAll.
void Install();

// While one of these lives, writes on this thread are noted as the finish's own: every player's game finishes the order.
struct Unnoted {
    Unnoted();
    ~Unnoted();
};

// The facts a scene graph has written since `since_ms` (GetTickCount64), each once with its last value, oldest first. Those set
// while an order finished come first, marked net::kFactOfFinish.
std::vector<net::SceneFact> Since(unsigned long long since_ms);

// Without those of the other player's finish that this game's own finish has set too, in the last minute.
std::vector<net::SceneFact> NotSetHere(std::vector<net::SceneFact> list);

// Game thread: writes them into this game, as its own scripts do. How many were written.
int Write(const std::vector<net::SceneFact>& list);

}  // namespace ds2coop::facts
