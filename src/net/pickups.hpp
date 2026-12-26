#pragma once
// World pick-ups (docs/re/world-pickups-spec.md, docs/link-protocol.md type 9): the chiral crystals, cryptobiotes and
// other DSCollectibleManager objects a player picked up, so they vanish in the partner's world too. Sent by both.
//   [0] 9  [1] zero  [2..5] sequence u32  [6] count u8 (0..kPickupsMax)  [7] zero
//   per pick-up, 24 bytes: event u32 (the sender's counter: random start per connection, +1 per pick-up), id u32 (the
//   object's id: crc32c of its locator's GUID, the same in both worlds; never 0), type u8 (EDSCollectibleType, < 67),
//   kind u8 (cryptobiote kind 0..4, 5 = not one), zero u16, position f32[3]
// The link loses packets: each pick-up rides in every message for kPickupResendMs (messages every kPickupRepeatMs
// while any is pending); the receiver handles each event number once.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgPickups = 9;
inline constexpr std::size_t kPickupsHeader = 8, kPickupSize = 24, kPickupsMax = 40;
inline constexpr std::uint8_t kPickupTypes = 67;
inline constexpr std::uint64_t kPickupRepeatMs = 500, kPickupResendMs = 10000;

struct Pickup {
    std::uint32_t event = 0;
    std::uint32_t id = 0;
    std::uint8_t type = 0;
    std::uint8_t kind = 5;
    float pos[3] = {};
};

struct Pickups {
    std::uint32_t seq = 0;
    std::vector<Pickup> items;  // at most kPickupsMax (more are left out)
};

std::vector<std::uint8_t> EncodePickups(const Pickups& p);
bool DecodePickups(std::span<const std::uint8_t> in, Pickups* out);

// Sender side (network thread): each pick-up is sent until kPickupResendMs after it was added.
class PickupOutbox {
public:
    void Add(const Pickup& p, std::uint64_t now) { pending_.push_back({p, now, 0}); }
    // The pick-ups to send now, or false if nothing is due: at once after Fresh, then every kPickupRepeatMs while any
    // is pending. More than kPickupsMax pending (the history sent at a connection): the ones sent the fewest times go
    // first, so every one is sent within a few messages.
    bool Due(std::uint64_t now, Pickups* out);
    void Clear() { pending_.clear(), last_ms_ = 0; }
    bool Empty() const { return pending_.empty(); }

private:
    struct P {
        Pickup p;
        std::uint64_t added;
        unsigned sends;
    };
    std::vector<P> pending_;
    std::uint64_t last_ms_ = 0;
    bool fresh_ = false;

public:
    // Marks that a new pick-up was added: the next Due sends at once.
    void Fresh() { fresh_ = true; }
};

// Receiver side: each event number once (the last 512 remembered).
class PickupDedup {
public:
    bool First(std::uint32_t event);
    void Clear() { seen_.clear(); }

private:
    std::vector<std::uint32_t> seen_;
};

}  // namespace ds2coop::net
