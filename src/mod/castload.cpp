#include <atomic>
#include <memory>
#include <thread>
#include "mod/cast_roots.hpp"
#include "mod/castload.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

#include "edition.hpp"
#include "mod/castindex.hpp"
#include "mod/follower_step.hpp"
#include "mod/enemies.hpp"

#include "mod/featureprobe.hpp"
#include "mod/places.hpp"
#include "mod/files.hpp"
#include "mod/game.hpp"
#include "mod/nametag.hpp"
#include "mod/nativecast.hpp"
#include "mod/posescale.hpp"
#include "mod/probe.hpp"
#include "mod/puppet.hpp"
#include "mod/scanglow.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "mod/log.hpp"
#include "mod/mirror.hpp"
#include "mod/dirt.hpp"
#include "mod/fxprobe.hpp"
#include "mod/tomorrowsuit.hpp"
#include "mod/vehicleprobe.hpp"

namespace ds2coop::castload {
namespace {

constexpr std::size_t kMax = 512;  // 64 until world NPCs were noted too (12-12), 128 until cutscene models (12-22: the file was full)
constexpr ULONGLONG kTimeoutMs = 30000;
constexpr const char* kTomorrowSuit = "274AECAE4C6E487E96F3F1A4275DA35B";  // Tomorrow in her porter suit
constexpr ULONGLONG kObjectWaitMs = 5000;  // how long Load waits for an object key's entry to fill once its files are in

struct Item {
    std::uint8_t key[16] = {};
    std::string label;
    std::string path;         // the resource's file path, read from the game's entry while kept (for load by path)
    std::string state;
    std::string note;         // what the owner says it is (the name box), saved as "\tnote=..."
    bool crashed = false;     // making it was under way when the game last ended: saved as "\tcrashed=1", never made again
    void* ref = nullptr;      // our StreamingRef (8 bytes: the node), bound once, kept
    void* made = nullptr;     // the entity made from it
    ULONGLONG asked_ms = 0;   // loading since
    ULONGLONG made_ms = 0;    // made at (its parts are logged 2 s later, once a game run)
    bool parts_logged = false;
    bool kept = false;        // our ref holds the game's entry this session (copied during the cutscene)
    // Timing-based candidates saved as "\troots=K,K". Neither dependency nor index membership is guaranteed.
    std::vector<std::string> roots;
    bool checking = false, checked = false;
    std::vector<std::string> verified;
    std::vector<void*> root_refs;  // our refs for them, while loading
    void* found = nullptr;         // its resource, found in its file (CastFiles); that file's ref keeps it loaded
    bool wear_next = false;        // Wear was asked: worn once it is loaded
    bool for_partner = false;      // loaded for a partner's body: not made in front of you
    std::vector<char*> walk;       // the search for it (WalkStep): objects to look at, and those seen
    std::size_t walk_at = 0;
    std::unordered_set<char*> walked;
    const char* cls = nullptr;     // looked for by class instead of by key
};

std::mutex g_lock;  // everything below
std::vector<Item> g_items;
int g_request = -1;
bool g_remove = false;
int g_wear = -1;
bool g_take_off = false;
bool g_save_gear = false;  // under g_lock: write how the gear sits for the character worn now
void* g_worn = nullptr;  // the character worn over you
std::uint8_t g_worn_key[16] = {};
struct Sorted {  // what a thing hung on a player is, as last looked at
    void* parent = nullptr;
    void* resource = nullptr;
    ULONGLONG since = 0, ms = 0;
    std::uint8_t piece = 0;
    bool own = false;
};
struct Hidden {  // a player's own look, hidden by us under the character they wear
    std::vector<void*> list;
    void* who = nullptr;
    ULONGLONG ms = 0;
    std::unordered_map<void*, Sorted> sorted;
    std::vector<void*> exo;    // its exoskeleton's covers, as sorted with
    std::uint32_t pieces = 0;  // Piece: what stays in sight
    std::string stays;         // as last logged
    std::uint32_t shown = 0;   // Piece: those of them the game shows (the hood: raised)
    bool hood_over = false;    // the hood covers the head
    void* hair_of = nullptr;   // the character whose hair goes off (HideHair), and its mesh switches
    std::vector<char*> hair;
    bool hair_known = false, hair_off = false;
};
Hidden g_hidden;  // yours
// Lou's strap on a character (the owner, 2026-12-28): a cutscene's model in place of Sam's own, which is on the same skeleton and says
// when there is one. Sam as himself keeps his.
struct Strap {
    void* made = nullptr;
    void* sams = nullptr;      // Sam's own, on the wearer
    bool hid = false;          // Sam's was hidden by us
    bool fits = false, gave_up = false, told = false;
    int follower = -1;         // its place among the pose followers
    ULONGLONG made_ms = 0, look_ms = 0;
};
Strap g_strap;  // yours
struct Dressed {  // a partner's body and the character on it
    void* body = nullptr;
    void* made = nullptr;
    std::uint8_t key[16] = {};
    bool gave_up = false, scene = false, told = false;
    bool again = false;  // made while the world was still coming in
    ULONGLONG try_ms = 0, made_ms = 0;
    Hidden hidden;
    Strap strap;
    int follower = -1;  // its place among the pose followers, -1: does not follow
};
Dressed g_dressed[bodies::kSlots];
// The game's spare Sam (DSPlayerAKukanEntity, parked at 100 200 20): the figure the cargo and cuff menus draw, in the state
// Subspace. While you wear a character it wears a second copy of it (the owner, 2026-12-26: "in cargo management skin
// doesnt show, sam does").
constexpr char kSpareSam[] = ".?AVDSPlayerAKukanEntity@@";
void* g_spare = nullptr;
Dressed g_figure;
bool g_loaded_file = false;
std::string g_note;

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

std::string Hex(const std::uint8_t (&k)[16]) {
    char s[33];
    for (int i = 0; i < 16; ++i) std::snprintf(s + i * 2, 3, "%02X", k[i]);
    return s;
}

bool FromHex(const std::string& s, std::uint8_t (&k)[16]) {
    if (s.size() < 32 || s.find_first_not_of("0123456789abcdefABCDEF") < 32) return false;
    for (int i = 0; i < 16; ++i) {
        unsigned v = 0;
        if (std::sscanf(s.c_str() + i * 2, "%2X", &v) != 1) return false;
        k[i] = static_cast<std::uint8_t>(v);
    }
    return true;
}

std::wstring FilePath() { return files::Path(L"ds2coop-cast.txt"); }

// Caller holds g_lock.
void LoadFile() {
    g_loaded_file = true;
    std::ifstream f(FilePath());
    std::string line;
    while (std::getline(f, line) && g_items.size() < kMax) {
        Item it;
        if (!FromHex(line, it.key)) continue;
        it.label = line.size() > 33 ? line.substr(33) : "";
        // "<key> <label>[\t<path>][\troots=K,K]"
        for (std::size_t tab; (tab = it.label.rfind('\t')) != std::string::npos; it.label.resize(tab)) {
            const std::string field = it.label.substr(tab + 1);
            if (field == "crashed=1") {
                it.crashed = true;
            } else if (field.rfind("note=", 0) == 0) {
                it.note = field.substr(5);
            } else if (field.rfind("roots=", 0) == 0) {
                for (std::size_t a = 6; a + 32 <= field.size(); a += 33) it.roots.push_back(field.substr(a, 32));
            } else {
                it.path = field;
            }
        }
        g_items.push_back(std::move(it));
    }
    // The bodies found in the game files are listed too, once each (the owner, 2026-12-22: more looks for Tomorrow). A saved
    // line of an earlier scan takes the table's name now, or goes if the table dropped it (hair, ship: not people).
    constexpr std::string_view kScanned = " - found in the game files";
    auto scanned = [&](const std::uint8_t (&key)[16]) -> const ScanBody* {
        const std::string k = Hex(key);
        for (const ScanBody& b : kScanBodies)
            if (k == b.key) return &b;
        return nullptr;
    };
    auto scan_label = [&](const ScanBody& b) { return std::string(b.name) + std::string(kScanned) + ", 80-joint skeleton [not seen yet]"; };
    std::erase_if(g_items, [&](const Item& o) { return o.label.find(kScanned) != std::string::npos && !scanned(o.key); });
    for (Item& o : g_items)
        if (const ScanBody* b = scanned(o.key); b && (o.label.find(kScanned) != std::string::npos || o.label.starts_with("Cutscene model") ||
                                                   o.label.find("Talking figure") != std::string::npos))
            o.label = scan_label(*b);
    for (const ScanBody& b : kScanBodies) {
        Item it;
        if (g_items.size() >= kMax || !FromHex(std::string(b.key), it.key)) continue;
        if (std::any_of(g_items.begin(), g_items.end(), [&](const Item& o) { return std::memcmp(o.key, it.key, 16) == 0; })) continue;
        it.label = scan_label(b);
        g_items.push_back(std::move(it));
    }
    // Every look the Settings tab offers, also on a PC that has not seen its cutscene.
    for (const Look& l : kLooks) {
        Item it;
        if (g_items.size() >= kMax || !FromHex(std::string(l.key), it.key)) continue;
        if (std::any_of(g_items.begin(), g_items.end(), [&](const Item& o) { return std::memcmp(o.key, it.key, 16) == 0; })) continue;
        it.label = std::string(l.who) + ": " + std::string(l.look) + " - listed look, 80-joint skeleton [not seen yet]";
        g_items.push_back(std::move(it));
    }
}

void SaveFile() {
    std::ofstream f(FilePath(), std::ios::trunc);
    for (const Item& it : g_items) {
        f << Hex(it.key) << ' ' << it.label;
        if (!it.path.empty()) f << '\t' << it.path;
        for (std::size_t i = 0; i < it.roots.size(); ++i) f << (i ? "," : "\troots=") << it.roots[i];
        if (!it.note.empty()) f << "\tnote=" << it.note;
        if (it.crashed) f << "\tcrashed=1";
        f << '\n';
    }
}

// The bodies made here, each with the id its entity got (+0x10). Over a load the game takes them away and gives their memory to others: the
// character a guest wore was a MULE after it, dressed on them and led about (2026-12-30 20:09:18). Caller holds g_lock.
using EntityGuid = std::array<std::uint8_t, 16>;
std::unordered_map<void*, EntityGuid> g_made_ids;
void* Make(void* res, const game::WorldTransform& at) {
    void* made = game::CreateEntity(res, at);
    if (made) g_made_ids[made] = Rd<EntityGuid>(made, 0x10);
    return made;
}
bool StillOurs(void* made) {  // +0x98 bit 29: being removed
    const auto it = g_made_ids.find(made);
    return it != g_made_ids.end() && game::IsKindOf(made, ".?AVEntity@@") && Rd<EntityGuid>(made, 0x10) == it->second &&
           !(Rd<std::uint64_t>(made, 0x98) >> 29 & 1);
}
// Before anything is done with them in a frame.
void ForgetGone() {
    const auto gone = [](void*& made, const char* what) {
        if (!made || StillOurs(made)) return false;
        const bool other = game::IsKindOf(made, ".?AVEntity@@") && Rd<EntityGuid>(made, 0x10) != g_made_ids[made];
        LOG("[cast] %s %p is gone with its world%s", what, made, other ? ", something else is there now" : "");
        if (other) selfcheck::Auto("worn-reused", true, "the memory of %s went to another entity: let go of", what);
        game::SetPoseFollowers(nullptr, 0);
        g_made_ids.erase(made);
        made = nullptr;
        return true;
    };
    gone(g_worn, "your character");
    gone(g_strap.made, "your strap");
    gone(g_figure.made, "the menu's character");
    gone(g_figure.strap.made, "the menu's strap");
    for (Dressed& d : g_dressed) gone(d.made, "a partner's character"), gone(d.strap.made, "a partner's strap");
    for (Item& it : g_items)
        if (gone(it.made, "a loaded character")) it.state.clear();
}

// Makes it, marked in ds2coop-cast.txt while the game builds it: some resources of the hidden list crash the game inside its
// own create (2026-12-22 17:52, b1fade0: a Wear from "Show parts and unnamed ones too", DS2.exe+0x33A9B6 under
// entity_build_components), and the mark names that one on the next start. Caller holds g_lock.
void* MakeMarked(Item& it, void* res, const game::WorldTransform& at) {
    it.crashed = true;
    SaveFile();
    void* made = Make(res, at);
    it.crashed = false;
    SaveFile();
    return made;
}

// A made character stands where the player it covers stands, and it is solid: what that player throws or shoots hits it
// (2026-12-27 13:40:10: a grenade went off 0.1 m from the hand of a player worn as a character).
void NotSolid(void* made, const char* who) {
    if (!game::EntityCollision(made)) return;
    static int s_logs = 0;
    const bool ok = game::SetEntityCollision(made, false) && !game::EntityCollision(made);
    if (s_logs++ < 40) LOG("[cast] %s %p was solid: %s", who, made, ok ? "nothing hits it now" : "FAILED, it still is");
}

// The entity's resource through its StreamingRef (+0x68): node -> entry; the key at entry+0x10, the object at +0x20.
bool ResourceKey(void* e, std::uint8_t (&key)[16], void** object = nullptr) {
    void* node = Rd<void*>(e, 0x68);
    void* entry = Rd<void*>(node, 0);
    if (!entry) return false;
    if (!game::ReadMemory(static_cast<char*>(entry) + 0x10, key, 16)) return false;
    if (object) *object = Rd<void*>(entry, 0x20);
    return true;
}

void* StreamingManager() {
    void* mgr = nullptr;
    if (game::Get().streaming_manager_global) game::ReadMemory(game::Get().streaming_manager_global, &mgr, sizeof(mgr));
    return mgr;
}

void* Slot(void* mgr, std::size_t off) { return Rd<void*>(Rd<void*>(mgr, 0), off); }

void* Loaded(const void* ref) {
    void* node = Rd<void*>(ref, 0);
    void* entry = Rd<void*>(node, 0);
    const auto flags = Rd<std::uint64_t>(node, 8);
    return entry && (flags >> 59 & 1) ? Rd<void*>(entry, 0x20) : nullptr;
}

// Graph membership is only a candidate filter. Keep() still acquires the live
// reference immediately. Only the optional file hints can arrive later.
struct RootBatch {
    std::shared_ptr<RootIndex> index;
    std::vector<RootQuery> queries;
    std::atomic<bool> done{false};
    bool failed = false;
    ULONGLONG readMs = 0, searchMs = 0;
};

std::vector<RootQuery> g_pending_roots;
std::shared_ptr<RootBatch> g_roots;

// No logging, mod locks or game reads from the worker. At most one batch
// accesses the graph and its cache. Release/acquire publishes all results.
void SearchRoots(std::shared_ptr<RootBatch> batch) noexcept {
    try {
        auto& index = *batch->index;
        if (index.graph.empty()) {
            const auto start = GetTickCount64();
            wchar_t exe[MAX_PATH] = {};
            const auto count = GetModuleFileNameW(nullptr, exe, MAX_PATH);
            if (!count || count >= MAX_PATH) {
                batch->failed = true;
                batch->done.store(true, std::memory_order_release);
                return;
            }
            std::wstring w(exe, count);
            w = w.substr(0, w.find_last_of(L"\\/") + 1) + L"LocalCacheWinGame\\package\\streaming_graph.core";
            std::ifstream file(w, std::ios::binary);
            batch->failed = !ReadGraph(file, index.graph);
            batch->readMs = GetTickCount64() - start;
        }
        const auto start = GetTickCount64();
        if (!batch->failed)
            for (auto& q : batch->queries) index.Search(q);
        batch->searchMs = GetTickCount64() - start;
    } catch (...) {
        batch->failed = true;
    }
    batch->done.store(true, std::memory_order_release);
}

// Caller holds g_lock. A new item might have moved when g_items grew.
void PollRoots() {
    static std::shared_ptr<RootIndex> index;
    if (g_roots) {
        if (!g_roots->done.load(std::memory_order_acquire)) return;
        auto results = std::move(g_roots);
        LOG("[cast] graph worker: %zu characters, %zu bytes, read %llu ms, search %llu ms%s",
            results->queries.size(), results->index->graph.size(), results->readMs, results->searchMs,
            results->failed ? ", failed (previous hints kept)" : "");
        selfcheck::Auto("cast-graph-worker", !results->failed, "%zu bytes read and searched in the background", results->index->graph.size());
        if (!results->failed && results->readMs) selfcheck::Ask("cast-graph-worker", "Characters were just looked up in the background. Did the game run on without a hitch?");
        bool changed = false;
        if (results->failed) index.reset();
        for (const auto& q : results->queries) {
            auto item = std::find_if(g_items.begin(), g_items.end(), [&](const Item& it) {
                return !std::memcmp(it.key, q.character.bytes, 16);
            });
            if (item == g_items.end()) continue;
            if (q.verification) {
                item->checking = false;
                if (item->checked) continue;  // newer live observation won
                item->checked = true;
            }
            if (results->failed || q.matches.empty()) continue;
            std::vector<std::string> roots;
            std::string list;
            for (const auto& match : q.matches) {
                roots.push_back(Hex(match.bytes));
                list += " " + roots.back();
            }
            item->verified = roots;
            item->checked = true;
            if (q.verification) continue;
            LOG("[cast] roots of %s: %zu of the %zu key(s) asked for in the last 4 s:%s",
                Hex(item->key).c_str(), roots.size(), q.candidates.size(), list.c_str());
            if (roots != item->roots) item->roots = std::move(roots), changed = true;
        }
        if (changed) SaveFile();
    }
    if (g_pending_roots.empty()) return;
    try {
        if (!index) index = std::make_shared<RootIndex>();
        g_roots = std::make_shared<RootBatch>();
        g_roots->index = index;
        g_roots->queries.swap(g_pending_roots);
        std::thread(SearchRoots, g_roots).detach();
    } catch (...) {
        g_roots.reset();
        for (auto& item : g_items)
            if (item.checking) item.checking = false, item.checked = true;
        g_pending_roots.clear();
        LOG("[cast] graph worker unavailable, previous hints kept");
    }
}

// The loader thread's file index (read only). The loader (0x26E5A80) looks each queued request's key up with
// 0xB43310 in the map at [loader+0xC8]+0x120 and reads record [loader+0x150290] + value * 0x21; a key the map lacks
// crashed it (tests 11:14, 22:34). Map: {entries +0, slots +0xC (a power of two)}, entries of 0x20 {key lo, key hi,
// value +0x10 (a pointer; the loader reads an i32 index at it), u32 hash +0x18}, hash = crc32(crc32(0, lo), hi) | 0x80000000, linear probing, empty hash 0.
// Graph matches are candidates only. The live loader must also resolve each request.
std::string IndexState(const std::uint8_t (&key)[16]) {
    FileRecord record;
    void* mgr = StreamingManager();
    if (!LookupFile(mgr, key, record, game::ReadMemory)) {
        // Which step failed (2026-12-23 00:41: every file refused, the same files loaded the night before).
        std::uintptr_t loader = 0, owner = 0, entries = 0;
        std::uint32_t slots = 0;
        if (mgr) game::ReadMemory(static_cast<const char*>(mgr) + kManagerLoader, &loader, sizeof(loader));
        if (loader) game::ReadMemory(reinterpret_cast<const void*>(loader + 0xC8), &owner, sizeof(owner));
        if (owner) game::ReadMemory(reinterpret_cast<const void*>(owner + 0x120), &entries, sizeof(entries)),
                   game::ReadMemory(reinterpret_cast<const void*>(owner + 0x12C), &slots, sizeof(slots));
        char why[160];
        std::snprintf(why, sizeof(why), "no verified loader record (manager %p, loader %p, loader+C8 %p, map %p, slots %u)", mgr, reinterpret_cast<void*>(loader),
                      reinterpret_cast<void*>(owner), reinterpret_cast<void*>(entries), slots);
        return why;
    }
    std::string out = "index " + std::to_string(record.index) + " record";
    for (auto c : record.bytes) {
        char b[4];
        std::snprintf(b, sizeof(b), " %02X", c);
        out += b;
    }
    return out;
}

// Observe normal streaming even before the player or cast list exists. The entry address
// is a weak hint for guarded reads only. Hooks can run while g_lock is held.
struct Observation {
    const char* name;
    const char* hex;
    std::uint8_t key[16]{};
    unsigned binds = 0, completions = 0;
    bool loaded = false, object = false;
    std::string type;
    std::uintptr_t address = 0;
    Observation(const char* n, const char* h) : name(n), hex(h) { FromHex(h, key); }
};

Observation g_cast_watch[] = {
    {"shared-root", "D38E3A252CD14EA4AD6D47BADFFF04C6"},
    {"Rainy", "4300EE03119F469EB6ADE646D2F4AF34"},
    {"Tomorrow", "9CB6593854824D7C91375F86CDD18FF3"},
    {"hair", "1A2F8F0C9C1746DE8340CDEF2DD3469C"},
    {"Deadman-root", "536F1586AF864310BD29A7B34481C5C6"},
    {"Deadman", "4EE1C9B80E374DB99D3E08E0508643A9"},
};
std::mutex g_observation_lock;

void ReportCast(ULONGLONG now, bool cutscene) {
    static ULONGLONG last = 0;
    static bool scene = false;
    static std::string previous[std::size(g_cast_watch)];
    if (last && scene == cutscene && now - last < 1000) return;
    const bool transition = !last || scene != cutscene;
    last = now;
    scene = cutscene;
    for (std::size_t i = 0; i < std::size(g_cast_watch); ++i) {
        const auto& w = g_cast_watch[i];
        const auto index = IndexState(w.key);
        std::string status;
        std::uintptr_t address;
        {
            std::lock_guard<std::mutex> lock(g_observation_lock);
            address = w.address;
            status = index + " binds=" + std::to_string(w.binds) + " done=" + std::to_string(w.completions) +
                     " lastLoaded=" + std::to_string(w.loaded) + " lastObject=" + std::to_string(w.object) +
                     " class=" + w.type;
        }
        struct Snapshot { std::uint8_t key[16]; void* object; } snap{};
        if (address && address <= UINTPTR_MAX - 0x28 &&
            game::ReadMemory(reinterpret_cast<const void*>(address + 0x10), &snap, sizeof(snap)) &&
            !std::memcmp(snap.key, w.key, 16)) {
            status += snap.object ? std::string(" entry=") + game::ClassName(snap.object) : " entry=empty";
            if (snap.object && game::IsKindOf(snap.object, ".?AVEntityResource@@")) {
                std::uint8_t id[16]{};
                const bool match = game::ReadMemory(static_cast<char*>(snap.object) + 0x10, id, 16) &&
                                   !std::memcmp(id, w.key, 16);
                status += match ? " entityKey=match" : " entityKey=unverified";
            }
        } else {
            status += " entry=unknown";
        }
        if (!transition && previous[i] == status) continue;
        previous[i] = status;
        LOG("[cast-probe] %s %s scene=%d %s", w.name, w.hex, int(scene), status.c_str());
    }
}

struct ObjectPath {  // what the manager's bind reads: a String (pointer to its text) and a u32
    const void* text;
    std::uint32_t u;
};

// The manager's bind by key (vtable +0x10, 0x26C7B30: mgr, ref, path, key), then the request (+0x30, with a no-op callback) and
// priority 7 (+0x40), as the suit does. The path is the empty String with u32 ~0, as on the game's own entries.
bool CallBindAndRequest(void* mgr, void* ref, const ObjectPath* path, const std::uint8_t (&key)[16]) {
    FileRecord record;
    if (!mgr || mgr != StreamingManager() || !LookupFile(mgr, key, record, game::ReadMemory)) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, const void*, const void*)>(Slot(mgr, 0x10))(mgr, ref, path, key);
        if (!Loaded(ref)) {
            // Binding can change state. Validate the actual entry again immediately before queueing.
            void* entry = Rd<void*>(Rd<void*>(ref, 0), 0);
            std::uint8_t bound[16]{};
            if (!entry || !game::ReadMemory(static_cast<char*>(entry) + 0x10, bound, 16) ||
                std::memcmp(key, bound, 16) || mgr != StreamingManager() ||
                !LookupFile(mgr, bound, record, game::ReadMemory)) return false;
            reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t, void*, void*)>(Slot(mgr, 0x30))(mgr, ref, 1,
                                                                                                         game::StreamNoOpCallback(), nullptr);
            reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(Slot(mgr, 0x40))(mgr, ref, 7);
        }
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
        return false;
    }
}

