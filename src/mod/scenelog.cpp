#include "mod/scenelog.hpp"

#include <windows.h>
#include <intrin.h>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "mod/dirt.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/party.hpp"
#include "mod/sceneplay.hpp"
#include "mod/motion.hpp"
#include "mod/outfit.hpp"

namespace ds2coop::scenelog {
namespace {

struct Bit {
    int bit;
    const char* name;
};
constexpr Bit kBits[] = {{3, "PrivateRoom"},     {6, "Cutscene"},        {7, "CutsceneGameContentInvisible"},
                         {19, "Movie"},          {20, "InGameCutscene"}, {21, "InGameCutsceneContentInvisible"},
                         {22, "InGameActing"},   {38, "StayPrivateRoom"}};
constexpr std::uint64_t kSceneMask = (1ull << 6) | (1ull << 7) | (1ull << 19) | (1ull << 20) | (1ull << 21) | (1ull << 22);
constexpr std::uint64_t kRoomMask = (1ull << 3) | (1ull << 38);
constexpr std::uint64_t kAllMask = kSceneMask | kRoomMask;

std::string Names(std::uint64_t bits) {
    std::string s;
    for (const Bit& b : kBits)
        if (bits >> b.bit & 1) s += std::string(s.empty() ? "" : " ") + b.name;
    return s.empty() ? "-" : s;
}

std::uint64_t g_bits = 0;
bool g_bits_known = false;
unsigned long long g_sample_ms = 0, g_scene_start_ms = 0;
game::AnimVars g_prev, g_cur;
double g_prev_pos[3] = {};
bool g_have_prev = false;
int g_samples = 0, g_moving_samples = 0, g_lines = 0;
constexpr int kMaxLines = 2000;

// ---- [stain] ----
using PaintSphereFn = bool(__fastcall*)(void* comp, int sphere, std::uint8_t flag, const float* offset,
                                        std::uint8_t type, int mode, float power, std::uint8_t unused);
PaintSphereFn g_paint = nullptr;
std::atomic<void*> g_my_comp{nullptr};
constexpr int kTypes = 12;
std::atomic<unsigned> g_brushes[kTypes][2];
std::atomic<int> g_power_milli[kTypes][2];  // summed power x1000
std::atomic<unsigned> g_washes[kTypes];
using WashFn = void(__fastcall*)(void* comp, int sphere, int type, std::uint8_t flag);
WashFn g_wash = nullptr;
unsigned long long g_stain_ms = 0;
int g_stain_lines = 0;
const char* const kTypeNames[kTypes] = {"water", "sand", "soot", "mud", "nokill", "blood",
                                        "tar",   "snow", "hand", "fire", "burnt", "11"};

bool __fastcall PaintDetour(void* comp, int sphere, std::uint8_t flag, const float* offset, std::uint8_t type, int mode,
                            float power, std::uint8_t unused) {
    if (comp && comp == g_my_comp.load(std::memory_order_relaxed) && type < kTypes && (mode == 0 || mode == 1)) {
        g_brushes[type][mode].fetch_add(1, std::memory_order_relaxed);
        if (std::isfinite(power)) g_power_milli[type][mode].fetch_add(static_cast<int>(power * 1000), std::memory_order_relaxed);
    }
    return g_paint(comp, sphere, flag, offset, type, mode, power, unused);
}

void __fastcall WashDetour(void* comp, int sphere, int type, std::uint8_t flag) {
    if (comp && comp == g_my_comp.load(std::memory_order_relaxed) && type >= 0 && type < kTypes)
        g_washes[type].fetch_add(1, std::memory_order_relaxed);
    g_wash(comp, sphere, type, flag);
}

void StainTick(void* entity, unsigned long long now) {
    static unsigned long long s_find_ms = 0;
    static void* s_entity = nullptr;
    if (entity != s_entity || now - s_find_ms >= 1000) {
        s_entity = entity, s_find_ms = now;
        g_my_comp.store(entity ? game::FindComponent(entity, "DSPlayerMeshPaintComponent") : nullptr, std::memory_order_relaxed);
    }
    void* comp = g_my_comp.load(std::memory_order_relaxed);
    if (!comp || now - g_stain_ms < 10000 || g_stain_lines >= 400) return;
    g_stain_ms = now;
    std::string line;
    char b[64];
    for (int t = 0; t < kTypes; ++t)
        for (int m = 0; m < 2; ++m) {
            const unsigned n = g_brushes[t][m].exchange(0);
            const int p = g_power_milli[t][m].exchange(0);
            if (n) std::snprintf(b, sizeof(b), " %s %s x%u (power %.2f);", kTypeNames[t], m ? "removed" : "added", n, p / 1000.0), line += b;
        }
    for (int t = 0; t < kTypes; ++t)
        if (const unsigned n = g_washes[t].exchange(0))
            std::snprintf(b, sizeof(b), " %s washed x%u;", kTypeNames[t], n), line += b;
    // The strongest record (type x sphere: +0x4740 + (t * 24 + s) * 0x50) as 20 floats.
    const char* c = static_cast<const char*>(comp);
    int bt = -1, bs = -1;
    float best = 0;
    for (int t = 0; t < kTypes; ++t)
        for (int s = 0; s < 24; ++s) {
            float p = 0;
            game::ReadMemory(c + 0x4740 + (t * 24 + s) * 0x50 + 0xC, &p, 4);
            if (std::isfinite(p) && p > best) best = p, bt = t, bs = s;
        }
    std::string rec;
    if (bt >= 0) {
        float f[20] = {};
        game::ReadMemory(c + 0x4740 + (bt * 24 + bs) * 0x50, f, sizeof(f));
        for (float v : f) std::snprintf(b, sizeof(b), " %g", v), rec += b;
    }
    if (line.empty() && bt < 0) return;
    ++g_stain_lines;
    LOG("[stain] brushes on you in 10 s:%s; strongest record: %s%s", line.empty() ? " none" : line.c_str(),
        bt >= 0 ? (std::string(kTypeNames[bt]) + " sphere " + std::to_string(bs) + ":").c_str() : "none", rec.c_str());
}

// ---- [scene] ----
void Sample(void* entity, unsigned long long now, std::uint64_t bits) {
    game::WorldTransform t{};
    const bool have_pos = game::GetWorldTransform(entity, &t);
    int changed = 0;
    std::string names;
    if (game::ReadAnimVars(entity, &g_cur)) {
        if (g_have_prev && g_prev.hash == g_cur.hash && g_prev.values.size() == g_cur.values.size())
            for (std::size_t i = 0; i < g_cur.values.size(); ++i)
                if (std::memcmp(&g_cur.values[i], &g_prev.values[i], 16) != 0) {
                    ++changed;
                    if (names.size() < 400 && g_cur.types[i] <= 1) {  // bools and ints by name
                        char n[64];
                        game::AnimVarName(g_cur.hash, static_cast<std::uint32_t>(i), n, sizeof(n));
                        int v = 0;
                        std::memcpy(&v, &g_cur.values[i], 4);
                        names += std::string(" ") + n + "=" + std::to_string(v);
                    }
                }
        std::swap(g_prev, g_cur);
    }
    double moved = -1;
    if (have_pos && g_have_prev)
        moved = std::sqrt((t.pos[0] - g_prev_pos[0]) * (t.pos[0] - g_prev_pos[0]) +
                          (t.pos[1] - g_prev_pos[1]) * (t.pos[1] - g_prev_pos[1]) +
                          (t.pos[2] - g_prev_pos[2]) * (t.pos[2] - g_prev_pos[2]));
    if (have_pos) for (int k = 0; k < 3; ++k) g_prev_pos[k] = t.pos[k];
    const bool first = !g_have_prev;
    g_have_prev = true;
    game::Look look;
    const int suit = game::ReadLook(entity, &look) ? look.suit : -1;
    net::Dirt dirt;
    int dirt_sum = -1;
    if (game::ReadDirt(entity, &dirt)) {
        dirt_sum = 0;
        for (auto& row : dirt.level)
            for (std::uint8_t v : row) dirt_sum += v;
    }
    ++g_samples;
    if (changed) ++g_moving_samples;
    if (g_lines >= kMaxLines) return;
    ++g_lines;
    LOG("[scene] %.1f s into [%s]: %s%d animation value(s) changed%s%s; moved %.2f m; suit %d; dirt sum %d",
        (now - g_scene_start_ms) / 1000.0, Names(bits).c_str(), first ? "(first sample) " : "", changed,
        names.empty() ? "" : ":", names.c_str(), moved, suit, dirt_sum);
}

// Asking to skip a scene sets a byte that only the next skippable scene's update reads and clears (0x81EA02): the game
// does not clear it when the scene ended another way, and a later scene is then skipped the moment it starts (#99: the
// guests' first delivery, after skipping the intro). Dropped once it was not used for 3 s and no scene plays.
void DropOldSkip(const game::GameState& gs, unsigned long long now) {
    static unsigned long long s_keep_ms = 0;  // last scene, or when the skip was asked for
    static std::uint8_t s_was = 0;
    auto* request = static_cast<volatile std::uint8_t*>(game::Get().skip_request);
    if (!request) return;
    const std::uint8_t is = *request;
    if (is != s_was) LOG("[scene] skip request %u -> %u (scene %d, loading %d)", s_was, is, gs.cutscene, gs.loading);
    if (is != s_was || gs.cutscene || gs.loading) s_keep_ms = now;
    s_was = is;
    if (!is || now - s_keep_ms < 3000) return;
    *request = s_was = 0;
    LOG("[scene] a skip request left over from an earlier scene was dropped");
}

}  // namespace

// Who asks before a scene starts (docs/re/party-vote.md, 2026-12-22): read only. CanStartCutscene's answer and caller, when
// either changes; every sequence start with its caller and its resource's key. Callers as offsets in DS2.exe.
unsigned Caller(void* ret) {
    static const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    return static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(ret) - base);
}
using CanStartFn = bool(__fastcall*)();
CanStartFn g_can_start = nullptr;
std::atomic<unsigned> g_can_last{0};  // caller << 1 | answer, +1 so 0 is "none yet"
bool __fastcall CanStartDetour() {
    const bool yes = g_can_start();
    const unsigned caller = Caller(_ReturnAddress());
    const unsigned now = (caller << 1 | (yes ? 1u : 0u)) + 1;
    if (g_can_last.exchange(now) != now) LOG("[scene] CanStartCutscene -> %s, caller DS2.exe+0x%X", yes ? "yes" : "no", caller);
    return yes;
}
using SeqStartFn = std::uint64_t(__fastcall*)(void*, void*);
SeqStartFn g_seq_start = nullptr;
std::uint64_t __fastcall SeqStartDetour(void* instance, void* arg) {
    const unsigned caller = Caller(_ReturnAddress());
    void* res = nullptr;
    std::uint8_t key[16] = {};
    game::ReadMemory(static_cast<char*>(instance) + 0x58, &res, sizeof(res));
    if (res) game::ReadMemory(static_cast<char*>(res) + 0x10, key, sizeof(key));
    party::NoteSequence(std::to_array(key));
    char hex[33] = {};
    for (int i = 0; i < 16; ++i) std::snprintf(hex + i * 2, 3, "%02X", key[i]);
    void* const node = sceneplay::StartNode(instance, arg);
    LOG("[scene] sequence start %s (%s, resource %s), caller DS2.exe+0x%X%s", hex, game::ClassName(instance),
        res ? game::ClassName(res) : "-", caller, node != arg ? ", at the cutscene joined" : "");
    return g_seq_start(instance, node);
}

