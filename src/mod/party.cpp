#include "mod/party.hpp"
#include "mod/nativehaz.hpp"
#include "mod/rescue.hpp"

#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>

#include "imgui.h"
#include "mod/edition.hpp"
#include "mod/feed.hpp"
#include "mod/files.hpp"
#include "mod/hooks.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/nametag.hpp"
#include "mod/orderlog.hpp"
#include "mod/sceneplay.hpp"
#include "mod/session.hpp"
#include "mod/travel.hpp"

namespace ds2coop::party {
namespace {
using namespace net;
using Ms = unsigned long long;
using Predicate = bool(__fastcall*)(void*);
Predicate original;
std::mutex gate;
struct Local {
    Party state;
    void* event = nullptr;
    Ms seen = 0, enabled = 0;
    SkipLatch latch;
} local;
std::atomic<bool> keep{false};  // KeepScene, for the scene updates on any thread
std::atomic<Ms> skipped_ms{0};  // when a skip was last released or chosen here
std::atomic<bool> withdraw{false}, visible{false}, show{true};

// How the party panel looks (the co-op menu's sliders; the owner, 2026-12-21). Kept in ds2coop-party.txt (files.hpp):
// "show size x y opacity tags" (tags: nametag::Mode). x, y: 0..1 across the screen, the panel's own edge goes with it (1, 0: the top right corner).
struct Look {
    float size = 1, x = 1, y = 0, opacity = 1;
};
std::mutex look_lock;
Look look;  // under look_lock

std::wstring LookFile() { return files::Path(L"ds2coop-party.txt"); }

void ReadLook() {
    std::ifstream f(LookFile());
    int on = 1;
    Look l;
    if (!(f >> on >> l.size >> l.x >> l.y >> l.opacity)) return;
    show = on != 0;
    if (int tags; f >> tags && tags >= nametag::kOff && tags <= nametag::kAlways) nametag::g_mode = tags;
    std::lock_guard lock(look_lock);
    look = l;
}

void SaveLook() {
    Look l;
    {
        std::lock_guard lock(look_lock);
        l = look;
    }
    std::ofstream f(LookFile(), std::ios::trunc);
    f << (show ? 1 : 0) << ' ' << l.size << ' ' << l.x << ' ' << l.y << ' ' << l.opacity << ' ' << nametag::g_mode << '\n';
    LOG("[party] panel: %s, size %.2f, at %.2f %.2f, opacity %.2f, tags %d%s", show ? "shown" : "hidden", l.size, l.x, l.y, l.opacity, nametag::g_mode.load(),
        f ? "" : " (ds2coop-party.txt could not be saved)");
}

template<class T> T Read(const void* p, int offset) {
    T out{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + offset, &out, sizeof(out));
    return out;
}

// Follow the same nested sequence and streaming reference as the update at
// 81E5B8. Include the event start frame so adjacent prompts cannot share votes.
SceneKey Identify(void* instance, void* event) {
    void* owner = Read<void*>(instance, 0x40);
    if (auto* nested = Read<char*>(owner, 0x468)) owner = nested - 0x20;
    auto* ref = Read<void*>(owner, 0x68);
    if (!(Read<std::uint64_t>(ref, 8) & (1ull << 59))) return {};
    auto* resource = Read<void*>(Read<void*>(ref, 0), 0x20);
    auto key = Read<SceneKey>(resource, 0x10);
    if (key == SceneKey{}) return {};
    const auto start = Read<unsigned>(event, 0x20);
    for (int i = 0; i < 4; ++i) key[i] ^= static_cast<std::uint8_t>(start >> (8 * i));
    return key;
}

// The outermost sequence: marks for the whole scene are on it (0x3EDAB0).
char* Outermost(char* sequence) {
    for (int i = 0; i < 16 && sequence; ++i) {
        auto* parent = *reinterpret_cast<char**>(sequence + 0x468);
        if (!parent) break;
        sequence = parent - 0x20;
    }
    return sequence;
}

std::string SequenceName(char* sequence) {
    auto* ref = Read<void*>(sequence, 0x68);
    const auto key = Read<SceneKey>(Read<void*>(Read<void*>(ref, 0), 0x20), 0x10);
    char text[33];
    for (int i = 0; i < 16; ++i) std::snprintf(text + i * 2, 3, "%02X", key[i]);
    return text;
}

// The cutscene started last, to be played again if the game drops it at once (NetworkUpdateDetour).
struct Begun {
    char* network = nullptr;
    SceneKey key{};
    int node = -1;
    std::vector<net::SceneCaller> callers;
} g_begun;

// Which network and node a cutscene comes from: what playing a terminal's scene for the others would need (#99). A node
// (resource +0x30, count +0x28) names its sequence at +0x20; the sequence's +0xC2 is 1 for a cutscene.
// True for one this player has already watched with the others: skipped.
bool NoteCutscene(char* network, char* sequence) {
    auto* ref = Read<void*>(sequence, 0x68);
    auto* resource = Read<char*>(Read<void*>(ref, 0), 0x20);
    if (!resource || Read<std::uint8_t>(resource, 0xC2) != 1) return false;
    auto* from = Read<char*>(network, 0x58);
    auto* nodes = Read<char*>(from, 0x30);
    const int count = Read<int>(from, 0x28);
    int index = -1;
    for (int i = 0; nodes && i < count && i < 1024 && index < 0; ++i)
        if (Read<char*>(Read<char*>(nodes, i * 8), 0x20) == resource) index = i;
    const auto key = Read<SceneKey>(from, 0x10);
    g_begun = {network, key, index, sceneplay::Callers(network)};
    const bool own = orderlog::NoteCutscene(key, index, network);
    const bool again = sceneplay::TakeWatched(key, index, own || !session::PartnerConnected());
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 300)
        LOG("[scene] cutscene %s starts: network %02X%02X%02X%02X, node %d of %d", SequenceName(sequence).c_str(), key[0], key[1],
            key[2], key[3], index, count);
    return again;
}

// Whether the network's next node ([+0x78][0]; the current one is +0x100, one being started +0x108) plays a cutscene. A node instance has its resource
// at +8.
bool CutsceneNext(char* network) {
    if (Read<int>(network, 0x70) <= 0) return false;
    auto* next = Read<char*>(Read<char*>(network, 0x78), 0);
    if (!next || next == Read<char*>(network, 0x100) || next == Read<char*>(network, 0x108)) return false;
    auto* sequence = Read<char*>(Read<char*>(next, 8), 0x20);
    return sequence && game::IsClass(sequence, "SequenceResource") && Read<std::uint8_t>(sequence, 0xC2) == 1;
}

// The long first scene starts for all together (StartsTogether; party-vote.md, end).
constexpr SceneKey kLongScene{0x2C, 0x81, 0xE2, 0x3A, 0xED, 0x3A, 0x11, 0xEC, 0xAE, 0x49, 0x3C, 0x52, 0x82, 0x60, 0xBA, 0xD8};
constexpr SceneKey kNextNetwork{0x7A, 0x9D, 0x1D, 0xC4, 0xF8, 0xDC, 0x40, 0xB9, 0xAF, 0x33, 0x0A, 0x8F, 0xA7, 0x30, 0x97, 0x68};
std::atomic<Ms> wait_since{0}, wait_seen{0}, wait_done{0}, next_started{0};
std::atomic<bool> others_here{false};  // everybody near is at the scene too (Tick)

// The wait that began at `since`: whether this game is ready to start the scene. A start from before the last minute is another save's.
bool Ready(Ms since, Ms now) {
    const Ms next = next_started;
    return ReadyForLongScene(next && next <= now && next + 60000 > since ? static_cast<long long>(now - next) : -1, now - since);
}

// This player is at the long scene: waiting for it and ready, or it has just started. Told to the others.
bool AtLongScene(Ms now) {
    const Ms since = wait_since;
    return (since && now < wait_seen + 500 && Ready(since, now)) || (wait_done && now < wait_done + 3000);
}

// Whether the network's next scene is the long one and it waits for the others.
bool HoldLongScene(char* network) {
    if (!kSharedStory || !session::PartnerConnected() || !CutsceneNext(network)) return false;
    auto* sequence = Read<char*>(Read<char*>(Read<char*>(Read<char*>(network, 0x78), 0), 8), 0x20);
    if (Read<SceneKey>(sequence, 0x10) != kLongScene) return false;
    const Ms now = GetTickCount64();
    if (wait_done && now < wait_done + 5000) return false;  // let go: its files may still be loading
    if (!wait_since || now > wait_seen + 2000) {
        wait_since = now;
        LOG("[scene] the long first scene waits for the others (a scene is %s here)", Read<void*>(network, 0x148) ? "still on" : "not on");
        if (!others_here) feed::Post("The cutscene starts when everyone is here (60 seconds at most)");
    }
    wait_seen = now;
    const Ms waited = now - wait_since;
    if (!Ready(wait_since, now) || !StartsTogether(others_here, waited)) {
        orderlog::NoteSceneWaits();
        return true;
    }
    LOG("[scene] the long first scene starts after %llu ms, %s", waited, others_here ? "together" : "WITHOUT the others");
    wait_done = now, wait_since = 0;
    return false;
}

// The network's update starts its next scene and, when another scene jumped to its end in this frame ([0x619BCE8]+0x120),
// marks the new one skipped (+0x59B at 0x48A9E5): its skip point ends it on its first frame.
using NetworkUpdate = void(__fastcall*)(char*);
NetworkUpdate network_original;
void __fastcall NetworkUpdateDetour(char* network) {
    // As the game itself does while the next scene's files are not loaded: +0x360 set, tried again on the next update.
    if (orderlog::SceneMayWait() && CutsceneNext(network) && orderlog::HoldScene()) {
        network[0x360] = 1;
        return;
    }
    if (HoldLongScene(network)) {
        network[0x360] = 1;
        return;
    }
    auto* const node = *reinterpret_cast<void**>(network + 0x108);
    auto* const before = *reinterpret_cast<char**>(network + 0x148);
    network_original(network);
    auto* const after = *reinterpret_cast<char**>(network + 0x148);
    // A scene gone on the frame after its start, with no skip and no jump logged (public #66, 2026-12-29 19:58:21): what the game says of it.
    static std::atomic<char*> started{nullptr};
    static std::atomic<unsigned long long> started_ms{0};
    if (after && after != before) started = network, started_ms = GetTickCount64();
    else if (started == network && !after && !Read<void*>(network, 0x128) && session::PartnerConnected()) {
        started = nullptr;
        if (const auto ms = GetTickCount64() - started_ms; ms < 1000) {
            LOG("[scene] a scene ended %llu ms after its start: network flags +360 %u, next nodes %d, skip request %u, last skip %llu ms ago, keep %d",
                static_cast<unsigned long long>(ms), Read<std::uint8_t>(network, 0x360), Read<int>(network, 0x70),
                Read<std::uint8_t>(game::Get().skip_request, 0), static_cast<unsigned long long>(GetTickCount64() - skipped_ms.load()), keep.load() ? 1 : 0);
            if (g_begun.network == network && !Read<std::uint8_t>(game::Get().skip_request, 0)) sceneplay::Lost(g_begun.key, g_begun.node, g_begun.callers);
        }
    }
    if (after && after != before && NoteCutscene(network, after - 0x20)) {
        // The mark the game sets itself (0x48A9E5): the scene's skip point ends it on its first frame, and its network goes on.
        if (char* scene = Outermost(after - 0x20)) scene[0x59B] = 1;
        started = nullptr;
        LOG("[scene] %s was already watched with the others: skipped here", SequenceName(after - 0x20).c_str());
        return;
    }
    if (!after || (after == before && node == *reinterpret_cast<void**>(network + 0x108))) return;
    char* scene = Outermost(after - 0x20);
    if (!scene || !scene[0x59B]) return;
    static std::atomic<int> logged{0};
    if (!keep.load(std::memory_order_relaxed)) {
        started = nullptr;
        if (session::PartnerConnected() && logged.fetch_add(1) < 300)
            LOG("[scene] %s is marked skipped and stays so: a skip %llu ms ago, or a load", SequenceName(scene).c_str(),
                static_cast<unsigned long long>(GetTickCount64() - skipped_ms.load()));
        return;
    }
    scene[0x59B] = 0;
    if (logged.fetch_add(1) < 300) LOG("[scene] %s was marked skipped along with the one before it: it plays", SequenceName(scene).c_str());
}

using Jump = std::uint64_t(__fastcall*)(char*, int, std::uint8_t);
Jump jump_original;
std::uint64_t __fastcall JumpDetour(char* sequence, int frame, std::uint8_t c) {
    static std::atomic<int> logged{0};
    if (keep.load(std::memory_order_relaxed) && !Read<void*>(sequence, 0x468) &&
        (frame < 0 || frame >= Read<int>(sequence, 0x33C)) && logged.fetch_add(1) < 300)
        LOG("[scene] %s jumps to its end, from DS2.exe+0x%llX", SequenceName(sequence).c_str(),
            static_cast<Ms>(static_cast<char*>(_ReturnAddress()) - reinterpret_cast<char*>(GetModuleHandleW(nullptr))));
    return jump_original(sequence, frame, c);
}

bool __fastcall Check(void* instance) {
    const bool handled = original(instance);
    const auto& a = game::Get();
    if (handled || _ReturnAddress() != a.skip_return || !session::PartnerConnected() || !ingame::Ready())
        return handled;
    auto* event = Read<void*>(instance, 0x38);
    if (!Read<std::uint8_t>(event, 0x40)) return handled;
    const auto key = Identify(instance, event);
    const auto now = GetTickCount64();
    std::lock_guard lock(gate);
    if (!local.enabled || now > local.enabled + 500) return handled;
    if (key == SceneKey{}) {
        static unsigned missing = 0;
        if (missing++ < 3) LOG("[vote] no sequence resource, leaving native skip alone");
        return handled;
    }
    auto* request = static_cast<volatile char*>(a.skip_request);
    if (local.event != event || local.state.scene != key || now > local.seen + 750) {
        // A request from before this scene is nobody's vote (a skipped intro leaves one, #99).
        if (*request) LOG("[vote] a skip request from before this scene was dropped");
        *request = 0;
        local = {};
        local.enabled = now;
        local.event = event;
        local.state.scene = key;
        LOG("[vote] sequence %02X%02X%02X%02X frame %u", key[0], key[1], key[2], key[3], Read<unsigned>(event, 0x20));
    }
    local.seen = now;
    if (local.latch.Consume(local.state)) {
        // The engine checks this byte immediately after returning. Never arm a
        // future event or synthesize a request that the player didn't make.
        *request = 1;
        skipped_ms = now;
        keep = false;
        LOG("[vote] unanimous, releasing native request");
    } else if (!local.latch.done && *request) {
        *request = 0;
        if (!local.state.vote) {
            static std::uint64_t ticket = (now << 24) ^ GetCurrentProcessId();
            local.state.vote = ++ticket;
            LOG("[vote] voted to skip");
        }
    }
    return handled;
}

// On Skip the scene's pause menu fades the screen out, asks for the skip when that is done, and leaves the screen
// black until the scene jumps. A vote holds the skip back, so the voter sat in the dark. While a vote can run the menu
// gets kind 0: it asks at once, with no fade. Kinds 4 and 5 are the skippable sequences; 1 and 2 fade too, and 5 to 7 s
// of black came with votes in those (2026-12-26 23:12:19) [I].
using MenuUpdate = void*(__fastcall*)(void*, void*, void*, void*);
MenuUpdate menu_original;
void* __fastcall MenuUpdateDetour(void* menu, void* b, void* c, void* d) {
    const auto& a = game::Get();
    bool voting;
    {
        std::lock_guard lock(gate);
        voting = local.state.scene != SceneKey{} && !local.latch.done;
    }
    auto* record = voting && session::PartnerConnected()
                       ? reinterpret_cast<char*(__fastcall*)()>(a.scene_pause_record)() : nullptr;
    const char kind = record ? record[0x28] : 0;
    if (kind != 1 && kind != 2 && kind != 4 && kind != 5) return menu_original(menu, b, c, d);
    auto* request = static_cast<volatile char*>(a.skip_request);
    record[0x28] = 0;
    void* result = menu_original(menu, b, c, d);
    if (!*request) record[0x28] = kind;  // Skip was not chosen in this frame
    else LOG("[vote] Skip chosen: no fade while the others decide (menu kind %d)", kind);
    return result;
}

std::uint8_t Health(void* entity) {
    const auto& a = game::Get();
    static bool fault = false;
    if (fault || !entity || !a.entity_hp || !a.entity_max_hp) return kUnknownHP;
    using Get = float(__fastcall*)(void*);
    __try {
        const float maxHP = reinterpret_cast<Get>(a.entity_max_hp)(entity);
        const float hp = reinterpret_cast<Get>(a.entity_hp)(entity);
        if (std::isfinite(maxHP) && std::isfinite(hp) && maxHP > 0 && hp >= 0 && hp <= maxHP)
            return static_cast<std::uint8_t>(100.0 * hp / maxHP + 0.5);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fault = true;
        LOG("[party] health read fault, disabled for this run");
        return kUnknownHP;
    }
    return kUnknownHP;
}

bool Down(const game::GameState& w) {
    return w.known && (w.lo & ((1ull << 15) | (1ull << 41) | (1ull << 42)));
}

void Probe(const game::GameState& w, const Pose& pose, Ms now) {
    static unsigned last = 0;
    static Ms start = 0;
    static Pose origin;
    static bool moved = false;
    if (!w.known) return;
    const unsigned bits = unsigned((w.lo >> 14) & 3) | unsigned((w.lo >> 41) & 3) << 2 |
                          unsigned(w.hi & 1) << 4;
    if (!bits && !last) return;
    if (!last) {
        start = now;
        origin = pose;
        moved = false;
    }
    const bool located = (pose.flags & origin.flags & Pose::kHasEntity) != 0;
    const double d = located ? std::hypot(pose.pos[0] - origin.pos[0], pose.pos[1] - origin.pos[1],
                                         pose.pos[2] - origin.pos[2]) : -1;
    if (last != bits || (!moved && d > 5)) {
        LOG("[revive] +%llu ms over=%u faint=%u died=%u playerFainted=%u gold=%u loading=%d displacement=%.1f m",
            now - start, bits & 1, bits >> 1 & 1, bits >> 2 & 1, bits >> 3 & 1, bits >> 4, w.loading, d);
        moved |= d > 5;
    }
    last = bits;
}

struct Hud {
    std::array<Party, 4> peers{};
    std::string names[4];
    double metres[4] = {-1,-1,-1,-1};
    int me = 0;
    unsigned connected = 0, fresh = 0;
    Ballot ballot;
};
std::mutex display;
Hud hud;

}  // namespace

