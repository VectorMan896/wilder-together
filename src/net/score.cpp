#include "net/score.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace ds2coop::net {

std::vector<std::uint8_t> EncodeScore(const Score& s) {
    std::vector<ScoreRow> rows = s.rows;
    if (rows.size() > kMaxScoreRows) {
        std::stable_sort(rows.begin(), rows.end(), [](const ScoreRow& a, const ScoreRow& b) { return a.likes > b.likes; });
        rows.resize(kMaxScoreRows);
    }
    std::vector<std::uint8_t> m(kScoreHeader + rows.size() * sizeof(ScoreRow));
    m[0] = kMsgScore, m[1] = static_cast<std::uint8_t>(rows.size()), m[2] = s.grade, m[3] = s.damage;
    std::memcpy(&m[4], &s.event, 4);
    std::memcpy(&m[8], &s.handle, 8);
    std::memcpy(&m[16], s.uuid.data(), 16);
    std::memcpy(&m[32], s.likes.data(), 20);
    std::memcpy(&m[52], &s.facility, 4);
    std::memcpy(&m[56], &s.points, 4);
    std::memcpy(&m[60], &s.delivered, 2);
    m[62] = s.carrier, m[63] = static_cast<std::uint8_t>(std::min(s.ranks.size(), kMaxRanks));
    for (std::size_t i = 0; i < m[63]; ++i) std::memcpy(&m[80 + i * 2], s.ranks[i].data(), 2);
    std::memcpy(&m[64], s.numbers.data(), 16);
    std::memcpy(&m[92], &s.connection, 4);
    std::memcpy(&m[96], &s.world, 4);
    for (std::size_t i=0;i<m[63];++i)
        if (ValidLine(s.values[i])) std::memcpy(&m[100+i*16],s.values[i].data(),16);
    if (!rows.empty()) std::memcpy(&m[kScoreHeader], rows.data(), rows.size() * sizeof(ScoreRow));
    return m;
}

bool DecodeScore(std::span<const std::uint8_t> in, Score* out) {
    if (in.size() < kScoreHeader || in[0] != kMsgScore || in[1] > kMaxScoreRows || in[63] > kMaxRanks ||
        in.size() != kScoreHeader + in[1] * sizeof(ScoreRow))
        return false;
    Score s;
    s.grade = in[2], s.damage = in[3];
    std::memcpy(&s.event, &in[4], 4);
    std::memcpy(&s.handle, &in[8], 8);
    std::memcpy(s.uuid.data(), &in[16], 16);
    std::memcpy(s.likes.data(), &in[32], 20);
    std::memcpy(&s.facility, &in[52], 4);
    std::memcpy(&s.points, &in[56], 4);
    std::memcpy(&s.delivered, &in[60], 2);
    s.carrier = in[62];
    std::memcpy(s.numbers.data(), &in[64], 16);
    std::memcpy(&s.connection, &in[92], 4);
    std::memcpy(&s.world, &in[96], 4);
    if (!std::isfinite(s.points) || s.points < 0 || s.points > 1e6f || s.grade > 15 || s.damage > 100 || s.carrier > 3 ||
        s.connection > kMaxConnection)
        return false;
    for (const std::uint32_t l : s.likes)
        if (l > kMaxScoreLikes) return false;
    for (std::size_t i=0;i<kMaxRanks;++i) {
        std::memcpy(s.values[i].data(),&in[100+i*16],16);
        if (!ValidLine(s.values[i]) || (i>=in[63] && s.values[i][0])) return false;
    }
    s.ranks.resize(in[63]);
    for (std::size_t i = 0; i < s.ranks.size(); ++i) {
        std::memcpy(s.ranks[i].data(), &in[80 + i * 2], 2);
        if (s.ranks[i][1] > 4) return false;
    }
    s.rows.resize(in[1]);
    if (in[1]) std::memcpy(s.rows.data(), &in[kScoreHeader], in[1] * sizeof(ScoreRow));
    for (const ScoreRow& r : s.rows)
        if (r.likes < 0 || r.likes > static_cast<std::int32_t>(kMaxScoreLikes) || r.category < 0 || r.category > 15) return false;
    *out = std::move(s);
    return true;
}

