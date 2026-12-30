#pragma once
// The rules of the shared animals without the game (docs/re/animals.md).
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <set>

#include "net/events.hpp"

namespace ds2coop::animals {

// DSAnimalComponent +0x1A0, kept by the game per animal: 1 dead, 0x40 being caught, 0x200 made into cargo, 0x1000 one an order wants.
inline constexpr std::uint32_t kDead = 1, kInHands = 0x40, kCaught = 0x200, kOrder = 0x1000;

enum class Step : std::uint8_t { seen = 0, caught = 1 };
// What a catch became: ordinary cargo with a number of this save, cargo of an order (every player has that order's own animal), or no
// new piece was found.
enum class Cargo : std::uint8_t { ordinary = 0, order = 1, unknown = 2 };

struct Animal {
    std::uint32_t id = 0;    // the content id of the place it comes from
    std::uint8_t type = 0;   // 1 kangaroo ... 10 lyrebird
    std::int32_t colour = 0;
    double pos[3] = {};
};

inline net::WorldEvent ToEvent(const Animal& a, Step step, Cargo cargo) {
    net::WorldEvent e;
    e.kind = net::EventKind::animal, e.flag = static_cast<std::uint8_t>(step);
    std::memcpy(e.guid.data(), &a.id, 4);
    e.guid[4] = a.type, e.guid[5] = static_cast<std::uint8_t>(cargo);
    std::memcpy(e.guid.data() + 8, &a.colour, 4);
    std::memcpy(e.pos, a.pos, sizeof(e.pos));
    return e;
}
inline bool FromEvent(const net::WorldEvent& e, Animal* a, Step* step, Cargo* cargo) {
    if (e.kind != net::EventKind::animal || e.flag > 1 || e.guid[5] > 2) return false;
    std::memcpy(&a->id, e.guid.data(), 4);
    a->type = e.guid[4];
    std::memcpy(&a->colour, e.guid.data() + 8, 4);
    std::memcpy(a->pos, e.pos, sizeof(a->pos));
    *step = static_cast<Step>(e.flag), *cargo = static_cast<Cargo>(e.guid[5]);
    return a->id != 0 && a->type != 0;
}

inline Cargo CargoOf(std::uint64_t link) {
    return !link ? Cargo::unknown : (((link >> 32) & 0x3F) == 7 && (link & 0x10000000u)) ? Cargo::ordinary : Cargo::order;
}

// What a player here does with the animal another one caught.
enum class Do { remove, wait, leave };
inline Do Decide(const Animal& caught, Cargo cargo, std::uint8_t type_here, std::uint32_t flags_here) {
    if (cargo != Cargo::ordinary || caught.type != type_here || (flags_here & kOrder)) return Do::leave;
    return (flags_here & kInHands) ? Do::wait : Do::remove;  // you are catching it yourself: not out of your hands
}

// Whether the same animals live in both games: each of the other's, looked for here while you stand near its place.
class Compare {
public:
    void Note(std::uint32_t id, bool here) {
        if (here) same_.insert(id), other_.erase(id);
        else if (!same_.contains(id)) other_.insert(id);
    }
    // After three animals: the same if at most one in five is missing (one may not be loaded yet).
    std::optional<bool> Same() const {
        if (same_.size() + other_.size() < 3) return {};
        return other_.size() * 4 <= same_.size();
    }
    std::size_t same() const { return same_.size(); }
    std::size_t other() const { return other_.size(); }

private:
    std::set<std::uint32_t> same_, other_;
};

}  // namespace ds2coop::animals
