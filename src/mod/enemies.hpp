#pragma once
// Enemy observation, optional outcome sync and a manual solo movement probe. Records each knock-out or
// kill (the npc_defeat hook), each camp's alert phase, the MULEs near you with their spawn identity, and the time of
// day. Over the network (net/enemies.hpp, message 14): each game reports its knock-outs and the camps near it; the
// others look for the same enemy or camp in their own world and log what they find ("[enemy] sync: ..."), so one
// session shows whether the same enemy has the same identity in both worlds.

#include <cstdint>
#include <vector>

namespace ds2coop { namespace perks { struct Sense; } namespace game { struct WorldTransform; } }

namespace ds2coop::enemies {

// Game thread only. `ids`: the entity ids of the BTs in `out`.
void SenseBTs(const game::WorldTransform& me, perks::Sense& out, std::vector<std::uint64_t>& ids);

// Start-up thread, before hooks::EnableAll. `on` is the ini's enemy_log; `outcomes` its enemy_sync (M1b: a
// partner's MULE knock-out and camp alert applied in this world). False (logged) if an address is missing.
bool Install(bool on, bool outcomes);
// Debug button, consumed by the game thread. Solo only.
void RequestProbe(bool cancel);
// Any thread, for a test alone (dev edition): the boss you fight starts no attack for 10 s, then repeats one for 15 s.
void RequestBossProbe();
// Game thread, every frame.
void Tick(void* local_entity, unsigned long long now_ms);
// Game thread: player `player`'s newest position (frame.cpp, from their pose): a camp set to Alert here for that
// player's alarm is aimed at where they stand.
void NotePartnerPos(int player, const double pos[3]);

}  // namespace ds2coop::enemies
