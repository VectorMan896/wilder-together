#pragma once
// A guest's visit in the host's world, step by step (docs/re/join-leave.md): plain logic the tests can check.
//   off -> asking -> unpacking -> ready -> loading -> here -> leaving -> off
// `held`: from just before the host's world is loaded until the player's own world or the title stands again. While held no save of
// this game reaches a file (saves::Hold), so whatever goes wrong costs the player nothing.
#include <cstdint>

namespace ds2coop::visit {

enum class State : std::uint8_t { off, asking, unpacking, ready, loading, here, leaving };
enum class Action : std::uint8_t { none, ask, stop_asking, load, arrive, to_title, release, give_up };

inline constexpr std::uint64_t kLinkMs = 60000;   // a lost line this long ends the visit
inline constexpr std::uint64_t kBeginMs = 20000;  // a load that has not begun by then does not
inline constexpr std::uint64_t kQuietMs = 2000;
inline constexpr int kTries = 3;

struct Seen {
    std::uint64_t now = 0;
    bool want = false;     // the player chose to visit, and is a guest in a session
    bool linked = false;   // the host is connected
    bool world = false;    // a world stands here and can be played
    bool free = false;     // and no scene plays
    bool busy = false;     // the game saves or loads
    bool title = false;    // the title screen
    bool block = false;    // the host's world came
    int unpacked = 0;      // 1 good, -1 damaged
    bool began = false;    // the load of the host's world began
    bool failed = false;   // it went on without the host's world
    bool file = false;     // a save file was loaded since the visit began
    bool again = false;    // "load the last save", after a death too: the host's world as it is now
    std::uint32_t host = 0, copy = 0;  // the world the host plays, the one that came
};

struct Visit {
    State state = State::off;
    std::uint64_t since = 0, unlinked = 0, quiet = 0, asked = 0;
    std::uint32_t loaded = 0;  // the world that stands here, 0: the player's own
    bool held = false;
    bool left = false;         // it could not be loaded: not asked again until they join anew
    bool gone = false;         // leaving: the visited world was seen to go
    int tries = 0;

    Action Step(const Seen& s) {
        if (!s.want) left = false, tries = 0;
        if (s.linked) unlinked = 0;
        else if (!unlinked) unlinked = s.now;
        const bool over = !s.want || (unlinked && s.now - unlinked >= kLinkMs);
        if (held && state != State::leaving) {
            // Their own save, or the title from the game's menu. The title says nothing while the host's world loads. Still joined, they
            // come back from there: two joined games in two worlds share nothing right (2026-12-28 18:46). Home is by leaving the session.
            if (s.file || (s.title && state != State::loading)) return Leave(s, true);
            if (over && state != State::loading) return Leave(s, false);
            if (state == State::here && ((s.linked && s.host && s.host != loaded) || s.again)) return Go(State::asking, s), Action::ask;
        }
        switch (state) {
            case State::off:
                if (!s.want || left || !s.linked || !s.host || !s.world) return Action::none;
                return Go(State::asking, s), Action::ask;
            case State::asking:
                if (over) return Go(State::off, s), Action::stop_asking;
                if (s.block) Go(State::unpacking, s);
                return Action::none;
            case State::unpacking:
                if (s.unpacked > 0) Go(State::ready, s);
                if (s.unpacked < 0) return Again(s);
                return Action::none;
            case State::ready:
                if (over) return Go(State::off, s), Action::none;
                if (!s.linked || !s.host) return Action::none;
                if (s.host != s.copy) return Go(State::asking, s), Action::ask;  // the host went on to another
                if (s.busy) return Action::none;
                if (!(s.world && s.free) && !(held && s.now - since >= kBeginMs)) return Action::none;  // dead on the ground: no world
                held = true;
                return Go(State::loading, s), Action::load;
            case State::loading:
                if (s.failed) return Leave(s, false);
                if (!s.began) {
                    if (s.now - since < kBeginMs) return Action::none;
                    if (loaded) return Leave(s, false);
                    held = false;  // nothing was loaded: their own world still stands
                    // Even the last attempt called KeepInMemory and switched receipts.
                    // Release them exactly once before suppressing further retries.
                    if (++tries >= kTries) tries = 0, left = true;
                    return Go(State::off, s), Action::release;
                }
                if (s.busy || !s.world || s.now - since < kQuietMs) return Action::none;
                // Even an obsolete copy is a foreign world. A later no-start must
                // take the title path before restoring writes.
                loaded = s.copy;
                if (over) return Leave(s, false);
                if (s.linked && s.host && s.host != s.copy) return Go(State::asking, s), Action::ask;
                tries = 0;
                return Go(State::here, s), Action::arrive;
            case State::here: return Action::none;
            case State::leaving: break;
        }
        // Leaving. The save files are open again only when the visited world is surely gone.
        if (!s.world) gone = true;
        const bool out = !s.busy && (s.title || (s.file && gone && s.world));
        if (!out) quiet = 0;
        else if (!quiet) quiet = s.now;
        else if (s.now - quiet >= kQuietMs) return held = false, loaded = 0, Go(State::off, s), Action::release;
        if (s.title || s.file || s.busy || (asked && s.now - asked < 30000)) return Action::none;
        return asked = s.now, Action::to_title;
    }

private:
    void Go(State to, const Seen& s) { state = to, since = s.now; }
    Action Leave(const Seen& s, bool on_the_way) {
        Go(State::leaving, s);
        quiet = 0, gone = false, asked = on_the_way ? s.now : 0;
        return Action::none;
    }
    Action Again(const Seen& s) { return ++tries < kTries ? (Go(State::asking, s), Action::ask) : GiveUp(s); }
    Action GiveUp(const Seen& s) {
        tries = 0, left = true;
        if (held) return Leave(s, false);
        return Go(State::off, s), Action::give_up;
    }
};

}  // namespace ds2coop::visit
