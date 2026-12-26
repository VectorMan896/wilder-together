#include "mod/worldlog.hpp"

#include <windows.h>

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <map>
#include <vector>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::worldlog {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// ---- [feed]: the info log ring's add (ring, String* text, ...): 10 arguments, the text is copied by the game ----
using AddFn = std::uint64_t(__fastcall*)(void*, void**, std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                         std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
AddFn g_add = nullptr;
std::atomic<int> g_feed_lines{0};
thread_local int t_own = 0;

// The game states our own lines may show in (an entry's +0x20; docs/re/info-log-feed.md). ShowInfoLogDirect passes none, so
// they waited until the state ended. Not in cutscenes (14) or at game over (2).
constexpr std::uint32_t kOwnStates = 1u << 3 | 1u << 4 | 1u << 6 | 1u << 7 | 1u << 11 | 1u << 12 | 1u << 15 | 1u << 17;
                                     // knot space, faint, beach, reliving Lou, private room (2), boss catcher, adrenaline

std::uint64_t __fastcall AddDetour(void* ring, void** text, std::uint64_t a3, std::uint64_t a4, std::uint64_t a5,
                                   std::uint64_t a6, std::uint64_t a7, std::uint64_t a8, std::uint64_t a9,
                                   std::uint64_t a10) {
    std::uint32_t own_states = kOwnStates;  // read before the game's function returns
    if (t_own) {
        a10 = reinterpret_cast<std::uint64_t>(&own_states);
        int waiting = 0;  // or on the screen: in use (bit 0) and not done (bit 2)
        for (std::size_t i = 0; i < 100; ++i) waiting += (Rd<std::uint32_t>(ring, i * 0x28 + 0x1C) & 5) == 1;
        LOG("[feed] our line goes in: game states %05X, of them hiding the feed %05X, %d line(s) before it",
            Rd<std::uint32_t>(ring, 0xFB0), Rd<std::uint32_t>(ring, 0xFB4), waiting);
    }
    if (g_feed_lines.load(std::memory_order_relaxed) < 600) {
        char s[200] = {};
        const char* chars = text ? Rd<const char*>(text, 0) : nullptr;
        if (chars) game::ReadMemory(chars, s, sizeof(s) - 1);
        for (char& c : s)
            if (c == '\n' || c == '\r') c = ' ';
        if (s[0] && g_feed_lines.fetch_add(1) < 600)
            LOG("[feed] %s\"%s\" (type %llu)", t_own ? "(ours) " : "", s, static_cast<unsigned long long>(a6 & 0xFF));
    }
    return g_add(ring, text, a3, a4, a5, a6, a7, a8, a9, a10);
}

// ---- [marker]: manager +0x20 marker pointers (total +0x7520), per category count +0x7524 / start +0x759C ----
constexpr int kCategories = 30;
int g_counts[kCategories];
bool g_counts_read = false;
std::vector<void*> g_known[kCategories];
int g_marker_lines = 0;
unsigned long long g_marker_ms = 0;

// The first three doubles in the marker that look like a world position (finite, within 50 km, not all near 0).
bool MarkerPos(const void* m, double* out, int* at) {
    double d[40] = {};
    if (!game::ReadMemory(m, d, sizeof(d))) return false;
    for (int i = 0; i + 2 < 40; ++i) {
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k) ok = std::isfinite(d[i + k]) && std::fabs(d[i + k]) < 50000;
        if (ok && std::fabs(d[i]) + std::fabs(d[i + 1]) + std::fabs(d[i + 2]) > 1.0) {
            std::memcpy(out, d + i, 24);
            *at = i * 8;
            return true;
        }
    }
    return false;
}

// Player map markers (X on the map) are DSUserMarker: a pool of 100, 0x70 bytes each, made once by 0xC2A960 and put
// in the manager's list with category byte +0x28 = 3. The count never changes; a marker is placed by filling a slot.
// So every slot of that class is kept and any change in its bytes is logged (layout not read yet).
constexpr std::size_t kUserSize = 0x70;
std::map<void*, std::array<std::uint8_t, kUserSize>> g_user;
bool g_user_found = false;
int g_user_lines = 0;