// Bind only (vtable +0x10), no request: for an object key inside files already loaded. Requesting such a key queues
// it for the loader thread, which looks it up in its file index, finds nothing and reads through null (0x26E5ADA,
// tests 12-12 11:14 and 22:34). [I] Once its files are in, the entry bind finds or makes holds the object at +0x20.
bool CallBind(void* mgr, void* ref, const ObjectPath* path, const std::uint8_t* key) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, void*, const void*, const void*)>(Slot(mgr, 0x10))(mgr, ref, path, key);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

// The object an entry holds (+0x20) whether or not the node's loaded bit is set.
void* EntryObject(const void* ref) { return Rd<void*>(Rd<void*>(Rd<void*>(ref, 0), 0), 0x20); }

// A character is an object inside a file, not a file: nothing asks for it by its own key (docs/re/playable-characters.md,
// 12-13). With its file in, it is looked for from that file's own object along the pointers, breadth first, a few
// milliseconds a frame: an EntityResource with the key at +0x10. 1: found, 0: go on, -1: not there.
int WalkStep(Item& it) {
    constexpr std::size_t kMostObjects = 600000;
    static const auto image = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    const auto push = [&](std::uintptr_t p) {
        if ((p & 7) || p < 0x10000000 || p > 0x7FFFFFFFFFFF || (p >= image && p - image < 0x10000000)) return;
        char* c = reinterpret_cast<char*>(p);
        if (it.walked.size() < kMostObjects && it.walked.insert(c).second) it.walk.push_back(c);
    };
    if (it.walk.empty())
        for (void* r : it.root_refs) push(reinterpret_cast<std::uintptr_t>(Loaded(r)));
    while (it.walk_at < it.walk.size()) {
        char* p = it.walk[it.walk_at++];
        std::uintptr_t q[0x80];
        std::size_t n = 0x80;
        while (n >= 8 && !game::ReadMemory(p, q, n * 8)) n /= 4;  // near the end of its memory: less of it
        if (n < 8) continue;
        // Some setups live inside a package and have no stream completion of their own.
        if (q[0] >= image && q[0] - image < 0x10000000 && q[5] >= 0x10000000 && !(q[5] & 7))
            nativecast::Observe(p, reinterpret_cast<const unsigned char*>(q + 2));
        if (it.cls ? q[0] >= image && q[0] - image < 0x10000000 && game::IsKindOf(p, it.cls)
                   : !std::memcmp(q + 2, it.key, 16) && game::IsKindOf(p, ".?AVEntityResource@@")) {
            it.found = p;
            return 1;
        }
        for (std::size_t i = 0; i < n; ++i) push(q[i]);
        if (it.walk_at % 64 == 0) {
            QueryPerformanceCounter(&t);
            if ((t.QuadPart - t0.QuadPart) * 1000 > f.QuadPart * 4) return 0;
        }
    }
    return -1;
}

// The character's resource while it is held: from its cutscene, or found in its file.
void* ResourceOf(const Item& it) {
    if (it.found && std::any_of(it.root_refs.begin(), it.root_refs.end(), [](void* r) { return Loaded(r) != nullptr; }))
        return it.found;
    return it.kept ? Loaded(it.ref) : nullptr;
}

// Only a loaded StreamingRef establishes ownership. A diagnostic process scan
// stalled the frame thread on 2026-12-15 and cannot supply a usable reference.

// Printable text of 4..159 chars with a '/', ending in a zero, at p; empty otherwise.
std::string PathAt(const void* p) {
    char buf[160] = {};
    if (!p || !game::ReadMemory(p, buf, sizeof(buf) - 1)) return {};
    std::size_t n = 0;
    while (n < sizeof(buf) - 1 && buf[n] >= 0x20 && buf[n] < 0x7F) ++n;
    if (buf[n] != 0 || n < 4 || !std::memchr(buf, '/', n)) return {};
    return std::string(buf, n);
}

// The resource's path, searched near the game's streaming entry. Test 16:49 (80e71e9): entry+0 is not a pointer to
// the path's characters for any character. [I] DS1's entry is {String path, i32 hash, GUID +0x10, object +0x20}
// (Stranded Together); a Decima String may point at a header with the characters after it, or sit one pointer
// further. So each qword of the entry (0..0x58) and of the node (0..0x18) is tried as chars, chars + 0x10 / 0x14 /
// 0x18 / 0x20, and the same through one more pointer. The first hit is logged with where it was.
std::string ResourcePath(const void* node, const void* entry, std::string* where) {
    static const std::size_t kSkip[] = {0, 0x10, 0x14, 0x18, 0x20};
    const struct { const void* base; std::size_t size; const char* name; } kBases[] = {{entry, 0x60, "entry"},
                                                                                     {node, 0x20, "node"}};
    for (const auto& b : kBases)
        for (std::size_t off = 0; b.base && off < b.size; off += 8) {
            const char* q = Rd<const char*>(b.base, off);
            if (!q) continue;
            for (int deref = 0; deref < 2; ++deref, q = Rd<const char*>(q, 0)) {
                if (!q) break;
                for (std::size_t k : kSkip)
                    if (std::string t = PathAt(q + k); !t.empty()) {
                        char w[64];
                        std::snprintf(w, sizeof(w), "%s+0x%zX%s +0x%zX", b.name, off, deref ? " ->" : "", k);
                        *where = w;
                        return t;
                    }
            }
        }
    return {};
}

// Once a game run: the entry's and node's qwords, for reading the layout by hand if no path is found.
void DumpEntry(const void* node, const void* entry) {
    static bool done = false;
    if (done || !entry) return;
    done = true;
    std::string line;
    for (std::size_t off = 0; off < 0x60; off += 8) {
        char w[40];
        std::snprintf(w, sizeof(w), " +%02zX %016llX", off, static_cast<unsigned long long>(Rd<std::uint64_t>(entry, off)));
        line += w;
    }
    LOG("[cast] entry %p:%s", entry, line.c_str());
    line.clear();
    for (std::size_t off = 0; off < 0x20; off += 8) {
        char w[40];
        std::snprintf(w, sizeof(w), " +%02zX %016llX", off, static_cast<unsigned long long>(Rd<std::uint64_t>(node, off)));
        line += w;
    }
    LOG("[cast] node %p:%s", node, line.c_str());
    // Test 17:07 (3d181ee): entry +0 pointed into DS2.exe and +8 held -1 (the hash, as in DS1's {String path, i32
    // hash -1, GUID}). [I] +0 is a String pointing at the exe's shared empty string: no path, the resource is known
    // by GUID only (loaded from inside the cutscene's own file). Log its first bytes and where it points, and what
    // +0x30 points at.
    const char* p0 = Rd<const char*>(entry, 0);
    unsigned char b[16] = {};
    game::ReadMemory(p0 - 8, b, sizeof(b));
    char hex[64] = {};
    for (int i = 0; i < 16; ++i) std::snprintf(hex + i * 3, 4, "%02X ", b[i]);
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    LOG("[cast] entry +0 -> DS2.exe+0x%llX, bytes from -8: %s", static_cast<unsigned long long>(
        reinterpret_cast<std::uintptr_t>(p0) - base), hex);
    line.clear();
    const void* p30 = Rd<const void*>(entry, 0x30);
    for (std::size_t off = 0; off < 0x40; off += 8) {
        char w[40];
        std::snprintf(w, sizeof(w), " +%02zX %016llX", off, static_cast<unsigned long long>(Rd<std::uint64_t>(p30, off)));
        line += w;
    }
    LOG("[cast] entry +0x30 -> %p (%s):%s", p30, game::ClassName(const_cast<void*>(p30)), line.c_str());
}

