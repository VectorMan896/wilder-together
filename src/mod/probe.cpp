#include "mod/probe.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

#include <windows.h>

#include <intrin.h>

#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/posescale.hpp"

namespace ds2coop::probe {

namespace {

template <class T>
T Read(const void* base, std::size_t off, T fallback = T{}) {
    T v{};
    return game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v)) ? v : fallback;
}
void* Ptr(const void* base, std::size_t off) { return base ? Read<void*>(base, off) : nullptr; }
const char* Name(const void* p) { return p ? game::ClassName(p) : "-"; }

// An engine array: u32 count at +off, element pointer at +off+8 (Decima Array<T>).
void LogPointerArray(const char* label, const void* owner, std::size_t off, std::size_t stride) {
    const std::uint32_t n = Read<std::uint32_t>(owner, off);
    const char* data = static_cast<const char*>(Ptr(owner, off + 8));
    LOG("[probe] %s: %u at %p", label, n, data);
    if (!data || n > 512) return;
    for (std::uint32_t i = 0; i < n; ++i) {
        void* e = Ptr(data, i * stride);
        LOG("[probe]   %s[%u] %p %s", label, i, e, Name(e));
    }
}

// ---- skeletons ----

// A printable name at `p` (Decima String: a pointer to the characters), or "" if none.
std::string ReadName(const void* p) {
    char buf[96] = {};
    if (!p || !game::ReadMemory(p, buf, sizeof(buf) - 1)) {
        // the last bytes of a page: try shorter
        if (!p || !game::ReadMemory(p, buf, 32)) return {};
    }
    std::size_t n = 0;
    while (n < sizeof(buf) - 1 && buf[n] >= 0x20 && buf[n] < 0x7F) ++n;
    if (n < 2 || buf[n] != 0) return {};
    return std::string(buf, n);
}

struct SkeletonInfo {
    std::string name;
    std::vector<std::string> joints;
    std::size_t array_off = 0, stride = 0, name_at = 0;
};

// The joint array is not mapped yet: look for an Array (u32 count, pointer at +8) in the first 0x200 bytes whose
// elements hold a pointer to a joint name, trying the usual element sizes and the name at any of the first 0x30
// bytes of an element (test 12-12 10:07: a gimmick's skeleton read with the name first, Sam's not). The
// skeleton's own name: the first pointer to a printable string.
bool ReadSkeleton(const void* sk, SkeletonInfo* out) {
    if (!sk) return false;
    for (std::size_t off = 0x10; off < 0x100 && out->name.empty(); off += 8)
        if (std::string s = ReadName(Ptr(sk, off)); s.size() >= 3) out->name = s;
    for (std::size_t off = 0x8; off < 0x200; off += 8) {
        const auto count = Read<std::uint32_t>(sk, off);
        const char* data = static_cast<const char*>(Ptr(sk, off + 8));
        if (count < 1 || count > 4096 || !data) continue;  // 1-2 joints too (test 12-12 10:53: a 2-joint prop)
        for (std::size_t stride = 8; stride <= 0x80; stride += 8) {
            for (std::size_t at = 0; at < 0x30 && at < stride; at += 8) {
                bool ok = true;
                for (std::uint32_t i = 0; i < 3 && i < count && ok; ++i)
                    ok = ReadName(Ptr(data, i * stride + at)).rfind("JNT_", 0) == 0 || (count >= 3 && ReadName(Ptr(data, i * stride + at)).size() >= 3);
                if (!ok) continue;
                out->joints.clear();
                for (std::uint32_t i = 0; i < count; ++i) out->joints.push_back(ReadName(Ptr(data, i * stride + at)));
                out->array_off = off, out->stride = stride, out->name_at = at;
                return true;
            }
        }
    }
    return false;
}

template <class C, class T>
bool Has(const C& c, const T& v) {
    for (const auto& x : c)
        if (x == v) return true;
    return false;
}

// Once per label (yours; the first other one that has animation-variable strings, test 12-12 10:41): the first
// 0x140 bytes of a skeleton that could not be read, as pointers with what they point at.
void DumpSkeleton(const void* sk, const char* who = "your skeleton") {
    static std::vector<std::string> s_done;
    if (!sk || Has(s_done, std::string(who))) return;
    s_done.push_back(who);
    for (std::size_t off = 0; off < 0x140; off += 8) {
        const auto v = Read<std::uint64_t>(sk, off);
        void* p = reinterpret_cast<void*>(v);
        std::string what = ReadName(p);
        if (what.empty() && v > 0x10000 && v < 0x7FFFFFFFFFFF) {
            const char* n = Name(p);
            what = n && n[0] == '.' ? n : "";
            if (what.empty()) {
                const std::string inner = ReadName(Ptr(p, 0));
                if (!inner.empty()) what = "-> \"" + inner + "\"";
            }
        }
        LOG("[skel]   %s +0x%03zX: %016llX %s", who, off, static_cast<unsigned long long>(v), what.c_str());
    }
}

bool IsBodyJoint(const std::string& j) { return j.rfind("JNT_", 0) == 0 && j.find("_B_") == 5; }

std::vector<std::string> BodyJoints(const SkeletonInfo& s) {
    std::vector<std::string> b;
    for (const auto& j : s.joints)
        if (IsBodyJoint(j)) b.push_back(j);
    return b;
}

// Where a SkinnedModel keeps its Skeleton, found by searching your own model (test 12-12 09:58: the per-mesh route
// below never found one in DS2, not even yours): offsets from the model, one or two pointers deep. Found once.
struct SkelPath {
    bool searched = false;
    std::size_t a = 0, b = SIZE_MAX;  // [model+a] is the Skeleton, or [[model+a]+b]
};
SkelPath g_skel_path;

void* FollowSkelPath(void* model) {
    void* p = Ptr(model, g_skel_path.a);
    if (g_skel_path.b != SIZE_MAX) p = Ptr(p, g_skel_path.b);
    return p && game::IsClass(p, "Skeleton") ? p : nullptr;
}

void FindSkelPath(void* model) {
    g_skel_path.searched = true;
    // The model's own resource first: [model+0x30] SkinnedModelResource, its Skeleton at +0x68 (tests 12-12 10:12 to
    // 10:53). The search below is the fallback: in the 10:58 run it found Dollman's 12-joint skeleton (he hangs on
    // Sam) at [model+0x28]+0x1A8 first and took it for yours.
    if (game::IsClass(Ptr(model, 0x30), "SkinnedModelResource") && game::IsClass(Ptr(Ptr(model, 0x30), 0x68), "Skeleton")) {
        g_skel_path.a = 0x30, g_skel_path.b = 0x68;
        LOG("[skel] a SkinnedModel's skeleton is at [model+0x30] (SkinnedModelResource) +0x68");
        return;
    }
    for (std::size_t a = 0x8; a < 0x400; a += 8) {
        void* p = Ptr(model, a);
        if (!p) continue;
        if (game::IsClass(p, "Skeleton")) {
            g_skel_path.a = a, g_skel_path.b = SIZE_MAX;
            LOG("[skel] a SkinnedModel's skeleton is at model+0x%zX", a);
            return;
        }
        for (std::size_t b = 0x8; b < 0x200; b += 8) {
            void* q = Ptr(p, b);
            if (q && game::IsClass(q, "Skeleton")) {
                g_skel_path.a = a, g_skel_path.b = b;
                LOG("[skel] a SkinnedModel's skeleton is at [model+0x%zX] (%s) +0x%zX", a, Name(p), b);
                return;
            }
        }
    }
    g_skel_path.a = SIZE_MAX;
    LOG("[skel] no Skeleton found within two pointers of your model %p (%s)", model, Name(model));
}

