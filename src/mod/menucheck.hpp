#pragma once
// Whether the menu a script opened (the route tutorial, a terminal's pages) let go again (public #5 and #66, docs/re/party-vote.md, T19).
// While it is open the game locks the input. In 21 runs the lock was never on without a page on the screen for more than 0.8 s.
namespace ds2coop::menucheck {
class Lock {
public:
    enum class Say { nothing, stuck, long_open, let_go };
    static constexpr unsigned long long kNoPageMs = 5000, kOpenMs = 120000;  // the whole tutorial took 62 s
    // Every frame. `busy`: a scene or a loading screen, which bring their own waits.
    Say Look(bool locked, bool page, bool busy, unsigned long long now) {
        if (!locked) {
            const bool was = since_ != 0;
            held_ = was ? now - since_ : 0, since_ = bare_ = 0, stuck_ = long_ = false;
            return was ? Say::let_go : Say::nothing;
        }
        if (!since_) since_ = now;
        held_ = now - since_;
        if (page || busy) bare_ = 0;
        else if (!bare_) bare_ = now;
        else if (!stuck_ && now - bare_ >= kNoPageMs) return stuck_ = true, Say::stuck;
        if (!long_ && page && held_ >= kOpenMs) return long_ = true, Say::long_open;
        return Say::nothing;
    }
    unsigned long long Held() const { return held_; }

private:
    unsigned long long since_ = 0, bare_ = 0, held_ = 0;
    bool stuck_ = false, long_ = false;
};
}  // namespace ds2coop::menucheck
