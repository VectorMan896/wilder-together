#pragma once
// Another player's walked path, cut into the pieces the game's footprint trail takes (docs/re/footprints.md). No game calls here.
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

namespace ds2coop::footprints {

// A point of a path as the game keeps it. `kind` 0: on foot, the only kind that leaves footprints among those used here.
struct Point {
    float pos[3] = {};
    std::uint16_t unused = 0, kind = 0;
};
static_assert(sizeof(Point) == 16);

inline constexpr double kStep = 5;            // m between two points (the game's own paths: 10)
inline constexpr std::size_t kPiece = 9;      // points in a piece: 40 m
inline constexpr double kJump = 15;           // m in one frame: a teleport or a respawn, not a walk
inline constexpr unsigned long long kGapMs = 2000;  // not seen walking for this long: another path
inline constexpr unsigned kPieces = 250;      // kept for each player, about 10 km: the oldest goes first

// The game numbers its own paths from 0, 24 bits. Ours are at the far end: F00000 + slot and piece.
inline constexpr std::uint32_t PathId(int slot, unsigned piece) {
    return 0xF00000u | static_cast<std::uint32_t>(slot & 0xF) << 8 | (piece % kPieces);
}
inline constexpr int SlotOfPath(std::uint32_t id) {  // -1: not ours. The game keeps the tile in the top 8 bits.
    return (id & 0xFFF000u) == 0xF00000u ? static_cast<int>(id >> 8 & 0xF) : -1;
}

class Walk {
public:
    // Where the player is now, on foot. A piece when one is finished.
    std::optional<std::vector<Point>> At(const double pos[3], unsigned long long now) {
        std::optional<std::vector<Point>> done;
        if (!points_.empty() && (now - seen_ > kGapMs || Far(pos, last_) > kJump)) done = End();
        seen_ = now;
        for (int i = 0; i < 3; ++i) last_[i] = pos[i];
        if (!points_.empty()) {
            const Point& p = points_.back();
            const double at[3] = {p.pos[0], p.pos[1], p.pos[2]};
            if (Far(pos, at) < kStep) return done;
        }
        points_.push_back({{static_cast<float>(pos[0]), static_cast<float>(pos[1]), static_cast<float>(pos[2])}});
        if (points_.size() < kPiece) return done;
        done = points_;  // the next piece begins where this one ends
        points_ = {points_.back()};
        return done;
    }
    // The walk is over (they got into a vehicle): what there is of it, if that is a path at all.
    std::optional<std::vector<Point>> End() {
        std::optional<std::vector<Point>> done;
        if (points_.size() >= 2) done = std::move(points_);
        points_.clear();
        return done;
    }
    void Clear() { points_.clear(); }

private:
    static double Far(const double a[3], const double b[3]) { return std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]); }
    std::vector<Point> points_;
    double last_[3] = {};
    unsigned long long seen_ = 0;
};

}  // namespace ds2coop::footprints