// The skeletons of an entity: its SkinnedModel's (entity +0xC8, through the path found above; part index 0), else
// its skinned mesh parts' (mesh +0x60, the older route), with the part each came from.
std::vector<std::pair<std::uint32_t, void*>> Skeletons(void* e) {
    std::vector<std::pair<std::uint32_t, void*>> out;
    void* model = Ptr(e, 0xC8);
    if (model && game::IsClass(model, "SkinnedModel")) {
        if (!g_skel_path.searched) FindSkelPath(model);
        if (g_skel_path.a != SIZE_MAX)
            if (void* sk = FollowSkelPath(model)) out.push_back({0, sk});
    }
    const std::uint32_t parts = Read<std::uint32_t>(model, 0x58);
    const char* pdata = static_cast<const char*>(Ptr(model, 0x60));
    if (!pdata || parts > 256) return out;
    for (std::uint32_t i = 0; i < parts; ++i) {
        void* mesh = Ptr(Ptr(pdata + i * 0x140, 0xC8), 0x20);
        if (!mesh || !std::strstr(Name(mesh), "RegularSkinned")) continue;
        void* sk = Ptr(mesh, 0x60);
        bool seen = false;
        for (const auto& [p, s] : out) seen |= s == sk;
        if (sk && !seen) out.push_back({i, sk});
    }
    return out;
}

void LogJointList(const char* label, const std::vector<std::string>& joints) {
    std::string line;
    int in_line = 0;
    for (const auto& j : joints) {
        line += (in_line ? " " : "") + j;
        if (++in_line == 10) LOG("[skel]     %s %s", label, line.c_str()), line.clear(), in_line = 0;
    }
    if (in_line) LOG("[skel]     %s %s", label, line.c_str());
}

// Kept between calls: what was logged already (the automatic watch logs each skeleton once per game run).
std::vector<void*> g_skel_ptrs;          // skeletons already read
// Skeletons that make their entity a cast list candidate (a body on your chain, or over 150 joints), with their joint
// count. Many characters share one skeleton object (test 17:08: Tomorrow's and Rainy's bodies were skipped because
// Fragile's, read first that run, uses the same one), so the cast list is fed from here too, not only on first read.
std::vector<std::pair<void*, std::size_t>> g_cast_skels;
std::vector<std::string> g_skel_keys;    // name/joint count of those logged
std::vector<std::vector<std::string>> g_chains_logged;
std::vector<std::string> g_sam;          // your body joints
std::size_t g_pos_off = 0;               // where an entity keeps its world position
std::vector<void*> g_track;              // people (your chain or foot-IK models) to follow in cutscenes


}  // namespace

// Who a body is (test 12-12 10:12: eight characters in the scene, none named in the log): its SkinnedModelResource
// ([model+0x30]) GUID at +0x10, and any readable string one pointer away in its first 0x200 bytes (a source path
// such as ".../characters/rny_rainy/..." would name it).
std::string WhoIs(void* e) {
    void* res = Ptr(Ptr(e, 0xC8), 0x30);
    if (!res) return "no model resource";
    std::uint64_t g[2] = {};
    game::ReadMemory(static_cast<const char*>(res) + 0x10, g, sizeof(g));
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%s %016llX%016llX", Name(res), static_cast<unsigned long long>(g[0]),
                  static_cast<unsigned long long>(g[1]));
    std::string out = buf;
    int strings = 0;
    for (std::size_t off = 0x8; off < 0x200 && strings < 4; off += 8) {
        std::string s = ReadName(Ptr(res, off));
        if (s.size() < 4) s = ReadName(Ptr(Ptr(res, off), 0));
        if (s.size() < 4) continue;
        out += " +0x" + [&] { char h[8]; std::snprintf(h, sizeof(h), "%zX", off); return std::string(h); }() + " \"" + s + "\"";
        ++strings;
    }
    return out;
}

