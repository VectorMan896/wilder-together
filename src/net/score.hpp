#pragma once
// A finished order's score (docs/link-protocol.md type 35, docs/re/party-vote.md, #99): what it gave the player who
// finished it, so that everyone who played it gets the best one. Sent by every player for each order its game finishes,
// relayed by the host. Little endian:
//   [0] 35  [1] rows (0..27)  [2] grade u8  [3] damage u8 (both as in the game's record; only with rows)
//   [4..7] event u32  [8..15] order handle u64  [16..31] the order's uuid (zero: made in that save only)
//   [32..51] likes u32 x5 (before the difficulty)  [52..55] facility id u32 (0: none)  [56..59] its points f32
//   [60..61] pieces delivered u16  [62] carrier u8 (lost cargo: the guest who carried it, 1..3; 0: the sender)
//   [63] ranks (0..6)  [80..91] a line of the page each: its kind u8, its rank u8 (0..4)
//   [64..79] the record's bytes +0x30..+0x3F (time, two numbers)
//   [92..95] connection u32: what the finish added to the facility's own points, which make its stars (0..1000000)
//   [96..99] world u32: the host's world it was finished in (net/roster.hpp)
//   then 36 bytes per row, as in the game: likes i32, category i32, count i32, flags u32 (bit 0: it counts),
//   number i32, the rule's uuid
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgScore = 35;
inline constexpr std::size_t kScoreHeader = 196, kMaxRanks = 6, kMaxScoreRows = 25;
using LineValue = std::array<char,16>;
inline bool ValidLine(const LineValue& text) {
    bool end=false;
    for (char c:text) {
        if (!c) end=true;
        else if (end || !((c>='0' && c<='9') || c=='%' || c=='/' || c==' ' || c=='.' || c==',' || c==':' || c=='-')) return false;
    }
    return end;
}
inline constexpr std::uint32_t kMaxScoreLikes = 1000000;  // per category; far above any order's
inline constexpr std::uint32_t kMaxConnection = 1000000;

// Lost cargo (a handle's type, bits 32..37): an extra of the player who brought it, never shared.
inline bool LostCargo(std::uint64_t handle) { return ((handle >> 32) & 0x3F) == 7; }

struct ScoreRow {
    std::int32_t likes = 0, category = 0, count = 0;
    std::uint32_t flags = 0;
    std::int32_t number = 0;
    std::uint8_t rule[16] = {};
};
static_assert(sizeof(ScoreRow) == 36);

struct Score {
    std::uint32_t event = 0;  // set by the session
    std::uint64_t handle = 0;
    std::array<std::uint8_t, 16> uuid{};
    std::array<std::uint32_t, 5> likes{};
    std::uint32_t facility = 0;
    float points = 0;
    std::uint16_t delivered = 0;
    std::uint32_t connection = 0;  // added to the facility's points (record +8), which its level follows; not `points`, which only counts
    std::uint8_t carrier = 0;  // the guest whose lost cargo the sender's game handed in; 0: the sender's own
    std::uint8_t grade = 0, damage = 0;
    std::array<std::uint8_t, 16> numbers{};
    std::array<LineValue,kMaxRanks> values{};
    std::vector<std::array<std::uint8_t, 2>> ranks;  // of the page's lines (cargo delivered, damage, time...): kind, rank
    std::vector<ScoreRow> rows;
    std::uint32_t world = 0;  // set by the session
};

// More rows than fit: those with the most likes.
std::vector<std::uint8_t> EncodeScore(const Score& s);
bool DecodeScore(std::span<const std::uint8_t> in, Score* out);

// The better grade; with the same one, more likes in total (2026-12-27 13:46: a C with more likes replaced the host's S).
bool BetterPage(const Score& theirs, const Score& mine);

// Raises `mine` to `theirs`, never down, and returns what was missing: likes, and points and pieces for the same facility
// (or for theirs, when mine had none). The grading page's part (grade, numbers, rows) goes over as a whole, when theirs is
// the better page; `page` tells whether it did. The same score again: nothing is missing.
Score RaiseScore(Score* mine, const Score& theirs, bool* page);

// The orders whose score this player has, and what another player's score still adds. What was added is remembered with
// the order, so an order never counts twice, however late or from however many players its score comes.
class ScoreBook {
public:
    // The player finished `s` themself. A new finish of the same order takes the old one's place.
    void Finished(const Score& s, std::uint64_t now);
    // This game added more connection to its own finish of `s` later (the results screen).
    void Grew(const Score& s);

    enum class Step { wait, raised, given, in_progress, not_near, their_extra };
    struct Owed {
        Step step = Step::wait;
        Score missing;      // to add here (raised, given)
        Score best;         // for the grading page, when `page`
        bool page = false;
    };
    // `told`: when their score came. `taken`: the order is still in progress here. `near_by`: they were near when it came.
    // `me`: this player's number. Lost cargo goes whole to its carrier, however far, and to nobody else.
    Owed Take(const Score& theirs, std::uint64_t told, std::uint64_t now, bool taken, bool near_by, int me);

private:
    struct Entry {
        Score score;
        std::uint64_t at = 0;
    };
    Entry* Find(const Score& s);
    void Add(const Score& s, std::uint64_t now);
    std::vector<Entry> entries_;  // the oldest first
};

}  // namespace ds2coop::net
