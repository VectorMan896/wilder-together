#include "mod/powerfx.hpp"
#include "mod/powervisual.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/castload.hpp"
#include "mod/fxprobe.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::abilities::fx {
namespace {
constexpr int kLimit = 1024;
template<class T> T Read(const void* p, std::size_t offset) {
    T result{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + offset, &result, sizeof(result));
    return result;
}

using native::List;
using native::Collection;

// Which of a slot's effects: a jump's two ends show at once; the last one is the overlay's try-out (slot 0).
enum Bank { first, landing, trial, kBanks };
struct Channel {
    std::array<List, kLimit> lists{};
    void* active{};
    int index{};
    Time until{};
    std::uint8_t step{};
    game::WorldTransform pin{};  // where the effect stands in the world, whatever its owner does
    Time follow_at{}, again_at{};  // from then on the pin goes along with the body; an effect that ended starts again
    int again{};
};
Channel channels[bodies::kSlots][kBanks];
bool disabled{};

std::mutex g_try_lock;
std::vector<std::string> g_names;  // your costume's and Sam's effects, for the overlay
std::atomic<int> g_try{0}, g_tried{0};

struct Match {
    void* resource{};
    int index{}, count{};
    const char* name{};
    const char* source{};
    int rank{6};
};

void Search(Match& best, Visual visual, void* actor, const char* source) {
    if (!best.rank || !actor || !game::IsKindOf(actor, ".?AVEntity@@")) return;
    auto* resource = Read<void*>(Read<void*>(actor, 0xD8), 0xB0);
    auto* entries = Read<void*>(resource, 0x18);
    const int count = Read<int>(entries, 0);
    auto* list = Read<void*>(entries, 8);
    if (!list || count <= 0 || count > kLimit) return;
    for (int i = 0; i < count && best.rank; ++i) {
        auto* item = Read<void*>(list, i * sizeof(void*));
        auto* text = Read<void*>(item, 0x20);
        if (!text) continue;
        for (int n = 0; n < best.rank && visual.names[n]; ++n) {
            const auto* name = visual.names[n];
            char label[48]{};
            const auto size = std::strlen(name) + 1;
            if (size > sizeof(label) || !game::ReadMemory(text, label, size) || std::memcmp(label, name, size)) continue;
            if (game::IsClass(item, "ArtPartsEffectResource") || game::IsClass(item, "ArtPartsEffectGroupResource"))
                best = {resource, i, count, name, source, n};
            break;
        }
    }
}

// These two entry points consume just the collection fields above. They
// dispatch the original resource (including groups) on the visible target.
bool Invoke(Collection* view, int index, bool play) {
    const auto& a = game::Get();
    __try {
        if (play) return reinterpret_cast<bool(__fastcall*)(Collection*, int, bool)>(a.effect_play_index)(view, index, true);
        reinterpret_cast<void(__fastcall*)(Collection*, int)>(a.effect_stop_index)(view, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        disabled = true;
        LOG("[power-vfx] native %s fault, disabled for this run", play ? "play" : "stop");
        return false;
    }
}

// Weak handles point at Component+0x20. An expired one becomes null. Do not
// pass a recycled actor or a component belonging to a different entity to Stop.
int Live(const List& list, void* target) {
    if (list.count < 0 || list.count > 128 || (list.count && !list.handles)) return -1;
    int live = 0;
    for (int i = 0; i < list.count; ++i) {
        const char* handle = nullptr;
        if (!game::ReadMemory(static_cast<const char*>(list.handles) + 32 * i, &handle, sizeof(handle))) return -1;
        if (!handle) continue;
        // Component owner is +0x48, relative to the weak target at +0x20.
        if (!target || Read<void*>(handle, 0x28) != target) return -1;
        ++live;
    }
    return live;
}

bool Stop(Channel& c, void* body, void* costume) {
    if (!c.active) return true;
    void* target = c.active == body || c.active == costume || c.active == fxprobe::Board() ? c.active : nullptr;
    if (target && !game::IsKindOf(target, ".?AVEntity@@")) target = nullptr;
    auto& list = c.lists[c.index];
    if (Live(list, target) < 0) return false; // wait for detached actor's weak refs to expire
    Collection view{target, nullptr, kLimit, kLimit, c.lists.data()};
    if (!Invoke(&view, c.index, false) || list.count) return false;
    c.active = nullptr;
    return true;
}

// The game's own world lock: with the byte at +0x194 set, an EffectComponent stands at the matrix at +0xF0 (three rows of
// axes, then the place) instead of its owner's place times its own offset at +0x70 (0x304120 in 1.10.89.0).
void Pin(const Channel& c) {
    const auto& list = c.lists[c.index];
    if (Live(list, c.active) <= 0) return;
    const float* r = c.pin.rot;
    for (int i = 0; i < list.count; ++i) {
        auto* handle = Read<char*>(list.handles, 32 * i);
        if (!handle) continue;
        char* component = handle - 0x20;
        if (!game::IsClass(component, "EffectComponent")) continue;
        const auto own = Read<std::array<float, 16>>(component, 0x70);
        std::array<float, 16> world{};
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 3; ++k) {
                const double v = double{own[row * 4]} * r[k] + double{own[row * 4 + 1]} * r[3 + k] + double{own[row * 4 + 2]} * r[6 + k];
                world[row * 4 + k] = static_cast<float>(row == 3 ? v + c.pin.pos[k] : v);
            }
        world[15] = 1;
        const std::uint8_t on = 1;
        if (game::WriteMemory(component + 0xF0, world.data(), sizeof(world))) game::WriteMemory(component + 0x194, &on, 1);
    }
}

void* Costume(int slot) { return slot ? castload::DressedEntity(slot) : castload::WornEntity(); }

bool Start(int slot, Channel& c, void* body, const Visual& visual, Time now) {
    void* costume = Costume(slot);
    auto* target = costume ? costume : body;
    const auto* side = slot ? "peer" : "local";
    if (!game::IsKindOf(target, ".?AVEntity@@")) return false;
    if (!Stop(c, body, costume)) {
        LOG("[power-vfx] slot %d previous effect still attached, skipping", slot);
        return false;
    }
    Match match;
    Search(match, visual, costume, "costume");
    Search(match, visual, body, "body");
    if (slot) Search(match, visual, game::LocalPlayerEntity(), "local Sam");
    void* board = fxprobe::Board();  // a coffin board nearby has tar effects of its own; they are played on it, elsewhere in the world
    const int before = match.rank;
    Search(match, visual, board, "coffin board");
    if (match.rank < before) target = board;
    if (!match.resource) {
        LOG("[power-vfx] %s step %u no resident effect", side, unsigned(c.step));
        return false;
    }
    Collection view{target, match.resource, match.count, kLimit, c.lists.data()};
    c.active = target;
    c.index = match.index;
    const bool started = Invoke(&view, match.index, true);
    if (disabled) return false;
    Pin(c);
    c.again_at = now + 1000;
    const auto& list = c.lists[match.index];
    if (c.again < 3)
        LOG("[power-vfx] %s step %u slot %d %s[%d] %s -> %s, started %d live %d/%d, pinned at %.1f %.1f %.1f%s", side, unsigned(c.step), slot,
            match.source, match.index, match.name, target == board ? "coffin board" : costume ? "costume" : "body", int(started), Live(list, target), list.count,
            c.pin.pos[0], c.pin.pos[1], c.pin.pos[2], c.again ? " (it had ended: again)" : "");
    return true;
}

void Begin(int slot, Bank bank, void* body, std::uint8_t step, const Visual& visual, const double pos[3], Time now) {
    auto& c = channels[slot][bank];
    void* costume = Costume(slot);
    if (!game::GetWorldTransform(costume ? costume : body, &c.pin)) return;
    std::copy_n(pos, 3, c.pin.pos);
    c.step = step, c.until = now + visual.duration, c.follow_at = 0, c.again = 0;
    Start(slot, c, body, visual, now);
}

void Update(int slot, Channel& c, void* body, Time now) {
    void* costume = Costume(slot);
    if (now >= c.until || (c.active != costume && c.active != body && c.active != fxprobe::Board())) {
        Stop(c, body, costume);
        return;
    }
    if (!c.follow_at || now < c.follow_at) return;
    game::WorldTransform t{};
    if (!body || !game::GetWorldTransform(body, &t)) return;
    c.pin = t;
    if (!Live(c.lists[c.index], c.active) && now >= c.again_at) {
        ++c.again;
        Start(slot, c, body, VisualFor(c.step), now);
    } else Pin(c);
}

// The names on your costume and on Sam, and the one asked for in the overlay at your feet for 4 s.
void TickTrial(void* local, Time now) {
    const int asked = g_try.exchange(0);
    if (!asked || !local) return;
    std::vector<std::string> names;
    for (void* actor : {Costume(0), local, fxprobe::Board()}) {
        auto* entries = Read<void*>(Read<void*>(Read<void*>(actor, 0xD8), 0xB0), 0x18);
        const int count = Read<int>(entries, 0);
        auto* list = Read<void*>(entries, 8);
        for (int i = 0; list && i < count && count <= kLimit; ++i) {
            char label[48]{};
            auto* text = Read<void*>(Read<void*>(list, i * sizeof(void*)), 0x20);
            if (!text || !game::ReadMemory(text, label, sizeof(label) - 1) || !label[0]) continue;
            if (std::find(names.begin(), names.end(), label) == names.end()) names.emplace_back(label);
        }
        if (actor) LOG("[power-vfx] try-out: up to number %zu %s", names.size(), actor == local ? "Sam's" : actor == Costume(0) ? "the character's own" : "the coffin board's");
    }
    static std::string s_name;  // the channel's visual points at it
    const int at = std::min<int>(asked, static_cast<int>(names.size()));
    if (at > 0) s_name = names[at - 1];
    {
        std::lock_guard<std::mutex> l(g_try_lock);
        g_names = std::move(names);
    }
    g_tried = at;
    game::WorldTransform t{};
    if (at <= 0 || !game::GetWorldTransform(local, &t)) return;
    LOG("[power-vfx] try-out %d: %s", at, s_name.c_str());
    Begin(0, trial, local, kSteps, Visual{{s_name.c_str()}, 4000}, t.pos, now);
}

bool Suspended() {
    const auto s = game::ReadGameState();
    return !s.known || s.loading || s.cutscene || game::PrivateRoom(s);
}
}  // namespace

