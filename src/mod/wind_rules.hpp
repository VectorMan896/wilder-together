#pragma once
// Strong wind and the oxygen mask on a partner's body (public #28, docs/re/wind-and-mask.md): the rules of the checks, as
// plain logic with no game code, so the tests can check them.
#include <cstddef>
#include <cstdint>

namespace ds2coop::wind {

// Indices in the player's animation table. The upper body plays one pose at a time; type 4 is leaning into the wind.
inline constexpr std::size_t kPower = 467, kUpperType = 431, kUpperRate = 432, kUpperHeading = 433;
inline constexpr int kLean = 4;
inline constexpr std::uint32_t kUpperOnTag = 61;  // "Basic_Upper_On": the graph plays an upper body pose

inline constexpr bool Leans(float upper_type, float power) { return static_cast<int>(upper_type) == kLean && power > 0; }

// One per character: a stretch of leaning, from its first frame. `tag`: its own graph plays the pose.
class Gust {
public:
    static constexpr unsigned long long kSettleMs = 2000;
    enum class Say { nothing, verdict };
    Say Step(bool leans, bool tag, unsigned long long now) {
        if (!leans) return since_ = 0, Say::nothing;
        if (!since_) since_ = now, seen_ = said_ = false;
        seen_ = seen_ || tag;
        if (said_ || now - since_ < kSettleMs) return Say::nothing;
        said_ = true;
        return Say::verdict;
    }
    bool Seen() const { return seen_; }

private:
    unsigned long long since_ = 0;
    bool seen_ = false, said_ = false;
};

// The mask as a player wears it: 0 none, 1 on, 2 on with its face shield open (drinking, broken, or out of power).
inline constexpr int MaskLook(bool on, bool shield_open) { return on ? shield_open ? 2 : 1 : 0; }

// One per body: true once for each look that has been wanted without a change for kSettleMs (it takes a moment to go on).
// No mask at the start is no news.
class MaskChange {
public:
    static constexpr unsigned long long kSettleMs = 4000;
    bool Step(int look, unsigned long long now) {
        if (look != want_) want_ = look, since_ = now;
        if (want_ == told_ || now - since_ < kSettleMs) return false;
        told_ = want_;
        return true;
    }

private:
    int want_ = 0, told_ = 0;
    unsigned long long since_ = 0;
};

}  // namespace ds2coop::wind