void NoteSequence(const SceneKey& key) {
    if (key == kNextNetwork) next_started = GetTickCount64();
}

void Install() {
    ReadLook();
    rescue::Install();
    const auto& a = game::Get();
    if (!a.skip_check || !a.skip_return || !a.skip_request ||
        !hooks::Create("skip_check", a.skip_check, &Check, &original))
        LOG("[vote] unavailable, native skip unchanged");
    else if (!a.scene_pause_update || !a.scene_pause_record ||
             !hooks::Create("scene_pause_update", a.scene_pause_update, &MenuUpdateDetour, &menu_original))
        LOG("[vote] the screen stays black for who votes to skip");
    if (!a.scene_network_update ||
        !hooks::Create("scene_network_update", reinterpret_cast<NetworkUpdate>(a.scene_network_update), &NetworkUpdateDetour, &network_original))
        LOG("[scene] a scene can still be dropped with the one before it");
    if (a.scene_jump) hooks::Create("scene_jump", reinterpret_cast<Jump>(a.scene_jump), &JumpDetour, &jump_original);
}

void Tick(void* entity, const game::GameState& w, const net::Pose& pose, Ms now) {
    Probe(w, pose, now);
    static VoteRound host;
    static Ms last = 0;
    static int previous = -1;
    const int me = session::MyPlayer();
    const bool active = session::PartnerConnected() && me >= 0 && me < 4 && !session::Replaying();
    static bool asked = false;
    if (auto* request = static_cast<volatile char*>(game::Get().skip_request); request && NewSkip(*request != 0, asked)) skipped_ms = now;
    keep = KeepScene(active, !w.known || w.loading, now - skipped_ms.load());
    if (!active || me != previous) {
        rescue::Reset();
        if (previous >= 0) {
            visible = false;
            host = {};
            std::lock_guard lock(gate);
            local = {};
            session::PublishParty({});
        }
        previous = active ? me : -1;
        if (!active) return;
    }
    if (now - last < 50 && !AtLongScene(now)) return;
    last = now;
    Hud h;
    h.me = me;

    h.fresh = h.connected = 1u << me;
    auto& mine = h.peers[me];
    {
        std::lock_guard lock(gate);
        if (!w.known || w.loading || !w.cutscene || !ingame::Ready()) {
            local = {};
        } else {
            // The scene does not run while its pause menu is open: it has not ended, and the vote stands.
            // Nor while another window is in front: the vote was lost, and the skip's black stayed (2026-12-26 23:37:23, 17 s).
            DWORD front = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &front);
            if (local.seen && ((w.lo & (1ull << 30 | 1ull << 2)) || front != GetCurrentProcessId())) local.seen = now;  // SystemPause, PauseMenu
            if (local.seen && now > local.seen + 750) local = {};
            local.enabled = now;
        }
        if (withdraw.exchange(false) && !local.latch.release && local.state.vote) {
            local.state.vote = 0;
            LOG("[vote] withdrawn");
        }
        mine = local.state;
    }
    mine.down = Down(w);
    // Without the menu's renderer this game cannot vote and skips alone: the others do not wait for it.
    mine.cinematic = w.cutscene && ingame::Ready();
    if (AtLongScene(now)) mine.cinematic = true, mine.scene = kLongScene;
    if (pose.flags && !w.cutscene && !w.loading) mine.hp = Health(entity);
    nativehaz::Exposure(pose.flags && !w.cutscene && !w.loading ? entity : nullptr,mine.hp,now);
    for (int i = 0; i < 4; ++i) {
        if (i != me && !session::PlayerConnected(i)) continue;
        h.names[i] = session::DisplayName(i);
        if (i == me) continue;
        h.connected |= 1u << i;
        auto peer = session::ReadParty(i);
        if (peer.status_ms && now <= peer.status_ms + 1250) {
            h.peers[i] = peer.status;
            h.fresh |= 1u << i;
        }
        if (peer.pose_ms && now <= peer.pose_ms + 1250 && pose.flags == Pose::kHasEntity &&
            peer.pose.flags == Pose::kHasEntity)
            h.metres[i] = std::hypot(pose.pos[0] - peer.pose.pos[0], pose.pos[1] - peer.pose.pos[1],
                                     pose.pos[2] - peer.pose.pos[2]);
    }
    static Ms had[4] = {};  // when they were last at the long scene: one who has had it is not waited for
    if (w.loading) std::fill(std::begin(had), std::end(had), 0);
    bool here = true;
    for (int i = 0; i < 4; ++i) {
        if (i == me || !(h.connected & 1u << i)) { had[i] = 0; continue; }
        const session::PartyPeer peer = session::ReadParty(i);
        if (!(peer.pose.flags & Pose::kHasEntity)) had[i] = 0;  // another world since
        if ((h.fresh & 1u << i) && h.peers[i].scene == kLongScene) { had[i] = now; continue; }
        const double metres = orderlog::MetresFrom(i);
        if (!had[i] && metres >= 0 && metres < 200) here = false;
    }
    others_here = here;
    rescue::Tick(entity, w, pose, now, h.peers, h.fresh, h.metres, me);
    h.ballot = Tally(h.peers, h.connected, h.fresh, mine.scene);
    if (me == 0) {
        static Tickets told{};
        mine.commit = host.Update(h.peers, h.connected, h.fresh, now);
        for (int i = 0; i < 4; ++i)
            if (mine.commit[i] && std::exchange(told[i], mine.commit[i]) != mine.commit[i]) LOG("[vote] host approved player %d's skip", i + 1);
    }
    if (Authorized(mine, h.peers[0].commit, me)) {
        std::lock_guard lock(gate);
        if (local.state.vote == mine.vote && local.state.scene == mine.scene) local.latch.release = true;
    }
    session::PublishParty(mine);
    const bool paused = (w.lo & (1ull << 30 | 1ull << 2)) != 0;  // SystemPause, PauseMenu
    const bool draw = !paused && (h.ballot.yes || (show && !w.loading && !w.cutscene && pose.flags));
    if (draw) {
        std::lock_guard lock(display);
        hud = std::move(h);
    }
    visible = draw;
}

