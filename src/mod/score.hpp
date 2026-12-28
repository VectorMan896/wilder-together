#pragma once
// The same score and likes for everyone (docs/re/party-vote.md, #99 step 4). An order finished here is told to the others
// with what it gave: likes, connection points, and the grading page's rows. Theirs better than ours for the same order:
// the difference is added here, and our grading page takes their rows. An order only the other one had: its likes and
// points, for who was near. Lost cargo is not shared: it is an extra of the player who carried it.
#include <array>
#include <cstdint>
#include <vector>

#include "net/worldtable.hpp"

namespace ds2coop::score {

// Start-up thread, before hooks::EnableAll.
void Install();

// Around the game's completion of an order, on its thread (orderlog's CompleteDetour).
class Finishing {
public:
    Finishing(std::uint64_t handle, const std::uint8_t* uuid);
    ~Finishing();
    Finishing(const Finishing&) = delete;
    Finishing& operator=(const Finishing&) = delete;
};
// Host: guest `player` (1..3) carries this lost cargo, which this game hands in for them; 0: it does not after all.
void Carried(std::uint64_t handle, int player);
// What AddLikes is given, on its thread (orderlog's LikesDetour): counted while an order finishes on it. True: these likes
// are for the guest who carried the lost cargo, not for this player.
bool NoteLikes(const std::uint64_t (&likes)[5]);

// Game thread: the facilities' points and stars, for the comparison with the host's world (worldcheck.cpp). Correct: the host's points here,
// and the game raises the stars from them. Never fewer stars. False: not now, or not in this world.
std::vector<net::TableRow> Facilities();
void CheckLevels(std::uint64_t in_ms = 5000);  // soon: raise every facility whose points already give a higher level (after an area was connected here)
bool Correct(const net::TableDiff& d, std::uint64_t now);

// Game thread, in a loaded world.
void Tick(std::uint64_t now);

}  // namespace ds2coop::score
