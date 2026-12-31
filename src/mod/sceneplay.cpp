#include "mod/sceneplay.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <utility>

#include "mod/facts.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/sceneplay_rules.hpp"
#include "mod/selfcheck.hpp"
#include "mod/session.hpp"

namespace ds2coop::sceneplay {
namespace {

enum class Ask { none, play, skip, stop, join };

std::mutex g_lock;  // everything the menu shares with the game thread
std::vector<Scene> g_list;
std::string g_status;
Ask g_ask = Ask::none;
// Game thread: a cutscene the game dropped, to be played again; and that the one joined now is such a one.
Retry g_retry;
Key g_lost_key{};
int g_lost_node = -1;
net::SceneSteps g_lost_steps;
bool g_retried = false;
Key g_ask_key{};
int g_ask_node = 0;
net::SceneSteps g_ask_steps;
std::atomic<bool> g_playing{false};
std::atomic<unsigned long long> g_wanted_ms{0};  // when the menu last showed the list

// Game thread only.
Watch g_watch;
Scene g_scene;  // the one asked for
bool g_restart = false;  // g_scene ran already: stopped, to be started once the game has ended it
unsigned long long g_restart_ms = 0;
std::set<Key> g_started;  // every scene started here this run
const void* g_node = nullptr;  // joining a cutscene: the node g_scene starts at; null = its own first one
JoinWatch g_join;  // of g_scene, when it was joined
std::vector<std::pair<Scene, const void*>> g_callers;  // joining: the networks that wait for g_scene, each with its node
std::vector<net::SceneFact> g_facts;  // joining: what the other player's scenes had set
int g_joined_node = -1;  // the node g_scene was joined at
bool g_area = false;  // joining: the other player's hand-in connected an area
std::atomic<bool> g_level_up{false};  // from the start of such scenes to their end
Watched<Key> g_watched;  // g_lock
bool g_broken = false;  // a start or stop faulted: no more this run
std::vector<std::pair<Scene, Rerun>> g_rerun;  // ran before the join: the scene's network and those that wait for it
Scene g_rerun_check;  // started again: looked at a second later
unsigned long long g_rerun_check_ms = 0;

// "Did this terminal connect an area?": the terminal's scenes ask it and go on to the connection scenes (docs/re/area-sync.md).
// The answer is a flag of the open terminal, set by the hand-in's script: a player who joins has neither.
using LevelUpFn = std::uint8_t(__fastcall*)();
LevelUpFn g_level_up_event = nullptr;
std::uint8_t __fastcall LevelUpDetour() {
    const std::uint8_t own = g_level_up_event();
    if (!g_level_up) return own;
    static std::atomic<int> s_logged{0};
    if (s_logged.fetch_add(1) < 60) LOG("[scene] a joined scene asks whether an area was connected: yes (this game's own answer: %u)", own);
    return 1;
}

// The nodes for the next start of these instances (StartNode). The game starts them from its own queue, a frame or so
// later, in the order asked for.
struct StartAt {
    const void* instance;
    const void* node;
    unsigned long long until;
};
std::mutex g_start_lock;
std::vector<StartAt> g_start_at;

void Say(const std::string& text) {
    LOG("[play] %s", text.c_str());
    std::lock_guard<std::mutex> l(g_lock);
    g_status = text;
}

// The manager's list of loaded scenes: count +0x0, array +0x8, the game's own lock +0xA0. Each: +0x58 its resource
// (key +0x10), +0xF0 its entity (world transform +0xE8), and +0x70 (its active nodes), +0x100, +0x108 are set while it
// runs. Most loaded ones run all the time: the game starts them on load and they wait for something to happen.
// False when the game holds the lock now; true with nothing in it when there is no manager.
bool ReadScenes(std::vector<Scene>* out, const double* me, const char** manager_out, std::int32_t* count_out) {
    const char*& manager = *manager_out;
    std::int32_t& n = *count_out;
    void* global = game::Get().scene_manager;
    if (!global || !game::ReadMemory(global, &manager, 8) || !manager) return true;
    auto* lock = reinterpret_cast<SRWLOCK*>(const_cast<char*>(manager) + 0xA0);
    if (!TryAcquireSRWLockExclusive(lock)) return false;
    const char* items = nullptr;
    game::ReadMemory(manager, &n, 4);
    game::ReadMemory(manager + 8, &items, 8);
    for (std::int32_t i = 0; items && i < std::min(n, 4096); ++i) {
        const char *instance = nullptr, *resource = nullptr, *entity = nullptr;
        Scene s;
        if (!game::ReadMemory(items + i * 8, &instance, 8) || !instance || !game::ReadMemory(instance + 0x58, &resource, 8) ||
            !resource || !game::ReadMemory(resource + 0x10, s.key.data(), 16))
            continue;
        s.instance = const_cast<char*>(instance), s.resource = resource, s.mine = g_started.count(s.key) != 0;
        std::uint32_t a = 0;
        std::uint64_t b[2] = {};
        game::ReadMemory(instance + 0x70, &a, 4);
        game::ReadMemory(instance + 0x100, b, 16);
        s.running = a || b[0] || b[1];
        double at[3] = {};
        if (me && game::ReadMemory(instance + 0xF0, &entity, 8) && entity && game::ReadMemory(entity + 0xE8, at, sizeof(at)))
            s.distance = std::hypot(at[0] - me[0], at[1] - me[1], at[2] - me[2]);
        out->push_back(s);
    }
    ReleaseSRWLockExclusive(lock);
    return true;
}

// A scene is a graph of nodes: resource +0x28 their count, +0x30 their pointers. A node that plays a sequence has it at
// +0x20, and the sequence's GameState (+0xC2) and Category (+0xC3) say what it is: GameState 1 = Cutscene, the ones that
// take the camera and set the game's cutscene state. The rest are small scenes of the place.
void ReadKind(Scene* s) {
    const auto* resource = static_cast<const char*>(s->resource);
    std::int32_t nodes = 0;
    const char* list = nullptr;
    std::string kinds;
    if (!game::ReadMemory(resource + 0x28, &nodes, 4) || !game::ReadMemory(resource + 0x30, &list, 8) || !list) return;
    for (std::int32_t i = 0; i < std::min(nodes, 1024); ++i) {
        const char *node = nullptr, *sequence = nullptr;
        std::uint8_t kind[2] = {};
        if (!game::ReadMemory(list + i * 8, &node, 8) || !node || !game::ReadMemory(node + 0x20, &sequence, 8) || !sequence ||
            !game::IsClass(sequence, "SequenceResource") || !game::ReadMemory(sequence + 0xC2, kind, 2))
            continue;
        ++s->sequences, s->cutscenes += kind[0] == 1;
        if (kinds.size() < 200) kinds += " " + std::to_string(kind[0]) + "/" + std::to_string(kind[1]);
    }
    static std::set<Key> s_logged;
    if (s_logged.size() < 1000 && s_logged.insert(s->key).second)
        LOG("[play] scene %s: %d nodes, %d sequences, %d of them cutscenes, %s, %.0f m away; state/category:%s", Hex(s->key).c_str(),
            nodes, s->sequences, s->cutscenes, s->running ? "running" : "not running", s->distance, kinds.c_str());
}

bool Call(void* fn, void* arg) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*)>(fn)(arg);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's own check: 1 it plays that node now, 0 it would pass over it (its skip condition is met), -1 not known. A
// network started at a node passed over has nothing to run: the terminal's scene would be gone (0x48B995).
int NodeMayPlay(void* instance, const char* node) {
    void* fn = game::Get().scene_node_may;
    if (!fn) return -1;
    const void* stand_in[3] = {nullptr, node, instance};  // a node's instance: all that the check reads of it
    __try {
        return reinterpret_cast<bool(__fastcall*)(const void*)>(fn)(stand_in) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Whether the network plays a cutscene: its current sequence (+0x128) or the one being started (+0x148).
bool PlaysCutscene(const void* instance) {
    for (int at : {0x128, 0x148}) {
        const char *sequence = nullptr, *ref = nullptr, *holder = nullptr, *resource = nullptr;
        std::uint8_t kind = 0;
        if (game::ReadMemory(static_cast<const char*>(instance) + at, &sequence, 8) && sequence &&
            game::ReadMemory(sequence - 0x20 + 0x68, &ref, 8) && ref && game::ReadMemory(ref, &holder, 8) && holder &&
            game::ReadMemory(holder + 0x20, &resource, 8) && resource && game::ReadMemory(resource + 0xC2, &kind, 1) && kind == 1)
            return true;
    }
    return false;
}

// The game starts the first instance with the key, so that is the one looked at.
const Scene* Find(const std::vector<Scene>& all, const Key& key) {
    for (const Scene& s : all)
        if (s.key == key) return &s;
    return nullptr;
}

bool StartOne(const Scene& s, const void* node, unsigned long long now) {
    if (node) {
        std::lock_guard<std::mutex> l(g_start_lock);
        g_start_at.push_back({s.instance, node, now + Watch::kStartMs});
    }
    Key arg = s.key;
    return Call(game::Get().scene_start_by_key, arg.data());
}

// The scene first, then who waits for it, inside out: a waiting node takes hold of the network it waits for as it starts,
// and that one must be started by then (0x203A2C0).
void Start(unsigned long long now) {
    if (g_node && !g_facts.empty())
        LOG("[play] %d of %zu facts of the other player's scenes set here", facts::Write(g_facts), g_facts.size());
    bool ok = StartOne(g_scene, g_node, now);
    for (const auto& [scene, node] : g_callers) ok = ok && StartOne(scene, node, now);
    if (!ok) {
        g_broken = true;
        return Say("scene " + Hex(g_scene.key) + ": the start failed in the game. Close it without saving");
    }
    g_watch.Asked(now);
    if (g_node) g_join.Asked(now), g_level_up = g_area;
    g_started.insert(g_scene.key);
    Say("scene " + Hex(g_scene.key) + ": asked for");
}

void Play(const Key& key, const std::vector<Scene>& all, void* entity, unsigned long long now) {
    const std::string name = "scene " + Hex(key);
    const game::GameState gs = game::ReadGameState();
    const char* no = Refusal({gs.known && entity, session::Active(), gs.loading, gs.cutscene, gs.lo});
    const Scene* s = Find(all, key);
    if (g_broken) no = "an earlier start or stop failed in the game";
    else if (!game::Get().scene_start_by_key || !game::Get().scene_stop) no = "this game version is not known";
    else if (g_restart) no = "the last one is still being stopped";
    else if (!no && !s) no = "it is no longer loaded";
    if (no) return Say(name + ": not started, " + no);
    if (g_watch.Busy()) LOG("[play] scene %s is no longer followed", Hex(g_scene.key).c_str());  // many never end
    g_watch = {}, g_join = {}, g_scene = *s, g_node = nullptr, g_callers.clear(), g_facts.clear(), g_level_up = false;
    LOG("[play] %s: %.0f m away, %s", name.c_str(), s->distance, s->running ? "runs already" : "not running");
    if (!s->running) return Start(now);
    if (!Call(game::Get().scene_stop, s->instance)) {
        g_broken = true;
        return Say(name + ": the stop failed in the game. Close it without saving");
    }
    g_restart = true, g_restart_ms = now;
    Say(name + ": stopped, to start it again");
}

const char* NodeAt(const Scene& s, int node) {
    std::int32_t count = 0;
    const char *list = nullptr, *at = nullptr;
    const auto* resource = static_cast<const char*>(s.resource);
    game::ReadMemory(resource + 0x28, &count, 4);
    game::ReadMemory(resource + 0x30, &list, 8);
    if (!list || node < 0 || node >= count || !game::ReadMemory(list + node * 8, &at, 8)) return nullptr;
    return at;
}

// A node that runs another network and waits for its end (SequenceNetworkRequestResumeAndWaitNode, or by its tag).
bool Waits(const void* node) {
    return node && (game::IsClass(node, "SequenceNetworkRequestResumeAndWaitNode") ||
                    game::IsClass(node, "SequenceNetworkRequestResumeByTagAndWaitNode"));
}

// Who waits for a network's end: +0x2D8, set by the waiting node and cleared at that end.
const void* CallerOf(const void* instance) {
    const void* caller = nullptr;
    game::ReadMemory(static_cast<const char*>(instance) + 0x2D8, &caller, 8);
    return caller;
}

// The networks here that are to wait for the scene, up to the first one that cannot: the scene ends quietly there.
void FindCallers(const net::SceneSteps& steps, const std::vector<Scene>& all) {
    const void* waited_for = g_scene.instance;
    for (const net::SceneCaller& c : steps.callers) {
        Key key;
        std::copy(std::begin(c.network), std::end(c.network), key.begin());
        const Scene* s = Find(all, key);
        const char* node = s ? NodeAt(*s, c.node) : nullptr;
        const char* no = nullptr;
        if (!s) no = "it is not loaded here";
        else if (!Waits(node)) no = "that node does not wait for another network here";
        else if (CallerOf(waited_for)) no = "another network waits for the one before it here";
        else if (NodeMayPlay(s->instance, node) != 1) no = "the game would pass over that node here";
        LOG("[play] what follows: network %s, node %d%s%s", Hex(key).c_str(), c.node, no ? ": left out, with those after it: " : "",
            no ? no : s->running ? ", runs" : ", not running");
        if (no) return;
        g_callers.push_back({*s, node});
        waited_for = s->instance;
    }
}

// The node must play a cutscene (the sequence at +0x20, its GameState +0xC2 = 1): the same game data on both sides.
void Join(const Key& key, int node, const net::SceneSteps& steps, const std::vector<Scene>& all, unsigned long long now) {
    const std::string name = "scene " + Hex(key) + ", node " + std::to_string(node);
    const Scene* s = Find(all, key);
    const char *at = s ? NodeAt(*s, node) : nullptr, *sequence = nullptr;
    std::uint8_t kind = 0;
    if (at && game::ReadMemory(at + 0x20, &sequence, 8) && sequence) game::ReadMemory(sequence + 0xC2, &kind, 1);
    const char* no = nullptr;
    if (g_broken) no = "an earlier start or stop failed in the game";
    else if (!game::Get().scene_start_by_key || !game::Get().scene_stop) no = "this game version is not known";
    else if (g_restart) no = "the last one is still being stopped";
    else if (!s) no = "it is not loaded here";
    else if (kind != 1) no = "that node plays no cutscene here";
    else if (const int may = NodeMayPlay(s->instance, at); may != 1)
        no = may ? "the game's own check of that node could not be asked" : "the game would pass over that node here: its skip condition is met";
    if (no) {
        feed::Post("This cutscene cannot play in your game");
        return Say(name + ": not joined, " + no);
    }
    g_watch = {}, g_join = {}, g_scene = *s, g_node = at, g_joined_node = node, g_callers.clear(), g_facts.clear();
    LOG("[play] %s: joining, %.0f m away, %s; the game's own check of the node allows it", name.c_str(), s->distance,
        s->running ? "runs already" : "not running");
    {
        std::lock_guard<std::mutex> l(g_lock);
        g_watched.Joined(key);
    }
    FindCallers(steps, all);
    if (!g_callers.empty()) g_facts = steps.facts;
    g_level_up = false, g_area = !steps.areas.empty();
    g_rerun.clear(), g_rerun_check_ms = 0;
    if (s->running) g_rerun.push_back({*s, {}});
    for (const auto& c : g_callers)
        if (c.first.running) g_rerun.push_back({c.first, {}});
    bool stopping = false;
    const auto stop = [&](const Scene& o) {
        if (!o.running) return true;
        return stopping = true, Call(game::Get().scene_stop, o.instance);
    };
    bool ok = stop(*s);
    for (const auto& c : g_callers) ok = ok && stop(c.first);
    if (!ok) {
        g_broken = true;
        return Say(name + ": the stop failed in the game");
    }
    if (!stopping) return Start(now);
    g_restart = true, g_restart_ms = now;
}

void Restart(const std::vector<Scene>& all, unsigned long long now) {
    const Scene* s = Find(all, g_scene.key);
    const bool same = s && s->instance == g_scene.instance;
    const bool callers = std::all_of(g_callers.begin(), g_callers.end(), [&](const auto& c) {
        const Scene* o = Find(all, c.first.key);
        return o && o->instance == c.first.instance && !o->running;
    });
    if (same && (s->running || !callers) && now - g_restart_ms < 2000) return;
    if (!callers) {
        LOG("[play] a network that would wait for the scene did not stop within 2 s: nothing follows it");
        g_callers.clear(), g_facts.clear();
    }
    g_restart = false;
    if (same && !s->running) return Start(now);
    Say("scene " + Hex(g_scene.key) + (same ? ": the game did not stop it within 2 s" : ": it is no longer loaded"));
}

void Skip() {
    auto* request = static_cast<volatile std::uint8_t*>(game::Get().skip_request);
    if (!g_watch.Running() || !request) return Say("skip: no scene started here is running");
    *request = 1;
    Say("skip asked for, scene " + Hex(g_scene.key));
}

void Stop(const Key& key, const std::vector<Scene>& all) {
    const Scene* s = Find(all, key);
    if (!s || !s->mine || !s->running || g_broken) return Say("stop: scene " + Hex(key) + " was not started here or does not run");
    if (!Call(game::Get().scene_stop, s->instance)) {
        g_broken = true;
        return Say("the stop failed in the game. Close it without saving");
    }
    Say("stopped, scene " + Hex(key));
}

void Follow(const std::vector<Scene>& all, unsigned long long now) {
    const Scene* s = Find(all, g_scene.key);
    const bool running = s && s->instance == g_scene.instance && s->running;
    const bool movie = (game::ReadGameState().lo >> 19 & 1) != 0;
    const std::string name = "scene " + Hex(g_scene.key);
    char text[128];
    for (Event e; (e = g_watch.Step(now, running, movie)) != Event::none;) {
        const double at = g_watch.RunMs() / 1000.0;
        switch (e) {
            case Event::started:
                Say(name + ": started");
                if (g_node) return void(g_watch = {});  // a terminal's scene runs all the time: not followed
                break;
            case Event::not_started: Say(name + ": the game did not start it within 5 s"); break;
            case Event::movie_on:
            case Event::movie_off:
                std::snprintf(text, sizeof(text), ": Movie %s at %.1f s", e == Event::movie_on ? "on" : "off", at);
                Say(name + text);
                break;
            case Event::ended:
                std::snprintf(text, sizeof(text), ": ended after %.1f s, Movie on for %.1f s of it%s", at,
                              g_watch.MovieMs() / 1000.0, s ? "" : " (no longer loaded)");
                Say(name + text);
                break;
            case Event::none: break;
        }
    }
}

// What became of the cutscene joined. Only logged: what ends DS2's cutscene state safely is not known.
void FollowJoin(const std::vector<Scene>& all, unsigned long long now) {
    const Scene* s = Find(all, g_scene.key);
    const bool here = s && s->instance == g_scene.instance;
    const bool mine = here && PlaysCutscene(s->instance);
    const bool any = mine || std::any_of(all.begin(), all.end(), [](const Scene& o) { return o.running && PlaysCutscene(o.instance); });
    const game::GameState gs = game::ReadGameState();
    const char* what = nullptr;
    switch (g_join.Step(now, mine, any, gs.cutscene && !game::PrivateRoom(gs))) {
        case JoinWatch::Event::none: return;
        case JoinWatch::Event::playing:
            what = "its cutscene plays";
            if (g_retried) selfcheck::Auto("scene-retry", true, "the cutscene the game dropped plays now");
            LOG("[scene] %zu of %zu network(s) wait for its end", Callers(g_scene.instance).size(), g_callers.size());
            break;
        case JoinWatch::Event::late:
            what = "NO cutscene of it within 10 s";
            if (g_retried) selfcheck::Auto("scene-retry", false, "the cutscene the game dropped did not play the second time either");
            feed::Post("The cutscene did not start in your game");
            break;
        case JoinWatch::Event::stuck: what = "STUCK: the game is in its cutscene state for 15 s with no cutscene playing"; break;
        case JoinWatch::Event::over:
            what = g_join.Played() ? "over" : "over, it never played";
            if (g_join.Played() && !g_retried) {
                std::lock_guard<std::mutex> l(g_lock);
                g_watched.Over(g_scene.key, g_joined_node);
            }
            break;
    }
    LOG("[scene] joined %s: %s, %.1f s after the start; its network %s, game state %016llX", Hex(g_scene.key).c_str(), what,
        g_join.Ms(now) / 1000.0, !here ? "is gone" : s->running ? "runs" : "does not run", static_cast<unsigned long long>(gs.lo));
}

// A joined scene's network may not run any more after its end (9E3E9375, Villa Libre, 2026-12-30 23:06:48). Nothing starts it but a load:
// the next hand-in at that terminal waited for it for ever (23:07:18). So it is started from its beginning, as on a load.
void RunAgain(const std::vector<Scene>& all, unsigned long long now) {
    if (g_rerun_check_ms && now - g_rerun_check_ms >= 1000) {
        const Scene* s = Find(all, g_rerun_check.key);
        g_rerun_check_ms = 0;
        if (s && s->instance == g_rerun_check.instance)
            selfcheck::Auto("terminal-scene-back", s->running, "network %s did not run after the joined scene: started again, it %s", Hex(s->key).c_str(),
                            s->running ? "runs" : "does NOT run");
    }
    if (g_join.Busy() || g_restart || g_broken) return;
    const game::GameState gs = game::ReadGameState();
    const bool free = gs.known && !gs.loading && !gs.cutscene && !game::PrivateRoom(gs);
    std::erase_if(g_rerun, [&](auto& r) {
        const Scene* s = Find(all, r.first.key);
        if (!s || s->instance != r.first.instance) return true;  // a load: the game started its own
        const Rerun::Next next = r.second.Step(now, s->running, free && !g_rerun_check_ms);
        if (next != Rerun::Next::start) return next == Rerun::Next::done;
        g_rerun_check = *s, g_rerun_check_ms = now;
        if (!StartOne(*s, nullptr, now)) g_broken = true;
        return true;
    });
}

}  // namespace

void Install() {
    void* fn = game::Get().qpid_level_up_event;
    if (!fn || !hooks::Create("qpid_level_up_event", reinterpret_cast<LevelUpFn>(fn), &LevelUpDetour, &g_level_up_event))
        LOG("[scene] who joins a delivery that connects an area does not see its connection: no hook");
}

std::string Hex(const Key& key) {
    char hex[33] = {};
    for (int i = 0; i < 16; ++i) std::snprintf(hex + i * 2, 3, "%02X", key[i]);
    return hex;
}

bool TakeWatched(const Key& key, int node, bool own) {
    std::lock_guard<std::mutex> l(g_lock);
    return g_watched.Take(key, node, own);
}

std::vector<Scene> List() {
    g_wanted_ms = GetTickCount64();
    std::lock_guard<std::mutex> l(g_lock);
    return g_list;
}

void Lost(const Key& key, int node, std::vector<net::SceneCaller> callers) {
    if (node < 0 || !g_retry.Lost(key == g_lost_key && node == g_lost_node, GetTickCount64())) return;
    g_lost_key = key, g_lost_node = node, g_lost_steps = {}, g_lost_steps.callers = std::move(callers);
    LOG("[scene] it is played again: network %s, node %d, %zu network(s) waited for it", Hex(key).c_str(), node, g_lost_steps.callers.size());
}

std::string Status() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_status;
}

bool Playing() { return g_playing; }

void RequestPlay(const Key& key) {
    std::lock_guard<std::mutex> l(g_lock);
    g_ask = Ask::play, g_ask_key = key;
}

void RequestJoin(const Key& key, int node, const net::SceneSteps& steps) {
    std::lock_guard<std::mutex> l(g_lock);
    g_ask = Ask::join, g_ask_key = key, g_ask_node = node, g_ask_steps = steps;
}

// A network's current node is at +0x100, its active ones (count +0x70) at +0x78; a node's own resource is at +8.
std::vector<net::SceneCaller> Callers(const void* instance) {
    std::vector<net::SceneCaller> out;
    for (const void* at = CallerOf(instance); at && out.size() < net::kMaxSceneCallers; at = CallerOf(at)) {
        const auto* network = static_cast<const char*>(at);
        const char *resource = nullptr, *active = nullptr, *nodes = nullptr;
        const void* current = nullptr;
        std::int32_t running = 0, count = 0;
        game::ReadMemory(network + 0x58, &resource, 8);
        game::ReadMemory(network + 0x70, &running, 4);
        game::ReadMemory(network + 0x78, &active, 8);
        game::ReadMemory(network + 0x100, &current, 8);
        const char* node = nullptr;
        for (std::int32_t i = -1; i < std::min(running, 64) && !Waits(node); ++i) {
            const char* one = static_cast<const char*>(current);
            if (i >= 0 && (!active || !game::ReadMemory(active + i * 8, &one, 8))) break;
            node = nullptr;
            if (one) game::ReadMemory(one + 8, &node, 8);
        }
        net::SceneCaller c;
        if (!Waits(node) || !resource || !game::ReadMemory(resource + 0x10, c.network, 16) ||
            !game::ReadMemory(resource + 0x28, &count, 4) || !game::ReadMemory(resource + 0x30, &nodes, 8) || !nodes)
            break;
        std::int32_t index = -1;
        for (std::int32_t i = 0; i < std::min<std::int32_t>(count, net::kMaxSceneNode) && index < 0; ++i) {
            const char* one = nullptr;
            if (game::ReadMemory(nodes + i * 8, &one, 8) && one == node) index = i;
        }
        if (index < 0) break;
        c.node = static_cast<std::uint16_t>(index);
        out.push_back(c);
    }
    return out;
}

void* StartNode(void* instance, void* node) {
    if (node || !instance) return node;
    const unsigned long long now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_start_lock);
    std::erase_if(g_start_at, [&](const StartAt& s) { return now >= s.until; });
    const auto it = std::find_if(g_start_at.begin(), g_start_at.end(), [&](const StartAt& s) { return s.instance == instance; });
    if (it == g_start_at.end()) return node;
    node = const_cast<void*>(it->node);
    g_start_at.erase(it);
    return node;
}