// Keep the character loaded past its cutscene: copy the entity's own StreamingRef (+0x68) into ours with the game's
// Assign, request it (with a no-op callback: a null one crashes when the file comes in) and give it priority 7: what the suit does with a ref
// from a loaded resource (0xE56C47). Binding a fresh ref by key instead crashed the loader thread (test 12-12 11:14):
// an entry made from a bare key has no file to load from; the cutscene's entry has one.
bool CallKeep(void* mgr, void* ref, const void* entity_ref) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, const void*)>(game::Get().streaming_ref_assign)(ref, entity_ref);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t, void*, void*)>(Slot(mgr, 0x30))(mgr, ref, 1,
                                                                                                     game::StreamNoOpCallback(), nullptr);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(Slot(mgr, 0x40))(mgr, ref, 7);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
        return false;
    }
}

// Caller holds g_lock. Once per session per item, while its entity is alive and loaded.
void Keep(Item& it, void* entity) {
    void* mgr = StreamingManager();
    if (it.kept || !mgr || !game::Get().streaming_ref_assign || !Loaded(static_cast<char*>(entity) + 0x68)) return;
    if (!it.ref) it.ref = new void*(nullptr);
    it.kept = CallKeep(mgr, it.ref, static_cast<char*>(entity) + 0x68);
    if (it.kept && it.state == "needs its cutscene this run") it.state.clear();
    void* node = Rd<void*>(it.ref, 0);
    void* enode = Rd<void*>(static_cast<char*>(entity) + 0x68, 0);
    void* eentry = Rd<void*>(enode, 0);
    std::string where;
    const std::string path = ResourcePath(enode, eentry, &where);
    if (path.empty()) DumpEntry(enode, eentry);
    LOG("[cast] path of %s: %s%s%s", Hex(it.key).c_str(), path.empty() ? "none found near the entry" : path.c_str(),
        path.empty() ? "" : " at ", where.c_str());
    if (!path.empty() && path != it.path) it.path = path, SaveFile();
    // Capture now, before the 4 s stream history rolls over. Only the most
    // recent window for a character is needed if Keep is retried.
    static unsigned char keys[1024][16];
    const int n = game::RecentStreamKeys(GetTickCount64() - 4000, keys, 1024);
    if (n > 0) {
        auto itq = std::find_if(g_pending_roots.begin(), g_pending_roots.end(), [&](const RootQuery& q) {
            return !q.verification && !std::memcmp(q.character.bytes, it.key, 16);
        });
        auto& q = itq == g_pending_roots.end() ? g_pending_roots.emplace_back() : *itq;
        std::memcpy(q.character.bytes, it.key, 16);
        q.candidates.resize(n);
        for (int i = 0; i < n; ++i) std::memcpy(q.candidates[i].bytes, keys[i], 16);
    }
    LOG("[cast] keeping %s: %s, node %p, entry %p, flags %016llX, loaded %s", Hex(it.key).c_str(),
        it.kept ? "copied and requested" : "FAULTED", node, Rd<void*>(node, 0),
        static_cast<unsigned long long>(Rd<std::uint64_t>(node, 8)), Loaded(it.ref) ? "yes" : "no");
}

// The entity's components (+0xA0 u32 count, +0xA8 array, as game::FindComponent reads them), as class names, for
// comparing a character that plays an idle by itself (test 17:35: #39-42, the hologram-call characters) with one that
// stands in T pose. Several lines of at most ~8 names.
void LogParts(const Item& it) {
    std::uint32_t n = Rd<std::uint32_t>(it.made, 0xA0);
    const char* comps = Rd<const char*>(it.made, 0xA8);
    LOG("[cast] parts of %s (%s): entity %s, %u component(s)", Hex(it.key).c_str(), it.label.substr(0, 60).c_str(),
        game::ClassName(it.made), n);
    std::string line;
    int on_line = 0;
    for (std::uint32_t i = 0; comps && i < n && i < 128; ++i) {
        void* c = Rd<void*>(comps, std::size_t{i} * 8);
        const char* name = c ? game::ClassName(c) : "null";
        if (std::strncmp(name, ".?AV", 4) == 0) name += 4;
        line += ' ';
        line += name;
        if (line.size() > 2 && line.compare(line.size() - 2, 2, "@@") == 0) line.resize(line.size() - 2);
        if (++on_line == 8) LOG("[cast]  %s", line.c_str()), line.clear(), on_line = 0;
    }
    if (!line.empty()) LOG("[cast]  %s", line.c_str());
}

bool Ahead(void* me, game::WorldTransform* at) {
    if (!game::GetWorldTransform(me, at)) return false;
    const double fx = at->rot[3], fy = at->rot[4], len = std::sqrt(fx * fx + fy * fy);
    if (len > 0.01) at->pos[0] += 3.0 * fx / len, at->pos[1] += 3.0 * fy / len;
    return true;
}

}  // namespace

std::vector<Entry> List() {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_loaded_file) LoadFile();
    std::vector<Entry> out;
    // Only a character seen in a cutscene this game run can be made (its resource is held then); say so up front.
    for (const Item& it : g_items) {
        Entry e{Hex(it.key), it.label};
        e.note = it.note;
        e.name = std::string(CastName(it.label)), e.index = static_cast<int>(&it - g_items.data());
        const bool cover = it.label.find("CoverModelEntityResource") != std::string::npos;
        e.ready = !cover && !it.crashed && (it.kept || it.found);
        e.can_load = !cover && !it.crashed && !e.ready && !CastFiles(e.key)[0].empty();
        e.state = it.crashed        ? "crashed the game last time: not made again"
                  : !it.state.empty() ? it.state
                  : cover           ? "cover model: can't be made on its own"
                  : e.ready         ? "ready"
                  : e.can_load      ? "loads its file first"
                                    : "play its cutscene first";
        out.push_back(std::move(e));
    }
    // Kept in the file's order: sorting by ready moved rows while the owner was loading them (2026-12-22).
    return out;
}

void SetNote(int index, const std::string& text) {
    std::lock_guard<std::mutex> l(g_lock);
    if (index < 0 || index >= int(g_items.size())) return;
    Item& it = g_items[index];
    it.note.clear();
    for (char c : text) if (c != '\t' && c != '\n' && c != '\r') it.note += c;
    SaveFile();
    LOG("[cast] named %s: \"%s\" (%s)", Hex(it.key).c_str(), it.note.c_str(), it.label.substr(0, 80).c_str());
}

void ObserveStream(const unsigned char* key, void* ref_or_node, bool done) {
    for (auto& w : g_cast_watch) {
        if (w.key[0] != key[0] || std::memcmp(w.key, key, 16)) continue;
        void* node = done ? ref_or_node : Rd<void*>(ref_or_node, 0);
        void* entry = Rd<void*>(node, 0);
        unsigned char actual[16]{};
        if (!entry || !game::ReadMemory(static_cast<char*>(entry) + 0x10, actual, 16) ||
            std::memcmp(actual, key, 16)) return;
        void* object = Rd<void*>(entry, 0x20);
        const bool loaded = (Rd<std::uint64_t>(node, 8) >> 59 & 1) != 0;
        const char* type = object ? game::ClassName(object) : "-";
        std::lock_guard<std::mutex> lock(g_observation_lock);
        if (done) ++w.completions;
        else ++w.binds;
        w.address = reinterpret_cast<std::uintptr_t>(entry);
        w.loaded = loaded;
        w.object = object != nullptr;
        w.type = type;
        return;
    }
}

void RequestLoad(int index) {
    std::lock_guard<std::mutex> l(g_lock);
    g_request = index;
}

// The character you chose (the Settings tab, or Wear / Take off): ds2coop-wear.txt (files.hpp), its key, empty for
// yourself (the owner, 2026-12-23: the character selector remembers the skin). Worn again after a start or a load that
// took it off (Tick). Under g_lock.
std::string g_chosen;
bool g_chosen_read = false;
ULONGLONG g_steady_ms = 0, g_rewear_ms = 0;
int g_rewear_tries = 0;

std::wstring WearFile() { return files::Path(L"ds2coop-wear.txt"); }

void ReadChosen() {  // caller holds g_lock
    g_chosen_read = true;
    std::ifstream f(WearFile());
    std::string line;
    std::uint8_t k[16];
    if (std::getline(f, line) && FromHex(line, k)) g_chosen = Hex(k);
}

void Choose(const std::string& key) {  // caller holds g_lock
    g_chosen_read = true;
    g_chosen = key;
    g_rewear_tries = 0;
    std::ofstream(WearFile(), std::ios::trunc) << key << '\n';
}

void RequestWear(int index) {
    std::lock_guard<std::mutex> l(g_lock);
    g_wear = index;
    if (index >= 0 && index < int(g_items.size())) Choose(Hex(g_items[index].key));
}

std::string ChosenKey() {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_chosen_read) ReadChosen();
    return g_chosen;
}

// How the gear sits on each character (the co-op menu's sliders): ds2coop-gear.txt (files.hpp), one line each,
// "<key>", then the pull, up and back of each group (game::kGearGroups) (a pull below 0: as measured), then what stays on.
std::wstring GearFile() { return files::Path(L"ds2coop-gear.txt"); }

game::GearTuning ReadGear(const std::string& key) {
    game::GearTuning t;
    std::ifstream f(GearFile());
    for (std::string line; std::getline(f, line);) {
        std::istringstream in(line);
        std::string k;
        game::GearTuning x;
        if (!(in >> k) || k != key) continue;
        bool ok = true;
        for (float* v : {x.pull, x.up, x.back})
            for (int g = 0; g < game::kGearGroups; ++g) ok = ok && bool(in >> v[g]);
        if (!ok) continue;  // a line of an older build (2 groups) does not read: as measured
        t = x;
        // Then what stays on (SavedPieces), and how the hat and glasses sit (not in lines from before 2026-12-25).
        if (std::uint32_t kept; in >> kept >> x.head_up[0] >> x.head_back[0] >> x.head_up[1] >> x.head_back[1]) {
            if (kDevTools) x.switched = SwitchedPieces(kept);  // the players' edition has no switches to undo it
            t = x;
        }
    }
    return t;
}

void WriteGear(const std::string& key, const game::GearTuning& t) {
    std::vector<std::string> lines;
    {
        std::ifstream f(GearFile());
        for (std::string line; std::getline(f, line);)
            if (!line.empty() && line.rfind(key, 0) != 0) lines.push_back(line);
    }
    std::string b = key;
    for (const float* v : {t.pull, t.up, t.back})
        for (int g = 0; g < game::kGearGroups; ++g) {
            char n[16];
            std::snprintf(n, sizeof(n), " %.3f", v[g]);
            b += n;
        }
    char n[80];
    std::snprintf(n, sizeof(n), " %u %.3f %.3f %.3f %.3f", SavedPieces(t.switched), t.head_up[0], t.head_back[0], t.head_up[1], t.head_back[1]);
    b += n;
    lines.push_back(b);
    std::ofstream f(GearFile(), std::ios::trunc);
    for (const std::string& l : lines) f << l << '\n';
    LOG("[cast] gear for %s saved: %s", key.c_str(), b.c_str());
}

bool Wearing() { return g_worn != nullptr; }

// Sam's things that stay on the character you wear.
static std::uint8_t Kept() { return kKept ^ game::GetGearTuning().switched; }

void* WornEntity() { return g_worn; }

void RequestSaveGear() {
    std::lock_guard<std::mutex> l(g_lock);
    g_save_gear = true;
}

void RequestTakeOff() {
    std::lock_guard<std::mutex> l(g_lock);
    g_take_off = true;
    Choose("");
}

void RequestRemoveAll() {
    std::lock_guard<std::mutex> l(g_lock);
    g_remove = true;
}

std::string LastNote() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}

// The entity's DS* components, short (".?AVDSPatrolComponent@@" -> "DSPatrol"): they say what kind of thing it is.
std::string DsParts(void* entity, std::size_t max_len) {
    std::string ds;
    const std::uint32_t n = Rd<std::uint32_t>(entity, 0xA0);
    const char* comps = Rd<const char*>(entity, 0xA8);
    for (std::uint32_t i = 0; comps && i < n && i < 128 && ds.size() < max_len; ++i) {
        std::string nm = game::ClassName(Rd<void*>(comps, std::size_t{i} * 8));
        if (nm.compare(0, 6, ".?AVDS") != 0) continue;
        nm.erase(0, 4);
        if (nm.size() > 2 && nm.compare(nm.size() - 2, 2, "@@") == 0) nm.resize(nm.size() - 2);
        if (nm.size() > 9 && nm.compare(nm.size() - 9, 9, "Component") == 0) nm.resize(nm.size() - 9);
        ds += (ds.empty() ? "" : " ") + nm;
    }
    return ds;
}

std::string Parts(void* entity) { return DsParts(entity, 80); }

// The Skeleton of an entity's SkinnedModel ([model+0x30] SkinnedModelResource, +0x68), or null.
void* SkeletonOf(void* model) {
    void* res = Rd<void*>(model, 0x30);
    return game::IsClass(res, "SkinnedModelResource") ? Rd<void*>(res, 0x68) : nullptr;
}

// The covers that draw the exoskeleton `who` wears: the entities behind ModelControl's parts 0x1A..0x22 (docs/re/worn-looks.md,
// "Exoskeleton"). `shown`: how many of its meshes the game shows now.
std::vector<void*> ExoCovers(void* who, int* shown) {
    std::vector<void*> out;
    *shown = 0;
    void* mc = game::IsKindOf(who, kSpareSam) ? game::FindComponent(who, "DSPlayerModelControlComponent") : Rd<void*>(who, 0x5720);
    void* art = Rd<void*>(who, 0xD8);
    const char* controllers = Rd<const char*>(art, 0x58);
    const int count = Rd<int>(Rd<void*>(art, 0x30), 0x88);
    if (!mc || !controllers) return out;
    for (int part = 0x1A; part <= 0x22; ++part) {
        const int i = Rd<int>(mc, 0x58 + 8 * part);
        if (i < 0 || i >= count) continue;
        void* e = Rd<void*>(controllers, 0x30 * std::size_t(i) + 8);
        if (!e || e == who || !game::IsClass(e, "CoverModelEntity")) continue;
        *shown += Rd<std::uint8_t>(controllers, 0x30 * std::size_t(i) + 0x2D) != 0;
        if (std::find(out.begin(), out.end(), e) == out.end()) out.push_back(e);
    }
    return out;
}

// Which of Sam's things that may stay on a character this is, 0: none of them.
std::uint8_t PieceOf(void* p, const std::vector<void*>& exo) {
    if (std::find(exo.begin(), exo.end(), p) != exo.end()) return kExoskeleton;
    if (game::FindComponent(p, "DSPlayerGlassesComponent")) return kGlasses;
    if (game::FindComponent(p, "DSPlayerCapComponent")) return kHat;
    if (game::FindComponent(p, "DSPlayerGloveComponent")) return kGloves;
    if (game::FindComponent(p, "DSPlayerBootsComponent")) return kBoots;
    // The rain hood: layers on one skeleton of 14 joints, neck and shoulders (two of them named by the owner, 2026-12-22).
    // Their number first (a Skeleton's joints: count +0x30): reading every layer's names took 25 to 90 ms twice a second (2026-12-28).
    if (game::IsClass(p, "CoverModelEntity") && Rd<int>(SkeletonOf(game::FindComponent(p, "SkinnedModel")), 0x30) == 14) {
        const auto s = probe::SummarizeSkeleton(p);
        if (s.joints == 14 && s.sample.find("C_B_006_Neckdriver") != std::string::npos) return kHood;
    }
    return 0;
}

