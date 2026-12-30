#include "net/structures.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "net/name.hpp"

namespace ds2coop::net {
namespace {

// A ladder's: 1 whole, 2, 3 at rest (it lies), 4, 5, then its length and the f32 after it.
constexpr StateField kLadderFields[] = {{0x33C, 0, 1, false}, {0x328, 1, 1, false}, {0x329, 2, 1, false}, {0x32A, 3, 1, false},
                                        {0x32B, 4, 1, false}, {0x32C, 5, 1, false}, {0x330, 8, 4, true},  {0x334, 12, 4, true}};
constexpr StateField kRopeFields[] = {{0x328, 0, 4, true}, {0x700, 4, 4, true}, {0x710, 8, 16, true}};
// EDSBridgeType: 30, 45 or 80 m. EDSChiralBridgeType: normal or low; then its length.
constexpr StateField kBridgeFields[] = {{0x328, 0, 1, false, 2}, {0x32C, 4, 4, true}};
constexpr StateField kChiralBridgeFields[] = {{0x32C, 0, 1, false}, {0x328, 4, 4, true}};
constexpr StateField kJumpFields[] = {{0x328, 0, 4, true}};

constexpr std::int32_t kMostMaterial = 10'000'000;
bool ValidMaterials(const Materials& m) {
    return std::all_of(m.begin(), m.end(), [](std::int32_t v) { return v >= 0 && v <= kMostMaterial; });
}

bool Valid(Structure* s) {
    if (!SharedStructure(s->kind)) return false;
    s->level = std::clamp<std::uint8_t>(s->level, 1, 5);
    for (double v : s->pos)
        if (!std::isfinite(v) || std::fabs(v) > 1e7) return false;
    for (float v : s->rot)
        if (!std::isfinite(v)) return false;
    for (const StateField& f : StateFields(s->kind)) {
        if (!f.real) {
            s->state[f.state] = std::min(s->state[f.state], f.most);
            continue;
        }
        for (int i = 0; i < f.size; i += 4) {
            float v;
            std::memcpy(&v, s->state.data() + f.state + i, 4);
            if (!std::isfinite(v) || std::fabs(v) > 1e4f) return false;
        }
    }
    // From a build that did not send these: it would stand upright. Its owner sends it again.
    if (s->kind == kLadder && !s->state[1]) return false;
    if (!std::isfinite(s->wear) || s->wear < 0 || s->wear > 1e7f || s->likes < 0 || s->likes > kMostMaterial || !ValidMaterials(s->materials)) return false;
    if (s->points.size() > kRopePoints || (s->kind != kRope && !s->points.empty())) return false;
    for (const RopePoint& p : s->points)
        for (int i = 0; i < 3; ++i)
            if (!(std::fabs(p.pos[i] - s->pos[i]) < 300.0)) return false;
    if (s->rest) {
        if (s->points.empty() || s->rest->end.type > 7 || s->rest->extra.type > kRopeJoint) return false;
        for (int i = 0; i < 3; ++i)
            if (!(std::fabs(s->rest->end.pos[i] - s->pos[i]) < 300.0) || !(std::fabs(s->rest->extra.pos[i]) < 1e5f)) return false;
    }
    if (s->kind == kRope) {
        float length;
        std::memcpy(&length, s->state.data(), 4);
        if (length > 200.f) return false;
        if (length <= 0.f) {
            length = 30.f;
            std::memcpy(s->state.data(), &length, 4);
        }
    }
    return true;
}

}  // namespace

bool SharedStructure(std::uint8_t kind) { return StructureName(kind) != nullptr; }

const char* StructureName(std::uint8_t kind) {
    switch (kind) {
        case kSafehouse: return "safehouse";
        case kPostBox: return "Post Box";
        case 4: return "watchtower";
        case 5: return "catapult";
        case 6: return "generator";
        case 7: return "timefall shelter";
        case 9: return "zip-line";
        case kLadder: return "ladder";
        case kRope: return "anchor";
        case kBridge: return "bridge";
        case kChiralBridge: return "chiral bridge";
        case kJumpStand: return "jump ramp";
        case kTransponder: return "transponder";
        default: return nullptr;
    }
}

bool HasMaterials(std::uint8_t kind) { return SharedStructure(kind) && kind != kLadder && kind != kRope; }

std::span<const StateField> StateFields(std::uint8_t kind) {
    switch (kind) {
        case kLadder: return kLadderFields;
        case kRope: return kRopeFields;
        case kBridge: return kBridgeFields;
        case kChiralBridge: return kChiralBridgeFields;
        case kJumpStand: return kJumpFields;
        default: return {};
    }
}

bool SameStructure(const Structure& a, const Structure& b) {
    const double d[3] = {a.pos[0] - b.pos[0], a.pos[1] - b.pos[1], a.pos[2] - b.pos[2]};
    return a.kind == b.kind && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 0.49;
}

bool RopeMoved(const std::vector<RopePoint>& a, const std::vector<RopePoint>& b, float by) {
    if (a.size() != b.size()) return true;
    for (std::size_t i = 0; i < a.size(); ++i)
        for (int k = 0; k < 3; ++k)
            if (std::fabs(a[i].pos[k] - b[i].pos[k]) > by) return true;
    return false;
}

std::vector<RopePoint> RopePath(const Structure& s) {
    std::vector<RopePoint> path = s.points;
    if (s.rest) path.push_back(s.rest->end);
    return path;
}

bool Settled(const Structure& s) {
    return s.kind == kLadder ? s.state[3] != 0 : s.kind != kRope || !s.points.empty();
}

bool NeedsRemake(const Structure& known, const Structure& now) {
    if (known.kind != now.kind || !Settled(now)) return false;
    if (!Settled(known) || RopeMoved(known.points, now.points, 0.5f)) return true;
    return now.rest && RopeMoved(RopePath(known), RopePath(now), 0.5f);
}

bool Outdated(const Structure& here, const Structure& owners) {
    if (here.kind != owners.kind || !Settled(owners)) return false;
    if (here.kind == kRope) return here.points.empty();
    if (here.kind != kLadder) return false;
    for (int i = 0; i < 9; ++i)
        if (std::fabs(here.rot[i] - owners.rot[i]) > 0.1f) return true;
    return false;
}

bool WearChanged(float known, float now, bool hosting) {
    if (now <= 0) return false;
    return known <= 0 || now > known * 1.05f || (hosting && now < known * 0.95f);
}

namespace {
constexpr std::uint8_t kHasRest = 2;  // in the points' flag, on the wire and in the file; the game's own is 0 or 1
constexpr std::uint8_t kHeld = 4;     // the same, on the wire only; a build before it takes no notice
// The points as they are sent and kept: with the rest as two more.
std::vector<RopePoint> SentPoints(const Structure& s) {
    std::vector<RopePoint> all = s.points;
    if (s.rest) all.push_back(s.rest->end), all.push_back(s.rest->extra);
    return all;
}
std::uint8_t SentFlag(const Structure& s) { return static_cast<std::uint8_t>((s.points_flag ? 1 : 0) | (s.rest ? kHasRest : 0)); }
// `s->points` and the flag as they came in. False: a rest without its two.
bool TakeRest(Structure* s, std::uint8_t flag) {
    s->points_flag = flag & 1, s->held = (flag & kHeld) != 0;
    if (!(flag & kHasRest)) return true;
    if (s->points.size() < 2) return false;
    s->rest = RopeRest{s->points[s->points.size() - 2], s->points.back()};
    s->points.resize(s->points.size() - 2);
    return true;
}
std::uint8_t PointsSum(const std::vector<RopePoint>& points) {
    unsigned h = 17;
    for (const RopePoint& p : points) {
        std::uint8_t b[12];
        std::memcpy(b, p.pos, 12);
        for (std::uint8_t v : b) h = h * 31 + v;
        h = h * 31 + p.type;
    }
    return static_cast<std::uint8_t>(h ^ h >> 8 ^ h >> 16 ^ h >> 24);
}
constexpr std::size_t kPerEvent = 4, kInfoName = 33;  // 4 points an event (protocol 44; 5 before)
static_assert(kNameMax <= kInfoName);
static_assert((kRopePoints + 2 + kPerEvent - 1) / kPerEvent + 2 <= kEventsMax);  // else the host's list leaves it out
}  // namespace

bool Any(const Materials& m) {
    return std::any_of(m.begin(), m.end(), [](std::int32_t v) { return v != 0; });
}

void AddMaterials(Materials* to, const Materials& add) {
    for (std::size_t i = 0; i < to->size(); ++i) (*to)[i] = std::min((*to)[i] + add[i], kMostMaterial);
}

void RaiseMaterials(Materials* to, const Materials& at_least) {
    for (std::size_t i = 0; i < to->size(); ++i) (*to)[i] = std::max((*to)[i], at_least[i]);
}

Materials CountMaterials(const Materials& here, Materials* total, Materials* had, bool* counted, Materials* gained) {
    *gained = {};
    if (*counted) {
        for (std::size_t i = 0; i < here.size(); ++i) (*gained)[i] = std::max(here[i] - (*had)[i], 0);
        AddMaterials(total, *gained);
    } else {
        RaiseMaterials(total, here);
    }
    *counted = true, *had = here;
    Materials put{};
    for (std::size_t i = 0; i < here.size(); ++i) put[i] = std::max((*total)[i] - here[i], 0);
    return put;
}

WorldEvent MaterialsAdded(const Structure& s, const Materials& add) {
    WorldEvent e = ToEvent(s, false);
    e.flag = 4, e.guid[8] = 1;
    static_assert(sizeof(add) == sizeof(e.state));
    std::memcpy(e.state.data(), add.data(), sizeof(add));
    return e;
}

bool AddedMaterials(const WorldEvent& e, Structure* where, Materials* add) {
    if (e.kind != EventKind::structure || e.flag != 4 || e.guid[8] != 1 || !HasMaterials(e.guid[0])) return false;
    Structure s;
    s.kind = e.guid[0];
    std::memcpy(&s.id, e.guid.data() + 4, 4);
    std::memcpy(s.pos, e.pos, sizeof(s.pos));
    std::memcpy(s.materials.data(), e.state.data(), sizeof(s.materials));
    if (!ValidMaterials(s.materials)) return false;
    *add = s.materials, *where = s;
    return true;
}

void AddLikes(std::int32_t* to, std::int32_t add) { *to = std::min(*to + add, kMostMaterial); }

std::int32_t CountLikes(std::int32_t here, std::int32_t* total, std::int32_t* had, bool* counted, std::int32_t* gained) {
    Materials all{*total}, before{*had}, got{};
    const Materials put = CountMaterials({here}, &all, &before, counted, &got);
    *total = all[0], *had = before[0], *gained = got[0];
    return put[0];
}

WorldEvent LikesAdded(const Structure& s, std::int32_t add) {
    WorldEvent e = ToEvent(s, false);
    e.flag = 3, e.guid[8] = 1;
    std::memcpy(e.state.data(), &add, sizeof(add));
    return e;
}

bool AddedLikes(const WorldEvent& e, Structure* where, std::int32_t* add) {
    if (e.kind != EventKind::structure || e.flag != 3 || e.guid[8] != 1 || !SharedStructure(e.guid[0])) return false;
    Structure s;
    s.kind = e.guid[0];
    std::memcpy(&s.id, e.guid.data() + 4, 4);
    std::memcpy(s.pos, e.pos, sizeof(s.pos));
    std::int32_t n = 0;
    std::memcpy(&n, e.state.data(), sizeof(n));
    if (n <= 0 || n > kMostMaterial) return false;
    *add = n, *where = s;
    return true;
}

WorldEvent SignLikes(WorldEvent sign, std::uint8_t flag, std::int32_t likes) {
    sign.flag = flag;
    std::memcpy(sign.state.data(), &likes, sizeof(likes));
    return sign;
}

bool ReadSignLikes(const WorldEvent& e, std::int32_t* likes) {
    std::int32_t n = 0;
    std::memcpy(&n, e.state.data(), sizeof(n));
    if (e.kind != EventKind::sign || (e.flag != 2 && e.flag != 3) || n <= 0 || n > kMostMaterial) return false;
    *likes = n;
    return true;
}

bool MapStation(std::uint8_t kind) { return kind == kSafehouse || kind == kPostBox; }
bool Mine(std::uint8_t kind) { return kind == kMine || kind == kMineStation; }
bool MapRoad(std::uint8_t kind) { return kind == kRoad || kind == kMonorail || Mine(kind); }

bool Any(const MineFuel& f) { return Any(f.paid) || f.used != 0; }
void AddFuel(MineFuel* to, const MineFuel& add) {
    AddMaterials(&to->paid, add.paid);
    to->used = std::min(to->used + add.used, kMostMaterial);
}
void RaiseFuel(MineFuel* to, const MineFuel& at_least) {
    RaiseMaterials(&to->paid, at_least.paid);
    to->used = std::max(to->used, at_least.used);
}
MineFuel CountFuel(const MineFuel& here, MineFuel* total, MineFuel* had, bool* counted, MineFuel* gained) {
    bool twice = *counted;
    MineFuel put;
    put.used = CountLikes(here.used, &total->used, &had->used, &twice, &gained->used);
    put.paid = CountMaterials(here.paid, &total->paid, &had->paid, counted, &gained->paid);
    return put;
}

WorldEvent StationEvent(const StationPay& s) {
    WorldEvent e;
    e.kind = EventKind::station, e.flag = s.flag, e.guid[0] = s.kind, e.guid[1] = s.fuel, e.guid[2] = s.level;
    std::memcpy(e.guid.data() + 4, &s.id, 4);
    std::memcpy(e.guid.data() + 8, &s.used, 4);
    std::memcpy(e.state.data(), s.amounts.data(), sizeof(s.amounts));
    return e;
}

bool ParseStation(const WorldEvent& e, StationPay* out) {
    StationPay s;
    s.kind = e.guid[0], s.flag = e.flag, s.fuel = e.guid[1] != 0, s.level = e.guid[2];
    std::memcpy(&s.id, e.guid.data() + 4, 4);
    std::memcpy(&s.used, e.guid.data() + 8, 4);
    std::memcpy(s.amounts.data(), e.state.data(), sizeof(s.amounts));
    if (e.kind != EventKind::station || s.flag > 2 || !ValidMaterials(s.amounts)) return false;
    if (!MapStation(s.kind) && !MapRoad(s.kind) && !(s.kind == kMineShelf && s.flag < 2)) return false;
    if (e.guid[1] > 1 || (s.fuel && !Mine(s.kind)) || s.level > 5 || s.used < 0 || s.used > kMostMaterial || (s.used && !s.fuel)) return false;
    *out = s;
    return true;
}

Materials Less(const Materials& a, const Materials& b) {
    Materials out{};
    for (std::size_t i = 0; i < a.size(); ++i) out[i] = std::max(a[i] - b[i], 0);
    return out;
}

int Covered(const Materials& in, const LevelCosts& costs) {
    int n = 0;
    while (n < static_cast<int>(costs.size()) && !Any(Less(costs[n], in))) ++n;
    return n;
}

bool LevelDue(const Materials& in, const LevelCosts& costs, int level) {
    return level >= 1 && level < static_cast<int>(costs.size()) && Any(Less(costs[level], costs[level - 1])) && Covered(in, costs) > level;
}

int SavedLevel(int level, int base, const Materials& in, const Materials& brought, const LevelCosts& costs) {
    if (!Any(brought) || Covered(in, costs) < level) return level;  // the story gave it
    return std::min(level, std::max(base, Covered(Less(in, brought), costs)));
}

std::vector<WorldEvent> ToEvents(const Structure& s) {
    std::vector<WorldEvent> out{ToEvent(s, false)};
    WorldEvent& head = out[0];
    const std::vector<RopePoint> points = SentPoints(s);
    head.guid[2] = PointsSum(points), head.guid[3] = static_cast<std::uint8_t>(SentFlag(s) | (s.held ? kHeld : 0)), head.guid[9] = static_cast<std::uint8_t>(s.points.size());
    for (std::size_t at = 0; at < points.size(); at += kPerEvent) {
        WorldEvent e = out[0];
        e.flag = 2, e.guid[8] = static_cast<std::uint8_t>(at / kPerEvent + 1);
        float f[15] = {};
        for (std::size_t i = 0; i < kPerEvent && at + i < points.size(); ++i) {
            std::memcpy(f + i * 3, points[at + i].pos, 12);
            const std::uint16_t type = points[at + i].type;  // low byte, then 4 bits in guid[10] (0, 1) or guid[15] (2, 3)
            e.guid[11 + i] = static_cast<std::uint8_t>(type);
            e.guid[i < 2 ? 10 : 15] |= static_cast<std::uint8_t>((type >> 8 & 15) << (i % 2 * 4));
        }
        std::memcpy(e.rot, f, 36);
        std::memcpy(e.state.data(), f + 9, 24);
        out.push_back(e);
    }
    WorldEvent info = out[0];
    info.flag = 3;
    const std::string name = SanitizeName(s.owner);  // at most kNameMax bytes
    info.guid[11] = static_cast<std::uint8_t>(name.size());
    if (s.area != kAreaUnknown) std::memcpy(info.guid.data() + 12, &s.area, 2);
    std::uint8_t b[kInfoName] = {};
    std::memcpy(b, name.data(), name.size());
    std::memcpy(info.state.data(), b, 24);
    std::fill(std::begin(info.rot), std::end(info.rot), 0.f);
    info.rot[0] = s.wear;
    for (int i = 0; i < 3; ++i)
        info.rot[1 + i] = static_cast<float>(b[24 + i * 3] | b[25 + i * 3] << 8 | b[26 + i * 3] << 16);
    info.rot[4] = static_cast<float>(s.likes & 0xFFFFF), info.rot[5] = static_cast<float>(s.likes >> 20);
    out.push_back(info);
    if (HasMaterials(s.kind)) {
        WorldEvent m = out[0];
        m.flag = 4;
        std::memcpy(m.state.data(), s.materials.data(), sizeof(s.materials));
        out.push_back(m);
    }
    return out;
}

std::optional<Structure> StructureInbox::Add(const WorldEvent& e, bool* removed, bool* bad) {
    *removed = *bad = false;
    const std::size_t count = e.guid[9], total = count + (e.guid[3] & kHasRest ? 2 : 0), events = (total + kPerEvent - 1) / kPerEvent;
    std::optional<Structure> head;
    if (e.kind == EventKind::structure && e.flag == 2) {
        if (count > kRopePoints || !e.guid[8] || e.guid[8] > events) return *bad = true, std::nullopt;
    } else if (e.kind == EventKind::structure && e.flag == 3) {
        if (e.guid[8] || e.guid[11] > kNameMax) return *bad = true, std::nullopt;
    } else if (e.kind == EventKind::structure && e.flag == 4) {
        if (e.guid[8] || !HasMaterials(e.guid[0])) return *bad = true, std::nullopt;
    } else {
        Structure s;
        if (!FromEvent(e, &s, removed)) return *bad = true, std::nullopt;
        if (*removed) return s;
        if (count > kRopePoints) return *bad = true, std::nullopt;
        head = s;
    }
    auto it = std::find_if(parts_.begin(), parts_.end(), [&](const Part& p) {
        return std::equal(e.guid.begin(), e.guid.begin() + 8, p.key.guid.begin()) && p.key.guid[9] == e.guid[9] &&
               std::equal(e.pos, e.pos + 3, p.key.pos);
    });
    if (it == parts_.end()) {
        if (parts_.size() >= 64) parts_.erase(parts_.begin());
        parts_.push_back({e, {}, {}, {}, {}});
        it = parts_.end() - 1;
    }
    if (head) it->head = head;
    else if (e.flag == 3) it->info = e;
    else if (e.flag == 4) it->materials = e;
    else it->points[e.guid[8]] = e;
    if (!it->head || !it->info || it->points.size() < events || (HasMaterials(e.guid[0]) && !it->materials)) return std::nullopt;
    Structure s = *it->head;
    if (it->materials) std::memcpy(s.materials.data(), it->materials->state.data(), sizeof(s.materials));
    for (const auto& [n, p] : it->points) {
        float f[15];
        std::memcpy(f, p.rot, 36);
        std::memcpy(f + 9, p.state.data(), 24);
        for (std::size_t i = 0; i < kPerEvent && s.points.size() < total; ++i) {
            RopePoint q;
            std::memcpy(q.pos, f + i * 3, 12);
            q.type = static_cast<std::uint16_t>(p.guid[11 + i] | (p.guid[i < 2 ? 10 : 15] >> (i % 2 * 4) & 15) << 8);
            s.points.push_back(q);
        }
    }
    if (!TakeRest(&s, e.guid[3])) {
        parts_.erase(it);
        return *bad = true, std::nullopt;
    }
    const WorldEvent& info = *it->info;
    s.wear = info.rot[0];
    std::memcpy(&s.area, info.guid.data() + 12, 2);
    if (!s.area) s.area = kAreaUnknown;
    if (!(info.rot[4] >= 0 && info.rot[4] < 1048576.f && info.rot[5] >= 0 && info.rot[5] < 1024.f)) {
        parts_.erase(it);
        return *bad = true, std::nullopt;
    }
    s.likes = static_cast<std::int32_t>(info.rot[4]) | static_cast<std::int32_t>(info.rot[5]) << 20;
    std::uint8_t b[kInfoName] = {};
    std::memcpy(b, info.state.data(), 24);
    for (int i = 0; i < 3; ++i) {
        const float v = info.rot[1 + i];
        const std::uint32_t n = v >= 0 && v < 16777216.f ? static_cast<std::uint32_t>(v) : 0;
        for (int k = 0; k < 3; ++k) b[24 + i * 3 + k] = static_cast<std::uint8_t>(n >> k * 8);
    }
    s.owner = SanitizeName(std::string_view(reinterpret_cast<const char*>(b), info.guid[11]));
    parts_.erase(it);
    if (!Valid(&s)) return *bad = true, std::nullopt;
    return s;
}

WorldEvent ToEvent(const Structure& s, bool removed) {
    WorldEvent e;
    e.kind = EventKind::structure;
    e.flag = removed ? 1 : 0;
    e.guid[0] = s.kind, e.guid[1] = s.level;
    std::memcpy(e.guid.data() + 4, &s.id, 4);
    std::memcpy(e.pos, s.pos, sizeof(e.pos));
    std::memcpy(e.rot, s.rot, sizeof(e.rot));
    e.state = s.state;
    return e;
}

bool FromEvent(const WorldEvent& e, Structure* out, bool* removed) {
    if (e.kind != EventKind::structure || e.flag > 1) return false;
    Structure s;
    s.kind = e.guid[0], s.level = e.guid[1];
    std::memcpy(&s.id, e.guid.data() + 4, 4);
    std::memcpy(s.pos, e.pos, sizeof(s.pos));
    std::memcpy(s.rot, e.rot, sizeof(s.rot));
    s.state = e.state;
    if (!Valid(&s)) return false;
    *out = s, *removed = e.flag == 1;
    return true;
}

// "<kind> <level> <id> <x> <y> <z> <9 rotation> <48 hex state>[@<area>][:<points flag>;x,y,z,type;...] <owner name, to the end>"
std::string StructureLine(const Structure& s, const std::string& owner) {
    char b[64];
    std::snprintf(b, sizeof(b), "%u %u %08X", s.kind, s.level, s.id);
    std::string line = b;
    for (double v : s.pos) std::snprintf(b, sizeof(b), " %.17g", v), line += b;
    for (float v : s.rot) std::snprintf(b, sizeof(b), " %.9g", v), line += b;
    line += ' ';
    for (std::uint8_t v : s.state) std::snprintf(b, sizeof(b), "%02X", v), line += b;
    if (s.area != kAreaUnknown) line += '@' + std::to_string(s.area);
    if (!s.points.empty()) {
        line += ':' + std::to_string(SentFlag(s));
        for (const RopePoint& p : SentPoints(s))
            std::snprintf(b, sizeof(b), ";%.9g,%.9g,%.9g,%u", p.pos[0], p.pos[1], p.pos[2], p.type), line += b;
    }
    line += ' ';
    for (char c : owner) line += c == '\n' || c == '\r' ? ' ' : c;
    return line;
}

bool ParseStructureLine(const std::string& line, Structure* out, std::string* owner) {
    std::istringstream in(line);
    Structure s;
    unsigned kind = 0, level = 0;
    std::string hex;
    in >> kind >> level >> std::hex >> s.id >> std::dec;
    for (double& v : s.pos) in >> v;
    for (float& v : s.rot) in >> v;
    in >> hex;
    if (const std::size_t colon = hex.find(':'); colon != std::string::npos) {
        std::istringstream points(hex.substr(colon + 1));
        hex.resize(colon);
        std::string one;
        std::getline(points, one, ';');
        const auto flag = static_cast<std::uint8_t>(std::atoi(one.c_str()));
        while (std::getline(points, one, ';')) {
            RopePoint p;
            unsigned type = 0;
            if (std::sscanf(one.c_str(), "%f,%f,%f,%u", &p.pos[0], &p.pos[1], &p.pos[2], &type) != 4 || type > kRopeJoint) return false;
            p.type = static_cast<std::uint16_t>(type);
            s.points.push_back(p);
        }
        if (!TakeRest(&s, flag)) return false;
    }
    if (const std::size_t at = hex.find('@'); at != std::string::npos) {
        s.area = static_cast<std::uint16_t>(std::atoi(hex.c_str() + at + 1));
        hex.resize(at);
    }
    if (!in || kind > 255 || level > 255 || hex.size() != s.state.size() * 2) return false;
    for (std::size_t i = 0; i < s.state.size(); ++i) {
        unsigned v = 0;
        if (std::sscanf(hex.c_str() + i * 2, "%2x", &v) != 1) return false;
        s.state[i] = static_cast<std::uint8_t>(v);
    }
    s.kind = static_cast<std::uint8_t>(kind), s.level = static_cast<std::uint8_t>(level);
    if (!Valid(&s)) return false;
    std::string name;
    in.get();
    std::getline(in, name);
    *out = s, *owner = name;
    return true;
}

}  // namespace ds2coop::net
