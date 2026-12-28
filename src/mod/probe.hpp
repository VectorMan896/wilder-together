#pragma once
#include <string>
#include <utility>
#include <vector>
// Read-only look at the local player's objects, for choosing how to show the partner's body (docs/reverse-engineering.md,
// "Creating an entity"). Only memory reads, each guarded: no game code runs, so it cannot leave the game half done.

namespace ds2coop::probe {

// Game thread. Logs the Player / controller, the resource's and the entity's components, and the model's parts.
void LogPlayer(void* entity, void* resource);
// Game thread. One summary of what decides whether a player entity is drawn (docs, "Creating an entity", sixteenth
// test): entity visible flags, ModelControl state, art-part and model-part visibility, mesh alpha, outfit streaming.
// Logged for the partner's body next to the local player's to see which part differs.
void LogVisibility(const char* who, void* entity);
// Game thread. The skeletons of the local player and of `others` (non-player humans; dead ones are skipped): for
// each new skeleton its name, joint count and whether its body joints (JNT_*_B_*) match the local player's, name for
// name in order. For feasibility of playing other characters (docs, "Other characters"). Reads only.
// only_new: the automatic watch: only humans within max_m metres, and only skeletons not logged before this game run.
void LogSkeletons(void* local, void* const* others, int n, bool only_new = false, double max_m = 0);
// Game thread (F6, while the body lives). What the body may lack next to the local player: every child entity of
// the local player (its Odradek, equipment, hood...) with its class, resource and components, paired with the
// body's child made from the same resource; for paired children with their own GraphAnimationManager, the
// variables that differ; for components named *Odradek* / *Hood*, the 8-byte words that differ; and the words of
// the two ModelControl components that differ (non-pointer values). Reads only.
void LogParts(void* body, void* local);
// Game thread, every frame. Logs when something on the local player that may mark a cutscene or a loading screen
// changes: entity flags (+0x98), ModelControl whole-body hide reasons (+0x598) and alpha (+0x2CC8), mesh alpha.
// To learn how to tell those apart from play (the body must not stay in them). Reads only; at most 300 lines.
void WatchCutsceneSigns(void* local);
// Game thread, every frame while the body lives and follows (F10). For the Odradek scan: logs every change, on
// either side, of the Odradek arm component (0x300 bytes, u32 words), its shared object ([arm+0x68], 0x40), the local
// player's equipment manager ([+0x5718], 0xC00, yours only), every other component named *Odradek* / *Scan* /
// *Sensor* on either tree, and the variables of every GraphAnimationManager on both trees (children paired by
// PartSignature), each with the other side's value. A value that keeps changing is muted after 12 changes. Reads
// only; at most 2000 lines per game run.
void WatchOdradek(void* body, void* local);
// Start-up thread, debug keys only: hooks GameModule's load-request query (0x70B260, called once a frame by the load
// update 0x70B940; nonzero flags keep a load from ending) and logs each change of its result, with GameModule
// +0x4CC (the flags the load began with) and +0x4F8 (the finish step: step 6 runs the final checks). At most 300
// lines. False (logged) if the address is missing.
bool InstallLoadWatch();
// Game thread, during a load: one line with the load's final-step checks (0x70BEC8..0x70C03F), read from the game's
// globals at this build's addresses (only if game_module_global is at rva 0x619C030, the build they were read from):
// DSBaggageManager queues, DSMovableSceneManagerGame, DSEnvironmentManager, DSTopographyRebaker, EntitySpawner,
// the camera-cut list, and the last load-request flags. Then what flag 0x2400 waits for: the world streaming strategies
// that are not done, with their tiles that are not in, and the activation queue (docs/re/teleport-loading-hang.md).
// Reads only, apart from asking each strategy "done", as the game does every frame.
void LogLoadGates(const char* why);

// Whether two Skeleton objects have the same joints, by name and in the same order (each game copy of the 80-joint
// base rig is its own object: test 19:27). Reads only; false if either cannot be read.
bool SameJoints(const void* a, const void* b, int (*b_of_a)(int) = nullptr);  // b_of_a: which of b's joints a's k-th is

// The mesh switches (their numbers) of an entity's art parts (ArtPartsDataResource) whose mesh hangs on the head: hair, eyes, a hood
// (OnHead, posescale.hpp), and how many hair joints it hangs on. `unread` (may be null): how many of its switches had no mesh we could
// read. Reads only.
std::vector<std::pair<int, int>> HeadSwitches(const void* art_resource, int* unread);

// What an entity's skeleton is ([SkinnedModel+0x30]+0x68): its joints, how many are hair (a name with "Hair": hair
// rigs are mostly HairA/Haira/Hairb chains, docs/re/playable-characters.md), and a few names past the body chain.
// joints 0 if it has none that can be read.
struct SkeletonSummary {
    int joints = 0, hair = 0;
    std::string sample;  // up to 3 joint names after the first 25 (or the last ones), "JNT_" dropped
};
SkeletonSummary SummarizeSkeleton(void* entity);

}  // namespace ds2coop::probe