// Whether `p`, hung on player entity `who`, is part of their own look: body, hair, clothes, boots, gloves, hat and glasses.
// The backpack, cargo, guns and tools stay in sight (the owner, 2026-12-20: "keep cargo and guns visible").
bool OwnLook(void* p, void* who, std::uint32_t pieces, const std::vector<void*>& exo) {
    // The spare Sam has no such slots: what has a job of its own (backpack, Odradek arm, canteen, cargo...) stays.
    if (game::IsKindOf(who, kSpareSam)) {
        for (void* at = p; at && at != who; at = Rd<void*>(at, 0x80)) {
            const std::uint8_t piece = PieceOf(at, exo);
            if (piece) return !(piece & pieces);
            if (game::FindComponent(at, "DSPlayerHoodBalloonComponent")) return true;
            if (!game::IsClass(at, "CoverModelEntity") && DsParts(at, 200).find_first_not_of(' ') != std::string::npos &&
                DsParts(at, 200) != "DSMeshAlpha")
                return false;
        }
        return game::IsClass(p, "Entity") || game::IsClass(p, "CoverModelEntity");
    }
    constexpr int kLook[] = {5, 11, 12, 13, 18};  // shoes, cap, glasses, glove, hood balloon
    void* slots[19];
    for (int i = 0; i < 19; ++i) slots[i] = game::EquipmentEntity(who, i);
    void* at = p;
    for (int n = 0; at && at != who && n < 16; ++n, at = Rd<void*>(at, 0x80)) {
        if (pieces && (PieceOf(at, exo) & pieces)) return false;  // you let it stay on the character
        for (int i = 0; i < 19; ++i)
            if (slots[i] == at) return std::find(std::begin(kLook), std::end(kLook), i) != std::end(kLook);
        // A part made for a body is shown and hidden as its player's is (puppet WearSet). The BB pod, its cord and the baby
        // stay too: the worn character carries Sam's own pod (the owner, 2026-12-22: "just add a regular pod"). So does Lou in
        // her carrier, early in the game (the owner, 2026-12-27).
        if (game::IsKindOf(at, ".?AVDSWeaponEntity@@") || game::FindComponent(at, "DSRealizedBaggageComponent") ||
            puppet::IsWornPart(at) || game::FindComponent(at, "DSBBPodShaderControlComponent") ||
            game::FindComponent(at, "DSBBPodCordControllerComponent") || game::FindComponent(at, "DSBridgeBabyComponent") ||
            game::FindComponent(at, "DSElevenMonthBBControllerComponent") || game::FindComponent(at, "DSDakkoHimoControllerComponent"))
            return false;
    }
    return game::IsClass(p, "Entity") || game::IsClass(p, "CoverModelEntity");
}

// The same for everything hung on `who`, remembered: worked out anew for all of them it took 10 ms twice a second (2026-12-28).
// A new one is looked at each time for 3 s (its model comes in later), an old one every 5 s, four at a time.
void Sort(Hidden& h, const std::vector<void*>& all, const std::vector<void*>& exo, ULONGLONG now) {
    if (exo != h.exo || h.sorted.size() > 2 * all.size() + 32) h.sorted.clear(), h.exo = exo;
    int again = 4;
    for (void* p : all) {
        Sorted& s = h.sorted[p];
        void* const parent = Rd<void*>(p, 0x80);
        void* const resource = Rd<void*>(p, 0x68);
        if (!s.since || s.parent != parent || s.resource != resource)
            s.since = now, s.parent = parent, s.resource = resource;
        else if (now - s.since < 3000 ? now - s.ms < 500 : now - s.ms < 5000 || again-- <= 0)
            continue;
        s.ms = now, s.piece = PieceOf(p, exo), s.own = OwnLook(p, h.who, h.pieces, exo);
    }
}

// How many meshes of the cover `cover` the model of `who` draws now.
int DrawnOn(void* who, void* cover) {
    void* art = Rd<void*>(who, 0xD8);
    const char* c = Rd<const char*>(art, 0x58);
    const int n = Rd<int>(Rd<void*>(art, 0x30), 0x88);
    int drawn = 0;
    for (int i = 0; c && i < n && i < 1024; ++i, c += 0x30)
        drawn += Rd<void*>(c, 8) == cover && Rd<int>(c, 0x28) >= 0 && Rd<std::uint8_t>(c, 0x2D) && !Rd<std::uint8_t>(c, 0x2E);
    return drawn;
}

// A player's own look is not drawn while they wear a character, so the character can be seen (the owner, 2026-12-20: Sam
// showed through the smaller ones; 2026-12-22, after the hair-only test of f111c5a: "can't tell what skin I'm wearing because
// Sam is still visible"). Looked at twice a second, for parts that come and go.
std::atomic<int> g_hood_layer{0};  // the settings' slider: this layer of your hood is hidden, 0 none
void HideLook(Hidden& h, void* who, bool hide, ULONGLONG now, std::uint32_t pieces = 0) {
    void* const hood_of = game::IsKindOf(who, kSpareSam) ? game::LocalPlayerEntity() : who;
    // The raised hood takes the hat's place (the owner, 2026-12-26). Lowered it stands off the character's own collar like wings
    // (the owner's picture, 2026-12-26), so it goes, once it has folded down (the owner, 2026-12-27: it vanished before that).
    const bool hood_seen = hide && (pieces & kHood) && game::HoodSeen(hood_of);
    // On its way up or down it does not cover the head: the hat and the hair show then (the owner, 2026-12-27: bald for a while, both ways).
    h.hood_over = hood_seen && game::HoodOverHead(hood_of);
    if (hide && (pieces & kHood)) pieces &= ~static_cast<std::uint32_t>(h.hood_over ? kHat : hood_seen ? 0 : kHood);
    if (who != h.who || pieces != h.pieces) h.ms = 0, h.sorted.clear();
    h.pieces = pieces;
    if (who != h.who) h.list.clear(), h.who = who;  // another world: those entities are gone
    // In a room and in scenes the game changes his clothes and hair from shot to shot: every frame there.
    const game::GameState gs = game::ReadGameState();
    const bool room = game::PrivateRoom(gs), scene = hide && who == game::LocalPlayerEntity() && (room || gs.cutscene);
    if (!who || (hide ? !scene && now - h.ms < 500 : h.list.empty())) return;
    h.ms = now;
    std::vector<void*> parts;
    std::vector<std::pair<void*, std::uint8_t>> kept;  // what you let stay on
    std::vector<void*> layers;  // those of them not hidden before
    int exo_meshes = 0;
    if (hide) {
        const std::vector<void*> exo = pieces & kExoskeleton ? ExoCovers(who, &exo_meshes) : std::vector<void*>{};
        puppet::ChildEntities(who, parts);
        Sort(h, parts, exo, now);
        for (void* p : pieces ? parts : std::vector<void*>{})
            if (const std::uint8_t piece = h.sorted[p].piece & pieces) {
                kept.push_back({p, piece});
                if (!game::EntityHiddenOverride(p)) layers.push_back(p);
            }
        std::erase_if(parts, [&](void* p) { return !h.sorted[p].own; });
        parts.push_back(who);
        if (int layer = who == game::LocalPlayerEntity() ? g_hood_layer.load() : 0) {
            const auto it = std::find_if(kept.begin(), kept.end(), [&](const auto& k) { return k.second == kHood && --layer == 0; });
            if (it != kept.end()) parts.push_back(it->first), std::erase(layers, it->first);
        }
    }
    const std::size_t before = h.list.size();
    std::erase_if(h.list, [&](void* p) {
        if (std::find(parts.begin(), parts.end(), p) != parts.end()) return false;
        if (game::IsKindOf(p, ".?AVEntity@@") && game::EntityHiddenOverride(p)) game::SetEntityHidden(p, false);
        return true;
    });
    static int s_named = 0;  // which pieces were hidden, by their parts, so a wrongly hidden one can be named
    for (void* p : parts)
        if (!game::EntityHiddenOverride(p) && game::SetEntityHidden(p, true) &&
            std::find(h.list.begin(), h.list.end(), p) == h.list.end()) {
            h.list.push_back(p);
            if (s_named < 80) ++s_named, LOG("[cast] wear: hidden %p: %s", p, DsParts(p, 160).c_str());
        }
    // Hiding the body hides the layers drawn on its model too (0x1337A0): the hood and the exoskeleton you let stay on.
    for (void* p : layers)
        if (game::EntityHiddenOverride(p)) game::SetEntityHidden(p, false);
    if (scene) {  // Sam's black hair was seen on the character there (2026-12-26): what is still drawn of him, once each
        static std::unordered_set<std::string> s_left;
        std::vector<void*> all;
        puppet::ChildEntities(who, all);
        for (void* p : all) {
            if (!game::EntityVisible(p) || game::EntityHiddenOverride(p) || !Rd<void*>(p, 0xD8)) continue;
            std::uint8_t key[16];
            if (s_left.size() < 120 && ResourceKey(p, key) && s_left.insert(Hex(key)).second)
                LOG("[cast] %s: still drawn on Sam: %s %s: %s", room ? "private room" : "scene", game::ClassName(p), Hex(key).c_str(), DsParts(p, 160).c_str());
        }
    }
    std::string stays;  // what you let stay on, and whether the game shows it
    h.shown = 0;
    if (hide) {
        std::string hoods;  // its layers, each with how many of its meshes are drawn
        for (const auto& [p, piece] : kept) {
            const bool seen = game::EntityVisible(p) && !game::EntityHiddenOverride(p) && (piece != kExoskeleton || exo_meshes);
            if (seen) h.shown |= piece;
            if (piece == kHood) {
                std::uint8_t key[16] = {};
                ResourceKey(p, key);
                hoods += " " + Hex(key).substr(0, 8) + ":" + std::to_string(DrawnOn(who, p) * int(seen));
                continue;
            }
            stays += piece == kGlasses ? " glasses" : piece == kHat ? " hat" : piece == kGloves ? " gloves" : piece == kBoots ? " boots" : " exoskeleton";
            stays += seen ? " (shown)" : " (not worn)";
        }
        if (!hoods.empty()) stays += " hood (meshes drawn:" + hoods + ")";
    }
    static int s_stays = 0;
    if (stays != h.stays && s_stays++ < 200) LOG("[cast] wear: kept on the character of %p:%s", who, stays.empty() ? " nothing" : stays.c_str());
    h.stays = stays;
    if (h.list.size() != before)
        LOG("[cast] wear: %zu entities of player entity %p hidden (%zu before), the body %d", h.list.size(), who, before,
            game::EntityHiddenOverride(who) ? 1 : 0);
}

// The mesh switches of the character `made` and what hangs on it, in the order of the slider "Hide one piece".
std::vector<char*> PiecesOf(void* made) {
    std::vector<void*> all{made};
    puppet::ChildEntities(made, all);
    std::vector<char*> pieces;
    for (void* e : all) {
        void* art = Rd<void*>(e, 0xD8);
        const int n = Rd<int>(Rd<void*>(art, 0x30), 0x88);
        char* c = art && Rd<void*>(art, 0x48) == e ? Rd<char*>(art, 0x58) : nullptr;
        for (int i = 0; c && i < n && i < 1024; ++i)
            if (Rd<int>(c, 0x30 * std::size_t(i) + 0x28) >= 0) pieces.push_back(c + 0x30 * std::size_t(i));
    }
    return pieces;
}

// Camera mode looks out of your own head: the character you wear is not drawn while the camera is in it (the owner, 2026-12-26: her
// hair filled the view). From farther away, as for a picture of yourself, it is. Nor in any view where the game leaves Sam himself
// all of him out (a rifle's scope: the character covered it, the owner, 2026-12-27). Where it leaves only his head out (the look around
// with X, Lou in the arms) the character keeps its body: without it there were no arms around Lou (the owner, 2026-12-28).
game::EyeView HideFromCamera(void* local_entity, bool photo_mode) {
    using game::EyeView;
    static void* s_made = nullptr;
    static std::vector<void*> s_off;
    const EyeView seen = game::FirstPersonView(local_entity);
    EyeView view = seen;
    game::WorldTransform cam, me;
    float fov = 0;
    static EyeView s_seen = EyeView::none;
    static int s_views = 0;
    if (seen != s_seen && s_views++ < 60)
        LOG("[cast] first-person view %s: the character %s", seen == EyeView::none ? "off" : "on",
            seen == EyeView::none ? "drawn again" : seen == EyeView::head ? "drawn without its head" : "not drawn");
    s_seen = seen;
    if (seen == EyeView::none && photo_mode && nametag::Camera(&cam, &fov) && game::GetWorldTransform(local_entity, &me)) {
        const double flat = std::hypot(cam.pos[0] - me.pos[0], cam.pos[1] - me.pos[1]), up = cam.pos[2] - me.pos[2];
        if (flat < 0.7 && up > 0.5 && up < 2.3) view = EyeView::all;
        static ULONGLONG s_ms = 0;
        static int s_logged = 0;
        if (const auto now = GetTickCount64(); now - s_ms > 5000 && s_logged < 60)
            s_ms = now, ++s_logged, LOG("[cast] camera mode: the camera %.2f m from you, %.2f m up: the character %s", flat, up, view == EyeView::all ? "not drawn" : "drawn");
    }
    if (g_worn != s_made) s_made = g_worn, s_off.clear();  // another one is made whole
    game::SetHeadless(view == EyeView::head ? g_worn : nullptr);
    if (view == EyeView::none && s_off.empty()) return view;
    std::vector<void*> all{g_worn};
    puppet::ChildEntities(g_worn, all);
    // The face is a part of its own; hair and eyes are in the body's model (HideHead).
    const auto off = [&](void* p) { return view == EyeView::all || (view == EyeView::head && p != g_worn); };
    std::erase_if(s_off, [&](void* p) {
        const bool here = std::find(all.begin(), all.end(), p) != all.end();
        if (here && off(p)) return false;
        if (here) game::SetEntityHidden(p, false);
        return true;
    });
    for (void* p : all)
        if (off(p) && !game::EntityHiddenOverride(p) && game::SetEntityHidden(p, true) && std::find(s_off.begin(), s_off.end(), p) == s_off.end())
            s_off.push_back(p);
    return view;
}

// The mesh switches of the character `made` whose mesh hangs on its head, and how many hair joints each hangs on.
std::vector<std::pair<char*, int>> OnHeadOf(void* made, int* unread) {
    std::vector<std::pair<char*, int>> found;
    void* art = Rd<void*>(made, 0xD8);
    char* c = art && Rd<void*>(art, 0x48) == made ? Rd<char*>(art, 0x58) : nullptr;
    if (!c) return found;
    for (const auto& [i, hair] : probe::HeadSwitches(Rd<void*>(art, 0x30), unread))
        if (Rd<int>(c, 0x30 * std::size_t(i) + 0x28) >= 0) found.emplace_back(c + 0x30 * std::size_t(i), hair);
    return found;
}

// Hair, eyes and a hood hang in front of a view that leaves only the head out (the owner, 2026-12-28: hair over X and over Lou): their
// mesh switches go off for it. One that was off already stays the game's or the hat's.
void HideHead(bool hide) {
    static void* s_made = nullptr;
    static std::vector<char*> s_off, s_head;
    static int s_logged = 0;
    if (g_worn != s_made) s_made = nullptr, s_off.clear();  // another one is made whole
    if (!hide && s_off.empty()) return;
    if (!s_made) {
        s_made = g_worn, s_head.clear();
        int unread = 0;
        for (const auto& [c, hair] : OnHeadOf(g_worn, &unread)) s_head.push_back(c);
        std::string which;
        const auto pieces = PiecesOf(g_worn);
        for (std::size_t i = 0; i < pieces.size(); ++i)
            if (std::find(s_head.begin(), s_head.end(), pieces[i]) != s_head.end()) which += " " + std::to_string(i + 1);
        LOG("[cast] on the head of %s: %zu of %zu pieces (%s ), %d without a mesh we can read", Hex(g_worn_key).c_str(), s_head.size(), pieces.size(), which.c_str(), unread);
    }
    if (!hide) {
        for (char* x : s_off) game::SetArtControllerVisible(x, true);
        s_off.clear();
        return;
    }
    const std::size_t before = s_off.size();
    for (char* x : s_head) {
        if (!Rd<std::uint8_t>(x, 0x2D)) continue;
        game::SetArtControllerVisible(x, false);
        if (std::find(s_off.begin(), s_off.end(), x) == s_off.end()) s_off.push_back(x);
    }
    if (s_off.size() != before && s_logged++ < 60) LOG("[cast] first-person view: %zu pieces on the head hidden", s_off.size());
}

