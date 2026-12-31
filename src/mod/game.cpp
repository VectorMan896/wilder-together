// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the answer for a wheel whose body is gone (players_bodies.cpp), the throw addresses, where the rest pose is kept. Details: THIRD-PARTY-NOTICES.txt.
#include "mod/game.hpp"
#include "mod/nativecast.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <iterator>
#include <mutex>
#include <random>
#include <string>
#include <unordered_set>
#include <vector>

#include "mod/baggage.hpp"
#include "mod/castload.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/mute.hpp"
#include "mod/posescale.hpp"
#include "mod/resthands.hpp"
#include "mod/ladder_preview.hpp"
#include "mod/scan.hpp"

namespace ds2coop::game {

namespace {

Addresses g_addr;

struct Row {
    scan::Target target;
    void** out;
    Build only = Build::unknown;  // the one game version whose code this pattern is for; unknown: every version
};

// The patterns (DS2.exe Steam build 1773831095: the RVA each matched there is in docs/reverse-engineering.md). They
// were checked in 1.10.89.0 too (docs/re/game-1.10.89.md).
// An empty pattern is a placeholder: logged as "no pattern yet".
const Row kRows[] = {
    // See docs/re/party-vote.md. Only the sequence call site immediately before
    // the game's request consumer participates. The same predicate is used elsewhere.
    // The scene's pause menu: on Skip, the record's kind (+0x28) picks a fade to black (1, 4), to white (2, 5) or none (0).
    {{"scene_pause_update", "40 53 41 56 48 81 EC 98 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 78 48 8B 05 ?? ?? ?? ??"}, &g_addr.scene_pause_update},
    {{"scene_pause_record", "40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 8D 54 24 30 C6 44 24 30 0D"}, &g_addr.scene_pause_record},
    {{"skip_check", "48 83 EC 28 48 8B 41 38 80 78 30 00 74 3C 48 8B 41 40 48 8B 88 68 04 00"}, &g_addr.skip_check},
    // docs/re/party-vote.md, 2026-12-22: a scene started in the frame another one jumped to its end is marked skipped.
    {{"scene_network_update", "40 53 48 83 EC 50 83 79 70 00"}, &g_addr.scene_network_update},
    {{"scene_jump", "40 55 48 8D AC 24 80 DF FF FF"}, &g_addr.scene_jump},
    {{"skip_return", "48 8B CF E8 ?? ?? ?? ?? 84 C0 0F 84 ?? 01 00 00 49 8B 06 49 8B CE 41 8B 5E 20", 8}, &g_addr.skip_return},
    // Entity_ExportedGetMaxHealth and Entity_ExportedGetHealth (script-exports.tsv).
    // The script exports Player.GetLastFrameCameraTransform (WorldTransform* out, Player*) and Player.GetCameraHorizontalFOV
    // (Player*, degrees): docs/re/scan-cargo.md.
    {{"outline_draw", "4C 8B DC 45 89 4B 20 49 89 53 10 49 89 4B 08"}, &g_addr.outline_draw},
    {{"outline_add", "48 85 C0 75 0C 48 8B 53 28 48 8B CE E8 ?? ?? ?? ?? 8B 43 30", 13, scan::Read::rel32}, &g_addr.outline_add},
    {{"entity_remove_component", "4C 8B DC 55 41 56 41 57 48 83 EC 70 48 8B 81 98 00 00 00 45 0F B6 F8"}, &g_addr.entity_remove_component},
    {{"outline_config_global", "48 8B 0D ?? ?? ?? ?? 48 8B 51 18 4C 8B 42 38", 3, scan::Read::rel32}, &g_addr.outline_config_global},
    {{"camera_transform", "40 53 48 81 EC 90 00 00 00 48 8B C2 48 8B D9 48 85 D2 75 31 8B 05 ?? ?? ?? ?? C5 F9 57 C0 C5 F8 11 44 24 50 C5 FC 10 05 ?? ?? ?? ?? C5 F1 57 C9 C5 FC 11 44 24 68 C5 FB 11 4C 24 60 89 84 24 88 00 00 00 EB 46 48 8B 8A C8 00 00 00"}, &g_addr.camera_transform},
    {{"camera_hfov", "40 53 48 83 EC 30 48 8B D9 48 85 C9 75 0A C5 F8 57 C0 48 83 C4 30 5B C3 48 89 7C 24 40 48 8D B9 00 01 00 00 48 8B CF C5 F8 29 74 24 20 FF 15 ?? ?? ?? ??"}, &g_addr.camera_hfov},
    {{"entity_max_hp", "48 85 C9 74 07 48 8B 01 48 FF 60 58 C5 F8 57 C0 C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 85 C9 74 07 48 8B 01 48 FF 60 50 C5 F8 57 C0 C3"}, &g_addr.entity_max_hp},
    {{"entity_hp", "48 85 C9 74 07 48 8B 01 48 FF 60 58 C5 F8 57 C0 C3 CC CC CC CC CC CC CC CC CC CC CC CC CC CC CC 48 85 C9 74 07 48 8B 01 48 FF 60 50 C5 F8 57 C0 C3", 32}, &g_addr.entity_hp},
    // combat-probes.md: throw_create (0x1FE3DD0)
    {{"probe_throw_create", "40 56 48 83 EC 60 48 8B 15 ?? ?? ?? ?? 48 8B F1 8B 82 B0 4A 00 00"}, &g_addr.probe_throw_create},
    // Throws (docs/re/throws.md): what makes, ends and harms a thrown or launched object. Addresses as Stranded Together 2
    // v0.3.0 names them (GPL-3.0, credited in THIRD-PARTY-NOTICES.txt); the patterns are ours, each unique in our exe.
    // The world global, read by the throwable maker's own room check (mov rdx, [rip+x] at +6).
    {{"throw_world", "40 56 48 83 EC 60 48 8B 15 ?? ?? ?? ?? 48 8B F1 8B 82 B0 4A 00 00", 9, scan::Read::rel32}, &g_addr.throw_world},
    {{"throw_missile_create", "48 89 5C 24 10 56 48 83 EC 20 48 8B F1 E8 ?? ?? ?? ??"}, &g_addr.throw_missile_create},
    {{"throw_params_init", "48 83 EC 28 33 D2 48 89 11 48 89 51 08 48 89 51 10 48 89 51 18 48 89 51 20 48 89 51 28 C5 F9 57 C0"}, &g_addr.throw_params_init},
    {{"throw_params_fill", "48 89 5C 24 18 48 89 74 24 20 41 56 48 89 6C 24 10"}, &g_addr.throw_params_fill},
    {{"weapon_param_by_id", "4C 8B 1D ?? ?? ?? ?? 45 33 C9 49 63 43 30"}, &g_addr.weapon_param_by_id},
    {{"ammo_param_by_id", "4C 8B 1D ?? ?? ?? ?? 45 33 C9 49 63 43 40"}, &g_addr.ammo_param_by_id},
    {{"projectile_param_by_id", "4C 8B 1D ?? ?? ?? ?? 45 33 C9 49 63 43 50"}, &g_addr.projectile_param_by_id},
    {{"projectile_resource", "48 83 EC 28 48 8D 91 98 01 00 00 48 8B 42 08"}, &g_addr.projectile_resource},
    {{"throw_explode", "40 53 48 83 EC 20 48 8B 81 F8 04 00 00"}, &g_addr.throw_explode},
    {{"throw_reset", "40 53 48 83 EC 20 80 B9 1F 0B 00 00 00 48 8B D9 74 45"}, &g_addr.throw_reset},
    {{"explosive_area_attack", "48 8B C4 55 53 57 48 8D A8 F8 FE FF FF 48 81 EC F0 01 00 00 48 89 70 08"}, &g_addr.explosive_area_attack},
    {{"range_area_add", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 50 48 8D B1 10 02 00 00"}, &g_addr.range_area_add},
    {{"smoke_area_add", "48 89 5C 24 18 48 89 6C 24 20 56 48 83 EC 50 80 7A 51 00"}, &g_addr.smoke_area_add},
    {{"area_make_attacker", "48 89 5C 24 10 48 89 7C 24 18 55 48 8D 6C 24 A9 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ??"}, &g_addr.area_make_attacker},
    {{"world_damage", "48 85 D2 0F 84 ?? ?? ?? ?? 48 8B C4 55 56 41 55"}, &g_addr.world_damage},
    {{"entity_from_guid", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 8B F2 48 8D BB A8 03 00 00"}, &g_addr.entity_from_guid},
    // combat-probes.md: blast_blood (0x1FBEB10)
    {{"probe_blast_blood", "48 8B C4 55 53 56 57 48 8D 68 B8 48 81 EC 28 01 00 00 4C 89 60 10"}, &g_addr.probe_blast_blood},
    // combat-probes.md: blast_smoke (0x2020270)
    {{"probe_blast_smoke", "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 56 41 57 48 8D 68 A1 48 81 EC E0 00 00 00 C5 F8 29 70 D8 C5 F8 29 78 C8 C5 78 29 40 B8 48 8B F1"}, &g_addr.probe_blast_smoke},
    // combat-probes.md: blast_slip (0x1FC5310)
    {{"probe_blast_slip", "40 53 48 83 EC 20 48 8B D9 E8 ?? ?? ?? ?? 48 8B 4B 50 80 B9 11 07 00 00 00"}, &g_addr.probe_blast_slip},
    // combat-probes.md: blast_tranq (0x1FCB120)
    {{"probe_blast_tranq", "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 56 41 57 48 8D 68 A1 48 81 EC E0 00 00 00 C5 F8 29 70 D8 C5 F8 29 78 C8 C5 78 29 40 B8 C5 78 29 48 A8 4C 8B F9"}, &g_addr.probe_blast_tranq},
    // combat-probes.md: blast_gas (0x1FC53F0)
    {{"probe_blast_gas", "48 8B C4 48 89 58 10 48 89 70 18 48 89 78 20 55 41 56 41 57 48 8D 68 A1 48 81 EC E0 00 00 00 C5 F8 29 70 D8 C5 F8 29 78 C8 C5 78 29 40 B8 C5 78 29 48 A8 4C 8B F1"}, &g_addr.probe_blast_gas},
    // combat-probes.md: blast_multi (0x1FC57B0)
    {{"probe_blast_multi", "48 8B C4 55 53 56 57 48 8D 68 D8 48 81 EC 08 01 00 00 4C 89 60 10"}, &g_addr.probe_blast_multi},
    // combat-probes.md: combo (0x1097370)
    {{"probe_combo", "48 8B C4 55 57 48 8D 68 E8 48 81 EC 08 01 00 00 48 89 58 10"}, &g_addr.probe_combo},
    // combat-probes.md: glove_combo (0x1094BD0)
    {{"probe_glove_combo", "48 8B C4 55 48 8D 68 E8 48 81 EC 10 01 00 00 48 89 58 10"}, &g_addr.probe_glove_combo},
    // combat-probes.md: kick (0x1099DE0)
    {{"probe_kick", "48 89 5C 24 10 48 89 74 24 18 57 41 56 41 57 48 81 EC A0 00 00 00 48 8B 81 98 00 00 00"}, &g_addr.probe_kick},
    // combat-probes.md: tackle (0x10A1F30)
    {{"probe_tackle", "48 8B C4 55 53 57 48 8D 68 A1 48 81 EC D0 00 00 00 48 8B 91 98 00 00 00 48 8B F9 C5 F8 29 78 B8 48 89 70 10 4C 89 78 D8"}, &g_addr.probe_tackle},
    // combat-probes.md: baggage_punch (0x1090B10)
    {{"probe_baggage_punch", "40 55 53 48 8D 6C 24 B1 48 81 EC C8 00 00 00 48 8B D9 E8 ?? ?? ?? ??"}, &g_addr.probe_baggage_punch},
    // combat-probes.md: melee_weapon (0x109C360)
    {{"probe_melee_weapon", "48 8B C4 48 81 EC F8 00 00 00 48 89 58 10 48 89 68 F8 48 89 70 F0"}, &g_addr.probe_melee_weapon},
    // combat-probes.md: rider_kick (0x1063D20)
    {{"probe_rider_kick", "40 53 48 83 EC 70 C5 F8 29 74 24 60 48 8B D9 48 8B 89 88 00 00 00"}, &g_addr.probe_rider_kick},
    // combat-probes.md: back_attack (0x111F460)
    {{"probe_back_attack", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 81 A8 00 00 00"}, &g_addr.probe_back_attack},
    // combat-probes.md: bandit_apply (0x1A36E80)
    {{"probe_bandit_apply", "40 55 56 57 48 8B EC 48 83 EC 30 80 BA FA 00 00 00 00 48 8B F2"}, &g_addr.probe_bandit_apply},
    // combat-probes.md: hit_reaction (0x188B4F0)
    {{"probe_hit_reaction", "48 89 5C 24 18 56 57 41 56 48 81 EC B0 00 00 00 C5 F8 29 B4 24 A0 00 00 00 48 8B F2"}, &g_addr.probe_hit_reaction},
    // combat-probes.md: blood_tick (0x1FBF000)
    {{"probe_blood_tick", "48 8B C4 48 89 58 18 55 57 41 54 41 55 41 56 48 8D 6C 24 A0"}, &g_addr.probe_blood_tick},
    {{"low_latency_set_marker", "40 53 55 57 41 56 41 57 48 81 EC E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4"},
     &g_addr.low_latency_set_marker},
    {{"player_get_local", "89 4C 24 08 48 83 EC 58 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 75 07 33 C0"}, &g_addr.player_get_local},
    {{"entity_get_world_transform", "48 89 74 24 10 57 48 81 EC 80 00 00 00 48 8B FA 48 8B F1 48 85 D2 74 68"},
     &g_addr.entity_get_world_transform},
    {{"entity_set_resource", "48 8B 41 68 4C 8D 51 68 48 85 C0 74 1A 48 8B 08 48 85 C9 74 12 48 8B 40 08 48 C1 E8 34 84 C0 79 06"},
     &g_addr.entity_set_resource},
    {{"rtti_alloc", "48 83 EC 28 80 79 04 04 75 0A E8 ?? ?? ?? ?? 48 85 C0 74 09 E8 ?? ?? ?? ?? 85 C0 75 07 33 C0"},
     &g_addr.rtti_alloc},
    {{"player_game_ctor", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B D9 E8 ?? ?? ?? ?? 33 F6 48 8D 05 ?? ?? ?? ??"},
     &g_addr.player_game_ctor},
    {{"player_set_entity", "48 8B C4 56 57 48 83 EC 78 48 8B F1 48 8B FA 48 8B 49 48 48 3B CA 0F 84"},
     &g_addr.player_set_entity},
    {{"entity_build_components", "4C 8B DC 55 53 49 8D AB 68 FE FF FF 48 81 EC 88 02 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 58 01 00 00 48 8B 41 68"},
     &g_addr.entity_build_components},
    // ExternalAnimationComponent's MsgGetAnimatedPose handler (its message table entry at 0x41ED6A0 -> stub 0x323760 ->
    // here): copies the cutscene's pose sources ([comp+0x58] entries of 0x38, source at +0x20) into the message's
    // pose ([msg+0x10]) with 0x26736E0.
    // The StreamingManager's find-or-make of a streaming entry {String path, u32, GUID key, object, count}, under its
    // shard lock: called by BindRef (vtable +0x10, 0x26C7B30) and by 0x26C7D80 (vtable +0x18). Log only: every key
    // and path the game asks for, to find the file the cutscene characters come from (playable-characters.md).
    {{"streaming_entry_get", "48 89 6C 24 18 56 57 41 55 41 56 41 57 48 83 EC 60 4C 8B F2 4C 8B F9 33 FF 49 8B D1 8B F7 49 8B E9 F2 49 0F 38 F1 31"},
     &g_addr.streaming_entry_get},
    // StreamingManager: a request's file is in (called from its update at 0x26C8D34 with (mgr, node)); looks the node
    // up in mgr+0x580 and calls the request's callback vf[1](callback, object, arg) when its flag is 1 or 3.
    {{"streaming_request_done", "40 56 41 56 48 83 EC 28 48 8B 42 08 4C 8B F2 48 C1 E8 34 48 8B F1 C1 E8 0B 84 C0 0F 84 A4 00 00 00"},
     &g_addr.streaming_request_done},
    {{"ext_anim_get_pose", "48 89 7C 24 20 41 54 41 56 41 57 48 81 EC C0 00 00 00 48 8B 41 48 45 33 E4 4C 8B FA 48 8B F9 4C 8B B0 C8 00 00 00"},
     &g_addr.ext_anim_get_pose},
    // (pose, slot): 0x27C950 copies the finished local pose into the model's slot with it; 0x266E880 then works the world
    // joints out from slot+0x30 alone.
    {{"pose_to_slot", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B DA 48 8B E9 E8 ?? ?? ?? ?? 48 8B 75 10 48 8B CB E8"},
     &g_addr.pose_to_slot},
    // (pose*, source*): reads the source's joints (std::vector at +0x30, 0x30 bytes each: rotation, translation,
    // scale) and floats (+0x98), copies min(counts) into the pose ([pose+0x10] rig: +0x10 joints, +0x12 floats).
    {{"pose_copy_from_source", "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 30 83 79 20 00 48 8B F2 48 8B F9 75 10"},
     &g_addr.pose_copy_from_source},
    // SkinnedModel.MsgEntityUpdate: flips the pose slots, then 0x27C950 sends MsgGetAnimatedPose and the rest with the
    // message's dt (+0x1C); the message is read for nothing else.
    {{"skinned_model_update", "48 89 5C 24 08 57 48 83 EC 40 8B 81 88 00 00 00 48 8B FA C5 FA 10 81 74 03 00 00 C5 FA 5C 4A 1C 83 E0 EF"},
     &g_addr.skinned_model_update},
    {{"player_post_spawn", "40 53 48 83 EC 20 48 8B D9 48 8B D1 48 8B 89 30 57 00 00 E8 ?? ?? ?? ?? 48 8B 83 C0 00 00 00 48"},
     &g_addr.player_post_spawn},
    // DSPlayerLifeComponent::MsgEntityInit: mov rax,[rip+global]; ... mov [rax+0x6E8], component+0x50
    {{"player_backpack_set", "48 89 5C 24 10 48 89 4C 24 08 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 48 8B DA 48 8B 8F 70 62 22 00"},
     &g_addr.player_backpack_set},
    // The play-session logger's (trace.cpp)
    {{"menu_session", "40 57 41 55 B8 08 2A 01 00 E8 ?? ?? ?? ??"}, &g_addr.menu_session},
    {{"menu_apply_move", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 B8 80 20 01 00"},
     &g_addr.menu_apply_move},
    // The chiral creatures that hang on you (#47): entities at +0x2D0 (count +0x310), each with a DSPlayerChiralCreatureComponent.
    {{"player_creatures", "48 89 4C 24 08 55 56 48 8B EC 48 83 EC 68 48 8B 35 ?? ?? ?? ?? 48 83 3E 00"}, &g_addr.player_creatures},
    // Destructibility's MsgDamage worker (its table entry 0x1D58E0 is a jmp here), docs/re/enemy-sync-spec.md.
    {{"destructibility_damage", "40 55 56 57 41 54 41 55 48 81 EC 30 01 00 00 48 8B 41 30 48 8B EA C5 78 29 84 24 00 01 00 00 48 8B F9 C5 FA 10 40 24"},
     &g_addr.destructibility_damage},
    {{"destructibility_die", "40 53 55 41 57 48 83 EC 40 48 8B 41 30 48 8B DA C6 41 7C 01 48 8B E9 80 B8 81 00 00 00 00"},
     &g_addr.destructibility_die},
    // DSBulletSystem's add-a-bullet: under its lock, copies the 0x120-byte bullet record (built by 0x1FA22B0) into a
    // queue of 32. Called by the script export CreateBullet (0x1FA6670) and 7 weapon sites (docs/re/gun-shots.md).
    // DSWeatherManager's script natives (docs/re/weather.md), each from its registration in DSWeatherManagerSymbols.
    // Earthquakes (docs/re/world-events.md): the script natives' code, each taking the DSEarthquakeResource GUID.
    {{"quake_start", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 3D ?? ?? ?? ?? 48 8B F1 0F B6 EA 48 8D 9F 40 36 00 00"},
     &g_addr.quake_start},
    // DSEarthquake (vtable 0x33873C8, the object at the world global 0x619D620 +0x3590) slot +8: every near quake
    // starts here, from the script native, the core 0x1E01560 (gimmick graphs) or anything else (docs/re/world-events.md).
    // The paint component's wash of one sphere and type (showers and ClearStain_* run it from the component's own
    // update), docs/re/suit-dirt.md.
    // The construction manager's register of a new structure object (owner 2 = other players' list +0x380, else
    // +0x370) and the pass over its own list that clears +0x751 ([I] the save), docs/re/structures.md.
    // DSWeatherManager_sIsInSandStormWeather: reads byte +0x6B54 of the weather manager (global 0x619D680).
    {{"sandstorm_query", "48 8B 05 ?? ?? ?? ?? 48 85 C0 74 08 0F B6 80 54 6B 00 00 C3"}, &g_addr.sandstorm_query},
    // The thrown hologram devices' component constructors (each the only writer of its vtable: 0x33BF7A0,
    // 0x33B2830), docs/re/world-features.md. The plain one, 0x1FE53E0, must not be hooked: both of these call it and
    // keep r10 across the call (the linker saw it untouched), so a detour crashed the stealth one (2026-12-20).
    {{"decoy_holo_ctor", "48 83 EC 28 4C 8B D2 48 85 D2 74 25 48 8B CA E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 41 C6 82 00 02"},
     &g_addr.decoy_holo_ctor},
    {{"stealth_holo_ctor", "48 83 EC 28 4C 8B D2 48 85 D2 74 1D 48 8B CA E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 4C 8D 1D ?? ?? ?? ?? 49 89 42 20 4D 89 1A 48 83 C4 28 C3 CC CC 40 53"},
     &g_addr.stealth_holo_ctor},
    // Every kind of hologram device: takes the old hologram away and makes the new one at component +0x118. Only queued by its address
    // (from each class's slot +0xD0, and the decoy's update when the picture changes), never called directly: safe to hook. docs/re/decoy-sync.md.
    {{"hologram_project", "40 57 48 83 EC 40 48 8B F9 E8 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 48 8B CF E8 ?? ?? ?? ?? 48 8B 87 10 01 00 00"},
     &g_addr.hologram_project},
    // Looks a GUID up in the object manager's table (global 0x6266938, +0x5A8, under the lock +0x5B8). docs/re/decoy-sync.md.
    {{"object_by_guid", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 3D ?? ?? ?? ?? 48 8B F2 48 8D 9F B8 05 00 00"}, &g_addr.object_by_guid},
    // Player action states' entry functions (vtable slot 11; each the only reference to it): docs/re/player-actions.md.
    {{"act_strike", "48 89 5C 24 10 55 56 57 48 83 EC 40 48 8B 91 98"}, &g_addr.act_strike},
    {{"act_kick", "40 53 48 83 EC 50 48 8B 91 98 00 00 00 48 8B D9"}, &g_addr.act_kick},
    {{"act_throw", "48 89 5C 24 10 57 48 83 EC 50 48 8D 44 24 78 48"}, &g_addr.act_throw},
    {{"act_grab_throw", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 81 80 00 00 00 48 8B F1 48 8B 99 90 01 00 00 48 8B 78 48 48 81 C7 60 02 00 00 48 8B CF E8 ?? ?? ?? ?? 8B 87 84 00 00 00 45 33 C0 C7 87 88 00 00 00 01 00 00 00 83 E0 FD 83 C8 01 BA 01 00 00 00 89 87 84 00 00 00 48 8B 83 A0 03 00 00 48 89 47 10 48 8B 83 A0 03 00 00 48 89 47 18 C7 47 08 29 00 00 00"},
     &g_addr.act_grab_throw},
    {{"act_aed_revive", "40 53 48 81 EC 80 00 00 00 48 8B 91 98 00 00 00 48 8B D9 C5"}, &g_addr.act_aed_revive},
    {{"act_rescue", "48 89 5C 24 18 57 48 81 EC B0 01 00 00 C5 F8 29 BC 24 90 01"}, &g_addr.act_rescue},
    {{"act_death", "4C 8B DC 49 89 73 20 55 41 54 41 55 41 56 41 57"}, &g_addr.act_death},
    // A knock-out, frame by frame: decides after 1 s whether the player is taken away, else gets them up after 5 s. Only its vtable refers to it.
    {{"knockout_update", "40 53 56 41 54 41 57 48 81 EC 28 02 00 00"}, &g_addr.knockout_update},
    // Whether a knocked-out player is taken away from where they lie, and by whom. Reads only. Called, not hooked. docs/re/rescue-window.md.
    {{"knockout_taken", "40 53 55 57 41 57 48 83 EC 38 33 DB"}, &g_addr.knockout_taken},
    // Sets the player's health; at 0 it decides between dying and the resuscitation device. docs/re/rescue-window.md, "0 health".
    {{"life_set", "40 57 48 83 EC 30 48 8B 81 B0 00 00 00 48 8B F9 C5 F8 29 74 24 20"}, &g_addr.life_set},
    // DSPlayerDeathState: its frame, and whether it is over (there the device's way and the real death part).
    {{"death_update", "40 53 48 83 EC 40 48 8B 81 90 01 00 00"}, &g_addr.death_update},
    {{"death_ends", "40 56 57 41 55 B8 40 21 01 00 E8 ?? ?? ?? ??"}, &g_addr.death_ends},
    {{"act_drag", "48 8B C4 48 89 58 10 48 89 70 18 55 57 41 56 48 8D 68 A1 48 81 EC C0 00 00 00 48 8B"}, &g_addr.act_drag},
    // World-feature watch points (docs/re/world-features.md): constructors are the only writers of their vtables.
    {{"blood_explosive_ctor", "48 83 EC 28 4C 8B C2 48 85 D2 74 28 48 8B CA E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 49 89 08 49 89 40 20 49 C7 80 10 01 00 00 00 00 00 00 48 83 C4 28 C3 CC CC CC CC CC CC CC 40 53 48 83"},
     &g_addr.blood_explosive_ctor},
    {{"water_step", "4C 8B DC 49 89 5B 10 57 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ?? C4 C1 78 29 73 E8 C5 F8 28 F1"}, &g_addr.water_step},
    {{"fire_step", "40 57 48 83 EC 40 8B 81 90 00 00 00 48 8B F9 C5 F8 57 C0 C4 E1 FB 2A C0 C5 FB 59 0D ?? ?? ?? ?? C5 F3 5A C9 C7 81 90 00"}, &g_addr.fire_step},
    {{"hazard_condition", "40 55 48 8B EC 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 C5 F8 10 41 10 48 8B 49 20 48 8D 55 C0 C5 F8 11 45 C0 48 C7 45 D0 00 00 00 00 48 C7 45 D8 00 00 00 00 48 C7 45 E0 00 00 00 00 48 C7 45 E8 00 00 00 00 E8 ?? ?? ?? ?? 48 8B 4D F0"}, &g_addr.hazard_condition},
    {{"fire_start_return", "0F B6 D8 C5 7B 10 2D ?? ?? ?? ?? 48 8B 8F 88 00 00 00 C5 FC 10 51 40"}, &g_addr.fire_start_return},
    {{"fire_second_return", "C5 FA 10 47 10 C5 FA 10 57 0C 44 0F B6 F0 0F B6 47 03 88 5F 03 44 88 77 05"}, &g_addr.fire_second_return},
    {{"water_return", "0F B6 4B 01 8B D1 84 C0 74 1B 85 C9 74 0A 83 EA 01 74 3A 83 FA 02 EB 1A"}, &g_addr.water_return},
    {{"water_manager", "4C 8B DC 49 89 5B 10 57 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ?? C4 C1 78 29 73 E8 C5 F8 28 F1", 18, scan::Read::rel32}, &g_addr.water_manager},
    {{"native_wear", "48 8B C4 55 53 56 57 41 54 41 55 41 56 48 8D 68 A1 48 81 EC D0 00 00 00 C5 F8 29 70 B8 C5 F8 29 78"}, &g_addr.native_wear},
    {{"flood_wear_return", "E9 CF 00 00 00 48 8B 47 30 33 D2 8B 48 38 89 4F 70 48 8B CE"}, &g_addr.flood_wear_return},
    {{"slide_step", "48 8B C4 53 48 81 EC B0 00 00 00 80 79 68 00 48 8B D9 C5 F8 29 70 E8 C5 F8 28 F1 0F 84 BD 05 00 00 80 B9 10 02 00 00 00"}, &g_addr.slide_step},
    {{"slide_velocity", "48 89 74 24 18 57 41 56 41 57 48 83 EC 20 83 3A FF 4D 8B F8 48 8B 39 48 8B F2 4C 8B F1 0F 84 AE 00 00 00"}, &g_addr.slide_velocity},
    {{"fire_cycle", "40 55 48 8B EC 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 C5 F8 10 41 10 48 8B 49 20 48 8D 55 C0 C5 F8 11 45 C0 48 C7 45 D0 00 00 00 00 48 C7 45 D8 00 00 00 00 48 C7 45 E0 00 00 00 00 48 C7 45 E8 00 00 00 00 E8 ?? ?? ?? ?? 34 01 FE C0 48 8B 4D F0"}, &g_addr.fire_cycle},
    {{"fire_cycle_return", "C5 FA 10 BC 24 E8 01 00 00 C5 7B 10 4C 24 40 C5 7B 10 54 24 48 C5 7B 10 5C 24 50"}, &g_addr.fire_cycle_return},
    {{"flooding_check", "48 8B C4 48 89 58 18 48 89 70 20 55 57 41 56 48 8D 68 A1 48 81 EC 00 01"}, &g_addr.flooding_check},
    {{"damage_area_deal", "48 8B C4 41 55 48 81 EC A0 00 00 00 80 B9 29 0D"}, &g_addr.damage_area_deal},
    {{"burning_shader_ctor", "48 85 D2 74 5D 33 C9 48 8D 05 ?? ?? ?? ?? 48 89 02 48 8D 05 ?? ?? ?? ?? C5 F8 57 C0"},
     &g_addr.burning_shader_ctor},
    {{"wind_volume_ctor", "48 85 D2 74 61 53 48 83 EC 20 48 8B CA 48 8B DA E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? C7 83 BC 00"},
     &g_addr.wind_volume_ctor},
    // PlayerManagerGame's player list (its vtable 0x3177210 slots 1, 2): a Player whose vfuncs +0x60 / +0x68 are both
    // false (PlayerGame: +0x1B1 / +0x1B2 clear) is a remote player: MsgRemotePlayerJoined / Left, docs/re/remote-players.md.
    // PlayerGame_ExportedSwitchPlayerCharacter -> 0x750EF0: finds the GUID in [player+0x30]+0x20/+0x28 (entries of
    // 0x18: +0x08 ref, [ref]+0x10 GUID), returns if it is the current one ([player+0x148]), else queues a 0x48-byte job.
    {{"switch_character", "48 85 C9 0F 84 ?? ?? ?? ?? 56 48 83 EC 30 48 8B 81 48 01 00"}, &g_addr.switch_character},
    // Player levitation script commands (docs/re/character-abilities.md): the first player in [0x619BC40]+0x40 whose
    // +0x70 is 0, its entity (+0x48), its DSPlayerLevitateControlComponent; request picks the resource's info with that
    // id (0x3E3DDF04 / 0x5E2A9412) via 0xE5F220 (sets +0x50 = 1, +0x54..+0x5C, +0x60 = id); cancel clears +0x50 / +0x60.
    {{"levitate_request", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 63 48 8B 41 40 48 63 49 38 48 8D 14 C8 48 3B C2 74 52 48 8B 08 83 79 70 00 74 0E 48 83 C0 08 48 3B C2 75 EE 48 83 C4 28 C3 48 85 C9 74 36 48 8B 49 48 48 85 C9 74 2D 48 81 C1 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 15 48 8D 54 24 30 C7 44 24 30 04 DF 3D 3E"}, &g_addr.levitate_request},
    // The player manager's list (0x619BC40: count +0x38, array +0x40; each Player +0x70 its pad, +0x48 its entity), read
    // from levitate_request's first load. The gear wheel takes the first pad-0 entry's inventory (Codex, Q5).
    {{"player_list_global", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 63 48 8B 41 40 48 63 49 38 48 8D 14 C8 48 3B C2 74 52 48 8B 08 83 79 70 00 74 0E 48 83 C0 08 48 3B C2 75 EE 48 83 C4 28 C3 48 85 C9 74 36 48 8B 49 48 48 85 C9 74 2D 48 81 C1 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 15 48 8D 54 24 30 C7 44 24 30 04 DF 3D 3E", 7, scan::Read::rel32}, &g_addr.player_list_global},
    {{"levitate_request3", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 63 48 8B 41 40 48 63 49 38 48 8D 14 C8 48 3B C2 74 52 48 8B 08 83 79 70 00 74 0E 48 83 C0 08 48 3B C2 75 EE 48 83 C4 28 C3 48 85 C9 74 36 48 8B 49 48 48 85 C9 74 2D 48 81 C1 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 15 48 8D 54 24 30 C7 44 24 30 12 94 2A 5E"}, &g_addr.levitate_request3},
    {{"levitate_cancel", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 59 48 8B 41 40 48 63 49 38 48 8D 14 C8 48 3B C2 74 48"}, &g_addr.levitate_cancel},
    // MagellanRequestPlayerWarpInside: [0x619C2B8]+0x30 (the ship) +0x220 / +0x238, then sets the request bit +0xC0 |= 0x100.
    {{"magellan_warp_inside", "40 53 48 83 EC 30 48 8B 1D ?? ?? ?? ?? 48 8B 53 30 48 85 D2 74 3D 4C 8B 82 20 02 00 00"},
     &g_addr.magellan_warp_inside},
    {{"player_manager_add", "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B F1 48 89"}, &g_addr.player_manager_add},
    {{"player_manager_remove", "48 89 5C 24 08 57 48 83 EC 40 48 8B DA E8 ?? ??"}, &g_addr.player_manager_remove},
    {{"construction_register", "40 56 48 83 EC 20 48 89 6C 24 38 48 8D 71 60 48 8B E9 48 89 7C 24 40 48 8B CE 48 8B FA FF 15 ?? ?? ?? ?? 84 C0 75 09"},
     &g_addr.construction_register},
    // Structures for other players (docs/re/structures.md "recipe"): the factory by kind, and the init that sets the
    // transform, the owner (2 = another player's, type 0x400 | kind) and the id.
    {{"construction_make", "48 89 5C 24 10 57 48 83 EC 20 0F B6 FA 33 DB 83 FF 22"}, &g_addr.construction_make},
    {{"construction_init", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 4C 8B 15"}, &g_addr.construction_init},
    // In the sequence update (0x81E9F8): cmp [event+0x40], 0; cmp [skip request], 0. Cleared only when it is used.
    {{"skip_request", "45 38 66 40 0F 84 ?? 02 00 00 44 38 25 ?? ?? ?? ?? 74 48 49 8B 06 49 8B CE 41 8B 5E 20", 13, scan::Read::rel32}, &g_addr.skip_request},
    {{"construction_remove", "40 53 48 83 EC 40 8B D1 8B D9 E8 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 8B 0D"}, &g_addr.construction_remove},
    {{"online_sign_in", "48 89 74 24 10 57 48 83 EC 20 80 79 08 03 0F B6 F2 48 8B F9 0F 84"}, &g_addr.online_sign_in},
    {{"network_error_update", "40 53 41 54 48 81 EC A8 00 00 00 C5 F8 29 B4 24 80 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 70 48 8B 41 18 45 33 E4"}, &g_addr.network_error_update},
    {{"field_rope_refresh", "48 8B 81 30 04 00 00 4C 8B C1 48 85 C0 0F 84 ?? ?? ?? ?? 48 8B 80 10 03 00 00 45 33 DB"}, &g_addr.field_rope_refresh},
    {{"field_rope_start", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B F9 E8 ?? ?? ?? ?? 48 8B 1D ?? ?? ?? ?? B8 01 00 00 00 66 87 83 8A 00 00 00"}, &g_addr.field_rope_start},
    {{"field_rope_points", "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ?? ?? ?? ?? C5 F8 57 C0 C5 FA 2A 87 74 08 00 00"}, &g_addr.field_rope_points},
    {{"online_can_sign_in", "40 53 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 80 7B 08 03 74 4B 48 8B 03 48 8B CB FF 50 70 84 C0 75 3E"}, &g_addr.online_can_sign_in},
    {{"construction_fill", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 0F B6 41 28 48 8B DA 88 02 48 8B F9"}, &g_addr.construction_fill},
    {{"road_is_complete", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 8B F2 48 8D 5F 28 48 8B CB FF 15 ?? ?? ?? ?? B9 C8 00 00 00"},
     &g_addr.road_is_complete},
    {{"construction_cost", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 7C 24 60 33 C0 BE 05 00 00 00"},
     &g_addr.construction_cost},
    {{"construction_save_one", "44 89 44 24 18 53 41 55 41 57 48 83 EC 60"}, &g_addr.construction_save_one},
    // What a structure shows once its entity is there (docs/re/structures.md, "The printing animation"): while it is printed,
    // another player's gets a short effect (+0x198), yours the full one (+0x190). The second is the next call in there.
    {{"construction_appear", "48 8B C4 48 89 58 10 48 89 70 18 57 41 54 41 55 41 56 41 57 48 81 EC 50 01 00 00 C5 F8 29 70 C8 C5 F8 29 78 B8 C5 78 29 40 A8 48 8B F9 E8"},
     &g_addr.construction_appear},
    {{"construction_appear_next", "4C 8B DC 55 57 41 56 48 81 EC 00 01 00 00 48 8B 05 ?? ?? ?? ?? 4D 8B F0 48 8B FA 48 8B E9"},
     &g_addr.construction_appear_next},
    // What the missions are told (docs/re/structures.md, "A story order's tower"): the send, and the message a structure's
    // finished print makes (0x127C220 "LevelUpEnd").
    {{"mission_tell", "40 53 57 41 56 48 83 EC 30 41 8B F8"}, &g_addr.mission_tell},
    {{"point_notify_vtable", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 60 4C 8B 81 A0 00 00 00 48 8D 05 ?? ?? ?? ??", 30,
      scan::Read::rel32}, &g_addr.point_notify_vtable},
    // Network areas (docs/re/progress-sync-spec.md part c, qpid.cpp): the script setters read the manager themselves
    // (mov rcx, [rip+global]; mov rcx, [rcx]); the lookup's two hash tables are at manager +8 and +0x18.
    {{"qpid_state_by_id", "8B C1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 0E 48 8B 09 44 0F B6 C2 8B D0 E9 ?? ?? ?? ?? C3 CC CC CC 8B C1"},
     &g_addr.qpid_state_by_id},
    {{"qpid_global", "8B C1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 0E 48 8B 09 44 0F B6 C2 8B D0 E9 ?? ?? ?? ?? C3 CC CC CC 8B C1", 5,
      scan::Read::rel32}, &g_addr.qpid_global},
    {{"qpid_bandwidth_by_id", "8B C1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 0E 48 8B 09 44 0F B6 C2 8B D0 E9 ?? ?? ?? ?? C3 CC CC CC 48 83 EC 28"},
     &g_addr.qpid_bandwidth_by_id},
    // What the game's own script does besides when it connects an area (docs/re/area-sync.md, "What the game's own script does").
    {{"qpid_unlock", "4C 8B DC 55 57 49 8D 6B A1 48 81 EC D8 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 27 49 89 73 10 4C 8D 0D ?? ?? ?? ?? 4D 89 63 18 33 FF"},
     &g_addr.qpid_unlock},
    {{"qpid_level_up_event", "40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 85 C0 74 28 48 8B 40 38 48 8B 58 18 48 85 DB 74 1B 48 8B 03 48 8B CB FF 50 10 84 C0 74 0E 48 8B 43 60 0F B6 40 28"},
     &g_addr.qpid_level_up_event},
    {{"qpid_by_id", "48 89 5C 24 08 89 54 24 10 57 48 83 EC 20 48 8B D9"}, &g_addr.qpid_by_id},
    {{"construction_take_down", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 08"},
     &g_addr.construction_take_down},
    {{"construction_pass", "4C 8B DC 55 57 41 56 49 8D 6B A1 48 81 EC C0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 17 48 8D B9 70 03 00 00 C6 81 51 07 00 00 00"},
     &g_addr.construction_pass},
    {{"paint_wash", "48 8B C4 44 88 48 20 44 89 40 18 89 50 10 48 89 48 08 53 56 41 54 41 56 48 81 EC 98 01 00 00 45 33 E4 4C 63 D2"},
     &g_addr.paint_wash},
    {{"quake_play", "40 53 48 83 EC 30 45 0F B6 D0 48 8B D9 4C 8B 81 98 00 00 00 4D 85 C0 74 ?? 48 8B 42 08 45 32 C9 49 39 40 18"},
     &g_addr.quake_play},
    {{"quake_start_far", "40 56 48 83 EC 50 C5 F8 10 01 48 89 6C 24 68 48 8B E9 48 89 7C 24 70 48 8B 3D ?? ?? ?? ?? C5 F8 11 44 24 20 48 8D B7 40 36 00 00"},
     &g_addr.quake_start_far},
    // CanStartCutscene, a script function: no while knot space, game over, faint, death or some menus (docs/re/party-vote.md).
    {{"scene_can_start", "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 B9 00 C4 00 00 00 02 00 00"}, &g_addr.scene_can_start},
    // SequenceNetworkInstance's start: 8 direct callers besides the script one; rcx the instance, +0x58 its resource.
    {{"scene_sequence_start", "4C 8B DC 56 48 81 EC B0 02 00 00 48 8B 05 ?? ?? ?? ??"}, &g_addr.scene_sequence_start},
    // The debug "play scene" button (docs/re/play-scene.md). ResumeSequenceNetwork 0x49D510 is the same but for the tail.
    {{"scene_start_by_key", "48 83 EC 28 48 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 16 E8 ?? ?? ?? ?? 48 85 C0 74 0C 48 8B D0 48 83 C4 28 E9 ?? ?? ?? ?? 48 83 C4 28 C3 CC CC E9"},
     &g_addr.scene_start_by_key},
    {{"scene_manager", "48 83 EC 28 48 8B D1 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 16 E8 ?? ?? ?? ?? 48 85 C0 74 0C 48 8B D0 48 83 C4 28 E9 ?? ?? ?? ?? 48 83 C4 28 C3 CC CC E9",
      10, scan::Read::rel32},
     &g_addr.scene_manager},
    {{"scene_stop", "48 85 C9 74 24 83 79 70 00 75 14 48 83 B9 00 01 00 00 00 75 0A 48 83 B9 08 01 00 00 00 74 0A 41 B0 03 B2 01 E9"},
     &g_addr.scene_stop},
    // Live DSWeatherManager map sample (weather.md). Third lane drives GetRainyCondition.
    {{"weather_sample", "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 48 83 EC 60 C5 F8 29 70 E8 C5 F8 29 78 D8 C5 78 29 40 C8 C5 78 29 48 B8 65 48 8B 04 25 58 00 00 00 48 8B F9"},
     &g_addr.weather_sample},

    {{"weather_reset_forecast", "48 8B 05 ?? ?? ?? ?? 48 85 C0 74 41 C5 FA 10 80 C8 68 00 00 C5 FA 5C 0D"},
     &g_addr.weather_reset_forecast},
    {{"weather_set_forecast_direct", "4C 8B 0D ?? ?? ?? ?? 4D 85 C9 74 39 80 FA 0E 74 34 4D 63 81 C0 68 00 00"},
     &g_addr.weather_set_forecast_direct},
    {{"weather_set_forecast", "40 56 48 83 EC 20 48 83 3D ?? ?? ?? ?? 00 8B F2 0F 84 12 01 00 00 48 89 5C 24 30 49 C7 C0 FF FF FF FF 33 DB"},
     &g_addr.weather_set_forecast},
    {{"weather_set_direct_type", "48 83 EC 68 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 50 48 83 3D ?? ?? ?? ?? 00 74 70 8B 84 24 90 00 00 00 89 44 24 3C"},
     &g_addr.weather_set_direct_type},
    {{"weather_set_direct_ex", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 0F B7 F1 41 0F B6 F8 0F B6 EA 48 85 DB"},
     &g_addr.weather_set_direct_ex},
    {{"weather_region_of_player", "48 83 EC 48 4C 8B 05 ?? ?? ?? ?? 4D 85 C0 0F 84 9F 00 00 00 48 8B 05 ?? ?? ?? ?? 48 85 C0 74 23 48 8B 48 40 48 63 40 38"},
     &g_addr.weather_region_of_player},
    // Structures (docs/re/structures.md): the script natives, each from its registration in ConstructionExportedFunctions
    // (name lea 0x12D04DE / 0x12D0F5C); the engine free is the one the collector jumps to at its end (0x12CD95D).
    {{"construction_collect", "4C 8B DC 49 89 5B 08 49 89 6B 10 49 89 73 18 49 89 7B 20 41 56 48 81 EC A0 00 00 00 48 8B 35 ?? ?? ?? ?? 33 C0 C4 C1 7B 10 40 10 C4 C1 78 29 73"},
     &g_addr.construction_collect},
    {{"construction_entity", "48 85 D2 74 38 53 48 83 EC 20 48 8B DA 8B D1 E8 ?? ?? ?? ?? 48 85 C0 75 09 48 89 03 48 83 C4 20 5B C3 48 8B 40 08"},
     &g_addr.construction_entity},
    {{"engine_free", "48 89 5C 24 10 57 48 83 EC 20 8B FA 48 8B D9 E8 ?? ?? ?? ?? 84 C0 74 4B 65 48 8B 04 25 58 00 00 00 8D 5F 0F"},
     &g_addr.engine_free},
    // The baggage manager's range query (docs/re/floor-cargo.md, docs/re/scan-cargo.md): ~30 callers, scans among them.
    {{"baggage_range_query", "40 53 B8 E0 29 01 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 40 29 01 00 48 89 B4 24 D8 29 01 00"},
     &g_addr.baggage_range_query},
    // DSLadder starts (0x12E73B0): falls if its owner is this player and it is new, else lies still (docs/re/structures.md).
    {{"ladder_start", "48 89 5C 24 20 55 48 83 EC 40 48 89 7C 24 60 48 8B D9 E8 ?? ?? ?? ?? 48 8B 7B 38 48 8D 15 ?? ?? ?? ?? 48 85 FF BD A0 00 00 00"},
     &g_addr.ladder_start},
    // Queues a sign request, takes the manager's lock itself (0x1294750, docs/re/signs.md).
    {{"signboard_request", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 48 8B F2 48 8D 9F E0 01 00 00"},
     &g_addr.signboard_request},
    // Takes a sign away (0x12947B0, docs/re/signs.md).
    {{"signboard_remove", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 41 0F B6 E9 48 81 C3 E0 01 00 00"},
     &g_addr.signboard_remove},
    // Sets one of a model's values, its light colour and the like, adding it if none is (0x33B0C0, docs/re/gear-lights.md).
    {{"art_value_add", "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B D9 41 8B F9"}, &g_addr.art_value_add},
    // Gives an Odradek's head its light colour (0xDD6A80, docs/re/gear-lights.md).
    {{"odradek_colour", "40 55 48 8B EC 48 81 EC 80 00 00 00 48 89 5C 24 78"}, &g_addr.odradek_colour},
    // The Odradek flashlight's update: aims it with the local camera (0xDD4200, docs/re/copy-scan-direction.md).
    {{"manual_light_update", "40 53 48 83 EC 40 4C 8B 49 10 48 8B D9 4C 63 51 18 49 8B 51 58 4F 8D 04 52 42 8B 4C C2 08 85 C9 0F 84"},
     &g_addr.manual_light_update},
    // DSSignboardManager's update step that makes a DSSignboardInfo for each queued 0x90-byte request (count +0x58,
    // array +0x60); the made signs are at +0xB0 (count +0xA8). Every placed sign goes through it (docs/re/signs.md, #69).
    {{"signboard_create_batch", "41 55 48 81 EC F0 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 01 00 00 48 63 41 58 4C 8B E9"},
     &g_addr.signboard_create_batch},
    {{"bullet_add", "40 53 41 57 48 83 EC 48 4C 89 6C 24 38 4C 8B EA 4C 89 74 24 30 4C 8B 35 ?? ?? ?? ?? 49 8D 9E 30 9F 29 00"},
     &g_addr.bullet_add},
    // The bullet record's constructor: zeroes it, empty object references at +0x08/+0x28/+0x48, +0x04 = 0x4500,
    // +0xA4 = -1.0f, +0x11C = 0x36 (docs/re/gun-shots.md "Replay").
    {{"bullet_make", "48 89 5C 24 10 48 89 6C 24 18 56 57 41 57 48 83 EC 20 45 33 FF 48 C7 81"}, &g_addr.bullet_make},
    // Releases a 0x20-byte object reference (pointer, list links, self): the player's bullet site calls it on the
    // record's three references after adding the bullet (0x2010EE0..0x2010EF4).
    // Links an object reference whose +0 was just set to an object (+0x20 of an entity): the record copy 0x1FA83B0
    // sets +0 then calls it.
    {{"ref_link", "40 57 48 83 EC 20 48 8B F9 48 8B 09 48 85 C9 74"}, &g_addr.ref_link},
    {{"ref_release", "40 57 48 83 EC 20 48 8B F9 48 8B 09 48 85 C9 0F"}, &g_addr.ref_release},
    // DSSprayBehaviorComponent: stops the spray's looping effect ([comp+0x6F8], effect id +0x6F0) and clears both; the
    // spray's start (vtable +0x260, 0x1FE9F00) calls it first, the trigger release at 0x1FE95B9 (docs/re/gun-shots.md,
    // "Real fire effect and sound").
    // The case a gun is drawn out of (docs/re/gun-shots.md "Gun case break", #8).
    {{"ground_search", "4C 8B DC 49 89 5B 18 56 57 41 56 48 81 EC B0 02 00 00"}, &g_addr.ground_search},
    {{"effect_call", "48 83 EC 28 4C 8B C9 48 85 C9 0F 84 ?? ?? ?? ?? 48 89 7C 24 20 48 8B B9 D8 00 00 00 48 8B CA 48 89 5C 24 38 E8 ?? ?? ?? ?? 89 44 24 30 48 85 FF 74 09 48 81 C7 A8 00 00 00 EB 1C 49 8D 89 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 53"}, &g_addr.effect_call},
    {{"effect_stop", "48 83 EC 28 4C 8B C9 48 85 C9 0F 84 ?? ?? ?? ?? 48 89 7C 24 20 48 8B B9 D8 00 00 00 48 8B CA 48 89 5C 24 38 E8 ?? ?? ?? ?? 89 44 24 30 48 85 FF 74 09 48 81 C7 A8 00 00 00 EB 1C 49 8D 89 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 50"}, &g_addr.effect_stop},
    // Play a named ArtParts effect by collection index on the collection's target. See character-perks.md.
    {{"effect_play_index", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 4C 63 EA 33 ED 49 8B F5 45 0F B6 E0 48 C1 E6 04"}, &g_addr.effect_play_index},
    // Makes one component on an entity: every effect started on it comes through here (fxprobe.cpp, log only).
    {{"component_add", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 60 49 8B E8 48 8B DA 48 8B F9 48 85 D2 0F 84 E6 00 00 00 48 8B"}, &g_addr.component_add},
    // Ties the message handlers of a component just made to it (looksonly.cpp, docs/re/grab-hunters.md).
    {{"component_bind", "48 89 5C 24 08 48 89 74 24 10 4C 89 4C 24 20 57 48 83 EC 20 48 8B FA 49 8B D8 48 8D 54 24 48"}, &g_addr.component_bind},
    // Fills the list of button values the game works from, for every kind of controller (pad.cpp, docs/re/controller-input.md).
    {{"pad_read", "48 8B C4 48 89 58 08 55 56 57 41 56 41 57 48 8D A8 58 FD FF FF 48 81 EC 80 03 00 00 C5 F8 29 70 C8"}, &g_addr.pad_read},
    // Stop the weak handles in one indexed effect list, leaving its allocation reusable.
    {{"effect_stop_index", "40 55 48 83 EC 50 48 8B 29 3B 51 10 0F 8D C9 00 00 00 48 89 5C 24 60 48 89 74 24 68 48 89 7C 24 70 48 63 F2 48 C1 E6 04 48 03 71 18"}, &g_addr.effect_stop_index},
    {{"gun_case_build", "4C 8B DC 55 41 55 41 56 41 57 49 8D 6B B8"}, &g_addr.gun_case_build},
    {{"part_let_go", "40 53 48 83 EC 20 48 8B D9 48 8B 89 C0 00 00 00 48 85 C9 0F 84 ?? ?? ?? ??"}, &g_addr.part_let_go},
    {{"part_push", "40 53 4C 8B 89 D0 00 00 00 4D 8B D8"}, &g_addr.part_push},
    {{"spray_stop", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 81 F8 06 00 00 33 ED 48 85 C0 48 8B F1 48 8D 58 E0 48 0F 44 DD 48 85 DB 74 5E"},
     &g_addr.spray_stop},
    {{"weapon_fire_request", "48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8B DA 48 8B CA E8 ?? ?? ?? ?? 48 3B C7 0F 85 ?? ?? ?? ?? 80 7F 58 03"},
     &g_addr.weapon_fire_request},
    {{"time_of_day_glide", "48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 48 8B 49 58 C5 F8 28 D1 C5 F8 28 C8 E9"},
     &g_addr.time_of_day_glide},
    {{"time_of_day_set", "48 83 EC 58 48 8B 0D ?? ?? ?? ?? C5 F8 28 D0 48 85 C9 74 ?? 48 8B 49 58 C5 F8 29 74 24 40 C5 FA 10 59 20"},
     &g_addr.time_of_day_set},
    // The music player (docs/re/music-player.md, src/mod/music.cpp). 1.0.48.0 has no match for music_resume: no music there.
    {{"music_current", "48 83 EC 28 44 0F B6 C9 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 44 0F B6 81 10 19 00 00"}, &g_addr.music_current},
    {{"music_global", "48 83 EC 28 44 0F B6 C9 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? 44 0F B6 81 10 19 00 00", 11, scan::Read::rel32}, &g_addr.music_global},
    {{"music_play", "40 57 48 83 EC 20 80 7A 35 00 48 8B F9"}, &g_addr.music_play},
    {{"music_pause", "48 89 5C 24 10 57 48 83 EC 20 48 8B F9 48 8B 89 18 19 00 00"}, &g_addr.music_pause},
    {{"music_resume", "40 57 48 83 EC 20 0F B6 81 10 19 00 00 48 8B F9 3C 03"}, &g_addr.music_resume},
    {{"music_stop", "48 89 5C 24 08 57 48 83 EC 20 8B FA 48 8B D9 85 D2 79 07"}, &g_addr.music_stop},
    {{"music_seconds", "48 83 EC 28 48 83 B9 18 19 00 00 00"}, &g_addr.music_seconds},
    {{"menu_can_apply_move", "48 89 5C 24 10 48 89 74 24 18 57 B8 40 40 02 00"}, &g_addr.menu_can_apply_move},
    {{"pickup_action", "40 53 56 57 41 56 B8 08 82 04 00 E8"}, &g_addr.pickup_action},
    {{"baggage_move_into", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 41 0F B6 F8"}, &g_addr.baggage_move_into},
    // The first pick-up of a piece (0x12225E0): books it on its order and tells the missions "PickBaggage", once per
    // record (docs/re/posts-sync.md, last section).
    {{"baggage_first_pick", "48 89 5C 24 20 55 56 57 48 8B EC 48 83 EC 60 F7 81 EC 00 00 00 00 00 02 00"},
     &g_addr.baggage_first_pick},
    // The message it sends, and what a mission's script then asks (docs/re/posts-sync.md, "IsAllBaggagesCarriedByPlayer").
    {{"player_notify_vtable", "48 89 5C 24 20 55 56 57 48 8B EC 48 83 EC 60 F7 81 EC 00 00 00 00 00 02 00", 0x244, scan::Read::rel32},
     &g_addr.player_notify_vtable},
    {{"order_all_picked", "48 89 5C 24 08 48 89 74 24 10 57 B8 10 10 00 00"}, &g_addr.order_all_picked},
    {{"order_some_picked", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 B8 10 10 00 00"}, &g_addr.order_some_picked},
    {{"baggage_extract", "4C 8B DC 48 81 EC E8 00 00 00 48 8B 84 24 C0 01 00 00"}, &g_addr.baggage_extract},
    {{"baggage_request", "40 56 41 56 41 57 48 83 EC 40 48 83 79 10 00 4D 8B F8"}, &g_addr.baggage_request},
    {{"baggage_consume", "4C 8B DC 48 81 EC F8 00 00 00 8B 91 EC 00 00 00"}, &g_addr.baggage_consume},
    {{"delivery_put", "40 55 53 48 8D AC 24 88 DD FE FF B8 78 23 01 00"}, &g_addr.delivery_put},
    // The hand-in list builder 0x13C8D20, its clear 0x13C89D0, and the menu global 0x619C7D0 (read in 0x13D0260's
    // mov rsi, [rip+x]): the partner hand-in check (handinprobe.cpp, docs/re/shared-orders-design.md step 4).
    {{"delivery_list_build", "40 55 53 57 41 55 48 8D AC 24 C8 00 FB FF B8 38 00 05 00"}, &g_addr.delivery_list_build},
    {{"delivery_list_clear", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 C7 41 30 FF FF FF FF 48 8B D9 C7 41 3C 00 00 00 00"},
     &g_addr.delivery_list_clear},
    {{"delivery_put_do", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? 48 83 C1 08 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? C5 F0 57 C9 48 8B 48 10 48 81 C1 10 02 00 00 48 83 C4 28 E9"},
     &g_addr.delivery_put_do},
    {{"delivery_shelve", "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 35 ?? ?? ?? ?? 48 8B 5E 30 48 63 46 28 48 8D 3C C3"},
     &g_addr.delivery_shelve},
    {{"delivery_menu_global", "57 48 83 EC 20 48 8B 35 ?? ?? ?? ?? 48 8B 5E 30 48 63 46 28 48 8D 3C C3", 8, scan::Read::rel32},
     &g_addr.delivery_menu_global},
    {{"mission_deliver", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 49 8B F1 48 8B EA"},
     &g_addr.mission_deliver},
    {{"mission_notify", "4C 8B DC 49 89 4B 08 55 53 41 55 41 57 49 8D 6B B8"}, &g_addr.mission_notify},
    {{"game_pause_set", "38 91 B8 01 00 00 74 45 88 91 B8 01 00 00 84 D2"}, &g_addr.game_pause_set},
    {{"use_sensor_enter", "48 81 EC 88 00 00 00 48 8B 41 08 45 33 D2 4C 8B 41 10 4C 8B C9 48 8B 50 68"}, &g_addr.use_sensor_enter},
    {{"scan_launch", "48 89 5C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 81 EC 80 00 00 00 4C 8B 15 ?? ?? ?? ?? 4D 8B F9"},
     &g_addr.scan_launch},
    {{"hud_status_update", "40 56 57 48 81 EC 68 01 00 00 48 8B F1"}, &g_addr.hud_status_update},
    {{"fact_bool_set", "48 8B C4 53 55 56 57 48 83 EC 58 48 8D 59 08 44 88 48 20"}, &g_addr.fact_bool_set},
    {{"fact_int_set", "48 8B C4 53 55 56 57 48 83 EC 58 48 8D 59 08 44 89 48 08"}, &g_addr.fact_int_set},
    {{"fact_enum_set", "40 53 55 56 57 48 81 EC 98 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 80 00 00 00 C4 C1 78 10 01"}, &g_addr.fact_enum_set},
    {{"menu_result_eval", "4C 8B 41 08 48 8B 05 ?? ?? ?? ?? 8B 88 30 81 04 00"}, &g_addr.menu_result_eval},
    {{"menu_close", "40 56 48 83 EC 20 80 79 1E 01 48 8B F1 48 89 5C 24 38"}, &g_addr.menu_close},
    {{"open_page_enter", "40 55 53 57 41 54 41 57 48 8B EC 48 83 EC 70"}, &g_addr.open_page_enter},
    {{"page_close_result", "40 55 56 57 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 38 44 0F B6 C2"}, &g_addr.page_close_result},
    {{"condition_eval", "4C 8B DC 55 53 57 49 8D 6B A1 48 81 EC E0 00 00 00"}, &g_addr.condition_eval},
    {{"find_menu_tutorial", "48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 44 0F B6 FA"}, &g_addr.find_menu_tutorial},
    {{"node_advance", "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ?? ?? ?? ?? 80 7B 34 00"}, &g_addr.node_advance},
    {{"menu_work_global", "4C 8B 41 08 48 8B 05 ?? ?? ?? ?? 8B 88 30 81 04 00", 7, scan::Read::rel32}, &g_addr.menu_work_global},
    {{"weapon_create_by_id", "40 53 48 8B 1D ?? ?? ?? ?? 45 33 D2 48 63 43 30 85 C0 7E 24 4C 8B 4B 38 4C 8B D8 45 8B C2"}, &g_addr.weapon_create_by_id},
    {{"weapon_holster", "48 8B C4 56 41 56 48 81 EC C8 01 00 00 C5 F8 29 70 C8 C5 F8 29 78 B8 C5 78 29 40 A8 C5 78 29 48 98"}, &g_addr.weapon_holster},
    // Hats and glasses are told what they are and their colour (docs/re/worn-looks.md): from the glasses component's own send, 0xF39AAF.
    {{"ds_notify_vtable", "48 8D 05 ?? ?? ?? ?? C6 44 24 28 00 48 89 44 24 20 48 8D 54 24 20 0F B6 87 92 00 00 00", 3, scan::Read::rel32}, &g_addr.ds_notify_vtable},
    {{"item_colour", "80 FA 39 75 09 C5 FA 10 81 C8 6C 01 00 C3"}, &g_addr.item_colour},
    {{"equip_attach_helper", "40 53 56 57 41 54 41 57 48 81 EC E0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 90 00 00 00 45 33 E4 4D 8B F9"}, &g_addr.equip_attach_helper},
    {{"equip_set_anim", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 30 48 8B 81 C0 1D 00 00 33 ED"}, &g_addr.equip_set_anim},
    {{"equip_set_user", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 30 45 33 E4 48 8D 6A 20 48 85 D2"}, &g_addr.equip_set_user},
    {{"paint_sphere", "48 8B C4 48 89 58 18 48 89 70 20 55 41 54 41 55 41 56 41 57 48 8D 68 C8 48 81 EC 10 01 00 00 44 0F B6 7D 60 4D 8B E1 C5 F8 29 70 C8 C5 F8 29 78"},
     &g_addr.paint_sphere},
    {{"paint_flush", "48 89 5C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 B8 90 12 00 00 E8 ?? ?? ?? ?? 48 2B E0 80 B9 A5 02 00 00 00 48 8B D9"},
     &g_addr.paint_flush},
    // Finds the suit's model parts for the paint: the flush paints only what is in these lists (docs/re/suit-dirt.md).
    {{"paint_parts", "4C 8B DC 49 89 5B 20 55 48 81 EC 30 04 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 28 04 00 00 33 DB 48 8B E9"},
     &g_addr.paint_parts},
    {{"component_ready_a", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 80 79 55 00 48 8B F9 0F 85 ?? ?? ?? ?? 80 79 56 00"},
     &g_addr.component_ready_a},
    {{"component_ready_b", "48 89 74 24 18 57 48 83 EC 30 80 79 50 00 48 8B F9 0F 84 ?? ?? ?? ?? 48 63 81 80 00 00 00 40 B6 01"},
     &g_addr.component_ready_b},
    {{"player_state_notify", "48 89 5C 24 20 56 57 41 56 48 81 EC 60 02 00 00 48 8D 99 B0 06 00 00 48 8B F2 4C 8D B3 50 01 00 00"},
     &g_addr.player_state_notify, Build::v1_0_48},
    {{"player_state_notify", "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC 60 02 00 00 48 8D 99 B0 06 00 00 48 8B F2 4C 8D B3 50 01 00 00"},
     &g_addr.player_state_notify, Build::v1_10_89},
    {{"entity_update_after", "48 89 6C 24 20 56 41 56 41 57 48 83 EC 60 48 8B F1 45 8B F9 48 8D 0D ?? ?? ?? ?? 49 8B E8 4C 8B F2 FF 15"},
     &g_addr.entity_update_after},
    {{"entity_set_rate", "40 53 56 48 83 EC 38 0F B6 DA 48 8B F1 38 91 2C 02 00 00 0F 84"}, &g_addr.entity_set_rate},
    {{"entity_set_visible", "40 53 55 48 83 EC 38 48 8B 81 98 00 00 00 0F B6 EA D0 E8 48 8B D9 24 01 3A D0"},
     &g_addr.entity_set_visible},
    // Art-parts controller setters (docs/re/hair-and-hidden-parts.md; named in PorterModFramework's pattern table,
    // found as the calls of DSPlayerModelControlVisibilityApply 0xEB8A70): they differ in the byte stored, +0x2C / +0x2E.
    {{"art_controller_visible", "48 89 74 24 10 57 48 83 EC 20 88 51 2C 0F B6 FA 48 8B F1 84 D2"}, &g_addr.art_controller_visible},
    {{"art_controller_shadow", "48 89 74 24 10 57 48 83 EC 20 88 51 2E 0F B6 FA 48 8B F1 84 D2"}, &g_addr.art_controller_shadow},
    {{"entity_set_flag40", "48 89 5C 24 08 57 48 83 EC 20 0F B6 FA 84 D2 74 14 48 B8 00 00 00 00 00 01 00 00 F0 48 09 81 98 00 00 00"}, &g_addr.entity_set_flag40},
    {{"reserved_start_do", "48 83 EC 38 48 83 3D ?? ?? ?? ?? 00 0F 84 ?? ?? ?? ?? 48 8B 02"}, &g_addr.reserved_start_do},
    {{"request_start_mission", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 49 8B F8 48 8B F1 48 85 D2"},
     &g_addr.request_start_mission},
    {{"mission_system_global", "48 83 EC 38 48 83 3D ?? ?? ?? ?? 00 0F 84 ?? ?? ?? ?? 48 8B 02", 7, scan::Read::rel32, 1},
     &g_addr.mission_system_global},
    {{"query_triggers_at", "4C 8B DC 48 83 EC 58 49 89 5B 08 48 8B C2 33 D2"}, &g_addr.query_triggers_at},
    {{"compartment_shadow_set", "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 40 41 0F B6 F8 88 54 24 30 0F B6 F2 C6 44 24 28 00 48 8D 05 ?? ?? ?? ?? 41 B8 01 00 00 00 48 8D 54 24 20 48 89 44 24 20 48 8B D9 E8 ?? ?? ?? ?? 40 88 B3 2F 02 00 00"}, &g_addr.compartment_shadow_set},
    {{"glow_msg_vtable", "48 8D 05 ?? ?? ?? ?? 48 89 84 24 C0 00 00 00 8B 05 ?? ?? ?? ?? C5 F9 57 C0 89 84 24 10 01 00 00", 3, scan::Read::rel32}, &g_addr.glow_msg_vtable},
    {{"glow_msg_scale", "48 8D 05 ?? ?? ?? ?? 48 89 84 24 C0 00 00 00 8B 05 ?? ?? ?? ?? C5 F9 57 C0 89 84 24 10 01 00 00", 17, scan::Read::rel32}, &g_addr.glow_msg_scale},
    {{"glow_msg_block", "48 8D 05 ?? ?? ?? ?? 48 89 84 24 C0 00 00 00 8B 05 ?? ?? ?? ?? C5 F9 57 C0 89 84 24 10 01 00 00 48 8D 84 24 30 01 00 00 C5 F8 11 84 24 D8 00 00 00 C5 FC 10 05 ?? ?? ?? ??", 53, scan::Read::rel32}, &g_addr.glow_msg_block},
    {{"entity_send_msg", "C6 84 24 C8 00 00 00 00 48 8D 94 24 C0 00 00 00 45 33 C0 C5 F8 77 E8 ?? ?? ?? ?? 48 83 C3 08 48 3B DE 75 ?? 48 8D 8C 24 30 01 00 00 C5 F8 77 E8 ?? ?? ?? ??", 23, scan::Read::rel32}, &g_addr.entity_send_msg},
    {{"msg_release", "C6 84 24 C8 00 00 00 00 48 8D 94 24 C0 00 00 00 45 33 C0 C5 F8 77 E8 ?? ?? ?? ?? 48 83 C3 08 48 3B DE 75 ?? 48 8D 8C 24 30 01 00 00 C5 F8 77 E8 ?? ?? ?? ??", 48, scan::Read::rel32}, &g_addr.msg_release},
    {{"menu_end", "40 56 41 57 B8 98 E6 03 00 E8 ?? ?? ?? ??"}, &g_addr.menu_end},
    {{"slot_sync", "48 89 5C 24 18 48 89 6C 24 20 56 B8 50 40 02 00"}, &g_addr.slot_sync},
    {{"slot_insert", "40 53 41 57 48 81 EC 98 00 00 00 83 BA 00 20 01 00 00"}, &g_addr.slot_insert},
    {{"slot_detach_list", "48 8B C4 4C 89 48 20 44 88 40 18 53"}, &g_addr.slot_detach_list},
    {{"slot_detach_all", "4C 8B DC 55 57 49 8D AB 38 FF FF FF 48 81 EC B8 01 00 00 48 8B 05 ?? ?? ?? ??"},
     &g_addr.slot_detach_all},
    {{"baggage_set_transform", "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 4C 89 74 24 20 41 57 48 81 EC D0 00 00 00"},
     &g_addr.baggage_set_transform},
    // Recompute game time after the slow-motion mixer sets the current and target scales.
    {{"menu_world_predicate", "48 8B 05 ?? ?? ?? ?? 8B 80 60 01 00 00 48 0F BA E0 09 72 4C 48 8B 05 ?? ?? ?? ??"}, &g_addr.menu_world_predicate},
    // Selector scene capture, #94 (cargo-world-and-pause.md). Guard the bypass by the exact pause caller.
    {{"wheel_toggle", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 48 8B F1 48 8D 9F 80 01 00 00 48 8B CB 84 D2"}, &g_addr.wheel_toggle},
    {{"wheel_pause_return", "B2 02 48 8B 01 FF 50 40 48 8B 86 00 01 00 00 80 B8 70 01 00 00 00 75 ?? C6 80 70 01 00 00 01", 8}, &g_addr.wheel_pause_return},
    {{"menu_world_return", "E8 ?? ?? ?? ?? 84 C0 74 6E 40 38 B7 B9 01 00 00 75 0E 44 88 AF BA 01 00 00 44 88 AF BC 01 00 00", 5}, &g_addr.menu_world_return},
    {{"game_time_scale", "8B 41 20 C5 FA 10 81 D8 01 00 00 C5 E0 57 DB 85 C0 7E 31 80 B9 88 0B 00 00 00"}, &g_addr.game_time_scale},
    {{"game_pause", "40 56 48 83 EC 20 FF 41 20 83 79 20 01"}, &g_addr.game_pause},
    {{"game_unpause", "48 89 6C 24 18 56 48 83 EC 20 83 41 20 FF"}, &g_addr.game_unpause},
    {{"order_event", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 40 45 8B F0 48 8B EA"},
     &g_addr.order_event},
    // Adds an order to the list the grading page shows, once; RequestMissionSuccess calls it at a terminal (party-vote.md, 12-23).
    {{"order_graded", "48 89 5C 24 08 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 48 8B DA 48 81 C7 C8 00 00 00"}, &g_addr.order_graded},
    // (node instance): only reads the node's resource (+8) and its network (+0x10) (party-vote.md, 12-23).
    {{"scene_node_may", "40 53 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 48 8B 59 08"}, &g_addr.scene_node_may},
    {{"shelf_deliver", "4C 8B DC 56 48 81 EC F0 00 00 00 48 8B 42 38"}, &g_addr.shelf_deliver},
    {{"vehicle_saved", "40 53 48 83 EC 20 83 B9 90 04 00 00 03 48 8B D9"}, &g_addr.vehicle_saved},
    {{"lifecycle_event", "40 55 48 83 EC 50 48 63 EA 83 FD 08"}, &g_addr.lifecycle_event},
    {{"backup_player", "48 8B C4 48 89 50 10 53 57 41 55 48 83 EC 60"}, &g_addr.backup_player},
    {{"restore_backup", "48 8B C4 4C 89 40 18 48 89 50 10 57 41 56"}, &g_addr.restore_backup},
    // ModelControl_SetSkeleton 0xEBB5B0: the exoskeleton's art parts (and a Lv2/Lv3 attachment entity at +0x2DF0)
    {{"model_control_skeleton", "48 89 5C 24 18 48 89 74 24 20 55 57 41 56 48 8B EC 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F0 33 FF"},
     &g_addr.model_control_skeleton},
    // The suit's life light 0xE9D550 (0xE9D6DD) and battery light 0xE9B690 (0xE9C3C7): their colour tables
    {{"player_system_global", "48 8B 05 ?? ?? ?? ?? C5 FA 10 3D ?? ?? ?? ?? 48 8B 8F E8 56 00 00", 3, scan::Read::rel32},
     &g_addr.player_system_global},
    {{"battery_palette_global", "48 8B 05 ?? ?? ?? ?? 48 8B 48 50 C5 F8 10 71 30", 3, scan::Read::rel32},
     &g_addr.battery_palette_global},
    // DSPlayerEntity::MsgPrepareForRemoval 0xDC1B00: mov rdx,[rbx+0x5668]; ...; mov rcx,[rip+manager]; ...; jmp remove
    {{"marker_manager", "48 8B 93 68 56 00 00 48 85 D2 74 11 48 8B 0D ?? ?? ?? ?? 48 83 C4 20 5B E9 ?? ?? ?? ??", 15,
      scan::Read::rel32},
     &g_addr.marker_manager},
    {{"marker_remove", "48 8B 93 68 56 00 00 48 85 D2 74 11 48 8B 0D ?? ?? ?? ?? 48 83 C4 20 5B E9 ?? ?? ?? ??", 25,
      scan::Read::rel32},
     &g_addr.marker_remove},
    // DSBaggageManager's carrier register 0x11CD040: mov rsi,[rip+manager]
    {{"baggage_manager", "48 89 7C 24 20 41 56 48 83 EC 30 48 8B 35 ?? ?? ?? ?? 48 8D 4C 24 20 48 8B DA 48 8D 96 48 67 03 00", 14,
      scan::Read::rel32},
     &g_addr.baggage_manager},
    // Adding materials to a station 0xB5D570: mov r10,[rip+system]
    {{"raw_material_system", "48 89 5C 24 10 57 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 50 4C 8B 15 ?? ?? ?? ??", 28,
      scan::Read::rel32},
     &g_addr.raw_material_system},
    {{"station_add", "48 89 5C 24 10 57 48 83 EC 60 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 50 4C 8B 15 ?? ?? ?? ??"}, &g_addr.station_add},
    // The menus' picks (docs/re/stations-sync.md): queueing one 0x399930: mov rbx,[rip+manager]; Fix 0x398E90; Undo 0x399160
    {{"menu_commands", "48 89 5C 24 08 57 48 83 EC 40 48 8B 1D ?? ?? ?? ?? B9 28 00 00 00", 13, scan::Read::rel32}, &g_addr.menu_commands},
    {{"menu_commands_fix",
      "48 89 5C 24 08 48 89 6C 24 18 48 89 74 24 20 48 89 54 24 10 57 41 54 41 55 41 56 41 57 48 83 EC 20 48 8B E9"},
     &g_addr.menu_commands_fix},
    {{"menu_commands_undo", "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 54 41 55 41 56 41 57 48 83 EC 20 44 8B F2"},
     &g_addr.menu_commands_undo},
    {{"baggage_node_qualifies", "48 89 5C 24 10 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20 41 8B F8 48 8B DA 41 F6 C0 04"},
     &g_addr.baggage_node_qualifies},
    {{"baggage_register", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B 35 ?? ?? ?? ?? 48 8D 4C 24 20 48 8B DA 48 8D 96 48 67 03 00"},
     &g_addr.baggage_register},
    // The suit install of DSPlayerStreamingControlComponent's update 0xE56660 (state 2, 0xE56941..0xE56960)
    {{"model_control_clear", "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 33 FF 48 8B 89 10 2E 00 00 48 85 C9"},
     &g_addr.model_control_clear},
    {{"model_control_variant", "80 B9 F8 2C 00 00 00 4C 8B C1 88 51 50 88 91 03 2D 00 00"}, &g_addr.model_control_variant},
    {{"component_send", "48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 50 48 8B F9 33 ED 48 8B 49 40 48 8B F2 48 85 C9 0F 84 ?? ?? ?? ??"},
     &g_addr.component_send},
    {{"mover_velocity", "40 53 48 83 EC 20 83 B9 E0 02 00 00 05 48 8B DA 75 15 C5 F8 10 81 C0 04 00 00"},
     &g_addr.mover_velocity},
    {{"mover_step", "48 8B C4 55 53 48 8D A8 48 FF FF FF 48 81 EC A8 01 00 00 48 89 70 08 48 8B D9 48 89 78 10 33 F6 49 8B F9 4C 89 60 18 4C 89 68 E8 4D 8B E8"},
     &g_addr.mover_step},
    // Fragile's jump (powervisual.cpp, underground.cpp). The first: the call in a function that starts one effect.
    {{"effect_create", "10 75 40 48 8B 51 28 48 8B 4B 48 48 89 7C 24 30 E8 ?? ?? ?? ??", 17, scan::Read::rel32}, &g_addr.effect_create},
    {{"effect_end", "40 53 48 83 EC 30 C7 44 24 28 00 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 44 24 20 48 8D 54 24 20 C5 F8 10 44 24 20 C5 F9 7F 44 24 20 48 8B D9 E8 ?? ?? ?? ?? 80 7B 50 00"},
     &g_addr.effect_end},
    {{"fall_guard", "48 8B 41 38 F7 80 F4 05 00 00 00 00 00 20 75 44 48 8B 80 40 13 00 00 80 78 71 00"}, &g_addr.fall_guard},
    // While Tomorrow is under the ground (underground.cpp)
    {{"eye_test", "48 8B C4 53 56 57 41 54 41 56 41 57 48 81 EC D8 01 00 00 4C 8B BC 24 38 02 00 00"}, &g_addr.eye_test},
    {{"hear_level", "48 89 5C 24 10 48 89 6C 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 30"}, &g_addr.hear_level},
    {{"close_test", "40 55 56 57 41 56 48 8D AC 24 48 FF FF FF 48 81 EC B8 01 00 00 80 79 38 00"}, &g_addr.close_test},
    {{"weight_sum", "48 83 EC 48 48 8B 51 30 48 63 41 28 4C 69 C0 D0 01 00 00 C5 F8 29 74 24 30"}, &g_addr.weight_sum},
    {{"stumble", "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 49 30 33 FF C5 F8 29 74 24 30"}, &g_addr.stumble},
    {{"anim_tag_active", "48 89 6C 24 18 56 48 83 EC 20 48 8B 01 8B EA 48 8B F1 FF 90 A0 00 00 00 3D FF FF 00 00 75 0D 32 C0 48 8B 6C 24 40 48 83 C4 20 5E C3 48 89 5C 24 30 8B D5 48 89 7C 24 38 48 8B CE 48 8B BE A8 08 00 00 48 8B 07 48 8B 98 D8 00 00 00"},
     &g_addr.anim_tag_active},
    // DSPlayerState's animation request flush (docs/re/partner-actions-spec.md (3)): the partner's one-shot actions
    {{"anim_flush", "41 56 48 83 EC 20 4C 8B F1 48 8B 49 30 48 8B 01"}, &g_addr.anim_flush},
    // The collision filter test 0x2426A30 (filter a, filter b): mov rbx,[rip+layer pair table]
    {{"collision_layer_table", "40 53 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 45 85 C0 45 8B D0 44 8B DA 44 0F 49 D2 45 0F 49 D8 45 85 D2 0F 88", 9,
      scan::Read::rel32},
     &g_addr.collision_layer_table},
    {{"capsule_set_filter", "48 89 5C 24 08 57 48 83 EC 30 48 8B D9 8B FA 48 8B 89 E8 00 00 00 C5 F8 29 74 24 20 C5 F8 28 F2 48 85 C9 74 09 48 8B 01 FF 90 60 02 00 00"},
     &g_addr.capsule_set_filter},
    {{"entity_set_art_parts", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 32 C0 48 8B 91 D8 00 00 00 48 8B D9 48 85 D2"},
     &g_addr.entity_set_art_parts},
    // Marks a baggage for deletion (or+ [b+0xE8] 8, queued at mgr+0x12178); about 60 gameplay callers (docs)
    {{"baggage_delete", "48 83 EC 38 48 89 5C 24 48 48 8B DA 48 89 7C 24 58 48 8D 91 38 67 03 00 48 8B F9 4C 89 74 24 30 48 8D 4C 24 20 E8"},
     &g_addr.baggage_delete},
    // Called by a carrier slot's drop 0x11873B0 when its carrier goes away: the partner's dropped baggage (docs)
    {{"baggage_release", "40 57 41 56 48 81 EC 48 01 00 00 F6 82 E8 00 00 00 02 48 8B FA 4C 8B F1 0F 85 ?? ?? ?? ?? B8 FF FF 00 00 66 39 82"},
     &g_addr.baggage_release},
    // Its removal: clears the record's handle (+0x08 = 0), and does nothing without one (docs/re/floor-cargo.md)
    {{"baggage_unindex", "48 89 6C 24 18 56 48 83 EC 20 F6 82 E8 00 00 00 02 48 8B EA 48 8B F1 0F"}, &g_addr.baggage_unindex},
    {{"baggage_set_parent", "41 56 48 83 EC 40 48 89 5C 24 58 48 8B D9 48 89 6C 24 60 48 8B EA 48 89 74 24 68 48 89 7C 24 38 48 85 D2"},
     &g_addr.baggage_set_parent},
    {{"player_life_global", "C6 41 38 01 48 8B 05 ?? ?? ?? ?? 48 8D 51 50 48 85 C9 48 8B F9 48 0F 44 D5 48 89 90 E8 06 00 00", 7,
      scan::Read::rel32},
     &g_addr.player_life_global},
    {{"entity_create", "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ??"},
     &g_addr.entity_create},
    // Entity::SetParent 0x12FB30 (child, parent, 1): used by the art parts (0x33C590) and the glove (0xF650F0).
    {{"entity_set_parent", "40 55 53 57 48 8D 6C 24 B9 48 81 EC B0 00 00 00 48 8B B9 80 00 00 00 48 8B D9"},
     &g_addr.entity_set_parent},
    {{"entity_place", "48 89 5C 24 08 48 89 74 24 10 57 48 81 EC C0 00 00 00 41 0F B6 F1 48 8B F9"}, &g_addr.entity_place},
    // Script export IsFalling 0x80DD10 (1.10.89.0).
    {{"human_is_falling", "48 83 EC 28 48 85 C9 75 07 32 C0 48 83 C4 28 C3 48 81 C1 A0 00 00 00 48 8D 15 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 C0 74 E1 48 8B 88 B8 01 00 00 48 8B 01 48 83 C4 28 48 FF A0 B8 01 00 00"},
     &g_addr.human_is_falling},
    // Hot springs (docs/re/hot-springs.md): the boring points' manager, read in 0xC6BAC0 (how many springs are dug).
    {{"boring_points_global", "48 8B 05 ?? ?? ?? ?? 48 8B FA C6 02 00 C7 01 00 00 00 00 8B 58 18", 3, scan::Read::rel32}, &g_addr.boring_points_global},
    // The call in the boring machine's start (0x130CD12) that puts its point in the set of those dug.
    {{"guid_set_add", "33 C0 48 8D 4E 10 F2 48 0F 38 F1 47 10 8B D0 4C 8D 47 10 F2 48 0F 38 F1 57 18 81 CA 00 00 00 80 E8", 33, scan::Read::rel32}, &g_addr.guid_set_add},
    // Hides or shows what covers a boring point; the game calls it after a load and when the place streams in.
    {{"boring_point_cover", "40 53 57 41 56 48 83 EC 40 48 8B 9A C8 01 00 00"}, &g_addr.boring_point_cover},
    // Every fast travel of the game goes through it: a building, a hot spring, the ship, a place (docs/re/fast-travel.md).
    {{"fast_travel_start", "48 89 5C 24 20 55 56 57 48 8D 6C 24 B9 48 81 EC B0 00 00 00 48 8B 01 48 8B F2 48 8B D9 33 FF FF 50 10"}, &g_addr.fast_travel_start},
    // The anchor point the ship lies at: +0x40 its object (GUID +0x10), +0x48 u16 map, +0x50 world transform.
    {{"ship_anchor", "40 53 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 44 24 30 48 8B 05 ?? ?? ?? ?? 48 8B 48 10 48 8B 59 30 48 85 DB"}, &g_addr.ship_anchor},
    {{"change_area", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 4C 8B 15 ?? ?? ?? ?? 49 8B F1 48 8B 1D ?? ?? ?? ?? 41 0F B6 E8 0F B7 FA 4D 85 D2 74 11 41 80 BA A8 00 00 00 00"},
     &g_addr.change_area},
    {{"area_manager_global", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 4C 8B 15 ?? ?? ?? ?? 49 8B F1 48 8B 1D ?? ?? ?? ?? 41 0F B6 E8 0F B7 FA 4D 85 D2 74 11 41 80 BA A8 00 00 00 00",
      23, scan::Read::rel32},
     &g_addr.area_manager_global},
    {{"entity_remove", "48 83 EC 38 48 85 C9 74 68 84 D2 74 3A 48 8B 81 98 00 00 00 48 C1 E8 1C"}, &g_addr.entity_remove},
    // GetGameStateLow 0xB44DD0: mov rax,[rip+global]; test rax,rax; jz; mov rax,[rax+0x160]; ret
    {{"game_state_global", "48 8B 05 ?? ?? ?? ?? 48 85 C0 74 08 48 8B 80 60 01 00 00 C3", 3, scan::Read::rel32},
     &g_addr.game_state_global},
    // IsGameInLoadingStateOrPreparationPhase 0x13A4730: mov rcx,[rip+GameModule]; call; ...; bt state, 28
    {{"game_module_global", "48 83 EC 28 48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 75 ?? 48 8B 05 ?? ?? ?? ?? 8B 80 60 01 00 00 48 0F BA E0 1C",
      7, scan::Read::rel32},
     &g_addr.game_module_global},
    // docs/re/join-leave.md: every load of a save; slot -2 is the save kept in memory
    {{"request_load", "40 53 55 41 54 41 55 41 57 48 83 EC 30"}, &g_addr.request_load},
    {{"start_save", "48 89 5C 24 10 48 89 74 24 18 55 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 60"}, &g_addr.start_save},
    {{"save_exists", "48 89 4C 24 08 55 57 48 8B EC 48 83 EC 68"}, &g_addr.save_exists},
    {{"reload_last_save", "40 55 53 48 8D 6C 24 B1 48 81 EC 88 00 00 00 48 8B 05"}, &g_addr.reload_last_save},
    {{"return_to_title", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 48 8B 0D"}, &g_addr.return_to_title},
    {{"save_refusal", "40 53 48 83 EC 60 48 8B 0D ?? ?? ?? ?? 48 8B DA 4C 89 64 24 50 4D 8B E0"}, &g_addr.save_refusal},
    {{"save_title_text", "4C 8B DC 55 41 54 41 55 49 8D 6B A1 48 81 EC E0 00 00 00"}, &g_addr.save_title_text},
    {{"empty_string", "48 8D 15 ?? ?? ?? ?? 48 89 0D", 3, scan::Read::rel32}, &g_addr.empty_string},
    {{"save_coordinator_global", "48 8B 0D ?? ?? ?? ?? 48 83 C0 10 48 89 45 D0", 3, scan::Read::rel32}, &g_addr.save_coordinator_global},
    // DSPlayerStreamingControlComponent's update, state 0 (0xE56C4E): Assign(sc+0x80, def+0x18); mgr->request
    {{"streaming_manager_global", "48 8D 8E 80 00 00 00 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 4C 8D 4E 50 48 8D 96 80 00 00 00 48 89 6C 24 20 41 B0 01 48 8B 01 FF 50 30", 15, scan::Read::rel32},
     &g_addr.streaming_manager_global},
    {{"streaming_ref_assign", "48 8D 8E 80 00 00 00 E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? 4C 8D 4E 50 48 8D 96 80 00 00 00 48 89 6C 24 20 41 B0 01 48 8B 01 FF 50 30", 8, scan::Read::rel32},
     &g_addr.streaming_ref_assign},
    // Its suit move (0xE569E3): IsBound(sc+0x78), mgr->priority 0, mgr->release, Reset
    {{"streaming_ref_is_bound", "48 8D 4E 78 E8 ?? ?? ?? ?? 84 C0 74 25 48 8B 0D ?? ?? ?? ?? 48 8D 56 78 45 33 C0 48 8B 01 FF 50 40", 5, scan::Read::rel32},
     &g_addr.streaming_ref_is_bound},
    {{"streaming_ref_reset", "40 53 48 83 EC 20 48 8B 01 48 8B D9 48 85 C0 74 6C 48 83 38 00 74 55 48 8B 40 08 48 B9 FF FF FF FF FF FF 0F 00"},
     &g_addr.streaming_ref_reset},
    {{"save_write", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 F0 F8 FF FF 48 81 EC 10 08 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 F0 06 00 00 4C 8B C2 48 89 55 E0 48 89 4D 18 0F 31 4D 8B 28"},
     &g_addr.save_write},
    {{"save_delete", "48 89 5C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8B C2 4C 8B E1 0F 31 48 C1 E2 20 4D 8D 70 10 48 0B C2 49 8B CE 4C 8B E8"},
     &g_addr.save_delete},
    {{"load_flags", "48 89 5C 24 10 48 89 74 24 18 57 41 56 41 57 48 81 EC 10 01 00 00 4C 8B FA 48 8B F1 E8 ?? ?? ?? ?? 44 0F B6 F0 41 8B C6"},
     &g_addr.load_flags},
    // Cargo display copies (agent RE, each pattern unique in this exe)
    {{"wheel_primary", "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 88 48 81 EC 78 01 00 00 48 8B 05 ?? ?? ?? ?? 33 F6 45 32 ED 89 B5 D0 00 00 00"}, &g_addr.wheel_primary},
    {{"wheel_equipment", "48 89 4C 24 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 E1 48 81 EC C8 00 00 00 48 8B 05 ?? ?? ?? ?? 45 33 ED 44 89 6D 6F 45 32 FF"}, &g_addr.wheel_equipment},
    {{"wheel_actions", "48 8B C4 48 89 48 08 55 48 8D 68 A1 48 81 EC B0 00 00 00 48 89 58 F0 48 89 70 E8 48 89 78 E0 4C 89 60 D8 4C 89 68 D0 4C 8B E9"}, &g_addr.wheel_actions},
    {{"wheel_data_global", "48 8B 05 ?? ?? ?? ?? 48 8B 70 58 48 81 C6 40 95 01 00", 3, scan::Read::rel32}, &g_addr.wheel_data_global},
    {{"inventory_rearrange", "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 74 23 48 8B 48 40 48 63 40 38 48 8D 14 C1 48 3B CA 74 12 48 8B 01 83 78 70 00 74 40"},
     &g_addr.inventory_rearrange},
    {{"baggage_copy_create", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 35 ?? ?? ?? ?? 41 0F B6 E9"},
     &g_addr.baggage_copy_create},
    {{"baggage_copy_release", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 9A F4 00 00 00"},
     &g_addr.baggage_copy_release},
    {{"baggage_make_entity", "48 8B C4 53 56 48 81 EC 88 00 00 00 48 8B 51 38"}, &g_addr.baggage_make_entity},
    {{"baggage_item_by_name", "48 8B 05 ?? ?? ?? ?? 45 33 C9 48 63 48 18 85 C9"}, &g_addr.baggage_item_by_name},
    {{"baggage_lookup_c0", "40 53 48 8B 41 38 4C 8B C9 48 8B 1D"}, &g_addr.baggage_lookup_c0},
    // 0x1188220 (carrier, list*): appends every record of the carrier's slots (+0x18 / +0x10, each slot's +0x110 /
    // +0x108) to list[count], count at list+0x12000. The fabricator's material count 0x1711360 reads [[B+0xC0]+0x39]
    // for each record with +0xD0 set, unchecked (the guest's crash, 2026-12-11 18:33:54, DS2.exe+0x17113E4).
    // a74159a's pattern stopped here and matched it and 0x1188F20 too (guest log 18:43:19: "MISSING"); the bytes after
    // tell them apart. 0x1188F20 is the same gather for slots with +0x120 bit 2 only: guarded the same way.
    {{"carrier_records", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D B1 C0 01 00 00 48 8B F9 48 8B CE 48 8B DA FF 15 ?? ?? ?? ?? 84 C0 75 09 48 8B CE FF 15 ?? ?? ?? ?? 4C 8B 47 18 48 63 47 10 4D 8D 14 C0 4D 3B C2 74 43 49 8B 08 48 8B 81 10 01 00 00"},
     &g_addr.carrier_records},
    {{"carrier_records_flagged", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D B1 C0 01 00 00 48 8B F9 48 8B CE 48 8B DA FF 15 ?? ?? ?? ?? 84 C0 75 09 48 8B CE FF 15 ?? ?? ?? ?? 4C 8B 47 18 48 63 47 10 4D 8D 14 C0 4D 3B C2 74 53 49 8B 08 F6 81 20 01 00 00 04"},
     &g_addr.carrier_records_flagged},
    {{"baggage_label_pass", "41 56 B8 10 42 14 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 40 41 14 00"},
     &g_addr.baggage_label_pass},
    {{"order_piece_marker", "48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 81 EC 80 00 00 00 48 8D 05 ?? ?? ?? ?? C7 44 24 68 FF FF FF FF 48 89 44 24 48 48 8B E9"},
     &g_addr.order_piece_marker},
    {{"baggage_lookup_c8", "48 89 5C 24 08 48 8B 41 38 4C 8B C9 48 8B 1D"}, &g_addr.baggage_lookup_c8},
    {{"baggage_volume", "0F B6 C1 83 F8 08 77 43 48 8D 15 ?? ?? ?? ?? 8B 8C 82 ?? ?? ?? ??"}, &g_addr.baggage_volume},
    {{"baggage_attach", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 41 0F B6 D0"}, &g_addr.baggage_attach},
    // The slot insert's parts (calls inside baggage_attach 0x118C530; docs/re/floor-cargo.md "Display copies and the
    // body's arrangement"): find the slot by type, a scratch record list (count at +0x12000), the slot re-lay
    // (slot, list) and the list's release. To insert a whole slot's copies in one re-lay, in the partner's order.
    {{"baggage_find_slot", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 41 0F B6 D0 E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 75 0B 48 8B 5C 24 40 48 83 C4 30 5F C3 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 54 24 20 48 8B CB 48 63 82 00 20 01 00 48 89 3C C2 FF 82 00 20 01 00 E8 ?? ?? ?? ?? 48 8D 4C 24 20 0F B6 D8 E8", 0x12, scan::Read::rel32}, &g_addr.baggage_find_slot},
    {{"baggage_list_get", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 41 0F B6 D0 E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 75 0B 48 8B 5C 24 40 48 83 C4 30 5F C3 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 54 24 20 48 8B CB 48 63 82 00 20 01 00 48 89 3C C2 FF 82 00 20 01 00 E8 ?? ?? ?? ?? 48 8D 4C 24 20 0F B6 D8 E8", 0x2F, scan::Read::rel32}, &g_addr.baggage_list_get},
    {{"baggage_slot_insert", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 41 0F B6 D0 E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 75 0B 48 8B 5C 24 40 48 83 C4 30 5F C3 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 54 24 20 48 8B CB 48 63 82 00 20 01 00 48 89 3C C2 FF 82 00 20 01 00 E8 ?? ?? ?? ?? 48 8D 4C 24 20 0F B6 D8 E8", 0x4D, scan::Read::rel32}, &g_addr.baggage_slot_insert},
    {{"baggage_list_free", "48 89 5C 24 08 57 48 83 EC 30 48 8B FA 41 0F B6 D0 E8 ?? ?? ?? ?? 48 8B D8 48 85 C0 75 0B 48 8B 5C 24 40 48 83 C4 30 5F C3 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 54 24 20 48 8B CB 48 63 82 00 20 01 00 48 89 3C C2 FF 82 00 20 01 00 E8 ?? ?? ?? ?? 48 8D 4C 24 20 0F B6 D8 E8", 0x5A, scan::Read::rel32}, &g_addr.baggage_list_free},
    {{"baggage_backpack_layout", "40 53 41 55 48 81 EC 98 02 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 D0 01 00 00 33 C0 48 89 94 24 90 00 00 00"},
     &g_addr.baggage_backpack_layout},
    {{"baggage_detach", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B E9 49 8B F9"},
     &g_addr.baggage_detach},
    // Shared floor cargo (docs/re/floor-cargo-spec.md "game_calls", each unique in .text of build 1773831095)
    {{"baggage_request_init", "48 83 EC 28 33 D2 48 89 11 48 89 51 08 C7 41 10 FF FF FF FF"}, &g_addr.baggage_request_init},
    // The toast list's add: ShowToastMessage and ShowToastMessageResource (script exports) both end here (gfxlog [ui])
    {{"event_timer_global", "44 8B DA 4C 8B C1 F7 C1 FF FF FF 1F 74 ?? 48 8B C1 48 C1 E8 20 A8 3F 74 ?? 48 8B 15 ?? ?? ?? ??",
      28, scan::Read::rel32},
     &g_addr.event_timer_global},
    {{"play_record_global", "48 8B 35 ?? ?? ?? ?? 4D 8B F1 0F B7 FA 49 8B E8", 3, scan::Read::rel32},
     &g_addr.play_record_global},
    {{"play_record_key32", "4C 8B 4F 18 4C 8D 05 ?? ?? ?? ?? 41 8B 14 F0 41 8B 04 F0", 7, scan::Read::rel32},
     &g_addr.play_record_key32},
    {{"play_record_key64", "4C 8B 4F 18 48 8D 15 ?? ?? ?? ?? 8B 04 F2 8B 0C F2 83 E0 07", 7, scan::Read::rel32},
     &g_addr.play_record_key64},
    // A finished order's score, shared (party-vote.md, step 4, 2026-12-24).
    {{"result_menu", "4C 8B DC 55 53 56 57 41 57 49 8D AB B8 FE FF FF 48 81 EC 20 02 00 00"}, &g_addr.result_menu},
    {{"order_record", "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 20 48 8D 71 28"}, &g_addr.order_record},
    {{"order_rows_assign", "48 89 5C 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 59 08 4C 8B F2 48 8B F9 48 39 1A 0F 84 ?? ?? ?? ?? "
      "41 B8 02 00 00 00 48 89 6C 24 30 48 8B D3 E8 ?? ?? ?? ?? 49 63 6E 08 3B 6F 04 0F 8E ?? ?? ?? ?? 48 89 74 24 38 "
      "48 8D 34 ED 00 00 00 00 48 03 F5 48 C1 E6 02"}, &g_addr.order_rows_assign},
    {{"facility_add", "48 85 D2 0F 84 ?? ?? ?? ?? 48 89 74 24 18 48 89 4C 24 08 57 48 83 EC 20"}, &g_addr.facility_add},
    {{"facility_record", "48 89 4C 24 08 53 48 83 EC 20 8B 42 28 48 8D 54 24 30 48 8B 1D ?? ?? ?? ?? 89 44 24 30 48 8D 4B 78 E8 ?? ?? ?? ?? "
      "83 F8 FF 74 23"}, &g_addr.facility_record},
    {{"facility_points", "48 8B C4 48 89 48 08 55 53 57 48 8D 68 A1 48 81 EC 00 01 00 00 48 63 1A"}, &g_addr.facility_points},
    {{"facility_level_up", "4C 8B DC 49 89 5B 10 49 89 73 18 49 89 4B 08 57 48 81 EC A0 00 00 00 8B 42 28 48 8B FA 48 8B 35"}, &g_addr.facility_level_up},
    {{"facility_manager_global", "4C 8B DC 49 89 5B 10 49 89 73 18 49 89 4B 08 57 48 81 EC A0 00 00 00 8B 42 28 48 8B FA 48 8B 35 ?? ?? ?? ??", 32, scan::Read::rel32},
     &g_addr.facility_manager_global},
    {{"facility_raise", "40 53 56 57 41 55 48 81 EC 88 00 00 00 48 8B 05"}, &g_addr.facility_raise},
    {{"add_likes", "4C 8B DC 41 56 48 83 EC 60 48 83 3D ?? ?? ?? ?? 00"}, &g_addr.add_likes},
    {{"likes_manager_global", "4C 8B 05 ?? ?? ?? ?? 0F B6 CA 84 D2 74 3C 83 E9 01 74 32", 3, scan::Read::rel32}, &g_addr.likes_manager_global},
    {{"set_record_likes", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 41 8B F0 8B EA 48 8D 5F 10"}, &g_addr.set_record_likes},
    {{"complete_mission", "48 85 D2 0F 84 ?? ?? ?? ?? 4C 8B DC 55 56 41 55 49 8D 6B A1"}, &g_addr.complete_mission},
    {{"entity_set_hidden", "40 53 55 48 83 EC 38 48 8B 81 98 00 00 00 0F B6 EA C0 E8 02 48 8B D9 24 01 3A D0"},
     &g_addr.entity_set_hidden},
    {{"sound_owner_flags", "48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 20 48 8B 01 0F B6 F2 48 8B F9 FF 50 70 B9 01 00 00 00 BB 03 00 00 00"},
     &g_addr.sound_owner_flags},
    // The four wheel poses fed to the truck's model (docs/re/vehicles.md).
    {{"vehicle_wheel_poses", "48 8B C4 55 56 41 56 41 57 48 81 EC 38 01 00 00 33 ED 4D 8B F8 48 8B F2 4C 8B F1 39 69 78"}, &g_addr.vehicle_wheel_poses},
    {{"mover_attach_step", "4C 8B DC 57 41 56 48 81 EC D8 01 00 00"}, &g_addr.mover_attach_step},
    {{"vehicle_driving_update", "48 8B C4 48 89 58 10 48 89 68 18 48 89 70 20 57 41 54 41 55 41 56 41 57 48 81 EC F0 00 00 00 C5 F8 29 70 C8 C5 F8 29 78 B8 C5 78 29 40 A8"},
     &g_addr.vehicle_driving_update},
    {{"vehicle_truck_sound", "4C 8B DC 55 49 8D AB B8 FE FF FF 48 81 EC 40 02 00 00"}, &g_addr.vehicle_truck_sound},
    // Your place in a save, a body's matrix for the wheels, an order's steps, a suit's colours (docs/re/st2-0.4.0-compare.md).
    {{"player_write_save", "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D 6C 24 C9 48 81 EC C0 00 00 00 48 8B 05 ?? ?? ?? ??"},
     &g_addr.player_write_save},
    {{"mover_matrix", "48 89 5C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8D B9 D0 00 00 00"}, &g_addr.mover_matrix},
    {{"mission_steps", "4C 8B DC 41 55 41 57 48 83 EC 78 48 63 42 08"}, &g_addr.mission_steps},
    {{"section_run", "40 53 55 56 57 41 55 41 56 48 83 EC 58"}, &g_addr.section_run},
    {{"parts_set_variable", "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B D9 41 8B F9"}, &g_addr.parts_set_variable},
    {{"parts_replace_textures", "4C 89 4C 24 20 53 56 57 41 55 48 83 EC 48"}, &g_addr.parts_replace_textures},
    {{"parts_restore_textures", "40 53 55 41 57 48 83 EC 20 49 63 00"}, &g_addr.parts_restore_textures},
    {{"find_object", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 3D ?? ?? ?? ?? 48 8B F2"}, &g_addr.find_object},
    {{"look_to_block", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 0F B6 81 AD 6C 01 00"}, &g_addr.look_to_block},
    {{"look_from_block", "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 38 0F B6 05 ?? ?? ?? ??"}, &g_addr.look_from_block},
    {{"look_block_pattern", "40 53 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 38 0F B6 05 ?? ?? ?? ??", 20, scan::Read::rel32}, &g_addr.look_block_pattern},
    {{"corpus_global", "48 8B 35 ?? ?? ?? ?? 83 B8 40 03 00 00 00 0F 84 C6 00 00 00 48", 3, scan::Read::rel32}, &g_addr.corpus_global},
    {{"corpus_unlock", "40 55 56 41 56 48 83 EC 30 80 B9 92 1A 03 00 00"}, &g_addr.corpus_unlock},
    {{"roads_global", "48 8B 0D ?? ?? ?? ?? 48 85 C9 74 09 48 8B 01 49 8B D4 FF 50 18", 3, scan::Read::rel32}, &g_addr.roads_global},
    {{"rails_global", "48 8B 05 ?? ?? ?? ?? 48 C1 E2 06 48 8B 40 58 48 03 C2 48 83 78", 3, scan::Read::rel32}, &g_addr.rails_global},
    {{"rail_add_condition", "89 54 24 10 4C 8B DC 49 89 4B 08 41 55"}, &g_addr.rail_add_condition},
    // The list of prompts beside the crosshair (docs/re/truck-passenger.md).
    {{"prompt_lines_build", "40 55 48 8D AC 24 B0 F9 FE FF B8 50 07 01 00"}, &g_addr.prompt_lines_build},
    {{"prompt_line_text", "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 4D 63 C8"}, &g_addr.prompt_line_text},
    {{"player_keys_step", "48 89 5C 24 10 55 48 8B EC 48 83 EC 40 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 F8 C5 F8 10 4A 20"}, &g_addr.player_keys_step},
    {{"vehicle_driving_reset", "81 A1 8C 00 00 00 00 80 FF FF 33 C0"}, &g_addr.vehicle_driving_reset},
    {{"ride_on_side", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 70 48 8D 9A A8 02 00 00"}, &g_addr.ride_on_side},
    {{"ride_off_side", "4C 8B DC 55 41 56 49 8D 6B A1 48 81 EC 88 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 45 1F"}, &g_addr.ride_off_side},
    {{"vehicle_lights", "4C 8B DC 53 48 81 EC A0 00 00 00 48 8B 41 40"}, &g_addr.vehicle_lights},
    // The weapons on a truck and a bullet's damage (docs/re/vehicle-combat.md).
    {{"truck_weapon_may", "48 83 EC 28 48 8B 51 10 83 BA FC 04 00 00 00"}, &g_addr.truck_weapon_may},
    {{"truck_weapon_search", "40 55 41 56 41 57 B8 60 11 00 00"}, &g_addr.truck_weapon_search},
    {{"weapon_resource", "48 83 EC 28 48 8D 91 64 02 00 00 48 8B 42 08 48 0B 02 75 05"}, &g_addr.weapon_resource},
    // The hook of the sticky gun and its line (the same note).
    {{"ammo_resource", "48 83 EC 28 48 8D 91 98 01 00 00 48 8B 42 08 48 0B 02 75 05"}, &g_addr.ammo_resource},
    {{"hook_update", "40 55 53 56 57 41 54 48 8D AC 24 C0 FE FF FF 48 81 EC 40 02 00 00"}, &g_addr.hook_update},
    {{"hook_move", "4C 8B DC 57 41 56 41 57 48 81 EC F0 03 00 00 C4 41 78 29 4B 98"}, &g_addr.hook_move},
    {{"hook_points", "BA 14 00 00 00 48 8D 8F 98 05 00 00 E8"}, &g_addr.hook_points},
    {{"bullet_damage", "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 48 81 EC 20 01 00 00 C5 FA 6F 05 ?? ?? ?? ?? C5 F8 59 89 50 01 00 00 4C 8B 89 20 01 00 00 48 8B DA"},
     &g_addr.bullet_damage},
    {{"bullet_damage_through", "48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 48 81 EC 20 01 00 00 C5 FA 6F 05 ?? ?? ?? ?? C5 F8 59 89 50 01 00 00 4C 8B 89 20 01 00 00 48 8B F2"},
     &g_addr.bullet_damage_through},
    // The effect of a hit: blood, sparks (docs/re/partner-hits.md).
    {{"life_impact", "40 53 48 83 EC 20 48 8B 4A 20 48 8B DA 48 85 C9 74 3A E8 ?? ?? ?? ?? 48 8B 48 18 44 8B 81 10 01 00 00"}, &g_addr.life_impact},
    // What each of the player's own blows calls for everything it struck (eleven moves refer to it; docs/re/partner-hits.md).
    {{"player_blow", "40 55 56 57 41 57 48 8D 6C 24 C8 48 81 EC 38 01 00 00 49 8B F1 4D 8B F8 48 8B FA 48 85 D2 75 0F B0 01"}, &g_addr.player_blow},
    // From the animation event sound's own send, 0x20814B (docs/re/partner-sounds.md).
    {{"sound_msg_vtable", "48 8D 0D ?? ?? ?? ?? 48 89 4C 24 40 44 89 74 24 50 88 5C 24 54 48 89 7C 24 58", 3, scan::Read::rel32}, &g_addr.sound_msg_vtable},
    {{"impact_make", "48 89 5C 24 18 48 89 6C 24 20 56 57 41 56 48 81 EC B0 00 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 A0 00 00 00 C5 F9 EF C0 33 C0 48 8D 99 48 24 00 00"},
     &g_addr.impact_make},
    // The swarm AI's update and the game's "object of this content id" (docs/re/chiral-creatures.md).
    {{"swarm_ai_update", "48 8B C4 55 53 41 57 48 8D 68 A8 48 81 EC 40 01 00 00 48 89 70 18 48 8D 54 24 20 48 89 78 E0 48 8B D9"}, &g_addr.swarm_ai_update},
    {{"object_of_id", "40 53 48 83 EC 20 48 8B 02 4C 8B C0 49 C1 F8 38 49 83 F8 39"}, &g_addr.object_of_id},
    // The giant BT's own functions that ask for its target (docs/re/boss-sync.md, section 14).
    {{"catcher_threat", "4C 8B DC 55 53 56 57 49 8D AB 28 FD FF FF"}, &g_addr.catcher_threat},
    {{"catcher_attack", "40 56 57 48 81 EC D8 00 00 00 48 8B F9"}, &g_addr.catcher_attack},
    {{"catcher_facts", "48 89 5C 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 65 48 8B 04 25 58 00 00 00"}, &g_addr.catcher_facts},
    {{"catcher_planner", "40 53 56 57 41 54 41 56 48 81 EC 50 01 00 00"}, &g_addr.catcher_planner},
    {{"vehicle_manager_global", "4C 8B 15 ?? ?? ?? ?? 45 8B C6 48 8B 83 18 06 00 00 49 63 8A 50 79 00 00", 3, scan::Read::rel32}, &g_addr.vehicle_manager_global},
    // The wild animals (docs/re/animals.md): from the function that writes an animal's kept state (0x1A759C0).
    {{"animal_manager_global", "48 8B 3D ?? ?? ?? ?? 49 8B F0 49 63 E9 48 8D 5F 30", 3, scan::Read::rel32}, &g_addr.animal_manager_global},
    // A voice line starts (docs/re/voice-lines.md), an animation's sound, a footstep, where a socket of an entity is.
    {{"voice_start", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30 48 8B 99 C8 00 00 00"},
     &g_addr.voice_start},
    {{"animation_sound", "48 83 EC 48 4C 8D 4A 14 C7 44 24 38 00 00 00 00"}, &g_addr.animation_sound},
    {{"footstep_event", "41 56 41 57 48 81 EC B8 02 00 00 48 8B 05 ?? ?? ?? ??"}, &g_addr.footstep_event},
    {{"locate_socket", "4C 8B DC 53 56 41 54 48 81 EC 20 01 00 00"}, &g_addr.locate_socket},
    // The other players' footprints (docs/re/footprints.md): a player body's step mark made ready (0xE8EE40 in 1.10.89), the footprint
    // trail's update, a path added to it and taken away, and one decal put on the ground.
    {{"step_mark", "48 89 5C 24 10 55 56 57 41 54 41 55 41 56 41 57 48 8B EC 48 83 EC 40 4C 8B 55 60"}, &g_addr.step_mark},
    {{"trail_update", "40 55 53 56 57 41 56 48 8D AC 24 80 FC FF FF"}, &g_addr.trail_update},
    {{"trail_path_add", "48 8B C4 89 50 10 48 89 48 08 55 56"}, &g_addr.trail_path_add},
    {{"trail_path_remove", "41 54 41 55 41 57 48 83 EC 30 4C 8B 3D ?? ?? ?? ??"}, &g_addr.trail_path_remove},
    {{"decal_make", "48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 60 4C 8D 91 A8 00 00 00"}, &g_addr.decal_make},
    // A facial clip on a face (docs/re/skin-gaps.md, "Faces on worn characters"; 0x33B630 in 1.10.89.0).
    {{"facial_play", "40 53 48 83 EC 50 48 8B 99 98 00 00 00 C5 F8 29 74 24 30"}, &g_addr.facial_play},
    {{"dollman_link_global", "48 8B 3D ?? ?? ?? ?? 48 85 DB C6 41 38 01 48 8D 73 20 48 0F 44 F5 48 39 B7 88 00 00 00", 3,
      scan::Read::rel32},
     &g_addr.dollman_link_global},
    {{"weak_link_unlink", "40 57 48 83 EC 20 48 8B F9 48 8B 09 48 85 C9 0F 84 A2 00 00 00 33 C0"}, &g_addr.weak_link_unlink},
    // The map board's entries updated and then freed, entry by entry (docs/re/map-markers.md): crashed on a destroyed object.
    {{"map_board_update", "48 89 7C 24 20 41 56 48 83 EC 60 48 89 5C 24 70"}, &g_addr.map_board_update, Build::v1_0_48},
    {{"map_board_update", "4C 8B DC 57 41 56 48 83 EC 68 48 8B 05 ?? ?? ?? ?? 49 8D 53 08"}, &g_addr.map_board_update, Build::v1_10_89},
    // Placement preview update. A ladder can enter it with no +0x60 object (#127, docs/re/structures.md).
    {{"placement_preview_update", "40 56 57 48 81 EC 48 0B 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 84 24 20 0B 00 00 48 8B 05 ?? ?? ?? ?? 33 F6 48 8B F9"},
     &g_addr.placement_preview_update},
    // Its end: its start is the same as another component's.
    {{"strap_removal", "48 8B 8B 18 57 00 00 48 83 C4 20 5B E9", -0xBC}, &g_addr.strap_removal},
    {{"lou_removal", "48 8B 8B 18 57 00 00 E8 ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? 48 C7 80 38 65 22 00 00 00 00 00", -0xC6}, &g_addr.lou_removal},
    {{"pod_visibility", "48 89 5C 24 18 48 89 74 24 20 48 89 54 24 10 57 48 83 EC 30 80 79 50 00 48 8B F9"}, &g_addr.pod_visibility},
    {{"weak_link_link", "40 57 48 83 EC 20 48 8B F9 48 8B 09 48 85 C9 74 5A 33 C0"}, &g_addr.weak_link_link},
    // Moves weak-link entries down an array, each linked at its new place and unlinked at the old (0x2684F0); the
    // equipment manager's own entry removal 0xF5EC50 calls it (docs/re/test-2026-12-19.md, #80).
    {{"weak_link_array_shift", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 63 7C 24 50 4D 63 F1 49 63 C0 49 8B F6"},
     &g_addr.weak_link_array_shift},
    // The label probe (labelprobe.cpp, log only), 2026-12-11: each pattern unique in the 1.0.48.0 exe
    {{"label_username_lookup", "48 89 5C 24 18 48 89 6C 24 20 56 57 41 56 48 83 EC 60 48 8D 59 48"},
     &g_addr.label_username_lookup},
    {{"label_cargo_porters", "40 55 57 41 54 41 56 48 83 EC 38 33 FF"}, &g_addr.label_cargo_porters},
    {{"mission_by_handle", "40 53 48 83 EC 20 48 8B 59 10 48 89 54 24 30"}, &g_addr.mission_by_handle},
    {{"lost_order_dtor", "40 53 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 8B D9 48 89 01 48 8D 05 ?? ?? ?? ?? 48 89 81 F0 00 00 00 48 81 C1 10 01 00 00"}, &g_addr.lost_order_dtor},
    {{"label_cargo_detail", "4C 8B DC 49 89 4B 08 55 41 56 41 57 49 8D 6B B8"}, &g_addr.label_cargo_detail},
    {{"cargo_icon", "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 15 ?? ?? ?? ?? 48 8B F9"}, &g_addr.cargo_icon},
    {{"label_menu_text", "48 89 5C 24 10 4C 89 4C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8B EC"},
     &g_addr.label_menu_text},
    {{"label_holo_names", "48 8B C4 48 89 50 10 48 89 48 08 55 53 48 8D 68 A1"}, &g_addr.label_holo_names},
    // Porter names on the floating cargo labels (porters.cpp), 2026-12-11: each pattern unique in the 1.0.48.0 exe
    {{"net_user_manager", "B9 ?? ?? ?? 00 E8 ?? ?? ?? ?? 48 85 C0 74 0A 48 8B C8 E8 ?? ?? ?? ?? EB 03 48 8B C5 B9 10 00 00 00 48 89 05",
      0x24, scan::Read::rel32},
     &g_addr.net_user_manager},
    {{"net_user_find_or_add", "40 53 56 41 54 41 56 48 83 EC 48 48 8D B1 30 ?? ?? 00 4C 8B F1 48 8B CE 49 8B D8 4C 8B E2"},
     &g_addr.net_user_find_or_add},
    {{"net_user_add_ref", "40 56 48 83 EC 20 83 39 00 48 8B F1 0F 8D"}, &g_addr.net_user_add_ref},
    {{"net_user_release", "41 56 48 83 EC 20 83 39 00 4C 8B F1 0F 8D"}, &g_addr.net_user_release},
    {{"string_from_chars", "48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 48 8B EA 49 63 F8 48 8B F1 45 85 C0 0F 85"},
     &g_addr.string_from_chars},
    {{"localized_text", "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 05 ?? ?? ?? ?? 48 8B F9 48 8D 0D ?? ?? ?? ?? 48 8B DA FF 90 A0 00 00 00 48 8B 57 20"}, &g_addr.localized_text},
    {{"string_assign", "48 89 5C 24 10 57 48 83 EC 20 48 8B FA 48 8B D9 48 8B 11 48 3B 17 0F 84 ?? ?? ?? ?? 48 89 74 24 30 48 83 C2"},
     &g_addr.string_assign},
    {{"string_release", "48 8B 11 48 8D 05 ?? ?? ?? ?? 48 83 EA 10 48 3B D0 0F 84 ?? ?? ?? ?? B8 FF FF FF FF F0 0F C1 02 0F BA F0 1F 83 F8 01 75"},
     &g_addr.string_release},
    {{"label_owner_row", "48 85 D2 74 4B F6 42 30 01 74 45 80 7A 28 04 75 3F"}, &g_addr.label_owner_row},
    {{"label_owner_handle", "48 89 5C 24 18 57 48 83 EC 20 8B 41 2C 48 8D 79 4E C1 E8 04"}, &g_addr.label_owner_handle},
    // The script export ShowInfoLogDirect (DSUIHUDNodeGraphBindingsNS, one parameter inText): under the HUD's lock,
    // adds the text to the info log's ring (0x1625DC0) (docs/re/info-log-feed.md).
    // The info log feed's ring add (docs/re/info-log-feed.md): every line the feed shows, the game's and ours.
    {{"info_log_add", "44 88 4C 24 20 44 89 44 24 18 48 89 54 24 10 53 55 56 41 54 41 55 41 56 41 57 48 83 EC 30 44 8B B9 A0 0F 00 00"},
     &g_addr.info_log_add},
    {{"info_log_show", "48 89 6C 24 08 48 89 74 24 18 57 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 48 8B E9 C7 44 24 68 00 00 00 00 48 8B 70 10 48 8D BE D8 0F 00 00"},
     &g_addr.info_log_show},
    // The other players on the map (markers.cpp, docs/re/map-markers.md "Icons without a marker"); each unique in 1.0.48.0 and 1.10.89.0.
    {{"map_icons_collect", "48 89 5C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 B8 40 77 00 00"}, &g_addr.map_icons_collect},
    {{"map_icon_add", "40 55 53 56 41 56 48 8D AC 24 78 FF FF FF 48 81 EC 88 01 00 00"}, &g_addr.map_icon_add},
    {{"map_icon_title", "4C 8B DC 55 56 57 49 8D AB 38 FF FF FF 48 81 EC B0 01 00 00"}, &g_addr.map_icon_title},
    // Never with a plain C++ detour: its callers keep values in r11 across the call (map_rules.hpp, Gate).
    {{"marker_find", "0F B6 C2 4C 63 8C 81 24 75 00 00 45 85 C9"}, &g_addr.marker_find},
    {{"ui_mode_has", "48 8B 05 ?? ?? ?? ?? 48 85 C0 75 01 C3 48 8B 80 80 00 00 00 0F B6 C9 48 8B 40 10 48 0F A3 C8"}, &g_addr.ui_mode_has},
    {{"map_data_get", "40 53 48 83 EC 20 48 8B 05 ?? ?? ?? ?? 48 8D 54 24 30 C6 44 24 30 02 48 8B 18 48 8D 8B ?? ?? 00 00 E8 ?? ?? ?? ?? 83 F8 FF 74 17"},
     &g_addr.map_data_get},
    {{"map_lines_update", "4C 8B DC 49 89 4B 08 53 57 41 54 41 55 41 57 48 81 EC 00 01 00 00"}, &g_addr.map_lines_update},
    {{"map_line_draw", "83 FA 60 0F 8D ?? ?? ?? ?? 4C 8B DC"}, &g_addr.map_line_draw},
    {{"toast_add", "48 89 5C 24 08 44 88 4C 24 20 44 89 44 24 18 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 50 4C 8B A4 24 B8 00 00 00"},
     &g_addr.toast_add},
    // NpcCP_SetForceAlertCP (docs/re/enemy-sync-spec.md 3.4): finds the camp by its GGUUID in both managers, sets it
    // and every member to Alert and aims it at this world's player.
    {{"cp_force_alert", "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 4C 8B D1 4C 8B 80 30 01 00 00 48 63 80 28 01 00 00 4D 8D 1C C0 4D 3B C3 74"},
     &g_addr.cp_force_alert},
    // BT boss areas (docs/re/boss-sync.md section 5).
    {{"boss_area_start", "48 83 EC 28 4C 8B 15 ?? ?? ?? ?? 49 83 7A 20 00 75"}, &g_addr.boss_area_start},
    {{"boss_area_ready", "40 53 48 83 EC 20 48 8B 81 90 01 00 00 48 8B D9 48 85 C0 74 1A 80 B8 42 04 00 00 00"}, &g_addr.boss_area_ready},
    // Default DSDamageInfo constructor for first-session MULE outcomes.
    {{"damage_info_init", "33 D2 66 C7 41 18 00 FF 48 89 51 20 48 8D 41 78 48 89 51 28"},
     &g_addr.damage_info_init},
    // A BT's last look at a hit's amount before it is taken off its life (docs/re/boss-sync.md, section 10).
    {{"bt_hit_prepare", "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56 48 83 EC 40 48 8B 81 68 01 00 00 48 8B DA C5 F8 29 74 24 30 48 8B F9 C5 C8 57 F6 F6 40 28 01"},
     &g_addr.bt_hit_prepare},
    // Read from the damage component's own "receive a hit" (0x18B34D0), which ends in it.
    {{"damage_queue_add", "53 48 81 EC 20 01 00 00 48 8B D9 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 03 48 8D 54 24 20 48 8B CB C6 84 24 1A 01 00 00 01 FF 90 A8 00 00 00 48 8D 4B 60 48 8D 54 24 20 E8", 0x38, scan::Read::rel32},
     &g_addr.damage_queue_add},
    // LowComponent::SetActivityState sends these two messages. Only resolve their vtables.
    {{"mule_suspend_vtable", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 01 8B DA 48 8B F9 FF 90 68 01 00 00 89 9F 80 03 00 00 0F B6 F0 48 8B 57 48 4C 8B 82 98 00 00 00 49 C1 E8 09 41 F6 D0 41 F6 C0 01 0F 84 ?? ?? ?? ?? 48 8B 07 48 8B CF FF 90 68 01 00 00 40 84 F6 74 ?? 84 C0 0F 85 ?? ?? ?? ?? 48 8B 5F 48 88 44 24 28 48 8D 05 ?? ?? ?? ??", 0x66, scan::Read::rel32}, &g_addr.mule_suspend_vtable},
    {{"mule_active_vtable", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B 01 8B DA 48 8B F9 FF 90 68 01 00 00 89 9F 80 03 00 00 0F B6 F0 48 8B 57 48 4C 8B 82 98 00 00 00 49 C1 E8 09 41 F6 D0 41 F6 C0 01 0F 84 ?? ?? ?? ?? 48 8B 07 48 8B CF FF 90 68 01 00 00 40 84 F6 74 ?? 84 C0 0F 85 ?? ?? ?? ?? 48 8B 5F 48 88 44 24 28 48 8D 05 ?? ?? ?? ?? 48 89 44 24 20 48 8B 4B 70 48 85 C9 0F 84 ?? ?? ?? ?? 8B 81 B0 01 00 00 C1 E8 1A A8 01 75 ?? 80 3D ?? ?? ?? ?? 00 74 ?? 4C 8D 05 ?? ?? ?? ?? EB ?? 84 C0 74 ?? 48 8B 5F 48 48 8D 05 ?? ?? ?? ??", 0xA6, scan::Read::rel32}, &g_addr.mule_active_vtable},
    {{"gesture_start", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 40 48 8B 81 A0 04 00 00"},
     &g_addr.gesture_start},
    // AISkillDSTeleport, each frame: the AI puts the boss somewhere else (docs/re/boss-sync.md, section 13).
    {{"skill_teleport", "48 89 5C 24 10 48 89 74 24 18 57 48 81 EC F0 00 00 00 48 8B F9"}, &g_addr.skill_teleport},
    {{"gesture_stop", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 80 B9 98 04 00 00 00"},
     &g_addr.gesture_stop},
    {{"npc_defeat", "48 89 54 24 10 48 89 4C 24 08 53 57 48 81 EC C8 00 00 00 80 BA FA 00 00 00 00 48 8B FA 48 8B D9 0F 84"},
     &g_addr.npc_defeat},
    // A MULE's half of the takedown from behind (docs/re/takedown.md): what the choking player's state asks of it.
    {{"bandit_choke", "40 53 57 48 81 EC 18 02 00 00 48 8B 81 00 0A 00 00 0F B6 FA 48 8B D9 48 8B 80 F0 01 00 00 F7 80 DC 02 00 00 00 80"},
     &g_addr.bandit_choke},
    {{"bandit_let_go", "40 53 48 83 EC 20 48 8B D9 33 D2 48 8B 49 48 E8 ?? ?? ?? ?? 48 8B 8B 00 0A 00 00 BA 0A 00 00 00 48 8B 89 F0 01 00 00 E8 ?? ?? ?? ?? 83 BB EC 09 00 00 00"},
     &g_addr.bandit_let_go},
    {{"gazer_manager", "48 89 5C 24 08 57 48 83 EC 20 48 8B 3D ?? ?? ?? ?? 48 8B DA 48 8B CF FF 15 ?? ?? ?? ?? 84 C0 75 09 48 8B CF FF 15 ?? ?? ?? ?? 48 8B 1B",
      0x0D, scan::Read::rel32},
     &g_addr.gazer_manager},
    // Every enemy's "receive a hit" (vtable +0x80 of DSNpcDamageComponent and eleven kinds of it): copies the hit into the component's queue.
    // The bola gun's launch: makes the DSBolaGunRopeEntity at a transform, its shooter the gun's user. docs/re/special-weapons.md.
    {{"npc_receive_hit", "40 53 48 81 EC 20 01 00 00 48 8B D9 48 8D 4C 24 20 E8 ?? ?? ?? ?? 48 8B 03 48 8D 54 24 20 48 8B CB C6 84 24 1A 01 00 00 01 FF 90 A8 00 00 00"},
     &g_addr.npc_receive_hit},
    {{"bola_launch", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B 81 B0 05 00 00 48 8B F1 C5 F8 29 74 24 30 48 8B EA 48 8B 48 10 E8"},
     &g_addr.bola_launch},
    // The hunters' manager: read in what a hunter's death calls (0x1B4B600), which puts its GUID (+0x10) in the manager's list of the dead.
    // +0x18 the living, +0x38 the dead. docs/re/watchers.md.
    {{"hunter_manager", "40 53 48 83 EC 20 48 83 79 58 00 48 8D 59 48 75 13 48 8B 13 48 8B 0D ?? ?? ?? ?? 48 83 C2 10 E8", 0x17, scan::Read::rel32},
     &g_addr.hunter_manager},
    {{"catcher_manager", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 8B F2 48 8D 7B 68", 0x12, scan::Read::rel32},
     &g_addr.catcher_manager},
    {{"entity_from_id", "4C 8B 0D ?? ?? ?? ?? 4C 8B 02 49 8B C8"}, &g_addr.entity_from_id},
    {{"bandit_manager", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 48 8B 35 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 44 24 20 C5 F9 EF C0 C6 44",
      0x12, scan::Read::rel32},
     &g_addr.bandit_manager},
    // The four functions of an NPC's walk, read in the exe 2026-12-28 (docs/re/mule-walk.md).
    {{"npc_mover_update", "48 89 5C 24 08 57 48 83 EC 30 48 8B 01 48 8B FA 48 8B D9 FF 50 68 84 C0 0F 84 ?? ?? ?? ?? 48 8B D7 48 8B CB C5 F8 29 74 24 20"},
     &g_addr.npc_mover_update},
    {{"npc_mover_animated", "48 89 5C 24 10 56 48 83 EC 20 48 8B 01 48 8B F2"}, &g_addr.npc_mover_animated},
    {{"npc_mover_graph", "48 8B C4 55 57 41 55 48 8D 6C 24 90"}, &g_addr.npc_mover_graph},
    {{"npc_mover_matching", "4C 8B DC 53 56 48 81 EC 58 02 00 00 C4 41 78 29 43 98"}, &g_addr.npc_mover_matching},
    {{"ghostmech_manager", "48 8B 05 ?? ?? ?? ?? 4C 8B 80 30 01 00 00 48 63 80 28 01 00 00 4D 8D 1C C0 4D 3B C3 0F 84", 3,
      scan::Read::rel32},
     &g_addr.ghostmech_manager},
    {{"collectible_collect", "48 89 74 24 20 57 48 83 EC 20 48 8B 35 ?? ?? ?? ?? 48 8B F9 48 85 F6 0F 84 ?? ?? ?? ??"},
     &g_addr.collectible_collect},
    {{"collectible_manager", "48 89 74 24 20 57 48 83 EC 20 48 8B 35 ?? ?? ?? ?? 48 8B F9 48 85 F6 0F 84 ?? ?? ?? ??", 13,
      scan::Read::rel32},
     &g_addr.collectible_manager},
    {{"collectible_post_update", "48 83 EC 28 80 39 00 75 0A 80 79 02 00 0F 84 ?? ?? ?? ?? 48 89 7C 24 20 48 8B 3D ?? ?? ?? ?? 48 85 FF 74 6D"},
     &g_addr.collectible_post_update},
    {{"collectible_kind", "0F B6 51 02 80 FA 3E 77 13 48 B9 F0 3F 00 00 00 00 F0 43"}, &g_addr.collectible_kind},
    {{"baggage_save_record", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 60 48 8D B2 28 01 00 00 48 8B D9"},
     &g_addr.baggage_save_record},
    {{"baggage_fits", "48 89 5C 24 20 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 50 E0 FE FF B8 B0 20 01 00 E8 ?? ?? ?? ?? 48 2B E0 C5 F8 29 B4 24 A0 20 01 00 48 8B 05"},
     &g_addr.baggage_fits},
    {{"baggage_slot_by_type", "48 89 7C 24 20 41 56 48 83 EC 20 48 63 41 28 45 33 C9 44 0F B6 F2 48 8B"},
     &g_addr.baggage_slot_by_type},
    {{"backpack_init_look", "48 83 EC 28 4C 8B C9 48 8D 51 04 41 B8 1E 00 00 00 45 33 D2"}, &g_addr.backpack_init_look},
    {{"backpack_copy_look", "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ?? ?? ?? ?? 0F B6 83 C0 21 00 00 88 87 C0 21"},
     &g_addr.backpack_copy_look},
    {{"backpack_set_wanted", "40 53 48 83 EC 20 48 8B D9 48 81 C1 D8 22 00 00 E8 ?? ?? ?? ?? 33 D2"}, &g_addr.backpack_set_wanted},
    {{"backpack_apply", "40 55 57 48 8D AC 24 78 FE FF FF 48 81 EC 88 02 00 00 C5 78 29 A4 24 F0 01 00 00 48 8B 05 ?? ?? ?? ?? 48 33 C4 48 89 85 E0 00 00 00 48 8B F9 48 89 4C 24 70 48 8B 89 F0 50 00 00"},
     &g_addr.backpack_apply},
    {{"backpack_option_param", "4C 8B 1D ?? ?? ?? ?? 8D 4A EC 45 33 C0 4D 63 53 20 45 85 D2 7E ?? 0F B6"},
     &g_addr.backpack_option_param},
    {{"backpack_set_life", "48 89 5C 24 08 57 48 83 EC 40 48 8B 41 30 48 8B D9 C5 F8 57 C0 C5 F8 2F C1 C5 F8 29 74 24 30 C5 FA 10 90 14 01 00 00"},
     &g_addr.backpack_set_life},
    {{"backpack_option_resource", "48 83 EC 28 48 8B 41 34 48 8D 51 2C 48 0B 02 75 05 48 83 C4 28 C3 48 89 5C 24 20 E8"},
     &g_addr.backpack_option_resource},
    // docs/re/backpack-drop.md: the two mover switches of DSBackpackComponent. Not the whole taking off (0xF3E3F0) and
    // putting on (0xF3EBE0), which change the local player's carrier.
    {{"backpack_fixed_mover", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 41 30 48 8B E9 48 8B 79 48 48 8B CF"},
     &g_addr.backpack_fixed_mover},
    {{"backpack_attach_mover", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 81 AC 00 00 00"}, &g_addr.backpack_attach_mover},
    {{"hood_request", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 33 DB 48 8D B1 10 2D 00 00 4C 63 16 8B FA"},
     &g_addr.hood_request},
};

constexpr std::ptrdiff_t kPlayerEntity = 0x48;  // Player::mEntity (the script export Player.GetEntity reads it)

using GetLocalPlayerFn = void*(__fastcall*)(int index);
using GetWorldTransformFn = WorldTransform*(__fastcall*)(WorldTransform* out, void* entity);

bool g_faulted = false;  // a call into the game faulted: the layout is not what we think, stop calling

// Where an address is, for the log: "DS2.exe+0x168F9A".
void Where(std::uintptr_t addr, char* out, std::size_t size) {
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &m) &&
        GetModuleFileNameW(m, path, MAX_PATH)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        std::snprintf(out, size, "%ls+0x%llX", name ? name + 1 : path,
                      static_cast<unsigned long long>(addr - reinterpret_cast<std::uintptr_t>(m)));
    } else {
        std::snprintf(out, size, "%p", reinterpret_cast<void*>(addr));
    }
}

void LogFaultUnguarded(const EXCEPTION_POINTERS* ep, const char* what) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    char at[96];
    Where(reinterpret_cast<std::uintptr_t>(er->ExceptionAddress), at, sizeof(at));
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        LOG("[game] fault in %s: access violation at %s, %s address %p", what, at,
            er->ExceptionInformation[0] == 0 ? "reading" : er->ExceptionInformation[0] == 1 ? "writing" : "executing",
            reinterpret_cast<void*>(er->ExceptionInformation[1]));
    else
        LOG("[game] fault in %s: exception 0x%08lX at %s", what, er->ExceptionCode, at);
    const CONTEXT& c = *ep->ContextRecord;
    LOG("[game]   rax %llX rbx %llX rcx %llX rdx %llX rsi %llX rdi %llX", c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi);
    LOG("[game]   r8 %llX r9 %llX r10 %llX r11 %llX r14 %llX r15 %llX rsp %llX", c.R8, c.R9, c.R10, c.R11, c.R14, c.R15,
        c.Rsp);
    CONTEXT ctx = c;  // walk the stack from the fault: the call chain into the game
    for (int i = 0; i < 16 && ctx.Rip; ++i) {
        Where(ctx.Rip, at, sizeof(at));
        LOG("[game]   #%d %s", i, at);
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr);
        if (!fe) {
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
            continue;
        }
        void* handler_data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fe, &ctx, &handler_data, &frame, nullptr);
    }
}

// An exception filter: logs the fault with its call chain. A fault inside engine code that changes state leaves its
// locks held, so catching it freezes the game (seen twice with create): those calls let the crash go on
// (EXCEPTION_CONTINUE_SEARCH), so the game's own crash handler ends it and writes a dump.
int LogFault(const EXCEPTION_POINTERS* ep, const char* what, int result) {
    __try {
        LogFaultUnguarded(ep, what);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("[game] fault in %s (could not log the details)", what);
    }
    return result;
}

bool CallLocalPlayer(void* fn, void** out) {
    __try {
        *out = reinterpret_cast<GetLocalPlayerFn>(fn)(0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// No C++ objects here: __try needs a frame without unwinding.
bool CallLocalPlayerEntity(void* fn, void** out) {
    __try {
        void* player = reinterpret_cast<GetLocalPlayerFn>(fn)(0);
        *out = player ? *reinterpret_cast<void**>(static_cast<char*>(player) + kPlayerEntity) : nullptr;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// EntityResource::CreateEntity (rva 0x168F60). The rotation is three rows of four floats (only the first three read);
// the lifetime is 16 bytes, type 0 = "kept until removed". docs/reverse-engineering.md, "Creating an entity".
struct EntityLifetime {
    std::uint8_t type;
    std::uint8_t pad[7];
    void* data;
};
using CreateEntityFn = void*(__fastcall*)(void* resource, const double* pos, const float* rot, void* unused,
                                          bool safe_placement, void* attack_link, void* parent,
                                          const EntityLifetime* lifetime, void* uuid_source);
using PlaceFn = void(__fastcall*)(void* entity, const WorldTransform* at, bool adjust, std::uint8_t unknown);
using RemoveFn = void(__fastcall*)(void* entity, bool immediate);

bool CallCreate(void* fn, void* resource, const double* pos, const float* rot, void** out) {
    __try {
        const EntityLifetime lifetime = {};
        *out = reinterpret_cast<CreateEntityFn>(fn)(resource, pos, rot, nullptr, false, nullptr, nullptr, &lifetime, nullptr);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_create", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallPlace(void* fn, void* entity, const WorldTransform* at) {
    __try {
        reinterpret_cast<PlaceFn>(fn)(entity, at, false, 0);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_place", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallRemove(void* fn, void* entity, bool immediate) {
    __try {
        reinterpret_cast<RemoveFn>(fn)(entity, immediate);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_remove", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

using RttiAllocFn = void*(__fastcall*)(const void* rtti);
using PlayerCtorFn = void*(__fastcall*)(void* player, void* owner);
using PlayerSetEntityFn = void(__fastcall*)(void* player, void* entity);
using PostSpawnFn = void(__fastcall*)(void* entity, void* msg);

bool CallRttiAlloc(void* fn, const void* rtti, void** out) {
    __try {
        *out = reinterpret_cast<RttiAllocFn>(fn)(rtti);
        return true;
    } __except (LogFault(GetExceptionInformation(), "rtti_alloc", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallPlayerCtor(void* fn, void* player, void* owner) {
    __try {
        reinterpret_cast<PlayerCtorFn>(fn)(player, owner);
        return true;
    } __except (LogFault(GetExceptionInformation(), "player_game_ctor", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallPlayerSetEntity(void* fn, void* player, void* entity) {
    __try {
        reinterpret_cast<PlayerSetEntityFn>(fn)(player, entity);
        return true;
    } __except (LogFault(GetExceptionInformation(), "player_set_entity", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallPostSpawn(void* fn, void* entity) {
    // The handler never reads the message (rdx); a zeroed one in case a later build does.
    alignas(16) std::uint8_t msg[0x40] = {};
    __try {
        reinterpret_cast<PostSpawnFn>(fn)(entity, msg);
        return true;
    } __except (LogFault(GetExceptionInformation(), "player_post_spawn", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool CallGetWorldTransform(void* fn, void* entity, WorldTransform* out) {
    __try {
        reinterpret_cast<GetWorldTransformFn>(fn)(out, entity);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_get_world_transform", EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}

}  // namespace

Build GameBuild() {
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    switch (reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew)->FileHeader.TimeDateStamp) {
        case 1773831095: return Build::v1_0_48;
        case 1782427206: return Build::v1_10_89;
        default: return Build::unknown;
    }
}

const char* GameVersion() {
    switch (GameBuild()) {
        case Build::v1_0_48: return "1.0.48";
        case Build::v1_10_89: return "1.10.89";
        default: return "unknown";
    }
}

bool ForThisBuild(const Row& row) { return row.only == Build::unknown || row.only == GameBuild(); }

bool ResolveOne(const char* name) {
    const auto code = scan::CodeRanges(reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr)));
    for (const Row& row : kRows)
        if (ForThisBuild(row) && !std::strcmp(row.target.name, name)) {
            const scan::Located l = scan::Locate(code, row.target);
            *row.out = reinterpret_cast<void*>(l.address);
            return l.address != 0;
        }
    return false;
}

int Resolve() {
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto code = scan::CodeRanges(base);
    std::size_t code_bytes = 0;
    for (const auto& r : code) code_bytes += r.size;
    LOG("[game] scanning %zu code section(s), %zu MB", code.size(), code_bytes >> 20);
    std::vector<scan::Target> targets;
    for (const Row& row : kRows)
        if (ForThisBuild(row)) targets.push_back(row.target);
    const auto started = std::chrono::steady_clock::now();
    const std::vector<scan::Located> located = scan::LocateAll(code, targets);
    LOG("[game] address search: %lld ms", static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - started).count()));
    int found = 0, wanted = 0;
    for (const Row& row : kRows) {
        if (!ForThisBuild(row)) continue;
        scan::Located l = located[wanted++];
        if (*row.out) l.address = reinterpret_cast<std::uintptr_t>(*row.out);  // ResolveOne; hooked by now: not findable
        if (l.address) {
            *row.out = reinterpret_cast<void*>(l.address);
            ++found;
            LOG("[game] %-24s exe+0x%llX", row.target.name, static_cast<unsigned long long>(l.address - reinterpret_cast<std::uintptr_t>(base)));
        } else {
            LOG("[game] %-24s MISSING: %s", row.target.name, l.error.c_str());
        }
    }
    LOG("[game] %d of %d found (game %s)", found, wanted, GameVersion());
    return found;
}

const Addresses& Get() { return g_addr; }

void* LocalPlayer() {
    if (g_faulted || !g_addr.player_get_local) return nullptr;
    void* player = nullptr;
    return CallLocalPlayer(g_addr.player_get_local, &player) ? player : nullptr;
}

bool ReadMemory(const void* at, void* out, std::size_t size) {
    __try {
        std::memcpy(out, at, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteMemory(void* at, const void* in, std::size_t size) {
    __try {
        std::memcpy(at, in, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void* LocalPlayerEntity() {
    if (g_faulted || !g_addr.player_get_local) return nullptr;
    void* entity = nullptr;
    if (!CallLocalPlayerEntity(g_addr.player_get_local, &entity)) {
        g_faulted = true;
        LOG("[game] fault reading the local player: player features off");
        return nullptr;
    }
    return entity;
}

namespace {
bool InImage(std::uintptr_t p, std::size_t n) {
    const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    return p >= base && p + n <= base + nt->OptionalHeader.SizeOfImage;
}
std::uintptr_t ImageBase() { return reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr)); }

// MSVC x64 RTTI: vtable[-1] -> CompleteObjectLocator {sig, offset, cd offset, int type_descriptor_rva,
// int hierarchy_rva, ...}; TypeDescriptor +0x10 = the decorated name ".?AVName@@". The hierarchy {sig, attr,
// int count, int base_array_rva}; the base array holds rvas of BaseClassDescriptors, each starting with its
// TypeDescriptor rva (the class itself first). Every read is checked or guarded: `object` may be any pointer.
std::uintptr_t ObjectLocator(const void* object) {
    const auto vtable = *reinterpret_cast<const std::uintptr_t*>(object);
    if (!InImage(vtable - 8, 8)) return 0;
    const auto col = *reinterpret_cast<const std::uintptr_t*>(vtable - 8);
    return InImage(col, 24) ? col : 0;
}
const char* TypeName(std::uint32_t td_rva) {
    const auto td = ImageBase() + td_rva;
    return InImage(td + 0x10, 64) ? reinterpret_cast<const char*>(td + 0x10) : nullptr;
}
bool ReadClassName(const void* object, char* out, std::size_t size) {
    __try {
        const auto col = ObjectLocator(object);
        const char* name = col ? TypeName(*reinterpret_cast<const std::uint32_t*>(col + 12)) : nullptr;
        if (!name) return false;
        std::size_t i = 0;
        for (; i + 1 < size && name[i]; ++i) out[i] = name[i];
        out[i] = 0;
        return i > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool IsAUnguarded(const void* object, const char* decorated) {
    const auto col = ObjectLocator(object);
    if (!col) return false;
    const auto chd = ImageBase() + *reinterpret_cast<const std::uint32_t*>(col + 16);
    if (!InImage(chd, 16)) return false;
    const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(chd + 8);
    const auto bases = ImageBase() + *reinterpret_cast<const std::uint32_t*>(chd + 12);
    if (count > 256 || !InImage(bases, count * 4)) return false;
    for (std::uint32_t i = 0; i < count; ++i) {
        const auto bcd = ImageBase() + reinterpret_cast<const std::uint32_t*>(bases)[i];
        if (!InImage(bcd, 4)) return false;
        const char* name = TypeName(*reinterpret_cast<const std::uint32_t*>(bcd));
        if (name && std::strcmp(name, decorated) == 0) return true;
    }
    return false;
}
bool IsA(const void* object, const char* decorated) {
    if (!object) return false;
    __try {
        return IsAUnguarded(object, decorated);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool ReadPointer(const void* at, void** out) {
    __try {
        *out = *reinterpret_cast<void* const*>(at);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
constexpr const char* kEntityResource = ".?AVEntityResource@@";
constexpr const char* kPlayerResource = ".?AVDSPlayerEntityResource@@";
constexpr const char* kPlayerEntityClass = ".?AVDSPlayerEntity@@";
}  // namespace

static void Fault(const char* what) {
    g_faulted = true;
    LOG("[game] fault in %s: game features off for this session (restart the game before testing again)", what);
}

void* CreateEntity(void* resource, const WorldTransform& at) {
    if (g_faulted || !g_addr.entity_create || !resource) return nullptr;
    // A wrong object faults deep inside the engine with its locks held, and the game freezes (seen with F8): only
    // ever hand it a real EntityResource.
    if (!IsA(resource, kEntityResource)) {
        LOG("[game] not creating from %p: it is a %s, not an EntityResource", resource, ClassName(resource));
        return nullptr;
    }
    alignas(16) const float rot[12] = {at.rot[0], at.rot[1], at.rot[2], 0, at.rot[3], at.rot[4], at.rot[5], 0,
                                       at.rot[6], at.rot[7], at.rot[8], 0};
    void* entity = nullptr;
    if (!CallCreate(g_addr.entity_create, resource, at.pos, rot, &entity)) Fault("entity_create");
    return entity;
}

namespace {
void __fastcall StreamCallbackNoOp(void*, void*, void*) {}
void* const kStreamCallbackVtable[8] = {
    reinterpret_cast<void*>(&StreamCallbackNoOp), reinterpret_cast<void*>(&StreamCallbackNoOp),
    reinterpret_cast<void*>(&StreamCallbackNoOp), reinterpret_cast<void*>(&StreamCallbackNoOp),
    reinterpret_cast<void*>(&StreamCallbackNoOp), reinterpret_cast<void*>(&StreamCallbackNoOp),
    reinterpret_cast<void*>(&StreamCallbackNoOp), reinterpret_cast<void*>(&StreamCallbackNoOp)};
struct StreamCallbackObject { void* const* vtable; } g_stream_callback{kStreamCallbackVtable};
}  // namespace

void* StreamNoOpCallback() { return &g_stream_callback; }

namespace {
bool CallHold(void* mgr, void** ref, const void* entity_ref, void* request, void* priority) {
    __try {
        reinterpret_cast<void(__fastcall*)(void*, const void*)>(g_addr.streaming_ref_assign)(ref, entity_ref);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t, void*, void*)>(request)(mgr, ref, 1, StreamNoOpCallback(), nullptr);
        reinterpret_cast<void(__fastcall*)(void*, void*, std::uint8_t)>(priority)(mgr, ref, 7);
        return true;
    } __except (EXCEPTION_CONTINUE_SEARCH) {  // inside the engine: let the game crash and dump
        return false;
    }
}
}  // namespace

void** HoldResource(void** ref, const void* entity) {
    void* mgr = nullptr;
    if (!entity || !g_addr.streaming_manager_global || !g_addr.streaming_ref_assign) return nullptr;
    ReadMemory(g_addr.streaming_manager_global, &mgr, sizeof(mgr));
    void* vt = nullptr;
    if (!mgr || !ReadMemory(mgr, &vt, sizeof(vt)) || !vt) return nullptr;
    void* request = nullptr;
    void* priority = nullptr;
    ReadMemory(static_cast<char*>(vt) + 0x30, &request, sizeof(request));
    ReadMemory(static_cast<char*>(vt) + 0x40, &priority, sizeof(priority));
    if (!request || !priority) return nullptr;
    if (!ref) ref = new void*(nullptr);
    return CallHold(mgr, ref, static_cast<const char*>(entity) + 0x68, request, priority) ? ref : nullptr;
}

void* HeldResource(void* const* ref) {
    if (!ref) return nullptr;
    void* node = nullptr;
    void* entry = nullptr;
    void* obj = nullptr;
    std::uint64_t flags = 0;
    ReadMemory(ref, &node, sizeof(node));
    if (!node || !ReadMemory(node, &entry, sizeof(entry)) || !entry) return nullptr;
    ReadMemory(static_cast<char*>(node) + 8, &flags, sizeof(flags));
    if (!(flags >> 59 & 1)) return nullptr;
    ReadMemory(static_cast<char*>(entry) + 0x20, &obj, sizeof(obj));
    return obj;
}

bool PlaceEntity(void* entity, const WorldTransform& at) {
    if (g_faulted || !g_addr.entity_place || !entity) return false;
    if (!CallPlace(g_addr.entity_place, entity, &at)) {
        Fault("entity_place");
        return false;
    }
    return true;
}

std::uint16_t CurrentArea() {
    char* mgr = nullptr;
    std::uint8_t ready = 0;
    std::uint16_t area = 0xFFFF;
    if (!g_addr.area_manager_global || !ReadPointer(g_addr.area_manager_global, reinterpret_cast<void**>(&mgr)) || !mgr ||
        !ReadMemory(mgr + 0xA8, &ready, 1) || !ready || !ReadMemory(mgr + 0x50, &area, 2))
        return 0xFFFF;
    return area;
}

std::uint8_t AreaReason() {
    char* mgr = nullptr;
    std::uint8_t reason = 0;
    if (g_addr.area_manager_global && ReadPointer(g_addr.area_manager_global, reinterpret_cast<void**>(&mgr)) && mgr) ReadMemory(mgr + 0xA0, &reason, 1);
    return reason;
}

// How the baggage manager carries cargo over a map change: its settings, one per reason and target map (+0x20 u8, +0x22 u16, 0xFFFF
// any). It reads the one it finds without a check (0x11E7A16), so there must be one.
bool CargoRuleFor(std::uint8_t reason, std::uint16_t area) {
    char *bag = nullptr, *res = nullptr, *list = nullptr;
    std::int32_t n = 0;
    if (!g_addr.baggage_manager || !ReadPointer(g_addr.baggage_manager, reinterpret_cast<void**>(&bag)) || !bag ||
        !ReadPointer(bag + 0x10, reinterpret_cast<void**>(&res)) || !res || !ReadMemory(res + 0x370, &n, 4) ||
        !ReadPointer(res + 0x378, reinterpret_cast<void**>(&list)) || !list || n <= 0 || n > 256)
        return false;
    bool found = false;
    for (std::int32_t i = 0; i < n; ++i) {
        char* rule = nullptr;
        std::uint8_t b[0x30];
        if (!ReadPointer(list + i * 8, reinterpret_cast<void**>(&rule)) || !rule || !ReadMemory(rule + 0x20, b, sizeof(b))) return false;
        std::uint16_t to;
        std::memcpy(&to, b + 2, 2);
        char hex[sizeof(b) * 2 + 1];
        for (std::size_t k = 0; k < sizeof(b); ++k) std::snprintf(hex + k * 2, 3, "%02X", b[k]);
        LOG("[area] cargo rule %d of %d: reason %u to map %u: %s", i + 1, n, b[0], to, hex);
        found |= b[0] == reason && (to == area || to == 0xFFFF);
    }
    return found;
}

const char* ChangeArea(std::uint16_t area, const WorldTransform& at) {
    constexpr std::uint8_t kPlateGate = 3;  // EDSAreaChangeReason
    if (g_faulted || !g_addr.change_area || CurrentArea() == 0xFFFF) return "the game's way to the other continent was not found";
    if (!CargoRuleFor(kPlateGate, area)) return "the game has no rule for your cargo on that way";
    using Fn = bool(__fastcall*)(void*, std::uint16_t, std::uint8_t, const WorldTransform*, std::uint32_t, std::uint8_t);
    __try {
        return reinterpret_cast<Fn>(g_addr.change_area)(nullptr, area, kPlateGate, &at, 0xFFFFFFFF, 0)
                   ? nullptr
                   : "the game refused (an order's scene or a load is on)";
    } __except (LogFault(GetExceptionInformation(), "change_area", EXCEPTION_CONTINUE_SEARCH)) {
    }
    Fault("change_area");
    return "the game faulted";
}

bool Falling(void* human) {
    if (g_faulted || !g_addr.human_is_falling || !human) return false;
    __try {
        return reinterpret_cast<bool(__fastcall*)(void*)>(g_addr.human_is_falling)(human);
    } __except (LogFault(GetExceptionInformation(), "human_is_falling", EXCEPTION_CONTINUE_SEARCH)) {
        return false;
    }
}

bool RemoveEntity(void* entity, bool immediate) {
    if (g_faulted || !g_addr.entity_remove || !entity) return false;
    if (!CallRemove(g_addr.entity_remove, entity, immediate)) {
        Fault("entity_remove");
        return false;
    }
    return true;
}

namespace {
using SetResourceFn = void(__fastcall*)(void* entity, void* resource);
SetResourceFn g_set_resource = nullptr;
std::atomic<void*> g_player_resource{nullptr};

bool AddRef(void* object) {  // RTTIRefObject: the reference count is the low 22 bits of +8
    __try {
        _InterlockedIncrement(reinterpret_cast<volatile long*>(static_cast<char*>(object) + 8));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Entities made from a non-player HumanoidResource (for the skeleton probe): a ring, any thread writes.
constexpr int kHumanRing = 512;
std::atomic<void*> g_humans[kHumanRing];
std::atomic<unsigned> g_humans_next{0};

// Set by CreateEntityForPlayer around its create call, read by the SetResource hook (same thread only).
struct PendingBind {
    DWORD thread = 0;
    void* resource = nullptr;
    void* player = nullptr;
    void* body = nullptr;    // the new entity made from the resource (seen by the SetResource hook)
    void* entity = nullptr;  // the body the Player was given to
    bool spawned = false;    // the body had its post-spawn step and its logic muted (PostSpawnBody, MuteBodyLogic)
};
PendingBind g_pending;

// Entity::SetResource (vfunc +0x28): the factory hands every new entity the resource it was made from. Only reads
// here, then the real function runs unchanged.
void __fastcall SetResourceDetour(void* entity, void* resource) {
    if (resource && resource != g_player_resource.load() && IsA(resource, kPlayerResource) && IsA(entity, kPlayerEntityClass)) {
        // Our own reference keeps it alive: the entity's reference is shared by GUID and can be taken over (see the doc).
        if (AddRef(resource)) {
            g_player_resource.store(resource);
            LOG("[game] the player's resource: %p (given to %p)", resource, entity);
        }
    }
    // Each resource class the game hands out, once per run (issue #58: characters in cutscenes, e.g. Rainy and
    // Tomorrow, never reached the skeleton watch: they are not made from a HumanoidResource). Up to 400 classes.
    if (resource) {
        static std::mutex s_lock;
        static std::unordered_set<std::string> s_seen;
        const char* rc = ClassName(resource);
        bool fresh = false;
        {
            std::lock_guard<std::mutex> l(s_lock);
            fresh = s_seen.size() < 400 && s_seen.insert(rc).second;
        }
        if (fresh) LOG("[res] new resource class %s, entity %s", rc, ClassName(entity));
    }
    // Non-player humans, kept for the skeleton probe: HumanoidResources, and any resource class named for a humanoid
    // or a character (the cutscene cast).
    if (resource && !IsA(resource, kPlayerResource)) {
        const char* rc = ClassName(resource);
        // The cutscene cast is plain Entity / EntityResource (test 12-12 09:52: no character class at all), so
        // during a cutscene every plain entity goes in too; the watch keeps only those with a skeleton near you.
        const bool cast = std::strcmp(rc, ".?AVEntityResource@@") == 0 && std::strcmp(ClassName(entity), ".?AVEntity@@") == 0 &&
                          ReadGameState().cutscene;
        if (cast || IsA(resource, ".?AVHumanoidResource@@") || std::strstr(rc, "Humanoid") || std::strstr(rc, "Character"))
            g_humans[g_humans_next.fetch_add(1) % kHumanRing].store(entity);
    }
    // Non-player humans (route C in the doc): log the first few plain HumanoidResources the game gives out.
    static std::atomic<int> s_humanoids{0};
    if (resource && s_humanoids.load() < 20 && std::strcmp(ClassName(resource), ".?AVHumanoidResource@@") == 0) {
        ++s_humanoids;
        void* controller = nullptr;
        ReadPointer(static_cast<char*>(entity) + 0x338, &controller);  // usually still empty this early
        LOG("[game] a non-player human: resource %p, entity %p %s, controller %p", resource, entity, ClassName(entity),
            controller);
    }
    g_set_resource(entity, resource);

    // Our own create (CreateEntityForPlayer): remember which new entity is the body; it gets its Player once placed.
    PendingBind& b = g_pending;
    if (b.player && GetCurrentThreadId() == b.thread && resource == b.resource && !b.body && IsA(entity, kPlayerEntityClass))
        b.body = entity;
}

// What the engine's player spawn (PlayerGame, 0x74FE10) sends a new player body after making it, and CreateEntity does
// not: MsgPostSpawnPlayerCharacter. Its handler fills the body's +0x5730 helper from the resource (+0x4D8/+0x4E0 into
// +0x30/+0x38); without it the first Life update reads a null table (docs: "Creating an entity", fourth test).
// Checks what the handler reads first, and that it filled the helper after. False: the body must not update.
bool PostSpawnBody(char* body) {
    if (!g_addr.player_post_spawn) return false;
    char* node = nullptr;
    char* entry = nullptr;
    std::uint64_t tag = 0;
    char* res = nullptr;
    void* t30 = nullptr;
    void* t38 = nullptr;
    char* helper = nullptr;
    if (!ReadPointer(body + 0x68, reinterpret_cast<void**>(&node)) || !node ||
        !ReadPointer(node, reinterpret_cast<void**>(&entry)) || !entry || !ReadMemory(node + 8, &tag, 8) ||
        !((tag >> 59) & 1) || !ReadPointer(entry + 0x20, reinterpret_cast<void**>(&res)) || !res ||
        !ReadPointer(res + 0x4D8, &t30) || !t30 || !ReadPointer(res + 0x4E0, &t38) || !t38 ||
        !ReadPointer(body + 0x5730, reinterpret_cast<void**>(&helper)) || !helper) {
        LOG("[game] post-spawn: the body is not as expected (resource %p, tables %p %p, helper %p): not sending", res, t30,
            t38, helper);
        return false;
    }
    if (!CallPostSpawn(g_addr.player_post_spawn, body)) return false;
    void* h30 = nullptr;
    void* h38 = nullptr;
    ReadPointer(helper + 0x30, &h30);
    ReadPointer(helper + 0x38, &h38);
    const bool ok = h30 == t30 && h38 == t38;
    LOG("[game] post-spawn: body's helper now %p %p (%s)", h30, h38, ok ? "ok" : "NOT filled");
    return ok;
}

thread_local int g_partner_scope = 0;

// The global player state's "player's backpack" setter (0xD84ED0, docs, seventh test). DSBackpackComponent calls it
// with its entity at MsgEntityInit and with null at MsgPrepareForRemoval: from the partner's body that would take
// the registration from the local player's backpack, then clear it.
using BackpackSetFn = void(__fastcall*)(void* unused, void* backpack);
BackpackSetFn g_backpack_set = nullptr;

void __fastcall BackpackSetDetour(void* unused, void* backpack) {
    if (g_partner_scope > 0) {
        LOG("[game] the partner's body set the player's backpack (%p): ignored", backpack);
        return;
    }
    g_backpack_set(unused, backpack);
}

// The step of the engine's spawn (0x16C450) that makes an entity's components and sends MsgEntityInit: our body must
// have its Player by then (the player components read it in MsgEntityInit).
using BuildComponentsFn = void*(__fastcall*)(void* entity, void* a, void* b, void* c, void* d, void* e);
BuildComponentsFn g_build_components = nullptr;

// World NPCs as they spawn (porters, MULEs, ...): every entity whose components include a GraphAnimationManager
// (its own animation graph, test 12-12 17:51), for the cast list. They are plain Entity / EntityResource, so the
// SetResource hook's humanoid ring never saw them (test 18:17: no MULE or porter reached the cast list). Any thread.
constexpr unsigned kNpcRing = 8192;  // every entity built (test 19:01: the porters were in no filtered group)
std::atomic<void*> g_npcs[kNpcRing];
std::atomic<unsigned> g_npcs_next{0};
std::atomic<unsigned> g_npcs_taken{0};

// Every entity whose components were just built, for the cast list (castload sorts them: NPCs, player-type bodies,
// and anything near you). Tests 18:49-19:01: the friendly porters were not among the animation-graph entities, the
// player-type bodies or the cargo carriers, so nothing is filtered here any more.
void NoteIfNpc(void* entity) { g_npcs[g_npcs_next.fetch_add(1) % kNpcRing].store(entity); }

void* __fastcall BuildComponentsDetour(void* entity, void* a, void* b, void* c, void* d, void* e) {
    PendingBind& p = g_pending;
    if (p.body && entity == p.body && !p.entity && GetCurrentThreadId() == p.thread) {
        void* current = nullptr;
        void* bound = nullptr;
        ReadPointer(static_cast<char*>(entity) + 0x338, &current);
        ReadPointer(static_cast<char*>(p.player) + 0x48, &bound);
        if (current || bound) {
            LOG("[game] not giving the body its Player: it already has %p, the Player already has %p", current, bound);
        } else {
            // Only the two links for now: Player::SetEntity also registers the body's physics with a world system,
            // which faults before the components exist (0x7EB190 -> 0x4CA910: no shape yet). CreateEntityForPlayer
            // does the real bind once create returns. Nothing else knows this entity yet (game thread, inside create).
            *reinterpret_cast<void**>(static_cast<char*>(entity) + 0x338) = p.player;
            *reinterpret_cast<void**>(static_cast<char*>(p.player) + 0x48) = entity;
            p.entity = entity;
        }
    }
    if (!p.entity || entity != p.entity || GetCurrentThreadId() != p.thread) {
        void* r = g_build_components(entity, a, b, c, d, e);
        NoteIfNpc(entity);
        return r;
    }

    void* result = g_build_components(entity, a, b, c, d, e);
    // Still before the entity manager knows the body (AddEntity comes after this step), so no update can run yet.
    // The body then gets only the updates that draw and animate it (mute.hpp); its player logic would read what
    // only the pad-0 player has.
    p.spawned = PostSpawnBody(static_cast<char*>(entity)) && MuteBodyLogic(entity, true) >= 0;
    return result;
}

// Reads only. Entity+0x68 is a StreamingRef: node {entry*, flags}; entry +0x10 GUID key, +0x20 the object.
void LogResourceRefUnguarded(const char* e) {
    const auto guid = [](const char* p) {
        const auto* q = reinterpret_cast<const std::uint64_t*>(p + 0x10);
        static thread_local char out[2][40];
        static thread_local int n = 0;
        char* o = out[n++ & 1];
        std::snprintf(o, 40, "%016llX%016llX", static_cast<unsigned long long>(q[0]), static_cast<unsigned long long>(q[1]));
        return o;
    };
    const char* node = *reinterpret_cast<char* const*>(e + 0x68);
    const char* entry = node ? *reinterpret_cast<char* const*>(node) : nullptr;
    const char* obj = entry ? *reinterpret_cast<char* const*>(entry + 0x20) : nullptr;
    LOG("[game] player GUID %s; its resource ref: node %p, entry %p key %s, holds %p %s GUID %s", guid(e), node, entry,
        entry ? guid(entry) : "-", obj, obj ? ClassName(obj) : "-", obj ? guid(obj) : "-");
}
}  // namespace

bool InPartnerScope() { return g_partner_scope > 0; }
PartnerScope::PartnerScope() { ++g_partner_scope; }
PartnerScope::~PartnerScope() { --g_partner_scope; }

namespace {
thread_local int g_removal_scope = 0;
}  // namespace
bool InRemovalScope() { return g_removal_scope > 0; }
RemovalScope::RemovalScope() { ++g_removal_scope; }
RemovalScope::~RemovalScope() { --g_removal_scope; }

namespace {
// One entry per body slot: the query job runs on worker threads, so a small lock-free table (no lock, no allocation).
std::atomic<void*> g_no_triggers[bodies::kSlots];
using QueryTriggersFn = void(__fastcall*)(const double*, void*, int*, void*);
QueryTriggersFn g_query_triggers = nullptr;
std::atomic<unsigned> g_triggers_skipped[bodies::kSlots];

// Worker threads (the query job): no locks, no allocation. The original empties the array first; so do we.
void __fastcall QueryTriggersDetour(const double* pos, void* world, int* out, void* entity) {
    if (entity)
        for (int s = 1; s <= bodies::kMaxBodies; ++s)
            if (entity == g_no_triggers[s].load(std::memory_order_relaxed)) {
                out[0] = 0;
                g_triggers_skipped[s].fetch_add(1, std::memory_order_relaxed);
                return;
            }
    g_query_triggers(pos, world, out, entity);
}

thread_local int g_body_slot = 0;  // 0: none set (CurrentBodySlot says 1)
bodies::EntityTable g_bodies;
}  // namespace

void IgnoreTriggersFor(int slot, void* entity) {
    if (!bodies::ValidSlot(slot)) return;
    const unsigned skipped = g_triggers_skipped[slot].exchange(0);
    if (!entity && g_no_triggers[slot].load())
        LOG("[game] body %d's trigger tests skipped while it was here: %u", slot, skipped);
    g_no_triggers[slot].store(entity);
}

int CurrentBodySlot() { return bodies::ValidSlot(g_body_slot) ? g_body_slot : 1; }
BodySlotScope::BodySlotScope(int slot) : was_(g_body_slot) { g_body_slot = slot; }
BodySlotScope::~BodySlotScope() { g_body_slot = was_; }

void RegisterBody(int slot, void* body) { g_bodies.Set(slot, body); }
int SlotOfBody(const void* body) { return g_bodies.SlotOf(body); }
void* BodyInSlot(int slot) { return g_bodies.Get(slot); }
int BodyCount() { return g_bodies.Count(); }

// The other players' sounds (2026-12-10: heard at full volume from anywhere): every entity sound gets owner flags,
// which become inputs of the sound graphs (2 inIsDirectlyCausedByPlayer, 4 inIsCausedByPlayerAssociatedEntity,
// 8 inIsAssociatedPlayerLocal). A body is a DSPlayerEntity with a Player, so its sounds said "caused by the player";
// for a body and anything attached to it those three are cleared: a plain world sound, with distance falloff.
using SoundFlagsFn = std::uint32_t(__fastcall*)(void* entity, bool b);
SoundFlagsFn g_sound_flags = nullptr;
std::atomic<int> g_sound_logged{0};
std::uint32_t __fastcall SoundFlagsDetour(void* entity, bool b) {
    std::uint32_t f = g_sound_flags(entity, b);
    if (!entity || !g_bodies.Count()) return f;
    const void* root = entity;
    for (int i = 0; i < 16; ++i) {  // the root parent (+0x80): the body for its backpack, gear and cargo
        void* parent = nullptr;
        if (!ReadPointer(static_cast<const char*>(root) + 0x80, &parent) || !parent) break;
        root = parent;
    }
    const int slot = g_bodies.SlotOf(root) ? g_bodies.SlotOf(root) : g_bodies.SlotOf(entity);
    if (!slot) return f;
    if ((f & 0xE) && g_sound_logged.fetch_add(1) < 8)
        LOG("[sound] a sound of body %d (entity %p): owner flags 0x%X -> 0x%X (a world sound, not the player's)", slot,
            entity, f, f & ~0xEu);
    return f & ~0xEu;
}

bool InstallSoundFix() {
    if (!g_addr.sound_owner_flags) {
        LOG("[sound] address missing: the other players' sounds stay the player's (heard from anywhere)");
        return false;
    }
    return hooks::Create("sound_owner_flags", g_addr.sound_owner_flags, &SoundFlagsDetour, &g_sound_flags);
}

// Who hides your gear (2026-12-11: 12 of the player's parts turn invisible ~3 s after every load, gear and menus
// hidden until a pickup). Entity::SetVisible (0x133670) is hooked: a change of the visible bit on the watched entity
// or anything under it (4 levels) is logged with the caller. "Find what writes it", from the reversing checklist:
// most writes of +0x98 bit 1 go through this setter (three-player-bugs.md), so it names the function behind them.
std::atomic<void*> g_visible_owner{nullptr};
using SetVisibleHookFn = void(__fastcall*)(void*, bool);
SetVisibleHookFn g_set_visible = nullptr;
std::atomic<int> g_visible_logs{0};

// Entities kept in sight whatever the game asks (KeepVisible), and what it asked last. Only while KeepVisible is called: after
// a load the address can be another entity's.
std::atomic<void*> g_keep_visible[2];
std::atomic<bool> g_keep_asked[2];
std::atomic<ULONGLONG> g_keep_until{0};

void __fastcall SetVisibleDetour(void* e, bool visible) {
    for (int i = 0; i < 2; ++i)
        if (e && g_keep_visible[i].load(std::memory_order_relaxed) == e && GetTickCount64() < g_keep_until.load())
            g_keep_asked[i].store(visible), visible = true;
    std::uint64_t before = 0;
    const bool read = e && ReadMemory(static_cast<char*>(e) + 0x98, &before, 8);
    g_set_visible(e, visible);
    void* owner = g_visible_owner.load(std::memory_order_relaxed);
    if (!owner || !read || ((before & 2) != 0) == visible || g_visible_logs.load() >= 300) return;
    bool mine = false;
    void* p = e;
    for (int i = 0; i < 5 && p && !mine; ++i) {
        mine = p == owner;
        void* up = nullptr;
        ReadPointer(static_cast<char*>(p) + 0x80, &up);
        p = up;
    }
    if (!mine || e == owner) return;
    ++g_visible_logs;
    char from[96];
    Where(reinterpret_cast<std::uintptr_t>(_ReturnAddress()), from, sizeof(from));
    LOG("[visible] your %s %p %s, set by %s", ClassName(e), e, visible ? "shown" : "HIDDEN", from);
}

// The pose followers (CapturePoseSource). A source as 0x26736E0 reads it: joints vector at +0x30/+0x38, floats at
// +0x98/+0xA0 (left empty). Three buffers turn round so the hook (job threads) never reads one being filled.
constexpr int kPoseJoints = 256;
struct PoseSource {
    char raw[0xB0];
};
using ExtPoseFn = void(__fastcall*)(void* comp, void* msg);
using PoseCopyFn = void(__fastcall*)(void* pose, void* source);
ExtPoseFn g_ext_pose = nullptr;
PoseCopyFn g_pose_copy = nullptr;
// Per follower: its own rest joints (its first pose, the T pose), and three composed sources: your joint rotations on
// its own bone lengths (test 19:42: your whole joints, translations too, bent Rainy out of shape).
struct Follower {
    void* entity = nullptr;
    void* source = nullptr;  // whose pose it copies
    bool partners = false;   // worn by another player
    void* strap = nullptr;   // PoseFollow::strap
    int joints = 0;  // 0 until its rest pose is read
    std::atomic<float> hips{1};  // HipScale
    std::atomic<float> body{1};  // WidthScale
    std::int16_t parents[kLegJoints]{};  // of its rig, once `hands` is set
    std::atomic<float> hands[2]{};  // the wrists' distance on the player and, copied as it was, on this one (FitLimbs)
    std::atomic<float> moved[2]{};  // the farthest a foot and a hand were moved since the last log line (FitLimbs)
    std::atomic<float> lowered{0}, lowered_to{0};  // metres its player's pose was lowered, and the number that gave
    std::atomic<std::uint64_t> fitted{0};  // poses of the player wearing it given its bones
    char rest[kPoseJoints * 0x30];
};
Follower g_followers[kPoseFollowers];
std::atomic<void*> g_headless{nullptr};  // SetHeadless
struct {
    std::atomic<void*> source{nullptr};
    std::atomic<double> metres{0};
} g_sunk[8];
alignas(16) char g_your_joints[kPoseJoints * 0x30];
alignas(16) char g_follow_joints[kPoseFollowers][3][kPoseJoints * 0x30];
PoseSource g_follow_sources[kPoseFollowers][3];
std::atomic<bool> g_follow_ready[kPoseFollowers];
std::atomic<float> g_pose_digest{0};
std::atomic<int> g_pose_ready{-1};
std::atomic<void*> g_pose_followers[kPoseFollowers];
std::atomic<std::uint64_t> g_pose_follow_calls{0};
std::atomic<std::uint64_t> g_pose_follower_hits[kPoseFollowers];
std::atomic<bool> g_pose_off{false};
std::atomic<void*> g_fit_models[kPoseFollowers];  // the SkinnedModel of the player wearing follower i
std::atomic<void*> g_strap_on[kPoseFollowers], g_strap_of[kPoseFollowers];  // follower i is a strap: the models of its wearer and of Sam's own
// A worn character is updated after its wearer in each frame (UpdateAfter): it takes the pose and the place the wearer got in
// that same frame. Before, both were the last frame's, so it ran behind by a step that changed with the frame time.
std::atomic<bool> g_follow_live[kPoseFollowers];
alignas(16) char g_live_yours[kPoseFollowers][kPoseJoints * 0x30];
alignas(16) char g_live_joints[kPoseFollowers][kPoseJoints * 0x30];
PoseSource g_live_sources[kPoseFollowers];
bool TakeLivePose(int i);
// Stutter check (log only): how far a worn follower is from its wearer (entity +0xE8, 3 doubles) when its pose is given,
// [0] in our own forced updates, [1] in the game's own, [2] in the game's own for partners' characters. A gap in the game's updates means it draws the skin where the
// wearer was before (the owner, 2026-12-23: "skin still stuttering" with da216de in).
thread_local bool t_forcing = false;
struct GapStat {
    std::atomic<std::uint64_t> n{0}, sum_mm{0}, max_mm{0};
};
GapStat g_worn_gap[3];
std::atomic<unsigned> g_partner_live{0};  // poses of the same frame given to partners' characters
using PoseToSlotFn = void(__fastcall*)(void* pose, void* slot);
PoseToSlotFn g_pose_to_slot = nullptr;

int PoseFollowerIndex(void* e) {
    for (int i = 0; i < kPoseFollowers; ++i)
        if (e && g_pose_followers[i].load(std::memory_order_relaxed) == e) return i;
    return -1;
}

void __fastcall ExtPoseDetour(void* comp, void* msg) {
    g_ext_pose(comp, msg);
    if (g_pose_off.load(std::memory_order_relaxed)) return;
    const int b = g_pose_ready.load(std::memory_order_acquire);
    if (b < 0 || !g_pose_copy) return;
    __try {
        void* e = *reinterpret_cast<void**>(static_cast<char*>(comp) + 0x48);
        const int i = PoseFollowerIndex(e);
        if (i < 0) return;
        void* pose = *reinterpret_cast<void**>(static_cast<char*>(msg) + 0x10);
        if (!pose) return;
        if (!g_follow_ready[i].load(std::memory_order_acquire)) return;
        const bool live = g_follow_live[i].load(std::memory_order_acquire) && TakeLivePose(i);
        g_pose_copy(pose, live ? &g_live_sources[i] : &g_follow_sources[i][b]);
        g_pose_follow_calls.fetch_add(1, std::memory_order_relaxed);
        if (const char* w = static_cast<const char*>(g_followers[i].source); w && g_fit_models[i].load() && !FollowerSunk(g_followers[i].source)) {
            const char* me = static_cast<const char*>(e);
            double d2 = 0;
            for (int k = 0; k < 3; ++k) {
                const double d = *reinterpret_cast<const double*>(me + 0xE8 + 8 * k) - *reinterpret_cast<const double*>(w + 0xE8 + 8 * k);
                d2 += d * d;
            }
            const std::uint64_t mm = static_cast<std::uint64_t>(std::sqrt(d2) * 1000.0);
            const bool partners = g_followers[i].partners;
            if (partners && live) g_partner_live.fetch_add(1, std::memory_order_relaxed);
            GapStat& g = g_worn_gap[t_forcing ? 0 : partners ? 2 : 1];
            g.n.fetch_add(1, std::memory_order_relaxed);
            g.sum_mm.fetch_add(mm, std::memory_order_relaxed);
            for (std::uint64_t m = g.max_mm.load(); mm > m && !g.max_mm.compare_exchange_weak(m, mm);) {}
        }
        if (live) PlaceFollower(e, g_followers[i].source);
        g_pose_follower_hits[i].fetch_add(1, std::memory_order_relaxed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_pose_off.store(true);
    }
}

// The skeleton's parents: [slot+0x20] +0x38, 0x20 bytes a joint, i16 at +0x1C. Job threads: plain reads.
bool ReadParents(const void* slot, std::int16_t (&out)[kLegJoints]) {
    const char* skel = *reinterpret_cast<char* const*>(static_cast<const char*>(slot) + 0x20);
    const char* joints = skel ? *reinterpret_cast<char* const*>(skel + 0x38) : nullptr;
    if (!joints) return false;
    for (int k = 0; k < kLegJoints; ++k) out[k] = *reinterpret_cast<const std::int16_t*>(joints + k * 0x20 + 0x1C);
    return true;
}

// The skeleton's rest pose: [slot+0x20] +0x20 i32 joints, +0x28 their 0x30-byte transforms (Stranded Together 2). Null: not a person's.
const float* RestPose(const void* slot) {
    const char* skel = *reinterpret_cast<char* const*>(static_cast<const char*>(slot) + 0x20);
    if (!skel || *reinterpret_cast<const std::int32_t*>(skel + 0x20) != kLegJoints) return nullptr;
    const auto* rest = *reinterpret_cast<const float* const*>(skel + 0x28);
    return rest && rest[12 + 6] > 0.5f && rest[12 + 6] < 1.5f ? rest : nullptr;
}

// A passenger's hands (resthands.hpp), before a worn character copies the pose. Job threads.
std::atomic<char*> g_rest_model{nullptr};
std::atomic<float> g_rest_weight{0};
void RestTheHands(void* slot) {
    char* model = g_rest_model.load(std::memory_order_acquire);
    if (!model || (slot != model + 0xD0 && slot != model + 0x180)) return;
    __try {
        const char* skeleton = *reinterpret_cast<char* const*>(static_cast<char*>(slot) + 0x20);
        char* begin = *reinterpret_cast<char**>(static_cast<char*>(slot) + 0x30);
        char* end = *reinterpret_cast<char**>(static_cast<char*>(slot) + 0x38);
        const auto* rest = reinterpret_cast<const resthands::Joint*>(RestPose(slot));
        if (!begin || !rest || end - begin != resthands::kJoints * 0x30 || *reinterpret_cast<const std::uint32_t*>(skeleton + 0x80) != resthands::kHumanLayout) return;
        resthands::Apply(reinterpret_cast<resthands::Joint*>(begin), rest, g_rest_weight.load(std::memory_order_relaxed));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_rest_model.store(nullptr);
    }
}

void __fastcall PoseToSlotDetour(void* pose, void* slot) {
    g_pose_to_slot(pose, slot);
    if (g_pose_off.load(std::memory_order_relaxed)) return;
    RestTheHands(slot);
    for (int i = 0; i < kPoseFollowers; ++i) {
        char* model = static_cast<char*>(g_fit_models[i].load(std::memory_order_acquire));
        if (!model || (slot != model + 0xD0 && slot != model + 0x180)) continue;
        __try {
            Follower& f = g_followers[i];
            char* begin = *reinterpret_cast<char**>(static_cast<char*>(slot) + 0x30);
            char* end = *reinterpret_cast<char**>(static_cast<char*>(slot) + 0x38);
            if (!begin || f.joints < 2 || end - begin != std::ptrdiff_t(f.joints) * 0x30) return;
            const auto* own = reinterpret_cast<const float*>(f.rest);
            auto* joints = reinterpret_cast<float*>(begin);
            float hips = HipScale(own, joints, f.joints);
            f.hips.store(hips, std::memory_order_relaxed);
            // A pose already put on its bones (the hook can run twice on one) reads 1: kept from the first.
            std::int16_t parents[kLegJoints];
            if (f.joints == kLegJoints && ReadParents(slot, parents))
                if (const float body = WidthScale(own, joints, parents, f.joints); std::fabs(body - 1.f) > 0.002f)
                    f.body.store(body, std::memory_order_relaxed);
            if (f.joints == kLegJoints && ReadParents(slot, parents)) {
                const Fitted did = FitLimbs(joints, own, RestPose(slot), parents, f.joints);
                if (did.done) hips = 1;  // placed already
                if (did.apart > 0)
                    std::memcpy(f.parents, parents, sizeof(parents)), f.hands[1].store(did.gap), f.hands[0].store(did.apart);
                if (did.feet > f.moved[0].load(std::memory_order_relaxed)) f.moved[0].store(did.feet, std::memory_order_relaxed);
                if (did.hands > f.moved[1].load(std::memory_order_relaxed)) f.moved[1].store(did.hands, std::memory_order_relaxed);
            }
            FitToBones(joints, own, f.joints, hips);
            // Going under the ground: what the player carries sinks with the character (the body stays, so nobody falls).
            const float down = static_cast<float>((std::min)(FollowerSunk(f.source), 2.0));
            float* const low = down > 0 ? Lower(joints, own, 0) : nullptr;
            if (low && *low != f.lowered_to.load(std::memory_order_relaxed)) f.lowered_to.store(*Lower(joints, own, down));
            f.lowered.store(low ? down : 0);
            f.fitted.fetch_add(1, std::memory_order_relaxed);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_pose_off.store(true);
        }
        return;
    }
}

// Every new streaming key the game asks for, with its path, logged once (log only). Keys whose path is empty are
// objects inside a file; the ones with a path are files (the roots a load can ask for).
using StreamEntryFn = void*(__fastcall*)(void*, void*, const void*, const void*);
StreamEntryFn g_stream_entry = nullptr;
std::mutex g_stream_mu;
std::unordered_set<std::string> g_stream_seen;
std::atomic<unsigned> g_stream_logged{0};
struct StreamKey {
    ULONGLONG ms;
    unsigned char key[16];
};
StreamKey g_stream_recent[1024];  // the newest keys first seen, under g_stream_mu
unsigned g_stream_recent_n = 0;

// The stream watch (log only): keys of the cast list. Each bind of one is logged with its caller stack; its entry is
// polled until it gets its object; completed requests are kept in a ring to show what finished just before.
struct WatchedEntry {
    unsigned char key[16];
    void* entry;
    ULONGLONG ms;
    bool filled;
};
std::vector<std::string> g_watch_keys;      // under g_stream_mu
std::vector<WatchedEntry> g_watch_entries;  // under g_stream_mu
std::map<std::string, unsigned> g_watch_logged;  // under g_stream_mu: bind lines logged per key
struct DoneRequest {
    ULONGLONG ms;
    unsigned char key[16];
    void* object;
};
DoneRequest g_done[512];  // under g_stream_mu
unsigned g_done_n = 0;
using RequestDoneFn = void(__fastcall*)(void*, void*);
RequestDoneFn g_request_done = nullptr;

std::string KeyHex(const unsigned char* k) {
    char b[33];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", k[i]);
    return b;
}

void __fastcall RequestDoneDetour(void* mgr, void* node) {
    g_request_done(mgr, node);
    void* entry = nullptr;
    unsigned char k[16] = {};
    if (!node || !ReadMemory(node, &entry, sizeof(entry)) || !entry || !ReadMemory(static_cast<char*>(entry) + 0x10, k, 16))
        return;
    void* object = nullptr;
    ReadMemory(static_cast<char*>(entry) + 0x20, &object, sizeof(object));
    castload::ObserveStream(k, node, true);
    nativecast::Observe(object, k);
    std::lock_guard<std::mutex> lock(g_stream_mu);
    DoneRequest& d = g_done[g_done_n++ % 512];
    d.ms = GetTickCount64(), d.object = object;
    std::memcpy(d.key, k, 16);
}

void WatchStreamKeys(const unsigned char (*keys)[16], int n) {
    std::lock_guard<std::mutex> lock(g_stream_mu);
    for (int i = 0; i < n; ++i) {
        std::string k(reinterpret_cast<const char*>(keys[i]), 16);
        if (std::find(g_watch_keys.begin(), g_watch_keys.end(), k) == g_watch_keys.end()) g_watch_keys.push_back(k);
    }
}

void PollStreamWatch() {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(g_stream_mu);
        const ULONGLONG now = GetTickCount64();
        for (WatchedEntry& w : g_watch_entries) {
            if (w.filled || now - w.ms > 60000) continue;
            void* object = nullptr;
            std::int32_t count = 0;
            if (!ReadMemory(static_cast<char*>(w.entry) + 0x20, &object, sizeof(object)) || !object) continue;
            ReadMemory(static_cast<char*>(w.entry) + 0x28, &count, sizeof(count));
            w.filled = true;
            char b[300];
            std::snprintf(b, sizeof(b), "[stream] watch %s: entry %p got its object %p %s, %llu ms after the bind, count %d; "
                          "requests done in the 3 s before:", KeyHex(w.key).c_str(), w.entry, object, ClassName(object),
                          now - w.ms, count);
            lines.emplace_back(b);
            const unsigned have = g_done_n < 512 ? g_done_n : 512;
            std::vector<std::pair<const DoneRequest*, int>> seen;  // one line per key, newest time, times done
            for (unsigned i = have; i-- > 0;) {
                const DoneRequest& d = g_done[(g_done_n - have + i) % 512];
                if (now - d.ms > 3000) continue;
                auto it = std::find_if(seen.begin(), seen.end(),
                                       [&](const auto& e) { return std::memcmp(e.first->key, d.key, 16) == 0; });
                if (it != seen.end()) ++it->second;
                else seen.emplace_back(&d, 1);
            }
            for (const auto& [d, times] : seen) {
                std::snprintf(b, sizeof(b), "[stream]   done %llu ms before: %s (%dx), object %p %s", now - d->ms,
                              KeyHex(d->key).c_str(), times, d->object, d->object ? ClassName(d->object) : "-");
                lines.emplace_back(b);
            }
        }
    }
    for (const std::string& l : lines) LOG("%s", l.c_str());
}

// Lou research (docs/re/test-2026-12-19.md): the BB pod with its strap (DSDakkoHimoController) and Lou
// (DSElevenMonthBBController), made when a player first takes Lou; their binds log the requester's stack.
constexpr unsigned char kLouKeys[2][16] = {
    {0x5C, 0xEC, 0xEC, 0x24, 0xA6, 0x2E, 0x4C, 0x5E, 0x96, 0x62, 0xCA, 0xF4, 0x35, 0x5B, 0x7B, 0x0D},
    {0x1F, 0x98, 0xC3, 0x1A, 0x3E, 0xF4, 0x4D, 0x15, 0x92, 0x56, 0xE9, 0x41, 0xE8, 0x77, 0x7F, 0x81}};

void* __fastcall StreamEntryDetour(void* mgr, void* ref, const void* path, const void* key) {
    static const bool s_lou_watched = (WatchStreamKeys(kLouKeys, 2), true);
    (void)s_lou_watched;
    void* r = g_stream_entry(mgr, ref, path, key);
    unsigned char k[16] = {};
    if (!key || !ReadMemory(key, k, 16)) return r;
    castload::ObserveStream(k, ref, false);
    bool watched = false;
    {   // per key: the first 4 binds, then only binds that find the entry empty (up to 40); a busy key (a bandit
        // re-bound hundreds of times) no longer uses up the lines of the others (test 2026-12-13 02:21)
        std::lock_guard<std::mutex> lock(g_stream_mu);
        const std::string ks(reinterpret_cast<char*>(k), 16);
        if (std::find(g_watch_keys.begin(), g_watch_keys.end(), ks) != g_watch_keys.end()) {
            void* node = nullptr;
            void* entry = nullptr;
            void* object = nullptr;
            ReadMemory(ref, &node, sizeof(node));
            if (node && ReadMemory(node, &entry, sizeof(entry)) && entry)
                ReadMemory(static_cast<char*>(entry) + 0x20, &object, sizeof(object));
            unsigned& n = g_watch_logged[ks];
            watched = n < 4 || (!object && n < 40);
            if (watched) ++n;
        }
    }
    if (watched) {
        void* node = nullptr;
        void* entry = nullptr;
        void* object = nullptr;
        std::int32_t count = 0;
        std::uint32_t u = 0;
        ReadMemory(ref, &node, sizeof(node));
        ReadMemory(node, &entry, sizeof(entry));
        if (entry) {
            ReadMemory(static_cast<char*>(entry) + 0x20, &object, sizeof(object));
            ReadMemory(static_cast<char*>(entry) + 0x28, &count, sizeof(count));
        }
        if (path) ReadMemory(static_cast<const char*>(path) + 8, &u, sizeof(u));
        void* frames[14] = {};
        const USHORT nf = RtlCaptureStackBackTrace(1, 14, frames, nullptr);
        std::string stack;
        const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
        for (USHORT i = 0; i < nf; ++i) {
            char b[32];
            const auto a = reinterpret_cast<std::uintptr_t>(frames[i]);
            if (a >= base && a < base + 0xC000000) std::snprintf(b, sizeof(b), " 0x%llX", static_cast<unsigned long long>(a - base));
            else std::snprintf(b, sizeof(b), " %p", frames[i]);
            stack += b;
        }
        LOG("[stream] watch %s bound: u32 %08X, entry %p, object %p %s, count %d, thread %lu; stack%s", KeyHex(k).c_str(),
            u, entry, object, object ? ClassName(object) : "-", count, GetCurrentThreadId(), stack.c_str());
        if (entry && !object) {
            std::lock_guard<std::mutex> lock(g_stream_mu);
            if (std::none_of(g_watch_entries.begin(), g_watch_entries.end(),
                             [&](const WatchedEntry& w) { return w.entry == entry && !w.filled; })) {
                WatchedEntry w{};
                std::memcpy(w.key, k, 16), w.entry = entry, w.ms = GetTickCount64();
                g_watch_entries.push_back(w);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_stream_mu);
        if (g_stream_seen.size() >= 200000 || !g_stream_seen.emplace(reinterpret_cast<char*>(k), 16).second) return r;
        StreamKey& s = g_stream_recent[g_stream_recent_n++ % 1024];
        s.ms = GetTickCount64();
        std::memcpy(s.key, k, 16);
    }
    char text[200] = "";
    const char* chars = nullptr;
    if (path && ReadMemory(path, &chars, sizeof(chars)) && chars && ReadMemory(chars, text, sizeof(text) - 1)) {
        text[sizeof(text) - 1] = 0;
        for (char* c = text; *c; ++c)
            if (*c < 0x20 || *c > 0x7E) { *c = 0; break; }
    }
    if (g_stream_logged.fetch_add(1) >= 60000) return r;
    LOG("[stream] key %02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X path \"%s\"", k[0], k[1], k[2],
        k[3], k[4], k[5], k[6], k[7], k[8], k[9], k[10], k[11], k[12], k[13], k[14], k[15], text);
    return r;
}

int RecentStreamKeys(ULONGLONG since_ms, unsigned char (*out)[16], int max) {
    std::lock_guard<std::mutex> lock(g_stream_mu);
    int n = 0;
    const unsigned have = g_stream_recent_n < 1024 ? g_stream_recent_n : 1024;
    for (unsigned i = 0; i < have && n < max; ++i) {
        const StreamKey& s = g_stream_recent[(g_stream_recent_n - have + i) % 1024];
        if (s.ms >= since_ms) std::memcpy(out[n++], s.key, 16);
    }
    return n;
}

bool InstallPoseFollow() {
    g_pose_copy = reinterpret_cast<PoseCopyFn>(g_addr.pose_copy_from_source);
    return g_addr.ext_anim_get_pose && g_addr.pose_copy_from_source &&
           hooks::Create("ext_anim_get_pose", g_addr.ext_anim_get_pose, &ExtPoseDetour, &g_ext_pose);
}

// The BB pod part's message handler reads the entity behind the player's own pod link (object +0x48) without a check:
// null while the player has none (the private room, or just after a copy went), it crashed a guest twice at 0xF031AA
// (12:50:16 and 23:51:54, 2026-12-19). Nothing to copy then, so it is skipped.
using PodVisibilityFn = void(__fastcall*)(char*, void*);
PodVisibilityFn g_pod_visibility = nullptr;
void __fastcall PodVisibilityDetour(char* component, void* message) {
    void* object = nullptr;
    void* link = nullptr;
    if (component && component[0x50] && ReadPointer(g_addr.dollman_link_global, &object) && object &&
        ReadPointer(static_cast<char*>(object) + 0x48, &link) && !link) {
        static std::atomic<bool> s_logged{false};
        if (!s_logged.exchange(true)) LOG("[game] a BB pod part updated while you have no pod: skipped (it crashed here)");
        return;
    }
    g_pod_visibility(component, message);
}

// Lou's strap keeps the first player of the game's list (+0x60), who is you for a partner's strap too, and asks that player as it goes.
// A load removes you first, then the partner's body: the host crashed at 0xF32749 (public #66, 2026-12-29 04:50:16). Nothing is
// left to sign off from then.
using StrapRemovalFn = void(__fastcall*)(char*, void*);
StrapRemovalFn g_strap_removal = nullptr;
void __fastcall StrapRemovalDetour(char* component, void* message) {
    void* player = nullptr;
    if (!ReadPointer(component + 0x60, &player) || !IsA(player, ".?AVDSPlayerEntity@@")) {
        static std::atomic<int> s_logged{0};
        if (s_logged.fetch_add(1) < 20) LOG("[game] a strap goes after its player %p: left alone (it crashed here)", player);
        return;
    }
    g_strap_removal(component, message);
}

// Lou beside that strap (DSElevenMonthBBControllerComponent) keeps the same player at +0x470 and asks them in the same way as she goes.
// GuardRemoval skips this for a body we remove ourselves; a load removes the body without us.
// The player-state global +0x226538 points into your Lou (+0x770, set at 0xF32551) and the game writes through it: if she is the one that
// goes, it is cleared as the game does (0xF32369). A partner's never is there (kPlayerSlots).
StrapRemovalFn g_lou_removal = nullptr;
void __fastcall LouRemovalDetour(char* component, void* message) {
    void* player = nullptr;
    if (!ReadPointer(component + 0x470, &player) || !IsA(player, ".?AVDSPlayerEntity@@")) {
        char* global = nullptr;
        void* shown = nullptr;
        const bool yours = g_addr.player_life_global && ReadPointer(g_addr.player_life_global, reinterpret_cast<void**>(&global)) && global &&
                           ReadPointer(global + 0x226538, &shown) && shown == component + 0x770;
        if (yours) *reinterpret_cast<void**>(global + 0x226538) = nullptr;
        static std::atomic<int> s_logged{0};
        if (s_logged.fetch_add(1) < 20) LOG("[game] Lou goes after her player %p: left alone (%s)", player, yours ? "your own" : "a partner's");
        return;
    }
    g_lou_removal(component, message);
}

// The map's board (0x14E3B20, a job) calls a method of every entry's object: entries at [+0x30], count +0x3C, 0xA0
// bytes each, the object at entry +0x10 (null is skipped by the game itself). An object already destroyed still has
// its memory, with the base class's vtable (no such method) or none: DS2.exe+0x14E3BDA crashed a guest at 00:25:38 and
// 01:20:12 (2026-12-20) as the map closed, and guest 2 the day before. Such an entry's object is cleared first.
using MapBoardFn = std::uint64_t(__fastcall*)(char*, void*, void*, void*);
MapBoardFn g_map_board = nullptr;
std::uint64_t __fastcall MapBoardDetour(char* board, void* b, void* c, void* d) {
    void* entries = nullptr;
    std::int32_t count = 0;
    if (board && ReadPointer(board + 0x30, &entries) && entries && ReadMemory(board + 0x3C, &count, sizeof(count)))
        for (std::int32_t i = 0; i < count && i < 100000; ++i) {
            char* at = static_cast<char*>(entries) + std::size_t(i) * 0xA0 + 0x10;
            void *object = nullptr, *vtable = nullptr, *first = nullptr;
            if (!ReadPointer(at, &object)) break;
            if (!object || (ReadPointer(object, &vtable) && vtable && ReadPointer(vtable, &first) && first &&
                            !IsClass(object, "RTTIObject")))
                continue;
            *reinterpret_cast<void**>(at) = nullptr;
            static std::atomic<int> s_logged{0};
            if (s_logged.fetch_add(1) < 20) LOG("[game] the map held a destroyed object (entry %d of %d): skipped (it crashed here)", i, count);
        }
    return g_map_board(board, b, c, d);
}

// The preview update reads the object at +0x60 at two sites. Let DS2
// retry a missing ladder preview next frame without changing the component.
using PreviewUpdateFn = void(__fastcall*)(char*);
PreviewUpdateFn g_preview_update = nullptr;
void __fastcall PreviewUpdateDetour(char* component) {
    void* data = nullptr;
    const bool read = component && ReadPointer(component + 0x60, &data);
    if (DeferLadderPreview(read, data, read && !data ? ClassName(component) : "")) {
        static std::atomic<unsigned> skipped{0};
        if (skipped.fetch_add(1, std::memory_order_relaxed) < 5)
            LOG("[construct] ladder preview deferred: missing +0x60 object on %p", static_cast<void*>(component));
        return;
    }
    g_preview_update(component);
}

// A vehicle's wheels ask the body they touch for its place, also in the moment it has left the physics world (docs/re/st2-0.4.0-compare.md,
// 0x2481B0E): a partner's body removed beside a wheel. Any place will do then, the wheel looks for its ground right after.
// After Stranded Together 2 v0.4.0 (GPL-3.0), players_bodies.cpp.
using MoverMatrixFn = float*(__fastcall*)(char* mover, float* out);
MoverMatrixFn g_mover_matrix = nullptr;
float* __fastcall MoverMatrixDetour(char* mover, float* out) {
    if (*reinterpret_cast<void**>(mover + 0xD8)) return g_mover_matrix(mover, out);
    for (int i = 0; i < 16; ++i) out[i] = i % 5 ? 0.0f : 1.0f;
    static std::atomic<int> s_logged{0};
    if (s_logged.fetch_add(1) < 5) LOG("[game] a wheel asked a body that is gone for its place: answered (it crashed here)");
    return out;
}

bool InstallResourceWatch() {
    // Each of these keeps the partner's body from changing the local player's state; without one, no body is made.
    return g_addr.entity_set_resource && g_addr.entity_build_components && g_addr.player_backpack_set &&
           InstallBaggageGuard() && g_addr.query_triggers_at &&
           hooks::Create("query_triggers_at", g_addr.query_triggers_at, &QueryTriggersDetour, &g_query_triggers) &&
           hooks::Create("player_backpack_set", g_addr.player_backpack_set, &BackpackSetDetour, &g_backpack_set) &&
           hooks::Create("entity_set_resource", g_addr.entity_set_resource, &SetResourceDetour, &g_set_resource) &&
           hooks::Create("entity_build_components", g_addr.entity_build_components, &BuildComponentsDetour,
                         &g_build_components) &&
           (!g_addr.pod_visibility || !g_addr.dollman_link_global ||  // optional: the crash guard
            hooks::Create("pod_visibility", g_addr.pod_visibility, &PodVisibilityDetour, &g_pod_visibility) || true) &&
           (!g_addr.strap_removal ||  // optional: the crash guard
            hooks::Create("strap_removal", g_addr.strap_removal, &StrapRemovalDetour, &g_strap_removal) || true) &&
           (!g_addr.lou_removal ||  // optional: the crash guard
            hooks::Create("lou_removal", g_addr.lou_removal, &LouRemovalDetour, &g_lou_removal) || true) &&
           (!g_addr.placement_preview_update ||
            hooks::Create("placement_preview_update", g_addr.placement_preview_update, &PreviewUpdateDetour, &g_preview_update) || true) &&
           (!g_addr.map_board_update ||  // optional: the crash guard
            hooks::Create("map_board_update", g_addr.map_board_update, &MapBoardDetour, &g_map_board) || true) &&
           (!g_addr.mover_matrix || hooks::Create("mover_matrix", reinterpret_cast<MoverMatrixFn>(g_addr.mover_matrix), &MoverMatrixDetour, &g_mover_matrix) || true) &&
           (InstallSoundFix(), true) &&  // optional: without it the bodies' sounds stay the player's
           (InstallPoseFollow() || (LOG("[cast] pose follow not installed (address missing)"), true)) &&
           (!g_addr.pose_to_slot ||  // optional: without it the gear of who wears a character stays where Sam's bones are
            hooks::Create("pose_to_slot", g_addr.pose_to_slot, &PoseToSlotDetour, &g_pose_to_slot) || true) &&
           (!g_addr.streaming_entry_get ||  // optional: log only
            hooks::Create("streaming_entry_get", g_addr.streaming_entry_get, &StreamEntryDetour, &g_stream_entry) ||
            true) &&
           (!g_addr.streaming_request_done ||  // optional: log only
            hooks::Create("streaming_request_done", g_addr.streaming_request_done, &RequestDoneDetour, &g_request_done) ||
            true) &&
           (!g_addr.entity_set_visible ||  // optional too: the visibility watch only logs
            hooks::Create("entity_set_visible", g_addr.entity_set_visible, &SetVisibleDetour, &g_set_visible) || true);
}

void WatchVisibility(void* owner) { g_visible_owner.store(owner); }

bool IsKindOf(const void* object, const char* decorated) { return IsA(object, decorated); }

int RecentHumans(void** out, int max) {
    const unsigned next = g_humans_next.load();
    int n = 0;
    for (unsigned i = 0; i < kHumanRing && i < next && n < max; ++i) {
        void* e = g_humans[(next - 1 - i) % kHumanRing].load();
        bool dup = false;
        for (int k = 0; k < n; ++k) dup |= out[k] == e;
        if (e && !dup) out[n++] = e;
    }
    return n;
}

// Pose slots at +0xD0 and +0x180 (0xB0 each); 0x289880 flips [+0x230] to the one it writes and sets its +0x28 to 1, then 2
// (local pose copied), 3 (world joints worked out: finished).
const char* FinishedPose(void* model) {
    std::int32_t cur = 0, state = 0;
    if (!model || !ReadMemory(static_cast<char*>(model) + 0x230, &cur, sizeof(cur)) || (cur != 0 && cur != 1)) return nullptr;
    const char* slot = static_cast<char*>(model) + 0xD0 + cur * 0xB0;
    if (ReadMemory(slot + 0x28, &state, sizeof(state)) && state == 3) return slot;
    return static_cast<char*>(model) + 0xD0 + (cur ^ 1) * 0xB0;
}

// A SkinnedModel's last finished local pose; local joints: std::vector at slot+0x30 / +0x38,
// 0x30 bytes each (rotation, translation, scale). Returns the joints copied (0 if none).
int ReadModelJoints(void* model, char* out, int most = kPoseJoints) {
    const char* slot = FinishedPose(model);
    if (!slot) return 0;
    const char* begin = nullptr;
    const char* end = nullptr;
    if (!ReadMemory(slot + 0x30, &begin, sizeof(begin)) || !ReadMemory(slot + 0x38, &end, sizeof(end)) || !begin ||
        end <= begin || (end - begin) % 0x30 != 0)
        return 0;
    const int n = static_cast<int>((end - begin) / 0x30);
    return n <= most && ReadMemory(begin, out, std::size_t(n) * 0x30) ? n : 0;
}

int ReadEntityJoints(void* entity, char* out) {
    void* model = nullptr;
    if (!entity || !ReadMemory(static_cast<char*>(entity) + 0xC8, &model, sizeof(model)) || !model ||
        !IsClass(model, "SkinnedModel"))
        return 0;
    return ReadModelJoints(model, out);
}

void PointAt(PoseSource& src, char* jb, int joints) {
    std::memset(src.raw, 0, sizeof(src.raw));
    char* je = jb + std::size_t(joints) * 0x30;
    std::memcpy(src.raw + 0x30, &jb, 8);
    std::memcpy(src.raw + 0x38, &je, 8);
    std::memcpy(src.raw + 0x40, &je, 8);  // capacity
}

// Follower f's pose from its player's joints: their rotations on its own bones, into jb, and src over it.
void ComposePose(const Follower& f, const char* from, float hips, char* jb, PoseSource& src) {
    for (int k = 0; k < f.joints; ++k) {
        char* d = jb + k * 0x30;
        const char* you = from + k * 0x30;
        if (k < 2) {
            std::memcpy(d, you, 0x30);  // the root and the hips: your height and sway too, for its own legs
            if (k == 1)
                for (int t = 4; t < 7; ++t) reinterpret_cast<float*>(d)[t] *= hips;
        } else {
            std::memcpy(d, you, 0x10);                         // your rotation
            const bool grip = IsGrip(reinterpret_cast<const float*>(f.rest + k * 0x30));
            std::memcpy(d + 0x10, (grip ? you : f.rest + k * 0x30) + 0x10, 0x20);  // its own translation and scale
        }
    }
    if (f.entity && f.entity == g_headless.load(std::memory_order_acquire)) ShrinkHead(reinterpret_cast<float*>(jb), f.joints);
    // The character itself is placed lower (PlaceFollower), not posed so.
    if (const float down = f.lowered.load()) Lower(reinterpret_cast<float*>(jb), reinterpret_cast<const float*>(f.rest), -down);
    PointAt(src, jb, f.joints);
}

// A strap's: its wearer's 80 joints `from`, and the sling's from Sam's own strap, or at rest.
void ComposeStrap(const Follower& f, void* sams, const char* from, char* jb, PoseSource& src) {
    alignas(16) char own[kStrapJoints * 0x30];
    const bool sling = ReadModelJoints(sams, own, kStrapJoints) == kStrapJoints;
    StrapPose(reinterpret_cast<float*>(jb), reinterpret_cast<const float*>(from), sling ? reinterpret_cast<const float*>(own) : nullptr,
              reinterpret_cast<const float*>(f.rest));
    // Its wearer's pose is lowered while they go under the ground; it is placed lower itself.
    if (const double down = FollowerSunk(f.source); down > 0)
        Lower(reinterpret_cast<float*>(jb), reinterpret_cast<const float*>(f.rest), -static_cast<float>((std::min)(down, 2.0)));
    PointAt(src, jb, f.joints);
}

// Job threads: follower i's own update, after its player's.
bool TakeLivePose(int i) {
    const Follower& f = g_followers[i];
    if (void* on = g_strap_on[i].load(std::memory_order_acquire)) {
        if (f.joints != kStrapJoints || ReadModelJoints(on, g_live_yours[i]) != kPersonJoints) return false;
        ComposeStrap(f, g_strap_of[i].load(std::memory_order_acquire), g_live_yours[i], g_live_joints[i], g_live_sources[i]);
        return true;
    }
    if (!f.joints || ReadModelJoints(g_fit_models[i].load(std::memory_order_acquire), g_live_yours[i]) != f.joints) return false;
    const float hips = HipScale(reinterpret_cast<const float*>(f.rest), reinterpret_cast<const float*>(g_live_yours[i]), f.joints);
    ComposePose(f, g_live_yours[i], hips, g_live_joints[i], g_live_sources[i]);
    return true;
}

int CapturePoseSource(void* local_entity) {
    const int n = ReadEntityJoints(local_entity, g_your_joints);
    if (!n) return 0;
    // A fingerprint of your rotations (joints 2+), for the log: it must change as you move.
    float digest = 0;
    for (int k = 2; k < n; ++k) {
        const float* q = reinterpret_cast<const float*>(g_your_joints + k * 0x30);
        digest += q[0] * (k % 7 + 1) + q[1] * (k % 5 + 1) + q[2] * (k % 3 + 1);
    }
    g_pose_digest.store(digest);
    const int b = (g_pose_ready.load() + 1 + 3) % 3;  // the one after the published one (-1 -> 0)
    for (int i = 0; i < kPoseFollowers; ++i) {
        Follower& f = g_followers[i];
        alignas(16) static char theirs[kPoseJoints * 0x30];
        const char* from = g_your_joints;
        int have = n;
        if (f.source != local_entity) from = theirs, have = ReadEntityJoints(f.source, theirs);
        if (!f.entity || !f.joints || (f.strap ? f.joints != kStrapJoints || have != kPersonJoints : f.joints != have)) {
            g_follow_ready[i].store(false);
            continue;
        }
        if (f.strap) {
            ComposeStrap(f, g_strap_of[i].load(), from, g_follow_joints[i][b], g_follow_sources[i][b]);
            g_follow_ready[i].store(true, std::memory_order_release);
            continue;
        }
        // 1 when the player's pose already has its bones (PoseToSlotDetour).
        const float hips = HipScale(reinterpret_cast<const float*>(f.rest), reinterpret_cast<const float*>(from), have);
        if (!g_fit_models[i].load()) f.hips.store(hips);
        ComposePose(f, from, hips, g_follow_joints[i][b], g_follow_sources[i][b]);
        g_follow_ready[i].store(true, std::memory_order_release);
    }
    g_pose_ready.store(b, std::memory_order_release);
    return n;
}

void SetRestHands(void* entity, float weight) {
    void* model = nullptr;
    if (entity && weight > 0 && (!ReadPointer(static_cast<char*>(entity) + 0xC8, &model) || !IsClass(model, "SkinnedModel"))) model = nullptr;
    g_rest_weight.store(weight, std::memory_order_relaxed);
    g_rest_model.store(static_cast<char*>(model), std::memory_order_release);
}

void LogHands() {
    static ULONGLONG s_next = 0;
    static int s_lines = 0;
    const ULONGLONG now = GetTickCount64();
    if (now < s_next || s_lines >= 60) return;
    for (int i = 0; i < kPoseFollowers; ++i) {
        Follower& f = g_followers[i];
        const float d = f.hands[0].exchange(0), was = f.hands[1].load();
        if (d <= 0 || !f.entity || std::fabs(d - was) < 0.01f) continue;
        alignas(16) static char have[kPoseJoints * 0x30];  // the character's own finished pose
        if (ReadModelJoints(FindComponent(f.entity, "SkinnedModel"), have) != kLegJoints) continue;
        const auto* j = reinterpret_cast<const float*>(have);
        const float gap = WristGap(j, j, f.parents, kLegJoints);
        s_next = now + 3000, ++s_lines;
        LOG("[cast] hands together: %.0f cm apart on the player, %.0f on the character before, now %.0f", d * 100, was * 100, gap * 100);
    }
}

float PoseSourceDigest() { return g_pose_digest.load(); }

// Read the model's completed rotation data independently of the copy counter.
// Where the legs are drawn from: the slot's own worked-out joints (+0x40, 0x30 bytes each, 3 rows of 4, the place in the
// 4th column) and the skeleton's parents (+0x20 -> +0x38, 0x20 bytes each, i16 +0x1C). Hips 1, legs 63..66 and 68..71.
bool ReadLegs(void* model, float (&z)[9], std::int16_t (&parent)[9]) {
    constexpr int kLegs[9] = {1, 63, 64, 65, 66, 68, 69, 70, 71};
    std::int32_t cur = 0;
    if (!model || !ReadMemory(static_cast<char*>(model) + 0x230, &cur, sizeof(cur)) || (cur != 0 && cur != 1)) return false;
    const char* slot = static_cast<char*>(model) + 0xD0 + (cur ^ 1) * 0xB0;
    void *world = nullptr, *skel = nullptr, *joints = nullptr;
    if (!ReadPointer(slot + 0x40, &world) || !world || !ReadPointer(slot + 0x20, &skel) || !skel ||
        !ReadPointer(static_cast<char*>(skel) + 0x38, &joints) || !joints) return false;
    for (int i = 0; i < 9; ++i)
        if (!ReadMemory(static_cast<char*>(world) + kLegs[i] * 0x30 + 11 * 4, &z[i], 4) ||
            !ReadMemory(static_cast<char*>(joints) + kLegs[i] * 0x20 + 0x1C, &parent[i], 2)) return false;
    return true;
}

void LogLegs(const char* what, void* model) {
    float z[9];
    std::int16_t p[9];
    if (!ReadLegs(model, z, p)) return;
    LOG("[cast]   %s: heights of hips %.2f, leg A %.2f %.2f %.2f %.2f, leg B %.2f %.2f %.2f %.2f; parents %d, %d %d %d %d, %d %d %d %d",
        what, z[0], z[1], z[2], z[3], z[4], z[5], z[6], z[7], z[8], p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7], p[8]);
}

void LogFollowerPose(int index, bool worn) {
    if (index < 0 || index >= kPoseFollowers) return;
    Follower& f = g_followers[index];
    if (!f.entity || !f.joints) return;
    alignas(16) char data[kPoseJoints * 0x30];
    int n = ReadModelJoints(FindComponent(f.entity, "SkinnedModel"), data);
    float digest = 0;
    for (int k = 2; k < n; ++k) {
        float q[4];
        std::memcpy(q, data + k * 0x30, sizeof(q));
        digest += q[0] * (k % 7 + 1) + q[1] * (k % 5 + 1) + q[2] * (k % 3 + 1);
    }
    LOG("[cast] %s %p readback joints %d fingerprint %.4f, hip height x%.3f, slot hits %llu, your own poses put on its bones %llu",
        worn ? "worn" : "preview", f.entity, n, digest, f.hips.load(),
        static_cast<unsigned long long>(PoseFollowHits(index)), static_cast<unsigned long long>(f.fitted.load()));
    if (const float feet = f.moved[0].exchange(0), hands = f.moved[1].exchange(0); feet > 0 || hands > 0)
        LOG("[cast]   arms and legs fitted: a foot moved up to %.0f cm, a hand up to %.0f cm", feet * 100, hands * 100);
    void* source_model = nullptr;
    LogLegs("its legs", FindComponent(f.entity, "SkinnedModel"));
    if (f.source && ReadMemory(static_cast<char*>(f.source) + 0xC8, &source_model, sizeof(source_model))) LogLegs("its player's", source_model);
}

// Your gear on a smaller (or bigger) character (the owner, 2026-12-21: backpack, cargo, guns and knife float or sit off on
// the others). Each item hangs on a helper of your skeleton, placed for Sam's body; its AttachToHelperMover (+0xC0) adds a
// matrix of its own in the helper's frame (+0x60, 4x4, translation in floats 12..14; +0xA0 set while it is the identity;
// the update 0x2852C0 applies it). Each frame each item on you is pulled toward your nearest joint, across your body only
// (not up or down), by 1 - the character's BodyScale. Taken off: the matrix is the identity again.
struct Pulled {
    void* entity;
    float t[3];
    bool logged;
    std::array<std::uint8_t, 16> socket;  // the helper it hangs on (mover +0xD0)
    HeadAxis up, back;                    // the hat and glasses only
};
std::vector<Pulled> g_pulled;  // game thread
std::mutex g_tuning_lock;
GearTuning g_tuning;  // under g_tuning_lock
std::atomic<float> g_measured_pull{0};
void* PtrAt(void* at, std::size_t off) {
    void* v = nullptr;
    return at && ReadPointer(static_cast<char*>(at) + off, &v) ? v : nullptr;
}

// Which kGearGroups group a joint of your skeleton is in, by its name (JNT_<C|L|R>_B_...: the 25 body joints); -1: not a
// body joint. Read once per skeleton: [slot+0x20] (the skeleton) +0x38, 0x20 bytes a joint, the name's pointer at +0x10.
int GearGroupOf(const std::string& name) {
    if (name.find("_B_") == std::string::npos) return -1;
    std::string n = name;
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    for (const char* w : {"leg", "knee", "thigh", "foot", "toe", "ankle"})
        if (n.find(w) != std::string::npos) return 3;
    for (const char* w : {"shoulder", "arm", "elbow", "hand", "wrist", "finger", "clav"})
        if (n.find(w) != std::string::npos) return 1;
    for (const char* w : {"hip", "pelvis", "root"})
        if (n.find(w) != std::string::npos) return 2;
    return 0;
}

std::vector<std::pair<int, std::string>> JointGroups(const char* slot) {
    std::vector<std::pair<int, std::string>> out;
    void* skel = nullptr;
    void* joints = nullptr;
    if (!ReadPointer(slot + 0x20, &skel) || !skel || !ReadPointer(static_cast<char*>(skel) + 0x38, &joints) || !joints) return out;
    for (int k = 0; k < kLegJoints; ++k) {
        void* s = nullptr;
        char b[64] = {};
        std::string name;
        if (ReadPointer(static_cast<char*>(joints) + k * 0x20 + 0x10, &s) && s && ReadMemory(s, b, sizeof(b) - 1))
            for (int i = 0; i < 63 && b[i] >= 0x20 && b[i] < 0x7F; ++i) name += b[i];
        out.emplace_back(GearGroupOf(name), name);
    }
    return out;
}

bool ModelJointsWorld(void* entity, std::vector<std::array<double, 3>>* out, std::vector<std::pair<int, std::string>>* groups) {
    void* model = FindComponent(entity, "SkinnedModel");
    const char* slot = FinishedPose(model);
    if (!slot) return false;
    void* world = nullptr;
    WorldTransform p{};
    if (!ReadPointer(slot + 0x40, &world) || !world || !GetWorldTransform(entity, &p)) return false;
    static const void* s_model = nullptr;
    if (model != s_model || groups->size() != std::size_t(kLegJoints)) {
        *groups = JointGroups(slot);
        s_model = model;
        std::string body;
        for (std::size_t k = 0; k < groups->size(); ++k)
            if ((*groups)[k].first >= 0) body += " " + std::to_string(k) + "=" + (*groups)[k].second.substr(4) + "/" + std::to_string((*groups)[k].first);
        LOG("[cast] gear: your body joints (index=name/group):%s", body.empty() ? " none read" : body.c_str());
    }
    out->clear();
    for (int k = 0; k < kPoseJoints && k < kLegJoints; ++k) {
        float m[12];
        if (!ReadMemory(static_cast<char*>(world) + k * 0x30, m, sizeof(m))) break;
        const float v[3] = {m[3], m[7], m[11]};
        std::array<double, 3> w{};
        for (int i = 0; i < 3; ++i) w[i] = p.pos[i] + p.rot[i] * v[0] + p.rot[3 + i] * v[1] + p.rot[6 + i] * v[2];
        out->push_back(w);
    }
    return !out->empty();
}

void SetGearTuning(const GearTuning& t) {
    std::lock_guard<std::mutex> l(g_tuning_lock);
    g_tuning = t;
}

GearTuning GetGearTuning() {
    std::lock_guard<std::mutex> l(g_tuning_lock);
    return g_tuning;
}

float MeasuredGearPull() { return g_measured_pull.load(); }

void PullWornGear(void* player) {
    float s = 1.f;
    bool wearing = false;
    for (Follower& f : g_followers)
        if (player && f.source == player && g_fit_models[&f - g_followers].load()) s = f.body.load(), wearing = true;
    g_measured_pull.store(wearing ? 1.f - s : 0.f);
    const GearTuning tune = GetGearTuning();
    // At once for a second after another character or a moved slider: the first poses give its width.
    void* model = nullptr;
    for (Follower& f : g_followers)
        if (player && f.source == player && g_fit_models[&f - g_followers].load()) model = f.entity;
    static void* s_model = nullptr;
    static GearTuning s_tune;
    static ULONGLONG s_last = 0, s_changed = 0;
    const ULONGLONG ms = GetTickCount64();
    if (model != s_model || std::memcmp(&tune, &s_tune, sizeof(tune)) != 0) s_model = model, s_tune = tune, s_changed = ms;
    const float dt = s_last ? std::min(static_cast<float>(ms - s_last) / 1000.f, 0.1f) : 0.f;
    s_last = ms;
    static std::vector<std::array<double, 3>> joints;
    static std::vector<std::pair<int, std::string>> groups;
    const bool on = wearing && ModelJointsWorld(player, &joints, &groups);
    WorldTransform me{};
    if (on) GetWorldTransform(player, &me);
    // Your items: your children, and the children of one of them that does not hang on a helper itself (a holder: cargo
    // on your arms and legs may be under one; one under an item on a helper moves with that item already).
    std::vector<void*> now;
    for (void* e = player ? PtrAt(player, 0x88) : nullptr; e && now.size() < 128; e = PtrAt(e, 0x90)) {
        now.push_back(e);
        void* mv = PtrAt(e, 0xC0);
        const char* mc = mv ? ClassName(mv) : nullptr;
        if (mc && std::strstr(mc, "AttachToHelperMover")) continue;
        for (void* c = PtrAt(e, 0x88); c && now.size() < 128; c = PtrAt(c, 0x90)) now.push_back(c);
    }
    // Given back what was pulled: taken off, or no longer on you.
    std::erase_if(g_pulled, [&](const Pulled& p) {
        if (on && std::find(now.begin(), now.end(), p.entity) != now.end()) return false;
        void* mover = PtrAt(p.entity, 0xC0);
        float m[16];
        if (std::find(now.begin(), now.end(), p.entity) != now.end() && mover && ReadMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m)) &&
            m[12] == p.t[0] && m[13] == p.t[1] && m[14] == p.t[2]) {
            m[12] = m[13] = m[14] = 0;
            WriteMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m));
            const std::uint8_t one = 1;
            WriteMemory(static_cast<char*>(mover) + 0xA0, &one, 1);
        }
        return true;
    });
    if (!on) return;
    const float* up = me.rot + 6;
    const float backward[3] = {-me.rot[3], -me.rot[4], -me.rot[5]};
    void* const on_head[2] = {EquipmentEntity(player, 11), EquipmentEntity(player, 12)};
    const bool named = std::any_of(groups.begin(), groups.end(), [](const auto& g) { return g.first >= 0; });
    for (void* e : now) {
        void* mover = PtrAt(e, 0xC0);
        const char* cls = mover ? ClassName(mover) : nullptr;
        if (!cls || !std::strstr(cls, "AttachToHelperMover")) continue;
        auto it = std::find_if(g_pulled.begin(), g_pulled.end(), [&](const Pulled& p) { return p.entity == e; });
        float m[16];
        if (!ReadMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m))) continue;
        const float* had = it != g_pulled.end() ? it->t : nullptr;
        const bool identity = m[0] == 1 && m[5] == 1 && m[10] == 1 && m[15] == 1 && m[1] == 0 && m[2] == 0 && m[4] == 0 &&
                              m[6] == 0 && m[8] == 0 && m[9] == 0 && m[3] == 0 && m[7] == 0 && m[11] == 0;
        const bool zero = m[12] == 0 && m[13] == 0 && m[14] == 0;
        // Only an item the game placed with no matrix of its own (it may put the identity back each frame, as for cargo:
        // pulled again); one the game gave another since is left alone.
        if (!identity || !(zero || (had && m[12] == had[0] && m[13] == had[1] && m[14] == had[2]))) {
            if (it != g_pulled.end()) g_pulled.erase(it);
            continue;
        }
        WorldTransform w{};
        if (!GetWorldTransform(e, &w)) continue;
        // The hat and the glasses stay on the head's own helper, moved only by your sliders.
        if (e == on_head[0] || e == on_head[1]) {
            const int k = e == on_head[0] ? 0 : 1;
            std::array<std::uint8_t, 16> socket{};
            ReadMemory(static_cast<char*>(mover) + 0xD0, socket.data(), socket.size());
            if (it == g_pulled.end()) it = g_pulled.insert(g_pulled.end(), Pulled{e, {}, false, socket, {}, {}});
            if (it->socket != socket) it->socket = socket, it->up = it->back = {};  // a hat turned round
            it->up.See(w.rot, up);
            it->back.See(w.rot, backward, it->up.axis);
            float t[3] = {};
            it->up.Move(t, tune.head_up[k]);
            it->back.Move(t, tune.head_back[k]);
            if (t[0] == m[12] && t[1] == m[13] && t[2] == m[14]) continue;
            std::memcpy(m + 12, t, sizeof(t));
            std::memcpy(it->t, t, sizeof(t));
            WriteMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m));
            const std::uint8_t same = t[0] == 0 && t[1] == 0 && t[2] == 0;
            WriteMemory(static_cast<char*>(mover) + 0xA0, &same, 1);
            continue;
        }
        double h[3];  // where its helper is: the item less what was added
        for (int i = 0; i < 3; ++i) h[i] = w.pos[i] - (had && !zero ? w.rot[i] * had[0] + w.rot[3 + i] * had[1] + w.rot[6 + i] * had[2] : 0.0);
        double best = 0.6 * 0.6, d[3] = {};
        int at = -1;
        for (std::size_t k = 0; k < joints.size(); ++k) {
            if (named && k < groups.size() && groups[k].first < 0) continue;  // a body joint only (not a twist or cloth joint)
            const double v[3] = {joints[k][0] - h[0], joints[k][1] - h[1], joints[k][2] - h[2]};
            const double q = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
            if (q < best) best = q, at = int(k), d[0] = v[0], d[1] = v[1], d[2] = v[2];
        }
        if (at < 0) continue;
        const int g = std::size_t(at) < groups.size() ? std::max(0, groups[at].first) : 0;
        // What is held is in the hand already, whatever the body's width.
        const bool held = std::strstr(ClassName(e), "DSWeaponEntity") && std::size_t(at) < groups.size() && groups[at].second.ends_with("_Hand");
        const double pull = held ? 0.0 : tune.pull[g] < 0 ? 1.0 - s : tune.pull[g];
        const double along = d[0] * up[0] + d[1] * up[1] + d[2] * up[2];
        // Back: your facing is the rotation's second column ([I] y forward, as the up is z).
        for (int i = 0; i < 3; ++i)
            d[i] = (d[i] - along * up[i]) * pull + up[i] * tune.up[g] - me.rot[3 + i] * tune.back[g];
        float t[3];  // into the item's frame (its rotation is the helper's)
        for (int c = 0; c < 3; ++c) t[c] = float(w.rot[c * 3] * d[0] + w.rot[c * 3 + 1] * d[1] + w.rot[c * 3 + 2] * d[2]);
        std::array<std::uint8_t, 16> socket{};
        ReadMemory(static_cast<char*>(mover) + 0xD0, socket.data(), socket.size());
        if (had) {
            const float step = PullStep(ms - s_changed < 1000 || socket != it->socket, dt);
            for (int i = 0; i < 3; ++i) t[i] = had[i] + (t[i] - had[i]) * step;
        }
        m[12] = t[0], m[13] = t[1], m[14] = t[2];
        WriteMemory(static_cast<char*>(mover) + 0x60, m, sizeof(m));
        const std::uint8_t not_identity = 0;
        WriteMemory(static_cast<char*>(mover) + 0xA0, &not_identity, 1);
        if (it == g_pulled.end()) it = g_pulled.insert(g_pulled.end(), Pulled{e, {}, false, {}, {}, {}});
        std::memcpy(it->t, t, sizeof(t));
        it->socket = socket;
        static int s_lines = 0;
        if (!it->logged && s_lines < 60) {
            ++s_lines, it->logged = true;
            LOG("[cast] gear on you pulled in: %s %p (%s), nearest joint %d %s (group %d) %.2f m away, by %.3f m (body x%.3f)",
                ClassName(e), e, PartSignature(e).c_str(), at, std::size_t(at) < groups.size() ? groups[at].second.c_str() : "?", g,
                std::sqrt(best), std::sqrt(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]), s);
        }
    }
}

void SinkFollower(void* source, double metres) {
    for (auto& s : g_sunk)
        if (s.source.load() == source) return s.metres.store(metres);
    for (auto& s : g_sunk)
        if (metres && !s.metres.load()) {
            s.source.store(source);
            return s.metres.store(metres);
        }
}

double FollowerSunk(void* source) {
    for (const auto& s : g_sunk)
        if (source && s.source.load(std::memory_order_relaxed) == source) return s.metres.load(std::memory_order_relaxed);
    return 0;
}

bool PlaceFollower(void* entity, void* source) {
    WorldTransform at{};
    if (!GetWorldTransform(source, &at)) return false;
    at.pos[2] -= FollowerSunk(source);
    return PlaceEntity(entity, at);
}

void SetPoseFollowers(const PoseFollow* list, int n) {
    for (int i = 0; i < kPoseFollowers; ++i) {
        void* e = i < n ? list[i].entity : nullptr;
        Follower& f = g_followers[i];
        f.source = e ? list[i].source : nullptr;
        if (e != f.entity) {  // a new one: not followed until its rest pose is read
            g_fit_models[i].store(nullptr);
            g_strap_on[i].store(nullptr);
            f.fitted.store(0);
            f.body.store(1.f);  // not the last character's: one of your size never gives a width of its own
            g_pose_followers[i].store(nullptr);
            g_follow_ready[i].store(false);
            g_follow_live[i].store(false);
            g_pose_follower_hits[i].store(0);
            f.entity = e;
            f.joints = 0;
        }
        if (e && !f.joints) {
            f.joints = ReadModelJoints(FindComponent(e, "SkinnedModel"), f.rest);
            if (f.joints) {
                // For finding why the game stops updating it (Stranded Together: DS1's EUpdateFrequency at
                // entity+0x204): its flags and the dwords at +0x1E0..+0x21F, with yours beside them.
                void* me = LocalPlayerEntity();
                std::uint64_t fl = 0, my_fl = 0;
                std::uint32_t d[16] = {}, my_d[16] = {};
                ReadMemory(static_cast<char*>(e) + 0x98, &fl, 8);
                ReadMemory(static_cast<char*>(e) + 0x1E0, d, sizeof(d));
                if (me) ReadMemory(static_cast<char*>(me) + 0x98, &my_fl, 8), ReadMemory(static_cast<char*>(me) + 0x1E0, my_d, sizeof(my_d));
                char a[200] = "", b2[200] = "";
                for (int k = 0; k < 16; ++k) {
                    std::snprintf(a + std::strlen(a), sizeof(a) - std::strlen(a), " %X", d[k]);
                    std::snprintf(b2 + std::strlen(b2), sizeof(b2) - std::strlen(b2), " %X", my_d[k]);
                }
                LOG("[cast] follower %p: its own rest pose read, %d joints; flags +0x98 %016llX (yours %016llX); +0x1E0:%s "
                    "(yours:%s)", e, f.joints, static_cast<unsigned long long>(fl), static_cast<unsigned long long>(my_fl), a, b2);
            }
        }
        if (e && f.joints) g_pose_followers[i].store(e);
        void* model = nullptr;
        if (e && f.joints && list[i].worn) ReadPointer(static_cast<char*>(f.source) + 0xC8, &model);
        g_fit_models[i].store(model, std::memory_order_release);
        f.partners = f.source != LocalPlayerEntity();
        f.strap = e ? list[i].strap : nullptr;
        void *on = nullptr, *sams = nullptr;
        if (f.strap && f.joints) ReadPointer(static_cast<char*>(f.source) + 0xC8, &on), ReadPointer(static_cast<char*>(f.strap) + 0xC8, &sams);
        g_strap_of[i].store(sams);
        g_strap_on[i].store(on, std::memory_order_release);
        g_follow_live[i].store(model || on, std::memory_order_release);
    }
}

std::uint64_t PoseFollowHits(int index) {
    return index >= 0 && index < kPoseFollowers ? g_pose_follower_hits[index].load() : 0;
}

using ModelUpdateFn = void(__fastcall*)(void* model, void* msg);

enum class ModelStep { busy, updated, fault };

ModelStep ForceModelUpdateUnguarded(void* entity, void* model, float dt) {
    alignas(16) char msg[0x40] = {};
    std::memcpy(msg + 0x1C, &dt, sizeof(dt));
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(entity) + 0x2A8);
    bool ok = true;
    if (!TryEnterCriticalSection(lock)) return ModelStep::busy;  // leave this frame to the engine
    __try {
        // Flag bit 25 of [e+0x98] first, as the player's update 0xDB9EB0 does before it updates its model (our bodies'
        // BodyEntityUpdate too): test 19:49, the followers' poses were right but froze on screen while we updated
        // them; [I] the flag is what makes the new pose reach the screen.
        _InterlockedOr64(reinterpret_cast<volatile long long*>(static_cast<char*>(entity) + 0x98), 0x2000000);
        t_forcing = true;
        reinterpret_cast<ModelUpdateFn>(g_addr.skinned_model_update)(model, msg);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    t_forcing = false;
    LeaveCriticalSection(lock);
    return ok ? ModelStep::updated : ModelStep::fault;
}

bool ForceModelUpdate(void* entity, float dt) {
    if (!entity || !g_addr.skinned_model_update || g_pose_off.load()) return false;
    void* model = FindComponent(entity, "SkinnedModel");
    if (!model) return false;
    const auto result = ForceModelUpdateUnguarded(entity, model, dt);
    if (result == ModelStep::busy) return false;
    if (result == ModelStep::fault) {
        g_pose_off.store(true);
        LOG("[cast] forcing the model update of %p faulted: pose follow turned off", entity);
        return false;
    }
    return true;
}

std::uint64_t TakePoseFollowCalls(bool* off) {
    if (off) *off = g_pose_off.load();
    return g_pose_follow_calls.exchange(0);
}

std::string TakeWornGaps() {
    char s[320];
    std::uint64_t n[3], sum[3], mx[3];
    for (int k = 0; k < 3; ++k)
        n[k] = g_worn_gap[k].n.exchange(0), sum[k] = g_worn_gap[k].sum_mm.exchange(0), mx[k] = g_worn_gap[k].max_mm.exchange(0);
    std::snprintf(s, sizeof(s), "ours %llu, mean %llu mm, max %llu mm; the game's %llu, mean %llu mm, max %llu mm; "
                  "partners' characters %llu, mean %llu mm, max %llu mm, %u with that frame's pose",
                  static_cast<unsigned long long>(n[0]), static_cast<unsigned long long>(n[0] ? sum[0] / n[0] : 0),
                  static_cast<unsigned long long>(mx[0]), static_cast<unsigned long long>(n[1]),
                  static_cast<unsigned long long>(n[1] ? sum[1] / n[1] : 0), static_cast<unsigned long long>(mx[1]),
                  static_cast<unsigned long long>(n[2]), static_cast<unsigned long long>(n[2] ? sum[2] / n[2] : 0),
                  static_cast<unsigned long long>(mx[2]), g_partner_live.exchange(0));
    return s;
}

int TakeNewNpcs(void** out, int max) {
    const unsigned next = g_npcs_next.load();
    unsigned from = g_npcs_taken.load();
    if (next - from > kNpcRing) from = next - kNpcRing;  // overrun: the oldest are lost
    int n = 0;
    for (; from != next && n < max; ++from) out[n++] = g_npcs[from % kNpcRing].load();
    g_npcs_taken.store(from);
    return n;
}

void* EntityFromId(std::uint64_t id) {
    if (!g_addr.entity_from_id) return nullptr;
    __try {
        return reinterpret_cast<void*(__fastcall*)(void*, const std::uint64_t*)>(g_addr.entity_from_id)(nullptr, &id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// The table EntityFromId reads (the same in both game versions): [global] +0x5570 i32 groups, 0xE8 bytes each, of which +0x21B8 i32 slots and
// +0x21C0 their entities (null: free).
void* FindEntityOfClass(const char* decorated) {
    std::int32_t rel = 0, groups = 0;
    const char* code = static_cast<const char*>(g_addr.entity_from_id);
    void* table = nullptr;
    if (!code || !ReadMemory(code + 3, &rel, sizeof(rel)) || !ReadPointer(code + 7 + rel, &table) || !table) return nullptr;
    const char* at = static_cast<const char*>(table);
    if (!ReadMemory(at + 0x5570, &groups, sizeof(groups))) return nullptr;
    for (std::int32_t g = 0; g < groups && g < 0x39; ++g) {
        std::int32_t slots = 0;
        void* list = nullptr;
        if (!ReadMemory(at + g * 0xE8 + 0x21B8, &slots, sizeof(slots)) || !ReadPointer(at + g * 0xE8 + 0x21C0, &list) || !list) continue;
        for (std::int32_t i = 0; i < slots && i < 0x8000; ++i) {
            void* e = nullptr;
            if (!ReadPointer(static_cast<char*>(list) + i * 8, &e)) break;
            if (e && IsA(e, decorated)) return e;
        }
    }
    return nullptr;
}

// The same table: a group is the kind in an id's top byte, and starts (+0x20E0) with a counter. A new entity gets its value and adds one
// (0x171B30). The save keeps the counters (written at 0x714C70, read at 0x716070). docs/re/vehicles.md, "One owner for each truck".
bool NextVehicleNumbers(std::array<std::uint64_t, 4>* out) {
    std::int32_t rel = 0;
    const char* code = static_cast<const char*>(g_addr.entity_from_id);
    void* table = nullptr;
    if (!code || !ReadMemory(code + 3, &rel, sizeof(rel)) || !ReadPointer(code + 7 + rel, &table) || !table) return false;
    for (std::size_t k = 0; k < out->size(); ++k)
        if (!ReadMemory(static_cast<const char*>(table) + 0x20E0 + (0x0D + k) * 0xE8, &(*out)[k], 8)) return false;
    return true;
}

void* PlayerResource() {
    void* r = g_player_resource.load();
    return r && IsA(r, kPlayerResource) ? r : nullptr;
}

void* PlayerResourceFrom(void* player) {
    if (void* r = PlayerResource()) return r;
    void* node = nullptr;
    void* entry = nullptr;
    void* r = nullptr;
    if (!player || !IsA(player, kPlayerEntityClass) || !ReadPointer(static_cast<char*>(player) + 0x68, &node) || !node ||
        !ReadPointer(node, &entry) || !entry || !ReadPointer(static_cast<char*>(entry) + 0x20, &r) || !r || !IsA(r, kPlayerResource) ||
        !AddRef(r))
        return nullptr;
    g_player_resource.store(r);
    LOG("[game] the player's resource taken from your entity: %p (missed at load)", r);
    return r;
}

void LogResourceRef(const void* entity) {
    if (!entity) return;
    __try {
        LogResourceRefUnguarded(static_cast<const char*>(entity));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LOG("[game] could not read the player's resource ref");
    }
}

void* CreatePartnerPlayer() {
    if (g_faulted || !g_addr.rtti_alloc || !g_addr.player_game_ctor || !g_addr.player_set_entity) return nullptr;
    char* local = static_cast<char*>(LocalPlayer());
    if (!local || std::strcmp(ClassName(local), ".?AVPlayerGame@@") != 0) {
        LOG("[game] no local PlayerGame to copy from (%p %s)", local, local ? ClassName(local) : "-");
        return nullptr;
    }
    // Copied from the local player: its owner (Player+0x30, what the engine's own builder passes) and, from its
    // vtable's first function (`lea rax,[rip+X]; ret`), PlayerGame's engine type, which the allocator sizes it by.
    void* owner = nullptr;
    void* get_type_ptr = nullptr;
    std::uint8_t code[8] = {};
    void* vtable = nullptr;
    if (!ReadPointer(local + 0x30, &owner) || !owner || !ReadPointer(local, &vtable) ||
        !ReadPointer(vtable, &get_type_ptr) || !ReadMemory(get_type_ptr, code, sizeof(code)) ||
        code[0] != 0x48 || code[1] != 0x8D || code[2] != 0x05 || code[7] != 0xC3) {
        LOG("[game] the local PlayerGame does not look as expected (owner %p): not making a second one", owner);
        return nullptr;
    }
    std::int32_t rel = 0;
    std::memcpy(&rel, code + 3, 4);
    const void* type = static_cast<const std::uint8_t*>(get_type_ptr) + 7 + rel;
    if (!InImage(reinterpret_cast<std::uintptr_t>(type), 0x80)) return nullptr;

    char* pg = nullptr;
    if (!CallRttiAlloc(g_addr.rtti_alloc, type, reinterpret_cast<void**>(&pg)) || !pg) {
        LOG("[game] allocating a PlayerGame failed");
        return nullptr;
    }
    if (!CallPlayerCtor(g_addr.player_game_ctor, pg, owner)) return nullptr;
    AddRef(pg);  // ours for the session: the body points to it without a reference of its own
    // Not added to the player manager, no NetPlayerGame, no pad: nothing that looks for "the player" finds it.
    // +0x58 = 1 makes Player::IsLocal false, so its body's camera, HUD and sound components stay off.
    pg[0x58] = 1;
    std::memcpy(pg + 0x60, local + 0x60, 16);  // faction, as the local player's
    std::random_device rd;  // its own GUID, as the engine's builder gives each player
    for (int i = 0; i < 16; i += 4) {
        const unsigned v = rd();
        std::memcpy(pg + 0x10 + i, &v, 4);
    }
    void* entity = nullptr;
    void* net = nullptr;
    std::int32_t pad = 0;
    ReadPointer(pg + 0x48, &entity);
    ReadPointer(pg + 0xE8, &net);
    ReadMemory(pg + 0x70, &pad, 4);
    LOG("[game] partner Player %p: %s, info service %s, entity %p, net player %p, pad %d, local: %s", pg, ClassName(pg),
        ClassName(pg + 0x290), entity, net, pad, pg[0x58] == 0 ? "yes" : "no");
    return pg;
}

// The fields of the global player-state object that a player body's parts point at themselves when they start, are
// added or are removed (DSPlayerLifeComponent, DSPlayerFacialRigManagerComponent, DSPlayerInventoryComponent,
// DSPlayerEquipmentManageComponent, DSPlayerModelControlComponent / MeshPaint, DSPlayerEntity; docs, sixth test).
// They belong to the local player: our body's handlers must leave them as they were. 0x226520..0x226660 as one block:
// the player's equipment and companions (Dollman, BB, BB pod, its belt, suits: +0x226528..+0x226658) are set at init
// and nulled at removal by their controller components, which sit on the body's child entities too (docs).
namespace {
struct Range {
    std::uint32_t offset, size;
};
constexpr Range kPlayerSlots[] = {{0x6E8, 8}, {0x7A0, 8}, {0x2C90, 8}, {0x5038, 8}, {0x2263F8, 8}, {0x226520, 0x140}};
}  // namespace

// The companion links object's weak links: 0x88 the Dollman, 0xA8 its belt (DSPrvrDollman*), 0x28/0x48/0x68/0xC8 set
// by other companion controllers' init (0xF26700/0xF26440/0xF26640, 0xF8FCF0; [I] the BB and BB pod parts: a copy's
// BB showed up as yours in cutscenes, 2026-12-14). Every slot that a body changes is put back.
constexpr std::uint32_t kDollmanLinks[6] = {0x28, 0x48, 0x68, 0x88, 0xA8, 0xC8};
constexpr const char* kLinkNames[6] = {"companion +0x28", "companion +0x48", "companion +0x68", "Dollman",
                                       "Dollman belt", "companion +0xC8"};

using WeakLinkFn = void(__fastcall*)(void** slot);

constexpr std::uint32_t kEqmHeld[3] = {0xBB8, 0xBC8, 0xC10};

void SaveEquipmentList(PlayerSlots* out) {
    out->eqm = nullptr;
    char* local = static_cast<char*>(LocalPlayerEntity());
    char* eqm = nullptr;
    if (!local || !g_addr.weak_link_unlink || !ReadPointer(local + 0x5718, reinterpret_cast<void**>(&eqm)) || !eqm) return;
    for (int i = 0; i < 3; ++i)
        if (!ReadPointer(eqm + kEqmHeld[i], &out->eqm_held[i])) return;
    if (!ReadMemory(eqm + 0xCD0, &out->eqm_count, 4) || out->eqm_count < 0) return;
    out->eqm = eqm;
}

// Your held-item fields as GuardEquipment last saw them while no copy's part held them (#80).
constexpr std::uint32_t kEqmPod[5] = {0xBB8, 0xBC8, 0xBD0, 0xC10, 0xC18};
struct OwnEquipment {
    char* eqm = nullptr;
    void* field[5] = {};
    void* global_held = nullptr;  // player-state global +0x2265A8
    std::int32_t count = 0;
};
static OwnEquipment g_own;

static bool IsOwnHeld(const char* eqm, std::uint32_t offset, void* value) {
    if (eqm != g_own.eqm) return false;
    for (int i = 0; i < 5; ++i)
        if (kEqmPod[i] == offset) return g_own.field[i] == value;
    return false;
}

void RestoreEquipmentList(const PlayerSlots& saved, const char* when) {
    char* local = static_cast<char*>(LocalPlayerEntity());
    char* eqm = nullptr;
    if (!saved.eqm || !local || !ReadPointer(local + 0x5718, reinterpret_cast<void**>(&eqm)) || eqm != saved.eqm) return;
    for (int i = 0; i < 3; ++i) {
        void* now = nullptr;
        if (!ReadPointer(eqm + kEqmHeld[i], &now) || now == saved.eqm_held[i]) continue;
        // One the game cleared is written back only if it is yours as GuardEquipment last saw it: a copy's part being
        // removed is not (#80, 2026-12-19: the dead pod written back into +0xBC8).
        if (!now && !IsOwnHeld(eqm, kEqmHeld[i], saved.eqm_held[i])) continue;
        *reinterpret_cast<void**>(eqm + kEqmHeld[i]) = saved.eqm_held[i];
        LOG("[game] the body set your equipment manager's +0x%X (%p, yours %p) %s: put back", kEqmHeld[i], now,
            saved.eqm_held[i], when);
    }
    std::int32_t count = 0;
    char* list = nullptr;
    if (!ReadMemory(eqm + 0xCD0, &count, 4) || count <= saved.eqm_count ||
        !ReadPointer(eqm + 0xCD8, reinterpret_cast<void**>(&list)) || !list)
        return;
    __try {  // the entries the body appended: unlinked (the game's own removal, 0xF5ECD8), then the count put back
        for (std::int32_t i = saved.eqm_count; i < count; ++i)
            reinterpret_cast<WeakLinkFn>(g_addr.weak_link_unlink)(reinterpret_cast<void**>(list + i * 0x20));
        *reinterpret_cast<std::int32_t*>(eqm + 0xCD0) = saved.eqm_count;
    } __except (LogFault(GetExceptionInformation(), "equipment_list", EXCEPTION_EXECUTE_HANDLER)) {
        return;
    }
    LOG("[game] the body added %d item link(s) to your equipment manager's list %s: removed (%d left)",
        count - saved.eqm_count, when, saved.eqm_count);
}

// #80: your equipment manager's item list (+0xCD8, count +0xCD0, 0x20-byte weak links) keeps an entry whose target
// was deleted (a copy's BB pod registers in YOUR manager when the partner's gear changes; removing the copy leaves it
// null), and the game's next pass over the list (0xF67E90, 0xDBC0C0) reads null+0xA0. Each null entry is taken out
// the game's own way (0xF5EC50: unlink, shift the rest down, count - 1), never freeing the array.
// `is_copy_part`: the entries of a copy's parts too.
static bool HeldByCopy(void* link, bool (*is_copy_part)(const void*));
static void DropEquipmentLinks(bool (*is_copy_part)(const void*)) {
    using ShiftFn = void(__fastcall*)(void* unused, void* list, int to, int from, int n);
    char* local = static_cast<char*>(LocalPlayerEntity());
    char* eqm = nullptr;
    char* list = nullptr;
    std::int32_t count = 0;
    if (!local || !g_addr.weak_link_array_shift || !g_addr.weak_link_unlink ||
        !ReadPointer(local + 0x5718, reinterpret_cast<void**>(&eqm)) || !eqm || !ReadMemory(eqm + 0xCD0, &count, 4) ||
        count <= 0 || count > 256 || !ReadPointer(eqm + 0xCD8, reinterpret_cast<void**>(&list)) || !list)
        return;
    int dropped = 0;
    __try {
        for (std::int32_t i = count - 1; i >= 0; --i) {
            void* const item = *reinterpret_cast<void**>(list + i * 0x20);
            if (item && !(is_copy_part && HeldByCopy(item, is_copy_part))) continue;
            reinterpret_cast<WeakLinkFn>(g_addr.weak_link_unlink)(reinterpret_cast<void**>(list + i * 0x20));
            const std::int32_t n = *reinterpret_cast<std::int32_t*>(eqm + 0xCD0);
            reinterpret_cast<ShiftFn>(g_addr.weak_link_array_shift)(nullptr, list, i, i + 1, n - i - 1);
            *reinterpret_cast<std::int32_t*>(eqm + 0xCD0) = n - 1;
            ++dropped;
        }
    } __except (LogFault(GetExceptionInformation(), "equipment_list_dead", EXCEPTION_EXECUTE_HANDLER)) {
        return;
    }
    if (dropped)
        LOG("[game] your equipment manager's item list had %d entr%s whose item is gone%s: taken out (%d left)", dropped,
            dropped == 1 ? "y" : "ies", is_copy_part ? " or a copy's" : "", count - dropped);
}
void DropDeadEquipmentLinks() { DropEquipmentLinks(nullptr); }

// The companion links (kDollmanLinks) the same way: a copy's part made after the body (its BB pod, WearSet) links
// itself there some frames later, outside the save/restore window; when the copy goes, the engine clears the link and
// a worker reads it without a check (0xF031AA reads [[0x619C620]+0x48]+0x78: a guest's crash 12:50:16, 8e3a6ab,
// 5 ms after his copy of the host was removed). Each frame: a link held by a copy's part (the linked entity, at
// value - 0x20, or one of its parents) gets yours back the engine's way; otherwise yours is saved.
static void* g_own_links[6];
static void* g_own_links_object = nullptr;

static bool HeldByCopy(void* link, bool (*is_copy_part)(const void*)) {
    void* e = link ? static_cast<char*>(link) - 0x20 : nullptr;
    for (int n = 0; e && n < 8; ++n) {
        if (is_copy_part(e)) return true;
        if (!ReadPointer(static_cast<char*>(e) + 0x80, &e)) return false;
    }
    return false;
}

static void GuardCompanionLinks(bool (*is_copy_part)(const void*)) {
    char* object = nullptr;
    if (!g_addr.dollman_link_global || !g_addr.weak_link_link || !g_addr.weak_link_unlink ||
        !ReadPointer(g_addr.dollman_link_global, reinterpret_cast<void**>(&object)) || !object)
        return;
    if (object != g_own_links_object) std::fill(std::begin(g_own_links), std::end(g_own_links), nullptr);
    g_own_links_object = object;
    static int s_logs = 0;
    for (int i = 0; i < 6; ++i) {
        void** slot = reinterpret_cast<void**>(object + kDollmanLinks[i]);
        void* now = nullptr;
        if (!ReadPointer(slot, &now)) return;
        if (!HeldByCopy(now, is_copy_part)) {
            g_own_links[i] = now;
            continue;
        }
        __try {  // the engine's own sequence (0xDC20E9): unlink the copy's, write yours back, link it
            reinterpret_cast<WeakLinkFn>(g_addr.weak_link_unlink)(slot);
            *slot = g_own_links[i];
            if (g_own_links[i]) reinterpret_cast<WeakLinkFn>(g_addr.weak_link_link)(slot);
        } __except (LogFault(GetExceptionInformation(), "companion_link_guard", EXCEPTION_EXECUTE_HANDLER)) {
            return;
        }
        if (s_logs < 20 && ++s_logs)
            LOG("[game] a copy's part took the player's %s link (%p, yours %p): put back", kLinkNames[i], now,
                g_own_links[i]);
    }
}

void GuardEquipment(bool (*is_copy_part)(const void*)) {
    GuardCompanionLinks(is_copy_part);
    char* local = static_cast<char*>(LocalPlayerEntity());
    char* eqm = nullptr;
    void* held = nullptr;
    void* lou = nullptr;
    void* global = nullptr;
    std::int32_t count = 0;
    if (!local || !ReadPointer(local + 0x5718, reinterpret_cast<void**>(&eqm)) || !eqm ||
        !ReadPointer(eqm + 0xBC8, &held) || !ReadPointer(eqm + 0xBD0, &lou) || !ReadMemory(eqm + 0xCD0, &count, 4))
        return;
    // Lou on the chest came without her strap: her start writes these two and one link (0xF0C2D1, 0xF0C2E7). The others are left as the
    // game has them now: last frame's could be of a strap or pod of yours that went since.
    if (!is_copy_part(held) && is_copy_part(lou) && g_own.eqm == eqm) {
        for (const int i : {2, 4}) *reinterpret_cast<void**>(eqm + kEqmPod[i]) = g_own.field[i];
        static int s_lou_logs = 0;
        if (s_lou_logs < 20 && ++s_lou_logs) LOG("[game] a copy's Lou %p took your equipment manager's (yours %p): put back", lou, g_own.field[2]);
        DropEquipmentLinks(is_copy_part);
        return;
    }
    if (!is_copy_part(held) && is_copy_part(lou)) held = lou;
    if (g_addr.player_life_global) ReadPointer(g_addr.player_life_global, &global);
    if (!is_copy_part(held)) {  // yours: saved
        g_own.eqm = eqm;
        for (int i = 0; i < 5; ++i) ReadPointer(eqm + kEqmPod[i], &g_own.field[i]);
        g_own.global_held = nullptr;
        if (global) ReadPointer(static_cast<char*>(global) + 0x2265A8, &g_own.global_held);
        g_own.count = count;
        DropDeadEquipmentLinks();
        return;
    }
    static int s_logs = 0;
    if (g_own.eqm != eqm) {  // a new manager (a load) already held by a copy's part: nothing of yours to put back
        if (s_logs < 20 && ++s_logs) LOG("[game] a copy's part %p holds your equipment manager's item, none of yours saved", held);
        DropDeadEquipmentLinks();
        return;
    }
    for (int i = 0; i < 5; ++i) *reinterpret_cast<void**>(eqm + kEqmPod[i]) = g_own.field[i];
    if (global) *reinterpret_cast<void**>(static_cast<char*>(global) + 0x2265A8) = g_own.global_held;
    char* list = nullptr;
    int unlinked = 0;
    if (count > g_own.count && g_addr.weak_link_unlink && ReadPointer(eqm + 0xCD8, reinterpret_cast<void**>(&list)) && list) {
        __try {  // the links it appended this frame (yours were saved last frame): unlinked, the count put back
            for (std::int32_t i = g_own.count; i < count; ++i, ++unlinked)
                reinterpret_cast<WeakLinkFn>(g_addr.weak_link_unlink)(reinterpret_cast<void**>(list + i * 0x20));
            *reinterpret_cast<std::int32_t*>(eqm + 0xCD0) = g_own.count;
        } __except (LogFault(GetExceptionInformation(), "equipment_guard", EXCEPTION_EXECUTE_HANDLER)) {
        }
    }
    if (s_logs < 20 && ++s_logs)
        LOG("[game] a copy's part %p took your equipment manager's held item (yours %p): put back, %d item link(s) it "
            "added unlinked (%d left)", held, g_own.field[1], unlinked, g_own.count);
    DropDeadEquipmentLinks();
}

void TakeGearSnapshot(void* player, GearSnapshot* out) {
    out->inv = out->eqm = nullptr;
    out->inv_ok = out->eqm_ok = false;
    const char* p = static_cast<const char*>(player);
    if (!p) return;
    ReadPointer(p + 0x56D0, reinterpret_cast<void**>(const_cast<char**>(&out->inv)));
    ReadPointer(p + 0x5718, reinterpret_cast<void**>(const_cast<char**>(&out->eqm)));
    out->inv_ok = out->inv && ReadMemory(out->inv, out->inv_bytes, sizeof(out->inv_bytes));
    out->eqm_ok = out->eqm && ReadMemory(out->eqm, out->eqm_bytes, sizeof(out->eqm_bytes));
}

int GearDiff(const GearSnapshot& a, const GearSnapshot& b, const char* what, int max_lines) {
    int changed = 0, logged = 0;
    const struct {
        const char* name;
        bool ok;
        const std::uint8_t *x, *y;
        std::size_t size;
    } parts[2] = {{"inventory", a.inv_ok && b.inv_ok && a.inv == b.inv, a.inv_bytes, b.inv_bytes, sizeof(a.inv_bytes)},
                  {"equipment manager", a.eqm_ok && b.eqm_ok && a.eqm == b.eqm, a.eqm_bytes, b.eqm_bytes,
                   sizeof(a.eqm_bytes)}};
    for (const auto& part : parts) {
        if (!part.ok) continue;
        for (std::size_t off = 0; off + 8 <= part.size; off += 8) {
            std::uint64_t x, y;
            std::memcpy(&x, part.x + off, 8);
            std::memcpy(&y, part.y + off, 8);
            if (x == y) continue;
            ++changed;
            if (logged++ < max_lines)
                LOG("[gear] %s: your %s +0x%zX %016llX -> %016llX", what, part.name, off,
                    static_cast<unsigned long long>(x), static_cast<unsigned long long>(y));
        }
    }
    if (changed > max_lines) LOG("[gear] %s: %d more field(s) changed", what, changed - max_lines);
    return changed;
}

bool SavePlayerSlots(PlayerSlots* out) {
    TakeGearSnapshot(LocalPlayerEntity(), &out->gear);
    SaveEquipmentList(out);
    out->links_object = nullptr;
    if (g_addr.dollman_link_global && g_addr.weak_link_link && g_addr.weak_link_unlink &&
        ReadPointer(g_addr.dollman_link_global, &out->links_object) && out->links_object)
        for (int i = 0; i < 6; ++i)
            if (!ReadPointer(static_cast<char*>(out->links_object) + kDollmanLinks[i], &out->links[i]))
                out->links_object = nullptr;
    out->global = nullptr;
    if (!g_addr.player_life_global || !ReadPointer(g_addr.player_life_global, &out->global) || !out->global) return false;
    std::size_t at = 0;
    for (const Range& r : kPlayerSlots) {
        if (!ReadMemory(static_cast<char*>(out->global) + r.offset, out->bytes + at, r.size)) return out->global = nullptr, false;
        at += r.size;
    }
    return true;
}

void RestoreDollmanLinks(const PlayerSlots& saved, const char* when) {
    void* object = nullptr;
    if (!saved.links_object || !ReadPointer(g_addr.dollman_link_global, &object) || object != saved.links_object) return;
    for (int i = 0; i < 6; ++i) {
        void** slot = reinterpret_cast<void**>(static_cast<char*>(object) + kDollmanLinks[i]);
        void* now = nullptr;
        if (!ReadPointer(slot, &now) || now == saved.links[i]) continue;
        __try {  // the engine's own sequence (0xDC20E9): unlink the body's, write yours back, link it
            reinterpret_cast<WeakLinkFn>(g_addr.weak_link_unlink)(slot);
            *slot = saved.links[i];
            if (saved.links[i]) reinterpret_cast<WeakLinkFn>(g_addr.weak_link_link)(slot);
        } __except (LogFault(GetExceptionInformation(), "weak_link", EXCEPTION_EXECUTE_HANDLER)) {
            return;
        }
        LOG("[game] the body took the player's %s link (%p, yours %p) %s: put back", kLinkNames[i], now,
            saved.links[i], when);
    }
}

void RestorePlayerSlots(const PlayerSlots& saved, const char* when) {
    {  // what making or removing the body changed in your gear (before anything is put back)
        static GearSnapshot s_after;  // game thread only; too big for the stack twice
        static int s_lines = 0;
        TakeGearSnapshot(LocalPlayerEntity(), &s_after);
        if (s_lines < 300) {
            char what[96];
            std::snprintf(what, sizeof(what), "the body, %s", when);
            s_lines += GearDiff(saved.gear, s_after, what, 24) ? 1 : 0;
        }
    }
    RestoreDollmanLinks(saved, when);
    RestoreEquipmentList(saved, when);
    DropDeadEquipmentLinks();
    if (!saved.global) return;
    void* global = nullptr;
    if (!ReadPointer(g_addr.player_life_global, &global) || global != saved.global) return;  // a new game state
    std::size_t at = 0;
    for (const Range& r : kPlayerSlots) {
        char* field = static_cast<char*>(global) + r.offset;
        std::uint8_t now[0x140];
        if (ReadMemory(field, now, r.size) && std::memcmp(now, saved.bytes + at, r.size) != 0) {
            std::memcpy(field, saved.bytes + at, r.size);
            LOG("[game] the body changed the player's global +0x%X (%u bytes) %s: put back", r.offset, r.size, when);
        }
        at += r.size;
    }
}
static_assert(sizeof(PlayerSlots::bytes) >= 5 * 8 + 0x140, "kPlayerSlots needs more room");

// DSPlayerEntity::MsgEntityInit gives every player entity a map marker (+0x5668) and makes it THE player marker:
// DSMarkerManager's player category (byte marker+0x28 == 1) is set to {its index} (count +0x7528 = 1, start +0x75A0),
// not added to. Removal (0xC2BA30) deletes the whole tracked block and frees the marker it is given. So with the body
// made, yours is left in the list untracked: any later removal of your character (a load, death) frees it while the
// map update 0x17D2520 still calls it every frame (the crash loading another save). The body gets no marker: its
// marker is removed now and +0x5668 cleared (MsgPrepareForRemoval skips a null one; its MsgEntityUpdate, the other
// reader, is muted on the body), and the player category points at yours again.
// The same holds for the backpack marker: DSBackpackComponent::MsgEntityInit (0xF2A700) makes comp+0x5A80 THE
// backpack marker (category 0x19), and its MsgPrepareForRemoval (0xF2B455) removes it (docs/re/load-crash-marker.md).
// The category's count is at +0x7524 + 4 * category, its start at +0x759C + 4 * category.
using MarkerRemoveFn = void(__fastcall*)(void* manager, void* marker);
void TakeBodyMarker(void* holder, std::size_t field, std::uint8_t wanted, void* yours, const char* what) {
    if (!g_addr.marker_manager || !g_addr.marker_remove || !holder) return;
    char* mgr = nullptr;
    void* mine = nullptr;
    if (!ReadPointer(g_addr.marker_manager, reinterpret_cast<void**>(&mgr)) || !mgr ||
        !ReadPointer(static_cast<char*>(holder) + field, &mine) || !mine || mine == yours)
        return;
    const std::size_t count_at = 0x7524 + 4 * std::size_t{wanted}, start_at = 0x759C + 4 * std::size_t{wanted};
    auto* lock = reinterpret_cast<PSRWLOCK>(mgr + 0x10);
    bool tracked = false;
    std::uint8_t category = 0;
    AcquireSRWLockExclusive(lock);
    __try {
        category = *reinterpret_cast<std::uint8_t*>(static_cast<char*>(mine) + 0x28);
        const int count = *reinterpret_cast<int*>(mgr + count_at), start = *reinterpret_cast<int*>(mgr + start_at);
        const int total = *reinterpret_cast<int*>(mgr + 0x7520);
        tracked = category == wanted && count == 1 && start >= 0 && start < total &&
                  reinterpret_cast<void**>(mgr + 0x20)[start] == mine;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        tracked = false;
    }
    ReleaseSRWLockExclusive(lock);
    if (!tracked) {
        LOG("[game] the body's %s marker %p (category %u) is not the tracked one: left as it is", what, mine, category);
        return;
    }
    __try {
        reinterpret_cast<MarkerRemoveFn>(g_addr.marker_remove)(mgr, mine);  // takes the manager's lock itself
    } __except (LogFault(GetExceptionInformation(), "marker_remove", EXCEPTION_CONTINUE_SEARCH)) {
        return;
    }
    *reinterpret_cast<void**>(static_cast<char*>(holder) + field) = nullptr;
    int index = -1;
    AcquireSRWLockExclusive(lock);
    __try {
        const int total = *reinterpret_cast<int*>(mgr + 0x7520);
        void** list = reinterpret_cast<void**>(mgr + 0x20);
        for (int i = 0; yours && i < total; ++i)
            if (list[i] == yours) { index = i; break; }
        if (index >= 0) *reinterpret_cast<int*>(mgr + start_at) = index, *reinterpret_cast<int*>(mgr + count_at) = 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        index = -1;
    }
    ReleaseSRWLockExclusive(lock);
    LOG("[game] the body's %s marker %p removed; that marker is yours again (%p, index %d)", what, mine, yours, index);
}

using SetVisibleFn = void(__fastcall*)(void* entity, bool visible);
bool SetEntityVisible(void* entity, bool visible) {
    if (!entity || !g_addr.entity_set_visible) return false;
    __try {
        reinterpret_cast<SetVisibleFn>(g_addr.entity_set_visible)(entity, visible);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_set_visible", EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}

using SetRateFn = void(__fastcall*)(void* entity, std::uint8_t rate);
void UpdateEveryFrame(void* entity) {
    constexpr std::uint8_t kFastest = 6;
    std::uint8_t rate = 0;
    if (!entity || !g_addr.entity_set_rate || !ReadMemory(static_cast<char*>(entity) + 0x22C, &rate, 1) || rate >= kFastest) return;
    __try {
        reinterpret_cast<SetRateFn>(g_addr.entity_set_rate)(entity, kFastest);
        static int s_lines = 0;
        if (s_lines++ < 40) LOG("[cast] %p (%s) is now updated on every frame (its rate was %u of 6)", entity, ClassName(entity), rate);
    } __except (LogFault(GetExceptionInformation(), "entity_set_rate", EXCEPTION_EXECUTE_HANDLER)) {
        g_addr.entity_set_rate = nullptr;
    }
}

using UpdateAfterFn = void(__fastcall*)(void* node, void* entity, void* later, int kind);
void UpdateAfter(void* first, void* later) {
    if (!first || !later || first == later || !g_addr.entity_update_after) return;
    // Both in the world (+0x232, its slot there). `first`'s list: count +0x248, entries +0x250, 0x38 each: a weak pointer to the
    // entity's +0x20, and at +0x34 the frame it was dropped (0: in use).
    std::int16_t a = -1, b = -1;
    std::int32_t n = 0;
    const char* at = nullptr;
    char* e = static_cast<char*>(first);
    if (!ReadMemory(e + 0x232, &a, 2) || !ReadMemory(static_cast<char*>(later) + 0x232, &b, 2) || a < 0 || b < 0 ||
        !ReadMemory(e + 0x248, &n, 4) || !ReadMemory(e + 0x250, &at, 8)) return;
    for (int i = 0; at && i < n; ++i) {
        char item[0x38];
        if (!ReadMemory(at + i * 0x38, item, sizeof(item))) return;
        if (*reinterpret_cast<char**>(item) == static_cast<char*>(later) + 0x20 && !*reinterpret_cast<std::int32_t*>(item + 0x34)) return;
    }
    __try {
        reinterpret_cast<UpdateAfterFn>(g_addr.entity_update_after)(e + 0x230, first, later, 0);
        static int s_lines = 0;
        if (s_lines++ < 40) LOG("[cast] %p is now updated after %p in each frame (%d others are)", later, first, n);
    } __except (LogFault(GetExceptionInformation(), "entity_update_after", EXCEPTION_EXECUTE_HANDLER)) {
        g_addr.entity_update_after = nullptr;
    }
}

using ControllerFn = void(__fastcall*)(void* controller, bool on);
bool CallController(void* fn, void* controller, bool on, const char* name) {
    if (!controller || !fn) return false;
    __try {
        reinterpret_cast<ControllerFn>(fn)(controller, on);
        return true;
    } __except (LogFault(GetExceptionInformation(), name, EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}
bool SetArtControllerVisible(void* controller, bool on) {
    return CallController(g_addr.art_controller_visible, controller, on, "art_controller_visible");
}
bool SetArtControllerShadowOnly(void* controller, bool on) {
    return CallController(g_addr.art_controller_shadow, controller, on, "art_controller_shadow");
}

using SetHiddenFn = void(__fastcall*)(void* entity, bool hidden);
bool SetEntityHidden(void* entity, bool hidden) {
    if (!entity || !g_addr.entity_set_hidden) return false;
    __try {
        reinterpret_cast<SetHiddenFn>(g_addr.entity_set_hidden)(entity, hidden);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_set_hidden", EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}

bool SetEntityParent(void* child, void* parent) {
    if (!child || !parent || !g_addr.entity_set_parent) return false;
    using Fn = void(__fastcall*)(void*, void*, int);
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(parent) + 0x2A8);
    EnterCriticalSection(lock);
    bool ok = true;
    __try {
        reinterpret_cast<Fn>(g_addr.entity_set_parent)(child, parent, 1);
    } __except (LogFault(GetExceptionInformation(), "entity_set_parent", EXCEPTION_EXECUTE_HANDLER)) {
        ok = false;
    }
    LeaveCriticalSection(lock);
    return ok;
}

bool ClearEntityParent(void* child) {
    if (!child || !g_addr.entity_set_parent) return false;
    using Fn = void(__fastcall*)(void*, void*, int);
    __try {
        reinterpret_cast<Fn>(g_addr.entity_set_parent)(child, nullptr, 0);  // as the game calls it (0x2D3FC5)
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_set_parent", EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}

bool AttachToHelper(void* part, const void* helper, void* parent, const void* helper2, const float* offset) {
    if (!part || !parent || !g_addr.equip_attach_helper) return false;
    using Fn = void(__fastcall*)(void*, const void*, void*, const void*, const float*, int);
    auto* lock = reinterpret_cast<CRITICAL_SECTION*>(static_cast<char*>(parent) + 0x2A8);
    EnterCriticalSection(lock);
    bool ok = true;
    __try {
        reinterpret_cast<Fn>(g_addr.equip_attach_helper)(part, helper, parent, helper2, offset, 0);
    } __except (LogFault(GetExceptionInformation(), "equip_attach_helper", EXCEPTION_EXECUTE_HANDLER)) {
        ok = false;
    }
    LeaveCriticalSection(lock);
    return ok;
}

bool EntityHiddenOverride(const void* entity) {
    std::uint64_t flags = 0;
    return entity && ReadMemory(static_cast<const char*>(entity) + 0x98, &flags, sizeof(flags)) && (flags & 4) != 0;
}

// The player's first-person camera (0xE36B90 in 1.10.89) sets bit 11 of two masks of ModelControl: +0x2138, "the whole model is only a
// shadow", in a scope, and +0x630, "this part is hidden" (part 17, the head), once the view has reached the eyes, as with X. Both
// are cleared as it leaves. The second offset of each is the mask as last put on the meshes.
EyeView FirstPersonView(const void* player) {
    void* control = nullptr;
    if (!player || !ReadPointer(static_cast<const char*>(player) + 0x5720, &control) || !control) return EyeView::none;
    for (const int at : {0x2138, 0x2140, 0x630, 0xAC8}) {
        std::uint64_t mask = 0;
        if (ReadMemory(static_cast<const char*>(control) + at, &mask, sizeof(mask)) && (mask & 0x800)) return at >= 0x2138 ? EyeView::all : EyeView::head;
    }
    return EyeView::none;
}

void SetHeadless(void* entity) { g_headless.store(entity, std::memory_order_release); }

bool SetEntityCollision(void* entity, bool on) {
    void** vtable = nullptr;
    if (!entity || !ReadPointer(entity, reinterpret_cast<void**>(&vtable)) || !vtable) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, bool, int)>(vtable[0x80 / 8])(entity, on, 0);
        return true;
    } __except (LogFault(GetExceptionInformation(), "entity_set_collision", EXCEPTION_EXECUTE_HANDLER)) {
        return false;
    }
}

bool EntityCollision(const void* entity) {
    std::uint64_t flags = 0;
    return entity && ReadMemory(static_cast<const char*>(entity) + 0x98, &flags, sizeof(flags)) && (flags & 1 << 14) != 0;
}

void* EquipmentEntity(void* player, int index) {
    void* eqm = player ? FindComponent(player, "DSPlayerEquipmentManageComponent") : nullptr;
    char* link = nullptr;
    if (!eqm || index < 0 || index > 18 ||
        !ReadPointer(static_cast<char*>(eqm) + 0x58 + index * 0x20, reinterpret_cast<void**>(&link)) || !link)
        return nullptr;
    return link - 0x20;
}

namespace {
constexpr const char* kEquipNames[19] = {"backpack", "Odradek arm", "BB pod", "BB", "canteen", "shoes", "spare shoes",
                                         "ring terminal", "fake holo", "Dollman", "ammo loader", "cap", "glasses", "glove",
                                         "boomerang holder", "handgun holster", "harmonica", "weapon ring", "hood balloon"};
char* EquipLink(void* eqm, int index) {
    char* link = nullptr;
    return eqm && ReadPointer(static_cast<char*>(eqm) + 0x58 + index * 0x20, reinterpret_cast<void**>(&link)) && link
               ? link - 0x20
               : nullptr;
}
}  // namespace

bool EquipmentShown(void* player, std::uint32_t* mask) {
    void* eqm = player ? FindComponent(player, "DSPlayerEquipmentManageComponent") : nullptr;
    if (!eqm) return false;
    *mask = 0;
    for (int i = 0; i < 19; ++i) {
        std::uint8_t shown[2] = {};
        char* e = EquipLink(eqm, i);
        if (!e || EntityHiddenOverride(e)) continue;  // hidden under a worn character (castload.cpp)
        // A part that is a plain entity (the canteen, 2026-12-11) has no +0x366 / +0x367: its visible bit instead.
        if (!IsA(e, ".?AVDSAbstractEquipmentEntity@@")) {
            if (EntityVisible(e)) *mask |= 1u << i;
        } else if (ReadMemory(e + 0x366, shown, 2) && shown[0] && shown[1]) {
            *mask |= 1u << i;
        }
    }
    return true;
}

void LogEquipmentShown(std::uint32_t mask) {
    char line[256];
    int len = 0;
    for (int i = 0; i < 19 && len < 200; ++i)
        if (mask & (1u << i)) len += std::snprintf(line + len, sizeof(line) - len, "%s%s", len ? ", " : "", kEquipNames[i]);
    const std::uint32_t tools = mask >> 24;  // bits 24..30: the built-in tool in the hand (Strand first)
    LOG("[equip] you show: %s%s", len ? line : "none of your equipment",
        tools & 1 ? "; the Strand in your hand" : tools ? "; a built-in tool in your hand" : "");
}

std::uint32_t ApplyEquipmentShown(void* body, std::uint32_t mask, std::uint32_t which, void* local) {
    void* eqm = body ? FindComponent(body, "DSPlayerEquipmentManageComponent") : nullptr;
    void* own = local ? FindComponent(local, "DSPlayerEquipmentManageComponent") : nullptr;
    if (!own || eqm == own) return 0;
    std::uint32_t changed = 0;
    for (int i = 0; eqm && i < 19; ++i) {
        if (!(which & (1u << i))) continue;
        char* e = EquipLink(eqm, i);
        if (e && e == EquipLink(own, i)) continue;  // never change the local player's linked companion
        std::uint8_t now[2] = {};
        const bool want = (mask & (1u << i)) != 0;
        static std::uint32_t s_missing_logged = 0;  // each part's "cannot" once per run
        if (e && !IsA(e, ".?AVDSAbstractEquipmentEntity@@")) {
            // A plain entity (the canteen): shown and hidden with its visible bit, as its player's.
            if (EntityVisible(e) == want) continue;
            if (!SetEntityVisible(e, want)) continue;
            changed |= 1u << i;
            LOG("[equip] body's %s (%p, a %s) %s with its visible bit, as its player's", kEquipNames[i], e, ClassName(e),
                want ? "shown" : "hidden");
            continue;
        }
        if (!e || !ReadMemory(e + 0x366, now, 2)) {
            if (want && !(s_missing_logged & (1u << i)))
                s_missing_logged |= 1u << i, LOG("[equip] the body has no %s entity: its player's is not shown", kEquipNames[i]);
            continue;
        }
        if ((now[0] != 0) == want && (!want || now[1])) continue;
        if (!IsA(e, ".?AVDSAbstractEquipmentEntity@@")) {  // the draw rule's fields: only on that class
            if (!(s_missing_logged & (1u << i)))
                s_missing_logged |= 1u << i, LOG("[equip] the body's %s is a %s, not an equipment entity: not shown", kEquipNames[i], ClassName(e));
            continue;
        }
        __try {
            e[0x366] = want ? 1 : 0;
            if (want) e[0x367] = 1;
        } __except (LogFault(GetExceptionInformation(), "equipment_shown", EXCEPTION_EXECUTE_HANDLER)) {
            return changed;
        }
        changed |= 1u << i;
        LOG("[equip] body's %s (%p) %s, as its player's", kEquipNames[i], e, want ? "shown" : "hidden");
    }
    return changed;
}

void KeepVisible(int slot, void* entity) {
    void* old = g_keep_visible[slot].load();
    if (old != entity) {
        g_keep_visible[slot].store(nullptr);
        if (old && !g_keep_asked[slot].load() && GetTickCount64() < g_keep_until.load() && IsA(old, ".?AVEntity@@"))
            SetEntityVisible(old, false);
        if (entity) g_keep_asked[slot].store(EntityVisible(entity));
        g_keep_visible[slot].store(entity);
    }
    if (!entity) return;
    g_keep_until.store(GetTickCount64() + 1000);
    if (EntityVisible(entity)) return;
    if (g_set_visible) g_set_visible(entity, true);
    else SetEntityVisible(entity, true);
}

bool EntityVisible(const void* entity) {
    std::uint64_t flags = 0;
    return entity && ReadMemory(static_cast<const char*>(entity) + 0x98, &flags, sizeof(flags)) && (flags & 2) != 0;
}

// The DSBackpackComponent of a player entity (the equipment manager's +0xB50 link to its +0x20), or null.
char* BackpackComponentOf(void* player) {
    void* eqm = player ? FindComponent(player, "DSPlayerEquipmentManageComponent") : nullptr;
    char* link = nullptr;
    if (!eqm || !ReadPointer(static_cast<char*>(eqm) + 0xB50, reinterpret_cast<void**>(&link)) || !link) return nullptr;
    char* comp = link - 0x20;
    return IsClass(comp, "DSBackpackComponent") ? comp : nullptr;
}

void LogMarkerCategories(const char* when) {
    char* mgr = nullptr;
    if (!g_addr.marker_manager || !ReadPointer(g_addr.marker_manager, reinterpret_cast<void**>(&mgr)) || !mgr) return;
    void* local = LocalPlayerEntity();
    void* yours = nullptr;
    void* your_bp_marker = nullptr;
    if (local) ReadPointer(static_cast<char*>(local) + 0x5668, &yours);
    if (char* bp = local ? BackpackComponentOf(local) : nullptr) ReadPointer(bp + 0x5A80, &your_bp_marker);
    int total = 0;
    ReadMemory(mgr + 0x7520, &total, 4);
    const std::uint8_t cats[2] = {1, 0x19};
    void* mine[2] = {yours, your_bp_marker};
    for (int k = 0; k < 2; ++k) {
        int count = 0, start = 0;
        ReadMemory(mgr + 0x7524 + 4 * std::size_t{cats[k]}, &count, 4);
        ReadMemory(mgr + 0x759C + 4 * std::size_t{cats[k]}, &start, 4);
        void* first = nullptr;
        if (start >= 0 && start < total && total < 0x10000) ReadPointer(mgr + 0x20 + std::size_t(start) * 8, &first);
        LOG("[game] markers %s: category %s (%u): count %d, start %d -> %p, yours %p (%s)", when,
            k ? "backpack" : "player", cats[k], count, start, first, mine[k],
            count == 1 && first == mine[k] ? "ok" : "NOT yours alone");
    }
}

void TakeBodyMarkers(void* body) {
    void* local = LocalPlayerEntity();
    if (!body || !local || body == local) return;
    void* yours = nullptr;
    ReadPointer(static_cast<char*>(local) + 0x5668, &yours);
    TakeBodyMarker(body, 0x5668, 1, yours, "map");
    char* bp = BackpackComponentOf(body);
    char* your_bp = BackpackComponentOf(local);
    void* your_bp_marker = nullptr;
    if (your_bp) ReadPointer(your_bp + 0x5A80, &your_bp_marker);
    if (bp) TakeBodyMarker(bp, 0x5A80, 0x19, your_bp_marker, "backpack");
}

// Keep the real player identity through temporary singleton changes in body init.
static thread_local void* s_wheel_local = nullptr;
void* WheelLocalDuringCreation() { return s_wheel_local; }

void* CreateEntityForPlayer(void* resource, const WorldTransform& at, void* player) {
    if (!player) return nullptr;
    const PartnerScope scope;
    PlayerSlots slots;
    SavePlayerSlots(&slots);
    s_wheel_local = LocalPlayerEntity();
    g_pending = {GetCurrentThreadId(), resource, player, nullptr, nullptr};
    void* entity = CreateEntity(resource, at);
    s_wheel_local = nullptr;
    if (entity) TakeBodyMarkers(entity);
    RestorePlayerSlots(slots, "when made");  // its parts' init and MsgAddedToEntityManager
    void* linked = g_pending.entity;
    const bool spawned = g_pending.spawned;
    g_pending = {};
    if (!entity) return nullptr;
    if (linked != entity || !spawned) {
        // Without its Player or its post-spawn step the body crashes in its first update: take it out at once.
        LOG("[game] the body %p is not ready (Player linked: %s, post-spawn and mute: %s): removing it", entity,
            linked == entity ? "yes" : "no", spawned ? "yes" : "no");
        if (linked == entity) {
            *reinterpret_cast<void**>(static_cast<char*>(entity) + 0x338) = nullptr;
            *reinterpret_cast<void**>(static_cast<char*>(player) + 0x48) = nullptr;
        }
        RemoveEntity(entity, true);  // now, before its first update
        return nullptr;
    }
    // Now the real bind, with the components (and the physics shape) in place: undo the bare links, then
    // Player::SetEntity, which registers the body and sends MsgPlayerChanged like any bind.
    LOG("[game] body %p made with its Player linked; binding it properly", entity);
    *reinterpret_cast<void**>(static_cast<char*>(entity) + 0x338) = nullptr;
    *reinterpret_cast<void**>(static_cast<char*>(player) + 0x48) = nullptr;
    if (CallPlayerSetEntity(g_addr.player_set_entity, player, entity)) {
        void* now_player = nullptr;
        void* now_entity = nullptr;
        ReadPointer(static_cast<char*>(entity) + 0x338, &now_player);
        ReadPointer(static_cast<char*>(player) + 0x48, &now_entity);
        LOG("[game] bound: body's Player %p, Player's entity %p (%s)", now_player, now_entity,
            now_player == player && now_entity == entity ? "ok" : "NOT as expected");
        MuteBodyLogic(entity, false);  // parts the bind added (MsgPlayerChanged) get slots too
        RestorePlayerSlots(slots, "when bound");
    }
    return entity;
}

const char* ClassName(const void* object) {
    // A few buffers in turn: one log line may hold several names.
    static thread_local char names[4][128];
    static thread_local unsigned next = 0;
    char* name = names[next++ % 4];
    if (!object || !ReadClassName(object, name, 128)) return "?";
    return name;
}

bool IsClass(const void* object, const char* name) {
    const char* got = ClassName(object);
    if (std::strncmp(got, ".?AV", 4) == 0) got += 4;
    const std::size_t n = std::strlen(name);
    return std::strncmp(got, name, n) == 0 && (got[n] == 0 || std::strcmp(got + n, "@@") == 0);
}

void* FindComponent(void* entity, const char* class_name) {
    std::uint32_t n = 0;
    const char* comps = nullptr;
    if (!entity || !ReadMemory(static_cast<char*>(entity) + 0xA0, &n, sizeof(n)) ||
        !ReadMemory(static_cast<char*>(entity) + 0xA8, &comps, sizeof(comps)))
        return nullptr;
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) {
        void* c = nullptr;
        if (ReadMemory(comps + std::size_t{i} * 8, &c, sizeof(c)) && c && IsClass(c, class_name))
            return c;
    }
    return nullptr;
}

void* FindComponentKindOf(void* entity, const char* decorated) {
    std::uint32_t n = 0;
    const char* comps = nullptr;
    if (!entity || !ReadMemory(static_cast<char*>(entity) + 0xA0, &n, sizeof(n)) ||
        !ReadMemory(static_cast<char*>(entity) + 0xA8, &comps, sizeof(comps)))
        return nullptr;
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) {
        void* c = nullptr;
        if (ReadMemory(comps + std::size_t{i} * 8, &c, sizeof(c)) && c && IsA(c, decorated)) return c;
    }
    return nullptr;
}

std::string PartSignature(void* entity) {
    std::string s = entity ? ClassName(entity) : "";
    std::uint32_t n = 0;
    const char* comps = nullptr;
    if (!entity || !ReadMemory(static_cast<char*>(entity) + 0xA0, &n, sizeof(n)) ||
        !ReadMemory(static_cast<char*>(entity) + 0xA8, &comps, sizeof(comps)))
        return s;
    for (std::uint32_t i = 0; comps && i < n && i < 256; ++i) {
        void* c = nullptr;
        ReadMemory(comps + std::size_t{i} * 8, &c, sizeof(c));
        s += '|';
        s += c ? ClassName(c) : "-";
    }
    return s;
}

namespace {
void CollectChildEntities(void* e, int depth, std::vector<void*>& out) {
    void* c = nullptr;
    ReadMemory(static_cast<char*>(e) + 0x88, &c, sizeof(c));
    for (int n = 0; c && n < 128 && out.size() < 256 && depth < 6; ++n) {
        out.push_back(c);
        CollectChildEntities(c, depth + 1, out);
        void* next = nullptr;
        ReadMemory(static_cast<char*>(c) + 0x90, &next, sizeof(next));
        c = next;
    }
}
}  // namespace

std::vector<void*> ChildEntities(void* entity) {
    std::vector<void*> out;
    if (entity) CollectChildEntities(entity, 0, out);
    return out;
}

GameState ReadGameState() {
    GameState s;
    char* gs = nullptr;
    if (!g_addr.game_state_global || !ReadPointer(g_addr.game_state_global, reinterpret_cast<void**>(&gs)) || !gs)
        return s;
    std::uint64_t w[4] = {};
    if (!ReadMemory(gs + 0x160, w, sizeof(w))) return s;
    s.known = true;
    s.lo = w[0] | w[2];
    s.hi = w[1] | w[3];
    constexpr std::uint64_t kCut = 1ull << 6 | 1ull << 7 | 1ull << 19 | 1ull << 20 | 1ull << 21;
    constexpr std::uint64_t kLoad = 1ull << 13 | 1ull << 24 | 1ull << 28 | 1ull << 31 | 1ull << 40;
    s.cutscene = (s.lo & kCut) != 0;
    s.loading = (s.lo & kLoad) != 0 || (s.hi & (1ull << 3)) != 0;
    char* gm = nullptr;
    if (g_addr.game_module_global && ReadPointer(g_addr.game_module_global, reinterpret_cast<void**>(&gm)) && gm) {
        std::uint8_t b[2] = {};
        std::uint32_t pending = 0;
        ReadMemory(gm + 0xB88, b, 2);
        ReadMemory(gm + 0x4CC, &pending, 4);
        s.loading |= b[0] || b[1] || pending;
    }
    return s;
}

bool GetWorldTransform(void* entity, WorldTransform* out) {
    if (g_faulted || !g_addr.entity_get_world_transform || !entity) return false;
    if (!CallGetWorldTransform(g_addr.entity_get_world_transform, entity, out)) {
        g_faulted = true;
        LOG("[game] fault reading an entity transform: player features off");
        return false;
    }
    return true;
}

}  // namespace ds2coop::game
