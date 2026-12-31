#pragma once
// The rules of the materials kept in stations, without the game (stationstock.cpp, stationprobe.cpp).
#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <span>

namespace ds2coop::stock {

using Amounts = std::array<std::uint64_t, 6>;
using Times = std::array<std::int64_t, 6>;

inline bool Box(std::uint32_t type) {
    return type == 0x202 || type == 0x203 || type == 0x402 || type == 0x403;
}

struct Reading {
    Amounts amounts{};
    Times produced{};
    std::uint8_t level = 0;
    bool operator==(const Reading&) const = default;
};

enum class Change { initial, unchanged, production, unlock, spent, added, mixed };
inline Change Changed(const Reading* before, const Reading& after) {
    if (!before) return Change::initial;
    if (before->level != after.level) return Change::unlock;
    if (before->produced != after.produced) return Change::production;
    bool less = false, more = false;
    for (unsigned i = 0; i < 6; ++i) {
        less |= before->amounts[i] > after.amounts[i];
        more |= before->amounts[i] < after.amounts[i];
    }
    return less && more ? Change::mixed : less ? Change::spent : more ? Change::added : Change::unchanged;
}

// What a box's six numbers are after `give` was added in the game's way: cut at `most`, but never less than before; a locked material is left out.
inline Amounts Added(const Amounts& now, const Amounts& give, const Amounts& most, const std::array<bool, 6>& locked) {
    Amounts out = now;
    for (unsigned i = 0; i < 6; ++i)
        if (!locked[i] && most[i] > now[i]) out[i] += std::min(give[i], most[i] - now[i]);
    return out;
}

// What a menu that led from `before` to `after` really took and gave, by the picks that say they took `take`. The rest of the change is what went in,
// cut at the station's limit already: a recycled vehicle's materials were in the record, and no pick said so (2026-12-31 11:15:44).
inline void Really(const Amounts& before, const Amounts& after, Amounts& take, Amounts& give) {
    for (unsigned i = 0; i < 6; ++i) {
        const std::uint64_t had = before[i], has = after[i] + take[i];
        give[i] = has > had ? has - had : 0;
        if (has < had) take[i] += had - has;
    }
}

// One order on the host's record, all or nothing (docs/re/stations-sync.md). `now` is the record's six amounts, `undo` those of the copies
// that picks still open in the host's own menu would write back: each is changed by the same, so an Undo there gives nothing back and
// takes nothing away. What is there to take is the least of them all: a delivery the host has not confirmed is not to be had yet.
// `add` puts the given materials in the game's way (its limit, its unlocks), after what is taken made room. `give` went in whole at the guest: if
// it does not here, somebody else filled the station meanwhile, and nothing is done.
template <class Add>
bool Settle(std::uint64_t* now, std::span<std::uint64_t* const> undo, const Amounts& take, const Amounts& give, Add add) {
    Amounts before, least, room;
    std::copy_n(now, 6, before.begin());
    least = before;
    for (const std::uint64_t* u : undo)
        for (unsigned i = 0; i < 6; ++i) least[i] = std::min(least[i], u[i]);
    for (unsigned i = 0; i < 6; ++i) room[i] = now[i] = before[i] - std::min(take[i], least[i]);
    if (give != Amounts{}) add(give);
    bool ok = true;
    for (unsigned i = 0; i < 6; ++i) ok &= now[i] == room[i] + give[i] && take[i] <= least[i] + give[i];
    for (unsigned i = 0; i < 6; ++i) {
        now[i] = ok ? before[i] + give[i] - take[i] : before[i];
        if (ok)
            for (std::uint64_t* u : undo) u[i] += give[i] - take[i];  // wraps down as well as up: never below 0, see `least`
    }
    return ok;
}

// What guests' orders changed since the host's last save. When the host loads that save again, the guests stay in the world as it was, with what they
// made: their part is put in again.
class Ledger {
public:
    using Net = std::array<std::int64_t, 6>;
    void Note(std::uint32_t station, const Amounts& take, const Amounts& give) {
        for (unsigned i = 0; i < 6; ++i) since_[station][i] += static_cast<std::int64_t>(give[i]) - static_cast<std::int64_t>(take[i]);
    }
    void Saved() { since_ = owed_; }  // all but what the running world itself lacks still
    void Loaded() { owed_ = since_; }
    void Paid(std::uint32_t station) { owed_.erase(station); }
    void Forget() { since_.clear(), owed_.clear(); }
    const std::map<std::uint32_t, Net>& Owed() const { return owed_; }

private:
    std::map<std::uint32_t, Net> since_, owed_;
};
inline Amounts With(const Amounts& now, const Ledger::Net& net) {
    Amounts out;
    for (unsigned i = 0; i < 6; ++i) out[i] = static_cast<std::uint64_t>(std::max<std::int64_t>(0, static_cast<std::int64_t>(now[i]) + net[i]));
    return out;
}

// The host's desk: an order is done once, however often it comes. A guest's serials only grow.
template <class Answer>
class Desk {
public:
    enum class What { fresh, again, old };
    What Look(std::uint32_t serial, Answer* last) const {
        if (serial > serial_) return What::fresh;
        if (serial < serial_ || !serial) return What::old;
        *last = answer_;
        return What::again;
    }
    void Done(std::uint32_t serial, const Answer& a) { serial_ = serial, answer_ = a; }
    std::uint32_t Serial() const { return serial_; }

private:
    std::uint32_t serial_ = 0;
    Answer answer_{};
};

}  // namespace ds2coop::stock
