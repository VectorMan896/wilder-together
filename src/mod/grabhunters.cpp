#include "mod/grabhunters.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/grabhunter_rules.hpp"
#include "mod/log.hpp"
#include "mod/looksonly.hpp"
#include "mod/puppet.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"
#include "net/grabs.hpp"

namespace ds2coop::grabhunters {
namespace {
using Time = unsigned long long;
using Guid = std::array<std::uint8_t, 16>;

constexpr double kNear = 60, kSee = 150;  // metres: yours told of from you, theirs shown

template <class T>
T Rd(const void* p, std::size_t at) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + at, &v, sizeof(v));
    return v;
}
std::string Hex(const Guid& g) {
    char s[33];
    for (int i = 0; i < 16; ++i) std::snprintf(s + i * 2, 3, "%02X", g[i]);
    return s;
}
// Still that entity, and not being removed (as decoys.cpp).
bool Lives(const void* e, const Guid& id) {
    return e && game::IsKindOf(e, ".?AVEntity@@") && Rd<Guid>(e, 0x10) == id && !(Rd<std::uint64_t>(e, 0x98) >> 29 & 1);
}
void* ResourceObject(const void* e) { return Rd<void*>(Rd<void*>(Rd<void*>(e, 0x68), 0), 0x20); }
int Variables(const void* e) { return Rd<int>(game::FindComponent(const_cast<void*>(e), "GraphAnimationManager"), 0x50); }

// --- Yours ---

// The puddle is the entity the hunters belong to: DSHunterGroupTarComponent (+0x80 its radius now) gives its model the size,
// DSHunterGroupComponent makes the hunters (+0x70 and +0x80: how many, then weak links of 0x20 bytes to entity + 0x20).
struct Group {
    void* entity = nullptr;
    Guid id{};
    std::size_t hunters = 0;
    bool logged = false;
};
std::vector<Group> g_groups;
std::map<Guid, std::uint16_t> g_ids;  // of what is there now
std::vector<net::GrabThing> g_yours;  // as told

bool Describe(void* e, bool puddle, const double* me, net::GrabThing* g) {
    const Guid id = Rd<Guid>(e, 0x10);
    game::WorldTransform t{};
    if (!Lives(e, id) || !game::GetWorldTransform(e, &t) || std::hypot(t.pos[0] - me[0], t.pos[1] - me[1], t.pos[2] - me[2]) > kNear) return false;
    static std::uint16_t s_id = 0;
    auto [it, fresh] = g_ids.try_emplace(id, 0);
    if (fresh) it->second = ++s_id ? s_id : ++s_id;
    g->id = it->second, g->puddle = puddle, g->resource = Rd<Guid>(ResourceObject(e), 0x10), g->size = Rd<float>(Rd<void*>(e, 0xC8), 0xA4);
    for (int i = 0; i < 3; ++i) g->pos[i] = static_cast<float>(t.pos[i]);
    std::copy_n(t.rot, 9, g->rot);
    return net::Sound(*g);
}