void LogSkeletons(void* local, void* const* others, int n, bool only_new, double max_m) {
    if (!local) return;
    game::WorldTransform me{};
    const bool have_me = game::GetWorldTransform(local, &me);
    // Sam: the local player's skeleton with the most body joints (read again on a full report, else once).
    static bool s_read_yours = false;  // the watch reads yours once (F11 every time)
    if (!only_new || !s_read_yours) {
        s_read_yours = true;
        std::vector<std::string> sam;
        for (const auto& [part, sk] : Skeletons(local)) {
            SkeletonInfo info;
            if (!ReadSkeleton(sk, &info)) {
                LOG("[skel] you: part %u skeleton %p %s: no joint list found", part, sk, Name(sk));
                DumpSkeleton(sk);
                continue;
            }
            const auto body = BodyJoints(info);
            LOG("[skel] you: part %u skeleton %p %s '%s': %zu joints, %zu body (array +0x%zX, %zu bytes each, name at +0x%zX)",
                part, sk, Name(sk), info.name.c_str(), info.joints.size(), body.size(), info.array_off, info.stride,
                info.name_at);
            if (body.size() > sam.size()) sam = body;
            if (!Has(g_skel_ptrs, sk)) g_skel_ptrs.push_back(sk);
        }
        if (sam.empty()) {
            if (!only_new || g_skel_ptrs.empty()) LOG("[skel] your skeleton's body joints were not found: nothing to compare with");
        } else if (sam != g_sam) {
            g_sam = sam;
            LogJointList("yours:", g_sam);
        }
    }
    // Where an entity keeps its world position: found on yours (the game's getter copies it under the entity's lock,
    // which must not be called on an entity that may be gone), then read the same way on the others.
    if (!g_pos_off) {
        for (std::size_t off = 0x20; have_me && off < 0x400 && !g_pos_off; off += 8) {
            double p[3];
            if (game::ReadMemory(static_cast<const char*>(local) + off, p, sizeof(p)) && p[0] == me.pos[0] &&
                p[1] == me.pos[1] && p[2] == me.pos[2])
                g_pos_off = off;
        }
        LOG("[skel] entity position at +0x%zX%s", g_pos_off, g_pos_off ? "" : " (not found: no distances)");
    }
    int alive = 0;
    for (int k = 0; k < n; ++k) {
        void* e = others[k];
        if (!e || !game::IsKindOf(e, ".?AVEntity@@")) continue;  // gone since (or the memory is something else now)
        ++alive;
        double d = -1, p[3] = {};
        if (g_pos_off && game::ReadMemory(static_cast<const char*>(e) + g_pos_off, p, sizeof(p))) {
            const double dx = p[0] - me.pos[0], dy = p[1] - me.pos[1], dz = p[2] - me.pos[2];
            d = std::sqrt(dx * dx + dy * dy + dz * dz);
        }
        if (only_new && d > max_m) continue;  // not near you yet
        if (!game::ReadGameState().cutscene) castload::NoteNpc(e, p);  // world NPCs (porters, MULEs) for the cast list
        for (const auto& [part, sk] : Skeletons(e)) {
            if (only_new && Has(g_skel_ptrs, sk)) {
                if (game::ReadGameState().cutscene)
                    for (const auto& [csk, joints] : g_cast_skels)
                        if (csk == sk) castload::Note(e, joints, p);
                continue;
            }
            if (!Has(g_skel_ptrs, sk)) g_skel_ptrs.push_back(sk);
            SkeletonInfo info;
            if (!ReadSkeleton(sk, &info)) {
                LOG("[skel] %p %s at %.0f m: part %u skeleton %p: no joint list found; model %s", e, Name(e), d, part, sk,
                    WhoIs(e).c_str());
                const bool walker = WhoIs(e).find("Terrain_Hips_IK") != std::string::npos;
                DumpSkeleton(sk, walker ? "unread walker skeleton" : "unread skeleton");
                if (walker && !Has(g_track, e) && g_track.size() < 16) g_track.push_back(e);
                if (walker && game::ReadGameState().cutscene) castload::Note(e, 0, p);
                continue;
            }
            const auto body = BodyJoints(info);
            const bool human = body.size() >= g_sam.size() && !g_sam.empty() &&
                               std::equal(g_sam.begin(), g_sam.end(), body.begin());
            // a body on your chain: one line for each, with who it is (several characters share one skeleton)
            if (human) LOG("[skel] body on your chain: %p at %.0f m, %zu joints; model %s", e, d, info.joints.size(),
                           WhoIs(e).c_str());
            if ((human || info.joints.size() > 150) && !Has(g_track, e) && g_track.size() < 16) g_track.push_back(e);
            if ((human || info.joints.size() > 150) && g_cast_skels.size() < 256 &&
                std::none_of(g_cast_skels.begin(), g_cast_skels.end(), [&](const auto& c) { return c.first == sk; }))
                g_cast_skels.emplace_back(sk, info.joints.size());
            if ((human || info.joints.size() > 150) && game::ReadGameState().cutscene) castload::Note(e, info.joints.size(), p);
            const std::string key = info.name + "/" + std::to_string(info.joints.size());
            if (only_new && Has(g_skel_keys, key)) continue;  // the same skeleton on another character
            if (!Has(g_skel_keys, key)) g_skel_keys.push_back(key);
            std::size_t same = 0, first_diff = body.size();
            for (std::size_t i = 0; i < body.size() && i < g_sam.size(); ++i) {
                if (body[i] == g_sam[i]) ++same;
                else if (first_diff == body.size()) first_diff = i;
            }
            const char* verdict = body.empty() ? "no body joints"
                                  : body == g_sam ? "SAME body joints as yours"
                                                  : "different body joints";
            LOG("[skel] %s%p %s at %.0f m: part %u skeleton '%s': %zu joints, %zu body; %s (%zu of yours match in "
                "order%s%s)", only_new ? "new: " : "", e, Name(e), d, part, info.name.c_str(), info.joints.size(),
                body.size(), verdict, same, first_diff < body.size() ? ", first difference: " : "",
                first_diff < body.size() ? body[first_diff].c_str() : "");
            if (body != g_sam && !body.empty() && !Has(g_chains_logged, body) && g_chains_logged.size() < 40) {
                g_chains_logged.push_back(body);
                LogJointList("theirs:", body);
            }
        }
    }
    if (!only_new) LOG("[skel] %d of %d recent non-player humans still there", alive, n);
    // During a cutscene: where each followed person is, so who is who shows in how they move (test 12-12 10:41:
    // nothing in the model data names them). Up to 400 lines a run.
    static int s_track_lines = 0;
    if (game::ReadGameState().cutscene && g_pos_off && s_track_lines < 400) {
        for (void* e : g_track) {
            double p[3];
            if (!game::IsKindOf(e, ".?AVEntity@@") ||
                !game::ReadMemory(static_cast<const char*>(e) + g_pos_off, p, sizeof(p)))
                continue;
            const double dx = p[0] - me.pos[0], dy = p[1] - me.pos[1], dz = p[2] - me.pos[2];
            LOG("[skel] track %p: at %.1f %.1f %.1f (%.1f m from you)", e, p[0], p[1], p[2],
                std::sqrt(dx * dx + dy * dy + dz * dz));
            ++s_track_lines;
        }
    }
}

void LogVisibility(const char* who, void* e) {
    if (!e) return;
    const auto flags = Read<std::uint64_t>(e, 0x98);
    // Entity flags: bit 1 visible, bit 2 hidden override (drawn = 1 && !2, Entity::SetVisible 0x133670), bit 39 asleep.
    LOG("[vis] %s %p: flags visible %d, hidden %d, asleep %d", who, e, int(flags >> 1 & 1), int(flags >> 2 & 1),
        int(flags >> 39 & 1));
    // ModelControl [e+0x5720]: +0x50 / +0x2D03 outfit variant (9 = none), +0x2CED apply-all flag, +0x598 whole-body
    // hide reasons, +0x5A8 per-part hide reasons (0x93 slots), +0x2B20 counts the apply step while visible, +0x2CC8 alpha.
    void* mc = Ptr(e, 0x5720);
    int hidden_slots = 0;
    for (int i = 0; i < 0x93; ++i) hidden_slots += Read<std::uint64_t>(mc, 0x5A8 + i * 8) != 0;
    LOG("[vis]   model control %p %s: variant %u / %u, apply-all %u, body hide 0x%llX, %d part slots hidden, applied %u, "
        "alpha %.2f (%u)", mc, Name(mc), Read<std::uint8_t>(mc, 0x50), Read<std::uint8_t>(mc, 0x2D03),
        Read<std::uint8_t>(mc, 0x2CED), static_cast<unsigned long long>(Read<std::uint64_t>(mc, 0x598)), hidden_slots,
        Read<std::uint32_t>(mc, 0x2B20), Read<float>(mc, 0x2CC8), Read<std::uint8_t>(mc, 0x2CEC));
    // Art parts [e+0xD8]: +0x50 count, +0x58 entries of 0x30 (+0x2C requested, +0x2D shown, +0x2E only its shadow).
    void* art = Ptr(e, 0xD8);
    const auto n_art = Read<std::int32_t>(art, 0x50);
    const char* entries = static_cast<const char*>(Ptr(art, 0x58));
    int art_hidden = 0, art_shadow_only = 0;
    for (std::int32_t i = 0; entries && i < n_art && i < 512; ++i) {
        art_hidden += Read<std::uint8_t>(entries, i * 0x30 + 0x2D) == 0;
        art_shadow_only += Read<std::uint8_t>(entries, i * 0x30 + 0x2E) != 0;
    }
    // Model [e+0xC8]: parts +0x58 count / +0x60 data, 0x140 each, +0x139 visible.
    void* model = Ptr(e, 0xC8);
    const auto n_parts = Read<std::uint32_t>(model, 0x58);
    const char* parts = static_cast<const char*>(Ptr(model, 0x60));
    int parts_hidden = 0;
    for (std::uint32_t i = 0; parts && i < n_parts && i < 512; ++i) parts_hidden += Read<std::uint8_t>(parts, i * 0x140 + 0x139) == 0;
    LOG("[vis]   art parts %p %s: %d, %d hidden, %d drawn as shadow only; model %p: %u parts, %d hidden", art, Name(art), n_art,
        art_hidden, art_shadow_only, model, n_parts, parts_hidden);
    // DSMeshAlphaComponent (in the components, e+0xA0 / +0xA8): +0x78 alpha, +0x7C previous, +0x50 parent's, +0x9D forced 1.
    const auto n_comp = Read<std::uint32_t>(e, 0xA0);
    const char* comps = static_cast<const char*>(Ptr(e, 0xA8));
    for (std::uint32_t i = 0; comps && i < n_comp && i < 512; ++i) {
        void* c = Ptr(comps, i * 8);
        if (!c || !std::strstr(Name(c), "DSMeshAlphaComponent")) continue;
        LOG("[vis]   mesh alpha %p: %.2f (was %.2f), parent's %p, forced %u", c, Read<float>(c, 0x78), Read<float>(c, 0x7C),
            Ptr(c, 0x50), Read<std::uint8_t>(c, 0x9D));
    }
    // Outfit streaming [e+0x5700] (run by the game for the pad-0 player only, 0xE56660): +0x68 state, +0x6C current
    // variant, +0x6D target, +0x6E / +0x70 requests (9 = none), +0x78 loaded outfit, +0x80 loading.
    void* sc = Ptr(e, 0x5700);
    LOG("[vis]   outfit streaming %p %s: state %u, variant %u -> %u, requests %u %u, loaded %p, loading %p", sc, Name(sc),
        Read<std::uint32_t>(sc, 0x68), Read<std::uint8_t>(sc, 0x6C), Read<std::uint8_t>(sc, 0x6D), Read<std::uint8_t>(sc, 0x6E),
        Read<std::uint8_t>(sc, 0x70), Ptr(sc, 0x78), Ptr(sc, 0x80));
}