// The hair of the character `made`, off while Sam's hat or raised hood shows on it: the piece the owner found (HairPiece), else those whose
// mesh hangs on many hair joints. A hairstyle has 14 or more (Fragile's porter suit 45); lashes and loose bits on the head one or two.
constexpr int kHairJoints = 4;
void HideHair(Hidden& h, void* made, const std::string& key) {
    if (made != h.hair_of) h.hair_of = made, h.hair.clear(), h.hair_off = h.hair_known = false;  // another one is made whole
    const bool off = made && (h.shown & (h.hood_over ? kHat | kHood : kHat));
    if (!off && !h.hair_off) return;
    const auto pieces = PiecesOf(made);
    if (!h.hair_known) {
        h.hair_known = true;
        const int piece = HairPiece(key);
        if (piece > 0 && piece <= int(pieces.size())) h.hair.push_back(pieces[std::size_t(piece) - 1]);
        std::string which, by_bones;
        for (const auto& [c, hair] : OnHeadOf(made, nullptr)) {
            if (hair < kHairJoints) continue;
            if (!piece) h.hair.push_back(c);
            by_bones += " " + std::to_string(std::find(pieces.begin(), pieces.end(), c) - pieces.begin() + 1);
        }
        for (char* c : h.hair) which += " " + std::to_string(std::find(pieces.begin(), pieces.end(), c) - pieces.begin() + 1);
        LOG("[cast] hair of %s: off under a hat or hood: piece(s)%s of %zu (by the bones:%s)", key.c_str(), which.empty() ? " none" : which.c_str(),
            pieces.size(), by_bones.empty() ? " none" : by_bones.c_str());
    }
    std::size_t done = 0;
    for (char* c : h.hair) {
        if (std::find(pieces.begin(), pieces.end(), c) == pieces.end()) continue;
        if (off ? Rd<std::uint8_t>(c, 0x2D) != 0 : h.hair_off) game::SetArtControllerVisible(c, !off);
        done += (Rd<std::uint8_t>(c, 0x2D) != 0) != off;
    }
    if (off != h.hair_off && !h.hair.empty()) LOG("[cast] hair of %s: %s, %zu of %zu piece(s)", key.c_str(), off ? "hidden" : "back", done, h.hair.size());
    h.hair_off = off;
}

// A character's hair goes through a hat, and which mesh switch of its model is the hair is not known: the menu hides one at a
// time, for the owner to find it (docs/re/hair-and-hidden-parts.md: entity+0xD8, controllers at +0x58, 0x30 each).
std::atomic<int> g_piece{0}, g_piece_count{0};  // piece: 1.., 0 none
void HidePiece(void* made) {
    static void* s_made = nullptr;
    static char* s_hidden = nullptr;
    static int s_piece = 0;
    if (made != s_made) s_made = made, s_hidden = nullptr, s_piece = 0, g_piece.store(0), g_piece_count.store(0);
    if (!made) return;
    const auto pieces = PiecesOf(made);
    g_piece_count.store(int(pieces.size()));
    const int want = g_piece.load();
    char* c = want > 0 && want <= int(pieces.size()) ? pieces[want - 1] : nullptr;
    if (s_hidden && s_hidden != c && std::find(pieces.begin(), pieces.end(), s_hidden) != pieces.end())
        game::SetArtControllerVisible(s_hidden, true);
    if (s_hidden != c) s_hidden = nullptr;
    if (c && Rd<std::uint8_t>(c, 0x2D)) game::SetArtControllerVisible(c, false), s_hidden = c;  // one the game has off stays its own
    if (want == s_piece) return;
    s_piece = want;
    int drawn = 0;  // on, and not only its shadow
    for (char* x : pieces) drawn += Rd<std::uint8_t>(x, 0x2D) && !Rd<std::uint8_t>(x, 0x2E);
    LOG("[cast] piece %d of %zu of %s: %s (mesh %d), %d drawn", want, pieces.size(), Hex(g_worn_key).c_str(),
        !c ? "none hidden" : Rd<std::uint8_t>(c, 0x2D) ? "NOT hidden" : "hidden", c ? Rd<int>(c, 0x28) : -1, drawn);
}

// Tomorrow's porter suit has the pod's pipe in its own model: without a BB it hung in the air (the owner, 2026-12-25: "that skin
// must always have a BB"). While you wear it your pod and its cord show; the others see it as your equipment says. The BB itself
// is left to the game, which hides it behind the closed pod: forced visible it floated in photo mode (the owner, 23:19).
// Shown once a frame it was hidden again by the game at once (run 2026-12-25 22:48:53), so the hiding itself is stopped.
void KeepPod(void* who, bool wear) {
    static void* s_kept[2] = {};
    if (!who || !wear) {
        for (int i = 0; i < 2; ++i) game::KeepVisible(i, nullptr), s_kept[i] = nullptr;
        return;
    }
    void* at[2] = {game::EquipmentEntity(who, 2), nullptr};
    std::vector<void*> parts;
    puppet::ChildEntities(who, parts);
    for (void* p : parts)
        if (Rd<void*>(p, 0x80) == who && game::FindComponent(p, "DSBBPodCordControllerComponent")) at[1] = p;
    static ULONGLONG s_check = 0;  // the second look, 2 s later: whether it stayed
    const ULONGLONG now = GetTickCount64();
    bool changed = false;
    for (int i = 0; i < 2; ++i) {
        game::KeepVisible(i, at[i]);
        changed |= s_kept[i] != at[i];
        s_kept[i] = at[i];
    }
    if (changed) s_check = now + 2000;
    if (!s_check || now < s_check) return;
    s_check = 0;
    const auto text = [&](int i) { return !at[i] ? "none" : game::EntityHiddenOverride(at[i]) ? "hidden by us" : game::EntityVisible(at[i]) ? "visible" : "NOT visible"; };
    LOG("[cast] wear: kept with this suit, 2 s later: BB pod %s, cord %s", text(0), text(1));
}

// Made characters on your own skeleton copy your current pose every frame (game::SetPoseFollowers): the T-pose ones
// get it in place of their cutscene's (ExternalAnimationComponent). Others are left alone (their joints would not
// match). g_lock held.
void FollowYourPose(void* local_entity, ULONGLONG now) {
    const int joints = game::CapturePoseSource(local_entity);
    game::PoseFollow followers[game::kPoseFollowers];
    int n = 0;
    static std::vector<void*> s_logged;
    bool refresh[game::kPoseFollowers]{};
    auto add = [&](void* entity, const char* label, bool preview, void* source) {
        if (!entity || n >= game::kPoseFollowers || !game::IsKindOf(entity, ".?AVEntity@@")) return;
        void* model = game::FindComponent(entity, "SkinnedModel");
        void* skel = SkeletonOf(model);
        // Same joints by name and order (not the same object: each copy of the base rig is its own, test 19:27).
        struct Pair {
            void *skel, *mine;
            bool same;
        };
        static std::vector<Pair> s_same;
        void* mine = source ? SkeletonOf(Rd<void*>(source, 0xC8)) : nullptr;
        if (s_same.size() > 64) s_same.clear();
        bool same = false;
        if (mine && skel) {
            auto f = std::find_if(s_same.begin(), s_same.end(), [&](const Pair& p) { return p.skel == skel && p.mine == mine; });
            if (f == s_same.end()) {
                s_same.push_back({skel, mine, probe::SameJoints(skel, mine)});
                f = s_same.end() - 1;
            }
            same = f->same;
        }
        if (std::find(s_logged.begin(), s_logged.end(), entity) == s_logged.end() && s_logged.size() < 256) {
            s_logged.push_back(entity);
            LOG("[cast] %s %p (%s): %s, source joints %d", preview ? "preview" : "worn", entity, label,
                same ? "compatible skeleton" : "incompatible skeleton", joints);
            if (const char* test = source == local_entity && !preview ? StationTest(Hex(g_worn_key)) : nullptr) {
                selfcheck::Auto(test, same, "worn, %s", same ? "the skeleton fits yours" : "the skeleton does NOT fit yours");
                selfcheck::Ask(test, "This person comes from a station. Do they look solid, not like a hologram, and only move and talk when you do?");
            }
        }
        if (same && joints > 0) {
            refresh[n] = preview && joints == 80;
            followers[n++] = {entity, source, !preview};
        }
    };
    if (g_worn) add(g_worn, "Wear", false, local_entity);
    for (const Dressed& d : g_dressed)
        if (d.made) add(d.made, "a partner's", false, d.body);
    g_figure.follower = -1;
    if (g_figure.made) {
        const int before = n;
        add(g_figure.made, "the menu's", false, g_figure.body);
        if (n != before) g_figure.follower = before;
    }
    const auto add_strap = [&](Strap& s, void* who) {
        s.follower = -1;
        if (!s.made || n >= game::kPoseFollowers) return;
        if (!s.fits) s.fits = probe::SameJoints(SkeletonOf(Rd<void*>(s.made, 0xC8)), SkeletonOf(Rd<void*>(s.sams, 0xC8)), game::StrapOnSams);
        if (s.fits) s.follower = n, followers[n++] = {s.made, who, false, s.sams};
    };
    add_strap(g_strap, local_entity);
    for (Dressed& d : g_dressed) add_strap(d.strap, d.body);
    add_strap(g_figure.strap, g_figure.body);
    for (Item& it : g_items) {
        if (n >= game::kPoseFollowers) break;
        if (it.made && it.made != g_worn) {
            const int before = n;
            add(it.made, it.label.c_str(), true, local_entity);
            if (n != before) refresh[before] = refresh[before] && SceneBody(Hex(it.key));
        }
    }
    game::SetPoseFollowers(followers, n);
    game::LogHands();
    // The game makes them at 15 updates a second; a worn one, and what hangs on it (hair), is updated on every frame instead.
    for (int i = 0; i < n; ++i) {
        if (!followers[i].worn && !followers[i].strap) continue;
        std::vector<void*> all;
        puppet::ChildEntities(followers[i].entity, all);
        all.push_back(followers[i].entity);
        for (void* e : all) game::UpdateEveryFrame(e);
        if (followers[i].source != local_entity) game::UpdateEveryFrame(followers[i].source);
        game::UpdateAfter(followers[i].source, followers[i].entity);  // a partner's too (the owner, 2026-12-25: theirs stuttered)
    }
    // The worn character is placed on you each frame (parented to you it stayed where it was made: the owner, 2026-12-19,
    // Deadman copied the moves but was not on the body).
    const bool worn = g_worn && local_entity && game::IsKindOf(g_worn, ".?AVEntity@@");
    const game::GameState state = game::ReadGameState();
    const game::EyeView view = worn ? HideFromCamera(local_entity, (state.hi >> 13 & 1) != 0) : game::EyeView::none;
    const std::uint32_t in_view = view == game::EyeView::none ? ~0u : view == game::EyeView::head ? kGloves | kExoskeleton : 0;
    if (worn) game::EndSuitWait(local_entity, now);
    // Nothing of his stays on in a room (hat and glasses count as worn there, and her hair went with them) or in the camera's eye.
    HideLook(g_hidden, local_entity, worn, now, worn && !game::PrivateRoom(state) ? KeptOn(Hex(g_worn_key), Kept()) & in_view : 0);
    game::KeepHoodDown(local_entity, worn && !(KeptOn(Hex(g_worn_key), kHood) & kHood));
    if (worn) HideHead(view == game::EyeView::head);  // before the hat's turn, which may want the hair off after
    HidePiece(worn ? g_worn : nullptr);
    HideHair(g_hidden, worn ? g_worn : nullptr, worn ? Hex(g_worn_key) : "");
    KeepPod(local_entity, worn && Hex(g_worn_key) == kTomorrowSuit);
    if (worn && Hex(g_worn_key) == kTomorrowSuit) tomorrowsuit::Tick(g_worn, local_entity, now);
    // Stutter check (log only): did something else move your skin since our last placement?
    static unsigned s_moved_by_game = 0;
    static void* s_placed_e = nullptr;
    static double s_placed_at[3] = {};
    if (worn && g_worn == s_placed_e) {
        double d2 = 0;
        for (int k = 0; k < 3; ++k) {
            const double d = Rd<double>(g_worn, 0xE8 + 8 * k) - s_placed_at[k];
            d2 += d * d;
        }
        if (d2 > 0.0001) ++s_moved_by_game;
    }
    if (worn) NotSolid(g_worn, "your character"), game::PlaceFollower(g_worn, local_entity);
    // The game updates a made cutscene body once or twice, then no more (test 19:32: 1 pose in 5 s, frozen in it):
    // a follower the game did not update since our last frame gets its model update from us.
    static void* s_prev[game::kPoseFollowers] = {};
    static std::uint64_t s_hits[game::kPoseFollowers] = {};
    static LONGLONG s_frame_qpc = 0, s_qpc_hz = 0;
    static unsigned s_forced = 0;
    // The frame's real length, from the precise clock: `now` (GetTickCount64) moves in ~16 ms steps, so at ~100 fps the model
    // was told 4 ms or 16 ms alternately, never the real ~10 ms, jerking hair, coats and anything else it moves over time
    // (2026-12-24, the skin stutter; the same clock made the stutter check's "uneven steps" meaningless).
    LARGE_INTEGER qpc;
    QueryPerformanceCounter(&qpc);
    if (!s_qpc_hz) {
        LARGE_INTEGER hz;
        QueryPerformanceFrequency(&hz);
        s_qpc_hz = hz.QuadPart;
    }
    const float dt = s_frame_qpc ? std::clamp(static_cast<float>(qpc.QuadPart - s_frame_qpc) / s_qpc_hz, 0.001f, 0.1f) : 0.016f;
    s_frame_qpc = qpc.QuadPart;
    // Stutter check (log only, 2026-12-23): your speed from one of our frames to the next. Even steps mean we see you at
    // the same point of each frame; steps that swing (a near-zero one, then a double) mean we place the skin on a
    // position that is sometimes this frame's and sometimes the last's.
    static double s_wearer_at[3] = {};
    static float s_last_speed = 0;
    static unsigned s_moving = 0, s_uneven = 0;
    if (worn) {
        double p[3], d2 = 0;
        for (int k = 0; k < 3; ++k) p[k] = Rd<double>(local_entity, 0xE8 + 8 * k), d2 += (p[k] - s_wearer_at[k]) * (p[k] - s_wearer_at[k]);
        const float speed = static_cast<float>(std::sqrt(d2) / dt);
        if (speed > 0.5f && speed < 40.0f && s_last_speed > 0.5f) {
            ++s_moving;
            if (speed < s_last_speed * 0.5f || speed > s_last_speed * 2.0f) ++s_uneven;
        }
        s_last_speed = speed < 40.0f ? speed : 0;
        std::copy(p, p + 3, s_wearer_at);
    }
    for (int i = 0; i < game::kPoseFollowers; ++i) {
        void* e = i < n ? followers[i].entity : nullptr;
        const std::uint64_t hits = game::PoseFollowHits(i);
        if (e && e == g_worn) {
            s_placed_e = e;
            for (int k = 0; k < 3; ++k) s_placed_at[k] = Rd<double>(e, 0xE8 + 8 * k);
        }
        const float step = e ? FollowerStep(e == s_prev[i], s_hits[i], hits, dt) : 0;
        if (step > 0 && game::ForceModelUpdate(e, step)) {
            ++s_forced;
            // A stationary cutscene preview lacks the per-frame placement that
            // animated partners get. Refresh only the two unparented previews.
            if (refresh[i] && game::PoseFollowHits(i) != hits) {
                game::WorldTransform at{};
                if (game::GetWorldTransform(e, &at)) game::PlaceEntity(e, at);
            }
        }
        s_prev[i] = e;
        s_hits[i] = game::PoseFollowHits(i);
    }
    static ULONGLONG s_log_ms = 0;
    if (n && now - s_log_ms >= 5000) {
        s_log_ms = now;
        bool off = false;
        const std::uint64_t calls = game::TakePoseFollowCalls(&off);
        for (int i = 0; i < n; ++i)
            if (!followers[i].strap) game::LogFollowerPose(i, followers[i].entity == g_worn);
        LOG("[cast] %d character(s) copying your moves: %llu poses given in 5 s, %u model updates run by us, your pose "
            "fingerprint %.4f%s", n, static_cast<unsigned long long>(calls), s_forced, game::PoseSourceDigest(),
            off ? "; TURNED OFF after a fault" : "");
        LOG("[cast] stutter check: how far you had moved from the skin when it took your pose: %s; your steps between our frames: %u "
            "while moving, %u uneven (under half or over double the last); your skin moved between our "
            "frame starts %u times", game::TakeWornGaps().c_str(), s_moving, s_uneven, s_moved_by_game);
        s_forced = 0;
        s_moving = s_uneven = s_moved_by_game = 0;
    }
}

