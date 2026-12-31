#pragma once
// One driver for each truck and bike (public #12; docs/re/vehicles.md, "One owner for each truck"). Every game has its own copy of a truck, so
// two players can get into the same one in the same moment. The host decides: who told it first drives, the other becomes the passenger, or
// gets off a bike.
#include <algorithm>
#include <array>
#include <cstdint>

#include "net/wheel.hpp"

namespace ds2coop::truckowner {

// Host: who drives which truck. The first to say so keeps it until it gets out, gives way, leaves or falls silent.
class Wheels {
public:
    static constexpr std::uint64_t kSilentMs = 3000;
    // `id`: the truck's name (Names), 0 while it is not known.
    void Say(int player, net::WheelState state, std::uint64_t id, std::uint64_t now) {
        if (player < 0 || player > 3) return;
        Seat& s = seats_[player];
        const bool drives = id && state == net::WheelState::drives;
        if (!drives || !s.drives || s.id != id) s.since = ++order_;
        s = {id && state != net::WheelState::none ? id : 0, drives, s.since, now};
    }
    void Leave(int player) {
        if (player >= 0 && player <= 3) seats_[player] = {};
    }
    // Per player: who drives the truck it got into (itself, or another), kWheelNobody when that is not decided.
    std::array<std::uint8_t, 4> Drivers(std::uint64_t now) {
        std::array<std::uint8_t, 4> out;
        out.fill(net::kWheelNobody);
        for (Seat& s : seats_)
            if (now - s.ms > kSilentMs) s = {};
        for (int p = 0; p < 4; ++p) {
            if (!seats_[p].id) continue;
            std::uint64_t first = ~0ull;
            for (int q = 0; q < 4; ++q)
                if (seats_[q].id == seats_[p].id && seats_[q].drives && seats_[q].since < first)
                    first = seats_[q].since, out[p] = static_cast<std::uint8_t>(q);
        }
        return out;
    }

private:
    struct Seat {
        std::uint64_t id = 0;
        bool drives = false;
        std::uint64_t since = 0, ms = 0;
    };
    std::array<Seat, 4> seats_{};
    std::uint64_t order_ = 0;
};

// Host: one name for each vehicle, whoever sits in it. Its number is no name by itself: the game counts each kind of vehicle on from the
// save, so the first one made after the copy has the same number in both games. The host knows how far it had counted when it made the copy.
class Names {
public:
    static constexpr unsigned kFirstKind = 0x0D;  // the top byte of a vehicle's number: 0x0D to 0x10
    static constexpr std::uint64_t kFindMs = 2000;
    using Next = std::array<std::uint64_t, 4>;    // per kind: the number that the next one gets

    void Copied(int player, const Next& next) { copied_[player] = next, last_[player] = {}; }
    // The host loaded an older save: what it makes now takes numbers again that a guest's world already has.
    void Rolled(const Next& next) {
        for (Next& c : copied_)
            for (std::size_t k = 0; k < c.size(); ++k) c[k] = std::min(c[k], next[k]);
    }
    // It was in the world when this player's copy was made.
    bool Shared(int player, std::uint64_t id) const {
        return !player || Before(copied_[player], id);
    }
    static bool Before(const Next& copied, std::uint64_t id) {
        const auto kind = static_cast<std::size_t>(id >> 56) - kFirstKind;
        return kind < 4 && (id & 0x1FFFFFFFFFFull) < copied[kind];
    }
    // A guest's own, or one that this player's copy of the world does not have. Without a copy nothing is known.
    bool New(int player, std::uint64_t name) const { return name >> 41 & 7 || (copied_[player] != Next{} && !Before(copied_[player], name)); }
    static std::uint64_t MadeBy(int player, std::uint64_t id) { return id | std::uint64_t(player + 1) << 41; }
    // Two vehicles for certain. A number is the same in every copy of a world (the check truck-key, 2026-12-31 00:55:57), so only names count.
    static bool Another(std::uint64_t a, std::uint64_t b) { return a && b && a != b; }
    // 0 while it is not known. One that is only shown for another player is what that player drove last, as it was when this one got in:
    // that player may take another one meanwhile.
    std::uint64_t Of(int player, const net::WheelSay& s, std::uint64_t now) {
        Seat& seat = seats_[player];
        if (s.state == net::WheelState::none) return seat = {}, 0;
        if (!seat.since || seat.of != s.of || seat.id != s.id) seat = {s.of, s.id, 0, now ? now : 1};
        if (s.of == net::kWheelNamed) seat.name = s.id;
        else if (!s.of) seat.name = Shared(player, s.id) ? s.id : MadeBy(player, s.id);
        else if (!seat.name && s.of != player + 1 && now - seat.since <= kFindMs) seat.name = last_[s.of - 1].At(now);
        if (Last& last = last_[player]; seat.name && s.state == net::WheelState::drives && last.name != seat.name) last = {seat.name, last.name, now};
        return seat.name;
    }
    void Leave(int player) { seats_[player] = {}, last_[player] = {}; }
    void Forget() { seats_ = {}, last_ = {}; }  // not the copies
    // The host's world was loaded again. What a guest made keeps its name; one of the host's may be gone, and its number given again.
    void Loaded() {
        seats_ = {};
        for (Last& last : last_)
            if (!(last.name >> 41 & 7)) last = {};
    }

private:
    struct Seat {
        std::uint8_t of = 0;
        std::uint64_t id = 0, name = 0, since = 0;
    };
    // What a player drove last. One who has just changed to another: whoever is heard of now got into the one before, for the new one is
    // shown to nobody yet.
    struct Last {
        std::uint64_t name = 0, before = 0, since = 0;
        std::uint64_t At(std::uint64_t now) const { return before && now - since <= 1000 ? before : name; }
    };
    std::array<Next, 4> copied_{};
    std::array<Seat, 4> seats_{};
    std::array<Last, 4> last_{};
};

// Host, game thread: this guest gets a copy of the world that was made when the game had counted so far.
void Copied(int player, const Names::Next& next);
// Game thread, each frame while the world stands. `mine`: the vehicle you are in (world and seq are filled in here). `check`: host: a guest
// got into a vehicle of its own copy of the world; `shared`: this world has it too. Returns who drives per player, as Wheels::Drivers.
std::array<std::uint8_t, 4> Tick(net::WheelSay mine, void (*check)(int player, const net::WheelSay&, bool shared), std::uint64_t now);
// The name of a vehicle of this world for all players, by its number; 0 while it is not known. Game thread, as the next two.
std::uint64_t Name(std::uint64_t id);
// Your own vehicle of this name is not in the world of some player who is here: it was made since.
bool New(std::uint64_t name);
// Guest: another copy of the host's world is being loaded: no vehicle has a name until that one stands and Count has run.
void Loads();
bool Waits();
// Guest: a new copy of the host's world stands here. Count: each frame while a world stands, it reads how far the game had counted in it.
void Arrived();
void Count();
// Nobody is connected: what was said about the trucks goes.
void Reset();
// The world goes, a load. AfterLoad: each frame while a world stands, before Tick.
void WorldGone();
void AfterLoad();

}  // namespace ds2coop::truckowner