void RequestSkip() {
    std::lock_guard<std::mutex> l(g_lock);
    g_ask = Ask::skip;
}

void RequestStop(const Key& key) {
    std::lock_guard<std::mutex> l(g_lock);
    g_ask = Ask::stop, g_ask_key = key;
}

void Tick(void* entity, unsigned long long now) {
    static unsigned long long s_list_ms = 0;
    Ask ask;
    Key key;
    int node;
    net::SceneSteps steps;
    {
        std::lock_guard<std::mutex> l(g_lock);
        ask = g_ask, key = g_ask_key, node = g_ask_node, steps = g_ask_steps;
    }
    const bool list = GetTickCount64() - g_wanted_ms < 500 && now - s_list_ms >= 1000;
    if (ask == Ask::none && !list && !g_watch.Busy() && !g_restart && !g_join.Busy() && g_rerun.empty() && !g_rerun_check_ms && !g_retry.Waits()) return;
    game::WorldTransform me{};
    const bool have_me = entity && game::ReadMemory(static_cast<char*>(entity) + 0xE8, me.pos, sizeof(me.pos));
    std::vector<Scene> all;
    const char* manager = nullptr;
    std::int32_t count = 0;
    static unsigned s_busy = 0;  // frames in a row the game had the list
    if (!ReadScenes(&all, have_me ? me.pos : nullptr, &manager, &count)) {  // it has the list now: again next frame
        if (++s_busy % 60 == 0) LOG("[play] list: manager %p, the game has held its lock for %u frames", manager, s_busy);
        return;
    }
    if (ask != Ask::none) {
        std::lock_guard<std::mutex> l(g_lock);
        g_ask = Ask::none;
    }
    if (ask == Ask::play) Play(key, all, entity, now);
    if (ask == Ask::join) g_retried = false, Join(key, node, steps, all, now);
    const game::GameState gs = game::ReadGameState();
    if (g_retry.Step(now, entity && gs.known && !gs.loading && !gs.cutscene && !game::PrivateRoom(gs) && !g_join.Busy() && !g_restart) == Retry::Next::play)
        g_retried = true, Join(g_lost_key, g_lost_node, g_lost_steps, all, now);
    if (ask == Ask::skip) Skip();
    if (ask == Ask::stop) Stop(key, all);
    if (g_restart) Restart(all, now);
    if (g_watch.Busy()) Follow(all, now);
    if (g_join.Busy()) {
        FollowJoin(all, now);
        if (!g_join.Busy()) g_level_up = false;
    }
    RunAgain(all, now);
    g_playing = g_watch.Running();
    if (!list) return;
    s_list_ms = now;
    for (Scene& s : all) ReadKind(&s);
    static int s_lines = 0;
    if (s_lines < 600) {
        ++s_lines;
        LOG("[play] list: manager %p, count %d, lock busy %u frame(s), %zu listed, %d of them running, %d with a cutscene",
            manager, count, s_busy, all.size(),
            static_cast<int>(std::count_if(all.begin(), all.end(), [](const Scene& s) { return s.running; })),
            static_cast<int>(std::count_if(all.begin(), all.end(), [](const Scene& s) { return s.cutscenes > 0; })));
    }
    s_busy = 0;
    std::stable_sort(all.begin(), all.end(), [](const Scene& a, const Scene& b) {
        if (a.running != b.running) return b.running;
        return (a.distance < 0 ? 1e18 : a.distance) < (b.distance < 0 ? 1e18 : b.distance);
    });
    std::lock_guard<std::mutex> l(g_lock);
    g_list = std::move(all);
}

}  // namespace ds2coop::sceneplay
