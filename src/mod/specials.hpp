#pragma once
// The tranquilliser, bola gun, maser and electric rods next to a partner (public #48, docs/re/special-weapons.md): the bola and the beam
// shown from the partner's copy, without harm, and one check per weapon. Dev edition only until it has been seen in the game.
#include <array>
#include <cstdint>

namespace ds2coop::specials {
void Install();                                        // start-up thread, before hooks::EnableAll
void Tick(void* local_entity, unsigned long long now);  // game thread, each frame
// Game thread: your last hit downed a MULE (enemies.cpp); a partner's bullet was fired here from their copy (shots.cpp).
void NoteDown(const std::array<std::uint8_t, 16>& uuid, int type, std::uint16_t attack, std::uint64_t attacker);
void NoteShot(int player, std::uint16_t gun);
}  // namespace ds2coop::specials