void LogPlayer(void* e, void* res) {
    if (!e) return;
    // The controller: agents found [E+0x338] is the Player (PlayerGame), its +0x290 a DSPlayerInfoService.
    void* player = game::LocalPlayer();
    void* ctrl = Ptr(e, 0x338);
    LOG("[probe] player %p %s; entity [+0x338] %p %s (same: %s); player+0x290 %s; player+0xE8 %p %s", player, Name(player),
        ctrl, Name(ctrl), ctrl == player ? "yes" : "NO", player ? game::ClassName(static_cast<char*>(player) + 0x290) : "-",
        Ptr(player, 0xE8), Name(Ptr(player, 0xE8)));

    // What the resource builds (res+0x48 count, +0x50 data) and what the live entity has (E+0xA0 count, +0xA8 data).
    if (res) LogPointerArray("resource components", res, 0x48, 8);
    LogPointerArray("entity components", e, 0xA0, 8);

    // The model: E+0xC8 Model; parts at +0x58 count / +0x60 data, 0x140 bytes each.
    void* model = Ptr(e, 0xC8);
    const std::uint32_t parts = Read<std::uint32_t>(model, 0x58);
    const char* pdata = static_cast<const char*>(Ptr(model, 0x60));
    LOG("[probe] model %p %s, resource %s, %u parts", model, Name(model), Name(Ptr(model, 0x30)), parts);
    if (!pdata || parts > 256) return;
    for (std::uint32_t i = 0; i < parts; ++i) {
        const char* part = pdata + i * 0x140;
        void* pres = Ptr(part, 0xC8);
        void* mesh = Ptr(pres, 0x20);
        const char* mesh_class = Name(mesh);
        char extra[96] = "";
        if (mesh && std::strstr(mesh_class, "RegularSkinned"))
            std::snprintf(extra, sizeof(extra), ", deformer %u, ziva %p, skeleton %p", Read<std::uint32_t>(mesh, 0x74),
                          Ptr(mesh, 0xA8), Ptr(mesh, 0x60));
        LOG("[probe]   part %u: flags 0x%02X, %s, mesh %p %s, loaded %s%s", i, Read<std::uint8_t>(part, 0x138), Name(pres),
            mesh, mesh_class, (Read<std::uint16_t>(mesh, 0x42) & 0x8000) ? "yes" : "no", extra);
    }
}

namespace {

std::string Short(const void* p) {
    std::string s = Name(p);
    if (s.rfind(".?AV", 0) == 0) s = s.substr(4);
    if (s.size() > 2 && s.compare(s.size() - 2, 2, "@@") == 0) s.resize(s.size() - 2);
    return s;
}

// The entity and its child entities (first child +0x88, next sibling +0x90), depth first.
void WalkTree(void* e, int depth, std::vector<void*>& out) {
    if (!e || out.size() >= 256) return;
    out.push_back(e);
    if (depth >= 6) return;
    void* c = Ptr(e, 0x88);
    for (int n = 0; c && n < 128; ++n, c = Ptr(c, 0x90)) WalkTree(c, depth + 1, out);
}

std::vector<void*> ComponentsOf(void* e) {
    std::vector<void*> out;
    const auto n = Read<std::uint32_t>(e, 0xA0);
    const char* comps = static_cast<const char*>(Ptr(e, 0xA8));
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) out.push_back(Ptr(comps, i * 8));
    return out;
}

bool LooksPointer(std::uint64_t v) { return v >= 0x10000000000ull && v < 0x800000000000ull; }

// The 8-byte words of a and b that differ (both pointers: skipped), at most `max` lines.
void DiffWords(const char* label, const void* a, const void* b, std::size_t size, int max) {
    if (!a || !b) return;
    int shown = 0, total = 0;
    for (std::size_t off = 0; off < size; off += 8) {
        std::uint64_t va = 0, vb = 0;
        if (!game::ReadMemory(static_cast<const char*>(a) + off, &va, 8) ||
            !game::ReadMemory(static_cast<const char*>(b) + off, &vb, 8))
            break;
        if (va == vb || (LooksPointer(va) && LooksPointer(vb))) continue;
        ++total;
        if (shown++ < max) {
            float fa[2], fb[2];
            std::memcpy(fa, &va, 8);
            std::memcpy(fb, &vb, 8);
            LOG("[parts]     %s +0x%zX: you %016llX, body %016llX (floats %g %g / %g %g)", label, off,
                static_cast<unsigned long long>(va), static_cast<unsigned long long>(vb), fa[0], fa[1], fb[0], fb[1]);
        }
    }
    LOG("[parts]     %s: %d words differ in 0x%zX bytes", label, total, size);
}

// GraphAnimationManager variables (+0x50 count, +0x58 entries of 0x40: +0 name, +0xD type, +0x20 value) that differ.
void DiffVars(const void* am_a, const void* am_b) {
    const auto n = Read<std::uint32_t>(am_a, 0x50);
    const char* ea = static_cast<const char*>(Ptr(am_a, 0x58));
    const char* eb = static_cast<const char*>(Ptr(am_b, 0x58));
    if (!ea || !eb || n != Read<std::uint32_t>(am_b, 0x50) || n > 4096) return;
    int diff = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        float a[4], b[4];
        if (!game::ReadMemory(ea + i * 0x40 + 0x20, a, 16) || !game::ReadMemory(eb + i * 0x40 + 0x20, b, 16)) break;
        const auto type = Read<std::uint8_t>(ea, i * 0x40 + 0xD);
        const std::size_t size = type == 3 ? 16 : type == 0 ? 1 : 4;
        if (std::memcmp(a, b, size) == 0) continue;
        if (diff++ < 16)
            LOG("[parts]     var %u %s (type %u): you %g %g, body %g %g", i, ReadName(Ptr(ea, i * 0x40)).c_str(), type,
                a[0], a[1], b[0], b[1]);
    }
    LOG("[parts]     %d of %u variables differ", diff, n);
}

}  // namespace

