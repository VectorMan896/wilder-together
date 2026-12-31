#pragma once
// Enemy reports (docs/link-protocol.md type 14; docs/re/enemy-sync-spec.md, M1a over the network): each game tells
// the others which enemies its player knocked out or killed (newest first) and the phase of the camps near it. LOG
// ONLY: the receiver looks for the same enemy or camp in its own world and logs what it finds there; nothing in the
// game changes. This answers the question everything after M1a needs: does an enemy have the same identity (its spawn
// locator's GGUUID, its content id) in two players' worlds?
//   [0] 14  [1] zero  [2..5] sequence u32  [6] defeats u8 (0..kEnemyDefeatsMax)  [7] camps u8 (0..kEnemyCampsMax)
//   per defeat, 40 bytes: event u32 (the sender's counter: random start per game run, +1 per defeat), family u8
//     (EnemyFamily), type u8 (defeat type: 0 Dead, 1 Faint, 2 Sleep, 3 Restrained, 4 unknown; 5 to 7 a takedown from
//     behind that has only begun or was broken off, MULEs with a uuid only: kChoke, kChokeOther, kLetGo), flags u8 (bit 0 the
//     uuid is known, bit 1 the content id is known, bit 2 the position is known), age u8 (20 ms units, rounded up), uuid[16] (the Low
//     component's locator GGUUID; zero without bit 0), content id u32 (zero without bit 1), position f32[3] (zero
//     without bit 2; finite, within 1e7)
//   per camp, 24 bytes: uuid[16] (the CP's GGUUID), kind u8 (1 MULE camp, 2 mech camp, 3 the BT boss area that is on in
//     the sender's world: always first, its phase is an AreaStart), phase u8 (0 Normal .. 4 Alert), members u8 (0..254; 255 not known: the camp is not loaded), flags u8 (bit 0 loaded), distance from
//     the sender u32 (decimetres)
// Sent by every game whose enemy log is on, when it changes (at most every kEnemyMinMs) and every kEnemyRepeatMs;
// relayed by the host. The receiver keeps the newest by sequence and handles each (sender, event) once.
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgEnemies = 14;
inline constexpr std::size_t kEnemiesHeader = 8, kEnemyDefeatSize = 40, kEnemyCampSize = 24;
inline constexpr std::size_t kEnemyDefeatsMax = 16, kEnemyCampsMax = 12;
inline constexpr std::uint64_t kEnemyMinMs = 100, kEnemyRepeatMs = 2000;
inline constexpr std::uint64_t kKnockoutMs = 5000, kEnemyAgeUnitMs = 20, kDefeatRepeatMs = 500;
// EnemyDefeat::type beyond the defeats: a MULE is being choked (from which of its two sides), or was let go.
inline constexpr std::uint8_t kChoke = 5, kChokeOther = 6, kLetGo = 7;
inline constexpr double kEnemyCampRangeM = 1000.0;  // camps within this distance of the sender are reported

enum class EnemyFamily : std::uint8_t { other = 0, mule = 1, mech = 2 };

struct EnemyDefeat {
    enum Flags : std::uint8_t { kHasUuid = 1, kHasCid = 2, kHasPos = 4 };
    std::uint32_t event = 0;
    EnemyFamily family = EnemyFamily::other;
    std::uint8_t type = 4;
    std::uint8_t flags = 0;
    std::array<std::uint8_t, 16> uuid{};
    std::uint32_t cid = 0;
    float pos[3] = {};
    // Local monotonic time. Only the elapsed age crosses the wire.
    std::uint64_t since_ms = 0;
    bool operator==(const EnemyDefeat&) const = default;
};

// How a BT boss area began in the sender's world. Only `caught` starts it in another world.
enum AreaStart : std::uint8_t { kAreaCaught = 0, kAreaWalkedIn = 1, kAreaStory = 2 };
inline constexpr std::uint8_t kCampArea = 3;

struct EnemyCamp {
    std::array<std::uint8_t, 16> uuid{};
    std::uint8_t kind = 1;     // 1 MULE, 2 mech, 3 a BT boss area
    std::uint8_t phase = 0;    // 0..4
    std::uint8_t members = 255;
    bool loaded = false;
    std::uint32_t dist_dm = 0;
    bool operator==(const EnemyCamp&) const = default;
};

struct Enemies {
    std::uint32_t seq = 0;
    std::vector<EnemyDefeat> defeats;  // newest first, at most kEnemyDefeatsMax (more are left out)
    std::vector<EnemyCamp> camps;      // nearest first, at most kEnemyCampsMax
    // The content, without the sequence number.
    bool SameAs(const Enemies& o) const { return defeats == o.defeats && camps == o.camps; }
};

std::vector<std::uint8_t> EncodeEnemies(const Enemies& e, std::uint64_t now = 0);
// False for a malformed message: wrong type or size, nonzero padding, an unknown family, kind, flag or phase, a defeat
// type above kLetGo, a choke of anything but a named MULE, a field whose flag is off not zero, a position that is not finite or beyond 1e7.
bool DecodeEnemies(std::span<const std::uint8_t> in, Enemies* out, std::uint64_t now = 0);

// Matching a partner's defeat against this world's enemies (pure; the game side fills the candidates).
// The same uuid (a spawn's own) farther away than this is not the same enemy. 60 m: a MULE on alert runs after you,
// and the partner's report arrives after it moved (2026-12-11 21:01-21:03: the same uuids 6.5 to 40 m apart).
inline constexpr double kEnemyPlaceGuardM = 60.0;
// A content id is shared by many spawns: only this close counts.
inline constexpr double kEnemyCidGuardM = 5.0;
struct EnemyCandidate {
    std::array<std::uint8_t, 16> uuid{};
    bool has_uuid = false;
    std::uint32_t cid = 0;
    bool has_cid = false;
    double pos[3] = {};
    bool has_pos = false;
};
enum class EnemyMatch {
    match,         // the same uuid (or content id when the sender had no uuid) within the place guard
    too_far,       // the same identity, but farther than the place guard (or a position is missing)
    cid_only,      // no uuid match, but a candidate has the same content id within the place guard
    none,          // nothing here has that identity (not loaded here, or a different identity in this world)
};
struct EnemyMatchResult {
    EnemyMatch kind = EnemyMatch::none;
    int index = -1;        // the candidate, for match / too_far / cid_only
    double distance = -1;  // metres, when both positions are known
};
EnemyMatchResult MatchEnemy(const EnemyDefeat& d, std::span<const EnemyCandidate> here);
const char* EnemyMatchName(EnemyMatch m);

// Receiver: each (sender, event) once; the last 256 per sender remembered.
class EnemyDedup {
public:
    bool First(int sender, std::uint32_t event);
    void Clear(int sender);

private:
    std::vector<std::uint32_t> seen_[4];
};

}  // namespace ds2coop::net