bool Visible() { return visible.load() || travel::Visible(); }
void Withdraw() { withdraw = true; }
void Options() {
    int tags = nametag::g_mode;
    if (ImGui::Combo("Scan shows teammates", &tags, "Off\0Glow and name for 10 seconds\0Glow after a scan, name always\0")) nametag::g_mode = tags, SaveLook();
    bool on = show;
    if (ImGui::Checkbox("Party health and distance", &on)) show = on, SaveLook();
    if (!on) return;
    Look l;
    {
        std::lock_guard lock(look_lock);
        l = look;
    }
    ImGui::Indent();
    bool changed = false, done = false;
    float x = l.x * 100, y = l.y * 100, size = l.size * 100, opacity = l.opacity * 100;
    changed |= ImGui::SliderFloat("size (%)##party", &size, 50, 200, "%.0f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::SliderFloat("left / right (%)##party", &x, 0, 100, "%.0f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::SliderFloat("top / bottom (%)##party", &y, 0, 100, "%.0f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    changed |= ImGui::SliderFloat("opacity (%)##party", &opacity, 10, 100, "%.0f");
    done |= ImGui::IsItemDeactivatedAfterEdit();
    if (ImGui::SmallButton("Back to the default##party")) x = 100, y = 0, size = 100, opacity = 100, changed = done = true;
    ImGui::Unindent();
    if (changed) {
        std::lock_guard lock(look_lock);
        look = {size / 100, x / 100, y / 100, opacity / 100};
    }
    if (done) SaveLook();
}

void Draw() {
    travel::Draw();
    rescue::Draw();
    if (!visible) return;
    Hud h;
    {
        std::lock_guard lock(display);
        h = hud;
    }
    const auto& mine = h.peers[h.me];
    const bool vote = h.ballot.yes != 0;
    Look l;
    {
        std::lock_guard lock(look_lock);
        l = look;
    }
    const float f = ImGui::GetFontSize() * l.size, margin = ImGui::GetFontSize();
    const auto size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({margin + l.x * (size.x - 2 * margin), margin * 2 + l.y * (size.y - 3 * margin)}, ImGuiCond_Always,
                            {l.x, l.y});
    ImGui::SetNextWindowBgAlpha(0.76f * l.opacity);
    const auto fade = [&](ImU32 c) {
        return (c & ~IM_COL32_A_MASK) | (ImU32(((c >> IM_COL32_A_SHIFT) & 0xFF) * l.opacity) << IM_COL32_A_SHIFT);
    };
    const auto flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                       ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    const ImU32 orange = fade(IM_COL32(255, 106, 0, 255)), line = fade(IM_COL32(190, 205, 215, 120));
    const float wide = f * 17;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {f * 1.2f, f * 0.8f});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, l.opacity);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(.03f, .04f, .05f, 1));
    if (ImGui::Begin("##party", nullptr, flags)) {
        ImGui::SetWindowFontScale(l.size);
        auto* d = ImGui::GetWindowDrawList();
        const auto p0 = ImGui::GetWindowPos(), sz = ImGui::GetWindowSize();
        d->AddRect(p0, {p0.x + sz.x, p0.y + sz.y}, line);
        d->AddRectFilled(p0, {p0.x + 3, p0.y + sz.y * 0.45f}, orange);
        const auto right = [&](const char* text, ImU32 colour, float y, float edge) {
            d->AddText({edge - ImGui::CalcTextSize(text).x, y}, colour, text);
        };
        const auto top = ImGui::GetCursorScreenPos();
        if (vote) ImGui::Text("[ SKIP SCENE? ]   %u / %u", h.ballot.yes, h.ballot.members);
        else ImGui::TextUnformatted("[ CONNECTION ]");
        right("DS2", line, top.y, top.x + wide);
        ImGui::Dummy({wide, f * 0.2f});
        const auto rule = ImGui::GetCursorScreenPos();
        d->AddLine(rule, {rule.x + wide, rule.y}, line);
        ImGui::Dummy({wide, f * 0.2f});
        for (int i = 0; i < 4; ++i) {
            if (!(h.connected & (1u << i))) continue;
            const auto& p = h.peers[i];
            const bool fresh = (h.fresh & (1u << i)) != 0;
            const bool unknown = !fresh || (p.cinematic && p.scene == SceneKey{});
            if (vote && !unknown && p.scene != mine.scene) continue;
            const auto at = ImGui::GetCursorScreenPos();
            d->AddRectFilled(at, {at.x + 3, at.y + f}, orange);
            ImGui::Indent(f * 0.7f);
            ImGui::Text("%s%s", h.names[i].c_str(), i == h.me ? " (you)" : "");
            ImGui::Unindent(f * 0.7f);
            char side[16] = "";
            ImU32 colour = line;
            if (!fresh || (unknown && vote)) std::snprintf(side, sizeof(side), "waiting");
            else if (vote) std::snprintf(side, sizeof(side), p.vote ? "Yes" : "...");
            else if (p.down) std::snprintf(side, sizeof(side), "DOWN"), colour = orange;
            else if (h.metres[i] >= 0) std::snprintf(side, sizeof(side), "~%.0f m", h.metres[i]);
            right(side, colour, at.y, at.x + wide);
            if (vote) continue;
            const auto bar = ImGui::GetCursorScreenPos();
            const float tall = f * 1.3f;
            const bool known = fresh && p.hp <= 100;
            if (known)
                d->AddRectFilled(bar, {bar.x + wide * p.hp / 100.f, bar.y + tall},
                                 fade(p.hp < 30 ? IM_COL32(200, 60, 30, 220) : IM_COL32(62, 88, 104, 220)));
            d->AddRect(bar, {bar.x + wide, bar.y + tall}, line);
            char label[12] = "...";
            if (known) std::snprintf(label, sizeof(label), "%u%%", unsigned(p.hp));
            right(label, fade(IM_COL32(230, 238, 242, 255)), bar.y + f * 0.15f, bar.x + wide - f * 0.4f);
            ImGui::Dummy({wide, tall + f * 0.2f});
        }
        if (vote) ImGui::TextDisabled("%s", mine.vote ? "Backspace to withdraw" : "Use the game's Skip to vote");
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(4);
}
}  // namespace ds2coop::party
