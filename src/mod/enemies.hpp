#pragma once
// Enemy observation, optional outcome sync and a manual solo movement probe. Records each knock-out or
// kill (the npc_defeat hook), each camp's alert phase, the MULEs near you with their spawn identity, and the time of
// day. Over the network (net/enemies.hpp, message 14): each game reports its knock-outs and the camps near it; the
// others look for the same enemy or camp in their own world and log what they find ("[enemy] sync: ..."), so one
// session shows whether the same enemy has the same identity in both worlds.

#include <array>
#include <cstdint>
#include <vector>

namespace ds2coop { namespace perks { struct Sense; } namespace game { struct WorldTransform; } }

namespace ds2coop::enemies {

// Game thread only. `ids`: the entity ids of the BTs in `out`.
// Any thread. The boss of this world, when this is the host and another player is connected: its life is the one that counts, so what
// a partner's grenade does to it has to be done here. With no entity: whether there is one.
bool SharedBoss(const void* entity = nullptr);
void SenseBTs(const game::WorldTransform& me, perks::Sense& out, std::vector<std::uint64_t>& ids);

// Game thread: a BT's life, 0..1 of its whole life; -1 not known. And a deadly hit from nobody, as a mech gets one: the game kills it itself,
// or keeps one alive that must not die yet. Its defeat is not told to the others.
float BtLife(void* entity);
// The MULE of that name here: 0 dead, 1 faint, 2 asleep, 3 restrained, 4 standing; -1 not loaded.
int MuleState(const std::array<std::uint8_t, 16>& uuid);
bool GiveBtDeadlyHit(void* entity);

// Start-up thread, before hooks::EnableAll. `on` is the ini's enemy_log; `outcomes` its enemy_sync (M1b: a
// partner's MULE knock-out and camp alert applied in this world). False (logged) if an address is missing.
bool Install(bool on, bool outcomes);
// Debug button, consumed by the game thread. Solo only.
void RequestProbe(bool cancel);
// Any thread, for a test alone (dev edition): the boss you fight does the last minute of the fight again, as a host would send it.
void RequestBossProbe();
// Game thread, every frame.
void Tick(void* local_entity, unsigned long long now_ms);
// Game thread: player `player`'s newest position (frame.cpp, from their pose): a camp set to Alert here for that
// player's alarm is aimed at where they stand.
void NotePartnerPos(int player, const double pos[3]);

}  // namespace ds2coop::enemies
