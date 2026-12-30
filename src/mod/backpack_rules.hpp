#pragma once
// The backpack taken off (public #53, docs/re/backpack-drop.md): the rules, as plain logic with no game code, so the
// tests can check them.
#include <algorithm>
#include <cmath>

#include "net/backpack.hpp"

namespace ds2coop::backpack {

// The owner's side: whether it stands in the world by itself. `detached`: the game's own mark (DSBackpackComponent
// +0x211); `parent`: what its entity hangs on. On a vehicle's rack it hangs on the vehicle: that is not "off" here.
inline constexpr bool StandsAlone(bool detached, const void* parent) { return detached && !parent; }

// The other side: where a copy's backpack belongs. Only its own player's newest message puts it down: with nobody
// connected in that slot, for a test copy of yourself, or in the private room (where the gear is hidden), it is on the
// body's back. Where that player walks does not matter. A session that ends, a player who leaves, loads or goes to the
// other continent: their body is removed, and its backpack, still the body's own child, goes with it.
inline bool PutDown(const net::Backpack& look, bool theirs, bool in_room) { return theirs && !in_room && look.place.off; }

enum class Step {
    none,
    put_down,  // it has the wrong mover: give it the fixed one, then the place
    move,      // it stands, but not where it should
    put_back,  // on the body's back again
};

// What to do this frame. `fixed`: its mover is the fixed one now; `ours`: we put this very entity down (the game also
// fixes one it puts to sleep: left alone); `there`: it stands at the wanted place.
inline constexpr Step Next(bool down, bool fixed, bool ours, bool there) {
    if (!down) return ours ? Step::put_back : Step::none;
    if (!fixed || !ours) return Step::put_down;
    return there ? Step::none : Step::move;
}

// The place comes at most 4 times a second, and only when it moved 2 cm: a floating backpack moved in steps (the owner, 2026-12-28). So it
// glides from where it is shown to each new place, in the time since the last one came.
class Glide {
    net::BackpackPlace from_, to_, at_;
    unsigned long long start_ = 0, span_ = 0;
public:
    const net::BackpackPlace& At(const net::BackpackPlace& want, unsigned long long now) {
        const bool same = std::equal(want.pos, want.pos + 3, to_.pos) && std::equal(want.rot, want.rot + 9, to_.rot);
        if (!want.off || !to_.off || std::hypot(want.pos[0] - at_.pos[0], want.pos[1] - at_.pos[1], want.pos[2] - at_.pos[2]) > 1.0) {
            at_ = from_ = to_ = want, start_ = now, span_ = 0;  // put down, or carried elsewhere
        } else if (!same) {
            span_ = std::clamp(now - start_, 250ull, 1000ull), start_ = now;
            from_ = at_, to_ = want;
        }
        const double k = span_ ? std::min(1.0, static_cast<double>(now - start_) / span_) : 1.0;
        if (k >= 1.0) return at_ = to_;
        for (int i = 0; i < 3; ++i) at_.pos[i] = from_.pos[i] + (to_.pos[i] - from_.pos[i]) * k;
        float* r = at_.rot;
        for (int i = 0; i < 9; ++i) r[i] = static_cast<float>(from_.rot[i] + (to_.rot[i] - from_.rot[i]) * k);
        const auto unit = [](float* v) {
            const float n = std::hypot(v[0], v[1], v[2]);
            if (n > 0) v[0] /= n, v[1] /= n, v[2] /= n;
        };
        unit(r);  // square again: the second axis off the first, the third from both
        const float d = r[0] * r[3] + r[1] * r[4] + r[2] * r[5];
        for (int i = 0; i < 3; ++i) r[3 + i] -= d * r[i];
        unit(r + 3);
        r[6] = r[1] * r[5] - r[2] * r[4], r[7] = r[2] * r[3] - r[0] * r[5], r[8] = r[0] * r[4] - r[1] * r[3];
        return at_;
    }
};

}  // namespace ds2coop::backpack
