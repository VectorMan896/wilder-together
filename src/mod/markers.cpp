// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: players on the map as icons and their routes (native/mod/features/map.cpp). Details: THIRD-PARTY-NOTICES.txt.
// Adapted from Stranded Together 2 v0.3.0 (native/mod/features/map.cpp), Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0: see
// THIRD-PARTY-NOTICES.txt. From there: icons without a marker behind them, where the picture and the title of one are answered, and the
// free line slots for routes. Changed 2026-12-27: our session, marker message, address search and log; one continent only.
#include "mod/markers.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/map_rules.hpp"
#include "mod/puppet.hpp"
#include "mod/session.hpp"
#include "net/markers.hpp"

namespace ds2coop::markers {
namespace {
using namespace map_rules;

template <class T>
T& At(void* p, std::size_t offset) { return *reinterpret_cast<T*>(static_cast<char*>(p) + offset); }

using CollectFn = void(__fastcall*)(char* widget);
using AddFn = bool(__fastcall*)(char* widget, std::uint16_t icon, const float* pos, void* marker, std::uint64_t zero, std::uint64_t id,
                                std::uint8_t kind, std::uint8_t priority, std::uint16_t as);
using TitleFn = void(__fastcall*)(char* info, void** title, void** second, void** a, void** b, std::uint8_t c);
struct alignas(16) Piece { float from[4], to[4], look[4]; };
struct Pieces { std::int32_t count, capacity; const Piece* data; };
using LinesFn = void(__fastcall*)(char* lines, float dt);
using DrawFn = void(__fastcall*)(char* lines, std::int32_t slot, const Pieces* pieces);
CollectFn g_collect = nullptr;
TitleFn g_title = nullptr;
LinesFn g_lines_update = nullptr;
DrawFn g_line_draw = nullptr;
void* g_find = nullptr;  // Gate reads it

constexpr std::uint16_t kPorterIcon = 0xF9, kMarkerIcon = 0x110;  // a person; the player's own marker
constexpr std::uint16_t kSelfIcon = 1;    // "as": the size of your own icon, which the zoom does not take away
constexpr std::uint8_t kAlways = 9;       // from this priority on the map's filters and zoom do not count
constexpr std::int32_t kLineSlots = 96;
constexpr std::size_t kPoolPtr = 0x7620, kHiddenKinds = 0x763C, kOwnKind = 3;

// Made by the game's thread, read by the HUD's jobs.
struct Icon { std::uint64_t id; float pos[4]; void* title; };
struct Shown {
    std::vector<Icon> map, hud;
    std::vector<std::vector<Piece>> lines;
};
struct Picture {
    std::uint16_t here = net::kAreaUnknown;
    std::vector<Icon> players;
    std::shared_ptr<const Shown> shown;
};
std::mutex g_mutex;
std::shared_ptr<const Picture> g_picture;
std::atomic<unsigned long long> g_beat{0};
std::shared_ptr<const Picture> Now() {
    if (GetTickCount64() - g_beat >= 2000) return nullptr;  // the game's thread is loading or gone: its last picture must not stay
    std::lock_guard lock(g_mutex);
    return g_picture;
}

struct Part {
    const char* name;
    std::atomic<bool> on{false};
};
Part g_icons{"players and markers"}, g_lines{"routes"};
template <class F>
bool Guarded(F&& f) {
    __try {
        f();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
template <class F>
void Run(Part& part, const char* what, F&& f) {
    if (Guarded(f) || !part.on.exchange(false)) return;
    LOG("[markers] FAULT in %s: the others' %s are off for this game run", what, part.name);
    feed::Post("Co-op: the others' %s on the map are off (a fault)", part.name);
}

// What the last collecting did, for the log.
struct Did { std::atomic<unsigned> players{0}, pins{0}, refused{0}, mode{0}, times{0}; } g_on_map, g_in_hud;
std::atomic<unsigned> g_routes{0}, g_first_slot{0}, g_titles{0}, g_pictures{0};

char* Manager() {
    char* m = nullptr;
    return game::ReadMemory(game::Get().marker_manager, &m, 8) ? m : nullptr;
}
bool UiMode(std::uint8_t bit) { return reinterpret_cast<bool(__fastcall*)(std::uint8_t)>(game::Get().ui_mode_has)(bit); }
// When the game leaves out your own markers, theirs go as well.
bool Hidden() {
    char* state = *static_cast<char**>(game::Get().game_state_global);
    char* m = Manager();
    return !state || !m || (At<std::uint32_t>(state, 0x168) & 0x100020) || UiMode(0x16) || (At<std::uint8_t>(m, kHiddenKinds + kOwnKind) & 1);
}
void Add(char* widget, const std::vector<Icon>& icons, std::uint16_t type, std::uint8_t priority, std::uint16_t as, unsigned* added, unsigned* refused) {
    for (const Icon& i : icons) {
        alignas(16) float pos[4];
        std::memcpy(pos, i.pos, sizeof(pos));
        ++*(reinterpret_cast<AddFn>(game::Get().map_icon_add)(widget, type, pos, nullptr, 0, i.id, 0, priority, as) ? added : refused);
    }
}

// The game collects all icons anew every time, for the HUD and for the map (HUD jobs).
void __fastcall CollectDetour(char* widget) {
    g_collect(widget);
    if (!g_icons.on) return;
    const auto p = Now();
    if (!p) return;
    Run(g_icons, "the map's icons", [&] {
        const std::uint32_t bits = At<std::uint32_t>(widget, 0x10);
        const std::uint8_t chosen = bits >> 9 & 1 ? 10 : 0;  // as your own have it: in some views the cursor passes the others by
        const bool map = bits >> 7 & 1;
        unsigned players = 0, pins = 0, refused = 0;
        std::uint8_t mode = 0;
        if (map) {
            char* data = At<char*>(widget, 8);
            char* region = At<char*>(data, 0x448);
            mode = At<std::uint8_t>(data, 0x20);
            if ((region ? At<std::uint16_t>(region, 0x20) : p->here) != p->here || !ModeHasIcons(mode, At<std::uint32_t>(data, 0x30))) return;
            if (!(bits >> 10 & 1))  // that bit: a view without yourself
                Add(widget, p->players, kPorterIcon, std::max(chosen, kAlways), kSelfIcon, &players, &refused);
            if (p->shown && !Hidden()) Add(widget, p->shown->map, kMarkerIcon, chosen, 0, &pins, &refused);
        } else if (p->shown && !Hidden() && !UiMode(0x2C)) {
            Add(widget, p->shown->hud, kMarkerIcon, chosen, 0, &pins, &refused);
        }
        Did& d = map ? g_on_map : g_in_hud;
        d.players = players, d.pins = pins, d.refused = refused, d.mode = mode, ++d.times;
    });
}

// The one place all titles come from: map card, compass, HUD.
void __fastcall TitleDetour(char* info, void** title, void** second, void** a, void** b, std::uint8_t c) {
    const auto icon = At<std::uint16_t>(info, 4);
    const auto id = At<std::uint64_t>(info, 8);
    g_title(info, title, second, a, b, c);
    if (!g_icons.on || !((icon == kPorterIcon && IsPlayer(id)) || (icon == kMarkerIcon && IsPin(id)))) return;
    const auto p = Now();
    if (!p) return;
    void* text = nullptr;
    const auto find = [&](const std::vector<Icon>& list) {
        for (const Icon& i : list)
            if (i.id == id) text = i.title;
    };
    find(p->players);
    if (p->shown) find(p->shown->map), find(p->shown->hud);
    if (!text) return;
    Run(g_icons, "an icon's title", [&] {
        reinterpret_cast<void*(__fastcall*)(void**, void* const*)>(game::Get().string_assign)(title, &text);
        ++g_titles;
    });
}

// The game asks for a marker's set, point and number to choose the picture of its icon. Only for ids of ours: see Gate.
const std::uint8_t* __fastcall Answer(void*, std::uint8_t, std::uint64_t id) {
    static const auto stand_ins = [] {
        std::array<std::array<std::uint8_t, kSlotSize>, kPictures> p{};
        for (unsigned i = 0; i < kPictures; ++i) {
            p[i][0x60] = static_cast<std::uint8_t>(i / (kLastNumber + 1));
            p[i][0x61] = 1;  // with 0 the number of points in your own set would count
            p[i][0x62] = static_cast<std::uint8_t>(i % (kLastNumber + 1));
        }
        return p;
    }();
    ++g_pictures;
    return stand_ins[PictureOf(id)].data();
}
bool HookFind(void* target) {
    const auto code = Gate(&g_find, reinterpret_cast<const void*>(&Answer));
    void* at = VirtualAlloc(nullptr, code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!at) return false;
    std::memcpy(at, code.data(), code.size());
    DWORD before;
    return VirtualProtect(at, code.size(), PAGE_EXECUTE_READ, &before) && FlushInstructionCache(GetCurrentProcess(), at, code.size()) &&
           hooks::CreateRaw("marker_find", target, at, &g_find);
}

// One slot takes a whole route. The game hides all slots behind its own last one, and a line that is drawn shows its slot again.
thread_local std::int32_t t_free = -1;  // the first slot the update that is running has not used; -1: none runs
void __fastcall DrawDetour(char* lines, std::int32_t slot, const Pieces* pieces) {
    if (t_free >= 0) t_free = std::max(t_free, slot + 1);
    g_line_draw(lines, slot, pieces);
}
void __fastcall LinesDetour(char* lines, float dt) {
    t_free = 0;
    g_lines_update(lines, dt);
    std::int32_t slot = std::exchange(t_free, -1);
    if (!g_lines.on) return;
    const auto p = Now();
    if (!p || !p->shown || p->shown->lines.empty()) return;
    Run(g_lines, "the map's routes", [&] {
        char* data = reinterpret_cast<char*(__fastcall*)()>(game::Get().map_data_get)();
        if (!data) return;
        const auto mode = At<std::uint8_t>(data, 0x20);
        const auto flags = At<std::uint32_t>(data, 0x24);
        if (!(flags & 8) || !ModeHasIcons(mode, At<std::uint32_t>(data, 0x30))) return;
        if (At<std::uint16_t>(data, mode == 4 && flags & 0x10 ? 0x4B2 : 0x462) != p->here || Hidden()) return;
        g_first_slot = static_cast<unsigned>(slot);
        unsigned drawn = 0;
        for (const auto& pieces : p->shown->lines) {
            if (slot >= kLineSlots) break;
            const Pieces all{static_cast<std::int32_t>(pieces.size()), static_cast<std::int32_t>(pieces.size()), pieces.data()};
            g_line_draw(lines, slot++, &all);
            ++drawn;
        }
        g_routes = drawn;
    });
}

// ---- the game's thread
Place g_places[session::kMaxPlayers];
std::vector<MarkerPoint> g_theirs[session::kMaxPlayers], g_own;
bool g_there[session::kMaxPlayers] = {};
std::shared_ptr<const Shown> g_shown;
bool g_changed = false, g_was_in = false;
unsigned long long g_next = 0, g_next_log = 0;
int g_log_lines = 0;
bool MayLog() { return g_log_lines < 300 && ++g_log_lines; }

// The game's strings are counted, and the map may hold one for long: each text is made once and stays.
void* TitleOf(const std::string& text) {
    if (!g_icons.on) return nullptr;
    static std::map<std::string, void*> made;
    void*& s = made[text];
    if (!s)
        Run(g_icons, "making a title", [&] {
            reinterpret_cast<void*(__fastcall*)(void**, const char*, int)>(game::Get().string_from_chars)(&s, text.c_str(), static_cast<int>(text.size()));
        });
    return s;
}

bool ReadOwn(std::uint16_t here) {
    static std::uint8_t pool[kSlots * kSlotSize];
    char *m = Manager(), *at = nullptr;
    if (!m || !game::ReadMemory(m + kPoolPtr, &at, 8) || !at) return false;
    const char* cls = game::ClassName(at);
    if (!cls || std::strcmp(cls, ".?AVDSUserMarker@@") != 0 || !game::ReadMemory(at, pool, sizeof(pool))) return false;
    auto own = Own(pool, here);
    if (own != g_own) {
        g_changed = true;
        if (own.size() != g_own.size() && MayLog())
            LOG("[markers] your map markers here: %zu point(s)%s", own.size(), own.size() > net::kMarkersMax ? " (only 40 are sent)" : "");
        g_own = std::move(own);
    }
    return true;
}

void Send(std::vector<MarkerPoint> points) {
    net::Markers m;
    m.points = std::move(points);
    if (session::MyPlayer() >= 0) session::PublishLocalMarkers(m);
}

// Told in the feed once per spot and game run.
void Announce(int player, const std::vector<MarkerPoint>& points) {
    static std::vector<std::array<float, 3>> told;
    for (const auto& set : Sets(points)) {
        if (set.empty()) continue;
        const std::array<float, 3> key{static_cast<float>(player), set.back().pos[0], set.back().pos[1]};
        if (std::find(told.begin(), told.end(), key) != told.end() || told.size() >= 256) continue;
        told.push_back(key);
        feed::Post("%s placed a map marker", session::DisplayName(player).c_str());
    }
}

void Choose(const double me[3]) {
    std::vector<Theirs> all;
    std::string names[session::kMaxPlayers];
    for (int i = 0; i < session::kMaxPlayers; ++i)
        if (g_there[i] && !g_theirs[i].empty()) all.push_back({i, g_theirs[i]}), names[i] = session::DisplayName(i);
    const auto icons = [&](const std::vector<Pin>& pins) {
        std::vector<Icon> out;
        for (const Pin& p : pins) {
            void* title = TitleOf(Title(names[p.player], p.at.set, p.number));
            if (title) out.push_back({p.id(), {p.at.pos[0], p.at.pos[1], p.at.pos[2], p.at.pos[2]}, title});
        }
        return out;
    };
    auto shown = std::make_shared<Shown>();
    const Choice c = map_rules::Choose(all, g_own);
    shown->map = icons(c.pins);
    shown->hud = icons(ForHud(map_rules::Choose(all, g_own, ~std::size_t{0}).pins, me));
    for (const auto& line : c.lines) {
        auto& pieces = shown->lines.emplace_back();
        for (std::size_t i = 0; i + 1 < line.size(); ++i) {
            const float *a = line[i].pos, *b = line[i + 1].pos;
            pieces.push_back({{a[0], a[1], a[2], a[2]}, {b[0], b[1], b[2], b[2]}, {1, 1, 1, 1}});
        }
    }
    static std::array<std::size_t, 4> last{};
    const std::array<std::size_t, 4> now{all.size(), shown->map.size(), shown->hud.size(), shown->lines.size()};
    if (now != last && MayLog())
        LOG("[markers] of the others now: markers of %zu player(s), %zu icon(s) for the map, %zu for the HUD, %zu route(s)", now[0], now[1], now[2], now[3]);
    last = now;
    g_shown = std::move(shown);
}

// Every 2 s, what the game's own collecting took since; a line when it is another result.
void LogDid(unsigned long long now) {
    if (now < g_next_log) return;
    g_next_log = now + 2000;
    static std::array<unsigned, 5> map_was{};
    static std::array<unsigned, 2> hud_was{};
    if (g_on_map.times.exchange(0)) {
        const std::array<unsigned, 5> is{g_on_map.players, g_on_map.pins, g_on_map.refused, g_routes.exchange(0), g_on_map.mode};
        if (is != map_was && MayLog())
            LOG("[markers] on the map: %u player(s) and %u marker(s) added, %u refused, %u route(s) drawn from slot %u (map mode %u); so far %u title(s), %u picture(s)",
                is[0], is[1], is[2], is[3], g_first_slot.load(), is[4], g_titles.load(), g_pictures.load());
        map_was = is;
    }
    if (g_in_hud.times.exchange(0)) {
        const std::array<unsigned, 2> is{g_in_hud.pins, g_in_hud.refused};
        if (is != hud_was && MayLog()) LOG("[markers] in the HUD: %u marker(s) added, %u refused", is[0], is[1]);
        hud_was = is;
    }
}

}  // namespace

void Install() {
    const auto& a = game::Get();
    const bool common = a.marker_manager && a.game_state_global && a.ui_mode_has;
    if (common && a.map_icons_collect && a.map_icon_add && a.map_icon_title && a.marker_find && a.string_from_chars && a.string_assign)
        g_icons.on = HookFind(a.marker_find) && hooks::Create("map_icon_title", a.map_icon_title, &TitleDetour, &g_title) &&
                     hooks::Create("map_icons_collect", a.map_icons_collect, &CollectDetour, &g_collect);
    // First what counts the game's slots: without it ours would overwrite them.
    if (common && a.map_data_get && a.map_line_draw && a.map_lines_update)
        g_lines.on = hooks::Create("map_line_draw", a.map_line_draw, &DrawDetour, &g_line_draw) &&
                     hooks::Create("map_lines_update", a.map_lines_update, &LinesDetour, &g_lines_update);
    for (const Part* p : {&g_icons, &g_lines}) LOG("[markers] the others' %s on the map: %s", p->name, p->on ? "on" : "OFF (an address or a hook is missing)");
}

void Tick(unsigned long long now, bool in_world) {
    const int me = session::MyPlayer();
    if (!in_world || me < 0) {  // a load: the others take yours away until you are back
        if (std::exchange(g_was_in, false)) {
            Send({});
            g_own.clear();
            g_shown = nullptr;
            for (int i = 0; i < session::kMaxPlayers; ++i) g_places[i] = {}, g_there[i] = false, g_theirs[i].clear();
            std::lock_guard lock(g_mutex);
            g_picture = nullptr;
        }
        return;
    }
    if (!std::exchange(g_was_in, true)) g_next = 0;
    auto p = std::make_shared<Picture>();
    p->here = game::CurrentArea();
    for (int i = 0; i < session::kMaxPlayers; ++i) {
        if (i == me) continue;
        const auto peer = session::ReadParty(i);
        const bool connected = session::PlayerConnected(i);
        const bool there = connected && peer.pose_ms && now < peer.pose_ms + 5000 && (peer.pose.flags & net::Pose::kHasEntity);
        if (std::exchange(g_there[i], there) != there) {
            g_changed = true;
            if (MayLog()) LOG("[markers] %s is %s your map", session::DisplayName(i).c_str(), there ? "on" : "off");
        }
        if (net::Markers m; session::TakePartnerMarkers(i, &m) && m.points != g_theirs[i]) g_theirs[i] = std::move(m.points), g_changed = true;
        if (!connected && !g_theirs[i].empty()) g_theirs[i].clear(), g_changed = true;
        if (!there) {
            g_places[i] = {};
            continue;
        }
        See(g_places[i], peer.pose, puppet::InRoom(bodies::SlotOfPlayer(i + 1, me + 1)));
        if (!g_places[i].known || !g_icons.on) continue;
        const double* at = g_places[i].pos;
        const float x = static_cast<float>(at[0]), y = static_cast<float>(at[1]), z = static_cast<float>(at[2]);
        if (void* title = TitleOf(session::DisplayName(i))) p->players.push_back({PlayerId(i), {x, y, z, z}, title});
    }
    if (now >= g_next) {
        g_next = now + 500;
        if (ReadOwn(p->here)) Send(g_own);
    }
    static unsigned long long s_chosen = 0;
    if (g_changed || now - s_chosen >= 500) {  // the nearest ones change as you walk, a name can come late
        if (g_changed)
            for (int i = 0; i < session::kMaxPlayers; ++i)
                if (g_there[i]) Announce(i, g_theirs[i]);
        g_changed = false, s_chosen = now;
        game::WorldTransform at{};
        game::GetWorldTransform(game::LocalPlayerEntity(), &at);
        Choose(at.pos);
    }
    p->shown = g_shown;
    std::shared_ptr<const Picture> old = std::move(p);  // the last reader frees it, outside the lock
    {
        std::lock_guard lock(g_mutex);
        g_picture.swap(old);
    }
    g_beat = GetTickCount64();
    LogDid(now);
}

}  // namespace ds2coop::markers
