#include "mod/skinprobe.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "mod/bodyparts.hpp"
#include "mod/castload.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/puppet.hpp"

namespace ds2coop::skinprobe {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

std::string Short(const void* object) {  // ".?AVDSTalkComponent@@" -> "DSTalkComponent"
    std::string n = object ? game::ClassName(object) : "-";
    if (n.rfind(".?AV", 0) == 0) n.erase(0, 4);
    if (n.ends_with("@@")) n.resize(n.size() - 2);
    return n;
}

struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
double Len(V3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

// A place and its three axes.
struct Frame {
    V3 at, axis[3];
};
V3 Into(const Frame& f, V3 d) {  // a direction, seen from the frame
    const auto dot = [&](V3 a) { return a.x * d.x + a.y * d.y + a.z * d.z; };
    return {dot(f.axis[0]), dot(f.axis[1]), dot(f.axis[2])};
}
Frame Into(const Frame& f, const Frame& g) {
    return {Into(f, g.at - f.at), {Into(f, g.axis[0]), Into(f, g.axis[1]), Into(f, g.axis[2])}};
}
Frame FrameOf(const game::WorldTransform& w) {
    Frame f{{w.pos[0], w.pos[1], w.pos[2]}, {}};
    for (int c = 0; c < 3; ++c) f.axis[c] = {w.rot[3 * c], w.rot[3 * c + 1], w.rot[3 * c + 2]};
    return f;
}
double Degrees(const Frame& a, const Frame& b) {
    double t = 0;
    for (int c = 0; c < 3; ++c) t += a.axis[c].x * b.axis[c].x + a.axis[c].y * b.axis[c].y + a.axis[c].z * b.axis[c].z;
    return std::acos(std::clamp((t - 1) / 2, -1.0, 1.0)) * 57.29578;
}

struct Joint {
    std::string name;
    Frame at;  // in the entity's own frame
};

// The model's worked-out joints: slot +0x40, 0x30 bytes each (3 rows of 4, the place in the 4th column); names from the
// skeleton (slot +0x20 -> +0x38, 0x20 bytes each, the name at +0x10), as game.cpp's ModelJointsWorld.
const char* SlotOf(void* model) { return game::FinishedPose(model); }
std::vector<Joint> BodyJoints(void* entity) {
    std::vector<Joint> out;
    const char* slot = SlotOf(game::FindComponent(entity, "SkinnedModel"));
    const char* world = Rd<const char*>(slot, 0x40);
    const char* joints = Rd<const char*>(Rd<void*>(slot, 0x20), 0x38);
    for (int k = 0; world && joints && k < 80; ++k) {
        char name[64] = {};
        const char* s = Rd<const char*>(joints, std::size_t(k) * 0x20 + 0x10);
        float m[12];
        if (!s || !game::ReadMemory(s, name, sizeof(name) - 1) || !game::ReadMemory(world + k * 0x30, m, sizeof(m))) break;
        Joint j{name, {{m[3], m[7], m[11]}, {}}};
        for (int c = 0; c < 3; ++c) {
            const double n = std::sqrt(double(m[c]) * m[c] + double(m[4 + c]) * m[4 + c] + double(m[8 + c]) * m[8 + c]);
            if (n > 0) j.at.axis[c] = {m[c] / n, m[4 + c] / n, m[8 + c] / n};
        }
        out.push_back(j);
    }
    return out;
}

// What a mover asks the game for (+0xD0): a socket's GUID and a matrix on top of it.
struct Socket {
    std::uint8_t guid[16];
    float matrix[16];
};
static_assert(sizeof(Socket) == 80);
using LocateFn = void*(__fastcall*)(void* entity, unsigned zero, const Socket*, game::WorldTransform* out);

bool Locate(void* entity, const Socket& s, game::WorldTransform* out) {
    alignas(32) Socket ask = s;
    alignas(32) std::uint8_t room[128] = {};
    void* fn = game::Get().locate_socket;
    if (!fn) return false;
    __try {
        reinterpret_cast<LocateFn>(fn)(entity, 0, &ask, reinterpret_cast<game::WorldTransform*>(room));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    std::memcpy(out, room, sizeof(*out));
    return true;
}

// The socket seen from the entity itself. Not found: the game answers with the entity's own place, or none at all.
bool SocketOn(void* entity, const Socket& s, Frame* out) {
    game::WorldTransform me{}, at{};
    if (!entity || !game::GetWorldTransform(entity, &me) || !Locate(entity, s, &at)) return false;
    *out = Into(FrameOf(me), FrameOf(at));
    const double d = Len(out->at);
    return d > 0.001 && d < 5;
}

struct Item {
    void* entity;
    void* mover;
};
std::vector<Item> Hung(void* me) {  // straight on you, by a socket
    std::vector<Item> out;
    for (void* e = Rd<void*>(me, 0x88); e && out.size() < 128; e = Rd<void*>(e, 0x90)) {
        void* mover = Rd<void*>(e, 0xC0);
        if (mover && std::strstr(game::ClassName(mover), "AttachToHelperMover")) out.push_back({e, mover});
    }
    return out;
}

void LogSockets(void* me, void* skin) {
    const std::vector<Joint> mine = BodyJoints(me), its = BodyJoints(skin);
    const std::vector<Item> items = Hung(me);
    LOG("[sockets] %zu thing(s) on Sam's sockets, %s; his joints read %zu, the character's %zu", items.size(),
        skin ? "wearing a character" : "as himself", mine.size(), its.size());
    if (skin) {
        std::string apart;
        for (std::size_t k = 0; k < mine.size() && k < its.size(); ++k) {
            const double cm = Len(mine[k].at.at - its[k].at.at) * 100;
            char b[96];
            std::snprintf(b, sizeof(b), " %s %.1f", mine[k].name.c_str(), cm);
            if (cm >= 0.5 && mine[k].name.find("_B_") != std::string::npos) apart += b;
        }
        LOG("[sockets] body joints of the character 0.5 cm or more from Sam's (cm):%s", apart.empty() ? " none" : apart.c_str());
    }
    for (const Item& it : items) {
        const Socket s = Rd<Socket>(it.mover, 0xD0);
        char id[33];
        for (int i = 0; i < 16; ++i) std::snprintf(id + 2 * i, 3, "%02X", s.guid[i]);
        const char* slot = "";
        for (int i = 0; i < 19; ++i)
            if (game::EquipmentEntity(me, i) == it.entity) slot = bodyparts::SlotName(i);
        const float* own = nullptr;
        float m[16];
        if (game::ReadMemory(static_cast<char*>(it.mover) + 0x60, m, sizeof(m))) own = m + 12;
        const std::string what = Short(it.entity) + (*slot ? std::string(" ") + slot : "") + " " + castload::Parts(it.entity);
        Frame on_me, on_it;
        const bool have = SocketOn(me, s, &on_me);
        int at = -1;  // the nearest body joint of Sam's
        for (std::size_t k = 0; have && k < mine.size(); ++k)
            if (mine[k].name.find("_B_") != std::string::npos &&
                (at < 0 || Len(mine[k].at.at - on_me.at) < Len(mine[at].at.at - on_me.at)))
                at = int(k);
        if (at < 0) {
            LOG("[sockets] %s: socket %s NOT FOUND on Sam", what.c_str(), id);
            continue;
        }
        const Frame a = Into(mine[at].at, on_me);
        LOG("[sockets] %s: socket %s, %.1f %.1f %.1f cm from Sam's %s; moved by the mod or the game %.1f %.1f %.1f cm", what.c_str(), id,
            a.at.x * 100, a.at.y * 100, a.at.z * 100, mine[at].name.c_str(), own ? own[0] * 100 : 0.f, own ? own[1] * 100 : 0.f,
            own ? own[2] * 100 : 0.f);
        if (!skin) continue;
        if (!SocketOn(skin, s, &on_it) || std::size_t(at) >= its.size()) {
            LOG("[sockets]   the character has NO such socket");
            continue;
        }
        const Frame b = Into(its[at].at, on_it);
        const V3 d = b.at - a.at;
        game::WorldTransform w{}, body{};
        const bool placed = game::GetWorldTransform(it.entity, &w) && game::GetWorldTransform(skin, &body);
        const Frame hangs = Into(on_it, Into(FrameOf(body), FrameOf(w)));
        LOG("[sockets]   on the character %.1f %.1f %.1f cm from its %s: off by %.1f cm and %.0f degrees; the thing itself is %.1f cm and "
            "%.0f degrees from the character's socket", b.at.x * 100, b.at.y * 100, b.at.z * 100, its[at].name.c_str(), Len(d) * 100,
            Degrees(a, b), placed ? Len(hangs.at) * 100 : -1.0, Degrees(Frame{{}, {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}, hangs));
    }
}

std::set<std::string> Components(void* entity) {  // the entity's and its parts'
    std::set<std::string> out;
    std::vector<void*> all{entity};
    puppet::ChildEntities(entity, all);
    for (void* e : all) {
        const auto n = Rd<std::uint32_t>(e, 0xA0);
        const char* c = Rd<const char*>(e, 0xA8);
        for (std::uint32_t i = 0; c && i < n && i < 256; ++i)
            if (void* o = Rd<void*>(c, std::size_t(i) * 8)) out.insert(Short(o));
    }
    return out;
}

void LogLacks(const char* what, const std::set<std::string>& has, const std::set<std::string>& other) {
    std::string s;
    for (const std::string& c : has) {
        if (other.count(c)) continue;
        if (s.size() > 1500) LOG("[body] %s:%s", what, s.c_str()), s.clear();  // a log line holds 2047
        s += " " + c;
    }
    LOG("[body] %s:%s", what, s.empty() ? " nothing more" : s.c_str());
}

// Whether a face moves: the distance between joints next to each other in the list changes when an eyelid or a lip moves,
// and does not when the whole head does. Watched for 10 s.
struct Face {
    void* entity;
    std::string whose;
    int joints;
    std::vector<float> lo, hi;
    int samples = 0;
};
std::vector<Face> g_faces;
unsigned long long g_faces_until = 0;

void WatchFaces(void* root, const char* whose) {
    std::vector<void*> all{root};
    puppet::ChildEntities(root, all);
    for (void* e : all) {
        void* model = Rd<void*>(e, 0xC8);
        void* skel = Rd<void*>(SlotOf(model), 0x20);
        const int n = Rd<std::int32_t>(skel, 0x30);
        const bool skinned = model && game::IsKindOf(model, ".?AVSkinnedModel@@");
        if (game::IsClass(e, "CoverModelEntity") || (skinned && n > 100))
            LOG("[body] %s: %s with a %s, %d joints%s", whose, Short(e).c_str(), Short(model).c_str(), skinned ? n : 0,
                game::EntityHiddenOverride(e) ? ", hidden" : "");
        if (skinned && n > 100 && n <= 2048 && g_faces.size() < 12) g_faces.push_back({e, whose, n, {}, {}});
    }
}

void SampleFaces() {
    static std::vector<float> m;
    for (Face& f : g_faces) {
        if (!game::IsKindOf(f.entity, ".?AVEntity@@")) continue;
        const char* world = Rd<const char*>(SlotOf(Rd<void*>(f.entity, 0xC8)), 0x40);
        m.resize(std::size_t(f.joints) * 12);
        if (!world || !game::ReadMemory(world, m.data(), m.size() * 4)) continue;
        f.lo.resize(f.joints - 1, 1e9f), f.hi.resize(f.joints - 1, -1e9f);
        for (int k = 0; k + 1 < f.joints; ++k) {
            const float *a = &m[k * 12], *b = a + 12;
            const float d = std::hypot(a[3] - b[3], a[7] - b[7], a[11] - b[11]);
            f.lo[k] = std::min(f.lo[k], d), f.hi[k] = std::max(f.hi[k], d);
        }
        ++f.samples;
    }
}

void ReportFaces() {
    for (const Face& f : g_faces) {
        int moved = 0;
        float most = 0;
        for (std::size_t k = 0; k < f.lo.size(); ++k) moved += f.hi[k] - f.lo[k] > 0.0005f, most = std::max(most, f.hi[k] - f.lo[k]);
        LOG("[body] %s: a model of %d joints, %d of them moved against the next one in 10 s (most %.1f mm, %d looks)", f.whose.c_str(),
            f.joints, moved, f.samples ? most * 1000 : 0.f, f.samples);
    }
    g_faces.clear();
}

// Sam's footstep events, and what makes the game leave the marks out (0xE7EA35, 0xE7EA46: two bits of the player state).
std::atomic<void*> g_me{nullptr};
std::atomic<unsigned> g_steps{0};
std::atomic<void*> g_step_state{nullptr};
using FootstepFn = void(__fastcall*)(void* rep, void* msg);
FootstepFn g_footstep = nullptr;
void __fastcall FootstepDetour(void* rep, void* msg) {
    void* const me = g_me.load(std::memory_order_relaxed);
    if (me && Rd<void*>(Rd<void*>(rep, 0x28), 0x78) == me) {
        g_steps.fetch_add(1, std::memory_order_relaxed);
        g_step_state.store(Rd<void*>(rep, 0xE48), std::memory_order_relaxed);
    }
    g_footstep(rep, msg);
}

// The backpack while you move (the owner, 2026-12-24: it bounces on other characters, not on Sam): its height over the 5th joint
// (JNT_C_B_004_Spine) of Sam's body and of the character's, and Sam's joint over the character's, once a frame.
constexpr int kBackJoint = 4;
bool JointWorld(void* entity, V3* out) {
    const char* world = Rd<const char*>(SlotOf(Rd<void*>(entity, 0xC8)), 0x40);
    float m[12];
    game::WorldTransform w{};
    if (!world || !game::ReadMemory(world + kBackJoint * 0x30, m, sizeof(m)) || !game::GetWorldTransform(entity, &w)) return false;
    const auto at = [&](int i) { return w.pos[i] + w.rot[i] * m[3] + w.rot[3 + i] * m[7] + w.rot[6 + i] * m[11]; };
    *out = {at(0), at(1), at(2)};
    return true;
}
struct Swing {
    double lo = 1e9, hi = -1e9, last = 0, steps = 0;
    int n = 0;
    void Add(double v) {
        if (n++) steps += std::fabs(v - last);
        lo = std::min(lo, v), hi = std::max(hi, v), last = v;
    }
    double Range() const { return n ? (hi - lo) * 1000 : 0; }
    double Step() const { return n > 1 ? steps / (n - 1) * 1000 : 0; }
};
void SampleBounce(void* me, void* skin, unsigned long long now) {
    static Swing s_on_me, s_on_skin, s_bodies;
    static void *s_skin = nullptr, *s_pack = nullptr;
    static unsigned long long s_look = 0;
    static V3 s_at;
    static int s_lines = 0;
    if (s_lines >= 60) return;
    if (skin != s_skin) s_on_me = s_on_skin = s_bodies = {}, s_skin = skin;
    if (now - s_look >= 1000) {
        s_look = now, s_pack = nullptr;
        for (const Item& it : Hung(me))
            if (game::FindComponent(it.entity, "DSBackpackComponent")) s_pack = it.entity;
    }
    game::WorldTransform w{}, p{};
    if (!s_pack || !game::IsKindOf(s_pack, ".?AVEntity@@") || !game::GetWorldTransform(me, &w) || !game::GetWorldTransform(s_pack, &p)) return;
    const V3 at{w.pos[0], w.pos[1], w.pos[2]};
    const double moved = Len(at - s_at);
    s_at = at;
    V3 mine, its;
    if (moved < 0.005 || moved > 1 || !JointWorld(me, &mine) || (skin && !JointWorld(skin, &its))) return;
    s_on_me.Add(p.pos[2] - mine.z);
    if (skin) s_on_skin.Add(p.pos[2] - its.z), s_bodies.Add(mine.z - its.z);
    if (s_on_me.n < 400) return;
    ++s_lines;
    if (skin)
        LOG("[bounce] wearing a character, %d frames moving (mm, range and mean step a frame): backpack over Sam's back %.0f, %.1f; over the "
            "character's back %.0f, %.1f; Sam's back over the character's %.0f, %.1f", s_on_me.n, s_on_me.Range(), s_on_me.Step(),
            s_on_skin.Range(), s_on_skin.Step(), s_bodies.Range(), s_bodies.Step());
    else
        LOG("[bounce] as himself, %d frames moving (mm, range and mean step a frame): backpack over Sam's back %.0f, %.1f", s_on_me.n,
            s_on_me.Range(), s_on_me.Step());
    s_on_me = s_on_skin = s_bodies = {};
}

// The values set on a model (entity+0xD8 -> +0xA0; the list is described in gearlights.cpp). Wetness is one that every character's
// materials have; who sets it, and whether it shows, is not known (docs/re/skin-gaps.md, #16).
constexpr std::uint32_t kWetness = 0x54E8F071;
std::atomic<float> g_wet{-1.f};

void* ArtOf(void* entity) {
    void* art = Rd<void*>(entity, 0xD8);
    return art && Rd<void*>(art, 0x48) == entity ? art : nullptr;
}

// "not set" or the lowest and highest set, then the names of all values set. `whole`: the one set on the whole model, or -1.
std::string Wetness(void* entity, float* whole) {
    void* values = Rd<void*>(ArtOf(entity), 0xA0);
    const int n = std::clamp(Rd<int>(values, 0x50), 0, 1024);
    const char* e = Rd<const char*>(values, 0x58);
    std::set<std::uint32_t> names;
    float lo = 0, hi = 0;
    int parts = 0;
    *whole = -1.f;
    for (int i = 0; e && i < n; ++i, e += 0x28) {
        const std::uint32_t name = Rd<std::uint32_t>(e, 4);
        names.insert(name);
        if (name != kWetness) continue;
        const float v = Rd<float>(e, 0xC);
        if (!Rd<std::uint32_t>(e, 0)) *whole = v;
        lo = parts ? (std::min)(lo, v) : v, hi = parts ? (std::max)(hi, v) : v, ++parts;
    }
    char text[64] = "not set";
    if (parts) std::snprintf(text, sizeof(text), "set, %.1f to %.1f in %d place(s)", lo, hi, parts);
    std::string out = std::string(text) + " (values set:";
    for (const std::uint32_t name : names) std::snprintf(text, sizeof(text), " %08X", name), out += text;
    return out + (names.empty() ? " none)" : ")");
}

bool SetWetness(void* entity, void* art, float value) {
    using AddFn = void(__fastcall*)(void* art, const std::uint32_t* name, const void* value, std::uint32_t kind, const std::uint32_t* part);
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);  // the game sets them under it
    const std::uint32_t name = kWetness, part = 0;  // 0: the whole model
    bool ok = false;
    EnterCriticalSection(lock);
    __try {
        reinterpret_cast<AddFn>(game::Get().art_value_add)(art, &name, &value, 1, &part);  // 1: one float
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LeaveCriticalSection(lock);
    return ok;
}

void WetnessTick(void* me, void* skin, unsigned long long now) {
    static unsigned long long s_next = 0;
    if (!skin || now < s_next) return;
    s_next = now + 500;
    static bool s_failed = false;
    static void* s_set_on = nullptr;  // the model the test gave a value
    float mine = -1.f, its = -1.f;
    const std::string sam = Wetness(me, &mine);
    std::string character = Wetness(skin, &its);
    const float test = g_wet.load();
    void* art = ArtOf(skin);
    if (art && game::Get().art_value_add && !s_failed && (test >= 0 || s_set_on == art)) {
        const float want = (std::max)(test, 0.f);  // off again: dry
        if (its != want) {
            s_failed = !SetWetness(skin, art, want);
            character = Wetness(skin, &its);
            LOG("[cast] wetness test: %.2f given to the character: %s", want, s_failed ? "failed, off until the game is started again" : its == want ? "it has it" : "it did NOT take it");
        }
        s_set_on = test >= 0 ? art : nullptr;
    }
    static std::string s_said;
    static int s_lines = 0;
    const std::string said = "Sam " + sam + ", character " + character;
    if (said == s_said || s_lines >= 80) return;
    s_said = said, ++s_lines;
    LOG("[cast] wetness: %s", said.c_str());
}

}  // namespace

float WetTest() { return g_wet.load(); }
void SetWetTest(float value) { g_wet.store(value); }

void Install() {
    const game::Addresses& a = game::Get();
    const bool steps = a.footstep_event && hooks::Create("footstep_event", a.footstep_event, &FootstepDetour, &g_footstep);
    LOG("[body] log of what a worn character lacks: sockets %s, footsteps %s", a.locate_socket ? "ready" : "address missing",
        steps ? "ready" : "address missing");
}

void Tick(void* me, unsigned long long now) {
    const game::GameState state = game::ReadGameState();
    void* skin = castload::WornEntity();
    if (!me || state.loading || state.cutscene || game::PrivateRoom(state) || (skin && !game::IsKindOf(skin, ".?AVEntity@@"))) {
        g_me.store(nullptr);
        g_faces.clear();
        return;
    }
    g_me.store(me);
    SampleBounce(me, skin, now);
    WetnessTick(me, skin, now);
    if (!g_faces.empty()) {
        SampleFaces();
        if (now >= g_faces_until) ReportFaces();
    }
    static unsigned long long s_step_ms = 0, s_look_ms = 0, s_since = 0;
    if (now - s_step_ms >= 30000) {
        s_step_ms = now;
        static int s_lines = 0;
        if (const unsigned n = g_steps.exchange(0); n && s_lines++ < 60) {
            void* st = g_step_state.load();
            LOG("[body] %u footstep event(s) of Sam's in 30 s, %s; marks held back by the player state: %s", n,
                skin ? "wearing a character" : "as himself",
                (Rd<std::uint32_t>(st, 0x5D4) & 0x80000) || (Rd<std::uint8_t>(st, 0x6681) & 0x10) ? "yes" : "no");
        }
    }
    // The sockets: again when the character or what hangs on you changed, once it has been the same for 3 s and you stand.
    if (now - s_look_ms < 500) return;
    s_look_ms = now;
    static std::vector<void*> s_seen;
    static bool s_logged = false;
    static int s_dumps = 0;
    static V3 s_at;
    std::vector<void*> sig{me, skin};
    for (const Item& it : Hung(me)) sig.push_back(it.entity);
    std::sort(sig.begin() + 2, sig.end());
    game::WorldTransform w{};
    if (!game::GetWorldTransform(me, &w)) return;
    const V3 at{w.pos[0], w.pos[1], w.pos[2]};
    if (sig != s_seen || Len(at - s_at) > 0.02) {
        if (sig != s_seen) s_logged = false;
        s_seen = sig, s_since = now, s_at = at;
        return;
    }
    if (s_logged || now - s_since < 3000 || s_dumps >= 25) return;
    s_logged = true, ++s_dumps;
    LogSockets(me, skin);
    static void* s_compared = nullptr;
    static bool s_alone = false;
    if (skin ? skin == s_compared : s_alone) return;
    (skin ? s_compared = skin : nullptr), s_alone |= !skin;
    if (skin) {
        const std::set<std::string> a = Components(me), b = Components(skin);
        LogLacks("Sam has, the character lacks", a, b);
        LogLacks("the character has, Sam lacks", b, a);
    }
    g_faces.clear();
    WatchFaces(me, "Sam");
    if (skin) WatchFaces(skin, "the character");
    g_faces_until = now + 10000;
}

}  // namespace ds2coop::skinprobe