// A world NPC (not in a cutscene): a person with an AI body and its own animation graph, like #42, the APAS
// president, the only made character that could walk (test 17:51). Test 18:24 (37be323): an animation graph alone
// also caught weapons, odradek scanners and buildings (and a made charge rod crashed), so an AIBodyComponent is needed
// too. Its own resource only (no parent chain); the label lists its DS components (porter, MULE, ...). Once per
// entity per game run; the entities with an animation graph but no AI body are logged once per resource class.
void NoteNpc(void* entity, const double where[3]) {
    if (game::PrivateRoom(game::ReadGameState())) return;
    static std::unordered_set<void*> s_checked;
    if (s_checked.size() > 50000) s_checked.clear();
    if (!s_checked.insert(entity).second) return;
    std::uint8_t key[16];
    void* res = nullptr;
    if (!ResourceKey(entity, key, &res) || !res || !game::IsKindOf(res, ".?AVEntityResource@@")) return;
    const std::string cls = game::ClassName(res);  // a copy: ClassName's text does not outlive the next call
    if (cls.find("DSPlayer") != std::string::npos) {
        // A player-type body that is not you or one of your copies: [I] a porter (test 18:49: the friendly porters
        // were not seen as anything else). Logged only for now (made the generic way it would have no Player).
        // Not "made from your resource": test 18:55 (4201c0f) saw only the A-kukan body, never the porters. [I] They
        // may be made from the same player resource as you (they wear porter suits like Sam).
        bool ours = entity == game::LocalPlayerEntity();
        for (int slot = 1; slot <= 3; ++slot) ours |= entity == game::BodyInSlot(slot);
        static int s_logged = 0;
        if (!ours && s_logged < 32) {
            ++s_logged;
            LOG("[cast] another player-type body (a porter?): %s %s, entity %s %p at %.0f %.0f %.0f, %u components, "
                "your resource %s, AI body %s, cargo carrier %s: %s", Hex(key).c_str(), cls.c_str(), game::ClassName(entity), entity,
                where[0], where[1], where[2], Rd<std::uint32_t>(entity, 0xA0), res == game::PlayerResource() ? "yes" : "no",
                game::FindComponent(entity, "AIBodyComponent") ? "yes" : "no",
                game::FindComponent(entity, "DSBaggageCarrierComponent") ? "yes" : "no", DsParts(entity, 400).c_str());
        }
        return;
    }
    // Test 19:07 (3a1349a): a friendly "Local Porter" (-2540 -2089, 19 m from the owner) is a talking figure with no
    // AI body, like the holograms that idle (#39-41): DSSoundBank DSAddComponentByDate DSEntityVariableLink
    // DSHumanHeadAim DSTalk, plus cover models (its clothes). Those are listed too.
    const bool talker = game::FindComponent(entity, "DSTalkComponent") && game::FindComponent(entity, "DSHumanHeadAimComponent");
    // A plain model built during a story cutscene (no DS components, unlike buildings and props) is listed too, as
    // "Cutscene model": test 18:47 (83b1434) saw both Tomorrow porter-suit guesses built that way in a live scene and
    // skipped here (the owner, 2026-12-22: list them to try and name).
    const bool scene_model = game::ReadGameState().cutscene && DsParts(entity, 200).empty() &&
                             !game::FindComponent(entity, "AIBodyComponent");
    if (!talker && !scene_model && !game::FindComponent(entity, "AIBodyComponent")) {
        // Once per resource (key), up to 48 (test 18:38: once per class hid which plain Entity was which; the
        // friendly porters may be among them), with where it is and its DS components.
        static std::vector<std::string> s_logged;
        const std::string k = Hex(key);
        if (s_logged.size() < 400 && std::find(s_logged.begin(), s_logged.end(), k) == s_logged.end()) {
            s_logged.push_back(k);
            LOG("[cast] not a person (no AI body), not listed: %s %s, entity %s at %.0f %.0f %.0f: %s", k.c_str(),
                cls.c_str(), game::ClassName(entity), where[0], where[1], where[2], DsParts(entity, 200).c_str());
        }
        return;
    }
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_loaded_file) LoadFile();
    for (Item& it : g_items)
        if (std::memcmp(it.key, key, 16) == 0) {
            Keep(it, entity);
            return;
        }
    if (g_items.size() >= kMax) return;
    const std::string ds = DsParts(entity, 140);
    const std::uint32_t n = Rd<std::uint32_t>(entity, 0xA0);
    Item it;
    std::memcpy(it.key, key, 16);
    char label[300];
    std::snprintf(label, sizeof(label), "%s (%s), %s, %u components, seen at %.0f %.0f %.0f",
                  scene_model ? "Cutscene model" : talker && !game::FindComponent(entity, "AIBodyComponent") ? "Talking figure" : "NPC",
                  ds.c_str(), cls.c_str(), n,
                  where[0], where[1], where[2]);
    it.label = label;
    LOG("[cast] noted %s %s (entity %p): %s", scene_model ? "cutscene model" : "world NPC", Hex(key).c_str(), entity, label);
    Keep(it, entity);
    g_items.push_back(std::move(it));
    SaveFile();
}

void Note(void* entity, std::size_t joints, const double where[3]) {
    // Keeping the private room's own models preceded two guest crashes at
    // 0x11F1D5. A story scene can overlap the same state bits (09:13:52).
    const auto state = game::ReadGameState();
    const bool room = game::PrivateRoom(state);
    if (room && (!state.cutscene || joints != 80 || session::PartnerConnected())) return;
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_loaded_file) LoadFile();
    bool added = false;
    void* e = entity;
    for (int depth = 0; e && depth < 6 && g_items.size() < kMax; ++depth, e = Rd<void*>(e, 0x80)) {
        if (!game::IsKindOf(e, ".?AVEntity@@")) break;
        std::uint8_t key[16];
        void* res = nullptr;
        if (!ResourceKey(e, key, &res) || !res || !game::IsKindOf(res, ".?AVEntityResource@@")) continue;
        const char* cls = game::ClassName(res);
        if (std::strstr(cls, "Sequence") || std::strstr(cls, "DSPlayer")) break;  // the cutscene itself, or you
        Item* have = nullptr;
        for (Item& it : g_items)
            if (std::memcmp(it.key, key, 16) == 0) have = &it;
        if (room) {
            // Only copy an already-loaded reference from the current live entity.
            std::uint8_t id[16]{};
            if (!have || !AllowRoomCast(Hex(key), static_cast<unsigned>(joints), state.cutscene,
                                           session::PartnerConnected()) ||
                Loaded(static_cast<char*>(e) + 0x68) != res ||
                !game::ReadMemory(static_cast<char*>(res) + 0x10, id, sizeof(id)) ||
                std::memcmp(id, key, sizeof(id))) continue;
            if (!have->kept) {
                Keep(*have, e);
                LOG("[cast] solo scene body %s held %d", Hex(key).c_str(), int(have->kept));
            }
            return;
        }
        if (have) {
            Keep(*have, e);
            continue;
        }
        Item it;
        std::memcpy(it.key, key, 16);
        char label[200];
        std::snprintf(label, sizeof(label), "%s%s, %zu-joint skeleton, seen at %.0f %.0f %.0f", depth ? "parent of: " : "",
                      cls, joints, where[0], where[1], where[2]);
        it.label = label;
        LOG("[cast] noted %s (entity %p, depth %d): %s", Hex(key).c_str(), e, depth, label);
        Keep(it, e);
        g_items.push_back(std::move(it));
        added = true;
    }
    if (added) SaveFile();
}

// The hologram of a ladder, anchor or building while you aim it (log only, #77): what a copy of it would be made from.
void NoteHologram(void* entity) {
    const std::uint32_t n = Rd<std::uint32_t>(entity, 0xA0);
    const char* comps = Rd<const char*>(entity, 0xA8);
    for (std::uint32_t i = 0; comps && i < n && i < 128; ++i) {
        const char* name = game::ClassName(Rd<void*>(comps, std::size_t{i} * 8));
        if (!name || !std::strstr(name, "ImaginaryMesh")) continue;
        static int s_lines = 0;
        if (s_lines++ >= 60) return;
        std::uint8_t key[16]{};
        void* res = nullptr;
        ResourceKey(entity, key, &res);
        game::WorldTransform t{};
        game::GetWorldTransform(entity, &t);
        void* parent = Rd<void*>(entity, 0x80);
        LOG("[hologram] %s %p: %s, resource %s %s, at %.1f %.1f %.1f, parent %s", game::ClassName(entity), entity, name,
            Hex(key).c_str(), res ? game::ClassName(res) : "-", t.pos[0], t.pos[1], t.pos[2], parent ? game::ClassName(parent) : "none");
        return;
    }
}

