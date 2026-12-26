#pragma once
// A wide log-only watch for the solo "use everything" test (2026-12-12), to plan what is synced next:
//   [feed]    every line the game itself adds to the left feed (the info log ring 0x1625DC0): "camp cleared",
//             deliveries, cargo, facilities (#45 and the like). The mod's own co-op lines are marked "(ours)".
//   [marker]  the map marker manager's 30 categories every 2 s: each count change, and each new marker's class and a
//             position read from it (X-button markers, delivery routes, other players' online markers), to plan
//             partners' markers and shared routes on the map.
//   [wear]    every cargo piece within 60 m whose case / contents wear changes (bullets, falls, timefall, repair
//             spray), with its id, name code, state, carrier type and position: to plan container damage sync.
// Reads only, except the feed hook (call-through; it lets the mod's own lines show in more game states). docs/re/world-log.md.

namespace ds2coop::worldlog {

// Start-up thread, before hooks::EnableAll.
void Install();
// Game thread, each frame (your entity, or null).
void Tick(void* local_entity, unsigned long long now_ms);
// The mod's own feed lines are posted inside this (so the hook can tell them apart).
struct OwnLine {
    OwnLine();
    ~OwnLine();
};

}  // namespace ds2coop::worldlog
