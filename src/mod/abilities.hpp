#pragma once
// The powers on one key (power_key, F; #59, the owner, 2026-12-26), while you wear the character:
//   Fragile   jumps to where you look; the key again takes her back to where she first pressed it
//   Tomorrow  goes under the ground and walks there unseen; the key again, or the time limit, brings her up where she is
//   Rainy     makes it rain around the cast site and mends the cases she carries, then rests
// The limits are in ability_rules.hpp. Partners see them through a world event (net/events.hpp, kind power).

#include <cstdint>
#include <string>

#include "mod/game.hpp"
#include "mod/pad_rules.hpp"
#include "mod/perks.hpp"
#include "net/events.hpp"

namespace ds2coop::abilities {

// Start-up thread. `key`: power_key of ds2coop.ini.
void Install(const std::string& key);
void SetKey(int vk);  // the menu picked another key
int Key();            // 0: off
void OnKey(int vk);  // window thread
void OnPad(pad::Act act);  // the thread that reads the controller
// Whose power a controller can use now, none if no power can be used; `under`: she is under the ground.
perks::Character PadPower(std::uint64_t now, bool* under);
// Game thread, each frame. `ready`: on foot in the open world, no menu or scene; else `t` and `who` are not valid.
void Tick(void* entity, bool ready, const game::WorldTransform& t, perks::Character who, std::uint64_t now);
void Apply(int player, const net::WorldEvent& e, std::uint64_t now);
// Whether this player's Rainy mends now; -1 is you.
bool Mending(int player, std::uint64_t now);
bool AnyMending(std::uint64_t now);

bool Visible();
void Draw();                          // the state of your power, under the dial
const char* About(perks::Character who);  // for the menu; empty: no power on the key
}  // namespace ds2coop::abilities
