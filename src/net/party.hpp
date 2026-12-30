#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

namespace ds2coop::net {
inline constexpr std::uint8_t kMsgParty = 29, kUnknownHP = 255;
using SceneKey = std::array<std::uint8_t, 16>;
using Tickets = std::array<std::uint64_t, 4>;
struct Party {
    std::uint32_t seq = 0;
    std::uint8_t hp = kUnknownHP;
    bool down = false, cinematic = false;
    SceneKey scene{};
    std::uint64_t vote = 0;  // fresh for each affirmative action, clear to withdraw
    Tickets commit{};         // host echoes only the votes in a unanimous round
};

// Windows x64, little endian. Never serialize struct padding.
inline std::vector<std::uint8_t> EncodeParty(const Party& p) {
    std::vector<std::uint8_t> b(64);
    b[0] = kMsgParty;
    b[1] = p.hp;
    b[2] = static_cast<std::uint8_t>(unsigned(p.down) | (unsigned(p.cinematic) << 1));
    std::memcpy(&b[4], &p.seq, 4);
    std::memcpy(&b[8], p.scene.data(), 16);
    std::memcpy(&b[24], &p.vote, 8);
    std::memcpy(&b[32], p.commit.data(), 32);
    return b;
}
inline bool DecodeParty(std::span<const std::uint8_t> b, int origin, Party& p) {
    if (b.size() != 64 || b[0] != kMsgParty || (b[1] > 100 && b[1] != kUnknownHP) || b[2] > 3 || b[3])
        return false;
    Party q;
    q.hp = b[1];
    q.down = (b[2] & 1) != 0;
    q.cinematic = (b[2] & 2) != 0;
    std::memcpy(&q.seq, &b[4], 4);
    std::memcpy(q.scene.data(), &b[8], 16);
    std::memcpy(&q.vote, &b[24], 8);
    std::memcpy(q.commit.data(), &b[32], 32);
    if ((!q.cinematic && q.scene != SceneKey{}) || (q.vote && q.scene == SceneKey{}) || (origin != 0 && q.commit != Tickets{})) return false;
    p = q;
    return true;
}

struct Ballot {
    unsigned members = 0, yes = 0;
    unsigned unknown = 0;  // of the members: in some scene that is not identified, or not heard from
    Tickets votes{};
    bool unanimous() const { return members >= 2 && members == yes; }
};
// Connected peers with missing status block a decision. Players positively known
// to be elsewhere do not vote. Never use a bit like "in cutscene" as identity.
inline Ballot Tally(const std::array<Party, 4>& party, unsigned connected, unsigned fresh, SceneKey scene) {
    Ballot b;
    if (scene == SceneKey{}) return b;
    for (unsigned i = 0; i < party.size(); ++i) {
        if (!(connected & (1u << i))) continue;
        if (!(fresh & (1u << i)) || (party[i].cinematic && party[i].scene == SceneKey{})) { ++b.members, ++b.unknown; continue; }
        if (party[i].scene != scene) continue;
        ++b.members;
        if ((b.votes[i] = party[i].vote) != 0) ++b.yes;
    }
    return b;
}
// Host repeats a receipt for 2 s, even after others have left the scene, and gives it
// again while the vote stands (a lost link). A player watching alone can proceed after
// a longer grace period for late arrivals. One whose scene is not known (another scene,
// the private room) holds a vote for 10 s. Each voter has a round of their own: four
// players can be in two scenes, and an approved vote that is not used yet (another
// window in front) must not keep the others' scene waiting.
struct VoteRound {
    struct Voter {
        Tickets pending{};  // the unanimous votes this one is part of
        std::uint64_t ticket = 0, since = 0, until = 0;
    };
    std::array<Voter, 4> voters{};
    Tickets Update(const std::array<Party, 4>& peers, unsigned connected, unsigned fresh, std::uint64_t now) {
        Tickets out{};
        for (std::size_t i = 0; i < peers.size(); ++i) {
            Voter& v = voters[i];
            const auto b = peers[i].vote ? Tally(peers, connected, fresh, peers[i].scene) : Ballot{};
            const bool all = b.yes && b.yes + b.unknown == b.members;
            const Tickets votes = all ? b.votes : Tickets{};
            if (!all || votes != v.pending) v.pending = votes, v.since = now;
            else if (now >= v.until && now - v.since >= (b.unknown ? 10000u : b.yes == 1 ? 2000u : 600u))
                v.ticket = peers[i].vote, v.until = now + 2000;
            if (now < v.until) out[i] = v.ticket;
        }
        return out;
    }
};
// Consume only an explicit, still-pending local request, once. A scene
// transition discards the entire latch along with the local ballot.
struct SkipLatch {
    bool release = false, done = false;
    bool Consume(Party& p) {
        if (!release || done || !p.vote) return false;
        p.vote = 0;
        done = true;
        return true;
    }
};
inline bool Authorized(const Party& local, const Tickets& receipt, int me) {
    return me >= 0 && me < 4 && local.vote && local.vote == receipt[me];
}
}  // namespace ds2coop::net
