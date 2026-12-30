#pragma once
#include <array>
#include <cstdint>

#include "mod/game.hpp"
#include "net/pose.hpp"

namespace ds2coop::party {
// A scene that starts in the frame another one jumped to its end counts as skipped with it (#99). Not in co-op, unless a
// skip was voted for or chosen here in the last 10 s: the game goes on to the next stop that way.
constexpr bool KeepScene(bool together, bool loading, unsigned long long since_skip_ms) {
    return together && !loading && since_skip_ms >= 10000;
}
// The long first scene (2C81E23A) is lost for who starts it after the others, so it waits until all who are near are at it, at most 60 s. The last
// to come waits 50 ms: about what it takes until the others know.
constexpr bool StartsTogether(bool all_here, unsigned long long waited_ms) { return waited_ms >= 60000 || (all_here && waited_ms >= 50); }
// This player says "here" only once the scene after it has been started by the game's script, 1 to 4 s after the order's finish: started while the
// long one runs, its blue particles show in the long one (2026-12-30). `next_ms`: since that start, or -1. Not waited for longer than 8 s.
constexpr bool ReadyForLongScene(long long next_ms, unsigned long long waited_ms) { return next_ms >= 1000 || waited_ms >= 8000; }
// Any thread: the game starts the sequence network `key`.
void NoteSequence(const std::array<std::uint8_t, 16>& key);
// Whether a skip is asked for since the last look. The game's flag stays set until a scene that can be skipped takes it (a skipped intro
// leaves it on), and that old one is no skip of the scenes that follow (public #66).
constexpr bool NewSkip(bool asked, bool& before) {
    const bool is_new = asked && !before;
    before = asked;
    return is_new;
}
void Install();
void Tick(void* entity, const game::GameState& w, const net::Pose& pose, unsigned long long now);
bool Visible();
void Withdraw();
void Options();
void Draw();
}