void Yours(void* player, Time now) {
    static Time s_ms = 0, s_last = 0;
    static int s_logs = 0;
    if (now - s_ms < 100) return;
    s_ms = now;
    game::WorldTransform me{};
    if (!player || !game::GetWorldTransform(player, &me)) g_groups.clear();  // a load frees them
    std::erase_if(g_groups, [](const Group& g) {
        if (Lives(g.entity, g.id)) return false;
        LOG("[grab] your puddle is gone, with %zu hunter(s)", g.hunters);
        return true;
    });
    std::vector<net::GrabThing> tell;
    float radius = 0;
    for (Group& g : g_groups) {
        net::GrabThing puddle;
        const void* tar = game::FindComponent(g.entity, "DSHunterGroupTarComponent");
        const char* group = static_cast<const char*>(game::FindComponent(g.entity, "DSHunterGroupComponent"));
        if (!tar || !Describe(g.entity, true, me.pos, &puddle)) continue;
        tell.push_back(puddle), radius = std::max(radius, Rd<float>(tar, 0x80));
        std::vector<void*> hunters;
        for (const std::size_t list : {std::size_t{0x70}, std::size_t{0x80}}) {
            const int n = std::clamp(Rd<int>(group, list), 0, 64);
            const char* at = Rd<const char*>(group, list + 8);
            for (int i = 0; at && i < n; ++i)
                if (char* e = Rd<char*>(at, i * std::size_t{0x20}); e && std::find(hunters.begin(), hunters.end(), e - 0x20) == hunters.end()) hunters.push_back(e - 0x20);
        }
        for (void* e : hunters)
            if (net::GrabThing h; Describe(e, false, me.pos, &h)) tell.push_back(h);
        if ((!g.logged || hunters.size() != g.hunters) && s_logs++ < 300)
            LOG("[grab] your puddle %s at %.1f %.1f %.1f: radius %.2f m, model size %.3f, %zu hunter(s) of at most %d, after %016llX%s; animation variables of one: %d",
                Hex(puddle.resource).c_str(), puddle.pos[0], puddle.pos[1], puddle.pos[2], Rd<float>(tar, 0x80), puddle.size, hunters.size(), Rd<int>(group, 0x130),
                Rd<unsigned long long>(group, 0xB0), Rd<std::uint8_t>(group, 0x145) ? ", ending" : "", hunters.empty() ? 0 : Variables(hunters[0]));
        g.logged = true, g.hunters = hunters.size();
    }
    std::erase_if(g_ids, [&](const auto& id) { return std::none_of(tell.begin(), tell.end(), [&](const auto& t) { return t.id == id.second; }); });
    if (tell.size() > net::kGrabsMax) tell.resize(net::kGrabsMax);
    const std::size_t hunters = std::count_if(tell.begin(), tell.end(), [](const auto& t) { return !t.puddle; });
    const bool ended = tell.empty() && !g_yours.empty();
    g_yours = std::move(tell);
    if (!g_yours.empty() || ended) s_last = now;
    if (!s_last || now - s_last > 2000 || !session::Active() || !session::PartnerConnected()) return;  // the end is told for 2 s
    session::PublishGrabs({game::CurrentArea(), 0, g_yours});
    static Time s_told = 0;  // that it arrived is seen on the other side only
    if (hunters && radius > 0.3f && now - s_told > 5000) s_told = now, LOG("[grab] your puddle and %zu hunter(s) are told to the others", hunters);
}

// --- Theirs: pictures only ---

struct Shown {
    net::GrabThing g;
    void* entity = nullptr;
    Guid entity_id{};
    double pos[3] = {};
    float rot[9] = {};
    Time made = 0, removed = 0, looked = 0;
    float first[3] = {};  // where it was made
    int makes = 0;        // at most 3
    bool listed = true, told_end = false, checked = false, why_told = false, acted = false;
};
struct Theirs {
    std::map<std::uint16_t, Shown> shown;
    net::Grabs now;
    Time heard = 0;
};
constexpr int kAlone = session::kMaxPlayers;  // your own beside you while a test body follows you
Theirs g_theirs[session::kMaxPlayers + 1];
Named g_named;
bool g_off = false;  // a picture had a part that acts: none is made any more

// The GUID comes from another player: only what belongs to a BT's puddle may be made from it.
bool OfHunters(const void* res) {
    if (!game::IsClass(res, "EntityResource")) return false;
    const int n = std::clamp(Rd<int>(res, 0x48), 0, 256);
    const void* parts = Rd<void*>(res, 0x50);
    for (int i = 0; parts && i < n; ++i)
        if (std::strstr(game::ClassName(Rd<void*>(parts, i * std::size_t{8})), "DSHunter")) return true;
    return false;
}