void Transition(int slot, void* body, std::uint8_t step, const double pos[3], Time now) {
    const auto& a = game::Get();
    if (disabled || slot < 0 || slot >= bodies::kSlots || !body || Suspended()) return;
    if (!a.effect_play_index || !a.effect_stop_index || game::GameBuild() == game::Build::unknown) {
        disabled = true;
        LOG("[power-vfx] unsupported build or missing playback functions, disabled");
        return;
    }
    auto& tar = channels[slot][first];
    if (step == under) {  // the pool goes along with her, once the hidden body is back at ground height
        if (tar.active && tar.step == dive) tar.follow_at = now + 500;
        return;
    }
    const Point point{pos[0], pos[1], pos[2]};
    const auto visual = VisualFor(step);
    if (!visual.duration || !point.Valid()) return;
    if (step == up && tar.active && tar.step == dive && Live(tar.lists[tar.index], tar.active) > 0) {
        std::copy_n(pos, 3, tar.pin.pos);  // the same pool stays where she comes up
        tar.follow_at = 0, tar.until = now + visual.duration;
        Pin(tar);
        LOG("[power-vfx] slot %d the pool stays at %.1f %.1f %.1f", slot, pos[0], pos[1], pos[2]);
        return;
    }
    Begin(slot, step == jump_in ? landing : first, body, step, visual, pos, now);
}

void TickVisuals(void* local, Time now) {
    if (disabled) return;
    const bool suspended = Suspended();
    if (!suspended) TickTrial(local, now);
    for (int slot = 0; slot < bodies::kSlots; ++slot)
        for (auto& c : channels[slot]) {
            if (!c.active) continue;
            if (suspended) c.until = 0;  // defer engine calls while the world may be tearing down
            else Update(slot, c, slot ? game::BodyInSlot(slot) : local, now);
            if (disabled) return;
        }
}

void Try(int index) { g_try = std::max(index, 1); }
int Tried(std::string* name, int* count) {
    std::lock_guard<std::mutex> l(g_try_lock);
    const int at = g_tried;
    *count = static_cast<int>(g_names.size());
    *name = at > 0 && at <= *count ? g_names[at - 1] : "";
    return at;
}
}  // namespace ds2coop::abilities::fx