void Tick(void* local_entity) {
    {
        std::lock_guard<std::mutex> l(g_lock);
        ForgetGone();
    }
    if (game::PrivateRoom(game::ReadGameState())) {
        // Room entities can vanish before the next tick. Never retain them for later inspection.
        void* discard[128];
        for (int n; (n = game::TakeNewNpcs(discard, 128)) > 0;)
            for (int i = 0; i < n; ++i)
                if (game::IsKindOf(discard[i], kSpareSam)) g_spare = discard[i];  // the game's own, there in every world
        return;  // the character you wear stays on (DressBodies); putting on or taking off waits until you are out
    }
    // World NPCs built since the last frame (game::TakeNewNpcs), noted at once, loads included (most spawn during
    // one): an entity just built is alive, while one held over a load might be freed by then.
    // Every entity built is looked at; one without an animation graph, a player-type body or cargo is noted only if
    // it is a skinned body (the porters, test 19:01, were none of those three: [I] something plainer).
    {
        static void* npcs[512];  // static: game thread only
        for (int n; (n = game::TakeNewNpcs(npcs, 512)) > 0;) {
            for (int i = 0; i < n; ++i) {
                void* e = npcs[i];
                if (!e || !game::IsKindOf(e, ".?AVEntity@@")) continue;
                if (game::IsKindOf(e, kSpareSam)) g_spare = e;
                fxprobe::NoteEntity(e);
                scanglow::NoteEntity(e);
                featureprobe::NoteEntity(e);
                places::NoteEntity(e);
                NoteHologram(e);
                game::WorldTransform t{};
                const bool have = game::GetWorldTransform(e, &t);
                const bool kind = game::IsKindOf(e, ".?AVDSPlayerEntity@@") || game::FindComponent(e, "GraphAnimationManager") ||
                                  game::FindComponent(e, "DSBaggageCarrierComponent");
                // Otherwise only skinned (a body that bends: people, animals), anywhere: test 19:12 (4137e89) the 150 m
                // filter kept only a hologram; [I] the porters are built during the load while your position is still
                // the old one. Clothing layers, gear, weapons and buildings are left out (they are not bodies).
                if (!kind && (!game::FindComponent(e, "SkinnedModel") || game::IsKindOf(e, ".?AVCoverModelEntity@@") ||
                              game::IsKindOf(e, ".?AVDSEquipmentEntity@@") || game::IsKindOf(e, ".?AVDSWeaponEntity@@") ||
                              game::FindComponent(e, "DSConstructionComponent")))
                    continue;
                const double none[3] = {0, 0, 0};
                NoteNpc(e, have ? t.pos : none);
            }
            if (n < 512) break;
        }
    }

    int request, wear;
    bool remove, take_off;
    {
        std::lock_guard<std::mutex> l(g_lock);
        PollRoots();
        request = g_request, remove = g_remove, wear = g_wear, take_off = g_take_off;
        g_request = -1, g_remove = false, g_wear = -1, g_take_off = false;
        if (g_save_gear && g_worn) WriteGear(Hex(g_worn_key), game::GetGearTuning());
        g_save_gear = false;
    }
    if (!local_entity) return;
    const ULONGLONG now = GetTickCount64();
    const auto state = game::ReadGameState();
    if (!state.loading) ReportCast(now, state.cutscene);
    std::lock_guard<std::mutex> l(g_lock);

    {   // the stream watch (log only, game.cpp): every listed character's key, and its entry polled each frame
        static std::size_t watched = 0;
        for (; watched < g_items.size(); ++watched) {
            unsigned char k[1][16];
            std::memcpy(k[0], g_items[watched].key, 16);
            game::WatchStreamKeys(k, 1);
        }
        game::PollStreamWatch();
    }

    {   // the chosen character: worn again 1 s into gameplay after a start, 5 s after a load that took it off, 3 tries 30 s apart
        static bool s_worn_once = false;
        if (!g_loaded_file) LoadFile();  // else it waited until the menu was opened (17 s, the owner, 2026-12-27)
        if (!g_chosen_read) ReadChosen();
        const bool worn = g_worn && game::IsKindOf(g_worn, ".?AVEntity@@");
        if (state.loading || state.cutscene) g_steady_ms = 0;
        else if (!g_steady_ms) g_steady_ms = now;
        if (worn) g_rewear_tries = 0, s_worn_once = true;
        if (!worn && wear < 0 && !take_off && !g_chosen.empty() && g_steady_ms && now - g_steady_ms > (s_worn_once ? 5000u : 1000u) &&
            now - g_rewear_ms > 30000 && g_rewear_tries < 3) {
            for (std::size_t i = 0; i < g_items.size(); ++i)
                if (Hex(g_items[i].key) == g_chosen) {
                    g_rewear_ms = now, ++g_rewear_tries, g_wear = int(i);
                    LOG("[cast] wear: your chosen character %s again (try %d)", g_chosen.c_str(), g_rewear_tries);
                    break;
                }
        }
    }

    if (remove || take_off || wear >= 0) game::SetPoseFollowers(nullptr, 0);
    if (remove) {
        int n = 0;
        for (Item& it : g_items)
            if (it.made) {
                if (game::IsKindOf(it.made, ".?AVEntity@@")) n += game::RemoveEntity(it.made, false);
                it.made = nullptr, it.state.clear();
            }
        g_note = "Removed " + std::to_string(n) + " loaded character(s).";
        LOG("[cast] %s", g_note.c_str());
    }

    // The old one stays on until the next one's file is in, so Sam is not seen between two characters.
    if ((take_off || (wear >= 0 && wear < int(g_items.size()) && ResourceOf(g_items[wear]))) && g_worn) {
        if (game::IsKindOf(g_worn, ".?AVEntity@@")) game::RemoveEntity(g_worn, false);
        LOG("[cast] wear: taken off");
        g_worn = nullptr;
        game::SetGearTuning({});
        if (take_off) g_note = "Taken off.";
    }
    if (wear >= 0 && wear < int(g_items.size())) {
        Item& it = g_items[wear];
        void* res = ResourceOf(it);
        game::WorldTransform at{};
        if (res && game::IsKindOf(res, ".?AVCoverModelEntityResource@@")) {
            g_note = "A cover model (a clothing layer): it can't be made on its own.";
        } else if (!res || !game::IsKindOf(res, ".?AVEntityResource@@")) {
            if (CastFiles(Hex(it.key))[0].empty()) g_note = "Not held this session: play a cutscene with it first.";
            else it.wear_next = true, request = wear;  // its file first
        } else if (it.crashed) {
            g_note = "It crashed the game last time it was made: not made again.";
        } else if (game::GetWorldTransform(local_entity, &at)) {
            LOG("[cast] wear %s (%s): making it", Hex(it.key).c_str(), it.label.substr(0, 80).c_str());
            g_worn = MakeMarked(it, res, at);
            std::memcpy(g_worn_key, it.key, 16);
            LOG("[cast] wear %s: made %p on you", Hex(it.key).c_str(), g_worn);
            game::SetGearTuning(ReadGear(Hex(it.key)));
            g_note = g_worn ? "Wearing " + it.label : "Could not make it.";
        }
    }

    if (request >= 0 && request < int(g_items.size())) {
        Item& it = g_items[request];
        void* mgr = StreamingManager();
        void* own_entry = Rd<void*>(Rd<void*>(local_entity, 0x68), 0);
        if (state.loading || state.cutscene || it.state == "loading roots" ||
            it.state == "waiting for its object" || it.state == "loading") {
            g_note = "Wait for gameplay and any pending Load to finish.";
        } else if (const auto files = CastFiles(Hex(it.key)); !ResourceOf(it) && !files[0].empty() && mgr && own_entry) {
            const ObjectPath path{Rd<const void*>(own_entry, 0), 0xFFFFFFFFu};
            for (std::string_view file : files) {
                std::uint8_t k[16];
                if (it.found || !it.root_refs.empty() || !FromHex(std::string(file), k)) break;
                void** ref = new void*(nullptr);
                const bool ok = CallBindAndRequest(mgr, ref, &path, k);
                LOG("[cast] load %s: the file it is in, %s: %s, %s", Hex(it.key).c_str(), std::string(file).c_str(),
                    IndexState(k).c_str(), ok ? "asked for" : "refused");
                if (ok) it.root_refs.push_back(ref);
                else if (!*ref) delete ref;
            }
            it.walk.clear(), it.walked.clear(), it.walk_at = 0;
            it.state = it.root_refs.empty() ? "failed: its file could not be asked for" : "loading roots";
            it.asked_ms = now;
            g_note = (it.root_refs.empty() ? "Its file could not be loaded: " : "Loading ") + it.label;
        } else if (!ResourceOf(it) && SceneBody(Hex(it.key))) {
            it.state = "needs its cutscene this run";
            g_note = "Full body unavailable. Replay its cutscene solo before Load.";
            LOG("[cast] load %s: no retained body, skipped file requests", Hex(it.key).c_str());
        } else if (!ResourceOf(it) && !it.roots.empty() && mgr && own_entry && !it.checked) {
            // Saved hints need graph verification too. Re-run gameplay and
            // live loader checks when the deferred request resumes.
            if (!it.checking) {
                RootQuery q;
                std::memcpy(q.character.bytes, it.key, 16);
                q.verification = true;
                for (const auto& name : it.roots) {
                    RootKey k{};
                    if (FromHex(name, k.bytes)) q.candidates.push_back(k);
                }
                g_pending_roots.push_back(std::move(q));
                it.checking = true;
            }
            g_request = request;
            g_note = "Checking character files...";
        } else if (!ResourceOf(it) && !it.roots.empty() && mgr && own_entry && it.verified.empty() && it.root_refs.empty()) {
            // A missing graph, failed job or entirely invalid list cannot
            // authorize even the preliminary bind. A later Load may retry.
            it.checked = false;
            it.state = "failed: no verified streaming file";
            g_note = "Load refused. No verified streaming file.";
        } else if (!ResourceOf(it) && !it.roots.empty() && mgr && own_entry) {
            const ObjectPath path{Rd<const void*>(own_entry, 0), 0xFFFFFFFFu};
            LOG("[cast] load %s: own key %s", Hex(it.key).c_str(), IndexState(it.key).c_str());
            for (const std::string& r : it.roots) {
                std::uint8_t k[16];
                if (FromHex(r, k)) LOG("[cast] load %s: root %s %s", Hex(it.key).c_str(), r.c_str(), IndexState(k).c_str());
            }
            if (!it.ref) it.ref = new void*(nullptr);
            if (!Rd<void*>(it.ref, 0)) {
                const bool bound = CallBind(mgr, it.ref, &path, it.key);
                void* node = Rd<void*>(it.ref, 0);
                void* entry = Rd<void*>(node, 0);
                LOG("[cast] load %s: own key bound first, not requested (%s), node %p, entry %p, object %p, count %d",
                    Hex(it.key).c_str(), bound ? "ok" : "FAULTED", node, entry, EntryObject(it.ref),
                    Rd<std::int32_t>(entry, 0x28));
            }
            int asked = it.root_refs.empty() ? 0 : int(it.root_refs.size());
            if (asked) LOG("[cast] load %s: its %d root(s) were asked for before this run's first try; if they are "
                           "loaded already its object will not fill (restart the game to retry)", Hex(it.key).c_str(), asked);
            for (const std::string& r : it.root_refs.empty() ? it.roots : std::vector<std::string>{}) {
                std::uint8_t k[16];
                if (!FromHex(r, k) || !std::memcmp(k, it.key, 16) ||
                    std::find(it.verified.begin(), it.verified.end(), Hex(k)) == it.verified.end()) {
                    LOG("[cast] load %s: root %s invalid, same as object or absent from graph: skipped", Hex(it.key).c_str(), r.c_str());
                    continue;
                }
                void** ref = new void*(nullptr);
                const bool ok = CallBindAndRequest(mgr, ref, &path, k);
                if (!ok) {
                    if (!*ref) delete ref;
                    LOG("[cast] load %s: refused root %s (no verified live file or binding changed)", Hex(it.key).c_str(), r.c_str());
                    continue;
                }
                void* node = Rd<void*>(ref, 0);
                LOG("[cast] load %s: root %s bound and requested or resident, node %p, flags %016llX, loaded %s",
                    Hex(it.key).c_str(), r.c_str(), node,
                    static_cast<unsigned long long>(Rd<std::uint64_t>(node, 8)), Loaded(ref) ? "yes" : "no");
                it.root_refs.push_back(ref), ++asked;
            }
            it.state = asked ? "loading roots" : "failed: no root could be asked for";
            it.asked_ms = now;
            g_note = asked ? "Loading " + it.label + " (its files first)..." : "Load refused. No verified streaming file.";
        } else if (!ResourceOf(it)) {
            it.state = "needs its cutscene this run";
            g_note = "Not held this session: play a cutscene with it first (the game can only load it from there).";
            LOG("[cast] load %s: not kept this session", Hex(it.key).c_str());
        } else {
            it.state = "loading";
            it.asked_ms = now;
            g_note = "Loading " + it.label + "...";
        }
    }

    for (Item& it : g_items)
        if (it.made && !it.parts_logged && now - it.made_ms >= 2000 && game::IsKindOf(it.made, ".?AVEntity@@")) {
            it.parts_logged = true;
            LogParts(it);
        }

    if (state.loading || state.cutscene) return;

    for (Item& it : g_items) {
        if (it.state != "loading roots") continue;
        int in = 0;
        for (void* r : it.root_refs) in += Loaded(r) ? 1 : 0;
        if (in < int(it.root_refs.size())) {
            if (now - it.asked_ms > kTimeoutMs) {
                LOG("[cast] load %s: only %d of %zu root(s) loaded after 30 s", Hex(it.key).c_str(), in, it.root_refs.size());
                it.state = "failed: its files did not load in 30 s";
                g_note = "Its files did not load: " + it.label;
            }
            continue;
        }
        if (!CastFiles(Hex(it.key))[0].empty()) {
            const int r = WalkStep(it);
            if (!r) continue;
            LOG("[cast] load %s: its file is in; %s after %zu object(s) looked at, %llu ms after the request: %p", Hex(it.key).c_str(),
                r > 0 ? "found" : "NOT found", it.walk_at, now - it.asked_ms, it.found);
            it.walk = {}, it.walked = {}, it.walk_at = 0;
            it.asked_ms = now;
            it.state = r > 0 ? "loading" : "failed: not in its file";
            if (r < 0) g_note = "Not found in its file: " + it.label;
            if (r > 0 && it.wear_next) it.state.clear(), g_wear = static_cast<int>(&it - g_items.data());
            else if (r > 0 && it.for_partner) it.state.clear();  // DressBodies puts it on
            it.wear_next = it.for_partner = false;
            continue;
        }
        void* node = Rd<void*>(it.ref, 0);
        void* entry = Rd<void*>(node, 0);
        LOG("[cast] load %s: %d root(s) loaded after %llu ms; its own entry %p: object %p, count %d, node flags %016llX",
            Hex(it.key).c_str(), in, now - it.asked_ms, entry, EntryObject(it.ref), Rd<std::int32_t>(entry, 0x28),
            static_cast<unsigned long long>(Rd<std::uint64_t>(node, 8)));
        LOG("[cast] load %s: own key now %s", Hex(it.key).c_str(), IndexState(it.key).c_str());
        it.state = entry ? "waiting for its object" : "failed: its own key could not be bound";
        it.asked_ms = now;
    }

    for (Item& it : g_items) {
        if (it.state != "waiting for its object") continue;
        if (Loaded(it.ref)) {
            LOG("[cast] load %s: its object is in after %llu ms: %p %s", Hex(it.key).c_str(), now - it.asked_ms,
                EntryObject(it.ref), game::ClassName(EntryObject(it.ref)));
            it.state = "loading";
            continue;
        }
        if (now - it.asked_ms > kObjectWaitMs) {
            void* node = Rd<void*>(it.ref, 0);
            LOG("[cast] load %s: no loaded object after %llu s (node %p, entry %p, flags %016llX)",
                Hex(it.key).c_str(), kObjectWaitMs / 1000, node, Rd<void*>(node, 0),
                static_cast<unsigned long long>(Rd<std::uint64_t>(node, 8)));
            it.state = "failed: no loaded resource";
            g_note = "No loaded resource for " + it.label;
        }
    }

    for (Item& it : g_items) {
        if (it.state != "loading") continue;
        void* obj = it.found ? ResourceOf(it) : Loaded(it.ref);
        if (obj) {
            std::uint8_t id[16]{};
            if (!game::ReadMemory(static_cast<char*>(obj) + 0x10, id, 16) || std::memcmp(id, it.key, 16)) {
                LOG("[cast] load %s: refused object with unverified key", Hex(it.key).c_str());
                it.state = "failed: object key mismatch";
                g_note = "Load refused. The resource ID could not be verified.";
                continue;
            }
        }
        if (!obj) {
            if (now - it.asked_ms > kTimeoutMs) {
                void* node = Rd<void*>(it.ref, 0);
                LOG("[cast] %s: not loaded after %llu s (node %p, entry %p, flags %016llX)", Hex(it.key).c_str(),
                    kTimeoutMs / 1000, node, Rd<void*>(node, 0), static_cast<unsigned long long>(Rd<std::uint64_t>(node, 8)));
                it.state = "failed: not loaded in 30 s";
                g_note = "Not loaded after 30 s: " + it.label;
            }
            continue;
        }
        if (it.label.find("DSPatrol") != std::string::npos || it.label.find("DSNpcEquipWeapon") != std::string::npos) {
            // Test 18:39 (12cc339): a MULE made from its resource alone crashed 20 ms later at DS2.exe+0x1AE263B (an
            // AI update reads [[component+0x4E0]+0x50], null: [I] a link its camp / DSBanditManager sets when it
            // spawns one). The president (#42), also AI, was fine: the patrolling, armed NPCs need their camp.
            LOG("[cast] %s is a patrolling armed NPC (a MULE): not made on its own", Hex(it.key).c_str());
            it.state = "MULE: needs its camp, can't be made on its own";
            continue;
        }
        if (game::IsKindOf(obj, ".?AVDSWeaponEntityResource@@") || game::IsKindOf(obj, ".?AVDSEquipmentEntityResource@@")) {
            // Test 18:27 (37be323): a made charge rod crashed at DS2.exe+0x200F14E (read of [0+0x258]: the holder it
            // looks up through a component is missing). Weapons and tools need someone holding them.
            LOG("[cast] %s is a weapon or tool: not made on its own", Hex(it.key).c_str());
            it.state = "weapon or tool: can't be made on its own";
            continue;
        }
        if (game::IsKindOf(obj, ".?AVCoverModelEntityResource@@")) {
            // Test 16:59 (80e71e9): making a CoverModelEntityResource on its own crashed in entity_create (read of
            // [0+0xD8] at DS2.exe+0x34B862): a cover model is a clothing layer that needs the body it covers.
            LOG("[cast] %s is a cover model (a clothing layer): not made on its own", Hex(it.key).c_str());
            it.state = "cover model: can't be made on its own";
            continue;
        }
        if (!game::IsKindOf(obj, ".?AVEntityResource@@")) {
            LOG("[cast] %s loaded as %s, not an EntityResource: not made", Hex(it.key).c_str(), game::ClassName(obj));
            it.state = "failed: not an EntityResource";
            continue;
        }
        game::WorldTransform at{};
        if (it.crashed || !Ahead(local_entity, &at)) continue;
        LOG("[cast] %s loaded after %llu ms (%s): making it 3 m ahead at %.1f %.1f %.1f", Hex(it.key).c_str(),
            now - it.asked_ms, game::ClassName(obj), at.pos[0], at.pos[1], at.pos[2]);
        it.made = MakeMarked(it, obj, at);
        it.made_ms = now;
        LOG("[cast] %s: %s", Hex(it.key).c_str(), it.made ? "made" : "CreateEntity returned nothing");
        it.state = it.made ? "made" : "failed: not made";
        g_note = (it.made ? "Made " : "Could not make ") + it.label;
    }
}

namespace {
// A resource by key from the file that holds it (VehicleFile): asked for once, its object found by a walk of the file.
// Null until then; *failed once it cannot be had. Game thread only.
void* ResourceFromFile(void* local_entity, const std::array<std::uint8_t, 16>& key, const VehicleFile& file, const char* tag,
                       bool* failed, const char* cls = nullptr) {
    static std::vector<Item> s_items;
    auto it = std::find_if(s_items.begin(), s_items.end(), [&](const Item& i) { return !std::memcmp(i.key, key.data(), 16); });
    if (it == s_items.end()) {
        Item fresh;
        std::memcpy(fresh.key, key.data(), 16);
        fresh.cls = cls;
        s_items.push_back(std::move(fresh));
        it = s_items.end() - 1;
        void* mgr = StreamingManager();
        void* own_entry = Rd<void*>(Rd<void*>(local_entity, 0x68), 0);
        std::uint8_t k[16];
        void** ref = new void*(nullptr);
        bool ok = false, in = false;
        if (mgr && own_entry && FromHex(std::string(file.file), k)) {
            const ObjectPath path{Rd<const void*>(own_entry, 0), 0xFFFFFFFFu};
            in = file.resident && CallBind(mgr, ref, &path, k) && EntryObject(ref);
            ok = (!file.resident || in) && CallBindAndRequest(mgr, ref, &path, k);
        }
        LOG("[%s] %s: the file it is in, %s: %s", tag, Hex(it->key).c_str(), file.file.empty() ? "not known" : std::string(file.file).c_str(),
            ok ? "asked for" : file.resident && !in ? "not in memory" : "refused");
        if (ok) it->root_refs.push_back(ref);
        else if (!*ref) delete ref;
        it->state = ok ? "loading" : "failed";
        it->asked_ms = GetTickCount64();
    }
    if (it->state == "loading") {
        if (!Loaded(it->root_refs[0])) {
            if (GetTickCount64() - it->asked_ms > kTimeoutMs)
                it->state = "failed", LOG("[%s] %s: its file did not load in 30 s", tag, Hex(it->key).c_str());
        } else if (const int r = WalkStep(*it)) {
            LOG("[%s] %s: its file is in; %s after %zu object(s) looked at, %llu ms after the request", tag, Hex(it->key).c_str(),
                r > 0 ? "found" : "NOT found", it->walk_at, GetTickCount64() - it->asked_ms);
            it->walk = {}, it->walked = {}, it->walk_at = 0;
            it->state = r > 0 ? "" : "failed";
        }
    }
    *failed = it->state == "failed";
    return ResourceOf(*it);
}
}  // namespace

