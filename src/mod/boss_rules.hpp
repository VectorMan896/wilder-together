#pragma once
// The owner's two rules for one boss fought together (docs/re/boss-sync.md, section 10): it has 1.25 times its life, and a retry keeps
// the damage. Without the game, for the tests.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace ds2coop::enemies {

// Every hit on the boss of this world counts this much, once, where the game takes it off its life. What is told to the others is the
// share of life left, so nothing is counted a second time there.
inline constexpr float kCoopDamage = 1 / 1.25f;

// What a hit takes. A boss that follows the host's never dies of a hit here: it ends when the host's does (2026-12-31 00:09:34, the
// guest's fell 0.75 s before the host's).
inline float HitTaken(float amount, float life, bool follows) {
    const float less = amount * kCoopDamage;
    return follows ? std::min(less, std::max(life - 1, 0.0f)) : less;
}

inline constexpr double kSameFightM = 200;                  // a boss farther from where the last one stood is another fight
inline constexpr unsigned long long kBossRetryMs = 180000;  // from the last look at the boss to the retry's
inline constexpr float kLeastAtRetry = 0.01f;               // a retry never begins with a beaten boss

// How far the fight was when this player died in it.
struct BossMemory {
    using Key = std::array<std::uint8_t, 16>;
    Key key{};
    double pos[3] = {};
    float share = 1;             // of its life
    unsigned long long ms = 0;   // when it was last seen here; 0: never
    bool died = false;           // this player, in that fight

    bool Same(const Key& k, const double* p, unsigned long long now) const {
        return ms && now - ms < kBossRetryMs && k == key && std::hypot(p[0] - pos[0], p[1] - pos[1], p[2] - pos[2]) <= kSameFightM;
    }
    void Seen(const Key& k, const double* p, float left, unsigned long long now) {
        key = k, std::copy_n(p, 3, pos), share = left, ms = now;
    }
    void Died(unsigned long long now) {
        if (ms && now - ms < 10000) died = true;
    }
    // The boss in another player's world, who fights on while this one is out.
    void Partner(const Key& k, const double* p, float left, unsigned long long now) {
        if (died && Same(k, p, now)) share = std::min(share, left);
    }
    // A boss begins here: the share it goes on with, or -1 when this is no retry.
    float Begin(const Key& k, const double* p, unsigned long long now) {
        const float left = died && Same(k, p, now) ? std::max(share, kLeastAtRetry) : -1;
        *this = {};
        return left;
    }
};

// Whom the boss goes for, in the host's game: each player who can be a target in turn. It turns to the next one as a move begins, so that
// none is changed half-way; a player who is out of the fight is left at once.
class Attention {
public:
    static constexpr unsigned long long kTurnMs = 15000, kLongestMs = 25000;
    // `can`: a bit for each player (bit 0 the host). Returns the player's number.
    int Step(unsigned can, unsigned move_no, unsigned long long now) {
        const bool begins = move_no != move_no_;
        move_no_ = move_no;
        if (!since_) since_ = now;
        if (can >> who_ & 1 && now - since_ < (begins ? kTurnMs : kLongestMs)) return who_;
        since_ = now;
        for (int k = 1; k <= 4; ++k)
            if (can >> (who_ + k) % 4 & 1) return who_ = (who_ + k) % 4;
        return who_ = 0;
    }

private:
    int who_ = 0;
    unsigned move_no_ = 0;
    unsigned long long since_ = 0;
};

// While it goes for another player: does it face them, or still you? Only where the two stand in different directions from it.
class Facing {
public:
    void Step(const double* boss, const float* forward, const double* target, const double* you, double seconds) {
        const double to_target = Off(boss, forward, target), to_you = Off(boss, forward, you);
        const double ta = std::atan2(target[1] - boss[1], target[0] - boss[0]), ya = std::atan2(you[1] - boss[1], you[0] - boss[0]);
        if (Turn(ta - ya) < 60) return;
        if (to_target < 30) target_ += seconds;
        if (to_you < 30) you_ += seconds;
    }
    double target() const { return target_; }  // seconds
    double you() const { return you_; }
    bool Known() const { return target_ + you_ >= 5; }

private:
    static double Turn(double a) { return std::fabs(std::remainder(a, 6.283185307179586)) * 57.29577951308232; }
    static double Off(const double* from, const float* forward, const double* to) {
        return Turn(std::atan2(to[1] - from[1], to[0] - from[0]) - std::atan2(double(forward[1]), double(forward[0])));
    }
    double target_ = 0, you_ = 0;
};

}  // namespace ds2coop::enemies
