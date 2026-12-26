#include "net/pulses.hpp"

#include <algorithm>
#include <cstring>

#include "net/pose.hpp"

namespace ds2coop::net {

namespace {
void Put16(std::vector<std::uint8_t>& o, std::uint16_t v) {
    o.push_back(static_cast<std::uint8_t>(v)), o.push_back(static_cast<std::uint8_t>(v >> 8));
}
void Put32(std::vector<std::uint8_t>& o, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) o.push_back(static_cast<std::uint8_t>(v >> (8 * i)));
}
std::uint16_t Get16(std::span<const std::uint8_t> in, std::size_t at) {
    return static_cast<std::uint16_t>(in[at] | in[at + 1] << 8);
}
std::uint32_t Get32(std::span<const std::uint8_t> in, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= std::uint32_t{in[at + i]} << (8 * i);
    return v;
}
bool BoolOn(const std::array<float, 4>& v) {
    std::uint8_t b;
    std::memcpy(&b, v.data(), 1);
    return b != 0;
}
}  // namespace

std::vector<std::uint8_t> EncodePulses(const Pulses& p) {
    const std::size_t n = std::min(p.items.size(), kPulsesMax);
    std::vector<std::uint8_t> o = {kMsgPulses, 0};
    Put32(o, p.hash);
    o.push_back(static_cast<std::uint8_t>(n)), o.push_back(0);
    for (std::size_t i = 0; i < n; ++i) {
        Put16(o, p.items[i].id);
        Put16(o, static_cast<std::uint16_t>(p.items[i].index & 0x3FFF));
        Put32(o, p.items[i].seq);
    }
    return o;
}

bool DecodePulses(std::span<const std::uint8_t> in, Pulses* out) {
    if (in.size() < kPulsesHeader || in[0] != kMsgPulses || in[1] || in[7]) return false;
    const std::size_t n = in[6];
    if (n == 0 || n > kPulsesMax || in.size() != kPulsesHeader + n * kPulseSize) return false;
    Pulses p;
    p.hash = Get32(in, 2);
    p.items.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const std::size_t at = kPulsesHeader + i * kPulseSize;
        Pulse x;
        x.id = Get16(in, at);
        x.index = Get16(in, at + 2);
        x.seq = Get32(in, at + 4);
        if (x.index & 0xC000) return false;
        p.items.push_back(x);
    }
    *out = std::move(p);
    return true;
}

unsigned RiseTracker::Update(const std::uint8_t* types, const std::array<float, 4>* values, std::size_t n,
                             std::uint32_t hash, PulseSet* rises) {
    if (hash != hash_ || prev_.size() != n) {  // a new table: its current values are the start, not rises
        hash_ = hash;
        prev_.assign(n, 0);
        for (std::size_t i = 0; i < n; ++i) prev_[i] = types[i] == 0 && BoolOn(values[i]);
        return 0;
    }
    unsigned count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (types[i] != 0) continue;
        const std::uint8_t cur = BoolOn(values[i]) ? 1 : 0;
        if (cur && !prev_[i] && i < kPulseIndices) PulseSetAdd(*rises, i), ++count;
        prev_[i] = cur;
    }
    return count;
}

void PulsesFromRises(const PulseSet& rises, const std::uint8_t* types, const std::array<float, 4>* values,
                     std::size_t n, std::vector<std::uint16_t>* out, unsigned* as_value) {
    for (std::size_t w = 0; w < kPulseWords; ++w) {
        for (std::uint64_t bits = rises[w]; bits; bits &= bits - 1) {
            unsigned b = 0;
            while (!(bits >> b & 1)) ++b;
            const std::size_t i = w * 64 + b;
            if (i >= n || types[i] != 0) continue;
            if (BoolOn(values[i])) {
                if (as_value) ++*as_value;
            } else {
                out->push_back(static_cast<std::uint16_t>(i));
            }
        }
    }
}

std::uint16_t PulseWindow::Add(std::uint16_t index, std::uint32_t seq) {
    if (pending_.size() >= kPulseWindowMax) pending_.erase(pending_.begin()), ++dropped_;
    const std::uint16_t id = next_id_++;
    pending_.push_back({{id, index, seq}, kPulseSends});
    return id;
}

bool PulseWindow::Build(std::vector<Pulse>* out) {
    out->clear();
    if (pending_.empty()) return false;
    for (std::size_t i = 0; i < pending_.size() && out->size() < kPulsesMax; ++i) {
        out->push_back(pending_[i].p);
        --pending_[i].left;
    }
    std::erase_if(pending_, [](const P& p) { return p.left == 0; });
    return true;
}

bool PulseDedup::First(std::uint16_t id) {
    for (std::size_t i = 0; i < used_; ++i)
        if (ring_[i] == id) return false;
    ring_[at_] = id;
    at_ = (at_ + 1) % ring_.size();
    if (used_ < ring_.size()) ++used_;
    if (!have_) {
        have_ = true, newest_ = id;
    } else {
        const auto d = static_cast<std::int16_t>(static_cast<std::uint16_t>(id - newest_));
        if (d > 0) gaps_ += static_cast<std::uint64_t>(d - 1), newest_ = id;
        else if (gaps_) --gaps_;  // one skipped earlier came after all
    }
    return true;
}

void PulseQueue::Add(const QueuedPulse& q) {
    if (q_.size() >= kPulseQueueMax) q_.erase(q_.begin()), ++dropped_;
    q_.push_back(q);
}

void PulseQueue::Due(std::uint32_t shown_seq, std::uint64_t now, std::vector<QueuedPulse>* fire) {
    std::size_t keep = 0;
    for (std::size_t i = 0; i < q_.size(); ++i) {
        const QueuedPulse& q = q_[i];
        if (now - q.arrival_ms >= kPulseMaxWaitMs) {
            ++dropped_;
        } else if (!PoseNewer(q.seq, shown_seq)) {
            fire->push_back(q);
        } else {
            q_[keep++] = q;
        }
    }
    q_.resize(keep);
}

}  // namespace ds2coop::net
