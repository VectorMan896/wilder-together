#pragma once
// A placed structure as the players share it (issues #15, #30): a world event of kind `structure` (net/events.hpp) and
// one line of the host's ds2coop-structures.txt.
//   the event: flag 0 placed, 1 removed; guid[0] the kind (EDSConstructionPointType), guid[1] the level, guid[4..7] the
//   sender's construction id; `state` the kind's own fields (StateFields)
//   an anchor's rope lies along points: the event above has guid[2] their checksum, guid[3] their flag, guid[9] their
//   count; then events with flag 2, the same guid[0..9] but guid[8] = 1, 2, ..., each with 5 points: x y z as 15 f32s
//   in rot and state, types in guid[11..15]
//   with bit 1 of the flag set, two more follow the points (not in the count): where the rope ends, its type the still byte and the
//   two after it as bits 0 to 2; then the place and joint of RopeRest::extra
//   bit 2 of the flag: its owner holds the rope again (the points are still those it lay along). Not in the host's file
//   every placed one also has an event with flag 3, the same guid[0..9] but guid[8] = 0: rot[0] its wear, guid[11] the
//   length of its owner's name, the name's bytes in state (24) and rot[1..3] (3 in each, as a whole number)
//   one that takes materials (HasMaterials) also has an event with flag 4 and guid[8] = 0: state = the 6 amounts put into
//   it so far, i32. With guid[8] = 1 it stands alone: what a guest just put in, for the host to add to its total
//   the map (continent) it stands on: in the flag 3 event, guid[12..13], 0 not known
//   the likes it has: in the flag 3 event, rot[4] the low 20 bits and rot[5] the rest. An event with flag 3 and guid[8] = 1
//   stands alone: state[0..3] the likes it just got in a guest's game, i32, for the host to add to its total
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "net/events.hpp"
#include "net/pose.hpp"

