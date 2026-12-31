#pragma once
// Debug only: starts a scene the game has already loaded around you, by its key (docs/re/play-scene.md). It uses the
// game's own script functions (StartSequenceNetworkWithUUID, SequenceNetworkInstance Stop). A scene can change the
// story and save the game: alone and on a copied save only.
// In co-op the same is used to join the cutscene of another player's hand-in (RequestJoin; docs/re/party-vote.md).
// Requests come from any thread; Tick runs them on the game thread and logs them ([play]).

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "net/scenesteps.hpp"

namespace ds2coop::sceneplay {

using Key = std::array<std::uint8_t, 16>;

struct Scene {
    Key key{};
    void* instance = nullptr;
    const void* resource = nullptr;
    bool running = false;
    bool mine = false;   // started here this run
    int sequences = 0;   // what its nodes play; filled for List() only
    int cutscenes = 0;   // of those, the ones the game treats as cutscenes (they take the camera)
    double distance = -1;  // metres from you; -1 = its place could not be read
};

// Start-up thread, after hooks::Init, before hooks::EnableAll.
void Install();
std::string Hex(const Key& key);
std::vector<Scene> List();   // the loaded scenes, those not running first, then nearest first; refreshed each second while the menu asks for it
std::string Status();        // what the last press did, for the menu
bool Playing();              // the scene started here still runs

void RequestPlay(const Key& key);  // one that runs already is stopped and started again
// Joins a cutscene another player's game plays: node `node` of the scene `key`, which is stopped first when it runs here.
// `steps`: what it goes on to there; the networks that wait for it are put at the same nodes here.
void RequestJoin(const Key& key, int node, const net::SceneSteps& steps);
// Game thread: the game dropped this cutscene as it started (party.cpp). It is played again, once, with `callers` (as Callers) waiting for it.
void Lost(const Key& key, int node, std::vector<net::SceneCaller> callers);
// The networks that wait for the end of the one that is running, `instance`: its caller first, then that one's own...
std::vector<net::SceneCaller> Callers(const void* instance);
// The scene start hook (any thread): the node the game should start `instance` at, else `node` as it came.
void* StartNode(void* instance, void* node);
// Whether node `node` of the scene `key` was joined and is over: true once (the host's own hand-in at that terminal, after the
// rest, played the joined cutscene again, 2026-12-26 23:37:09). `own`: it is to play all the same (Watched). Any thread.
bool TakeWatched(const Key& key, int node, bool own);
void RequestSkip();          // the game's own skip: only a scene that can be skipped takes it
void RequestStop(const Key& key);  // ends a scene started here at once

// Game thread, each frame (the player entity, or null).
void Tick(void* entity, unsigned long long now_ms);

}  // namespace ds2coop::sceneplay
