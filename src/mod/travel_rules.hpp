#pragma once
// "Travel together?" (public #22, docs/re/fast-travel.md): the rules, with no game code, so the tests can check them.
#include <array>
#include <cstdint>

namespace ds2coop::travel {

using Ms = unsigned long long;
using Key = std::array<std::uint8_t, 16>;

// What the players tell each other (world event kind 10, its flag). guid: the ship's anchor point for `arrived`, else byte 0 the traveller.
enum Step : std::uint8_t { leaves = 0, arrived = 1, comes = 2, joined = 3, gone = 4 };

// Your own trip: from the game's start of it until you walk freely for 2 s. Behind a trip with the ship the game puts you in the
// private room first: you have arrived once you are out of it.
class Trip {
public:
    static constexpr Ms kFreeMs = 2000, kLongestMs = 20 * 60 * 1000;
    enum class Now { nothing, arrived, given_up };
    void Begin(Ms now) { on_ = true, since_ = now, free_ = 0; }
    bool On() const { return on_; }
    Now Tick(bool running, bool free, Ms now) {
        if (!on_) return Now::nothing;
        if (now - since_ > kLongestMs) return on_ = false, Now::given_up;
        if (running || !free) return free_ = 0, Now::nothing;
        if (!free_) free_ = now;
        if (now - free_ < kFreeMs) return Now::nothing;
        on_ = false;
        return Now::arrived;
    }

private:
    bool on_ = false;
    Ms since_ = 0, free_ = 0;
};

// Another player's trip, as you are asked about it. Nothing happens without a yes; no answer is a no.
class Invite {
public:
    static constexpr Ms kAskMs = 60000, kWaitMs = 20 * 60 * 1000, kLandMs = 120000;
    enum class State { none, asked, coming, going };
    enum class Now { nothing, go, given_up };

    // Another trip does not take the place of one you said yes to.
    bool Offer(int player, Ms now) {
        if (state_ == State::coming || state_ == State::going) return false;
        player_ = player, state_ = State::asked, since_ = now, there_ = false;
        return true;
    }
    bool Yes(Ms now) {
        if (state_ != State::asked) return false;
        state_ = State::coming, since_ = now;
        return true;
    }
    // Also takes a yes back, until you are on your way.
    bool No() {
        if (state_ != State::asked && state_ != State::coming) return false;
        state_ = State::none;
        return true;
    }
    void Arrived(int player) { if (state_ != State::none && player == player_) there_ = true; }
    void Lost(int player) { if (state_ != State::going && player == player_) state_ = State::none; }  // they left the session, or their trip did not end
    void Drop() { state_ = State::none; }
    // `can`: you can go to them now (both walk freely, and they stand on something your world has too).
    Now Tick(bool can, Ms now) {
        if (state_ == State::asked && now - since_ > kAskMs) state_ = State::none;
        if (state_ == State::coming && now - since_ > kWaitMs) return state_ = State::none, Now::given_up;
        if (state_ != State::coming || !there_ || !can) return Now::nothing;
        state_ = State::going, since_ = now;
        return Now::go;
    }
    State Is() const { return state_; }
    bool There() const { return there_; }
    int Player() const { return player_; }
    Ms Since() const { return since_; }

private:
    State state_ = State::none;
    int player_ = -1;
    Ms since_ = 0;
    bool there_ = false;
};

// The ship lies where each world has it: a guest's copy may have it at another place, and who followed onto its deck would fall.
// Its size is not known: 150 m from its anchor point is off it.
inline constexpr double kOffShip = 150;
inline bool GroundIsShared(const Key& their_ship, const Key& my_ship, double metres_from_their_ship) {
    return their_ship == Key{} || their_ship == my_ship || metres_from_their_ship > kOffShip;
}

inline constexpr double kTogether = 50;  // this close some seconds after the arrival: you travelled together

}  // namespace ds2coop::travel
