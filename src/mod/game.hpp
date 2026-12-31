// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: the throw addresses. Details: THIRD-PARTY-NOTICES.txt.
#pragma once
// Everything the mod uses inside the game exe, found by pattern at start-up (scan.hpp). A feature whose addresses
// are missing stays off: a game update then turns features off instead of crashing the game.
//
// Add an entry: a field here and a row in game.cpp's table, with the pattern made unique in the exe's code
// (tools/ghidra/MakePatterns.java; docs/reverse-engineering.md has the evidence for each).
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ds2coop::game {

// Decima's WorldTransform: world position in doubles, then a 3x3 rotation (three column vectors).
struct WorldTransform {
    double pos[3];
    float rot[9];
    std::uint32_t pad;
};
static_assert(sizeof(WorldTransform) == 64);

struct Addresses {
    void* skip_check = nullptr;
    void* scene_pause_update = nullptr;  // (DSUIDemoPauseMenu*) the scene's pause menu, each frame: 0x1507330
    void* scene_pause_record = nullptr;  // () its record, u8 +0x28 the way the skip fades: 0x15060A0
    void* skip_return = nullptr;
    void* scene_network_update = nullptr;  // (SequenceNetworkInstance*) each frame: starts the network's next scene: 0x48A150
    void* scene_jump = nullptr;            // (sequence, frame or -1: its end, u8) a scene jumps there: 0x3F8480
    void* camera_transform = nullptr;  // (WorldTransform* out, Player*): 0x2680D0
    void* outline_draw = nullptr;  // the outline of one part of a model, one of 3 passes: (?, ?, outline*, pass, part*, ?) (0x2213500)
    void* outline_add = nullptr;  // DSOutlineEffectComponent* (Entity*, its resource): 0xB44920
    void* entity_remove_component = nullptr;  // (Entity*, component, bool): 0x1360C0
    void* outline_config_global = nullptr;  // [+0x18] = DSBaggageOutlineConfig (docs/re/scan-cargo.md)
    void* camera_hfov = nullptr;       // float (Player*), degrees: 0x255060
    void* entity_hp = nullptr;
    void* entity_max_hp = nullptr;
    // Optional, read-only combat observations (#55, #56).
    void* probe_throw_create = nullptr;
    // Throws (docs/re/throws.md; addresses as Stranded Together 2 v0.3.0 names them, checked in our exe).
    void* throw_world = nullptr;            // the world global (World*): +0x4AB0 / +0x4B68 equal = no room for a throwable
    void* throw_missile_create = nullptr;   // DSThrowable* (params of 0x414 bytes): 0x1FF1C50
    void* throw_params_init = nullptr;      // (params*): 0xBBAAE0
    void* throw_params_fill = nullptr;      // (params*, Entity* thrower, u16 weapon, u64 0, u16 ammo): 0x1FF1640
    void* weapon_param_by_id = nullptr;     // DSWeaponParameter* (void*, u16) or null: 0x1FBEA10
    void* ammo_param_by_id = nullptr;       // DSAmmoParameter* (void*, u16) or null: 0x1FBEA60
    void* projectile_param_by_id = nullptr; // DSProjectileParameter* (void*, u16) or null: 0x1FBEAB0
    void* projectile_resource = nullptr;    // its EntityResource* or null (not loaded): 0x1FC71B0
    void* throw_explode = nullptr;          // (DSThrowable*): goes off where it is: 0x1FEE810
    void* throw_reset = nullptr;            // (DSThrowable*): taken away without a bang: 0x1FF1040
    void* explosive_area_attack = nullptr;  // (behaviour*): the bang's damage; +0x50 the throwable, +0xD0 done: 0x2030850
    void* range_area_add = nullptr;         // i32 (context*, AreaParams*): gas, electricity...: 0x1EC0240
    void* smoke_area_add = nullptr;         // i32 (context*, AreaParams*): smoke and blood clouds: 0x1EC1FD0
    void* area_make_attacker = nullptr;     // Entity* (void*): the helper entity an area attacks as: 0x1FBE310
    void* world_damage = nullptr;           // (World*, Entity* victim, const DamageParams*): all damage by events: 0x6FD570
    void* entity_from_guid = nullptr;       // Entity* (void*, const GUID*) or null, under the shared lock: 0x178320
    void* probe_blast_blood = nullptr;
    void* probe_blast_smoke = nullptr;
    void* probe_blast_slip = nullptr;
    void* probe_blast_tranq = nullptr;
    void* probe_blast_gas = nullptr;
    void* probe_blast_multi = nullptr;
    void* probe_combo = nullptr;
    void* probe_glove_combo = nullptr;
    void* probe_kick = nullptr;
    void* probe_tackle = nullptr;
    void* probe_baggage_punch = nullptr;
    void* probe_melee_weapon = nullptr;
    void* probe_rider_kick = nullptr;
    void* probe_back_attack = nullptr;
    void* probe_bandit_apply = nullptr;
    void* probe_hit_reaction = nullptr;
    void* probe_blood_tick = nullptr;
    // Nixxes' PC layer (nx::), the same code whatever the store:
    void* low_latency_set_marker = nullptr;  // NxLowLatencyImpl vtable +0x10: (this, int marker, FrameToken*)
    // Decima game code:
    void* player_get_local = nullptr;            // Player* Player::GetLocalPlayer(int index): 0 = the local player
    void* entity_get_world_transform = nullptr;  // WorldTransform* (WorldTransform* out, Entity*): copies it under the entity's lock
    void* entity_set_resource = nullptr;         // Entity::SetResource (vfunc +0x28): (Entity*, EntityResource*), at creation
    void* rtti_alloc = nullptr;                  // void* (const RTTI* engine type): allocates an object of that type (not zeroed)
    void* player_game_ctor = nullptr;            // PlayerGame ctor (PlayerGame*, owner): owner = the local Player's +0x30
    void* player_set_entity = nullptr;           // Player::SetEntity (Player*, Entity*), not virtual: Player+0x48, Entity+0x338
    void* entity_build_components = nullptr;     // (Entity*, ...): makes the components, sends MsgEntityInit (spawn 0x16C450)
    void* pose_to_slot = nullptr;                // (pose, slot): the finished local pose into a SkinnedModel's slot
    void* ext_anim_get_pose = nullptr;           // ExternalAnimationComponent's MsgGetAnimatedPose handler (comp, msg)
    void* pose_copy_from_source = nullptr;       // (pose*, source*): copies a pose source's joints into a pose
    void* skinned_model_update = nullptr;        // SkinnedModel.MsgEntityUpdate (model, msg): dt at msg+0x1C
    void* player_post_spawn = nullptr;           // DSPlayerEntity's MsgPostSpawnPlayerCharacter handler (DSPlayerEntity*, msg)
    void* player_backpack_set = nullptr;         // (?, Entity* backpack or null): the global player state's backpack (0xD84ED0)
    // The play-session logger's (trace.cpp; docs/re/cargo-menu.md, docs/re/cargo-world-and-pause.md)
    void* menu_session = nullptr;                // BeginBaggageMenuSession (u8 situation, u8 flag, ...) (0x11E30B0)
    void* menu_apply_move = nullptr;             // the cargo menu's move (work object, u8 flag) (0x11E65C0)
    void* destructibility_die = nullptr;         // Destructibility's MsgEntityDie handler (self, msg) (0x1D5770)
    // DSWeatherManager script natives (docs/re/weather.md): the manager global is read from reset_forecast's first
    // instruction (mov rax,[rip+disp]).
    void* player_creatures = nullptr;            // the update of the chiral creatures that are on you; +0xE: mov rsi,[rip+their list]
    void* destructibility_damage = nullptr;      // Destructibility MsgDamage worker (this, msg): 0x1CA210 (#9)
    void* quake_start = nullptr;                 // StartEarthquake native (const GGUUID*, bool): 0x1EA21A0 (#14)
    void* sandstorm_query = nullptr;             // DSWeatherManager_sIsInSandStormWeather () -> bool: 0x1EFB8F0 (#44)
    void* decoy_holo_ctor = nullptr;             // DSThrowableDecoyHologramDeviceBehaviorComponent ctor (?, obj): 0x2021FC0 (#50)
    void* stealth_holo_ctor = nullptr;           // DSThrowableStealthHologramDeviceBehaviorComponent ctor (?, obj): 0x1FCADD0 (#50)
    void* hologram_project = nullptr;            // hologram device component: makes its hologram (component*): 0x20339C0 (docs/re/decoy-sync.md)
    void* object_by_guid = nullptr;              // the loaded object with this GUID, or null (unused, const GUID*): 0x26DB800
    // Player action states: each state's own entry function (vtable slot 11, set-up of the state; docs/re/player-actions.md).
    void* act_strike = nullptr;                  // DSPlayerMartialArtsStrikeState (vtable 0x324DDD0): 0x108A0E0 (#55)
    void* act_kick = nullptr;                    // DSPlayerMartialArtsKickState (0x324DFA0): 0x1088F00 (#55)
    void* act_throw = nullptr;                   // DSPlayerMartialArtsThrowState (0x324D778): 0x108B4B0 (#55)
    void* act_grab_throw = nullptr;              // DSPlayerInteractiveMartialArtsThrowState (0x3252488): 0x10EA880 (#55)
    void* act_aed_revive = nullptr;              // DSPlayerAedReviveState (0x324FDC0): 0x10AF4A0 (#57)
    void* act_rescue = nullptr;                  // DSPlayerInteractiveRescueState (0x324B080): 0x1031890 (#57)
    void* act_death = nullptr;                   // DSPlayerDeathState (0x324F4A0): 0x10BAE00 (#57)
    void* knockout_update = nullptr;             // DSPlayerUnConsciousState (vtable 0x3264908) slot 14, (state*, f32 dt): 0x10C5A40 (rescue-window.md)
    void* knockout_taken = nullptr;              // (damage plugin*, u8* kind, int* sub) -> bool, takes a knocked-out player away here: 0xFC5BD0
    void* life_set = nullptr;                    // (life component*, f32 health, int, int, u16 cause, u64* attacker): 0xE6B970 (rescue-window.md)
    void* death_update = nullptr;                // DSPlayerDeathState (vtable 0x3263F00) slot 14, (state*, f32 dt): 0x10C7CF0
    void* death_ends = nullptr;                  // the same, slot 15, (state*): 0x10C8000
    void* act_drag = nullptr;                    // DSPlayerInteractiveDragState (0x3252740): 0x10E14F0 (#57)
    void* blood_explosive_ctor = nullptr;        // DSBloodExplosiveBehaviorComponent ctor (?, obj): 0x1FBE990 (#56)
    void* water_step = nullptr;
    void* fire_step = nullptr;
    void* hazard_condition = nullptr;
    void* fire_start_return = nullptr;
    void* fire_second_return = nullptr;
    void* water_return = nullptr;
    void* water_manager = nullptr;
    void* native_wear = nullptr;
    void* flood_wear_return = nullptr;
    void* slide_step = nullptr;
    void* slide_velocity = nullptr;
    void* fire_cycle = nullptr;
    void* fire_cycle_return = nullptr;
    void* flooding_check = nullptr;              // builds MsgDSConstructionFlooding (twice): 0x12749F0 (#52)
    void* damage_area_deal = nullptr;            // sends MsgDamageAreaDealtDamage: 0x9DA2C0 (#51)
    void* burning_shader_ctor = nullptr;         // DSGimmickBurningShaderComponent ctor (?, obj): 0x1E24C20 (#51)
    void* wind_volume_ctor = nullptr;            // DSWindVolume ctor (?, obj): 0x1EF4310 (#54)
    void* switch_character = nullptr;            // SwitchPlayerCharacter (PlayerGame*, GUID*): 0x750EF0 (#58)
    void* player_list_global = nullptr;          // the player manager (0x619BC40, a pointer): its list +0x40, count +0x38
    void* levitate_request = nullptr;            // DSPlayerSystem RequestLevitateControl_NeilBattle (): 0xD8B310 (#59)
    void* levitate_request3 = nullptr;           // ... RequestLevitateControl_NeilBattle_Battle3 (): 0xD8B400 (#59)
    void* levitate_cancel = nullptr;             // ... CancelLevitateControl_NeilBattle (): 0xD8B390 (#59)
    void* magellan_warp_inside = nullptr;        // MagellanRequestPlayerWarpInside () script function: 0xBC1A80
    void* player_manager_add = nullptr;          // PlayerManagerGame::AddPlayer (mgr, Player*): 0x7528C0 (docs/re/remote-players.md)
    void* player_manager_remove = nullptr;       // PlayerManagerGame::RemovePlayer (mgr, Player*): 0x752B40
    void* construction_register = nullptr;       // DSConstructionManager add (mgr, obj): 0x1257120 (#30, #15)
    void* construction_make = nullptr;           // (?, u8 kind): allocates and constructs a construction object (0x124F400)
    void* construction_init = nullptr;           // (obj, const WorldTransform*, u8 owner, int id or -1); its [rip] at +0x12 is the manager global (0x12CD1F0)
    void* skip_request = nullptr;                // u8: 1 while a scene's skip is asked for, read by the next scene that can be skipped: 0x619B9E2 (#99)
    void* construction_remove = nullptr;         // RemoveConstructionByPlayer (u32 id): 0x12CDF20 (#15)
    void* online_sign_in = nullptr;              // DSNetLoginManager: every sign-in starts here (mgr, bool): 0xB832B0
    void* network_error_update = nullptr;        // DSUINetworkErrorController's update (this, float dt): 0x145BCA0
    void* field_rope_refresh = nullptr;          // DSFieldRope (this): its length and ends from the physics rope: 0x12DFE90
    void* field_rope_start = nullptr;            // DSFieldRope (this): starts its physics rope: 0x12EBFD0
    void* field_rope_points = nullptr;           // DSFieldRope (this, f32* out): its points from the physics rope: 0x12DF980
    void* online_can_sign_in = nullptr;          // the menu's check () -> bool: 0x14C9580
    void* construction_fill = nullptr;           // a structure's own part of its save record (component, record 0x190, out): 0x1273F90
    void* road_is_complete = nullptr;            // holds the road manager's global (0x1EC3D20), log only (docs/re/world-features.md #45)
    void* construction_cost = nullptr;           // what the levels up to n cost in all (config, n, kind, sub, i32[6] out): 0x1286180
    void* construction_save_one = nullptr;       // the save's writer of one structure (ctx, record 0x190, component or null, buffer): 0x12508B0
    void* construction_appear = nullptr;       // (component): its entity came; picks what it shows or prints with (0x1278D70)
    void* construction_appear_next = nullptr;  // the first call in there after that choice (0x1282B80)
    void* mission_tell = nullptr;                // (missions, message*, i32 0): tells the running missions (0x139D860)
    void* point_notify_vtable = nullptr;         // MsgMissionDeliveryPointNotify (0x326A8D0)
    void* qpid_global = nullptr;                 // the network area manager's holder: manager = [[it]] (0x619C388)
    void* qpid_by_id = nullptr;                  // (manager, u32 id): the area's 0xF0-byte entry or null (0xC6B050)
    void* qpid_state_by_id = nullptr;            // (u32 id, u8 state 0..2): the script's ChangeQpidStateByID (0xC6F340)
    void* qpid_bandwidth_by_id = nullptr;        // (u32 id, u8 level 0..5): ChangeQpidBandwidthLevelByID (0xC6F3D0)
    void* qpid_unlock = nullptr;                 // (unused, u32 id): the blueprints that come with an area, CheckUnlockByQpid (0xB718D0)
    void* qpid_level_up_event = nullptr;         // () -> bool: did the open terminal connect an area (0x13AFC30)
    void* construction_take_down = nullptr;      // (component, u8 reason, u8, u8): a structure is taken away; reason 1 = by the player (0x1272F00)
    void* construction_pass = nullptr;           // walks the manager's own list, clears mgr+0x751: 0x125A2A0 (#30)
    void* paint_wash = nullptr;                  // DSPlayerMeshPaintComponent wash (comp, sphere, type, u8): 0xEB3A80 (#16)
    void* quake_play = nullptr;                  // DSEarthquake vtable 0x33873C8 +8 (this, const GGUUID*, bool): 0x1E17C30 (#14)
    void* quake_start_far = nullptr;             // StartFarEarthquake's worker (const GGUUID*): 0x1E95AB0 (#14)
    void* weather_sample = nullptr;             // (manager, float[4] result, float[4] mutable map coordinates)
    void* weather_reset_forecast = nullptr;      // ResetForecastTime (u8): 0x1EFBB00
    void* scene_can_start = nullptr;             // script CanStartCutscene () -> bool: 0x13A48E0 (party-vote.md 12-22)
    void* scene_sequence_start = nullptr;        // SequenceNetworkInstance start (instance, ?): 0x48B670 (party-vote.md 12-22)
    void* scene_start_by_key = nullptr;          // script StartSequenceNetworkWithUUID (const GGUUID*): 0x49D4B0 (play-scene.md)
    void* scene_manager = nullptr;               // the global that holds the scene manager: 0x619BD00 (play-scene.md)
    void* scene_stop = nullptr;                  // script Stop (instance), nothing when it does not run: 0x49D950 (play-scene.md)
    void* weather_set_forecast_direct = nullptr; // SetForecastTypeOfRegionDirect (u8 region, u8 type): 0x1EFBB70
    void* weather_set_forecast = nullptr;        // SetForecastTypeOfRegion (body 0x1EEDAB0)
    void* weather_set_direct_type = nullptr;     // SetDirectWeatherTypeOfRegion (body 0x1EEDCD0, 9 int args)
    void* weather_set_direct_ex = nullptr;       // SetForecastTypeOfRegionDirectEx (body 0x1EEDBE0)
    void* weather_region_of_player = nullptr;    // GetWeatherRegionIndexForPlayerPosition () (body 0x1EEDE20)
    // Structures (docs/re/structures.md): script natives of ConstructionExportedFunctions.
    void* construction_collect = nullptr;  // CollectConstructionsInRadius (Array<u32>* out, u8 filter, const double3* pos, float radius) (0x12CD7F0)
    void* construction_entity = nullptr;   // GetEntityByConstructionID (u32 id, Entity** out) (0x12CE4F0)
    void* engine_free = nullptr;           // the engine heap's free (void* p, u32 bytes): frees the collector's array (0xB69A0)
    void* baggage_range_query = nullptr;   // (mgr, Baggage*[] out (count i32 +0x12000), u16 area, const double3* center, f32 radius, f32, u32 flags, u8) (0x11CE200, docs/re/floor-cargo.md)
    void* ladder_start = nullptr;       // DSLadder: falls if it is this player's and new, else lies still (0x12E73B0)
    void* signboard_request = nullptr;  // (unused, const Request*): queues a sign; takes the manager's lock (0x1294750)
    void* signboard_remove = nullptr;   // (unused, DSSignboardInfo*, bool, bool): takes a sign away (0x12947B0)
    void* signboard_create_batch = nullptr;  // DSSignboardManager: makes the queued sign requests (mgr) (0x129B120, docs/re/signs.md)
    void* bullet_add = nullptr;                  // DSBulletSystem: queue one bullet (?, const params* 0x120 bytes) (0x1FA81B0)
    void* bullet_make = nullptr;                 // the bullet record's constructor (record* 0x120 bytes) (0x1FA22B0)
    void* ref_link = nullptr;                    // links a 0x20-byte object reference to the object its +0 points at (0x2064000)
    void* ref_release = nullptr;                 // releases a 0x20-byte object reference (ref*), the record's +0x08/+0x28/+0x48 (0x2064080)
    void* ground_search = nullptr;               // the ground nearest a point, 2 m up or down (humanoid entity, WorldTransform* out, const* in) (0x7EA8C0)
    void* effect_call = nullptr;                 // plays an effect of the entity's own list (entity, const char* name) (0x33B810)
    void* effect_play_index = nullptr;           // (collection, index, only_if_idle) -> bool
    void* effect_stop_index = nullptr;           // (collection, index)
    void* component_add = nullptr;               // makes a component on an entity (entity, component resource, uuid*)
    void* component_bind = nullptr;              // ties its message handlers to it (table, the entity's handlers, component, its resource)
    void* pad_read = nullptr;                    // fills the button list (unused, int pad, state*), a byte per button from +0x20 (0x213BE10)
    void* effect_stop = nullptr;                 // and ends it (0x33B8D0)
    void* gun_case_build = nullptr;              // the draw-a-gun state: makes the gun's case, handle and pieces (state*, u8 size) (0x112E850)
    void* part_let_go = nullptr;                 // a part pinned to a joint falls free (part*) (0x1CB06D0)
    void* part_push = nullptr;                   // pushes a freed part (part*, vec4* velocity, world position*) (0x1CB0830)
    void* spray_stop = nullptr;                  // DSSprayBehaviorComponent: stops its looping spray effect (comp) (0x1FE9FD0)
    void* weapon_fire_request = nullptr;         // RangedWeaponMode's MsgRequestWeaponFire handler (self, msg) (0x8EA590)
    void* time_of_day_glide = nullptr;           // the hour runs forward to float hour in float seconds, as after a rest (0x74D370)
    void* time_of_day_set = nullptr;             // Game_SetTimeOfDayTimeOnly(float hour): keeps the day (0x74D390)
    void* music_current = nullptr;               // the music player's song number now (0xC18AA0)
    void* music_global = nullptr;                // the music player's manager* (0x623E630)
    void* music_play = nullptr;                  // starts an entry of its list (manager, entry) (0xC155C0)
    void* music_pause = nullptr;                 // (manager) (0xC157C0)
    void* music_resume = nullptr;                // (manager) (0xC15960)
    void* music_stop = nullptr;                  // (manager, int -1) (0xC15AF0)
    void* music_seconds = nullptr;               // seconds of the song played (manager) (0xC17C80)
    void* menu_can_apply_move = nullptr;         // its check, asked before it (work object) -> bool (0x11E6420)
    void* pickup_action = nullptr;               // DSPlayerPickupActionPlugin (plugin, u32 action, Result*) (0xFEE430)
    void* baggage_move_into = nullptr;           // (slot, Baggage*, u8): into a slot from wherever it is (0x1187E50)
    void* baggage_first_pick = nullptr;          // (Baggage*, u8 4, i32 -1): order booking + "PickBaggage" (0x12225E0)
    void* player_notify_vtable = nullptr;        // MsgMissionPlayerNotify (0x321E3B8)
    void* order_all_picked = nullptr;            // script: were all pieces of (order) picked up (0x139EEF0)
    void* order_some_picked = nullptr;           // script: were i32 n pieces of (order) picked up (0x139EFD0)
    void* baggage_extract = nullptr;             // script: ExtractBaggageInfo(piece id, 26 out pointers) (0x11F86A0)
    void* baggage_request = nullptr;             // (manager, u64* out id, request): a new baggage, made next update (0x11B9B10)
    void* baggage_consume = nullptr;             // (Baggage*, float, float): delivered / used up (0x1229ED0)
    void* delivery_put = nullptr;                // PutBaggageInDeliveryPoint's executor (0x13C9950)
    void* delivery_list_build = nullptr;         // the terminal's hand-in list builder (0x13C8D20): (_, terminal id, list,
                                                 // opts, u8, u8); the top menu fills [delivery_menu_global]+8
    void* delivery_list_clear = nullptr;         // clears a hand-in list (0x13C89D0, the Put command's Fix)
    void* delivery_menu_global = nullptr;        // the global holding the hand-in menu state (0x619C7D0): +8 its list
    void* delivery_put_do = nullptr;             // the Put command's Do (0x13CF160): hands in [0x619C7D0]+8, then queues
                                                 // the missions' updates; its arguments are not read
    void* delivery_shelve = nullptr;             // 0x13D0260: puts the ids the hand-in left in [0x619C7D0]+0x28 on the
                                                 // delivered shelf (slot 51) and clears that list
    void* mission_deliver = nullptr;             // the mission side of a delivery (missions, list, float, ?, u8, u8) (0x14077D0)
    void* mission_notify = nullptr;              // MsgMissionBaggageNotify sender (?, {Baggage*, u32 event}) (0x11CBAE0)
    void* game_pause_set = nullptr;              // MenuModule_PauseGame's (game module, bool) (0x707290)
    // OdradekArmStateUseSensor::Enter(state) (0xDD1A00): aims the scan (arm+0x280 target) with the pad-0 camera.
    void* use_sensor_enter = nullptr;
    // The scan launcher (DSOdradekBodyComponent, kind u8, ?, transform*, direction*, range float) (0xDDA540): it
    // writes the one global scan record [0x619C678] (+0x28 active .. +0xA8; +0x98 time, +0xA4 count) that the
    // local player's scanner HUD and cooldown read, whichever Odradek scanned (docs/re/copy-scan-direction.md).
    void* scan_launch = nullptr;
    void* hud_status_update = nullptr;  // fills the HUD's numbers each frame (owner, dt); +0x4FC of them: the running scan (0xE4B530)
    void* art_value_add = nullptr;  // (art parts, name hash*, value, kind, part hash*): sets a model's light colour and the like, adding it if none is (0x33B0C0)
    void* odradek_colour = nullptr;  // (DSOdradekBodyComponent): writes the head's light colour, on its state changes (0xDD6A80)
    void* manual_light_update = nullptr;  // the Odradek flashlight state's update (state): aims the light with the local camera (0xDD4200)
    // Orders (docs/re/orders-and-handout.md): ReservedStartMission Do (cmd, ctx) 0x13E4CA0, RequestStartMission
    // (ctrl, instance, params) 0x13E3F50, and the mission system global [0x619C7B8] (+0x10 its start controller).
    void* reserved_start_do = nullptr;
    void* request_start_mission = nullptr;
    void* mission_system_global = nullptr;
    // The partner's weapons on the body (docs/re/partner-weapons.md).
    void* weapon_create_by_id = nullptr;  // (u16 weapon id, const WorldTransform*) -> DSWeaponEntity*, made now (0x1F9AA90)
    void* weapon_holster = nullptr;  // (DSBackpackComponent*, weapon): hangs it on the backpack (0xF358C0); only its backpack branch is safe on the body
    void* ds_notify_vtable = nullptr;  // MsgDsNotify (0x31D8C00): {vtable, +8 handled u8, +0x10 id u32, +0x18 16 bytes}
    void* item_colour = nullptr;       // (inventory, item id): a hat's or glasses' chosen colour, a float (0xE9B620)
    void* equip_attach_helper = nullptr;  // (equipment, helper16*, parent, helper16*, mat4*, int): attaches it to a parent's helper (0x1DD6E20)
    void* equip_set_anim = nullptr;  // (equipment, int index, u8, u8, u8): its animation (5 = hanging; 0x1DD8220)
    void* equip_set_user = nullptr;  // (equipment, user entity, u8, u8): its user (DSWeaponEntity vtable +0xB8, 0x1DD65B0)
    void* paint_sphere = nullptr;       // DSPlayerMeshPaintComponent: queue a stain brush on a sphere (0xEADB60)
    void* paint_parts = nullptr;        // DSPlayerMeshPaintComponent: list the model parts to paint, clears +0x154 (0xEAF950)
    void* paint_flush = nullptr;        // DSPlayerMeshPaintComponent: paint one pending sphere and update its records (0xEB0410)
    void* component_ready_a = nullptr;  // component readiness checks the paint target needs (0x122B90, 0x122E70)
    void* component_ready_b = nullptr;
    void* player_state_notify = nullptr;  // DSPlayerState::MsgDsNotify (0xE0D670): needs the pad-0 Player (+0x298 -> +0x7508)
    void* entity_update_after = nullptr;  // (entity + 0x230, entity, later, kind 0): `later` is updated after `entity` each frame (0x1B8100)
    void* entity_set_rate = nullptr;  // Entity::SetUpdateFrequency(entity, byte): 0..6 = 7.5, 15, 30, 60, 120, 144, 240 Hz (0x130AC0)
    void* entity_set_visible = nullptr;  // Entity::SetVisible(entity, bool): flag bit 1 and the visibility message (0x133670)
    // Art-parts controllers (entity+0xD8 -> +0x58, 0x30 each; docs/re/hair-and-hidden-parts.md): one mesh of a model.
    void* art_controller_visible = nullptr;  // (controller, bool): +0x2C asked, +0x2D shown, the mesh's switch (0x346C60)
    void* art_controller_shadow = nullptr;   // (controller, bool): +0x2E, its shadow (0x346DF0)
    void* entity_set_flag40 = nullptr;  // (entity, bool): flag bit 40 on it and its children (0x130990)
    // The tutorial logger (v3, docs/re/tutorial-steps.md): fact setters, the menu-result node, the cargo menu close,
    // the open-menu-page node, page results, conditions, menu tutorials; and the menu work global ([0x619C6C0]).
    void* fact_bool_set = nullptr;
    void* fact_int_set = nullptr;
    void* fact_enum_set = nullptr;
    void* menu_result_eval = nullptr;
    void* menu_close = nullptr;
    void* open_page_enter = nullptr;
    void* page_close_result = nullptr;
    void* condition_eval = nullptr;
    void* find_menu_tutorial = nullptr;
    void* node_advance = nullptr;
    void* menu_work_global = nullptr;
    // QueryTriggersAt(pos, world, out array, entity) (0x245C7E0): the per-frame point test of a trigger activator
    // against the CollisionTriggers (docs/re/copy-triggers.md).
    void* query_triggers_at = nullptr;
    // Entity::SetCompartmentShadowFlag (entity, u8 value, u8 recursive) (0x13C060): docs/re/copy-shadow.md.
    void* compartment_shadow_set = nullptr;
    // The delivery glow (docs/re/delivery-glow.md): the game's "start outline" message, built as at 0x11C8EBB.
    void* glow_msg_vtable = nullptr;             // MsgDsBaggageEvent vtable (0x31F51A0)
    void* glow_msg_scale = nullptr;              // its +0x50 value, 1.0f (0x41A9350)
    void* glow_msg_block = nullptr;              // its +0x30..+0x4F, 32 bytes (0x41A9330)
    void* entity_send_msg = nullptr;             // send a message to an entity (Entity*, Msg*, int mode 0) (0x12FE90)
    void* msg_release = nullptr;                 // releases the message's +0x70 part after the sends (0x2064080)
    // Logger v2 (trace=1), docs/re/logger-v2.md.
    void* menu_end = nullptr;                    // EndBaggageMenuSession (ws, u8, u8): the menu's commit (0x11E4C70)
    void* slot_sync = nullptr;                   // SyncSlotFromCopy (real slot, copy slot) (0x118A330)
    void* slot_insert = nullptr;                 // (slot, list): records into a slot (0x1185D50)
    void* slot_detach_list = nullptr;            // (slot, list, u8, drop params) (0x1186F60)
    void* slot_detach_all = nullptr;             // (slot, drop params) (0x11873B0)
    void* baggage_set_transform = nullptr;       // (baggage, WorldTransform*, bool, bool) (0x1225F10)
    void* menu_world_predicate = nullptr;       // 0x703DF0, called by GameModule update
    void* wheel_toggle = nullptr;              // 0x1786800, selector +100 -> SceneCaptureElement
    void* wheel_pause_return = nullptr;        // 0x1786862, after the reason 2 pause
    void* menu_world_return = nullptr;          // 0x70D703
    void* game_time_scale = nullptr;             // GameModule recompute scale (0x70A140)
    void* game_pause = nullptr;                  // GameModule Pause (gm, u8 reason) (0x709F20)
    void* game_unpause = nullptr;                // GameModule Unpause (gm, u8 reason) (0x70A040)
    void* order_event = nullptr;                 // order event queue (list, order, int) (0x13E4380)
    void* order_graded = nullptr;                // (unused, u64 order handle): adds it to the grading page's list (0x13C87F0, party-vote.md)
    void* scene_node_may = nullptr;              // whether a scene node is played now: false = its skip condition is met (0x4A3A50)
    void* shelf_deliver = nullptr;               // delivered baggage onto the shelf's slot 51 (?, baggage) (0x11CB820)
    void* vehicle_saved = nullptr;               // whether a vehicle goes into the save: u8 (vehicle) (0x1F68540)
    void* lifecycle_event = nullptr;             // world lifecycle dispatcher (?, int event 0..8) (0x1EB7E00)
    void* backup_player = nullptr;               // the player's cargo into the backup slot 0x3E (0x11DE7A0)
    void* restore_backup = nullptr;              // the player's cargo back from the backup (0x11DED80)
    void* model_control_skeleton = nullptr;      // ModelControl: (mc, const ItemDef* or null, bool force) wears an exoskeleton (0xEBB5B0)
    void* player_system_global = nullptr;        // [[it]+0x18] DSPlayerSystem: +0x130/+0x140/+0x150 suit light blue/yellow/red Vec4 (0x619C650)
    void* battery_palette_global = nullptr;      // [[it]+0x50]: battery light blue/yellow/red/green Vec4s, 0x10 apart (0x619C2A0)
    void* marker_manager = nullptr;              // the global holding DSMarkerManager* (0x619C330)
    void* marker_remove = nullptr;               // DSMarkerManager: (manager, marker) removes the marker's category block, frees it (0xC2BA30)
    void* baggage_manager = nullptr;             // the global holding DSBaggageManager* (0x619C6D0)
    void* raw_material_system = nullptr;         // the global holding DSRawMaterialSystem* (0x619C220), docs/re/stations-sync.md
    void* station_add = nullptr;                 // (its record, u64[6]): adds materials, without the locked ones, up to the limit (0xB5FE80)
    void* menu_commands = nullptr;               // the global holding DSGameMenuCommandManager* (0x623DF98): the menus' picks (stationstock.cpp)
    void* menu_commands_fix = nullptr;           // (manager, request) -> done: makes every pick final, called again until done (0x398E90)
    void* menu_commands_undo = nullptr;          // (manager, i32 how many stay) -> done: takes the picks back, newest first (0x399160)
    void* baggage_node_qualifies = nullptr;      // DSBaggageManager: (mgr, root node, flags) -> may a carrier search take it (0x11CE0C0)
    void* baggage_register = nullptr;            // DSBaggageManager: (?, BaggageNode*) adds the node and links it by id (0x11CD040)
    void* baggage_release = nullptr;             // (DSBaggageManager*, baggage): puts it in the world's spatial index (0x11CD730)
    void* baggage_unindex = nullptr;             // (DSBaggageManager*, baggage): takes it out of that index (0x11CDA40)
    void* model_control_clear = nullptr;         // DSPlayerModelControlComponent: drops its outfit effect entities (0xEB8020)
    void* model_control_variant = nullptr;       // (ModelControl*, u8 variant): +0x50 / +0x2D03 (0xEB8100)
    void* entity_set_art_parts = nullptr;        // Entity::SetArtParts (Entity*, art parts resource): new [e+0xD8] (0x12F540)
    void* baggage_delete = nullptr;              // (DSBaggageManager*, baggage): the game's "delete this baggage" (0x11B9F40)
    void* baggage_set_parent = nullptr;          // (BaggageNode*, BaggageNode* parent or null): links / unlinks (0x118D130)
    void* component_send = nullptr;              // (component, msg): sends one message to one component (0x13C880)
    void* mover_velocity = nullptr;              // DSPlayerMover vfunc +0xD0: float4* (mover, float4* out), world m/s (0xEBC600)
    void* effect_create = nullptr;               // EffectComponent* (Entity*, EffectComponentResource*): starts it (0x205E60)
    void* effect_end = nullptr;                  // (EffectComponent*) (0x304310)
    void* fall_guard = nullptr;                  // does a stabilizer catch this fall? callers keep rdx, r8 (0xFD5560)
    void* eye_test = nullptr;                    // AIVisualSensor: is this stimulus seen? (0x5582D0)
    void* hear_level = nullptr;                  // DSAIAuralSensor: how loud a stimulus is for it (0x4EEBC0)
    void* close_test = nullptr;                  // DSAIProximitySensor: is the player close? (0x1B79CF0)
    void* weight_sum = nullptr;                  // the weight of all on a carrier (0xDBEED0)
    void* stumble = nullptr;                     // does the player keep their feet at this lean? (0x1120420)
    void* mover_step = nullptr;                  // DSPlayerMover: this frame's way (mover, dt, .., float4* way, ..), swept against the world (0xEC0510)
    void* anim_tag_active = nullptr;             // bool (Entity*, enum): entity vfunc +0xA0 maps it, AnimationManager vfunc +0xD8 (0xDB3470)
    void* anim_flush = nullptr;                  // DSPlayerState's request flush into the graph (state*): [state+0x2B0] the entity (0xDFC430)
    void* collision_layer_table = nullptr;       // the global holding the collision layer-pair bit table (0x61A53B8)
    void* capsule_set_filter = nullptr;          // PhysicsCharacterMoverProxy vfunc +0x260 (proxy, u32 filter, float): 0x2470A30
    void* player_life_global = nullptr;          // the global player-state object (+0x6E8: the player's Life component+0x50)
    void* entity_create = nullptr;               // EntityResource::CreateEntity: a new entity, added to the world
    void* entity_set_parent = nullptr;           // Entity::SetParent (child, parent, 1): how the game hangs a cover or a
                                                 // worn part on its owner (0x12FB30; docs/re/backpack-cover.md)
    void* entity_place = nullptr;                // Entity::PlaceOnWorldTransform(Entity*, const WorldTransform*, bool adjust, u8)
    void* human_is_falling = nullptr;            // IsFalling (Entity*)
    void* boring_points_global = nullptr;        // the places where a spring can be dug, and those dug (0x623EAC8 in 1.10.89, a pointer)
    void* guid_set_add = nullptr;                // (hash set, hash, GUID*) (0x269D90 in 1.10.89)
    void* boring_point_cover = nullptr;          // (manager, DSBoringPointLocator*, dug): what covers it goes or comes (0x124F2B0 in 1.10.89)
    void* fast_travel_start = nullptr;           // DSFastTravelState +8: (state machine, message): starts a trip (0x13C1440 in 1.10.89)
    void* ship_anchor = nullptr;                 // () -> the DSMagellanAnchorPoint row the ship lies at, or null (0xBBDF30 in 1.10.89)
    void* change_area = nullptr;                 // the game's own move to another map: (?, u16 area, u8 reason, const WorldTransform*, u32 -1, u8 0) -> bool (0x709CC0)
    void* area_manager_global = nullptr;         // the global holding the area manager: +0x50 u16 the map you are on, +0xA8 u8 ready
    void* entity_remove = nullptr;               // Entity.Remove script export: (Entity*, bool immediate)
    void* game_state_global = nullptr;           // the global holding DSGameState* (0x619C1B8): +0x160/+0x168 state bits
    void* game_module_global = nullptr;          // the global holding GameModule* (0x619C030): +0xB88/+0xB89/+0x4CC loading
    // Streaming (the suit): the manager's global (StreamingManager*: vtable +0x20 bind (mgr, ref, object, 5), +0x30
    // request (mgr, ref, 1, callback, 0), +0x38 release (mgr, ref), +0x40 priority (mgr, ref, u8)) and StreamingRef
    // helpers, from DSPlayerStreamingControlComponent's update (0xE56C4E request, 0xE569E3 move).
    void* streaming_manager_global = nullptr;    // 0x61C4540
    void* streaming_ref_assign = nullptr;        // (dst, src) (0x26D2FB0)
    void* streaming_ref_is_bound = nullptr;      // (ref) -> bool: requested or loaded (0x158250)
    void* streaming_ref_reset = nullptr;         // (ref) (0x26D2F20)
    void* streaming_entry_get = nullptr;         // StreamingManager find-or-make entry (mgr, ref, path, key) (0x26C79F0)
    void* streaming_request_done = nullptr;      // StreamingManager: a request's file is in, call its callback (mgr, node) (0x26C81D0)
    void* save_write = nullptr;                  // SaveDataSystemPC write job (system, job) -> u8 result, 2 ok (0x2151880)
    void* save_delete = nullptr;                 // SaveDataSystemPC delete job, same (0x2152AE0)
    void* request_load = nullptr;                // SaveGameSystem (sgs, u32 4, u8 type, i8 slot, u8 reason, u8 sub, u8 1, u32 -1) (0x6BA6B0)
    // docs/re/join-leave.md, "A real attach"
    void* start_save = nullptr;                  // SaveGameSystem (sgs, u8 type, i8 slot, u32 1, char 0, String* title, u64 id[2], null, char 3, null) (0x6BB130)
    void* save_exists = nullptr;                 // (self, u8 mask, u8 type, i8 slot, u8) -> bool (0x678450)
    void* reload_last_save = nullptr;            // (float fade, u8 reason): the save in memory, from a running world (0x67B1D0)
    void* return_to_title = nullptr;             // (?, bool preload the newest file, bool unpause) (0x70A100)
    void* save_refusal = nullptr;                // (null, u64* EDSUnsaveReason bits, 0x28 bytes of zeros): only looks (0xB689E0)
    void* save_title_text = nullptr;             // (String*) (0xB65890)
    void* empty_string = nullptr;                // the empty String's text (0x3B34CA0)
    void* save_coordinator_global = nullptr;     // DSSaveCoordinator*: +0x130 i8 a save that waits, +0x220 u8 type and +0x221 i8 slot of the last (0x623E538)
    void* load_flags = nullptr;                  // GameModule (gm, ?) -> u32: what a load still waits for (0x70B260)
    // Cargo shown on the body: display copies from the baggage manager's copy pool (docs, "Carried cargo")
    void* wheel_primary = nullptr;
    void* wheel_equipment = nullptr;
    void* wheel_actions = nullptr;
    void* wheel_data_global = nullptr;
    void* inventory_rearrange = nullptr;         // bool (): an inventory pass over the local player's cargo (0x11E79E0)
    void* baggage_copy_create = nullptr;         // Baggage* (?, const Baggage* src, const WorldTransform*, bool no_entity)
    void* baggage_copy_release = nullptr;        // (mgr, Baggage* copy): back to the copy pool (0x11CCA80)
    void* baggage_make_entity = nullptr;         // (Baggage*): spawns its entity (0x122AB30)
    void* baggage_item_by_name = nullptr;        // DSGameBaggageListItem* (?, u32 name code), null if unknown (0xB6C4C0)
    void* baggage_lookup_c0 = nullptr;           // (Baggage*): fills +0xC0 from its item (0x1224010)
    void* baggage_label_pass = nullptr;          // (mgr, float dt): the cargo labels' per-frame pass (0x11C3B70)
    void* order_piece_marker = nullptr;          // (controller, pos, order entry, Baggage*, i32, u8): adds the order's
                                                 // marker of one of its pieces to the frame's list (0x13E7E80)
    void* carrier_records = nullptr;             // (carrier, list*): appends the carrier's cargo records to a list
                                                 // (count at list+0x12000; 128 callers) (0x1188220)
    void* carrier_records_flagged = nullptr;     // the same for slots with +0x120 bit 2 (0x1188F20)
    void* baggage_lookup_c8 = nullptr;           // (Baggage*): fills +0xC8 from its item (0x1224090)
    void* baggage_volume = nullptr;              // u16 (u8 item+0x4D): Baggage +0xD8 (0x1225E90)
    void* baggage_find_slot = nullptr;           // (node, u8 slot type) -> slot (0x118CEF0)
    void* baggage_list_get = nullptr;            // (list**): a scratch record list, count u32 at +0x12000 (0x122C920)
    void* baggage_slot_insert = nullptr;         // (slot, list*) -> bool: adds the list and re-lays the slot (0x1185D50)
    void* baggage_backpack_layout = nullptr;     // (backpack slot, list*) -> bool: lays its stacks out again (0x11846E0)
    void* baggage_list_free = nullptr;           // (list**) (0x122CAF0)
    void* baggage_attach = nullptr;              // (node, Baggage*, u8 slot type): the slot insert (0x118C530)
    void* baggage_detach = nullptr;              // (slot, Baggage*, 1, const WorldTransform* or null) (0x1185CD0)
    // Shared floor cargo (docs/re/floor-cargo-spec.md, "game_calls"); optional: missing, the floor stays off.
    void* baggage_request_init = nullptr;        // (Request* 0xF0 bytes): the request's defaults, pure (0xABB270)
    // The orders logger (orders.cpp; docs/re/orders-logger.md), all optional: missing, that part is not logged.
    void* event_timer_global = nullptr;          // the global holding the mission event timers (0x619C808)
    void* play_record_global = nullptr;          // the global holding DSPlayRecordManager* (0x619C2E0)
    void* play_record_key32 = nullptr;           // its u32 records' key table (0x3D6CA60, filled at start)
    void* play_record_key64 = nullptr;           // its u64 records' key table (0x3D6FAB0)
    void* result_menu = nullptr;  // 144A830, before the persistent record is copied
    void* order_record = nullptr;                // (map, u64 handle): a finished order's record, for the grading page (0x13AEC20)
    void* order_rows_assign = nullptr;           // (list*, {rows*, count}*): copies its likes rows (0x13BEE40)
    void* facility_add = nullptr;                // (_, facility, instance, result): a delivery's connection points (0xB32C20)
    void* facility_record = nullptr;             // (_, facility): the save's record of it; reads only facility+0x28 (0xB33190)
    // Its stars (docs/re/join-leave.md). The household manager's global is read by facility_level_up.
    void* facility_points = nullptr;             // (_, {i32 points, facility* +8, i16 why +0x10}*): adds to the record's +8 (0x1E14C20)
    void* facility_level_up = nullptr;           // (_, facility): the level its points give, with the notice (0xB34500)
    void* facility_raise = nullptr;              // u8 (manager, facility, u8 results): the same as the results screen does it (0xB34710)
    void* facility_manager_global = nullptr;     // -> the manager: map +0x38 terminal -> facility (0x623E4D8)
    void* likes_manager_global = nullptr;        // -> the likes received: +0x20 in the game, +0x28 online, +0x30/+0x38 only what was added (0x619D628)
    void* set_record_likes = nullptr;            // void (?, u32 record id, u32 likes): what a building's record has from others (0x1E05920)
    void* add_likes = nullptr;                   // (u64 likes[5]): a delivery's likes per category (0xC648D0)
    void* complete_mission = nullptr;            // (_, instance, entry): a mission succeeds (0x138ADB0)
    // The copies' fixes after the three-player test (2026-12-10; static research, each pattern unique in .text):
    void* entity_set_hidden = nullptr;           // Entity::SetHiddenOverride(entity, bool): flag bit 2, which the game's
                                                 // per-frame equipment update does not undo (0x1337A0)
    void* voice_start = nullptr;      // void* (voice job, u8 out[2]): makes and starts a voice line's sound (0x3877B0)
    void* animation_sound = nullptr;  // void (SoundComponent*, MsgAnimationSoundEvent*) (0x1EEBE0)
    void* footstep_event = nullptr;   // void (DSPlayerFootstepImpactComponentRep*, MsgAnimationTextEvent*) (0xE80050)
    void* step_mark = nullptr;          // void (DSPlayerFootstepImpactComponentRep*, mark, entity, u8 part, material) (0xE8EE40)
    void* trail_update = nullptr;       // void (DSRoadDecalManager*): lays the footprints of its paths, one piece a frame (0x1ECA7C0)
    void* trail_path_add = nullptr;     // void (_, u32 id, {i32 count, i32 room, point*}*, u32 seed, i32 type) (0x1ECBA50)
    void* trail_path_remove = nullptr;  // void (_, u32 id) (0x1ECC2C0)
    void* decal_make = nullptr;         // DecalSystem* (13 arguments, footprints.cpp) (0x2254750)
    void* vehicle_wheel_poses = nullptr;  // void (physics instance, positions, rotations): the wheels as drawn (0x246A470)
    void* mover_attach_step = nullptr;       // void (player mover, dt, ctx): works out its place on what it is attached to (0xED2EA0)
    void* vehicle_driving_update = nullptr;  // void (driving object, dt): what the driver's buttons ask, vehicle +0x30 (0x1F4E8B0)
    void* prompt_lines_build = nullptr;   // void (the player's actions): fills the 8 lines of the list of prompts (0xEDE9E0)
    void* prompt_line_text = nullptr;     // String* (drawn line, String* out, int line): a line's words (0x15BD470)
    void* player_keys_step = nullptr;     // void (player, held keys before): what was pressed and let go, one bit per action (0xF689B0)
    void* vehicle_driving_reset = nullptr;  // void (driving object): asks nothing of the vehicle, as when nobody sits in it (0x1F50340)
    void* ride_on_side = nullptr;   // char (state, vehicle): the side you get in from: 0 left, 1 right, 2 front (0xF9B4C0)
    void* ride_off_side = nullptr;  // char (ride plugin): the side you get out to, the same numbers; -1 no room (0x100FF80)
    void* player_write_save = nullptr;  // void (player system, record): your place +0x28 (WorldTransform), vehicle +0x620 (-1 none) into a save (0xD86990)
    void* mover_matrix = nullptr;  // float* (PhysicsCharacterMoverRigidBody*, float out[16]): reads its body +0xD8 unchecked (0x2481AD0)
    void* mission_steps = nullptr;  // void (its queue, list {entry*, i32 count}*, u32 0: now): puts steps of missions on or off (0x13BE130)
    void* section_run = nullptr;   // u8 (order step, u8 on, info*, u8 done): a step of an order begins or ends; +0x10 its resource (0x13BB280)
    void* parts_set_variable = nullptr;      // void (ArtPartsDataComponent*, u32* variable, float[4]*, 1, u32* part, 0 all) (0x33BD40)
    void* parts_replace_textures = nullptr;  // void (null, ArtPartsDataComponent*, parts, node, texture set) (0x349AB0)
    void* parts_restore_textures = nullptr;  // void (null, ArtPartsDataComponent*, parts, node): undoes it (0x349950)
    void* find_object = nullptr;             // object* (null, GUID*): a loaded object, null if not loaded; no reference added (0x26DB800)
    void* look_to_block = nullptr;       // void (look state, [player+0x56D0]): what Sam has on, into the Customize Look page's block (0xEA6830)
    void* look_from_block = nullptr;     // void (look state): the block onto him: pattern, colours, hat, glasses, mask (0xEA6B40)
    void* look_block_pattern = nullptr;  // the pattern in that block, +0x26 (0x436C196)
    void* corpus_global = nullptr;       // holds the corpus' manager (0x623E568)
    void* corpus_unlock = nullptr;       // void (manager, entry, unused, u16 flags): opens an entry with the game's notice; takes its lock (0xB7BC60)
    void* roads_global = nullptr;        // holds the roads' manager (0x623F9F8)
    void* rails_global = nullptr;        // holds the monorails' manager (0x623F9C8)
    void* rail_add_condition = nullptr;  // void (unused, u32 section, float by, 1 all of it): kept within 0..100, and shown (0x1E6DEF0)
    void* vehicle_truck_sound = nullptr;  // void (DSVehicleTruckSound*, dt, vehicle, driving object, truck instance), each frame (0x1F943F0)
    void* truck_weapon_may = nullptr;     // bool (DSVehicleWeaponParts*): the weapon on a truck may work now, asked each frame (0x1F548A0)
    void* truck_weapon_search = nullptr;  // bool (DSVehicleWeaponParts*): it looks for a target and writes it to +0x148, each frame while idle (0x1F55840)
    void* weapon_resource = nullptr;      // EntityResource* (weapon definition*): a weapon's model, null if not loaded (0x1FC8620)
    void* ammo_resource = nullptr;        // EntityResource* (ammo definition*): what is fired, null if not loaded (0x1FC71B0)
    void* hook_update = nullptr;          // void (DSStickyGunBulletEntity*, message): flies, catches, pulls, lays its line (0x1FE4F80)
    void* hook_move = nullptr;            // void (DSStickyGunBulletMover*, float dt): moves it and looks for what it hits (0x1FA05E0)
    void* hook_points = nullptr;          // in its launch: mov edx, 20; lea rcx, [its line]; call: room for the line's points (0x1FE4AC6)
    void* bullet_damage = nullptr;          // void (bullet record*, target, hit, float): a bullet's damage and "hit" messages (0x1FBB350)
    void* bullet_damage_through = nullptr;  // the same in the bullet system's other hit loop (0x1FB8B40)
    void* life_impact = nullptr;  // DSPlayerLifeComponent.MsgAdjustImpactProperties (component, message): may a hit on this player draw its effect (0xE7A610)
    void* player_blow = nullptr;  // bool (attack, Entity* struck, damage, your action part): one thing your blow struck; +0x98 of the damage: where (0xFDE8E0)
    void* sound_msg_vtable = nullptr;  // MsgAnimationSoundEvent (0x3127AD0): +0x10 event id, +0x14 u8 0 play, +0x18 SoundResource*, +0x20 where on the entity
    void* impact_make = nullptr;  // effect* (the effect system, description*): makes the effect of what hit and what was hit, with its sound (0x3BEA60)
    void* swarm_ai_update = nullptr;  // void (DSChiralCreatureAiComponent*, float dt): the target's place first, then the state (0x1B5CF10)
    void* object_of_id = nullptr;     // record* (service*, const u64* content id): 0 is the local player; +0x10 its place, +0x50 / +0x68 its box (0x1CBBAE0)
    // Where only the giant BT asks object_of_id for its target (docs/re/boss-sync.md, section 14).
    void* catcher_threat = nullptr;   // void (DSCatcherThreatComponent*, message): its target, seen or not (0x18D4F90); its helpers follow, to 0x18D6C7E
    void* catcher_attack = nullptr;   // where an attack is aimed (0x18E84A0, and 0x18E8810 behind it)
    void* catcher_facts = nullptr;    // void (DSCatcherComponent*, message): what its AI knows of the target's distance (0x1A06740)
    void* catcher_planner = nullptr;  // DSAIHTNPlannerDaemonCatcher vf+0x50: the target's speed (0x1C17D90)
    void* vehicle_lights = nullptr;       // void (vehicle +0xCF0, dt): headlights and battery lights, each frame (0x1F151A0)
    void* vehicle_manager_global = nullptr;  // -> DSVehicleManager: +0x30 records of 0x110 (+8 id, +0xA0 the vehicle), +0x7950 their count (0x619D690)
    void* animal_manager_global = nullptr;   // -> DSAnimalManager: the living animals and the states kept by content id (0x623F350, docs/re/animals.md)
    void* locate_socket = nullptr;    // (Entity*, 0, const {GUID, float[16]}*, WorldTransform* out) (0x13F280)
    void* facial_play = nullptr;      // bool (ArtPartsDataComponent*, DSFacialAnimationResource*, float blend, float weight): plays a
                                      // facial clip on the entity's face model; 0 if the clip's skeleton is not the face's (0x33A9B0)
    void* sound_owner_flags = nullptr;           // u32 (Entity*, bool): a sound's owner flags (2 "caused by the player",
                                                 // 4 "by its entity", 8 "the local player") (0x1EB8B0)
    void* dollman_link_global = nullptr;         // the global holding the object whose +0x88 / +0xA8 weak links are "the
                                                 // player's Dollman" and its belt (0x619C620)
    void* placement_preview_update = nullptr;  // imaginary mesh update, shared vtable slot +0x88 (0x12D26C0)
    void* strap_removal = nullptr;               // DSDakkoHimoControllerComponent's MsgPrepareForRemoval (0xF32730)
    void* lou_removal = nullptr;                 // DSElevenMonthBBControllerComponent's MsgPrepareForRemoval (0xF32290)
    void* map_board_update = nullptr;            // (board): the map's entries, each entry's object called (0x14E3B20)
    void* pod_visibility = nullptr;              // (component, message): a BB pod part copies the visible bit of the
                                                 // entity at [dollman_link_global]+0x48 (0xF03090)
    void* weak_link_unlink = nullptr;            // void (void** slot) (0x2064080)
    void* weak_link_link = nullptr;              // void (void** slot) (0x2064000)
    void* weak_link_array_shift = nullptr;       // void (unused, entries, to, from, n): moves 0x20-byte weak links (0x2684F0)
    // The label probe (labelprobe.cpp, log only; docs/HANDOFF.md "Porter names")
    void* label_username_lookup = nullptr;  // user-name table lookup (table, const u32* user id) (0x1467950)
    void* label_cargo_porters = nullptr;    // a cargo record's porter names (B, out, out) (0x1473960)
    void* label_cargo_detail = nullptr;     // the cargo detail panel (controller) (0x154C8C0)
    void* mission_by_handle = nullptr;      // an order of this game by its number (missions, u64) (0x1395520)
    void* lost_order_dtor = nullptr;        // only read: its lea at +6 holds DSOfflineLostMissionResource's vtable (0x1371EF0)
    void* label_menu_text = nullptr;        // the menu's other cargo text builder (this, node, r8, r9) (0x155BF20)
    void* cargo_icon = nullptr;             // the logo of a cargo record in the lists (B) (1.10.89: 0x156B980)
    void* label_holo_names = nullptr;       // DSUIHoloName3DHUDLogic vtable slot 10 (this, rdx) (0x1681610)
    // Porter names on the floating cargo labels (porters.cpp; docs/re/cargo-labels.md "The owner row")
    void* net_user_manager = nullptr;       // the global holding DSNetUserManager* (0x619C370)
    void* net_user_find_or_add = nullptr;   // entry* (mgr, const String* account id, bool* added), under its lock (0xC4C410)
    void* net_user_add_ref = nullptr;       // void (int* handle) (0xC4E570)
    void* net_user_release = nullptr;       // void (int* handle) (0xC4E630)
    void* string_from_chars = nullptr;      // String* (String* s, const char* chars, int length) (0xA3C10)
    void* string_assign = nullptr;          // String* (String* dst, const String* src) (0xA3450)
    void* localized_text = nullptr;         // String* (LocalizedTextResource*, String* out) (0x26F04A0)
    void* string_release = nullptr;         // void (String* s) (0xA33B0)
    void* label_owner_row = nullptr;        // bool (?, DSBaggageMarker*): the label shows its owner row (0x163B1F0)
    void* label_owner_handle = nullptr;     // void (DSBaggageMarker*, int* handle): the owner's user handle (0xC03B00)
    void* map_icons_collect = nullptr;           // void (widget): collects all icons anew, HUD or map (0x17C6060, 1.10.89.0 as below)
    void* map_icon_add = nullptr;                // bool (widget, u16 icon, const float4* pos, marker or null, 0, u64 id, u8, u8 priority, u16 as): 0x17CD3E0
    void* map_icon_title = nullptr;              // void (info, String* title, String* second, void**, void**, u8): every icon's title (0x16CBA90)
    void* marker_find = nullptr;                 // DSMarker* (mgr, u8 kind, u64 id): takes no lock (0xC05BA0)
    void* ui_mode_has = nullptr;                 // bool (u8 bit) (0x1469610)
    void* map_data_get = nullptr;                // the map's data: +0x20 mode, +0x24 flags (bit 3 shown), +0x462 area (0x169F9B0)
    void* map_lines_update = nullptr;            // void (component, float dt): your routes into line slots from 0 on (0x18806D0)
    void* map_line_draw = nullptr;               // void (component, int slot, {count, capacity, pieces}*): one route (0x1881240)
    void* info_log_add = nullptr;                // the info log ring's add (ring, String*, ...): 0x1625DC0 (every feed line)
    void* info_log_show = nullptr;               // ShowInfoLogDirect: void (String* text): a line in the left feed (0x14BF770)
    void* toast_add = nullptr;                   // every toast message: int (list*, String* text, int, u8, res*, id*) (0x22D8000)
    void* boss_area_start = nullptr;             // void (const GGUUID* area): starts a BT boss area, if none is on (0x18E1610)
    void* boss_area_ready = nullptr;             // bool (area*): the game's own "may start now" when BTs catch you (0x1A0C9F0)
    void* cp_force_alert = nullptr;              // NpcCP_SetForceAlertCP: void (const GGUUID* cp): the camp to Alert (0x1B9DB80)
    void* bt_hit_prepare = nullptr;              // DSBTDamageComponent vfunc +0x258: void (comp*, DSDamageInfo*), once a hit (0x1A789D0)
    void* damage_queue_add = nullptr;            // appends a damage record to a component's hit queue (0x18B5C30)
    void* damage_info_init = nullptr;            // DSDamageInfo default constructor (0xBAC880)
    void* mule_suspend_vtable = nullptr;        // MsgDSAISuspend
    void* mule_active_vtable = nullptr;         // MsgDSAIActive
    void* gesture_start = nullptr;               // DSNpcGestureComponent: starts an NPC's move: void (comp*, set*, gesture*) (0x18940D0)
    void* skill_teleport = nullptr;              // AISkillDSTeleport vfunc +0x78, each frame: void (skill*, ...); +0x38 -> +0x8 its entity, +0x48 double[3] where to (0x1C53360)
    void* gesture_stop = nullptr;                // the same: stops the move it plays: void (comp*) (0x1895660)
    void* npc_defeat = nullptr;                  // DSNpcDamageComponent vfunc +0x308: void (comp*, DSDamageInfo*) (0x18A1640)
    void* bandit_choke = nullptr;                // DSBanditDamageComponent vfunc +0x530: bool (comp*, bool side): the MULE is choked from now on (0x1A4A4E0)
    void* bandit_let_go = nullptr;               // the same, +0x548: void (comp*): the choke is broken off (0x1A4B5F0)
    void* gazer_manager = nullptr;               // the global holding the pool of gazers (0x619CCE0): +0x20 count, +0x28 live records
    void* npc_receive_hit = nullptr;            // void(DSNpcDamageComponent*, DSDamageInfo*): 0x18B34D0 (docs/re/special-weapons.md)
    void* bola_launch = nullptr;                // void(DSBolaGunBehaviorComponent*, const WorldTransform*): 0x2007520 (the same note)
    void* hunter_manager = nullptr;             // the global holding the hunters' manager: 0x623F530 (docs/re/watchers.md)
    void* catcher_manager = nullptr;             // the same for catchers (0x619CCA8): +0x88 count, +0x90 live records
    void* entity_from_id = nullptr;              // (const u64* id) -> Entity* or null: 0x1774D0
    void* bandit_manager = nullptr;              // the global holding DSBanditManager* (0x619CFC0)
    // How an NPC walks (docs/re/mule-walk.md): its ground mover reads one movement command in these two updates.
    void* npc_mover_update = nullptr;            // DSNpcGroundMover vfunc +0x230: void (mover*, MsgEntityUpdate*) (0x1CA3320)
    void* npc_mover_animated = nullptr;          // DSNpcGroundMover vfunc +0x238: void (mover*, MsgPostAnimationUpdate*) (0x1CA3AB0)
    void* npc_mover_graph = nullptr;             // its animation graph controller's vfunc +0x30 (0x1CABCC0): only compared, never called
    void* npc_mover_matching = nullptr;          // the same of its motion matching controller, the one MULEs have (0x1CB29E0): only compared
    void* ghostmech_manager = nullptr;           // the global holding DSGhostMechManager* (0x619CF90)
    void* collectible_collect = nullptr;         // DSCollectibleManager Collect: float (record*): marks it picked, no item (0x1CFA9C0)
    void* collectible_manager = nullptr;         // the global holding DSCollectibleManager* (0x619D5D0)
    void* collectible_post_update = nullptr;     // its per-frame post-update (0x1D02E60)
    void* collectible_kind = nullptr;            // u8 (record*): cryptobiote kind 0..4, 5 = not one (0x1CFC0D0)
    void* baggage_save_record = nullptr;         // (out 0x1D0, const Baggage*): one record into the save (0x1178570)
    void* baggage_fits = nullptr;                // u8 (list*, slot*, list* going out): 0 it may go in, 3 not that kind, 4 no room (0x12372C0)
    void* baggage_slot_by_type = nullptr;        // slot* (BaggageNode*, u8 slot type): the node and its children, or null (0x118CEF0)
    // The backpack's look (DSBackpackComponent +0x360 applied, +0x2638 wanted; docs, "The backpack")
    void* backpack_init_look = nullptr;          // (block): defaults (0xB3D940)
    void* backpack_copy_look = nullptr;          // (dst, src) (0xB376A0)
    void* backpack_set_wanted = nullptr;         // (vis, block): wanted = block, marks what changed (0xB37580)
    void* backpack_apply = nullptr;              // (vis, float dt, u8 force): rebuilds what changed (0xB39310)
    void* backpack_option_param = nullptr;       // DSBackpackOptionParameter* (?, u8 type), null if none (0xBAA470)
    void* backpack_set_life = nullptr;           // (comp, float life): its timefall wear, rust shown from it (0xF35580)
    void* backpack_option_resource = nullptr;    // (param): its resource if loaded, else null (0xB419A0)
    // The mover its entity gets (docs/re/backpack-drop.md, 1.10.89 RVAs)
    void* backpack_fixed_mover = nullptr;        // (comp): the fixed mover, where the entity is now (0xF3DD50)
    void* backpack_attach_mover = nullptr;       // (comp): the one that hangs it on its parent's back (0xF3DA10)
    void* hood_request = nullptr;                // ModelControl (mc, u32 id, u8 add, u8 instant): hood request list (0xEB9780)
};

// The game versions this mod knows, by the exe's PE timestamp (docs/re/game-1.10.89.md). On another one it stays off.
enum class Build { unknown, v1_0_48, v1_10_89 };
Build GameBuild();
const char* GameVersion();  // "1.0.48", "1.10.89" or "unknown"

// Scans the exe (the process's main module) and logs each entry. Returns how many were found.
bool ResolveOne(const char* name);  // one address before the rest; Resolve then keeps it
int Resolve();
const Addresses& Get();

// Game thread only (the frame tick). The local player's entity, or null (none yet, or the addresses are missing).
void* LocalPlayerEntity();
void* WheelLocalDuringCreation();
void LogWheelPages(const char* event);
void* LocalPlayer();  // the local Player (PlayerGame), or null
// Copies `size` bytes from any address; false if it cannot be read (guarded: only our own code runs).
bool ReadMemory(const void* at, void* out, std::size_t size);
bool WriteMemory(void* at, const void* in, std::size_t size);  // false on a fault
// Whether the object's class is exactly `name` (plain, e.g. "DSPlayerMover": ClassName gives the decorated
// ".?AVDSPlayerMover@@").
bool IsClass(const void* object, const char* name);
// The entity's component whose class name is `class_name` (components: +0xA0 u32 count, +0xA8 array), or null.
void* FindComponent(void* entity, const char* class_name);
// The first component of `entity` that is a `decorated` (RTTI name, derived classes too), or null.
void* FindComponentKindOf(void* entity, const char* decorated);
// Every entity whose components were built since the last call, oldest first; game thread. At most `max`; up to
// 8192 are held between calls (older ones are lost).
int TakeNewNpcs(void** out, int max);
// Game thread: the loaded entity with this id, or null.
void* EntityFromId(std::uint64_t id);
// Game thread: the first entity in the world of this class (RTTI name, derived classes too), or null. Looks at all of them.
void* FindEntityOfClass(const char* decorated);
// How far the game has counted the vehicles of each kind (0x0D to 0x10): the number that the next one gets.
bool NextVehicleNumbers(std::array<std::uint64_t, 4>* out);
// Game thread: `entity` stays visible whatever the game asks, one per slot (0, 1). Null lets go: it is then as the game last asked.
void KeepVisible(int slot, void* entity);

// T-pose characters copying your moves (docs/re/playable-characters.md, "Making T-pose characters move"). A cutscene
// character's pose comes from its ExternalAnimationComponent (MsgGetAnimatedPose 0x318630: the cutscene's pose
// sources copied in with 0x26736E0). A hook on it then copies your own current local pose in, for the followers.
// Game thread, every frame: your SkinnedModel's last finished local pose becomes the source; returns its joints
// (0 if there is none).
int CapturePoseSource(void* local_entity);
// Game thread, each frame: your hands from the wheel onto your thighs, as far as `weight` says (a passenger). 0: the game's own pose.
void SetRestHands(void* entity, float weight);
// Game thread: the entities that copy a player's pose from now on (at most kPoseFollowers; the rest are ignored).
inline constexpr int kPoseFollowers = 12;  // four players and the menu's figure, each with a strap, and a few previews
struct PoseFollow {
    void* entity;
    void* source;  // the player entity it copies: you, or a partner's body
    bool worn;     // on the source: the source takes its bone lengths too, so backpack, cargo and guns sit on it
    void* strap = nullptr;  // this is Lou's strap on a worn character: Sam's own, which it stands for (posescale.hpp, StrapPose)
};
void SetPoseFollowers(const PoseFollow* list, int n);
// How far under its place the character worn by `source` stands (0: on it), and a worn character put there. Any thread.
void SinkFollower(void* source, double metres);
double FollowerSunk(void* source);
bool PlaceFollower(void* entity, void* source);
// The streaming keys first asked for since since_ms (GetTickCount64), oldest first, at most max (the last 1024 kept).
int RecentStreamKeys(unsigned long long since_ms, unsigned char (*out)[16], int max);
// Log only: each time the game binds one of these keys, its caller stack, path and entry; then when that entry gets
// its object, with the requests that completed in the 3 s before (PollStreamWatch, game thread, each frame).
void WatchStreamKeys(const unsigned char (*keys)[16], int n);
void PollStreamWatch();
// A fingerprint of your captured joint rotations (changes as you move), for the log.
float PoseSourceDigest();
void LogFollowerPose(int index, bool worn);
void LogHands();  // what FitLimbs (posescale.hpp) did on a worn character
// Any thread: how many poses were given to followers since the last call, and whether a fault turned it off.
std::uint64_t TakePoseFollowCalls(bool* off);
// Any thread: since the last call, how far worn followers were from their wearers when their pose was given, in our
// updates and in the game's own (a log line's text).
std::string TakeWornGaps();
// Any thread: poses given so far to follower `index` (as passed to SetPoseFollowers).
std::uint64_t PoseFollowHits(int index);
// Game thread: runs the entity's SkinnedModel update once (0x289880, under the entity lock, `dt` seconds), as the
// game would. A made cutscene body is updated only once or twice by the game (test 19:32, as Stranded Together saw
// in DS1), so the followers are updated by us when the game skipped them. False on a busy lock, fault or absent model.
bool ForceModelUpdate(void* entity, float dt);
// Game thread: the game updates the entity on every frame from now on (its update rate, byte +0x22C, set to the fastest).
void UpdateEveryFrame(void* entity);
// Has the game update `later` after `first` within each frame, as it does with gear and the body it hangs on. Call each frame:
// it asks only when the game does not have it yet. The game drops it when either entity goes.
void UpdateAfter(void* first, void* later);
// The pose slot of a SkinnedModel finished last, null if none: this frame's ([+0x230]) once it says so, else the other.
const char* FinishedPose(void* model);
// The body's map and backpack markers are removed and those marker categories point at yours again (a second player
// takes them over; yours, left untracked, is freed but still listed when your character is removed: the load crash).
// Safe to call again: does nothing once the body has none. Game thread.
void TakeBodyMarkers(void* body);
// Reads only: logs the marker manager's player (1) and backpack (0x19) categories (count, start, what the start
// holds) next to your markers, to see after each body's create and removal that they still point at yours.
void LogMarkerCategories(const char* when);
char* BackpackComponentOf(void* player);
// Entity::SetVisible (flag bit 1). False if the address is missing or the call faulted. Game thread.
bool SetEntityVisible(void* entity, bool visible);
// One mesh of a model on or off (its shadow too), the way the game's player model control does it (0xEB8A70). ShadowOnly is not
// "with a shadow": on, a shown mesh draws nothing but its shadow (normally off). Set on by mistake until 2026-12-25.
bool SetArtControllerVisible(void* controller, bool on);
bool SetArtControllerShadowOnly(void* controller, bool on);
// Hangs `child` on `parent` the way the game hangs covers and worn parts (0x12FB30(child, parent, 1)), under the
// parent's lock. Game thread only.
bool SetEntityParent(void* child, void* parent);
bool ClearEntityParent(void* child);  // it hangs on nothing then, and stays where it is
// Pins a rigid part to a helper of `parent` (equip_attach_helper 0x1DD6E20, as the weapons use), under the parent's
// lock. helper and helper2 are 16-byte helper ids, offset a 4x4 matrix. Game thread only.
bool AttachToHelper(void* part, const void* helper, void* parent, const void* helper2, const float* offset);
// Whether the entity's visible flag (bit 1 of +0x98) is set.
bool EntityVisible(const void* entity);
// What kind of part an entity is: its class and its components' classes, in order. The body's child entities are
// made from copies of the local player's child resources (other addresses), so this is how a child of the local
// player is matched with the body's (the n-th of a kind with the n-th of that kind).
std::string PartSignature(void* entity);
// The entity's child entities and theirs (first child +0x88, next sibling +0x90), depth first, at most 256.
std::vector<void*> ChildEntities(void* entity);
// Game thread, each frame: the gear on you sits nearer your body when you wear a smaller character (game.cpp).
void PullWornGear(void* player);
// How the gear sits on a worn character, set live from the co-op menu (castload keeps it per character). Each item goes
// by the body joint nearest it, by the joint's name (kGearGroups).
inline constexpr int kGearGroups = 4;  // back and chest (spine, neck, head), arms and hands, hips, legs and feet
struct GearTuning {
    float pull[kGearGroups] = {-1, -1, -1, -1};  // how far toward the body, 0..1 of the way to the joint; below 0: as measured
    float up[kGearGroups] = {};    // metres up (+) or down
    float back[kGearGroups] = {};  // metres back (+) or forward, along your facing
    float head_up[2] = {}, head_back[2] = {};  // the hat, the glasses: metres from their place on Sam's head
    std::uint8_t switched = 0;  // Sam's things (castload::Piece) that are not as in castload::kKept: the Debug tab's switches
};
void SetGearTuning(const GearTuning& t);  // any thread
GearTuning GetGearTuning();
float MeasuredGearPull();  // what "as measured" is for the character worn now (1 - WidthScale), 0 if none

// The game's state bits (DSGameState +0x160 / +0x168, and the pending +0x170 / +0x178; names from the script enum
// EDSGameStateForScript) and the GameModule's loading fields. Plain reads, every frame.
struct GameState {
    bool known = false;      // the globals were found and set (false at the title / boot)
    std::uint64_t lo = 0, hi = 0;
    bool cutscene = false;   // bits 6, 7 (cutscene), 19, 20, 21 (in-game cutscene / movie)
    bool loading = false;    // bits 13, 24 (loading), 28, 31, 40 (wait for the loading screen), hi bit 3 (title), or
                             // GameModule +0xB88 / +0xB89 / +0x4CC
};
GameState ReadGameState();
inline bool PrivateRoom(const GameState& s) {
    // PrivateRoom, DirectIntoPrivateRoom, StayPrivateRoom.
    return (s.lo & ((1ull << 3) | (1ull << 32) | (1ull << 38))) != 0;
}
// Copies the entity's world transform. False if the address is missing or the game faulted (then it stays off).
bool GetWorldTransform(void* entity, WorldTransform* out);

// Game thread only. Each returns null / false when an address is missing or the call faulted (the game features then
// stay off for the session: a fault inside the engine may leave its state half done).
void* CreateEntity(void* resource, const WorldTransform& at);  // a new entity from the resource, placed at `at`;
                                                               // refuses anything that is not an EntityResource
bool PlaceEntity(void* entity, const WorldTransform& at);
// The map you are on (net::kAreaMexico...), or net::kAreaUnknown.
std::uint16_t CurrentArea();
std::uint8_t AreaReason();  // why you are on it (EDSAreaChangeReason, docs/re/separate-fights.md), 0 when not known
// Asks the game to load map `area` and put you at `at`, as its Plate Gates do (cargo stays on you). Null when the game took it,
// else why not. Game thread, out of loads and scenes.
const char* ChangeArea(std::uint16_t area, const WorldTransform& at);
bool Falling(void* human);  // the game's own script function; false without it
// Keeps an entity's resource loaded (as the suit and the cast loader do): copies its StreamingRef (+0x68) into `ref`
// (a new one, returned, when null) with the game's Assign, requests it, priority 7; null on failure. HeldResource: the
// object a held ref has loaded, or null. Game thread.
void** HoldResource(void** ref, const void* entity);
// A callback object for the StreamingManager's request (vtable +0x30, 0x26C8040: mgr, ref, flag, callback, arg) whose
// methods do nothing. With flag 1 the manager calls callback->vf[1](callback, object, arg) once the file is in
// (0x26C81D0, from 0x26C8D34): a null callback crashed there (test 12-12 22:27). Pass this instead of nullptr.
void* StreamNoOpCallback();
void* HeldResource(void* const* ref);
// immediate: removed inside this call (0x175B50), while the frame's jobs may still use what the entity is part of;
// only for an entity that must not get one more update. Otherwise the engine removes it at its own safe point
// (0x148150), as the game does.
bool RemoveEntity(void* entity, bool immediate);
// Hooks Entity::SetResource to catch the local player's DSPlayerEntityResource when the player is made (install
// before game::EnableAll, at start-up). The entity's own reference to it cannot be trusted (docs: "Creating an entity").
bool InstallResourceWatch();
// Logs ("[visible]") each change of the visible bit on `owner`'s parts, with the game function that made it.
void WatchVisibility(void* owner);
// The partner's bodies set off no trigger (story, fact, area, shelter...): their trigger test finds nothing. One entry
// per body slot (1..3, docs/three-player.md); null clears it. Set it right after the body is made and clear it when
// it goes. Any thread may read it (a small lock-free table: the trigger query runs on job threads).
void IgnoreTriggersFor(int slot, void* entity);

// Which partner body (slot 1..3) the work on this thread is for: puppet.cpp sets it around each body's frame work and
// its create, the removal guard around each removal handler (mute.cpp). The per-body state of the helpers (cargo,
// weapons, backpack, dirt, mirror, outfit, motion) and the baggage tag of a new node follow it. 1 when none is set:
// what the two-player mod always did.
int CurrentBodySlot();
struct BodySlotScope {
    explicit BodySlotScope(int slot);
    ~BodySlotScope();
    BodySlotScope(const BodySlotScope&) = delete;
    BodySlotScope& operator=(const BodySlotScope&) = delete;

private:
    int was_;
};
// The live bodies by slot (any thread reads; the game thread writes). Set when a body is made, cleared when the game
// has removed it (or it was forgotten). SlotOfBody: 0 if it is not one of them.
void RegisterBody(int slot, void* body);
int SlotOfBody(const void* body);
void* BodyInSlot(int slot);
int BodyCount();
// The player's resource caught by the watch (we hold a reference, so it stays valid), or null if none yet.
void* PlayerResource();
// Game thread: when it was not caught (the game made your player before the mod's hooks were in, as on 2026-12-22 00:05),
// take it from your entity's resource ref (entity +0x68 -> entry, +0x20 the loaded resource) and hold it as the watch does.
void* PlayerResourceFrom(void* player);
// The newest entities the watch saw made from a HumanoidResource that is not a player's (NPCs, story characters),
// newest first, at most `max`. Not referenced: one may be gone since, so only guarded reads on them.
int RecentHumans(void** out, int max);
// Route B (docs, "Creating an entity"): a second PlayerGame for the partner's body, never registered as a player
// (not local, no pad, no net player). Ours for the session: never released. Null if anything does not match.
void* CreatePartnerPlayer();
// CreateEntity, giving the new body `player` (Player::SetEntity) once it is placed, before its components start
// (hooks SetResource and entity_build_components), then the post-spawn step the engine's player spawn gives a body.
// Null if the body was not ready (it is removed). Needs InstallResourceWatch. Faults inside are logged and crash the game (see LogFault).
void* CreateEntityForPlayer(void* resource, const WorldTransform& at, void* player);
// The local player's fields in the global player-state object that a second player body's parts overwrite with
// themselves (at init, when added, when removed). Save before such a step, restore after (only what changed is
// written; nothing if the game state object was replaced meanwhile).
// Your inventory ([player+0x56D0], first 0x2000 bytes) and equipment manager ([player+0x5718], 0xD00 bytes), read
// whole; GearDiff logs every 8-byte field that differs between two snapshots (the gear wheel trace, owner 2026-12-14:
// "track what happens in code when a button is pressed").
struct GearSnapshot {
    const char* inv = nullptr;
    const char* eqm = nullptr;
    bool inv_ok = false, eqm_ok = false;
    std::uint8_t inv_bytes[0x2000];
    std::uint8_t eqm_bytes[0xD00];
};
void TakeGearSnapshot(void* player, GearSnapshot* out);
// Logs up to `max_lines` changed fields as "[gear] <what>: inventory +0xOFF a -> b"; returns how many fields changed.
int GearDiff(const GearSnapshot& before, const GearSnapshot& after, const char* what, int max_lines);
struct PlayerSlots {
    void* global = nullptr;
    std::uint8_t bytes[0x168];
    // The Dollman links (dollman_link_global's object +0x88, +0xA8): weak links, put back with the engine's own unlink /
    // link, not a plain write. A body's Dollman parts claim them at init (the "Dollman while urinating on a new game").
    // All six companion links (+0x28..+0xC8 step 0x20): Dollman +0x88, its belt +0xA8, and +0x28/+0x48/+0x68/+0xC8,
    // set by other companion controllers (0xF26700/0xF26440/0xF26640, 0xF8FCF0: the BB and BB pod parts, [I]).
    void* links_object = nullptr;
    void* links[6] = {};
    // The local player's equipment manager ([player+0x5718]): its held item (+0xBB8, +0xBC8, +0xC10) and the count of
    // its item list (+0xCD0, weak links of 32 bytes at +0xCD8). A body's item init (0xEFB668) writes the held item and
    // appends to the list of the player it finds, yours; once the body is gone those links are dead and the game reads
    // them (crash 2026-12-14 13:05:52, DS2.exe+0x11F1D5 from 0xDBC27B, in the private room). Put back as they were.
    char* eqm = nullptr;
    void* eqm_held[3] = {};
    std::int32_t eqm_count = 0;
    GearSnapshot gear;  // your inventory and equipment manager, to log what the body's making changed (gear wheel)
};
bool SavePlayerSlots(PlayerSlots* out);
// While one is alive on a thread, calls the partner's body makes into the global player state that are not done
// through plain fields (the backpack registration, 0xD84ED0) are ignored: around its create and its removal handlers.
bool InPartnerScope();  // on this thread
struct PartnerScope {
    PartnerScope();
    ~PartnerScope();
    PartnerScope(const PartnerScope&) = delete;
    PartnerScope& operator=(const PartnerScope&) = delete;
};
// Around the body's removal handlers only (GuardedRemoval, mute.cpp): what its carriers drop then is "at removal",
// whoever started the removal (F9, or the game itself at a reload or region change).
bool InRemovalScope();  // on this thread
struct RemovalScope {
    RemovalScope();
    ~RemovalScope();
    RemovalScope(const RemovalScope&) = delete;
    RemovalScope& operator=(const RemovalScope&) = delete;
};
void RestorePlayerSlots(const PlayerSlots& saved, const char* when);
// Game thread, each frame: a copy's BB pod part, some frames after it is made, takes YOUR equipment manager's held
// item (+0xBB8/+0xBC8/+0xBD0/+0xC10/+0xC18, the global +0x2265A8) and appends item links; removing the copy then
// leaves them dead (#80). While neither +0xBC8 nor +0xBD0 is a copy's part (is_copy_part) yours are saved; when one is, they are put
// back and the appended links unlinked. Then the null entries are taken out (DropDeadEquipmentLinks).
void GuardEquipment(bool (*is_copy_part)(const void*));
// Takes the null entries (item deleted) out of your equipment manager's item list (#80). Cheap when none.
void DropDeadEquipmentLinks();
// Reads only: logs the player's GUID and what its resource reference (Entity+0x68) holds, for the doc.
void LogResourceRef(const void* entity);
// Entity::SetHiddenOverride: hides an entity and its attached entities so that the game's own per-frame visibility
// updates (equipment, backpack options) do not show it again; false undoes it. False if the address is missing.
bool SetEntityHidden(void* entity, bool hidden);
bool EntityHiddenOverride(const void* entity);
// Your view looks out of the player's own eyes (the game leaves out their head: X, Lou in the arms) or a scope (all of them).
enum class EyeView { none, head, all };
EyeView FirstPersonView(const void* player);
void SetHeadless(void* entity);  // the pose follower drawn without its head; null: none
// Entity vtable +0x80 (0x135340), as DisableEntityCollisionEvent calls it; the state is flag bit 14 of +0x98.
bool SetEntityCollision(void* entity, bool on);
bool EntityCollision(const void* entity);
// A player entity's equipment entity (EDSPlayerEquipmentEntityIndex: 0 backpack, 2 BB pod, 3 BB, 4 canteen, 11 cap,
// 12 glasses...), or null.
void* EquipmentEntity(void* player, int index);
// Bit i: the player's equipment entity i is shown (its +0x366 and +0x367 set: the DSAbstractEquipmentEntity draw rule,
// docs/re/partner-weapons.md). False if the player has no equipment manager.
bool EquipmentShown(void* player, std::uint32_t* mask);
// The equipment entities of `which` (a mask) on a body shown or not as `mask` says (+0x366; +0x367 set when shown).
// The body's equipment update, which sets +0x366 for the player, is muted, so nothing else does it (issues #11, #12).
// Returns the bits it changed (each logged).
std::uint32_t ApplyEquipmentShown(void* body, std::uint32_t mask, std::uint32_t which, void* local);
// Logs which equipment entities the local player shows (by name).
void LogEquipmentShown(std::uint32_t mask);
// The C++ class name of a game object (from its RTTI), for the log; "?" if it cannot be read.
const char* ClassName(const void* object);
// Whether the object is a `decorated` (".?AVEntity@@") or derives from it (MSVC RTTI; guarded).
bool IsKindOf(const void* object, const char* decorated);

}  // namespace ds2coop::game
