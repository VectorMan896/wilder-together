#pragma once
// Up to 3 guests (docs/three-player.md, "Network"; docs/link-protocol.md type 11): the host's ROSTER message and the
// relay rules, as plain logic the tests can check.
//
// Players are numbered by their link slot: 0 the host, 1..3 the guests (the slot the host gave each in its WELCOME).
// A message's origin is that number. The host relays the guests' messages to each other in the link's relay envelope
// (net/link.hpp kind 4), with the origin set from the link it came in on.
//
// ROSTER (host -> each guest, as the host's own app message; on every change and every kRosterEveryMs):
//   [0] type 11  [1] your slot  [2] the floor guest's slot (0: none)  [3] max guests  [4] count  [5..8] seq u32 LE
//   [9..10] the host's time of day, hundredths of an hour u16 LE (0..2399; 0xFFFF not known) (issue #25)
//   [11..14] world u32 LE: the host's world, a new number for every save it loads (never 0). Order notices and scores
//   carry it too, so that those of a world the host has left are not used
//   then count x { [0] slot  [1] flags (bit 0: has a character)  [2..3] round trip to the host, ms u16 LE }
// The host itself is not listed: it is always there.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgRoster = 11;
inline constexpr std::size_t kRosterHeader = 15, kRosterEntry = 4;
inline constexpr std::uint16_t kRosterNoHour = 0xFFFF;
inline constexpr int kMaxPlayers = 4;  // the host + 3 guests: arrays indexed by player number 0..3
inline constexpr std::uint64_t kRosterEveryMs = 2000;

struct RosterEntry {
    std::uint8_t slot = 0;
    std::uint8_t flags = 0;
    std::uint16_t rtt_ms = 0;
};
struct Roster {
    std::uint8_t you = 0;          // the guest this copy is for
    std::uint8_t floor_guest = 0;  // the guest the shared floor serves (0: none)
    std::uint8_t max_guests = 0;
    std::uint32_t seq = 0;
    std::uint16_t host_hour = kRosterNoHour;  // hundredths of an hour, 0..2399, or kRosterNoHour
    std::uint32_t world = 0;
    std::vector<RosterEntry> guests;  // slot order, at most 3
    bool Has(int slot) const {
        for (const RosterEntry& e : guests)
            if (e.slot == slot) return true;
        return false;
    }
};
inline constexpr std::uint8_t kRosterHasCharacter = 1;

std::vector<std::uint8_t> EncodeRoster(const Roster& r);
// False for a malformed one: wrong type or size, a slot outside 1..3 (yours too), a slot twice, an hour above 2399
// (other than kRosterNoHour), world 0.
bool DecodeRoster(std::span<const std::uint8_t> in, Roster* out);

// Which message types the host relays to the other guests: pose (+ anim), gear, cargo, backpack, dirt, pick-ups and
// pulses. Not the floor (ground 7 and claims 8 are between the host and its floor guest only) nor the roster.
bool Relayed(std::uint8_t type);
// The host's copy of a relayed message: a pose's player byte says the origin (what the guest wrote there does not
// count). Other types have no origin in their bytes: unchanged.
void StampOrigin(std::vector<std::uint8_t>* msg, int origin);

// A received sequence number against the last one kept: newer, or so far behind (more than kSeqRestart) that the
// sender must have started over (a guest that reconnected before the roster said so).
inline constexpr std::uint32_t kSeqRestart = 3000;
inline bool SeqAccept(std::uint32_t seq, std::uint32_t last) {
    const std::int32_t d = static_cast<std::int32_t>(seq - last);
    return d > 0 || d < -static_cast<std::int32_t>(kSeqRestart);
}

}  // namespace ds2coop::net