namespace ds2coop::net {

inline constexpr std::uint8_t kSafehouse = 2, kPostBox = 3, kLadder = 10, kRope = 11, kBridge = 12, kRoad = 13, kChiralBridge = 15, kJumpStand = 16,
                              kTransponder = 20, kMonorail = 25,
                              kMine = 17, kMineStation = 18, kMineShelf = 27;

inline constexpr std::size_t kRopePoints = 30;  // the game object's room
struct RopePoint {
    float pos[3] = {};
    std::uint16_t type = 0;  // the joint of the simulated rope it is at, 0..kRopeJoint
};
inline constexpr int kRopeJoint = 4095;  // the most the wire carries
// What a save keeps of a rope besides its points (0x125E1F5; docs/re/anchor-rope.md). Without the end the game lays the last
// piece towards 0, 0, 0.
struct RopeRest {
    RopePoint end;    // its last joint. type: the object's +0x748 (it lies still), +0x74A and +0x74B, as bits 0 to 2
    RopePoint extra;  // the object's +0x730 (a place or a direction: not known) and +0x740, a joint
};

using Materials = std::array<std::int32_t, 6>;  // amounts by the game's material index

struct Structure {
    std::uint8_t kind = 0, level = 1;
    std::uint32_t id = 0;  // in the game of the player who placed it
    std::uint16_t area = kAreaUnknown;  // the map it stands on: both have places at the same coordinates
    double pos[3] = {};
    float rot[9] = {};
    std::array<std::uint8_t, 24> state{};
    std::vector<RopePoint> points;  // an anchor's rope, in the world; empty: not known
    std::uint8_t points_flag = 0;
    bool held = false;  // an anchor's: its owner took hold of the rope again after it lay along the points
    std::optional<RopeRest> rest;  // an anchor's; none: from an older build, or its rope was never seen moving here
    float wear = 0;     // what is left of it (DSConstructionPointComponent +0x218); 0: not known
    std::string owner;  // who placed it
    std::int32_t likes = 0;  // all it got, whoever gave them
    Materials materials{};  // all that was put into it, its building cost included: the game makes its level from this
};

// Kinds that are shared: those the game itself makes from a transform and the fields below.
bool SharedStructure(std::uint8_t kind);
const char* StructureName(std::uint8_t kind);
bool HasMaterials(std::uint8_t kind);  // those with levels or a foundation: all but ladders and anchors

// The fields of a kind's game object that the game's online system fills for another player's structure (0xC8DDA0).
struct StateField {
    std::uint16_t object;  // offset in the object
    std::uint8_t state, size;
    bool real;             // f32s (else a byte: a flag or a small number)
    std::uint8_t most = 1;  // the byte's highest value
};
std::span<const StateField> StateFields(std::uint8_t kind);

// The same structure: the kind, and the place to 0.7 m.
bool SameStructure(const Structure& a, const Structure& b);

// Whether two ropes lie apart somewhere by more than `by` metres (or have another number of points).
bool RopeMoved(const std::vector<RopePoint>& a, const std::vector<RopePoint>& b, float by);
std::vector<RopePoint> RopePath(const Structure& s);  // its points, then its end if known
// `now` is worth making a known structure again: its ladder has come to rest, its rope lies elsewhere.
bool Settled(const Structure& s);  // a ladder that lies, an anchor with its rope; any other kind at once
bool NeedsRemake(const Structure& known, const Structure& now);
// What stands here for another's structure is not as its owner's: a ladder that lies otherwise, an anchor without its rope.
bool Outdated(const Structure& here, const Structure& owners);

// Whether `now` is worth telling, the others having `known`: a repair by anyone, wearing down by the host only.
bool WearChanged(float known, float now, bool hosting);

// One look at the materials in a structure that stands here (`here`). `total`: the group's; `had`: what it held at the last
// look; `counted`: there was one since it came into this world. What you put in since goes into `gained` and the total.
// Returns what is still to be put in here to have the total.
Materials CountMaterials(const Materials& here, Materials* total, Materials* had, bool* counted, Materials* gained);
void AddMaterials(Materials* to, const Materials& add);
void RaiseMaterials(Materials* to, const Materials& at_least);
// The same for its likes: what they were at the last look (had), what this game added since (gained); returns what to add here.
std::int32_t CountLikes(std::int32_t here, std::int32_t* total, std::int32_t* had, bool* counted, std::int32_t* gained);
void AddLikes(std::int32_t* to, std::int32_t add);
WorldEvent LikesAdded(const Structure& s, std::int32_t add);
// A placed sign's likes, beside its own event (its place says which sign): flag 2 the host's total, 3 what a guest's game added.
WorldEvent SignLikes(WorldEvent sign, std::uint8_t flag, std::int32_t likes);
bool ReadSignLikes(const WorldEvent& e, std::int32_t* likes);  // false: another event, or not valid
bool AddedLikes(const WorldEvent& e, Structure* where, std::int32_t* add);  // false: not such an event, or not valid
bool Any(const Materials& m);
WorldEvent MaterialsAdded(const Structure& s, const Materials& add);
bool AddedMaterials(const WorldEvent& e, Structure* where, Materials* add);  // false: not such an event, or not valid

// The game's own stations that take materials for their levels: safehouses and postboxes. They have the same construction id in
// every game, but not always the same place (a postbox moved 2.5 m in one log), so the id tells them apart.
//   the event (kind station): guid[0] the kind, guid[4..7] the id, state the 6 amounts. flag 0: the host's total, 1: it leaves
//   the list, 2: what a guest just paid
bool MapStation(std::uint8_t kind);
// A road or monorail section, or a mine: paid for in the same way and told with the same event. A road's level 2 is finished, and it can wear out.
bool MapRoad(std::uint8_t kind);
bool Mine(std::uint8_t kind);
// A mine has a second count, its fuel (docs/re/mines.md): what was ever put in to be mined, and how much of its worth is used up.
// Both only grow, so what each game adds makes the same sum in any order. guid[1] is 1, guid[8..11] the used-up worth.
// guid[2]: the host's level of a mine. A mine's shelf (test tools only): the id is its cargo node's, the amounts are its pieces and a sum of their ids.
struct StationPay {
    std::uint8_t kind = 0, flag = 0;
    std::uint32_t id = 0;
    Materials amounts{};
    std::uint8_t level = 0;
    bool fuel = false;
    std::int32_t used = 0;
};
struct MineFuel {
    Materials paid{};
    std::int32_t used = 0;
    bool operator==(const MineFuel&) const = default;
};
bool Any(const MineFuel& f);
void AddFuel(MineFuel* to, const MineFuel& add);
void RaiseFuel(MineFuel* to, const MineFuel& at_least);
// As CountMaterials, for both counts at once.
MineFuel CountFuel(const MineFuel& here, MineFuel* total, MineFuel* had, bool* counted, MineFuel* gained);
WorldEvent StationEvent(const StationPay& s);
bool ParseStation(const WorldEvent& e, StationPay* out);
// What each level needs in all, from level 1 on.
using LevelCosts = std::array<Materials, 5>;
int Covered(const Materials& in, const LevelCosts& costs);
// The next level is paid for but not there yet. Never for a level that costs nothing more.
bool LevelDue(const Materials& in, const LevelCosts& costs, int level);
// The level for the save of a player whose station holds `in`, of which others brought `brought` (not to be saved). `base`: the
// level it had, or was given by the story, without them.
int SavedLevel(int level, int base, const Materials& in, const Materials& brought, const LevelCosts& costs);
Materials Less(const Materials& a, const Materials& b);  // a - b, never below 0

// Everything the others need of a placed one: the event, its rope's points, its wear, owner and likes, its materials.
std::vector<WorldEvent> ToEvents(const Structure& s);
WorldEvent ToEvent(const Structure& s, bool removed);
// False for a kind that is not shared or a state the game must not be given (not finite, a rope over 200 m). A rope
// without a length gets the game's 30 m.
bool FromEvent(const WorldEvent& e, Structure* out, bool* removed);

// Puts a structure's events together again (one per sender).
class StructureInbox {
public:
    // A whole structure once its last event is in, in any order. Nothing for a part or an invalid one (*bad).
    std::optional<Structure> Add(const WorldEvent& e, bool* removed, bool* bad);

private:
    struct Part {
        WorldEvent key;
        std::optional<Structure> head;
        std::map<std::uint8_t, WorldEvent> points;
        std::optional<WorldEvent> info, materials;
    };
    std::vector<Part> parts_;
};

std::string StructureLine(const Structure& s, const std::string& owner);
bool ParseStructureLine(const std::string& line, Structure* out, std::string* owner);

}  // namespace ds2coop::net