void* VehicleResource(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed) {
    std::uint8_t k[16];
    std::memcpy(k, key.data(), 16);
    return ResourceFromFile(local_entity, key, VehicleFileOf(Hex(k)), "vehicle", failed);
}

void* PartResource(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed) {
    return ResourceFromFile(local_entity, key, {kPartsFile}, "puppet", failed);
}

void* EntityFile(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed) {
    std::uint8_t k[16];
    std::memcpy(k, key.data(), 16);
    const std::string name = Hex(k);
    return ResourceFromFile(local_entity, key, {name}, "grab", failed);
}

void* ObjectInFile(void* local_entity, const std::array<std::uint8_t, 16>& file, const char* cls, bool* failed) {
    std::uint8_t k[16];
    std::memcpy(k, file.data(), 16);
    const std::string name = Hex(k);
    return ResourceFromFile(local_entity, file, {name}, "power-vfx", failed, cls);
}

bool WornCharacter(std::array<std::uint8_t, 16>* key, std::uint8_t* pieces) {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_worn || !game::IsKindOf(g_worn, ".?AVEntity@@") || game::PrivateRoom(game::ReadGameState())) return false;
    std::memcpy(key->data(), g_worn_key, 16);
    *pieces = Kept();
    return true;
}

int PieceCount() { return g_piece_count.load(); }
int HiddenPiece() { return g_piece.load(); }
void RequestHidePiece(int piece) { g_piece.store(piece); }

int HiddenHoodLayer() { return g_hood_layer.load(); }
void RequestHideHoodLayer(int layer) { g_hood_layer.store(layer); }

void* DressedEntity(int slot) {
    std::lock_guard<std::mutex> l(g_lock);
    return slot > 0 && slot < bodies::kSlots ? g_dressed[slot].made : nullptr;
}

void* WornOver(const void* body, const void* local_entity) {
    if (!body) return nullptr;
    std::lock_guard<std::mutex> l(g_lock);
    if (body == local_entity) return g_worn;
    for (int slot = 1; slot < bodies::kSlots; ++slot)
        if (g_dressed[slot].body == body) return g_dressed[slot].made;
    return nullptr;
}

namespace {
constexpr std::array<std::uint8_t, 16> kStrap = {0x8D, 0x4B, 0xA9, 0x20, 0x8B, 0x68, 0x44, 0x0A, 0x9D, 0xEB, 0x6D, 0x22, 0x42, 0xB5, 0xA2, 0x90};
constexpr std::string_view kStrapFile = "78B17E7CF5554579A9E581A7C27AB558";

// `who`, wearing `character` (null: themselves). Every frame, before FollowYourPose. g_lock held.
void DressStrap(Strap& s, void* who, void* character, void* local_entity, ULONGLONG now) {
    const auto is_entity = [](void* e) { return e && game::IsKindOf(e, ".?AVEntity@@"); };
    if (s.made && !is_entity(s.made)) game::SetPoseFollowers(nullptr, 0), s.made = nullptr;  // another world
    if (s.sams && (!is_entity(s.sams) || Rd<void*>(s.sams, 0x80) != who)) s.sams = nullptr, s.hid = false;
    if (character && !s.sams && now - s.look_ms > 500) {
        s.look_ms = now;
        std::vector<void*> parts;
        puppet::ChildEntities(who, parts);
        for (void* p : parts)
            if (Rd<void*>(p, 0x80) == who && game::FindComponent(p, "DSDakkoHimoControllerComponent")) s.sams = p, s.gave_up = false;
    }
    if (!character || !s.sams || s.gave_up) {
        if (s.made) game::SetPoseFollowers(nullptr, 0), game::RemoveEntity(s.made, false);
        if (s.hid && s.sams) game::SetEntityHidden(s.sams, false);
        s.made = nullptr, s.hid = false;
        return;
    }
    if (!s.made) {
        const game::GameState state = game::ReadGameState();
        game::WorldTransform at{};
        if (state.loading || state.cutscene) return;
        void* res = ResourceFromFile(local_entity, kStrap, {kStrapFile}, "strap", &s.gave_up);
        if (!res || !game::GetWorldTransform(who, &at)) return;
        s.made = Make(res, at);
        s.gave_up = !s.made, s.fits = s.told = false, s.follower = -1, s.made_ms = now;
        LOG("[strap] made %p for %p, in place of Sam's own %p", s.made, who, s.sams);
        if (!s.made) return;
    }
    NotSolid(s.made, "a strap");
    game::PlaceFollower(s.made, who);
    if (!s.told) {
        const std::uint64_t hits = s.follower < 0 ? 0 : game::PoseFollowHits(s.follower);
        if (hits < 3 && now - s.made_ms < 2000) return;
        s.told = true, s.gave_up = hits < 3;
        LOG("[strap] %p %s", s.made, s.gave_up ? s.fits ? "FAILED, it takes no poses: Sam's own stays" : "FAILED, it has another skeleton: Sam's own stays" : "moves with its wearer: shown, Sam's own is hidden");
        if (s.gave_up) return;
    }
    // Shown when the game shows Sam's own and the character is drawn.
    const bool hide = !game::EntityVisible(s.sams) || game::EntityHiddenOverride(character);
    if (hide != game::EntityHiddenOverride(s.made)) game::SetEntityHidden(s.made, hide);
    if (!game::EntityHiddenOverride(s.sams)) s.hid |= game::SetEntityHidden(s.sams, true);
}

// The character you wear on the spare Sam while a menu shows him. g_lock held.
void DressFigure(const game::GameState& state, ULONGLONG now) {
    Dressed& d = g_figure;
    const bool worn = g_worn && game::IsKindOf(g_worn, ".?AVEntity@@");
    const bool menu = worn && (state.lo & (1ull << 9)) && !state.loading;
    // A world that was up before the mod's hooks (behind the title screen) has one nobody saw being made (the owner, 2026-12-27).
    static bool s_looked = false;
    if (menu && !s_looked && !game::IsKindOf(g_spare, kSpareSam)) {
        g_spare = game::FindEntityOfClass(kSpareSam);
        LOG("[cast] menu figure: the game's spare Sam %s", g_spare ? "found in the world" : "NOT found: the menu shows Sam");
    }
    s_looked = menu;
    void* spare = game::IsKindOf(g_spare, kSpareSam) ? g_spare : nullptr;
    const bool want = menu && spare;
    static ULONGLONG s_made_ms = 0;
    static std::uint64_t s_hits = 0;
    static bool s_told = false;
    if (d.made && !game::IsKindOf(d.made, ".?AVEntity@@")) {
        game::SetPoseFollowers(nullptr, 0);
        d.made = nullptr;
    }
    const auto take_off = [&] {
        if (d.made) {
            game::SetPoseFollowers(nullptr, 0);
            game::RemoveEntity(d.made, false);
        }
        HideLook(d.hidden, spare, false, now);
        d.made = nullptr;
    };
    if (!want || spare != d.body || std::memcmp(g_worn_key, d.key, 16)) {
        take_off();
        d.body = spare, d.gave_up = false;
        std::memcpy(d.key, g_worn_key, 16);
        if (!want) return;
    }
    if (d.gave_up) return;
    if (!d.made) {
        auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return !std::memcmp(i.key, d.key, 16); });
        void* res = it == g_items.end() ? nullptr : ResourceOf(*it);
        game::WorldTransform at{};
        if (res && game::IsClass(res, "EntityResource") && game::GetWorldTransform(spare, &at)) d.made = Make(res, at);
        d.gave_up = !d.made, d.follower = -1;
        s_made_ms = now, s_told = false;
        LOG("[cast] menu figure: %s made %p on the game's spare Sam %p at %.0f %.0f %.0f, state %llX", Hex(d.key).c_str(), d.made, spare,
            at.pos[0], at.pos[1], at.pos[2], static_cast<unsigned long long>(state.lo));
        if (!d.made) return;
    }
    if (d.follower < 0) {
        if (now - s_made_ms < 1000) return;
        LOG("[cast] menu figure: FAILED, the character cannot take the spare Sam's poses: he stays himself");
        take_off();
        d.gave_up = true;
        return;
    }
    NotSolid(d.made, "the menu's character");
    game::PlaceFollower(d.made, spare);
    HideLook(d.hidden, spare, true, now, KeptOn(Hex(d.key), Kept()));
    HideHair(d.hidden, d.made, Hex(d.key));
    if (Hex(d.key) == kTomorrowSuit) tomorrowsuit::Tick(d.made, game::LocalPlayerEntity(), now);
    if (s_told) return;
    if (now - s_made_ms < 1000) {
        s_hits = game::PoseFollowHits(d.follower);
    } else if (now - s_made_ms >= 2000) {
        s_told = true;
        const auto poses = static_cast<unsigned long long>(game::PoseFollowHits(d.follower) - s_hits);
        const bool ok = poses && game::EntityVisible(d.made) && game::EntityHiddenOverride(spare);
        LOG("[cast] menu figure: %s, %llu poses taken in a second, the character %s, Sam %s with %zu of his parts", ok ? "OK" : "FAILED",
            poses, game::EntityVisible(d.made) ? "visible" : "NOT visible", game::EntityHiddenOverride(spare) ? "hidden" : "NOT hidden",
            d.hidden.list.size());
    }
}
}  // namespace

void DressBodies(void* local_entity) {
    const auto state = game::ReadGameState();
    if (!local_entity) return;
    const bool room = game::PrivateRoom(state);
    const ULONGLONG now = GetTickCount64();
    static ULONGLONG s_load_ms = 0;
    if (state.loading) s_load_ms = now;
    const bool settled = now - s_load_ms > 10000;
    std::lock_guard<std::mutex> l(g_lock);
    for (int slot = 1; slot < bodies::kSlots; ++slot) {
        Dressed& d = g_dressed[slot];
        void* body = game::BodyInSlot(slot);
        std::uint8_t key[16] = {};
        bool scene = false;
        std::uint8_t pieces = 0;
        const bool want = body && puppet::WornCharacter(slot, key, &scene, &pieces);
        if (d.made && !game::IsKindOf(d.made, ".?AVEntity@@")) {
            game::SetPoseFollowers(nullptr, 0);  // drop sources before capture after a load
            d.made = nullptr;
        }
        if (!want || body != d.body || std::memcmp(key, d.key, 16)) {
            if (d.made) {
                game::SetPoseFollowers(nullptr, 0);
                game::RemoveEntity(d.made, false);
                LOG("[cast] body %d: the worn character is taken off", slot);
            }
            HideLook(d.hidden, body, false, now);
            d.made = nullptr, d.body = body, d.gave_up = d.scene = false, d.try_ms = 0;
            std::memcpy(d.key, key, 16);
            if (!want) continue;
        }
        // One made 3 s after a trip to the other continent took its poses and was not seen (the owner, 2026-12-27; why is not
        // known): such a one is made once more when the world has had its time.
        if (d.made && d.again && settled && !room && !state.cutscene) {
            game::SetPoseFollowers(nullptr, 0);
            game::RemoveEntity(d.made, false);
            LOG("[cast] body %d: the character was made just after a load: made again", slot);
            d.made = nullptr, d.scene = false, d.try_ms = 0;
        }
        game::WorldTransform at{};
        if (!d.made) {
            if (d.gave_up || room || state.loading || state.cutscene || now < d.try_ms) continue;
            d.try_ms = now + 500;
            if (!g_loaded_file) LoadFile();
            auto it = std::find_if(g_items.begin(), g_items.end(), [&](const Item& i) { return !std::memcmp(i.key, key, 16); });
            if (it == g_items.end()) {
                if (g_items.size() >= kMax) continue;
                Item fresh;
                std::memcpy(fresh.key, key, 16);
                fresh.label = "Worn by a partner, 80-joint skeleton";
                g_items.push_back(std::move(fresh));
                it = g_items.end() - 1;
            }
            void* res = ResourceOf(*it);
            if (!res) {
                if (it->state == "loading roots" || g_request >= 0) continue;  // on its way
                const bool asked = it->state.starts_with("failed");
                if (asked || CastFiles(Hex(key))[0].empty()) {
                    d.gave_up = true, it->for_partner = false;
                    LOG("[cast] body %d: its player wears %s, which this game cannot load (%s): they stay Sam here", slot,
                        Hex(key).c_str(), asked ? it->state.c_str() : "its file is not known");
                    continue;
                }
                it->for_partner = true;
                g_request = static_cast<int>(it - g_items.begin());
                continue;
            }
            if (!game::IsClass(res, "EntityResource") || !game::GetWorldTransform(body, &at)) {
                d.gave_up = !game::IsClass(res, "EntityResource");
                continue;
            }
            d.made = Make(res, at);
            d.gave_up = !d.made;
            LOG("[cast] body %d: its player wears %s: made %p", slot, Hex(key).c_str(), d.made);
            if (!d.made) continue;
            d.again = !settled, d.told = false, d.made_ms = now;
        }
        NotSolid(d.made, "a player's character");
        game::PlaceFollower(d.made, body);
        HideLook(d.hidden, body, true, now, KeptOn(Hex(key), pieces));
        HideHair(d.hidden, d.made, Hex(key));
        if (Hex(key) == kTomorrowSuit) tomorrowsuit::Tick(d.made, body, now);
        if (scene != d.scene && game::SetEntityHidden(d.made, scene)) d.scene = scene;
        if (!d.told && !scene && now - d.made_ms > 2000) {
            d.told = true;
            const auto pieces = PiecesOf(d.made);
            const auto on = std::count_if(pieces.begin(), pieces.end(), [](const char* c) { return Rd<std::uint8_t>(c, 0x2D) && !Rd<std::uint8_t>(c, 0x2E); });
            const bool ok = on && game::EntityVisible(d.made) && !game::EntityHiddenOverride(d.made);
            LOG("[cast] body %d: the character %s: %lld of %zu piece(s) on, visible %d, hidden %d, %.1f s after a load", slot, ok ? "shows" : "does NOT show",
                static_cast<long long>(on), pieces.size(), game::EntityVisible(d.made), game::EntityHiddenOverride(d.made), (now - s_load_ms) / 1000.0);
        }
    }
    DressFigure(state, now);
    DressStrap(g_strap, local_entity, g_worn && game::IsKindOf(g_worn, ".?AVEntity@@") ? g_worn : nullptr, local_entity, now);
    for (int slot = 1; slot < bodies::kSlots; ++slot) DressStrap(g_dressed[slot].strap, g_dressed[slot].body, g_dressed[slot].made, local_entity, now);
    DressStrap(g_figure.strap, g_figure.body, g_figure.made, local_entity, now);
    static bool s_room = false;  // log only: whether you and Sam are both drawn in there
    static ULONGLONG s_room_ms = 0;
    if (room != s_room) s_room = room, s_room_ms = room ? now : 0;
    if (s_room_ms && !state.loading && !state.cutscene && now - s_room_ms > 3000 && g_worn && game::IsKindOf(g_worn, ".?AVEntity@@")) {
        s_room_ms = 0;
        const bool ok = game::EntityHiddenOverride(local_entity) && game::EntityVisible(g_worn);
        LOG("[cast] private room: %s, the character %s, Sam %s", ok ? "OK" : "FAILED", game::EntityVisible(g_worn) ? "visible" : "NOT visible",
            game::EntityHiddenOverride(local_entity) ? "hidden" : "NOT hidden");
    }
    // The partner bodies now have this frame's transforms. Their skins are
    // placed above, before sampling any joints or forcing a model update.
    FollowYourPose(local_entity, now);
}

}  // namespace ds2coop::castload
