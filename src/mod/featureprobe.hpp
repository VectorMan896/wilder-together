#pragma once
// Game features nothing syncs yet (issues #44-#57, from the Wikipedia feature list, 2026-12-12): a log-only probe.
//   [state]     every change of the game-state bits by name (EDSGameStateForScript: FastTravel, AreaChanging,
//               BossBattle, Subspace, TarFallRain, VRTrainingMode, TerminalOperation...), with your position, and
//               "you moved N m at once" when your position jumps (plate gates, fast travel): #45-#49.
//   [sandstorm] your world entering or leaving sandstorm weather (the weather manager's +0x6B54): #44.
//   [decoy]     each thrown hologram device the game makes (three component constructors): #50.
//   [act]       your melee strikes, kicks and throws (#55); the AED revive, rescue, death and drag states (#57).
//   [blood] blood-grenade explosives (#56); [flood] structure flooding checks (#52); [fire] damage areas dealing
//   damage and burning gimmicks (#51); [wind] wind volumes (#54). Each logs at most once per its gap.
// docs/re/world-features.md.

namespace ds2coop::featureprobe {

// Start-up thread, before hooks::EnableAll: the hologram constructors.
void Install();

// Game thread: an entity the game just built (for creatures.cpp).
void NoteEntity(void* entity);

// Game thread: 1 in a sandstorm, 0 not, -1 not known. Looked at every 2 s.
int Sandstorm();

// Game thread, each frame (the player entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);

}  // namespace ds2coop::featureprobe
