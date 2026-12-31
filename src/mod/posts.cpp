#include "mod/posts.hpp"
#include "mod/selfcheck.hpp"
#include "mod/post_claims.hpp"
#include <mutex>
#include "mod/post_guard.hpp"
#include "mod/storage.hpp"
#include "mod/floor.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/edition.hpp"
#include "mod/constructprobe.hpp"
#include <algorithm>
#include <array>

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "mod/worldsync.hpp"
#include "net/posts.hpp"
#include "net/structures.hpp"

namespace ds2coop::posts {
namespace {

using game::Get;
using game::WorldTransform;

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// ---- Layout (floor.cpp, docs/re/floor-cargo-spec.md; the node from the save writer 0x1178570) ----
constexpr std::size_t kMgrReady = 0x10, kPoolCount = 0x30, kPool = 0x38, kLiveCount = 0x60, kAllCount = 0x80;
constexpr std::size_t kNodeCount = 0x24268, kNodeList = 0x24270, kStride = 0x160;
constexpr std::size_t kId = 0x18, kItem = 0x38, kPos = 0x40, kState = 0x83, kCase = 0x84, kContents = 0x88,
                      kAmount = 0x8C, kSlot = 0x98, kFlags = 0xE8, kItemName = 0x44, kLink = 0x28;
// BaggageNode: +0x10 carrier type, +0x18 u64 and +0x20 u32 (the node id; -1: the parent's, +0x40) are what the save
// keeps for a record's node, MULE node handles can differ between saves. A slot: +0 slot type, +8 its node.
constexpr std::size_t kNodeCarrier = 0x10, kNodeKey = 0x18, kNodeId = 0x20, kNodeParent = 0x40, kSlotNode = 0x8;
// A box: a postbox (7), or a station's terminal (8; ids the same on every PC, logs 2026-12-22 to 12-24: 53 seen by two PCs).
// Of a box both lockers are shared, Public and Private (the owner, 2026-12-28: a guest plays in a copy of the host's world, so a private
// piece taken there was there twice); its other slots are not.
constexpr std::uint8_t kCarrierPost = 7, kCarrierStation = 8, kCarrierMulePost = 9;
constexpr std::uint8_t kCarrierMineShelf = 23;  // a mine's output, not shared: only watched (docs/re/mines.md)
constexpr bool IsBox(std::uint8_t carrier) { return carrier == kCarrierPost || carrier == kCarrierStation; }
constexpr double kHostRadius = 300, kGuestRadius = 200;
constexpr ULONGLONG kPollMs = 1000, kSettleMs = 4000, kViewFreshMs = 4000;

// ---- Game calls (floor.cpp's: context L = under the manager lock; NL = they take it) ----
using MoveIntoFn = std::uint8_t(__fastcall*)(void* slot, void* b, std::uint8_t);
using RequestFn = void*(__fastcall*)(void* mgr, std::uint64_t* out_id, void* request);
using RequestInitFn = void(__fastcall*)(void* request);
using DeleteFn = void(__fastcall*)(void* mgr, void* b);
using SlotByTypeFn = void*(__fastcall*)(void* node, std::uint8_t type);
using ItemByNameFn = void*(__fastcall*)(void*, std::uint32_t);

bool g_off = false;  // a fault: posts not shared for this game run

std::uint8_t CallMoveInto(void* slot, void* b) {  // L
    __try {
        return reinterpret_cast<MoveIntoFn>(Get().baggage_move_into)(slot, b, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return 0;
    }
}
void* CallSlotByType(void* node, std::uint8_t type) {  // L
    __try {
        return reinterpret_cast<SlotByTypeFn>(Get().baggage_slot_by_type)(node, type);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return nullptr;
    }
}
std::uint64_t CallRequest(void* mgr, std::uint32_t name, const float pos[3], float c, float k, float a) {  // NL
    alignas(16) std::uint8_t req[0xF0] = {};
    std::uint64_t out = ~0ull;
    __try {
        reinterpret_cast<RequestInitFn>(Get().baggage_request_init)(req);
        std::memcpy(req + 0x10, &name, 4);
        const double p[3] = {pos[0], pos[1], pos[2] + 0.5};
        std::memcpy(req + 0x18, p, 24);
        const float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::memcpy(req + 0x30, rot, 36);
        std::memcpy(req + 0xB4, &c, 4);
        std::memcpy(req + 0xBC, &k, 4);
        std::memcpy(req + 0xC4, &a, 4);
        reinterpret_cast<RequestFn>(Get().baggage_request)(mgr, &out, req);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
        return ~0ull;
    }
    return out;
}
void CallDelete(void* mgr, void* b) {  // NL
    __try {
        reinterpret_cast<DeleteFn>(Get().baggage_delete)(mgr, b);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_off = true;
    }
}
bool KnownName(std::uint32_t name) {
    __try {
        return reinterpret_cast<ItemByNameFn>(Get().baggage_item_by_name)(nullptr, name) != nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The record with this id (the game's find-by-id without its lock), or null.
void* ById(void* mgr, std::uint64_t id) {
    if (!id || id == ~0ull) return nullptr;
    const char* pool = Rd<const char*>(mgr, kPool);
    const auto n = Rd<std::int32_t>(mgr, kPoolCount);
    const std::uint64_t index = (id >> 41) & 0x7FFF;
    if (!pool || n <= 0 || index >= std::uint64_t(n)) return nullptr;
    char* b = const_cast<char*>(pool) + index * kStride;
    const auto state = Rd<std::uint8_t>(b, kState);
    if (state == 0 || state == 3 || Rd<std::uint64_t>(b, kId) != id) return nullptr;
    return b;
}

// Whether this slot is one the players share.
bool SharedSlot(const void* slot) {
    const auto c = Rd<std::uint8_t>(Rd<void*>(slot, kSlotNode), kNodeCarrier);
    if (c == kCarrierMulePost) return true;
    const auto type = Rd<std::uint8_t>(slot, 0);
    return IsBox(c) && (type == kSlotPublic || (type == kSlotPrivate && (session::MyPlayer() == 0 || visit::Here())));
}

// A box a player built has an id of its own on each PC, and two can have the same: the host's key says 1 in `node`, a guest's
// own 2, and PairBuilt pairs them by place.
constexpr std::uint64_t kBuiltHost = 1, kBuiltHere = 2;
bool g_host = false;
net::PostKey KeyOf(const void* node) {
    net::PostKey k;
    k.id = Rd<std::uint32_t>(node, kNodeId);
    if (k.id == 0xFFFFFFFFu) k.id = Rd<std::uint32_t>(Rd<const void*>(node, kNodeParent), kNodeId);
    // A postbox's node id is made from its construction id (stations-sync.md); +0x18 is its entity's id, which differs
    // between PCs (probe 2026-12-23: 656A3929 with 1F03CC... on the host, 1F0676... on the guest). Pair by id only.
    if (!IsBox(Rd<std::uint8_t>(node, kNodeCarrier))) k.node = Rd<std::uint64_t>(node, kNodeKey);
    else if (constructprobe::IsBuiltBox(k.id)) k.node = g_host ? kBuiltHost : kBuiltHere;
    return k;
}
// The key of the post this slot is: a box has one for each locker, KeyOf is its Public one's.
net::PostKey SlotKey(const void* slot) {
    const void* node = Rd<const void*>(slot, kSlotNode);
    return IsBox(Rd<std::uint8_t>(node, kNodeCarrier)) ? LockerKey(KeyOf(node), Rd<std::uint8_t>(slot, 0)) : KeyOf(node);
}

// One post of this world: its slot, and the pieces in it.
struct Piece {
    void* b;
    std::uint64_t id;
    std::uint32_t name;
    float c, k, a;
};
struct LocalPost {
    void* node = nullptr;
    void* slot = nullptr;
    std::uint8_t slot_type = 0, carrier = 0;
    double pos[3] = {};
    std::vector<Piece> pieces;
    bool ambiguous = false;
};

// Test tools: what lies on the mines' shelves, id -> the shelf's node id, from the last scan.
std::map<std::uint64_t, std::uint32_t> g_on_shelves;

// Every record in a post or MULE post slot, by post. Reads only.
bool Scan(void* mgr, std::map<net::PostKey, LocalPost>& out) {
    std::vector<void*> recs;
    for (auto offset : {kLiveCount, kAllCount}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        if (n < 0 || n > 0x10000) return false;
        if (!n) continue;
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        const auto start = recs.size();
        recs.resize(start + n);
        if (!list || !game::ReadMemory(list, recs.data() + start, n * sizeof(void*))) return false;
    }
    if (recs.empty()) return false;
    std::unordered_set<void*> seen;
    g_on_shelves.clear();
    for (void* b : recs) {
        if (!b || Rd<std::uint8_t>(b, kState) != 2 || (Rd<std::uint32_t>(b, kFlags) & 0xA)) continue;
        void* slot = Rd<void*>(b, kSlot);
        void* node = Rd<void*>(slot, kSlotNode);
        const std::uint8_t carrier = Rd<std::uint8_t>(node, kNodeCarrier);
        if (kDevTools && carrier == kCarrierMineShelf) g_on_shelves[Rd<std::uint64_t>(b, kId)] = KeyOf(node).id;
        if (!SharedSlot(slot)) continue;
        if (!seen.insert(b).second || ById(mgr, Rd<std::uint64_t>(b, kId)) != b) continue;
        LocalPost& p = out[SlotKey(slot)];
        if (!p.node) {
            p.node = node, p.slot = slot, p.slot_type = Rd<std::uint8_t>(slot, 0), p.carrier = carrier;
            game::ReadMemory(static_cast<char*>(b) + kPos, p.pos, sizeof(p.pos));
        }
        if (p.node != node || p.slot != slot) p.ambiguous = true;
        p.pieces.push_back({b, Rd<std::uint64_t>(b, kId), Rd<std::uint32_t>(Rd<const void*>(b, kItem), kItemName),
                            Rd<float>(b, kCase), Rd<float>(b, kContents), Rd<float>(b, kAmount)});
    }
    return true;
}

// The node of a post by its key, for a post that is empty here. Both of the manager's node lists: a structure's node
// (a postbox) is only in the second one, +0x24278 (stations-sync.md).
void* NodeByKey(void* mgr, const net::PostKey& key) {
    for (std::size_t offset : {kNodeCount, kNodeCount + 0x10}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        for (std::int32_t i = 0; list && i < n && i < 8192; ++i) {
            void* node = Rd<void*>(list, std::size_t(i) * 8);
            const std::uint8_t c = Rd<std::uint8_t>(node, kNodeCarrier);
            if (!IsBox(c) && c != kCarrierMulePost) continue;
            const auto k = KeyOf(node);
            if (k == key || (IsBox(c) && LockerKey(k, kSlotPrivate) == key)) return node;
        }
    }
    return nullptr;
}

double Dist(const double a[3], const double b[3]) {
    const double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return std::sqrt(x * x + y * y + z * z);
}
double Dist(const double a[3], const float b[3]) {
    const double d[3] = {b[0], b[1], b[2]};
    return Dist(a, d);
}

std::string KeyText(const net::PostKey& k) {
    char b[40];
    std::snprintf(b, sizeof(b), "%08X/%llX", k.id, static_cast<unsigned long long>(k.node));
    return b;
}

// ---- State ----
// Menu callbacks may run under the cargo lock. This lock protects values only.
std::mutex g_labels_mu;
// Neither has a time limit: both stand still while a menu is open here.
std::map<std::uint64_t, std::uint64_t> g_labels;  // the link of a piece made here
std::map<std::uint64_t, std::uint32_t> g_destinations;
std::uint32_t g_label_world = 0;

std::mutex g_guard;
Claims g_claims;
struct Binding {
    net::PostKey key;
    std::uint64_t host;
};
std::map<std::uint64_t, Binding> g_bindings;
std::set<net::PostKey> g_shared_posts;
using Aliases = std::map<net::PostKey, net::PostKey>;
Aliases g_aliases;  // local to host, under g_guard
net::PostKey WireKey(net::PostKey local) {
    const auto i = g_aliases.find(local);
    return i == g_aliases.end() ? local : i->second;
}
// This world's own pieces that were in a shared post at first sight and mirror no host piece (step 3 keeps them):
// only this world has them, so the guest takes them freely (the MULE case, 2026-12-11). A piece put in later is
// not here: it waits for the host's copy and its binding, then goes through a reservation.
std::map<std::uint64_t, net::PostKey> g_originals;
// Guest: pieces in boxes that are the host's, or on their way to it: not free to take until they mirror a piece of the host's.
std::unordered_set<std::uint64_t> g_waiting;
std::map<std::uint64_t, Request> g_requests;
std::set<std::uint64_t> g_binned;  // under g_guard
std::uint32_t g_ticket = 0, g_epoch[4]{};
bool g_hook = false;
bool g_active = false;
void* g_mgr = nullptr;
void* g_entity = nullptr;
ULONGLONG g_settle_until = 0, g_poll_ms = 0;
struct Removal {
    std::uint64_t id;
    net::PostKey key;
    bool adopted = false;
};
std::vector<Removal> g_to_delete;

// Host: pieces a guest put in, made and to be moved into the post once they appear.
struct HostMake {
    std::uint64_t id;
    net::PostKey key;
    std::uint8_t slot_type;
    ULONGLONG until;
};
std::vector<HostMake> g_host_makes;
// Host: the piece made for each guest's put (guest slot, its own record id, the item's name): one, however often it is
// sent. The name: a guest that started its game again can use an id once more.
struct HostMade {
    std::uint64_t id;
    ULONGLONG ms;
};
std::map<std::tuple<int, std::uint64_t, std::uint32_t>, HostMade> g_host_made;

// Guest.
struct Mirror {  // a host piece and this world's piece for it
    std::uint64_t local = 0;
    bool made = false;     // made by the mod (else one of this world's own, adopted)
    ULONGLONG made_ms = 0;  // when the create was asked (0: in the post)
    std::uint64_t link = 0;  // the host's order link
    ULONGLONG lost_ms = 0;    // no such record here any more: since when
    ULONGLONG unseen_ms = 0;  // the host is still making its piece for ours: since when (0: it was in its list)
};
struct GuestPost {
    std::map<std::uint64_t, ULONGLONG> missing;
    std::map<std::uint64_t, ULONGLONG> extra;  // local ids the host's MULE box does not have -> first list without it
    ULONGLONG first_seen = 0;
    bool seen = false;                       // its pieces at first sight are known
    std::size_t no_post_logged = 0;          // the host piece count last logged as "not loaded here"
    std::unordered_set<std::uint64_t> old;   // this world's pieces there at first sight
    std::unordered_map<std::uint64_t, Mirror> mirrors;  // host id -> mirror
    std::unordered_map<std::uint64_t, ULONGLONG> put;   // local ids sent as PUT -> when
    // Host ids gone from here: stale snapshots are ignored; forgotten once not listed for 10 s (it may come back).
    std::unordered_map<std::uint64_t, ULONGLONG> taken;
};
std::map<net::PostKey, GuestPost> g_gposts;
std::map<net::PostKey, net::Post> g_host_posts;  // the host's newest view of each post
std::map<net::PostKey, ULONGLONG> g_host_post_ms;
std::set<net::PostKey> g_host_keys;  // the host's posts near this guest that hold anything
ULONGLONG g_host_keys_ms = 0;
std::unordered_set<std::uint64_t> g_made;  // local ids the mod made (never sent as PUT)
std::unordered_set<std::uint64_t> g_copied;  // what lay in the boxes when this copy of the host's world stood: the host's
bool g_copied_known = false;
// Guest: pieces asked for that did not show within kMakeWaitMs; deleted if they show up later (a second one was
// asked for meanwhile: kept, it would be doubled in the post). Forgotten after 5 minutes.
std::unordered_map<std::uint64_t, ULONGLONG> g_late;
// The floor's creates took 12-22 s in the 2026-12-13 tests (issue #31): a post's made piece gets 60 s.
constexpr ULONGLONG kMakeWaitMs = 60000;

struct MoveIn {
    std::uint64_t id;
    net::PostKey key;
    std::uint8_t slot_type;
    bool seen = false;  // it appeared, and a poll was made for it at once
};
std::vector<MoveIn> g_move_in;
// Guest: host pieces MULEs took from you, asked into the host's post: your copy -> last asked, tries. Not takeable
// meanwhile (g_stowing, under g_guard); after 4 tries your own again for a minute.
struct Stow {
    ULONGLONG ms = 0;
    int tries = 0;
};
std::unordered_map<std::uint64_t, Stow> g_stows;
std::unordered_set<std::uint64_t> g_stowing;
std::unordered_set<std::uint64_t> g_deposits;  // confirmed floor -> normal post
struct PostLocation {
    std::uint8_t type;
    std::array<double, 3> pos;
    std::set<std::uint64_t> published;
};
std::map<net::PostKey, PostLocation> g_locations;
std::map<net::PostKey, std::string> g_pair_report;

// Test tools: the mines' shelves here and at the host, and how each piece leaves one: by the cargo menu (a take the host can decide,
// as in a locker) or by hand (one nobody is asked about). docs/re/mines.md says what is built from it.
struct Shelf {
    std::uint32_t list_id = 0;
    int pieces = 0, sum = 0, host_pieces = -1, host_sum = 0;  // host_*: under g_guard
    std::string said;
};
std::map<std::uint32_t, Shelf> g_shelves;
std::map<std::uint64_t, std::uint32_t> g_shelf_before;

void WatchShelves(void* mgr, ULONGLONG since_menu) {
    static int s_lines = 0;
    for (const auto& [id, node] : g_shelf_before) {
        if (g_on_shelves.contains(id) || s_lines++ >= 300) continue;
        void* b = ById(mgr, id);
        void* to = Rd<void*>(Rd<void*>(b, kSlot), kSlotNode);
        char where[40] = "nowhere: it is gone";
        if (b) std::snprintf(where, sizeof(where), to ? "carrier %u" : "the ground", Rd<std::uint8_t>(to, kNodeCarrier));
        LOG("[mine] shelf %08X: piece %llX left it for %s, the cargo menu was open %llu ms ago", node, static_cast<unsigned long long>(id), where,
            static_cast<unsigned long long>(since_menu));
    }
    g_shelf_before = g_on_shelves;
    std::vector<net::ListItem> items;
    std::lock_guard lock(g_guard);
    for (auto& [node, s] : g_shelves) s.pieces = s.sum = 0;
    for (const auto& [id, node] : g_on_shelves) {
        Shelf& s = g_shelves[node];
        ++s.pieces, s.sum ^= static_cast<int>((id ^ (id >> 23) ^ (id >> 41)) & 0x7FFFFF);
    }
    for (auto& [node, s] : g_shelves) {
        char now[120];
        if (g_host) {
            if (!s.list_id) s.list_id = worldsync::NewId();
            items.push_back({s.list_id, 0, {net::StationEvent({net::kMineShelf, 0, node, {s.pieces, s.sum}})}});
            std::snprintf(now, sizeof(now), "%d piece(s)", s.pieces);
        } else if (s.host_pieces < 0) {
            std::snprintf(now, sizeof(now), "%d piece(s) here, the host has said nothing of it", s.pieces);
        } else {
            std::snprintf(now, sizeof(now), "%d piece(s) here, %d at the host: %s", s.pieces, s.host_pieces,
                          s.pieces == s.host_pieces && s.sum == s.host_sum ? "the same ones" : "NOT the same");
        }
        if (s.said != now && s_lines++ < 300) LOG("[mine] shelf %08X: %s", node, now);
        s.said = now;
    }
    if (g_host && !items.empty()) worldsync::Publish(worldsync::kShelves, items);
}

void Reset() {
    Destinations(0, {});
    g_shelves.clear(), g_shelf_before.clear();
    g_locations.clear();
    g_pair_report.clear();
    {
        std::lock_guard lock(g_guard);
        g_bindings.clear();
        g_shared_posts.clear();
        g_aliases.clear();
        g_originals.clear();
        g_waiting.clear();
        g_stowing.clear();
        for (auto& [id, r] : g_requests)
            if (r.op.kind == net::PostOpKind::reserve) r.op.kind = net::PostOpKind::cancel;
    }
    g_move_in.clear();
    g_stows.clear();
    g_host_made.clear();
    g_deposits.clear();
    g_host_makes.clear(), g_gposts.clear(), g_host_posts.clear(), g_host_post_ms.clear(), g_host_keys.clear();
    g_host_keys_ms = 0, g_made.clear(), g_to_delete.clear(), g_late.clear();
    g_copied.clear(), g_copied_known = false;
}

// One node may be in both registration lists and the live scan.
using Nodes = std::map<std::uint32_t, std::set<void*>>;
Nodes MuleNodes(void* mgr, const std::map<net::PostKey, LocalPost>& posts) {
    Nodes nodes;
    for (const auto& [key, p] : posts)
        if (p.carrier == kCarrierMulePost) nodes[key.id].insert(p.node);
    for (std::size_t offset : {kNodeCount, kNodeCount + 0x10}) {
        const auto n = Rd<std::int32_t>(mgr, offset);
        void* const* list = Rd<void* const*>(mgr, offset + 8);
        if (!list || n <= 0 || n > 8192) continue;
        for (int i = 0; i < n; ++i) {
            void* node = Rd<void*>(list, std::size_t(i) * 8);
            if (node && Rd<std::uint8_t>(node, kNodeCarrier) == kCarrierMulePost)
                nodes[KeyOf(node).id].insert(node);
        }
    }
    return nodes;
}

void* VerifiedSlot(void* node, std::uint8_t type) {
    if (!node || type >= 63) return nullptr;
    void* slot = CallSlotByType(node, type);
    return slot && Rd<void*>(slot, kSlotNode) == node && Rd<std::uint8_t>(slot, 0) == type ? slot : nullptr;
}

// Advertise the last withdrawal explicitly. Never infer empty from an unloaded node.
void IncludeEmpty(void* mgr, std::map<net::PostKey, LocalPost>& posts) {
    for (const auto& [key, p] : posts)
        if ((p.carrier == kCarrierMulePost || IsBox(p.carrier)) && !p.ambiguous)
            g_locations.try_emplace(key, PostLocation{p.slot_type, {p.pos[0], p.pos[1], p.pos[2]}, {}});
    if (g_locations.empty()) return;
    const auto nodes = MuleNodes(mgr, posts);
    for (const auto& [key, loc] : g_locations) {
        if (posts.contains(key)) continue;
        // A box: the game keeps the pieces of every box of the world, near or not, so one without any is empty.
        if (void* node = nodes.contains(key.id) ? nullptr : NodeByKey(mgr, key)) {
            if (void* slot = VerifiedSlot(node, loc.type)) {
                auto& p = posts[key];
                p.node = node, p.slot = slot, p.slot_type = loc.type, p.carrier = Rd<std::uint8_t>(node, kNodeCarrier);
                std::copy(loc.pos.begin(), loc.pos.end(), p.pos);
            }
            continue;
        }
        if (!nodes.contains(key.id)) continue;
        for (void* node : nodes.at(key.id)) {
            if (KeyOf(node) != key) continue;
            void* slot = VerifiedSlot(node, loc.type);
            if (!slot) continue;
            auto& p = posts[key];
            p.node = node;
            p.slot = slot;
            p.slot_type = loc.type;
            p.carrier = kCarrierMulePost;
            std::copy(loc.pos.begin(), loc.pos.end(), p.pos);
            break;
        }
    }
}

// Guest: a postbox the host lists that is empty here is not in the scan; take its node by id so the host's pieces
// can be made in it. A MULE post is paired by ResolvePosts instead.
void IncludeEmptyPostboxes(void* mgr, std::map<net::PostKey, LocalPost>& posts) {
    for (const auto& key : g_host_keys) {
        const auto v = g_host_posts.find(key);
        if (v == g_host_posts.end() || !IsBox(v->second.carrier) || posts.contains(key)) continue;
        void* node = NodeByKey(mgr, key);
        void* slot = VerifiedSlot(node, v->second.slot_type);
        if (!slot) continue;
        auto& p = posts[key];
        p.node = node;
        p.slot = slot;
        p.slot_type = v->second.slot_type;
        p.carrier = v->second.carrier;
        for (int i = 0; i < 3; ++i) p.pos[i] = v->second.pos[i];
    }
}

// ---- Host ----
void HostPublish(void* mgr, const std::map<net::PostKey, LocalPost>& posts) {
    // An incomplete scan is never withdrawal evidence. Stop advertising a
    // changed MULE post until each missing record has a verified destination
    // or an acknowledged guest TAKE. Other posts keep updating independently.
    std::set<net::PostKey> uncertain;
    for (const auto& [key, p] : posts) {
        if (p.carrier != kCarrierMulePost || p.ambiguous) continue;
        auto& previous = g_locations.at(key).published;
        std::set<std::uint64_t> current;
        for (const auto& piece : p.pieces) current.insert(piece.id);
        for (auto id : previous) {
            if (current.contains(id)) continue;
            void* b = ById(mgr, id);
            void* node = Rd<void*>(Rd<void*>(b, kSlot), kSlotNode);
            if (!storage::WasCarried(b) && !TakenToCarrier(node, SharedSlot(Rd<void*>(b, kSlot)), (Rd<std::uint32_t>(node, kNodeId) & bodies::kBodyIdBit) != 0))
                uncertain.insert(key);
        }
        if (!uncertain.contains(key)) previous.swap(current);
    }
    for (int slot = 1; slot <= 3; ++slot) {
        void* body = game::BodyInSlot(slot);
        WorldTransform t{};
        if (!body || !game::GetWorldTransform(body, &t)) continue;
        std::vector<std::vector<std::uint8_t>> msgs;
        std::vector<net::PostKey> keys;
        for (const auto& [key, p] : posts) {
            if (uncertain.contains(key) || p.ambiguous || Dist(t.pos, p.pos) > kHostRadius || keys.size() >= net::kPostKeysMax) continue;
            net::Post m;
            m.key = key, m.slot_type = p.slot_type, m.carrier = p.carrier;
            for (int i = 0; i < 3; ++i) m.pos[i] = static_cast<float>(p.pos[i]);
            for (const Piece& x : p.pieces) m.pieces.push_back({x.id, x.name, x.c, x.k, x.a, Rd<std::uint64_t>(x.b, kLink)});
            msgs.push_back(net::EncodePost(m));
            keys.push_back(key);
        }
        msgs.push_back(net::EncodePostKeys(keys));
        session::SendPostsTo(slot, std::move(msgs));
    }
}

void HostOps(void* mgr, std::map<net::PostKey, LocalPost>& posts, ULONGLONG now) {
    for (int slot = 1; slot <= 3; ++slot) {
        std::vector<net::PostOp> ops;
        session::TakePostOps(slot, &ops);
        for (const net::PostOp& o : ops) {
            const auto it = posts.find(o.key);
            if (o.kind == net::PostOpKind::stow) {
                void* node = it != posts.end() ? it->second.node : NodeByKey(mgr, o.key);
                if (node && Rd<std::uint8_t>(node, kNodeCarrier) == kCarrierMulePost &&
                    floor::StowHeld(o.host_id, slot, node, o.slot_type)) {
                    std::lock_guard lock(g_guard);
                    g_claims.Reuse(o.host_id);
                }
            } else if (o.kind != net::PostOpKind::put) {
                if (!session::PlayerConnected(slot)) continue;
                net::PostOp reply = o;
                reply.kind = net::PostOpKind::receipt;
                void* record = ById(mgr, o.host_id);
                const bool there = it != posts.end() && !it->second.ambiguous && SharedSlot(Rd<void*>(record, kSlot)) &&
                    SlotKey(Rd<void*>(record, kSlot)) == o.key && !(Rd<std::uint32_t>(record, kFlags) & 0xA) &&
                    std::any_of(it->second.pieces.begin(), it->second.pieces.end(),
                                [&](const Piece& x) { return x.id == o.host_id; });
                const bool order = Rd<std::uint64_t>(record, kLink) != 0 && floor::IsHost();
                if (o.kind == net::PostOpKind::reserve) {
                    std::lock_guard lock(g_guard);
                    // Lost order cargo: the game uses it up when it comes out of a slot. Only you can take it.
                    const bool may = there && !(order && (Rd<std::uint32_t>(record, kFlags) & 0x1020) == 0x1020);
                    if (!g_hook || !g_claims.Reserve(slot, o, may)) continue;
                    reply.kind = net::PostOpKind::grant;
                } else {
                    bool consume;
                    {
                        std::lock_guard lock(g_guard);
                        consume = o.kind == net::PostOpKind::take && g_claims.Owns(slot, o);
                    }
                    if (consume) {
                        if (!there) continue;  // an unloaded post is not proof of deletion
                        if (!order) CallDelete(mgr, record);
                        else if (!floor::HoldFromPost(o.host_id, slot)) continue;  // the guest asks again
                        if (g_off) return;
                        if (auto loc = g_locations.find(o.key); loc != g_locations.end())
                            loc->second.published.erase(o.host_id);
                        LOG("[posts] guest %d committed %llX ticket %u", slot,
                            static_cast<unsigned long long>(o.host_id), o.ticket);
                        std::erase_if(it->second.pieces, [&](const Piece& x) { return x.id == o.host_id; });
                    }
                    std::lock_guard lock(g_guard);
                    if (!g_claims.Finish(slot, o)) continue;
                    if (consume && order) g_claims.Reuse(o.host_id);
                }
                if (reply.kind == net::PostOpKind::grant)
                    LOG("[posts] guest %d granted %llX ticket %u", slot, static_cast<unsigned long long>(o.host_id), o.ticket);
                session::SendPostsTo(slot, {net::EncodePostOps(std::span(&reply, 1))});
            } else {
                if (!KnownName(o.name)) {
                    LOG("[posts] guest %d put name %08X in post %s: unknown name here, not made", slot, o.name,
                        KeyText(o.key).c_str());
                    continue;
                }
                void* node = it != posts.end() ? it->second.node : NodeByKey(mgr, o.key);
                if (!node && BuiltLocker(o.key, kBuiltHost)) continue;  // the box was taken away: the guest keeps its piece
                const bool mule = node && Rd<std::uint8_t>(node, kNodeCarrier) == kCarrierMulePost;
                const auto answer = [&](std::uint64_t made) {
                    if (!mule) return;
                    net::PostOp reply = o;
                    reply.kind = net::PostOpKind::made, reply.host_id = made, reply.name = 0;
                    reply.ticket = static_cast<std::uint32_t>(o.host_id);
                    session::SendPostsTo(slot, {net::EncodePostOps(std::span(&reply, 1))});
                };
                auto& made = g_host_made[{slot, o.host_id, o.name}];
                if (made.ms && (now - made.ms < 60000 || ById(mgr, made.id))) {
                    answer(made.id);
                    continue;
                }
                const std::uint64_t id = CallRequest(mgr, o.name, o.pos, o.case_life, o.contents_life, o.amount);
                if (id != ~0ull) made = {id, now}, answer(id);
                if (id != ~0ull) g_host_makes.push_back({id, o.key, o.slot_type, now + 10000});
                LOG("[posts] guest %d put name %08X in post %s: %s %llX", slot, o.name, KeyText(o.key).c_str(),
                    id == ~0ull ? "the game refused to make it" : "made as", static_cast<unsigned long long>(id));
            }
        }
    }
}

// Only paired, non-personal camp stock can follow a host withdrawal.
// Protect order links (a lost parcel's aside), prior carriers, floor STORE and pending deposits independently.
bool CampStock(void* b, std::uint64_t id) {
    return b && StockLink(Rd<std::uint64_t>(b, kLink)) && !storage::WasCarried(b) && !g_deposits.contains(id) &&
           floor::StoredMirror(id) == floor::StorageAccess::untracked;
}

// ---- Guest ----
// Your own cargo that MULEs put in their post. Order cargo of your own world stays yours: its order fails without it.
bool Stolen(const Piece& x, bool mule) {
    return mule && storage::WasCarried(x.b) && !Rd<std::uint64_t>(x.b, kLink) &&
           floor::StoredMirror(x.id) == floor::StorageAccess::untracked;
}

// The host made its piece for one of yours: yours is its mirror from now on.
void NoteMade(const net::PostOp& o, ULONGLONG now) {
    const auto it = g_gposts.find(o.key);
    if (it == g_gposts.end()) return;
    GuestPost& gp = it->second;
    const auto put = std::find_if(gp.put.begin(), gp.put.end(),
                                  [&](const auto& p) { return static_cast<std::uint32_t>(p.first) == o.ticket; });
    if (put == gp.put.end()) return;
    const std::uint64_t local = put->first;
    gp.put.erase(put);
    if (const auto m = gp.mirrors.find(o.host_id); m != gp.mirrors.end()) {  // shown before this answer: a copy was made
        if (m->second.made_ms) g_late[m->second.local] = now;
        else g_to_delete.push_back({m->second.local, o.key, false});
        std::erase_if(g_move_in, [&](const MoveIn& x) { return x.id == m->second.local; });
    }
    gp.mirrors[o.host_id] = {.local = local, .made = true, .unseen_ms = now};
    g_made.insert(local);
    LOG("[posts] %llX, taken from you by MULEs, is shared: host piece %llX in post %s",
        static_cast<unsigned long long>(local), static_cast<unsigned long long>(o.host_id), KeyText(o.key).c_str());
}

// Keep wire keys intact for reservations. Rename only this poll's local scan, never a game node.
Aliases ResolvePosts(void* mgr, std::map<net::PostKey, LocalPost>& posts, ULONGLONG now) {
    Aliases aliases;
    if (g_host_keys.empty() || !g_host_keys_ms || now - g_host_keys_ms > kViewFreshMs) return aliases;
    auto nodes = MuleNodes(mgr, posts);
    for (const auto& key : g_host_keys) {
        const auto v = g_host_posts.find(key);
        if (v == g_host_posts.end() || v->second.carrier != kCarrierMulePost) continue;
        const auto& view = v->second;
        const bool complete = g_host_keys.size() < net::kPostKeysMax;
        const bool fresh = now - g_host_post_ms[key] <= kViewFreshMs;
        const auto& all = nodes[key.id];
        std::size_t hosts = 0, siblings = 0;
        for (const auto& other : g_host_keys) {
            hosts += other.id == key.id;
            siblings += SameMuleFamily(other, key);
        }
        // A shared high word distinguishes different posts with the same parent ID.
        // No proximity guess. Two equally plausible candidates must stay blocked.
        const bool family = all.size() > 1 || hosts > 1;
        void* node = nullptr;
        std::size_t matches = 0;
        for (void* candidate : all) {
            if (family && !SameMuleFamily(KeyOf(candidate), key)) continue;
            node = candidate;
            ++matches;
        }
        const auto local = node ? KeyOf(node) : net::PostKey{};
        const auto found = posts.find(local);
        const bool paired = matches == 1 && (local == key ||
            (!g_host_keys.contains(local) && PairMulePost(local, key, matches,
                family ? siblings : hosts, true, complete)));
        void* slot = nullptr;
        if (fresh && paired && view.slot_type < 63) {
            if (found == posts.end()) slot = VerifiedSlot(node, view.slot_type);
            else if (found->second.node == node && !found->second.ambiguous &&
                     found->second.slot_type == view.slot_type) slot = found->second.slot;
        }
        if (!slot || (local != key && posts.contains(key))) {
            char detail[210];
            std::snprintf(detail, sizeof(detail),
                "locals=%zu hosts=%zu familyMatches=%zu/%zu sameSlot=%d slot=%u complete=%d fresh=%d pieces=%zu",
                all.size(), hosts, matches, siblings, slot != nullptr, view.slot_type, complete, fresh, view.pieces.size());
            if (g_pair_report[key] != detail) {
                LOG("[posts] cannot pair %s: %s", KeyText(key).c_str(), detail);
                g_pair_report[key] = detail;
            }
            continue;
        }
        g_pair_report.erase(key);
        if (found == posts.end()) {
            auto& empty = posts[key];
            empty.node = node;
            empty.slot = slot;
            empty.slot_type = view.slot_type;
            empty.carrier = view.carrier;
            for (int i = 0; i < 3; ++i) empty.pos[i] = view.pos[i];
        } else if (local != key) {
            auto entry = posts.extract(found);
            entry.key() = key;
            posts.insert(std::move(entry));
        }
        if (local != key) aliases.emplace(local, key);
    }
    return aliases;
}

// What is in the built boxes here, by node id: all of it, and what is in no box of the host's. For their removal (KeepsBox).
struct BoxHolds {
    std::size_t pieces = 0, unshared = 0;
};
std::map<std::uint32_t, BoxHolds> g_box_holds;  // under g_guard
ULONGLONG g_box_ms = 0;                         // under g_guard: when it was last counted
void CountBoxes(const std::map<net::PostKey, LocalPost>& posts, ULONGLONG now) {
    std::lock_guard lock(g_guard);
    g_box_holds.clear(), g_box_ms = now;
    for (const auto& [key, p] : posts) {
        if (!IsBox(p.carrier) || (!BuiltLocker(key, kBuiltHost) && !BuiltLocker(key, kBuiltHere))) continue;
        BoxHolds& h = g_box_holds[key.id];
        for (const Piece& x : p.pieces) ++h.pieces, h.unshared += !g_bindings.contains(x.id);
    }
}

// Host: every built box goes out, an empty one too: the guests know it only by this.
void IncludeBuilt(void* mgr, std::map<net::PostKey, LocalPost>& posts) {
    for (const auto& b : constructprobe::BuiltBoxes())
    for (const std::uint8_t type : kLockers) {
        const net::PostKey key = LockerKey({b.node, kBuiltHost}, type);
        auto it = posts.find(key);
        if (it == posts.end()) {
            void* node = NodeByKey(mgr, key);
            void* slot = VerifiedSlot(node, type);
            if (!slot) continue;
            it = posts.emplace(key, LocalPost{}).first;
            it->second.node = node, it->second.slot = slot, it->second.slot_type = type;
            it->second.carrier = Rd<std::uint8_t>(node, kNodeCarrier);
        }
        std::copy(std::begin(b.pos), std::end(b.pos), it->second.pos);
    }
}

// Guest: this world's built boxes under the key of the host's at the same place. One the host does not have is only yours.
void PairBuilt(void* mgr, std::map<net::PostKey, LocalPost>& posts, Aliases* aliases, ULONGLONG now) {
    const bool fresh = g_host_keys_ms && now - g_host_keys_ms <= kViewFreshMs;
    for (const auto& b : constructprobe::BuiltBoxes())
    for (const std::uint8_t type : kLockers) {
        const net::PostKey local = LockerKey({b.node, kBuiltHere}, type), wanted = LockerKey({0, kBuiltHost}, type);
        auto found = posts.extract(local);
        if (!fresh) continue;
        for (const net::PostKey& key : g_host_keys) {
            const auto v = g_host_posts.find(key);
            if (key.node != wanted.node || v == g_host_posts.end() || !IsBox(v->second.carrier) || Dist(b.pos, v->second.pos) > 0.7) continue;
            if (found) {
                found.key() = key;
                posts.insert(std::move(found));
            } else {
                void* node = NodeByKey(mgr, local);
                void* slot = VerifiedSlot(node, type);
                if (!slot) break;
                LocalPost& p = posts[key];
                p.node = node, p.slot = slot, p.slot_type = type, p.carrier = Rd<std::uint8_t>(node, kNodeCarrier);
            }
            std::copy(std::begin(b.pos), std::end(b.pos), posts.at(key).pos);
            aliases->emplace(local, key);
            break;
        }
    }
}

// Guest: the host's pieces that lie in boxes here, by their id: the box's node id. A guest's save leaves them out (floor.cpp): they
// are in the host's. Those the mod made; in a copy of a built box all of them, as the save leaves that box out too. Kept
// when the link drops, until a world is loaded.
std::unordered_map<std::uint64_t, std::uint32_t> g_not_saved;  // under g_guard
void NoteNotSaved(const std::map<net::PostKey, LocalPost>& posts) {
    const auto built = constructprobe::BuiltBoxes();
    for (const auto& [key, gp] : g_gposts) {
        const auto p = posts.find(key);
        if (p == posts.end() || !IsBox(p->second.carrier)) continue;
        const auto node = Rd<std::uint32_t>(p->second.node, kNodeId);
        const bool copy = std::any_of(built.begin(), built.end(), [&](const auto& b) { return b.node == node && b.copy; });
        for (const auto& [host, m] : gp.mirrors)
            if (m.made || copy) g_not_saved[m.local] = node;
    }
}

void GuestOps(void* mgr, std::map<net::PostKey, LocalPost>& posts, const double me[3], ULONGLONG now) {
    std::set<net::PostKey> todo;
    for (const auto& [key, p] : posts)
        if (Dist(me, p.pos) <= kGuestRadius) todo.insert(key);
    for (const auto& [key, v] : g_host_posts)
        if (Dist(me, v.pos) <= kGuestRadius && g_host_keys.count(key)) todo.insert(key);
    for (const net::PostKey& key : todo) {
        const auto lp = posts.find(key);
        static const LocalPost kEmpty;
        const LocalPost& here = lp != posts.end() ? lp->second : kEmpty;
        const auto hv = g_host_posts.find(key);
        const bool host_has = g_host_keys.count(key) != 0;
        // Only with a fresh answer from the host: its key list, and its view of this post if it lists it.
        if (!g_host_keys_ms || now - g_host_keys_ms > kViewFreshMs) continue;
        if (host_has && (hv == g_host_posts.end() || now - g_host_post_ms[key] > kViewFreshMs)) continue;
        // A full list may be cut short (the host sends at most kPostKeysMax posts and kPostPiecesMax pieces a post):
        // a post missing from a full key list is not known to be empty, and a piece missing from a full post is not
        // known to be gone. Nothing of yours is deleted on such a list (review 2026-12-13).
        // An unpaired local MULE key has no authority over stock. Personal
        // floor recoveries use StoredMirror independently of these aliases.
        if (!host_has && here.carrier == kCarrierMulePost) {
            // A box the host does not list, under no key of the same camp: its camp stock is only in this world, so it is
            // yours to take. Until now the menu showed it and every take was refused (2026-12-24 01:55, 02:28: 4 pieces).
            if (std::none_of(g_host_keys.begin(), g_host_keys.end(), [&](const net::PostKey& k) { return k.id == key.id; }))
                for (const Piece& x : here.pieces)
                    if (CampStock(x.b, x.id)) g_gposts[key].old.insert(x.id);
            continue;
        }
        if (!host_has && g_host_keys.size() >= net::kPostKeysMax) continue;
        static const std::vector<net::PostPiece> kNone;
        const std::vector<net::PostPiece>& host = host_has ? hv->second.pieces : kNone;
        GuestPost& gp = g_gposts[key];
        // A missing carrier is not an empty shelf. Wait without minting loose copies.
        if (host_has && (here.ambiguous || !here.slot || here.carrier != hv->second.carrier || here.slot_type != hv->second.slot_type)) {
            if (gp.no_post_logged != host.size()) {
                gp.no_post_logged = host.size();
                LOG("[posts] post %s has no matching loaded slot for %zu host piece(s)", KeyText(key).c_str(), host.size());
            }
            continue;
        }
        gp.no_post_logged = 0;
        const bool mule_post = here.carrier == kCarrierMulePost, box = IsBox(here.carrier);
        const auto ordered = [](const void* b) { return Rd<std::uint64_t>(b, kLink) != 0; };
        std::unordered_map<std::uint64_t, const Piece*> local;
        for (const Piece& x : here.pieces) local[x.id] = &x;
        if (!gp.first_seen) gp.first_seen = now;
        if (!gp.seen && !StockReady(!here.pieces.empty(), now - gp.first_seen)) continue;
        if (!gp.seen && lp != posts.end()) {
            gp.seen = true;
            for (const Piece& x : here.pieces)
                if (!Stolen(x, mule_post)) gp.old.insert(x.id);
        }
        std::unordered_set<std::uint64_t> host_ids;
        for (const net::PostPiece& h : host) host_ids.insert(h.host_id);
        std::unordered_set<std::uint64_t> mapped_local;
        std::erase_if(gp.taken, [&](auto& t) {
            if (host_ids.count(t.first)) t.second = now;
            return now - t.second > 10000;
        });
        // 0. Host pieces you carried and MULEs took (the floor keeps them for you): into the host's post, for everyone.
        for (const Piece& x : here.pieces) {
            std::uint64_t hid = 0;
            if (!mule_post || floor::StoredMirror(x.id) == floor::StorageAccess::untracked || !floor::MirrorHostId(x.id, &hid))
                continue;
            Stow& st = g_stows[x.id];
            std::lock_guard lock(g_guard);
            if (host_ids.count(hid) && !gp.mirrors.count(hid)) {
                floor::ForgetStored(x.id);
                gp.mirrors[hid] = {x.id, true, 0};
                gp.taken.erase(hid), gp.old.erase(x.id), g_made.insert(x.id);
                g_stows.erase(x.id), g_stowing.erase(x.id);
                LOG("[posts] %llX, the host's piece %llX taken from you by MULEs, is in the host's post %s too",
                    static_cast<unsigned long long>(x.id), static_cast<unsigned long long>(hid), KeyText(key).c_str());
            } else if (now - st.ms >= (st.tries >= 4 ? 60000u : 5000u)) {
                if (st.tries >= 4) st.tries = 0;
                if (floor::StoredMirror(x.id) != floor::StorageAccess::granted) continue;
                st.ms = now;
                if (++st.tries == 4) {
                    g_stowing.erase(x.id);
                    LOG("[posts] %llX: the host did not put its piece %llX in post %s; yours to take",
                        static_cast<unsigned long long>(x.id), static_cast<unsigned long long>(hid), KeyText(key).c_str());
                    continue;
                }
                net::PostOp o;
                o.kind = net::PostOpKind::stow, o.key = key, o.slot_type = here.slot_type, o.host_id = hid, o.ticket = 1;
                session::QueuePostOp(o);
                g_stowing.insert(x.id);
            }
        }
        // 1. Mirrors: the host piece gone -> delete ours; ours left the post -> TAKE.
        for (auto it = gp.mirrors.begin(); it != gp.mirrors.end();) {
            Mirror& m = it->second;
            const bool in_post = local.count(m.local) != 0;
            if (m.made_ms && !in_post) {  // being made: moved in below when it appears
                if (now - m.made_ms > kMakeWaitMs) {
                    LOG("[posts] mirror %llX for host %llX in post %s did not appear in %llu s: asked again (that one is "
                        "deleted if it shows up later)", static_cast<unsigned long long>(m.local),
                        static_cast<unsigned long long>(it->first), KeyText(key).c_str(), kMakeWaitMs / 1000);
                    g_late[m.local] = now;
                    std::erase_if(g_move_in, [&](const MoveIn& x) { return x.id == m.local; });
                    it = gp.mirrors.erase(it);
                    continue;
                }
                mapped_local.insert(m.local), ++it;
                continue;
            }
            m.made_ms = 0;
            if (!in_post) {
                // Streaming, vehicle transfers and unloads can all remove a record from Scan.
                // Only a verified move onto our own carrier justifies a destructive TAKE.
                void* record = ById(mgr, m.local);
                // A copy of a built box that was made again: the pieces in the old one went with it.
                if (record) m.lost_ms = 0;
                else if (BuiltLocker(key, kBuiltHost) && here.slot) {
                    if (!m.lost_ms) m.lost_ms = now;
                    if (now - m.lost_ms > 10000) {
                        g_made.erase(m.local);
                        it = gp.mirrors.erase(it);
                        continue;
                    }
                }
                void* node = Rd<void*>(Rd<void*>(record, kSlot), kSlotNode);
                if (!TakenToCarrier(node, SharedSlot(Rd<void*>(record, kSlot)),
                                    (Rd<std::uint32_t>(node, kNodeId) & bodies::kBodyIdBit) &&
                                        node != Rd<void*>(mgr, 0x24288) && node != Rd<void*>(mgr, 0x24290))) {
                    ++it;
                    continue;
                }
                // The reservation service retries TAKE until the host acknowledges.
                gp.taken[it->first] = now;
                g_made.erase(m.local);  // yours now: shared again if MULEs take it
                g_copied.erase(m.local);  // or if you put it into a box
                if (m.link) floor::AdoptTaken(it->first, m.local, m.link);
                it = gp.mirrors.erase(it);
                continue;
            }
            const bool gone = !host_ids.count(it->first);
            if (!gone) m.unseen_ms = 0;
            else if (m.unseen_ms) {
                if (now - m.unseen_ms > 90000) {
                    LOG("[posts] host piece %llX never came: %llX is only yours", static_cast<unsigned long long>(it->first),
                        static_cast<unsigned long long>(m.local));
                    g_made.erase(m.local), gp.old.insert(m.local);
                    it = gp.mirrors.erase(it);
                    continue;
                }
                mapped_local.insert(m.local), ++it;
                continue;
            }
            const bool mule = here.carrier == kCarrierMulePost;
            const bool complete = gone && host_has && host.size() < net::kPostPiecesMax &&
                                  g_host_keys.size() < net::kPostKeysMax;
            const bool confirmed = !mule || MissingTwice(complete, g_host_post_ms[key], gp.missing[it->first]);
            // Or the copy of the host's piece in a box: its order would fail without it, so order cargo stays (the host refuses it).
            const bool pairedLoot = !m.made && (mule ? CampStock(local.at(m.local)->b, m.local) : box && !ordered(local.at(m.local)->b));
            if (gone && (!confirmed || !MayRemoveMirror(m.made || pairedLoot, host_has, host.size(), false))) {
                mapped_local.insert(m.local), ++it;
                continue;
            }
            if (!host_ids.count(it->first)) {
                g_to_delete.push_back({m.local, key, mule && !m.made});
                if (mule) {
                    gp.taken[it->first] = now;
                    gp.old.erase(m.local);
                }
                gp.missing.erase(it->first);
                mapped_local.insert(m.local);
                LOG("[posts] host piece %llX left post %s: retiring paired %llX", static_cast<unsigned long long>(it->first),
                    KeyText(key).c_str(), static_cast<unsigned long long>(m.local));
                it = gp.mirrors.erase(it);
                continue;
            }
            mapped_local.insert(m.local), ++it;
        }
        // 2. Host pieces without a mirror: adopt a piece of ours with the same name, else make one.
        for (const net::PostPiece& h : host) {
            if (const auto m = gp.mirrors.find(h.host_id); m != gp.mirrors.end()) m->second.link = h.link;
            if (gp.mirrors.count(h.host_id) || gp.taken.count(h.host_id)) continue;
            const Piece* found = nullptr;
            if (const auto same = local.find(h.host_id); box && same != local.end() && !mapped_local.count(h.host_id) &&
                g_copied.contains(h.host_id) && same->second->name == h.name)
                found = same->second;  // the very piece, as it came with the copy
            // By name: a piece put in here first; one of the copy only if the host's box does not have that very one.
            for (const bool copied : {false, true}) {
                for (const Piece& x : here.pieces) {
                    if (found || mapped_local.count(x.id)) continue;
                    if (box && (g_copied.contains(x.id) != copied || (copied && host_ids.count(x.id)))) continue;
                    if (MatchStock(x.name, x.a, h, here.carrier == kCarrierMulePost,
                                   storage::WasCarried(x.b) || g_deposits.contains(x.id) || Rd<std::uint64_t>(x.b, 0x28) != 0,
                                   floor::StoredMirror(x.id) != floor::StorageAccess::untracked))
                        found = &x;
                }
            }
            if (found) {
                gp.mirrors[h.host_id] = {found->id, g_made.contains(found->id), 0, h.link};
                if (here.carrier == kCarrierMulePost) {
                    LOG("[posts] bound MULE post %s host %llX to local %llX name %08X amount %.1f",
                        KeyText(key).c_str(), static_cast<unsigned long long>(h.host_id),
                        static_cast<unsigned long long>(found->id), h.name, h.amount);
                }
                mapped_local.insert(found->id);
                gp.put.erase(found->id);
                gp.old.erase(found->id);
                continue;
            }
            if (!KnownName(h.name)) continue;
            const float pos[3] = {hv->second.pos[0], hv->second.pos[1], hv->second.pos[2]};
            const std::uint64_t id = CallRequest(mgr, h.name, pos, h.case_life, h.contents_life, h.amount);
            if (id == ~0ull) break;  // busy: next poll
            g_made.insert(id);
            gp.mirrors[h.host_id] = {id, true, now, h.link};
            mapped_local.insert(id);
            LOG("[posts] made %llX for host piece %llX (name %08X) in post %s", static_cast<unsigned long long>(id),
                static_cast<unsigned long long>(h.host_id), h.name, KeyText(key).c_str());
        }
        // 3. Pieces of ours that mirror nothing: new ones were put in here (PUT), originals are preserved. Not in a MULE
        // box: each game fills it by chance, so what only this one rolled goes, and the box is the host's (the owner,
        // 2026-12-20). Deleting a lost parcel ends its order as broken cargo, the game's own way (docs/re/posts-sync.md).
        const bool whole = (mule_post || box) && host_has && host.size() < net::kPostPiecesMax && g_host_keys.size() < net::kPostKeysMax;
        for (const Piece& x : here.pieces) {
            if (mapped_local.count(x.id) || g_made.count(x.id)) continue;
            const bool stolen = Stolen(x, mule_post);
            if (gp.put.count(x.id)) {
                if (now - gp.put[x.id] > (stolen ? 5000u : 15000u)) gp.put.erase(x.id);  // no answer: sent again next poll
                continue;
            }
            const auto unmatched = box ? Unmatched(g_copied.contains(x.id), ordered(x.b)) : BoxPiece::keep;
            if (box) {
                if (unmatched == BoxPiece::keep) continue;
                if (unmatched == BoxPiece::check_gone) {
                    if (!MissingTwice(whole, g_host_post_ms[key], gp.extra[x.id])) continue;
                    LOG("[posts] %llX (name %08X) in post %s is not in the host's any more: taken out",
                        static_cast<unsigned long long>(x.id), x.name, KeyText(key).c_str());
                    g_to_delete.push_back({x.id, key, false});
                    gp.extra.erase(x.id);
                    continue;
                }
            } else if (gp.old.count(x.id)) {  // a remote snapshot never owns our originals, a MULE box's untouched stock aside
                if (!MissingTwice(whole && CampStock(x.b, x.id), g_host_post_ms[key], gp.extra[x.id])) continue;
                LOG("[posts] %llX (name %08X, order %016llX) in MULE post %s is not in the host's: taken out",
                    static_cast<unsigned long long>(x.id), x.name,
                    static_cast<unsigned long long>(Rd<std::uint64_t>(x.b, kLink)), KeyText(key).c_str());
                g_to_delete.push_back({x.id, key, true});
                gp.extra.erase(x.id), gp.old.erase(x.id);
                continue;
            }
            if (floor::StoredMirror(x.id) != floor::StorageAccess::untracked) continue;  // step 0
            if (!box && !stolen && !MayDeposit(here.carrier == kCarrierMulePost, g_deposits.contains(x.id) || storage::WasCarried(x.b),
                            floor::StoredMirror(x.id) != floor::StorageAccess::untracked)) {
                // This world's own, like an original: the guest takes it back freely.
                gp.old.insert(x.id);
                LOG("[posts] %llX (name %08X) in post %s: local stock or confiscation, no PUT",
                    static_cast<unsigned long long>(x.id), x.name, KeyText(key).c_str());
                continue;
            }
            net::PostOp o;
            o.kind = net::PostOpKind::put, o.key = key, o.slot_type = here.slot_type, o.name = x.name;
            o.host_id = x.id;
            o.case_life = x.c, o.contents_life = x.k, o.amount = x.a;
            for (int i = 0; i < 3; ++i) o.pos[i] = static_cast<float>(here.pos[i]);
            session::QueuePostOp(o);
            gp.put[x.id] = now;
            LOG("[posts] %llX (name %08X) put in post %s: sent to the host", static_cast<unsigned long long>(x.id), x.name,
                KeyText(key).c_str());
        }
    }
}

// Every made piece that appeared goes into its post (game thread, without the manager lock).

void MovePending(void* mgr, std::map<net::PostKey, LocalPost>& posts) {
    for (auto it = g_move_in.begin(); it != g_move_in.end();) {
        void* b = ById(mgr, it->id);
        if (b && Rd<void*>(b, kSlot)) {
            it = g_move_in.erase(it);  // never pull an already claimed record back on a later drop
            continue;
        }
        if (!b) {
            ++it;
            continue;
        }
        void* slot = nullptr;
        if (const auto p = posts.find(it->key); p != posts.end()) slot = p->second.slot;
        if (!slot && g_host)
            if (void* node = NodeByKey(mgr, it->key)) slot = CallSlotByType(node, it->slot_type);
        // A streamed-out post is not a loose drop. Keep the exclusion until
        // placement succeeds, the piece is claimed, or this world resets.
        if (!slot) { ++it; continue; }
        const std::uint8_t ok = CallMoveInto(slot, b);
        if (g_off) return;
        void* after = ById(mgr, it->id);
        void* actual = after ? Rd<void*>(after, kSlot) : nullptr;
        LOG("[posts] %llX into post %s: %s", static_cast<unsigned long long>(it->id), KeyText(it->key).c_str(),
            actual == slot ? "done" : actual ? "another carrier" : ok ? "waiting for slot" : "refused by the game");
        if (actual) it = g_move_in.erase(it);
        else ++it;
    }
}

}  // namespace

void SetMoveHook(bool installed) {
    std::lock_guard lock(g_guard);
    g_hook = installed;
}

bool Shared(const void* slot) { return SharedSlot(slot); }
void HostShelf(std::uint32_t node, int pieces, int sum) {
    if (!kDevTools) return;
    std::lock_guard lock(g_guard);
    Shelf& s = g_shelves[node];
    s.host_pieces = pieces, s.host_sum = sum;
}
net::PostKey KeyOfSlot(const void* slot) { return SlotKey(slot); }

bool NotInSave(std::uint64_t id, std::uint32_t node, std::uint32_t slot_type) {
    if ((slot_type & 0xFF) != kSlotPublic && (slot_type & 0xFF) != kSlotPrivate) return false;
    std::lock_guard lock(g_guard);
    const auto i = g_not_saved.find(id);
    return i != g_not_saved.end() && i->second == node;
}

bool KeepsBox(std::uint32_t node, bool unshared_only) {
    std::lock_guard lock(g_guard);
    if (g_active && !g_off && (!g_box_ms || GetTickCount64() - g_box_ms > 3000)) return true;  // not looked at now
    // Not connected: as it was last seen, so a piece that never reached the host does not go with the box.
    const auto h = g_box_holds.find(node);
    return h != g_box_holds.end() && (unshared_only ? h->second.unshared : h->second.pieces) != 0;
}

void NoteDeposit(std::uint64_t id) {
    if (id && id != ~0ull) g_deposits.insert(id);
}

bool PendingPlacement(std::uint64_t id) {
    return g_late.contains(id) ||
           std::any_of(g_move_in.begin(), g_move_in.end(), [id](const MoveIn& x) { return x.id == id; }) ||
           std::any_of(g_host_makes.begin(), g_host_makes.end(), [id](const HostMake& x) { return x.id == id; });
}

void NoteBinned(std::uint64_t local) {
    std::lock_guard lock(g_guard);
    g_binned.insert(local);
}

bool CheckMove(int player, const net::PostKey& localPost, std::uint64_t local, bool own, bool to_player) {
    std::lock_guard lock(g_guard);
    if (!local || local == ~0ull) return false;
    if (player == 0) return !g_claims.Locked(local);
    if (g_stowing.contains(local)) return false;  // on its way into the host's post: then it is reserved like the rest
    const auto post = WireKey(localPost);
    // A confiscated floor mirror is already reserved by STORE. Do not
    // reserve another post record with the same name, even for loose loot.
    const auto access = floor::StoredMirror(local);
    if (access != floor::StorageAccess::untracked)
        return access == floor::StorageAccess::granted && to_player && !g_requests.contains(local);
    const auto i = g_bindings.find(local);
    // A previous pickup is not authority to take a shared record again.
    if (i == g_bindings.end()) {
        if (g_waiting.contains(local)) return false;
        const auto o = g_originals.find(local);
        return MayTakeUnbound(own, g_requests.contains(local), g_shared_posts.contains(post),
                              o != g_originals.end() && o->second == post);
    }
    if (i->second.key != post || !to_player) {
        static unsigned warnings = 0;
        if (warnings++ < 30)
            LOG("[posts] move blocked: local %llX source %s binding %s destination eligible=%d",
                static_cast<unsigned long long>(local), KeyText(post).c_str(), KeyText(i->second.key).c_str(), to_player);
        return false;
    }
    if (g_requests.size() >= net::kPostPiecesMax && !g_requests.contains(local)) return false;
    auto [it, fresh] = g_requests.try_emplace(local);
    auto& r = it->second;
    if (fresh) {
        r.op.kind = net::PostOpKind::reserve;
        r.op.key = post;
        r.op.host_id = i->second.host;
        if (!++g_ticket) ++g_ticket;
        r.op.ticket = g_ticket;
    }
    return r.op.key == post && r.op.host_id == i->second.host && r.Allowed();
}

void GuestReservations(void* mgr, bool menu, ULONGLONG now) {
    std::vector<net::PostOp> replies, send;
    session::TakePostOps(0, &replies);
    for (const auto& reply : replies)
        if (reply.kind == net::PostOpKind::made) NoteMade(reply, now);
    {
        std::lock_guard lock(g_guard);
        for (const auto& reply : replies) {
            for (auto i = g_requests.begin(); i != g_requests.end(); ++i) {
                if (!i->second.Matches(reply)) continue;
                const bool allowed = i->second.Allowed();
                if (i->second.Accept(reply)) {
                    if (g_binned.erase(i->first) && i->second.op.kind == net::PostOpKind::take)
                        selfcheck::Auto("recycle-locker", true, "you recycled %llX from a shared locker, and it is gone from the host's too", static_cast<unsigned long long>(reply.host_id));
                    g_requests.erase(i);
                }
                else if (!allowed && i->second.Allowed())
                    LOG("[posts] granted %llX ticket %u", static_cast<unsigned long long>(reply.host_id), reply.ticket);
                break;
            }
        }
        for (auto& [id, r] : g_requests) {
            if (!menu && r.op.kind == net::PostOpKind::reserve) {
                void* record = ById(mgr, id);
                void* node = Rd<void*>(Rd<void*>(record, kSlot), kSlotNode);
                // Same proof as GuestOps: any carrier of this world (a child node, a vehicle), not a post or a
                // partner's body. Root nodes only kept a take into a vehicle reserved for the whole session.
                const bool body = node && (Rd<std::uint32_t>(node, kNodeId) & bodies::kBodyIdBit) &&
                                  node != Rd<void*>(mgr, 0x24288) && node != Rd<void*>(mgr, 0x24290);
                const bool post = SharedSlot(Rd<void*>(record, kSlot));
                r.Observe(post && WireKey(SlotKey(Rd<void*>(record, kSlot))) == r.op.key, TakenToCarrier(node, post, body) || (!post && g_binned.contains(id)));
                if (r.op.kind == net::PostOpKind::take) g_bindings.erase(id);
            }
            if (r.Allowed() || (r.sent && now - r.sent < 750)) continue;
            send.push_back(r.op);
            r.sent = now;
        }
    }
    for (const auto& op : send) {
        session::QueuePostOp(op);
        LOG("[posts] %s %llX ticket %u", op.kind == net::PostOpKind::reserve ? "reserve" :
            op.kind == net::PostOpKind::cancel ? "cancel" : "take", static_cast<unsigned long long>(op.host_id), op.ticket);
    }
}

bool Takes(int slot, std::uint64_t id) {
    std::lock_guard lock(g_guard);
    return g_claims.HeldBy(slot, id);
}

// The menu asks once per press whether the move may go, but the host's answer takes 0.1 to 0.7 s: every first press
// was refused and the menu said nothing (2026-12-19 21:37). So the press waits for it, up to `ms`. Game thread, as Tick;
// the link has its own thread.
bool AwaitGrants(unsigned ms) {
    void* mgr = nullptr;
    game::ReadMemory(Get().baggage_manager, &mgr, 8);
    const ULONGLONG t0 = GetTickCount64();
    for (;;) {
        GuestReservations(mgr, true, GetTickCount64());
        bool waiting = false;
        {
            std::lock_guard lock(g_guard);
            for (const auto& [id, r] : g_requests) waiting |= r.op.kind == net::PostOpKind::reserve && !r.Allowed();
        }
        const ULONGLONG took = GetTickCount64() - t0;
        if (!waiting || took >= ms) {
            LOG("[posts] waited %llu ms for the host's answer: %s", took, waiting ? "none for some pieces" : "all answered");
            return !waiting;
        }
        Sleep(5);
    }
}

void Destinations(std::uint32_t world, std::span<const net::TableRow> rows) {
    std::lock_guard lock(g_labels_mu);
    if (g_label_world != world) g_labels.clear();
    g_label_world = world;
    g_destinations.clear();
    for (const auto& row : rows) g_destinations[row.key] = static_cast<std::uint32_t>(row.value);
}

std::uint64_t DisplayLink(std::uint64_t local) {
    if (!visit::Here() || !local) return 0;
    std::lock_guard lock(g_labels_mu);
    const auto it = g_labels.find(local);
    if (!g_label_world || g_label_world != session::World() || it == g_labels.end()) return 0;
    return it->second;
}

std::uint32_t Destination(std::uint64_t handle) {
    if (!visit::Here() || !net::LostKey(handle)) return 0;
    std::lock_guard lock(g_labels_mu);
    const auto it = g_destinations.find(handle);
    if (!g_label_world || g_label_world != session::World() || it == g_destinations.end()) return 0;
    return it->second;
}

void Tick(void* local_entity, unsigned long long now) {
    if (g_off) return;
    const auto& a = Get();
    if (!a.baggage_move_into || !a.baggage_request || !a.baggage_request_init || !a.baggage_delete ||
        !a.baggage_slot_by_type || !a.baggage_item_by_name || !a.baggage_manager || !a.menu_work_global)
        return;
    if (game::InPartnerScope()) return;
    const bool wanted = session::Active() && session::PartnerConnected() && session::MyPlayer() >= 0 && !visit::Apart() &&
                        (session::MyPlayer() == 0 || visit::Here());  // a guest's boxes: only in the copy of the host's world
    if (!wanted) {
        if (g_active) {
            LOG("[posts] off (not connected)");
            Reset();
            std::lock_guard lock(g_guard);
            g_requests.clear(), g_binned.clear();
            g_claims = {};
        }
        g_active = false;
        return;
    }
    if (!g_active) {
        g_active = true, g_host = session::MyPlayer() == 0;
        Reset();
        g_settle_until = now + kSettleMs;
        LOG("[posts] on as %s: postboxes and MULE posts follow the host's", g_host ? "host" : "guest");
    }
    {
        std::lock_guard lock(g_guard);
        if (g_host) {
            for (int slot = 1; slot <= 3; ++slot) {
                const auto epoch = session::FloorGuestConnection(slot);
                if (epoch != g_epoch[slot]) g_claims.Disconnect(slot);
                g_epoch[slot] = epoch;
            }
        } else if (const auto epoch = session::FloorConnection(); epoch != g_epoch[0]) {
            g_epoch[0] = epoch;
            g_requests.clear(), g_binned.clear();
            g_bindings.clear();
            g_originals.clear();
            g_shared_posts.clear();
            g_aliases.clear();
            g_gposts.clear();
            g_host_posts.clear();
            g_host_post_ms.clear();
            g_host_keys.clear();
            g_pair_report.clear();
            g_host_keys_ms = 0;
            for (const auto& move : g_move_in) g_late[move.id] = now;
            g_move_in.clear();
        }
    }
    // Drain the mailboxes every frame.
    if (!g_host) {
        std::vector<net::Post> in;
        std::vector<net::PostKey> keys;
        bool keys_new = false;
        session::TakeHostPosts(&in, &keys, &keys_new);
        for (net::Post& p : in) g_host_post_ms[p.key] = now, g_host_posts[p.key] = std::move(p);
        if (keys_new) g_host_keys = std::set<net::PostKey>(keys.begin(), keys.end()), g_host_keys_ms = now;
    }
    void* mgr = nullptr;
    game::ReadMemory(a.baggage_manager, &mgr, 8);
    const bool loading = !local_entity || !mgr || game::ReadGameState().loading || !Rd<void*>(mgr, kMgrReady);
    if (loading || mgr != g_mgr || local_entity != g_entity) {
        if (mgr != g_mgr || local_entity != g_entity) Reset();
        {
            std::lock_guard lock(g_guard);
            g_not_saved.clear(), g_box_ms = 0;
        }
        g_mgr = mgr, g_entity = local_entity;
        g_settle_until = now + kSettleMs;  // after a load or a death the world's pieces stream in first
        return;
    }
    if (now < g_settle_until) return;
    const char* ws = Rd<const char*>(a.menu_work_global, 0);
    std::uint8_t menu = 0;
    if (!ws || !game::ReadMemory(ws + 0xC7250, &menu, 1)) return;
    // The menu flag can clear before the move finishes. Wait for the
    // game to settle before interpreting a record still in the post as cancel.
    static ULONGLONG menu_ms = 0;
    if (menu) menu_ms = now;
    if (!g_host) GuestReservations(mgr, menu != 0 || now - menu_ms < 300, now);
    if (!g_host && now - menu_ms < 300) return;
    if (menu) return;
    // A made piece appears loose above its post: into it now, not at the next poll (it lay on the ground for up to a second, 2026-12-28).
    bool appeared = false;
    for (MoveIn& x : g_move_in)
        if (!x.seen && ById(mgr, x.id)) x.seen = appeared = true;
    if (!appeared && now - g_poll_ms < kPollMs) return;
    g_poll_ms = now;
    WorldTransform me{};
    if (!game::GetWorldTransform(local_entity, &me)) return;

    std::map<net::PostKey, LocalPost> posts;
    if (!Scan(mgr, posts)) return;
    if (!g_host && !g_copied_known) {
        g_copied_known = true;
        for (const auto& [key, p] : posts)
            if (IsBox(p.carrier))
                for (const Piece& x : p.pieces) g_copied.insert(x.id);
        LOG("[posts] the host's world came with %zu piece(s) in its lockers", g_copied.size());
    }
    if (kDevTools) WatchShelves(mgr, menu_ms ? now - menu_ms : ~0ull);
    CountBoxes(posts, now);
    {   // What each MULE box here holds, on change (#124: "mule boxes empty").
        static std::map<net::PostKey, std::size_t> s_held;
        static int s_logs = 0;
        for (auto& [key, n] : s_held)
            if (n && !posts.contains(key)) n = 0, s_logs++ < 200 ? LOG("[posts] MULE box %s: empty now", KeyText(key).c_str()) : void();
        for (const auto& [key, p] : posts) {
            if (p.carrier != kCarrierMulePost) continue;
            std::size_t& n = s_held[key];
            if (n != p.pieces.size() && s_logs++ < 200)
                LOG("[posts] MULE box %s at %.0f %.0f: %zu piece(s), was %zu", KeyText(key).c_str(), p.pos[0], p.pos[1],
                    p.pieces.size(), n);
            n = p.pieces.size();
        }
    }
    if (g_host) {
        IncludeEmpty(mgr, posts);
        IncludeBuilt(mgr, posts);
        HostOps(mgr, posts, now);
        for (auto it = g_host_makes.begin(); it != g_host_makes.end();) {
            if (now > it->until) {
                it = g_host_makes.erase(it);
                continue;
            }
            g_move_in.push_back({it->id, it->key, it->slot_type});
            it = g_host_makes.erase(it);
        }
        HostPublish(mgr, posts);
    } else {
        auto aliases = ResolvePosts(mgr, posts, now);
        PairBuilt(mgr, posts, &aliases, now);
        IncludeEmptyPostboxes(mgr, posts);
        GuestOps(mgr, posts, me.pos, now);
        // Publish only a live host record paired with our generated mirror.
        // Never relabel pre-existing personal inventory by item name.
        std::map<std::uint64_t, std::uint64_t> labels;
        for (const auto& [key, gp] : g_gposts) {
            const auto post = g_host_posts.find(key);
            if (post == g_host_posts.end() || !g_host_keys.contains(key) ||
                now - g_host_keys_ms > kViewFreshMs || now - g_host_post_ms[key] > kViewFreshMs) continue;
            for (const auto& piece : post->second.pieces) {
                const auto it = gp.mirrors.find(piece.host_id);
                if (it == gp.mirrors.end()) continue;
                const auto& m = it->second;
                if (m.made && !m.made_ms && m.link && m.link == piece.link)
                    labels[m.local] = m.link;
            }
        }
        {
            std::lock_guard lock(g_labels_mu);
            g_labels.swap(labels);
        }
        {
            std::lock_guard lock(g_guard);
            g_bindings.clear();
            g_originals.clear();
            g_waiting = g_copied;
            // A pairing stays until the link drops (g_aliases.clear on a new connection) or the same local post pairs
            // with another host post: a poll whose host view is stale or that is skipped returns none, and dropping
            // the pairing then blocked every take in that gap (2026-12-14 13:53:30, "move blocked ... source <local>
            // binding <host>" while the pairing came and went six times).
            for (const auto& [local, wire] : aliases)
                if (WireKey(local) != wire) {
                    LOG("[posts] paired post local %s with host %s", KeyText(local).c_str(), KeyText(wire).c_str());
                    g_aliases[local] = wire;
                }
            g_shared_posts.insert(g_host_keys.begin(), g_host_keys.end());
            NoteNotSaved(posts);
            for (const auto& [key, gp] : g_gposts) {
                for (const auto& [host, m] : gp.mirrors)
                    if (!m.made_ms) g_bindings[m.local] = {key, host};
                // In a box nothing is only this world's: it came with the copy, or waits for the host's.
                if (const auto p = posts.find(key); p != posts.end() && IsBox(p->second.carrier)) {
                    for (const auto& [id, ms] : gp.put) g_waiting.insert(id);
                    continue;
                }
                for (const std::uint64_t id : gp.old)
                    if (!g_bindings.contains(id)) g_originals[id] = key;
            }
        }
        for (auto& [key, gp] : g_gposts)
            for (auto& [hid, m] : gp.mirrors)
                if (m.made_ms) {
                    bool queued = false;
                    for (const MoveIn& x : g_move_in) queued |= x.id == m.local;
                    const auto hv = g_host_posts.find(key);
                    if (!queued) g_move_in.push_back({m.local, key, hv != g_host_posts.end() ? hv->second.slot_type : std::uint8_t(0)});
                }
    }
    // Without the manager lock: MoveInto can reach the mission code, which takes that lock itself (the host froze so
    // on 2026-12-13 18:59 moving a piece onto a body under it). The game's own moves into slots run without it.
    if (!g_move_in.empty()) MovePending(mgr, posts);
    for (auto it = g_late.begin(); it != g_late.end();) {  // late shows of re-asked pieces: deleted, not doubled
        void* b = ById(mgr, it->first);
        if (b && Rd<void*>(b, kSlot)) {
            it = g_late.erase(it);  // already claimed, never delete on a later drop
        } else if (b) {
            CallDelete(mgr, b);
            LOG("[posts] %llX showed up late (asked for again meanwhile): deleted", static_cast<unsigned long long>(it->first));
            g_made.erase(it->first);
            it = g_late.erase(it);
        } else if (now - it->second > 300000) {
            it = g_late.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto& [id, key, adopted] : g_to_delete) {  // looked up again: only while it still lies in a post
        void* b = ById(mgr, id);
        const std::uint8_t c = Rd<std::uint8_t>(Rd<void*>(Rd<void*>(b, kSlot), kSlotNode), kNodeCarrier);
        if (adopted && (c != kCarrierMulePost || !CampStock(b, id))) continue;
        if (b && SharedSlot(Rd<void*>(b, kSlot)) &&
            posts.contains(key) && posts.at(key).slot == Rd<void*>(b, kSlot) && posts.at(key).node == Rd<void*>(Rd<void*>(b, kSlot), kSlotNode))
            CallDelete(mgr, b);
    }
    g_to_delete.clear();
    if (g_off) LOG("[posts] fault in a game call: postboxes and MULE posts no longer shared this game run");
}

}  // namespace ds2coop::posts