void LogParts(void* body, void* local) {
    if (!body || !local) return;
    std::vector<void*> mine, its;
    WalkTree(local, 0, mine);
    WalkTree(body, 0, its);
    std::vector<bool> used(its.size(), false);
    LOG("[parts] F6: your entity and %zu children, the body's and %zu", mine.size() - 1, its.size() - 1);
    for (std::size_t i = 0; i < mine.size(); ++i) {
        void* e = mine[i];
        void* res = Ptr(e, 0x68);
        std::size_t j = 0;
        if (i != 0) {
            const std::string sig = game::PartSignature(e);
            for (j = 1; j < its.size(); ++j)
                if (!used[j] && game::PartSignature(its[j]) == sig) break;
        }
        void* twin = j < its.size() ? its[j] : nullptr;
        if (twin) used[j] = true;
        std::string comps;
        bool interesting = false;
        for (void* c : ComponentsOf(e)) {
            const std::string n = Short(c);
            comps += (comps.empty() ? "" : " ") + n;
            interesting |= n.find("Odradek") != std::string::npos || n.find("Hood") != std::string::npos;
        }
        void* am = game::FindComponent(e, "GraphAnimationManager");
        if (i == 0) comps = "(the player's own: not listed)";
        LOG("[parts]  #%zu %p %s, resource %p %s, parent %p; body's twin %p%s; graph %p (%u vars); components: %s", i, e,
            Short(e).c_str(), res, Short(res).c_str(), Ptr(e, 0x80), twin, twin ? "" : " (NONE)", am,
            Read<std::uint32_t>(am, 0x50), comps.c_str());
        if (!twin) continue;
        void* am_b = game::FindComponent(twin, "GraphAnimationManager");
        if (am && am_b) DiffVars(am, am_b);
        if (!interesting) continue;
        DiffWords("entity", e, twin, 0x300, 20);
        const std::vector<void*> ca = ComponentsOf(e), cb = ComponentsOf(twin);
        for (std::size_t k = 0; k < ca.size() && k < cb.size(); ++k) {
            const std::string n = Short(ca[k]);
            if (n != Short(cb[k]) || (n.find("Odradek") == std::string::npos && n.find("Hood") == std::string::npos))
                continue;
            DiffWords(n.c_str(), ca[k], cb[k], 0x400, 40);
        }
    }
    for (std::size_t j = 1; j < its.size(); ++j)
        if (!used[j])
            LOG("[parts]  body-only child %p %s, resource %p %s", its[j], Short(its[j]).c_str(), Ptr(its[j], 0x68),
                Short(Ptr(its[j], 0x68)).c_str());
    // The player's own components with Odradek / Hood in the name (same order on both: one resource).
    const std::vector<void*> ca = ComponentsOf(local), cb = ComponentsOf(body);
    for (std::size_t k = 0; k < ca.size() && k < cb.size(); ++k) {
        const std::string n = Short(ca[k]);
        if (n == Short(cb[k]) && (n.find("Odradek") != std::string::npos || n.find("Hood") != std::string::npos))
            DiffWords(n.c_str(), ca[k], cb[k], 0x400, 40);
    }
    LOG("[parts]  ModelControl (you %p, body %p):", Ptr(local, 0x5720), Ptr(body, 0x5720));
    DiffWords("ModelControl", Ptr(local, 0x5720), Ptr(body, 0x5720), 0x3000, 80);
}

namespace {

// One watched value on both sides: last seen, and how many changes were logged (muted at kMute).
struct Watched {
    std::uint32_t you = 0, body = 0;
    int n_you = 0, n_body = 0;
    bool seen = false;
};
constexpr int kMute = 12, kMaxLines = 2000;

struct OdrWatch {
    void* body = nullptr;
    void* local = nullptr;
    int frames = 0;
    int lines = 0;
    // What is watched, re-found every 300 frames: (label, yours, body's, bytes) regions and graph pairs.
    struct Region {
        std::string label;
        const char* you;
        const char* body;
        std::size_t size;
    };
    std::vector<Region> regions;
    struct Graph {
        std::string label;
        const char* you;
        const char* body;
    };
    std::vector<Graph> graphs;
    std::unordered_map<std::uint64_t, Watched> values;  // (kind << 48) | (index << 24) | offset
    std::unordered_map<std::uint64_t, std::string> var_names;
};
OdrWatch g_odr;

bool Interesting(const std::string& n) {
    return n.find("Odradek") != std::string::npos || n.find("Scan") != std::string::npos ||
           n.find("Sensor") != std::string::npos;
}

void FindWatched(void* body, void* local) {
    g_odr.regions.clear();
    g_odr.graphs.clear();
    std::vector<void*> mine, its;
    WalkTree(local, 0, mine);
    WalkTree(body, 0, its);
    std::vector<bool> used(its.size(), false);
    for (std::size_t i = 0; i < mine.size(); ++i) {
        std::size_t j = 0;
        if (i != 0) {
            const std::string sig = game::PartSignature(mine[i]);
            for (j = 1; j < its.size(); ++j)
                if (!used[j] && game::PartSignature(its[j]) == sig) break;
        }
        void* twin = j < its.size() ? its[j] : nullptr;
        if (twin) used[j] = true;
        char tag[32];
        std::snprintf(tag, sizeof(tag), i == 0 ? "player" : "child%zu", i);
        void* am = game::FindComponent(mine[i], "GraphAnimationManager");
        void* am_b = twin ? game::FindComponent(twin, "GraphAnimationManager") : nullptr;
        if (i == 0 && !am) am = Ptr(mine[i], 0x8A8), am_b = Ptr(twin, 0x8A8);
        if (am) g_odr.graphs.push_back({std::string(tag) + " graph", static_cast<const char*>(am), static_cast<const char*>(am_b)});
        const std::vector<void*> ca = ComponentsOf(mine[i]);
        const std::vector<void*> cb = twin ? ComponentsOf(twin) : std::vector<void*>{};
        for (std::size_t k = 0; k < ca.size(); ++k) {
            const std::string n = Short(ca[k]);
            if (!Interesting(n)) continue;
            void* other = k < cb.size() && Short(cb[k]) == n ? cb[k] : nullptr;
            const char* you = static_cast<const char*>(ca[k]);
            const char* its_c = static_cast<const char*>(other);
            g_odr.regions.push_back({std::string(tag) + " " + n, you, its_c, 0x300});
            if (n == "DSOdradekArmComponent")
                g_odr.regions.push_back({std::string(tag) + " arm shared", static_cast<const char*>(Ptr(you, 0x68)),
                                         static_cast<const char*>(Ptr(its_c, 0x68)), 0x40});
        }
    }
    g_odr.regions.push_back({"your equipment manager", static_cast<const char*>(Ptr(local, 0x5718)), nullptr, 0xC00});
}

void OdrLog(const char* fmt, ...) {
    if (g_odr.lines >= kMaxLines) return;
    if (++g_odr.lines == kMaxLines) {
        LOG("[odr] %d lines: the Odradek watch stops here", kMaxLines);
        return;
    }
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LOG("[odr] %s", buf);
}

// One value on both sides: logs the side(s) that changed since last frame.
void Check(std::uint64_t key, const std::string& label, std::uint32_t you, std::uint32_t body, bool has_body,
           bool is_float) {
    Watched& w = g_odr.values[key];
    if (!w.seen) {
        w.seen = true, w.you = you, w.body = body;
        return;
    }
    auto show = [&](std::uint32_t v) {
        char s[48];
        float f;
        std::memcpy(&f, &v, 4);
        if (is_float) std::snprintf(s, sizeof(s), "%g", f); else std::snprintf(s, sizeof(s), "%X", v);
        return std::string(s);
    };
    if (you != w.you && w.n_you <= kMute) {
        ++w.n_you;
        OdrLog("you  %s: %s -> %s (body %s)%s", label.c_str(), show(w.you).c_str(), show(you).c_str(),
               has_body ? show(body).c_str() : "-", w.n_you > kMute ? " (changes often: muted)" : "");
    }
    if (has_body && body != w.body && w.n_body <= kMute) {
        ++w.n_body;
        OdrLog("body %s: %s -> %s (you %s)%s", label.c_str(), show(w.body).c_str(), show(body).c_str(),
               show(you).c_str(), w.n_body > kMute ? " (changes often: muted)" : "");
    }
    w.you = you, w.body = body;
}

}  // namespace

