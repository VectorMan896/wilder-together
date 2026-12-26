#pragma once
// The shared world's placed things (structures, signs): one list, kept by the host. Pure logic, no game, no sockets.
//   The host gives each entry a permanent id; every change gives it a new `rev`. It pushes what changed once, then a digest
//   (every 5 s, and soon after a change). A guest whose list does not match asks for the index (ids and revs), drops what is
//   not in it and asks for what it lacks, until both match. So joining is a repair from an empty list, and a lost packet
//   cannot leave the worlds different.
//   A guest's own changes are asks: numbered, repeated until the host confirms them, applied by the host once and in order.
// Message type 31, never relayed. All numbers little endian:
//   digest h->g: 31, 1, epoch u32, version u32, count u32, sum u32
//   item   h->g: 31, 2, epoch, id u32, rev u32, player u8, an events message (net/events.hpp)
//   index  h->g: 31, 3, digest's fields, page u8, pages u8, then per entry: id u32, rev u32
//   want   g->h: 31, 4, epoch, then ids u32 (none: the index)
//   ask    g->h: 31, 5, epoch, nonce u32, seq u32, op u8, an events message
//   ack    h->g: 31, 6, nonce, seq u32 (the last one done)
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <span>
#include <vector>

#include "net/events.hpp"

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgList = 31;
inline constexpr std::uint64_t kDigestMs = 5000, kAskMs = 250, kWantMs = 500;
inline constexpr std::size_t kIndexPage = 120, kWantMax = 200, kAskWindow = 8, kListBurst = 4;

using Bytes = std::vector<std::uint8_t>;

struct ListDigest {
    std::uint32_t epoch = 0, version = 0, count = 0, sum = 0;
    bool operator==(const ListDigest&) const = default;
};

struct ListItem {
    std::uint32_t id = 0;     // from ListHost::NewId, the entry's for good
    std::uint8_t player = 0;  // who placed it
    std::vector<WorldEvent> events;
};

enum class AskOp : std::uint8_t { add = 1, change = 2, remove = 3 };
struct Ask {
    int peer = 0;
    AskOp op = AskOp::add;
    std::vector<WorldEvent> events;
};

class ListHost {
public:
    explicit ListHost(std::uint32_t epoch) : epoch_(epoch ? epoch : 1) {}
    std::uint32_t NewId() { return ++last_id_; }
    // The whole list of one source (structures, signs) as it is now: what differs from before is sent on.
    void Set(int source, const std::vector<ListItem>& items);
    void OnMessage(int peer, std::span<const std::uint8_t> in, std::vector<Ask>* asks);
    // At most kListBurst messages a call for `peer`; call it every 50 ms or so while the peer is connected.
    std::vector<Bytes> Take(int peer, std::uint64_t now);
    void Gone(int peer) { peers_.erase(peer); }
    ListDigest Digest() const;

private:
    struct Entry {
        int source = 0;
        std::uint32_t rev = 0;
        std::uint8_t player = 0;
        Bytes events;
    };
    struct Peer {
        std::set<std::uint32_t> items;
        std::deque<Bytes> index;
        std::uint32_t digest_version = 0;
        std::uint64_t digest_ms = 0;
        bool ack = false;
        std::uint32_t nonce = 0;
    };
    std::uint32_t epoch_, last_id_ = 0, version_ = 1;
    std::map<std::uint32_t, Entry> entries_;
    std::map<int, Peer> peers_;
    std::deque<std::pair<std::uint32_t, std::uint32_t>> done_;  // by a guest's nonce: its last ask done (kept over a reconnect)
};

class ListGuest {
public:
    struct Change {
        bool removed = false;
        std::uint8_t player = 0;
        std::vector<WorldEvent> events;
    };
    explicit ListGuest(std::uint32_t nonce) : nonce_(nonce) {}
    // *new_host: the list is another host's (or the host started again): everything of the old one comes as removed first.
    void OnMessage(std::span<const std::uint8_t> in, std::vector<Change>* changes, bool* new_host);
    void Add(AskOp op, std::vector<WorldEvent> events);  // nothing while no host is known
    std::vector<Bytes> Take(std::uint64_t now);          // what to send now
    bool Synced() const { return host_.epoch && Matches(); }
    std::size_t Size() const { return items_.size(); }
    std::size_t Waiting() const { return asks_.size(); }
    void Forget(std::vector<Change>* changes);  // left that host's world

private:
    struct Item {
        std::uint32_t rev = 0;
        std::uint8_t player = 0;
        std::vector<WorldEvent> events;
    };
    struct Pending {
        std::uint32_t seq = 0;
        std::uint64_t sent_ms = 0;
        Bytes message;
    };
    bool Matches() const;
    bool Newest(const ListDigest& d, std::vector<Change>* changes, bool* new_host);
    std::uint32_t nonce_, seq_ = 0;
    ListDigest host_;
    std::map<std::uint32_t, Item> items_;
    std::set<std::uint32_t> gone_;  // ids are never used again: a late packet cannot bring one back
    std::map<int, std::vector<std::pair<std::uint32_t, std::uint32_t>>> pages_;
    ListDigest pages_of_;
    std::set<std::uint32_t> missing_;
    bool matched_ = false;  // the list was whole once: a difference now may be an item on its way
    std::uint64_t differs_ms_ = 0, want_ms_ = 0;
    std::deque<Pending> asks_;
};

}  // namespace ds2coop::net
