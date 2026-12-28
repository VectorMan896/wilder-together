#include "mod/faces.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::faces {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

// A clip the game played on a body's face (0x33A9B0's arguments).
struct Clip {
    void* body = nullptr;
    void* clip = nullptr;  // DSFacialAnimationResource: +0x20 its animation, whose +0x20 is its skeleton
    float blend = 0, weight = 0;
};

using PlayFn = bool(__fastcall*)(void* art, void* clip, float blend, float weight);
PlayFn g_play = nullptr;

std::mutex g_lock;  // guards g_new only; never held while calling into the game
std::vector<Clip> g_new;

// Any thread (entity updates run in jobs): only keep it; Tick plays it on the character.
bool __fastcall PlayDetour(void* art, void* clip, float blend, float weight) {
    const bool played = g_play(art, clip, blend, weight);
    if (played) {
        void* body = Rd<void*>(art, 0x48);
        std::lock_guard<std::mutex> l(g_lock);
        if (g_new.size() < 64) g_new.push_back({body, clip, blend, weight});
    }
    return played;
}

enum class Result { played, refused, fault };

Result PlayOn(void* art, const Clip& c) {
    __try {
        return g_play(art, c.clip, c.blend, c.weight) ? Result::played : Result::refused;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return Result::fault;
    }
}

std::string Guid(const void* resource) {
    std::uint8_t g[16] = {};
    if (resource) game::ReadMemory(static_cast<const char*>(resource) + 0x10, g, 16);
    char b[33];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", g[i]);
    return b;
}

// "853 joints, hash 1A2B3C4D" of a skeleton (+0x30 its joint count, +0x80 the hash 0x33A9B0 compares, 0 until worked out).
std::string Skeleton(const void* skeleton) {
    char b[64];
    if (!skeleton) return "none";
    std::snprintf(b, sizeof(b), "%d joints, hash %08X", Rd<std::int32_t>(skeleton, 0x30), Rd<std::uint32_t>(skeleton, 0x80));
    return b;
}

void* ArtOf(void* entity) {
    void* art = Rd<void*>(entity, 0xD8);
    return art && Rd<void*>(art, 0x48) == entity && game::IsKindOf(art, ".?AVArtPartsDataComponent@@") ? art : nullptr;
}

// One per body that wears a character.
struct Wearer {
    void* worn = nullptr;  // the character it was last played on
    bool off = false;      // refused, no face, or a fault: nothing more for this character
    Clip last;             // the last clip its own face took, played on a character put on later
    std::set<void*> told;  // clips already logged for this character
    int sam = 0, played = 0;  // in this minute
};
std::map<void*, Wearer> g_wearers;

const char* Whose(const void* body, const void* local_entity) { return body == local_entity ? "your" : "a partner's"; }

void Play(Wearer& w, void* body, const Clip& c, void* local_entity) {
    if (w.off) return;
    void* art = ArtOf(w.worn);
    void* face = art ? Rd<void*>(art, 0x98) : nullptr;
    if (!face || !game::IsKindOf(face, ".?AVFacialRigModelComponent@@")) {
        w.off = true;
        LOG("[face] %s character has no face rig (art parts %s): its face stays still", Whose(body, local_entity), art ? "yes" : "NO");
        return;
    }
    if (!game::IsKindOf(c.clip, ".?AVDSFacialAnimationResource@@")) {
        if (w.told.insert(c.clip).second)
            LOG("[face] a clip of class %s on Sam's face: not played on the character", c.clip ? game::ClassName(c.clip) : "none");
        return;
    }
    const Result r = PlayOn(art, c);
    const bool first = w.told.insert(c.clip).second;
    if (r == Result::played) {
        ++w.played;
        if (first && w.told.size() <= 40)
            LOG("[face] %s character's face took clip %s (blend %.2f, weight %.2f)", Whose(body, local_entity), Guid(c.clip).c_str(), c.blend, c.weight);
        return;
    }
    w.off = true;
    LOG("[face] %s character's face %s clip %s: turned off for this character (clip's skeleton %s; its face %s; Sam's face %s)",
        Whose(body, local_entity), r == Result::refused ? "REFUSED" : "FAULTED on", Guid(c.clip).c_str(),
        Skeleton(Rd<void*>(Rd<void*>(c.clip, 0x20), 0x20)).c_str(), Skeleton(Rd<void*>(face, 0x100)).c_str(),
        Skeleton(Rd<void*>(Rd<void*>(ArtOf(body), 0x98), 0x100)).c_str());
}

}  // namespace

void Install() {
    void* at = game::Get().facial_play;
    const bool ok = at && hooks::Create("facial_play", at, &PlayDetour, &g_play);
    LOG("[face] Sam's facial clips on a worn character's face: %s", ok ? "on" : "OFF, address missing");
}

void Tick(void* local_entity) {
    if (!g_play) return;
    std::vector<Clip> fresh;
    {
        std::lock_guard<std::mutex> l(g_lock);
        fresh.swap(g_new);
    }
    const game::GameState s = game::ReadGameState();
    const bool quiet = s.loading || s.cutscene;
    for (const Clip& c : fresh) {
        if (c.body != local_entity && !g_wearers.count(c.body) && !castload::WornOver(c.body, local_entity)) continue;
        Wearer& w = g_wearers[c.body];
        w.last = c, ++w.sam;
    }
    static ULONGLONG s_minute = GetTickCount64() + 60000;
    const bool report = GetTickCount64() >= s_minute;
    if (report) s_minute = GetTickCount64() + 60000;
    for (auto it = g_wearers.begin(); it != g_wearers.end();) {
        void* body = it->first;
        Wearer& w = it->second;
        void* worn = game::IsKindOf(body, ".?AVEntity@@") ? castload::WornOver(body, local_entity) : nullptr;
        if (worn && !game::IsKindOf(worn, ".?AVEntity@@")) worn = nullptr;
        if (worn != w.worn) {
            const Clip last = w.last;
            w = Wearer{}, w.worn = worn, w.last = last;
            if (worn && last.clip && !quiet) Play(w, body, last, local_entity);  // the face it has now
        } else if (worn && !quiet) {
            for (const Clip& c : fresh)
                if (c.body == body) Play(w, body, c, local_entity);
        }
        if (report && worn && (w.sam || w.played))
            LOG("[face] %s Sam: his face took %d clip(s) in 60 s, the character's face %d%s", Whose(body, local_entity), w.sam, w.played,
                w.off ? " (turned off)" : "");
        if (report) w.sam = w.played = 0;
        if (!worn && !game::IsKindOf(body, ".?AVEntity@@")) it = g_wearers.erase(it);
        else ++it;
    }
}

}  // namespace ds2coop::faces