void WatchOdradek(void* body, void* local) {
    if (!body || !local || g_odr.lines >= kMaxLines) return;
    if (body != g_odr.body || local != g_odr.local) {
        g_odr.body = body, g_odr.local = local, g_odr.frames = 0;
        g_odr.values.clear();
    }
    if (g_odr.frames++ % 300 == 0) {
        FindWatched(body, local);
        if (g_odr.frames == 1) {
            OdrLog("watching %zu regions and %zu graphs (scan now: changes are logged)", g_odr.regions.size(),
                   g_odr.graphs.size());
            for (const auto& r : g_odr.regions) OdrLog("  %s: yours %p, body's %p", r.label.c_str(), r.you, r.body);
            for (const auto& g : g_odr.graphs) OdrLog("  %s: yours %p, body's %p", g.label.c_str(), g.you, g.body);
        }
    }
    for (std::size_t r = 0; r < g_odr.regions.size(); ++r) {
        const auto& reg = g_odr.regions[r];
        if (!reg.you) continue;
        std::uint32_t a[0x300], b[0x300] = {};
        const std::size_t words = reg.size / 4;
        if (!game::ReadMemory(reg.you, a, words * 4)) continue;
        const bool has_body = reg.body && game::ReadMemory(reg.body, b, words * 4);
        for (std::size_t w = 0; w < words; ++w) {
            char label[160];
            std::snprintf(label, sizeof(label), "%s+0x%zX", reg.label.c_str(), w * 4);
            const std::uint64_t key = (1ull << 48) | (static_cast<std::uint64_t>(r) << 24) | (w * 4);
            // Skip the label build when nothing changed (the common case).
            auto it = g_odr.values.find(key);
            if (it != g_odr.values.end() && it->second.you == a[w] && it->second.body == b[w]) continue;
            Check(key, label, a[w], b[w], has_body, false);
        }
    }
    for (std::size_t g = 0; g < g_odr.graphs.size(); ++g) {
        const auto& gr = g_odr.graphs[g];
        const auto n = Read<std::uint32_t>(gr.you, 0x50);
        const char* ea = static_cast<const char*>(Ptr(gr.you, 0x58));
        const char* eb = static_cast<const char*>(Ptr(gr.body, 0x58));
        const bool has_body = eb && Read<std::uint32_t>(gr.body, 0x50) == n;
        if (!ea || n > 4096) continue;
        for (std::uint32_t i = 0; i < n; ++i) {
            std::uint32_t va = 0, vb = 0;
            if (!game::ReadMemory(ea + i * 0x40 + 0x20, &va, 4)) break;
            if (has_body) game::ReadMemory(eb + i * 0x40 + 0x20, &vb, 4);
            const std::uint64_t key = (2ull << 48) | (static_cast<std::uint64_t>(g) << 24) | i;
            auto it = g_odr.values.find(key);
            if (it != g_odr.values.end() && it->second.you == va && it->second.body == vb) continue;
            const auto type = Read<std::uint8_t>(ea, i * 0x40 + 0xD);
            std::string& name = g_odr.var_names[key];
            if (name.empty()) name = gr.label + " var " + ReadName(Ptr(ea, i * 0x40));
            Check(key, name, va, vb, has_body, type == 2 || type == 3);
        }
    }
}

namespace {

using LoadFlagsFn = std::uint32_t(__fastcall*)(void* gm, void* rdx);
LoadFlagsFn g_load_flags_orig = nullptr;
volatile std::uint32_t g_load_flags_last = 0xFFFFFFFFu;
volatile long g_load_flags_lines = 0;

std::uint32_t __fastcall LoadFlagsDetour(void* gm, void* rdx) {
    const std::uint32_t r = g_load_flags_orig(gm, rdx);
    if (r != g_load_flags_last) {
        g_load_flags_last = r;
        if (_InterlockedIncrement(&g_load_flags_lines) <= 300)
            LOG("[load] load-request flags %X (GameModule +0x4CC %X, finish step %u)", r, Read<std::uint32_t>(gm, 0x4CC),
                Read<std::uint32_t>(gm, 0x4F8));
    }
    return r;
}

}  // namespace

bool InstallLoadWatch() {
    if (!game::Get().load_flags) {
        LOG("[load] address missing: what a load waits for is not logged");
        return false;
    }
    return hooks::Create("load_flags", game::Get().load_flags, &LoadFlagsDetour, &g_load_flags_orig);
}

