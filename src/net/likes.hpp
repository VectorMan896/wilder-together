#pragma once
// Likes in co-op (docs/re/likes.md). Two small messages, sent by every player and relayed by the host. Little endian.
// The board: a player's own totals, as their save has them. Sent when they change and every kLikesRepeatMs.
//   [0] 37  [1..3] zero  [4..7] seq u32  [8..11] likes this session u32  [12..16] levels u8 x5  [17..19] zero
//   [20..59] likes u64 x5: delivery, battle, stealth, service, bridge link (what porter levels are made of)
//   [60..67] likes received u64: the total the game itself shows, another counter
// One like for one player, handled only by the target, once per event. Sent kLikeSends times, kLikeRepeatMs apart:
//   [0] 38  [1] target player (0..3)  [2..3] zero  [4..7] event u32 (the sender's counter, random start)
#include <array>
#include <cstdint>
#include <cstring>
#include <deque>
#include <numeric>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgLikes = 37, kMsgLike = 38;
inline constexpr std::size_t kLikesSize = 68, kLikeSize = 8;
inline constexpr std::uint64_t kLikesMinMs = 1000, kLikesRepeatMs = 5000, kLikeRepeatMs = 500;
inline constexpr unsigned kLikeSends = 3;
inline constexpr std::uint64_t kMaxLikes = 9999999999ull;  // the game's own cap per category
inline constexpr std::uint64_t kMaxReceived = 99999999999ull;  // and for the likes received

struct Likes {
    std::uint32_t seq = 0, session = 0;
    std::array<std::uint8_t, 5> levels{};
    std::array<std::uint64_t, 5> likes{};
    std::uint64_t received = 0;
    std::uint64_t Total() const { return std::accumulate(likes.begin(), likes.end(), std::uint64_t{0}); }
    bool SameAs(const Likes& o) const { return session == o.session && levels == o.levels && likes == o.likes && received == o.received; }
};

inline std::vector<std::uint8_t> EncodeLikes(const Likes& l) {
    std::vector<std::uint8_t> b(kLikesSize);
    b[0] = kMsgLikes;
    std::memcpy(&b[4], &l.seq, 4);
    std::memcpy(&b[8], &l.session, 4);
    std::memcpy(&b[12], l.levels.data(), 5);
    std::memcpy(&b[20], l.likes.data(), 40);
    std::memcpy(&b[60], &l.received, 8);
    return b;
}
inline bool DecodeLikes(std::span<const std::uint8_t> b, Likes* out) {
    if (b.size() != kLikesSize || b[0] != kMsgLikes || b[1] || b[2] || b[3] || b[17] || b[18] || b[19]) return false;
    Likes l;
    std::memcpy(&l.seq, &b[4], 4);
    std::memcpy(&l.session, &b[8], 4);
    std::memcpy(l.levels.data(), &b[12], 5);
    std::memcpy(l.likes.data(), &b[20], 40);
    std::memcpy(&l.received, &b[60], 8);
    if (l.received > kMaxReceived) return false;
    for (const std::uint64_t v : l.likes)
        if (v > kMaxLikes) return false;
    *out = l;
    return true;
}

inline std::vector<std::uint8_t> EncodeLike(std::uint8_t target, std::uint32_t event) {
    std::vector<std::uint8_t> b(kLikeSize);
    b[0] = kMsgLike, b[1] = target;
    std::memcpy(&b[4], &event, 4);
    return b;
}
inline bool DecodeLike(std::span<const std::uint8_t> b, std::uint8_t* target, std::uint32_t* event) {
    if (b.size() != kLikeSize || b[0] != kMsgLike || b[1] > 3 || b[2] || b[3]) return false;
    *target = b[1];
    std::memcpy(event, &b[4], 4);
    return true;
}

// At most kLikesPerMinute likes in any minute. The giver has one for each player and so does the receiver, whose minute
// is a little shorter: likes that were allowed when given may arrive closer together.
inline constexpr std::size_t kLikesPerMinute = 5;
class LikeLimit {
public:
    explicit LikeLimit(std::uint64_t window_ms = 60000) : window_(window_ms) {}
    bool Take(std::uint64_t now) {
        while (!times_.empty() && now - times_.front() >= window_) times_.pop_front();
        if (times_.size() >= kLikesPerMinute) return false;
        times_.push_back(now);
        return true;
    }

private:
    std::uint64_t window_;
    std::deque<std::uint64_t> times_;
};

// Likes earned since the co-op session began, from the save's total. Loading a save only sets where counting goes on.
class LikesEarned {
public:
    void Restart() { *this = {}; }
    void Pause() { known_ = false; }
    std::uint32_t Add(std::uint64_t total) {
        if (known_ && total > last_) earned_ += total - last_;
        known_ = true, last_ = total;
        return static_cast<std::uint32_t>(earned_ < 0xFFFFFFFFull ? earned_ : 0xFFFFFFFFull);
    }

private:
    bool known_ = false;
    std::uint64_t last_ = 0, earned_ = 0;
};

}  // namespace ds2coop::net
