#pragma once
// World events (docs/link-protocol.md type 22): things that happen once in a world and must happen in the others.
// Kinds: 1 an earthquake (the host's, the DSEarthquakeResource GUID and the StartEarthquake flag), 2 a far earthquake
// (the GUID), 3 a structure placed or removed (net/structures.hpp: kind byte, the 64-byte world transform's position and
// rotation, docs/re/structures.md), 4 a vehicle (flag 1 riding, 0 got out or new, 2 gone; guid = the vehicle resource's streaming
// key; transform and optional truck details, net/truck.hpp; about 30 Hz while riding).
//   [0] 22  [1] zero  [2] count (1..kEventsMax)  [3] zero
// 5 a sign, 6 the materials paid into one of the game's own stations (net/structures.hpp, StationEvent).
// 7 the case a gun is drawn out of (mod/gunbox.cpp): flag 0 built, 1 shown, 2 broken open, 3 cleared away; guid byte 0 its size (0..3).
// 8 a worn character's power (mod/abilities.cpp): flag 0 jumps, 1 has arrived, 2 dives, 3 is under, 4 comes up, 5 Rainy's rain (guid
// bytes 0, 1: the weather region and map); its place.
// 9 a guest asks the host (mod/worldshare.cpp): flag 1 it found a corpus entry (state u32 its number), 2 it repaired a road or monorail
//   section (state u64 its key, f32 by how much of 100).
// 10 a fast travel (mod/travel_rules.hpp, Step): flag 0 leaves, 1 has arrived (guid: the ship's anchor point there, position: its place), 2 the
//   sender comes along, 3 has followed (guid byte 0: the traveller), 4 the trip did not end.
// 11 a wild animal (mod/animal_rules.hpp): flag 0 it lives near the sender (test tools), 1 the sender caught it; guid bytes 0..3 its
//   content id, 4 its type, 5 what it became (0 ordinary cargo, 1 an order's, 2 not known), 8..11 its colour; its place.
// 13 what goes on at a place (mod/place_rules.hpp, Step): flag 0 a hot spring was dug (guid: the game's boring point), 1 the sender bathes,
//   2 is out again, 3 is in a sandstorm or not (state byte 0); its place.
// 15 a swarm of chiral creatures near the sender (test tools; mod/creature_rules.hpp): flag 1 a single big one, 2 it chases (told once a second); guid bytes 0..7 its content id,
//   8..11 its kind, 12, 13 how many, 14, 15 the map; its place.
//   per event 104 bytes: id u16 (the sender's counter), kind u8, flag u8, guid 16 bytes (a structure: its kind in
//   byte 0, the sender's construction id in bytes 4..7), position f64 x3, rotation f32 x9 (the world transform's),
//   (a sign: its type in byte 0, its area in bytes 1..2; flag 0 placed, 1 removed)
//   (a vehicle: its name, u64, and 4 zero bytes where the third row would be: that one is the cross product of the other two)
//   state 24 bytes (structures or vehicles; else zero). A structure's flag 3: its wear and owner; 2: points of its rope
// Each event rides in kEventSends messages; the receiver handles each (player, id) once. Relayed by the host.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgEvents = 22;
inline constexpr std::size_t kEventSize = 104, kEventsMax = 10;
inline constexpr unsigned kEventSends = 4;

enum class EventKind : std::uint8_t { quake = 1, far_quake = 2, structure = 3, vehicle = 4, sign = 5, station = 6, gun_case = 7, power = 8, world = 9, travel = 10, animal = 11, place = 13, swarm = 15 };

struct WorldEvent {
    std::uint16_t id = 0;
    EventKind kind = EventKind::quake;
    std::uint8_t flag = 0;
    std::array<std::uint8_t, 16> guid{};
    double pos[3] = {};
    float rot[9] = {};
    std::array<std::uint8_t, 24> state{};
    std::uint64_t vehicle = 0;  // a vehicle: its name (mod/truckowner.hpp, Names), 0 not known
};

std::vector<std::uint8_t> EncodeEvents(std::span<const WorldEvent> events);  // at most kEventsMax; never empty
// False for a malformed one: wrong type or size, nonzero padding, an unknown kind, a value not finite, a position
// beyond 1e7.
bool DecodeEvents(std::span<const std::uint8_t> in, std::vector<WorldEvent>* out);

}  // namespace ds2coop::net
