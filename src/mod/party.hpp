#pragma once
#include "mod/game.hpp"
#include "net/pose.hpp"

namespace ds2coop::party {
// A scene that starts in the frame another one jumped to its end counts as skipped with it (#99). Not in co-op, unless a
// skip was voted for or chosen here in the last 10 s: the game goes on to the next stop that way.
constexpr bool KeepScene(bool together, bool loading, unsigned long long since_skip_ms) {
    return together && !loading && since_skip_ms >= 10000;
}
void Install();
void Tick(void* entity, const game::GameState& w, const net::Pose& pose, unsigned long long now);
bool Visible();
void Withdraw();
void Options();
void Draw();
}