bool BetterPage(const Score& theirs, const Score& mine) {
    const auto total = [](const Score& s) { return std::accumulate(s.likes.begin(), s.likes.end(), std::uint64_t{0}); };
    return theirs.grade != mine.grade ? theirs.grade > mine.grade : total(theirs) > total(mine);
}

Score RaiseScore(Score* mine, const Score& theirs, bool* page) {
    *page = !theirs.rows.empty() && BetterPage(theirs, *mine);
    if (*page) mine->grade = theirs.grade, mine->damage = theirs.damage, mine->numbers = theirs.numbers, mine->rows = theirs.rows, mine->ranks = theirs.ranks, mine->values=theirs.values;
    Score missing;
    for (std::size_t c = 0; c < mine->likes.size(); ++c) {
        const std::uint32_t best = std::max(mine->likes[c], theirs.likes[c]);
        missing.likes[c] = best - mine->likes[c], mine->likes[c] = best;
    }
    if (!mine->facility) mine->facility = theirs.facility;
    if (theirs.facility && mine->facility == theirs.facility) {
        missing.facility = theirs.facility;
        missing.points = std::max(0.0f, theirs.points - mine->points);
        missing.delivered = static_cast<std::uint16_t>(std::max(0, theirs.delivered - mine->delivered));
        missing.connection = std::max(theirs.connection, mine->connection) - mine->connection, mine->connection += missing.connection;
        mine->points = std::max(mine->points, theirs.points), mine->delivered = std::max(mine->delivered, theirs.delivered);
    }
    return missing;
}

namespace {
constexpr std::uint64_t kSameRunMs = 120000;  // finished here this close to when theirs came: the same hand-in
constexpr std::uint64_t kWaitMs = 60000;      // for this game to finish the order too (a player in a menu finishes later)
constexpr std::size_t kMaxOrders = 256;
}  // namespace

ScoreBook::Entry* ScoreBook::Find(const Score& s) {
    const auto it = std::find_if(entries_.begin(), entries_.end(),
                                 [&](const Entry& e) { return e.score.handle == s.handle && e.score.uuid == s.uuid; });
    return it == entries_.end() ? nullptr : &*it;
}

void ScoreBook::Add(const Score& s, std::uint64_t now) {
    std::erase_if(entries_, [&](const Entry& e) { return e.score.handle == s.handle && e.score.uuid == s.uuid; });
    if (entries_.size() >= kMaxOrders) entries_.erase(entries_.begin());
    entries_.push_back({s, now});
}

void ScoreBook::Finished(const Score& s, std::uint64_t now) {
    if (s.uuid != std::array<std::uint8_t, 16>{}) Add(s, now);  // an order of this save only is never matched
}

void ScoreBook::Grew(const Score& s) {
    if (Entry* e = Find(s); e && e->score.facility == s.facility) e->score.connection = std::max(e->score.connection, s.connection);
}

ScoreBook::Owed ScoreBook::Take(const Score& theirs, std::uint64_t told, std::uint64_t now, bool taken, bool near_by, int me) {
    Owed o;
    if (LostCargo(theirs.handle)) {
        if (!theirs.carrier || theirs.carrier != me) return o.step = Step::their_extra, o;
        o.step = Step::given, o.missing = theirs;
        o.missing.rows.clear();
        return o;
    }
    if (theirs.uuid != std::array<std::uint8_t, 16>{}) {
        Entry* e = Find(theirs);
        const bool same_run = e && e->at + kSameRunMs >= told;
        // An older finish may be of an earlier run of a repeated order: this run's gets the time to come first.
        if (!same_run && now - told < kWaitMs) return o;
        if (!same_run && taken) return o.step = Step::in_progress, o;
        if (e) {  // finished or given before, however long ago: only what is missing
            o.step = Step::raised;
            o.missing = RaiseScore(&e->score, theirs, &o.page);
            o.missing.handle = theirs.handle;
            o.best = e->score;
            return o;
        }
    }
    if (!near_by) return o.step = Step::not_near, o;
    o.step = Step::given;
    o.missing = theirs;
    o.missing.rows.clear();
    if (theirs.uuid != std::array<std::uint8_t, 16>{}) Add(theirs, now);  // the next player's score of it: only what is more
    return o;
}

}  // namespace ds2coop::net