void Install() {
    const auto& a = game::Get();
    LOG("[scene] start watch: CanStartCutscene %s, sequence start %s",
        a.scene_can_start && hooks::Create("scene_can_start", reinterpret_cast<CanStartFn>(a.scene_can_start), &CanStartDetour,
                                           &g_can_start) ? "made" : "not made",
        a.scene_sequence_start && hooks::Create("scene_sequence_start", reinterpret_cast<SeqStartFn>(a.scene_sequence_start),
                                                &SeqStartDetour, &g_seq_start) ? "made" : "not made");
    const bool ok = a.paint_sphere &&
                    hooks::Create("paint_sphere", reinterpret_cast<PaintSphereFn>(a.paint_sphere), &PaintDetour, &g_paint);
    LOG("[stain] brush watch %s", ok ? "made" : "not made (address missing)");
    const bool wok = a.paint_wash && hooks::Create("paint_wash", reinterpret_cast<WashFn>(a.paint_wash), &WashDetour, &g_wash);
    LOG("[stain] wash watch %s", wok ? "made" : "not made (address missing)");
}

void Tick(void* entity, unsigned long long now) {
    StainTick(entity, now);
    const game::GameState gs = game::ReadGameState();
    if (!gs.known) return;
    DropOldSkip(gs, now);
    const std::uint64_t bits = gs.lo & kAllMask;
    if (!g_bits_known || bits != g_bits) {
        const std::uint64_t on = bits & ~g_bits, off = g_bits & ~bits;
        if (g_bits_known && g_lines < kMaxLines) {
            ++g_lines;
            LOG("[scene] state: on [%s], off [%s]; now [%s]", Names(on).c_str(), Names(off).c_str(), Names(bits).c_str());
        }
        const bool was = (g_bits & kAllMask) != 0, is = bits != 0;
        if (!was && is) g_scene_start_ms = now, g_samples = g_moving_samples = 0, g_have_prev = false, g_sample_ms = 0;
        if (was && !is && g_lines < kMaxLines) {
            ++g_lines;
            LOG("[scene] ended after %.1f s: %d of %d sample(s) had animation values changing", (now - g_scene_start_ms) / 1000.0,
                g_moving_samples, g_samples);
        }
        g_bits = bits, g_bits_known = true;
    }
    if (bits && entity && now - g_sample_ms >= 1000) {
        g_sample_ms = now;
        Sample(entity, now, bits);
    }
}

}  // namespace ds2coop::scenelog
