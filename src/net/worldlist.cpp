#include "net/worldlist.hpp"

#include <algorithm>
#include <cstring>

namespace ds2coop::net {
namespace {

enum Sub : std::uint8_t { kDigest = 1, kItem, kIndex, kWant, kAsk, kAck };
constexpr std::size_t kDigestSize = 18, kItemHead = 15, kAskHead = 15;
constexpr std::uint64_t kGraceMs = 300;  // a digest can overtake the item it speaks of

void Put(Bytes* b, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) b->push_back(static_cast<std::uint8_t>(v >> 8 * i));
}
std::uint32_t Get(std::span<const std::uint8_t> b, std::size_t at) {
    return b[at] | b[at + 1] << 8 | b[at + 2] << 16 | static_cast<std::uint32_t>(b[at + 3]) << 24;
}
Bytes Message(Sub sub) { return {kMsgList, sub}; }
Bytes DigestMessage(Sub sub, const ListDigest& d) {
    Bytes b = Message(sub);
    for (std::uint32_t v : {d.epoch, d.version, d.count, d.sum}) Put(&b, v);
    return b;
}

// Added up over the entries, so their order does not matter.
std::uint32_t Mix(std::uint32_t id, std::uint32_t rev) {
    std::uint64_t h = (static_cast<std::uint64_t>(id) << 32 | rev) + 0x9E3779B97F4A7C15ull;
    h = (h ^ h >> 30) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ h >> 27) * 0x94D049BB133111EBull;
    return static_cast<std::uint32_t>(h ^ h >> 31);
}

template <class Map>
ListDigest Sum(const Map& entries) {
    ListDigest d;
    d.count = static_cast<std::uint32_t>(entries.size());
    for (const auto& [id, e] : entries) d.sum += Mix(id, e.rev);
    return d;
}

}  // namespace

ListDigest ListHost::Digest() const {
    ListDigest d = Sum(entries_);
    d.epoch = epoch_, d.version = version_;
    return d;
}

void ListHost::Set(int source, const std::vector<ListItem>& items) {
    std::set<std::uint32_t> here;
    for (const ListItem& i : items) {
        if (!i.id || i.events.empty() || i.events.size() > kEventsMax) continue;
        here.insert(i.id);
        Bytes events = EncodeEvents(i.events);
        Entry& e = entries_[i.id];
        if (e.rev && e.events == events && e.player == i.player) continue;
        e = {source, ++version_, i.player, std::move(events)};
        for (auto& [n, p] : peers_) p.items.insert(i.id);
    }
    if (std::erase_if(entries_, [&](const auto& e) { return e.second.source == source && !here.contains(e.first); })) ++version_;
}

void ListHost::OnMessage(int peer, std::span<const std::uint8_t> in, std::vector<Ask>* asks) {
    if (in.size() < 6 || in[0] != kMsgList || Get(in, 2) != epoch_) return;
    Peer& p = peers_[peer];
    if (in[1] == kWant && (in.size() - 6) % 4 == 0) {
        for (std::size_t at = 6; at < in.size(); at += 4)
            if (const std::uint32_t id = Get(in, at); entries_.contains(id)) p.items.insert(id);
        if (in.size() > 6 || !p.index.empty()) return;
        const ListDigest d = Digest();
        const std::size_t pages = std::max<std::size_t>(1, (entries_.size() + kIndexPage - 1) / kIndexPage);
        auto it = entries_.begin();
        for (std::size_t n = 0; n < pages; ++n) {
            Bytes b = DigestMessage(kIndex, d);
            b.push_back(static_cast<std::uint8_t>(n)), b.push_back(static_cast<std::uint8_t>(pages));
            for (std::size_t k = 0; k < kIndexPage && it != entries_.end(); ++k, ++it) Put(&b, it->first), Put(&b, it->second.rev);
            p.index.push_back(std::move(b));
        }
    } else if (in[1] == kAsk && in.size() > kAskHead) {
        const std::uint32_t nonce = Get(in, 6), seq = Get(in, 10);
        const std::uint8_t op = in[14];
        Ask a{peer, static_cast<AskOp>(op), {}};
        if (op < 1 || op > 3 || !DecodeEvents(in.subspan(kAskHead), &a.events)) return;
        auto it = std::find_if(done_.begin(), done_.end(), [&](const auto& d) { return d.first == nonce; });
        if (it == done_.end()) {
            if (done_.size() >= 32) done_.pop_front();
            done_.push_back({nonce, 0});
            it = done_.end() - 1;
        }
        if (seq == it->second + 1) it->second = seq, asks->push_back(std::move(a));
        p.ack = true, p.nonce = nonce;
    }
}

std::vector<Bytes> ListHost::Take(int peer, std::uint64_t now) {
    Peer& p = peers_[peer];
    std::vector<Bytes> out;
    if (p.ack) {
        p.ack = false;
        for (const auto& [nonce, seq] : done_)
            if (nonce == p.nonce) {
                Bytes b = Message(kAck);
                Put(&b, nonce), Put(&b, seq);
                out.push_back(std::move(b));
            }
    }
    while (!p.index.empty() && out.size() < kListBurst) out.push_back(std::move(p.index.front())), p.index.pop_front();
    while (!p.items.empty() && out.size() < kListBurst) {
        const std::uint32_t id = *p.items.begin();
        p.items.erase(p.items.begin());
        const auto it = entries_.find(id);
        if (it == entries_.end()) continue;
        Bytes b = Message(kItem);
        Put(&b, epoch_), Put(&b, id), Put(&b, it->second.rev);
        b.push_back(it->second.player);
        b.insert(b.end(), it->second.events.begin(), it->second.events.end());
        out.push_back(std::move(b));
    }
    if (p.items.empty() && out.size() < kListBurst && (p.digest_version != version_ || now - p.digest_ms >= kDigestMs)) {
        p.digest_version = version_, p.digest_ms = now;
        out.push_back(DigestMessage(kDigest, Digest()));
    }
    return out;
}