void Make(int p, Shown& s, void* player, Time now) {
    const char* what = s.g.puddle ? "puddle" : "hunter";
    void* res = nullptr;
    if (game::Get().object_by_guid) res = reinterpret_cast<void*(__fastcall*)(void*, const void*)>(game::Get().object_by_guid)(nullptr, s.g.resource.data());
    bool failed = false;
    if (!res) res = castload::EntityFile(player, s.g.resource, &failed);  // the game loads them only for the one who is caught
    if (!res && !failed) return;                                           // still loading
    looksonly::Made made;
    if (!res) made.why = "its file cannot be loaded here";
    else if (!OfHunters(res)) made.why = std::string("not of a BT's puddle: ") + game::ClassName(res);
    else {
        game::WorldTransform at{};
        std::copy_n(s.g.pos, 3, at.pos), std::copy_n(s.g.rot, 9, at.rot);
        made = looksonly::Make(res, at);
    }
    ++s.makes;
    s.entity = made.entity, s.entity_id = Rd<Guid>(made.entity, 0x10), s.made = now, s.checked = false;
    std::copy_n(s.g.pos, 3, s.first), std::copy_n(s.g.pos, 3, s.pos), std::copy_n(s.g.rot, 9, s.rot);
    if (std::exchange(s.why_told, true)) return;
    LOG("[grab] player %d's %s %u (%s): %s%s; left out:%s; animation variables %d", p + 1, what, s.g.id, Hex(s.g.resource).c_str(), s.entity ? "shown" : "NOT shown, ",
        made.why.c_str(), made.left_out.empty() ? " nothing" : made.left_out.c_str(), Variables(s.entity));
    if (!s.entity) selfcheck::Auto(s.g.puddle ? "grab-puddle" : "grab-hunter", false, "a %s of player %d: %s", what, p + 1, made.why.c_str());
}

void Move(Shown& s, Time ms) {
    Follow(s.pos, s.rot, s.g.pos, s.g.rot, static_cast<double>(ms));
    game::WorldTransform at{};
    std::copy_n(s.pos, 3, at.pos), std::copy_n(s.rot, 9, at.rot);
    game::PlaceEntity(s.entity, at);
    char* model = Rd<char*>(s.entity, 0xC8);  // as DSHunterGroupTarComponent does it (0x1ABEBC5)
    if (!model || Rd<float>(model, 0xA4) == s.g.size) return;
    game::WriteMemory(model + 0xA4, &s.g.size, 4);
    if (!(Rd<std::uint64_t>(s.entity, 0x98) >> 28 & 1)) game::WriteMemory(model + 0xA8, &s.g.size, 4);
}

// It may never do more than look like one: no part that acts, in no list of the game (those go by the content id).
bool Harmless(int p, Shown& s) {
    const std::string acting = looksonly::Acting(s.entity);
    const auto cid = Rd<std::uint64_t>(s.entity, 0x320);
    if (acting.empty() && (!cid || cid == ~0ull)) return true;
    g_off = s.acted = true;
    selfcheck::Auto("grab-harmless", false, "a picture of player %d's has%s, content id %016llX: taken away, no more are made", p + 1, acting.c_str(), cid);
    return false;
}

