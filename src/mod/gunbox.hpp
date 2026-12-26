#pragma once
#include "mod/session.hpp"

// The case a gun is drawn out of (issue #8, docs/re/gun-shots.md "Gun case break"): when the game builds yours, each step
// is sent, and the partner's copy gets the same case, built by the same game function in its own hand.
namespace ds2coop::gunbox {
void Install();
void Tick(unsigned long long now);                                            // game thread
void Apply(int player, const net::WorldEvent& e, unsigned long long now);     // game thread
}  // namespace ds2coop::gunbox