void UserLine(const char* what, int idx, const void* m, const std::uint8_t* b, const std::uint8_t* was) {
    char hex[kUserSize * 3 + 1] = {};
    for (std::size_t i = 0; i < kUserSize; ++i) std::snprintf(hex + 3 * i, 4, "%02X ", b[i]);
    char diff[200] = {};
    int n = 0;
    for (std::size_t i = 0; was && i < kUserSize && n < 180; i += 4)
        if (std::memcmp(b + i, was + i, 4) != 0) {
            float f;
            std::memcpy(&f, b + i, 4);
            n += std::snprintf(diff + n, sizeof(diff) - n, " +%02zX=%g", i, f);
        }
    LOG("[marker] user marker %d %s %p:%s%s | %s", idx, what, m, was ? " changed (as float)" : "", diff, hex);
}

void TickUserMarkers(char* mgr, std::int32_t total) {
    if (g_user_lines >= 600) return;
    if (!g_user_found) {
        std::vector<void*> all(static_cast<std::size_t>(total));
        if (total <= 0 || !game::ReadMemory(mgr + 0x20, all.data(), all.size() * 8)) return;
        for (void* m : all) {
            const char* cls = m ? game::ClassName(m) : nullptr;
            if (cls && std::strcmp(cls, ".?AVDSUserMarker@@") == 0) g_user[m] = {};
        }
        g_user_found = true;
        int idx = 0;
        for (auto& [m, b] : g_user) {
            game::ReadMemory(m, b.data(), kUserSize);
            if (idx < 3 && g_user_lines++ < 600) UserLine("first read", idx, m, b.data(), nullptr);
            ++idx;
        }
        LOG("[marker] watching %zu player map marker slots (DSUserMarker); each change is logged", g_user.size());
        return;
    }
    // A load can remake the pool: look again when the first slot is no longer a DSUserMarker.
    const char* first = g_user.empty() ? nullptr : game::ClassName(g_user.begin()->first);
    if (!first || std::strcmp(first, ".?AVDSUserMarker@@") != 0) {
        g_user.clear();
        g_user_found = false;
        return;
    }
    int idx = 0;
    for (auto& [m, b] : g_user) {
        const int i = idx++;
        std::array<std::uint8_t, kUserSize> now{};
        // +0x44 is a 10 s countdown on reached markers that changes every frame (test 2026-12-12): not a change.
        if (!game::ReadMemory(m, now.data(), kUserSize)) continue;
        if (std::memcmp(now.data(), b.data(), 0x44) != 0 ||
            std::memcmp(now.data() + 0x48, b.data() + 0x48, kUserSize - 0x48) != 0) {
            if (g_user_lines++ < 600) UserLine("", i, m, now.data(), b.data());
            b = now;
        }
    }
}

void TickMarkers(unsigned long long now) {
    if (now - g_marker_ms < 2000 || g_marker_lines >= 500) return;
    g_marker_ms = now;
    char* mgr = nullptr;
    if (!game::Get().marker_manager || !game::ReadMemory(game::Get().marker_manager, &mgr, 8) || !mgr) return;
    const auto total = Rd<std::int32_t>(mgr, 0x7520);
    if (total < 0 || total > 0x10000) return;
    for (int c = 0; c < kCategories; ++c) {
        const auto count = Rd<std::int32_t>(mgr, 0x7524 + 4 * std::size_t(c));
        const auto start = Rd<std::int32_t>(mgr, 0x759C + 4 * std::size_t(c));
        std::vector<void*> now_list;
        if (count > 0 && count < 4096 && start >= 0 && start + count <= total) {
            now_list.resize(std::size_t(count));
            game::ReadMemory(mgr + 0x20 + std::size_t(start) * 8, now_list.data(), now_list.size() * 8);
        }
        if (g_counts_read && count != g_counts[c] && g_marker_lines++ < 500)
            LOG("[marker] category %d: %d -> %d markers", c, g_counts[c], count);
        if (g_counts_read) {
            for (void* m : now_list) {
                bool seen = false;
                for (void* k : g_known[c]) seen |= k == m;
                if (seen || !m || g_marker_lines >= 500) continue;
                ++g_marker_lines;
                double p[3];
                int at = -1;
                const bool pos = MarkerPos(m, p, &at);
                char where[96] = "no position found";
                if (pos) std::snprintf(where, sizeof(where), "at %.1f %.1f %.1f (+0x%X)", p[0], p[1], p[2], at);
                LOG("[marker]   new in category %d: %s %p, %s", c, game::ClassName(m) ? game::ClassName(m) : "?", m, where);
            }
        }
        g_counts[c] = count;
        g_known[c] = std::move(now_list);
    }
    TickUserMarkers(mgr, total);
    if (!g_counts_read) {
        g_counts_read = true;
        char b[400];
        int n = 0;
        for (int c = 0; c < kCategories && n < 380; ++c) n += std::snprintf(b + n, sizeof(b) - n, " %d:%d", c, g_counts[c]);
        LOG("[marker] watch on: markers by category (category:count):%s", b);
    }
}

