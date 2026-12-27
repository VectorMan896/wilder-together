#pragma once
// The suit's dirt (mud, water, soot, blood...): read from your DSPlayerMeshPaintComponent's records, painted on the
// body with the game's own brush and flush (docs/re/suit-dirt.md). Game thread.
#include "net/dirt.hpp"

namespace ds2coop::game {

// An absent remote snapshot means wait. Local paint can persist even after a correction.
inline const net::Dirt* DirtForBody(bool room, bool connected, bool follow, const net::Dirt* remote, const net::Dirt* local) {
    if (room) return nullptr;
    return connected && !follow ? remote : local;
}

// A suit can be rebuilt with the same art resource. Only reuse the part lists
// and accumulated paint when the holder and actual paint target also survived.
struct PaintTarget {
    const void* art = nullptr;
    const void* holder = nullptr;
    const void* paint = nullptr;
    bool operator==(const PaintTarget&) const = default;
    bool Replaces(const PaintTarget& old) const { return old.art && old != *this; }
};

// The player's dirt levels. False if the component or its resource is not there (loading).
bool ReadDirt(void* player, net::Dirt* out);
// Brings the body's dirt toward `dirt`: brushes for the differences, then the game's flush. Rate limited.
void ApplyDirt(void* body, const net::Dirt& dirt, unsigned long long now);
// Every frame while your own look is hidden (you wear a character). After a change of suit the game waits, up to 30 s behind a
// black screen, for the suit's dirt layer, and that never gets ready on a hidden player: this ends the wait.
void EndSuitWait(void* player, unsigned long long now);
// A new body (or none): forget what was applied.
void ForgetDirt();

}  // namespace ds2coop::game
