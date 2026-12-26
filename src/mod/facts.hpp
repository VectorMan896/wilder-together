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

// Writes on this thread are not noted while one of these lives.
struct Unnoted {
    Unnoted();
    ~Unnoted();
};

// The facts a scene graph has written since `since_ms` (GetTickCount64), each once with its last value, oldest first.
std::vector<net::SceneFact> Since(unsigned long long since_ms);

// Game thread: writes them into this game, as its own scripts do. How many were written.
int Write(const std::vector<net::SceneFact>& list);

}  // namespace ds2coop::facts