// ---- [wear]: live baggage records near you (floor.cpp's layout) ----
constexpr std::size_t kLiveCount = 0x60, kLiveList = 0x68, kId = 0x18, kItem = 0x38, kItemName = 0x44, kPos = 0x40,
                      kState = 0x83, kCase = 0x84, kContents = 0x88, kAmount = 0x8C, kSlot = 0x98;
struct Wear {
    float c = 0, k = 0, a = 0;  // last logged case / contents / amount
    unsigned long long seen = 0;
};
std::map<std::uint64_t, Wear> g_wear;
int g_wear_lines = 0;
unsigned long long g_wear_ms = 0;

// A change worth a line: any rise (a repair), or a fall of 1% of the value (at least 1) since the last line.
// The 2026-12-12 test spent all 600 lines in 3 minutes on carried cargo wearing 0.2 a second.
bool Moved(float was, float now) {
    if (now > was + 0.01f) return true;
    return was - now >= std::max(1.0f, std::fabs(was) * 0.01f);
}

void TickWear(void* me, unsigned long long now) {
    if (now - g_wear_ms < 500 || g_wear_lines >= 600) return;
    g_wear_ms = now;
    void* mgr = nullptr;
    if (!game::Get().baggage_manager || !game::ReadMemory(game::Get().baggage_manager, &mgr, 8) || !mgr) return;
    game::WorldTransform t{};
    if (!game::GetWorldTransform(me, &t)) return;
    const auto n = Rd<std::int32_t>(mgr, kLiveCount);
    void* const* list = Rd<void* const*>(mgr, kLiveList);
    if (!list || n <= 0 || n > 0x10000) return;
    std::vector<void*> recs(static_cast<std::size_t>(n));
    if (!game::ReadMemory(list, recs.data(), recs.size() * 8)) return;
    for (void* b : recs) {
        if (!b) continue;
        double p[3] = {};  // doubles (posts.cpp reads the same field into double[3])
        game::ReadMemory(static_cast<char*>(b) + kPos, p, sizeof(p));
        const double dx = p[0] - t.pos[0], dy = p[1] - t.pos[1], dz = p[2] - t.pos[2];
        if (dx * dx + dy * dy + dz * dz > 60.0 * 60.0) continue;
        const auto id = Rd<std::uint64_t>(b, kId);
        const float c = Rd<float>(b, kCase), k = Rd<float>(b, kContents), a = Rd<float>(b, kAmount);
        auto [it, fresh] = g_wear.try_emplace(id, Wear{c, k, a, now});
        Wear& w = it->second;
        w.seen = now;
        if (fresh || !(Moved(w.c, c) || Moved(w.k, k) || Moved(w.a, a))) continue;
        const void* node = Rd<void*>(Rd<void*>(b, kSlot), 8);
        if (g_wear_lines++ < 600)
            LOG("[wear] piece %016llX (name %08X, state %u, carrier %u): case %.3f -> %.3f, contents %.3f -> %.3f, "
                "amount %.3f -> %.3f, at %.1f %.1f %.1f", static_cast<unsigned long long>(id),
                Rd<std::uint32_t>(Rd<void*>(b, kItem), kItemName), Rd<std::uint8_t>(b, kState),
                node ? Rd<std::uint8_t>(node, 0x10) : 0xFFu, w.c, c, w.k, k, w.a, a, p[0], p[1], p[2]);
        w.c = c, w.k = k, w.a = a;
    }
    std::erase_if(g_wear, [&](const auto& e) { return now - e.second.seen > 60000; });
}

}  // namespace

OwnLine::OwnLine() { ++t_own; }
OwnLine::~OwnLine() { --t_own; }

void Install() {
    void* add = game::Get().info_log_add;
    const bool ok = add && hooks::Create("info_log_add", reinterpret_cast<AddFn>(add), &AddDetour, &g_add);
    LOG("[feed] watch on the game's own feed lines %s", ok ? "made" : "NOT made (address missing or hook failed)");
}

void Tick(void* me, unsigned long long now) {
    if (!me || game::ReadGameState().loading) return;
    TickMarkers(now);
    TickWear(me, now);
}

}  // namespace ds2coop::worldlog