// False once there is nothing left of it.
bool Show(int p, Shown& s, void* player, const double* me, Time now, Time ms) {
    if (s.removed) {
        const bool there = Lives(s.entity, s.entity_id);
        if (there && now - s.removed <= 1000) return true;
        if (s.told_end) selfcheck::Auto("grab-gone", !there, "%s went from player %d and %s here", s.g.puddle ? "a puddle" : "a hunter", p + 1, there ? "STAYS" : "is gone");
        if (s.checked && !there && !s.acted)  // looked at twice a second as long as it was here
            selfcheck::Auto("grab-harmless", true, "a picture was here for %.0f s and never had a part that acts or a content id", (s.removed - s.made) / 1000.0);
        s.entity = nullptr, s.removed = 0;
        return s.listed;
    }
    if (s.entity && !Lives(s.entity, s.entity_id)) s.entity = nullptr;  // a load
    const double away = std::hypot(s.g.pos[0] - me[0], s.g.pos[1] - me[1], s.g.pos[2] - me[2]);
    const bool look = now - s.looked >= 500;
    if (look) s.looked = now;
    if (s.entity && (!s.listed || away > kSee || g_off || (look && !Harmless(p, s)))) {
        game::RemoveEntity(s.entity, false);
        s.removed = now, s.told_end = !s.listed;
        return true;
    }
    if (!s.listed || away > kSee || g_off) return s.listed;
    if (!s.entity) {
        if (s.makes < 3) Make(p, s, player, now);
        return true;
    }
    Move(s, ms);
    if (s.checked) return true;
    if (now - s.made < 1500) return true;
    s.checked = true;
    game::WorldTransform here{};
    const auto off = [&](const float* at) { return std::hypot(here.pos[0] - at[0], here.pos[1] - at[1], here.pos[2] - at[2]); };
    const bool placed = game::GetWorldTransform(s.entity, &here) && off(s.g.pos) <= 0.5;  // now, not where it was made
    const bool seen = game::EntityVisible(s.entity) && !game::EntityHiddenOverride(s.entity);
    selfcheck::Auto(s.g.puddle ? "grab-puddle" : "grab-hunter", seen && placed, "%s, now %.2f m from its place at theirs and %.2f m from where it was made, model size %.3f",
                    seen ? "visible" : "HIDDEN", off(s.g.pos), off(s.first), s.g.size);
    if (seen && away < 40)
        selfcheck::Ask(s.g.puddle ? "grab-puddle" : "grab-hunter", s.g.puddle ? "A BT caught the other player. Do you see the black puddle under them?"
                                                                             : "A BT caught the other player. Do you see the figures from the tar around them?");
    return true;
}

void Others(void* player, Time now) {
    static Time s_ms = 0;
    const Time ms = std::min<Time>(now - s_ms, 1000);
    s_ms = now;
    game::WorldTransform me{};
    if (!player || !game::GetWorldTransform(player, &me)) return;
    bool alone = false;
    for (int slot = 1; slot <= 3; ++slot) alone |= puppet::FollowsYou(slot) && game::BodyInSlot(slot);
    for (int p = 0; p <= kAlone; ++p) {
        Theirs& t = g_theirs[p];
        if (p == kAlone) {
            t.now = {game::CurrentArea(), 0, alone ? g_yours : std::vector<net::GrabThing>{}}, t.heard = now;
            for (net::GrabThing& g : t.now.list) g.pos[0] += 6;  // beside the real ones
        } else if (session::Active() && p != session::MyPlayer() && session::TakeGrabs(p, &t.now)) t.heard = now;
        // Told ten times a second: they left, or cannot be heard.
        if (now - t.heard > 3000 || (p != kAlone && !session::PlayerConnected(p)) || t.now.area != game::CurrentArea()) t.now.list.clear();
        for (auto& [id, s] : t.shown) s.listed = false;
        for (const net::GrabThing& g : t.now.list) {
            const auto was = t.shown.find(g.id);
            if (!g_named.Take(g.resource) || (was != t.shown.end() && was->second.g.resource != g.resource)) continue;  // another thing: the old one goes first
            Shown& s = t.shown[g.id];
            s.g = g, s.listed = true;
        }
        std::erase_if(t.shown, [&](auto& e) { return !Show(p, e.second, player, me.pos, now, ms); });
    }
}

}  // namespace

void NoteEntity(void* entity) {
    if (!game::FindComponent(entity, "DSHunterGroupTarComponent") || g_groups.size() >= 16) return;
    if (std::none_of(g_groups.begin(), g_groups.end(), [&](const Group& g) { return g.entity == entity; })) g_groups.push_back({entity, Rd<Guid>(entity, 0x10)});
}

void Tick(void* local_entity, bool loading, Time now) {
    Yours(loading ? nullptr : local_entity, now);
    if (!loading) return Others(local_entity, now);
    for (Theirs& t : g_theirs)  // a load takes them itself: nothing is touched while it runs, and it says nothing of our taking them away
        for (auto& [id, s] : t.shown) s.told_end = s.checked = false;
}

bool IsOurs(const void* entity) {
    for (const Theirs& t : g_theirs)
        for (const auto& [id, s] : t.shown)
            if (entity && s.entity == entity) return true;
    return false;
}

}  // namespace ds2coop::grabhunters