namespace {

// A streaming strategy's own answer to "are you done" (virtual +0x58), as the game asks it every frame (0x26D43B0).
// -1 if it could not be asked. Apart from the lock it takes and gives back, it only reads.
int StrategyDone(void* strategy) {
    void* fn = Ptr(Ptr(strategy, 0), 0x58);
    if (!fn) return -1;
    __try {
        return reinterpret_cast<bool(__fastcall*)(void*)>(fn)(strategy) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Whether a streaming node (a ref's first word) has its object in.
bool NodeLoaded(const void* node) {
    return node && Ptr(Ptr(node, 0), 0x20) && (Read<std::uint64_t>(node, 8) >> 59 & 1);
}

// What load flag 0x2400 waits for (docs/re/teleport-loading-hang.md): every world streaming strategy's "done".
void LogStreamingGate(const void* strategies, const void* activation) {
    const auto n = Read<std::uint32_t>(strategies, 0x440);
    const void* list = Ptr(strategies, 0x448);
    const auto points = Read<std::uint32_t>(strategies, 0x18);
    const void* point = points ? Ptr(strategies, 0x20) : nullptr;
    const auto active = Read<std::uint32_t>(activation, 0xAA0);
    LOG("[load]   streaming: done +0x459 %u, +0x458 %u; centre points %u, first %.1f %.1f %.1f; activation: queued %u, active %u, "
        "mode %u (1 = paused), flags %X",
        Read<std::uint8_t>(strategies, 0x459), Read<std::uint8_t>(strategies, 0x458), points, Read<double>(point, 0),
        Read<double>(point, 8), Read<double>(point, 16), Read<std::uint32_t>(activation, 0x30), active,
        Read<std::uint32_t>(activation, 0x90), Read<std::uint32_t>(activation, 0x98));
    for (std::uint32_t i = 0; i < active && i < 4; ++i) {  // its slots: 0x80 bytes each from +0xA0
        const std::size_t slot = 0xA0 + std::size_t{i} * 0x80;
        const auto items = Read<std::uint32_t>(activation, slot + 0x10);
        const void* item = Ptr(activation, slot + 0x18);
        std::uint32_t marked = 0;
        for (std::uint32_t k = 0; k < items && k < 4096; ++k) marked += Read<std::uint8_t>(item, k * std::size_t{0x28} + 9) != 0;
        LOG("[load]   activation slot %u: kind %u, bytes +8 %08X, %u item(s), %u with +9 set", i,
            Read<std::uint32_t>(activation, slot), Read<std::uint32_t>(activation, slot + 8), items, marked);
    }
    for (std::uint32_t i = 0; list && i < n && i < 32; ++i) {
        void* s = Ptr(list, i * std::size_t{8});
        const std::string name = Name(s);
        if (name.find("StreamingStrategyInstance") == std::string::npos) continue;
        const int done = StrategyDone(s);
        if (done == 1) continue;
        LOG("[load]   not done: strategy %u %p %s (answer %d), bytes +0x30 %08X", i, s, name.c_str(), done,
            Read<std::uint32_t>(s, 0x30));
        const void* tiles = name.find("DSTileBased") != std::string::npos ? Ptr(s, 0x28) : s;  // it wraps another
        if (std::string(Name(tiles)).find("TileBased") == std::string::npos) continue;
        const auto count = Read<std::uint32_t>(tiles, 0x90);
        const auto refs = Read<std::uint32_t>(tiles, 0x164);
        const void* ref = Ptr(tiles, 0x158);
        std::uint32_t states[8] = {}, refs_out = 0;
        for (std::uint32_t k = 0; k < refs && k < 65536; ++k)
            refs_out += Read<std::uint32_t>(ref, k * std::size_t{0x20} + 0x18) && !NodeLoaded(Ptr(ref, k * std::size_t{0x20} + 0x10));
        int lines = 0;
        for (std::uint32_t k = 0; k < count && k < 4096; ++k) {
            const void* tile = Ptr(Ptr(tiles, 0x98), k * std::size_t{8});
            const std::size_t lod = 0x10 + std::size_t{Read<std::uint32_t>(tile, 0xC) & 1} * 0x20;
            const auto state = Read<std::uint8_t>(tile, lod + 0x18);
            ++states[state & 7];
            if (state == 3 || ++lines > 8) continue;
            const void* res = Ptr(tile, 0);
            const void* level = Ptr(tile, lod + 0x10);
            const void* node = Ptr(level, 0x28);
            const void* entry = Ptr(node, 0);
            LOG("[load]     tile %d %d: state %u (3 = in), level %d, file %016llX%016llX %s, node flags %016llX",
                Read<std::int32_t>(res, 0x20), Read<std::int32_t>(res, 0x24), state,
                level ? Read<std::uint8_t>(level, 0x20) : -1,
                static_cast<unsigned long long>(Read<std::uint64_t>(entry, 0x10)),
                static_cast<unsigned long long>(Read<std::uint64_t>(entry, 0x18)), NodeLoaded(node) ? "loaded" : "NOT loaded",
                static_cast<unsigned long long>(Read<std::uint64_t>(node, 8)));
        }
        LOG("[load]     ready +0xF0 %u; %u tile(s) by state 0-7: %u %u %u %u %u %u %u %u; %u of %u other file(s) not loaded",
            Read<std::uint8_t>(tiles, 0xF0), count, states[0], states[1], states[2], states[3], states[4], states[5],
            states[6], states[7], refs_out, refs);
    }
}

}  // namespace

void LogLoadGates(const char* why) {
    const auto base = reinterpret_cast<const char*>(GetModuleHandleW(nullptr));
    // The game's globals (RVAs) by version.
    struct At { std::size_t gm, bag, mov, env, topo, spawn, cam, byte, streams, stream_gate; };
    static constexpr At kOld{0x619C030, 0x619C6D0, 0x619BCA8, 0x619D678, 0x619D648, 0x619BBA0, 0x619BBF0, 0x619B9CF, 0x61C4560, 0x61C4548};
    static constexpr At kNew{0x623E338, 0x623EA48, 0x623DFA8, 0x623FA08, 0x623F9E0, 0x623DEA0, 0x623DEF0, 0x623DCCF, 0x6266958, 0x6266940};
    const At& at = game::GameBuild() == game::Build::v1_0_48 ? kOld : kNew;
    void* gm_global = game::Get().game_module_global;
    if (!gm_global || static_cast<const char*>(gm_global) != base + at.gm) {
        LOG("[load] %s: another game build: the final-step checks are not read", why);
        return;
    }
    auto glob = [&](std::size_t rva) { return Ptr(base, rva); };
    const void* gm = glob(at.gm);
    const void* bag = glob(at.bag);
    const void* mov = glob(at.mov);
    const void* env = glob(at.env);
    const void* topo = glob(at.topo);
    const void* spawn = glob(at.spawn);
    const void* cam = glob(at.cam);
    LOG("[load] %s: flags %X, gm +0x4CC %X step %u +0x598 %u +0xB88 %u +0xB89 %u +0x581 %u +0x5A0 %p; load byte %u; "
        "baggage +0x121B0 %u +0x12168 %u +0x12178 %u +0x36644 %u +0x24474 %u +0x24498 %u timer %.1f; movable +0x44 %u "
        "+0x60 %u; environment +0x1245E %u; topography +0x80 %.2f / %u +0x84 %u; spawner +0x10 %u +0x98 %u; camera cuts %u",
        why, g_load_flags_last, Read<std::uint32_t>(gm, 0x4CC), Read<std::uint32_t>(gm, 0x4F8),
        Read<std::uint32_t>(gm, 0x598), Read<std::uint8_t>(gm, 0xB88), Read<std::uint8_t>(gm, 0xB89),
        Read<std::uint8_t>(gm, 0x581), Ptr(gm, 0x5A0), Read<std::uint8_t>(base, at.byte),
        Read<std::uint32_t>(bag, 0x121B0), Read<std::uint32_t>(bag, 0x12168), Read<std::uint32_t>(bag, 0x12178),
        Read<std::uint8_t>(bag, 0x36644), Read<std::uint32_t>(bag, 0x24474), Read<std::uint32_t>(bag, 0x24498),
        Read<float>(bag, 0x121A8), Read<std::uint32_t>(mov, 0x44), Read<std::uint32_t>(mov, 0x60),
        Read<std::uint8_t>(env, 0x1245E), Read<float>(topo, 0x80), Read<std::uint32_t>(topo, 0x80),
        Read<std::uint8_t>(topo, 0x84), Read<std::uint32_t>(spawn, 0x10), Read<std::uint32_t>(spawn, 0x98),
        Read<std::uint32_t>(cam, 0x50));
    LogStreamingGate(glob(at.streams), glob(at.stream_gate));
}

void WatchCutsceneSigns(void* local) {
    static void* s_entity = nullptr;
    static std::uint64_t s_flags = 0, s_hide = 0;
    static float s_alpha = -1, s_mesh = -1;
    static int s_lines = 0;
    if (!local || s_lines >= 300) return;
    void* mc = Ptr(local, 0x5720);
    const auto flags = Read<std::uint64_t>(local, 0x98);
    const auto hide = Read<std::uint64_t>(mc, 0x598);
    const auto alpha = Read<float>(mc, 0x2CC8);
    float mesh = -1;
    void* ma = game::FindComponent(local, "DSMeshAlphaComponent");
    if (ma) mesh = Read<float>(ma, 0x78);
    if (local == s_entity && flags == s_flags && hide == s_hide && alpha == s_alpha && mesh == s_mesh) return;
    if (local == s_entity) {
        ++s_lines;
        LOG("[signs] you: flags %llX -> %llX (changed bits %llX), body hide %llX -> %llX, alpha %.2f -> %.2f, mesh alpha "
            "%.2f -> %.2f", static_cast<unsigned long long>(s_flags), static_cast<unsigned long long>(flags),
            static_cast<unsigned long long>(s_flags ^ flags), static_cast<unsigned long long>(s_hide),
            static_cast<unsigned long long>(hide), s_alpha, alpha, s_mesh, mesh);
    }
    s_entity = local, s_flags = flags, s_hide = hide, s_alpha = alpha, s_mesh = mesh;
}

SkeletonSummary SummarizeSkeleton(void* entity) {
    SkeletonSummary s;
    void* model = entity ? game::FindComponent(entity, "SkinnedModel") : nullptr;
    void* skel = model ? Ptr(Ptr(model, 0x30), 0x68) : nullptr;
    SkeletonInfo info;
    if (!skel || !game::IsClass(skel, "Skeleton") || !ReadSkeleton(skel, &info)) return s;
    s.joints = int(info.joints.size());
    for (const std::string& j : info.joints) s.hair += j.find("Hair") != std::string::npos || j.find("hair") != std::string::npos;
    const std::size_t from = info.joints.size() > 28 ? 25 : (info.joints.size() > 3 ? info.joints.size() - 3 : 0);
    for (std::size_t i = from; i < info.joints.size() && i < from + 3; ++i)
        s.sample += (s.sample.empty() ? "" : " ") + (info.joints[i].rfind("JNT_", 0) == 0 ? info.joints[i].substr(4) : info.joints[i]);
    return s;
}

bool SameJoints(const void* a, const void* b, int (*b_of_a)(int)) {
    if (a == b && !b_of_a) return a != nullptr;
    SkeletonInfo x, y;
    if (!ReadSkeleton(a, &x) || !ReadSkeleton(b, &y) || x.joints.empty() || x.joints.size() != y.joints.size()) return false;
    if (!b_of_a) return x.joints == y.joints;
    for (std::size_t k = 0; k < x.joints.size(); ++k) {
        const std::size_t at = std::size_t(b_of_a(int(k)));
        if (at >= y.joints.size() || x.joints[k] != y.joints[at]) return false;
    }
    return true;
}

namespace {
// The names, parents and joints of the skeleton read last: a character's meshes share it.
struct Bones {
    const void* of = nullptr;
    std::vector<std::string> names;
    std::vector<std::int16_t> parents;
};

// OnHead of the mesh, -1 if not read. The offsets are the game's own (docs/re/hair-and-hidden-parts.md).
int MeshOnHead(const void* mesh, Bones& bones, int depth = 0) {
    if (!mesh || depth > 4) return -1;
    if (game::IsClass(mesh, "LodMeshResource")) return Read<std::uint32_t>(mesh, 0x68) ? MeshOnHead(Ptr(Ptr(mesh, 0x70), 0), bones, depth + 1) : -1;
    if (game::IsClass(mesh, "MultiMeshResource")) {
        const auto n = Read<std::uint32_t>(mesh, 0x60);
        const void* list = Ptr(mesh, 0x68);
        int all = -1;
        for (std::uint32_t i = 0; list && i < n && i < 64; ++i) {
            const int one = MeshOnHead(Ptr(list, i * 8), bones, depth + 1);
            if (one == 0) return 0;
            all = (std::max)(all, one);
        }
        return all;
    }
    if (!game::IsClass(mesh, "RegularSkinnedMeshResource")) return -1;
    const void *skeleton = Ptr(mesh, 0x60), *binding = Ptr(mesh, 0x78);
    const auto joints = Read<std::uint32_t>(skeleton, 0x30), n = Read<std::uint32_t>(binding, 0x20);
    const void *joint = Ptr(skeleton, 0x38), *list = Ptr(binding, 0x28);
    if (!joint || !list || !joints || joints > 4096 || !n || n > joints) return -1;
    if (bones.of != skeleton) {
        bones = {skeleton, {}, {}};
        for (std::uint32_t k = 0; k < joints; ++k)
            bones.names.push_back(ReadName(Ptr(joint, k * 0x20 + 0x10))), bones.parents.push_back(Read<std::int16_t>(joint, k * 0x20 + 0x1C, -1));
    }
    std::vector<std::uint16_t> bound(n);
    if (!game::ReadMemory(list, bound.data(), n * sizeof(bound[0]))) return -1;
    return game::OnHead(bones.names, bones.parents, bound);
}
}  // namespace

std::vector<std::pair<int, int>> HeadSwitches(const void* art_resource, int* unread) {
    std::map<std::uint32_t, int> on_head;  // by the part's name hash
    Bones bones;
    const auto part = [&](auto&& self, const void* p, int depth) -> void {
        if (!p || depth > 4) return;
        if (const auto name = Read<std::uint32_t>(p, 0xD0); name && !on_head.contains(name)) on_head[name] = MeshOnHead(Ptr(p, 0x20), bones);
        const void* more = Ptr(p, 0x88);
        for (std::uint32_t i = 0, n = Read<std::uint32_t>(p, 0x80); more && i < n && i < 512; ++i) self(self, Ptr(more, i * 8), depth + 1);
    };
    const auto model = [&](const void* m) {
        for (const std::size_t at : {std::size_t(0x20), std::size_t(0x38)})  // its parts, and those made of them
            if (const void* list = Ptr(m, at + 8))
                for (std::uint32_t i = 0, n = Read<std::uint32_t>(m, at); i < n && i < 1024; ++i) part(part, Ptr(list, i * 8), 0);
    };
    model(Ptr(art_resource, 0x20));
    if (const void* covers = Ptr(art_resource, 0x30))
        for (std::uint32_t i = 0, n = Read<std::uint32_t>(art_resource, 0x28); i < n && i < 256; ++i) model(Ptr(Ptr(covers, i * 8), 0x28));
    for (const std::size_t at : {0x38, 0x40, 0x48, 0x50, 0x58}) model(Ptr(Ptr(art_resource, at), 0x28));  // face, hair, cloths
    std::vector<std::pair<int, int>> found;
    int not_read = 0;
    const void* names = Ptr(art_resource, 0x90);
    for (int i = 0, n = Read<int>(art_resource, 0x88); names && i < n && i < 1024; ++i) {
        const auto it = on_head.find(Read<std::uint32_t>(names, std::size_t(i) * 4));
        if (it == on_head.end() || it->second < 0) ++not_read;
        else if (it->second) found.emplace_back(i, it->second - 1);
    }
    if (unread) *unread = not_read;
    return found;
}

}  // namespace ds2coop::probe