bool ListGuest::Matches() const {
    const ListDigest d = Sum(items_);
    return d.count == host_.count && d.sum == host_.sum;
}

void ListGuest::Forget(std::vector<Change>* changes) {
    for (auto& [id, i] : items_) changes->push_back({true, i.player, std::move(i.events)});
    items_.clear(), gone_.clear(), pages_.clear(), missing_.clear(), asks_.clear();
    host_ = {}, pages_of_ = {};
    ++nonce_, seq_ = 0;  // the next host counts this guest's asks from 1
    differs_ms_ = want_ms_ = 0, matched_ = false;
}

// Takes `d` as the host's state. False: it is older than what is known.
bool ListGuest::Newest(const ListDigest& d, std::vector<Change>* changes, bool* new_host) {
    if (!d.epoch) return false;
    if (d.epoch != host_.epoch) {
        Forget(changes);
        *new_host = true;
    } else if (d.version < host_.version) {
        return false;
    }
    host_ = d;
    return true;
}

void ListGuest::OnMessage(std::span<const std::uint8_t> in, std::vector<Change>* changes, bool* new_host) {
    *new_host = false;
    if (in.size() < 10 || in[0] != kMsgList) return;
    if (in[1] == kAck && in.size() == 10) {
        if (Get(in, 2) != nonce_) return;
        while (!asks_.empty() && asks_.front().seq <= Get(in, 6)) asks_.pop_front();
    } else if (in[1] == kItem && in.size() > kItemHead) {
        const std::uint32_t id = Get(in, 6), rev = Get(in, 10);
        Item i{rev, in[14], {}};
        if (!rev || !host_.epoch || Get(in, 2) != host_.epoch || gone_.contains(id) || !DecodeEvents(in.subspan(kItemHead), &i.events)) return;
        Item& have = items_[id];
        if (rev <= have.rev) return;
        changes->push_back({false, i.player, i.events});
        have = std::move(i);
        missing_.erase(id);
    } else if ((in[1] == kDigest && in.size() == kDigestSize) || (in[1] == kIndex && in.size() >= kDigestSize + 2)) {
        const ListDigest d{Get(in, 2), Get(in, 6), Get(in, 10), Get(in, 14)};
        if (!Newest(d, changes, new_host) || in[1] == kDigest) return;
        const int page = in[18], pages = in[19];
        if (page >= pages || (in.size() - 20) % 8) return;
        if (pages_of_ != d) pages_.clear(), pages_of_ = d;
        auto& ids = pages_[page];
        ids.clear();
        for (std::size_t at = 20; at < in.size(); at += 8) ids.push_back({Get(in, at), Get(in, at + 4)});
        if (pages_.size() != static_cast<std::size_t>(pages)) return;
        std::map<std::uint32_t, std::uint32_t> index;
        for (const auto& [n, list] : pages_) index.insert(list.begin(), list.end());
        pages_.clear(), missing_.clear();
        std::erase_if(items_, [&](auto& e) {
            if (index.contains(e.first) || e.second.rev > d.version) return false;  // newer than this index: it stays
            changes->push_back({true, e.second.player, std::move(e.second.events)});
            gone_.insert(e.first);
            return true;
        });
        for (const auto& [id, rev] : index)
            if (const auto it = items_.find(id); it == items_.end() || it->second.rev < rev) missing_.insert(id);
        want_ms_ = 0;  // ask for them at once
    }
}

void ListGuest::Add(AskOp op, std::vector<WorldEvent> events) {
    if (!host_.epoch || events.empty() || events.size() > kEventsMax) return;
    Bytes b = Message(kAsk);
    Put(&b, host_.epoch), Put(&b, nonce_), Put(&b, ++seq_);
    b.push_back(static_cast<std::uint8_t>(op));
    const Bytes e = EncodeEvents(events);
    b.insert(b.end(), e.begin(), e.end());
    asks_.push_back({seq_, 0, std::move(b)});
}

std::vector<Bytes> ListGuest::Take(std::uint64_t now) {
    std::vector<Bytes> out;
    for (std::size_t n = 0; n < asks_.size() && n < kAskWindow; ++n) {
        Pending& a = asks_[n];
        if (a.sent_ms && now - a.sent_ms < kAskMs) continue;
        a.sent_ms = now;
        out.push_back(a.message);
    }
    if (!host_.epoch) return out;
    if (Matches()) {
        differs_ms_ = 0, matched_ = true, missing_.clear();
        return out;
    }
    if (matched_ && !differs_ms_) differs_ms_ = now;
    if ((differs_ms_ && now - differs_ms_ < kGraceMs) || (want_ms_ && now - want_ms_ < kWantMs)) return out;
    want_ms_ = now;
    Bytes b = Message(kWant);
    Put(&b, host_.epoch);
    // Asked for once: one that does not come is in the next index, or the host has it no more.
    for (std::size_t n = 0; n < kWantMax && !missing_.empty(); ++n) Put(&b, *missing_.begin()), missing_.erase(missing_.begin());
    out.push_back(std::move(b));
    return out;
}

}  // namespace ds2coop::net
