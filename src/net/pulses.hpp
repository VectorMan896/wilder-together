#pragma once
// Animation pulses (docs/re/partner-actions-spec.md (5), docs/link-protocol.md type 10): the one-frame bool requests
// that start a player's one-shot actions (picking up, eating, gestures: Action_Rewind, Is_Pickup_Upper_Rewind, ...).
// A pulse lasts one frame, so the pose + anim stream (about 30 samples a second, newest value only) mostly misses it;
// these carry each one as an event, tied to the pose it belongs to.
//
//   [0] 10  [1] zero  [2..5] table hash u32 (as in the anim block)  [6] count u8 (1..kPulsesMax)  [7] zero
//   per pulse, 8 bytes: id u16 (the sender's counter: random start per connection, +1 per pulse, wraps), index u16
//   (bits 0-13; bits 14-15 zero), pose seq u32 (the first pose message sent at or after the pulse)
//
// Packets are lost: each pulse rides in the next kPulseSends messages (one goes right after each pose + anim packet
// while any is pending); the receiver handles each id once and fires it when its playback shows that pose.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgPulses = 10;
inline constexpr std::size_t kPulsesHeader = 8, kPulseSize = 8, kPulsesMax = 32;
inline constexpr unsigned kPulseSends = 4;                // messages that carry each pulse (about 133 ms at 30/s)
inline constexpr std::size_t kPulseIndices = 640;         // indices a pulse set can hold (the player's table has 581)
inline constexpr std::size_t kPulseWords = kPulseIndices / 64;
inline constexpr std::size_t kPulseWindowMax = 256;       // pending pulses on the sender (the oldest dropped beyond)
inline constexpr std::size_t kPulseQueueMax = 256;        // queued pulses on the receiver (the oldest dropped beyond)
inline constexpr std::uint64_t kPulseMaxWaitMs = 1000;    // a queued pulse not shown by then is dropped
inline constexpr std::uint64_t kPulseLateMs = 300;        // a pulse fired later than this after it came is "late"

using PulseSet = std::array<std::uint64_t, kPulseWords>;  // bit i: index i

inline void PulseSetAdd(PulseSet& s, std::size_t i) {
    if (i < kPulseIndices) s[i / 64] |= std::uint64_t{1} << (i % 64);
}
inline bool PulseSetHas(const PulseSet& s, std::size_t i) {
    return i < kPulseIndices && (s[i / 64] >> (i % 64) & 1);
}

struct Pulse {
    std::uint16_t id = 0;
    std::uint16_t index = 0;
    std::uint32_t seq = 0;
};

struct Pulses {
    std::uint32_t hash = 0;
    std::vector<Pulse> items;  // 1..kPulsesMax
};

// At most kPulsesMax items are encoded (the first ones). An empty list encodes to a message Decode rejects: don't.
std::vector<std::uint8_t> EncodePulses(const Pulses& p);
// False for a malformed message: wrong size, nonzero pad bytes, count 0 or over kPulsesMax, index bits 14-15 set.
// The table checks (hash, index within the table, a bool there) are the receiver's: it has the table.
bool DecodePulses(std::span<const std::uint8_t> in, Pulses* out);

// Step A of the sender (game thread): the bool (type 0) variables that went from 0 to non-zero since the last Update.
// A new table (another size or hash) starts over without rises.
class RiseTracker {
public:
    // ORs the rises into *rises; returns how many there were.
    unsigned Update(const std::uint8_t* types, const std::array<float, 4>* values, std::size_t n, std::uint32_t hash,
                    PulseSet* rises);
    void Reset() { prev_.clear(), hash_ = 0; }

private:
    std::uint32_t hash_ = 0;
    std::vector<std::uint8_t> prev_;
};

// At a send (network thread): which of the rises since the last send become pulses. A bool whose value at send time is
// 0 again (it rose and fell between two sends) is a pulse; one still non-zero is in the value block already (sending a
// pulse too would fire it twice: *as_value counts those). Indices beyond the table or not bools are ignored.
void PulsesFromRises(const PulseSet& rises, const std::uint8_t* types, const std::array<float, 4>* values,
                     std::size_t n, std::vector<std::uint16_t>* out, unsigned* as_value);

// Sender (network thread): the pulses still to resend. Each goes in kPulseSends messages; at most kPulsesMax per
// message, the oldest first.
class PulseWindow {
public:
    void Reset(std::uint16_t first_id) { pending_.clear(), next_id_ = first_id, dropped_ = 0; }
    // Drops what is pending (another table); the ids go on counting.
    void Drop() { pending_.clear(); }
    // Returns the new pulse's id.
    std::uint16_t Add(std::uint16_t index, std::uint32_t seq);
    // The pulses for the next message (false if none is pending).
    bool Build(std::vector<Pulse>* out);
    bool Empty() const { return pending_.empty(); }
    std::size_t Pending() const { return pending_.size(); }
    unsigned Dropped() const { return dropped_; }  // pulses dropped unsent (more than kPulseWindowMax pending)

private:
    struct P {
        Pulse p;
        unsigned left;
    };
    std::vector<P> pending_;
    std::uint16_t next_id_ = 0;
    unsigned dropped_ = 0;
};

// Receiver (network thread): each id once (the last 256 remembered), and a count of the ids never seen.
class PulseDedup {
public:
    bool First(std::uint16_t id);
    void Clear() { ring_.fill(0), used_ = 0, at_ = 0, have_ = false, newest_ = 0, gaps_ = 0; }
    // Ids skipped between the newest and the earlier ones (lost; an older one arriving late takes one back).
    std::uint64_t Gaps() const { return gaps_; }

private:
    std::array<std::uint16_t, 256> ring_{};
    std::size_t used_ = 0, at_ = 0;
    bool have_ = false;
    std::uint16_t newest_ = 0;
    std::uint64_t gaps_ = 0;
};

// Receiver (game thread): pulses waiting for the playback to show their pose.
struct QueuedPulse {
    std::uint16_t id = 0;
    std::uint16_t index = 0;
    std::uint32_t seq = 0;
    std::uint64_t arrival_ms = 0;
};

class PulseQueue {
public:
    void Add(const QueuedPulse& q);
    // Moves to *fire (oldest first) every pulse whose pose `shown_seq` has reached (seq <= shown, sequence numbers
    // wrap); drops (and counts) those that waited kPulseMaxWaitMs or more.
    void Due(std::uint32_t shown_seq, std::uint64_t now, std::vector<QueuedPulse>* fire);
    void Clear() { q_.clear(); }
    std::size_t Size() const { return q_.size(); }
    unsigned Dropped() const { return dropped_; }  // waited too long or the queue overflowed (since the start)

private:
    std::vector<QueuedPulse> q_;
    unsigned dropped_ = 0;
};

}  // namespace ds2coop::net
