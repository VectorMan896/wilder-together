cmake_minimum_required(VERSION 3.20)
project(ds2coop VERSION 0.1.0 LANGUAGES C CXX)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "ds2coop builds for 64-bit Windows only")
endif()

# The system DLL the mod stands in for (src/mod/proxy/<name>.inc, made by tools/gen_proxy.py).
set(DS2COOP_PROXY "version" CACHE STRING "System DLL the mod is loaded as (version, winhttp, ...)")
if(NOT EXISTS "${CMAKE_SOURCE_DIR}/src/mod/proxy/${DS2COOP_PROXY}.inc")
  message(FATAL_ERROR "src/mod/proxy/${DS2COOP_PROXY}.inc is missing: run python tools/gen_proxy.py ${DS2COOP_PROXY}")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")  # static CRT: no VC++ redistributable needed
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS)
add_compile_options(/W4 /permissive- /utf-8 /MP)  # /MP: a file on every processor thread; --parallel only spreads whole targets

configure_file(src/version.hpp.in ${CMAKE_BINARY_DIR}/generated/version.hpp @ONLY)
# The build id both games show each other at connect (HELLO / WELCOME): the commit and a hash of the sources, made
# at every build (a configure-time commit went stale: two different builds showed the same id).
add_custom_target(ds2coop_build_id
  COMMAND ${CMAKE_COMMAND} -DSRC_DIR=${CMAKE_SOURCE_DIR} -DOUT=${CMAKE_BINARY_DIR}/generated/build_id.hpp
          -P ${CMAKE_SOURCE_DIR}/cmake/build_id.cmake
  BYPRODUCTS ${CMAKE_BINARY_DIR}/generated/build_id.hpp
  COMMENT "build id")

# MinHook (BSD 2-clause), pinned to the v1.3.4 tag's commit
include(FetchContent)
FetchContent_Declare(minhook
  GIT_REPOSITORY https://github.com/TsudaKageyu/minhook.git
  GIT_TAG c3fcafdc10146beb5919319d0683e44e3c30d537
  SOURCE_SUBDIR do-not-use-its-cmake)
FetchContent_MakeAvailable(minhook)
# MinHook decodes one instruction more than it copies and gives up when it does not know it; its decoder knows no AVX, so
# a function with an AVX instruction right after its first 5 bytes could not be hooked. Only a needed one counts here.
file(READ ${minhook_SOURCE_DIR}/src/trampoline.c MINHOOK_TRAMPOLINE)
string(REPLACE "if (hs.flags & F_ERROR)" "if ((hs.flags & F_ERROR) && oldPos < sizeof(JMP_REL))"
  MINHOOK_PATCHED "${MINHOOK_TRAMPOLINE}")
if(MINHOOK_PATCHED STREQUAL MINHOOK_TRAMPOLINE)
  message(FATAL_ERROR "MinHook's trampoline.c changed: the AVX fix does not apply")
endif()
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/generated/minhook_trampoline.c CONTENT "${MINHOOK_PATCHED}" @ONLY)
add_library(minhook STATIC
  ${minhook_SOURCE_DIR}/src/buffer.c
  ${minhook_SOURCE_DIR}/src/hook.c
  ${CMAKE_BINARY_DIR}/generated/minhook_trampoline.c
  ${minhook_SOURCE_DIR}/src/hde/hde64.c)
target_include_directories(minhook PUBLIC ${minhook_SOURCE_DIR}/include PRIVATE ${minhook_SOURCE_DIR}/src)
target_compile_options(minhook PRIVATE /W0)

# Dear ImGui (MIT), pinned to the v1.93.1 tag's commit: the co-op menu drawn inside the game's frames (ingame.cpp).
# Only the core and the DX12 renderer: input is fed by the mod, not by its Win32 backend.
FetchContent_Declare(imgui
  GIT_REPOSITORY https://github.com/ocornut/imgui.git
  GIT_TAG 1ddd7ee13d12cf2663ca175141e38398fab39711
  SOURCE_SUBDIR do-not-use-its-cmake)
FetchContent_MakeAvailable(imgui)
add_library(imgui STATIC
  ${imgui_SOURCE_DIR}/imgui.cpp
  ${imgui_SOURCE_DIR}/imgui_draw.cpp
  ${imgui_SOURCE_DIR}/imgui_tables.cpp
  ${imgui_SOURCE_DIR}/imgui_widgets.cpp
  ${imgui_SOURCE_DIR}/backends/imgui_impl_dx12.cpp)
target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS IMGUI_DISABLE_WIN32_DEFAULT_IME_FUNCTIONS)
target_compile_options(imgui PRIVATE /W0)

# The network core: no game code, used by the mod, the link test tool and the tests.
add_library(ds2coop_net STATIC
  src/net/crypto.cpp
  src/net/join_code.cpp
  src/net/link.cpp
  src/net/pose.cpp
  src/net/anim.cpp
  src/net/interp.cpp
  src/net/gear.cpp
  src/net/cargo.cpp
  src/net/backpack.cpp
  src/net/dirt.cpp
  src/net/enemies.cpp
  src/net/floor.cpp
  src/net/name.cpp
  src/net/pickups.cpp
  src/net/savedpicks.cpp
  src/net/pulses.cpp
  src/net/orders.cpp
  src/net/scenesteps.cpp
  src/net/score.cpp
  src/net/repair.cpp
  src/net/worn.cpp
  src/net/weather.cpp
  src/net/qpid.cpp
  src/net/shots.cpp
  src/net/posts.cpp
  src/net/events.cpp
  src/net/structures.cpp
  src/net/worldlist.cpp
  src/net/bulk.cpp
  src/net/worldtable.cpp
  src/net/worldcopy.cpp
  src/net/markers.cpp
  src/net/ordercargo.cpp
  src/net/recording.cpp
  src/net/roster.cpp)
target_include_directories(ds2coop_net PUBLIC src)
target_link_libraries(ds2coop_net PUBLIC ws2_32 bcrypt cabinet)

# Mod pieces that do not need the game, shared with the tests.
add_library(ds2coop_core STATIC
  src/mod/config.cpp
  src/mod/files.cpp
  src/mod/log.cpp
  src/mod/scan.cpp)
target_include_directories(ds2coop_core PUBLIC src)

# The mod DLL, named like the proxied system DLL.
add_library(ds2coop_mod SHARED
  src/mod/dllmain.cpp
  src/mod/frame.cpp
  src/mod/game.cpp
  src/mod/hooks.cpp
  src/mod/probe.cpp
  src/mod/mute.cpp
  src/mod/outfit.cpp
  src/mod/mirror.cpp
  src/mod/gearlights.cpp
  src/mod/saves.cpp
  src/mod/cargo.cpp
  src/mod/cargotable.cpp
  src/mod/weapons.cpp
  src/mod/orders.cpp
  src/mod/backpack.cpp
  src/mod/dirt.cpp
  src/mod/floor.cpp
  src/mod/pickups.cpp
  src/mod/enemies.cpp
  src/mod/animals.cpp
  src/mod/feed.cpp
  src/mod/selfcheck.cpp
  src/mod/crashlog.cpp
  src/mod/gfxlog.cpp
  src/mod/labelprobe.cpp
  src/mod/porters.cpp
  src/mod/storage.cpp
  src/mod/clock.cpp
  src/mod/envprobe.cpp
  src/mod/signprobe.cpp
  src/mod/visit.cpp
  src/mod/worldcheck.cpp
  src/mod/worldshare.cpp
  src/mod/ownlook.cpp
  src/mod/worldslot.cpp
  src/mod/worldsync.cpp
  src/mod/weather.cpp
  src/mod/orderpicks.cpp
  src/mod/qpid.cpp
  src/mod/constructprobe.cpp
  src/mod/stationprobe.cpp
  src/mod/stationstock.cpp
  src/mod/truckowner.cpp
  src/mod/fxprobe.cpp
  src/mod/notice.cpp
  src/mod/offline.cpp
  src/mod/vehicleprobe.cpp
  src/mod/truckseats.cpp
  src/mod/featureprobe.cpp
  src/mod/party.cpp
  src/mod/separate.cpp
  src/mod/travel.cpp
  src/mod/places.cpp
  src/mod/rescue.cpp
  src/mod/passenger.cpp
  src/mod/tomorrowsuit.cpp
  src/mod/prompts.cpp
  src/mod/truckbones.cpp
  src/mod/nametag.cpp
  src/mod/teleport.cpp
  src/mod/powers.cpp
  src/mod/abilities.cpp
  src/mod/pad.cpp
  src/mod/binds.cpp
  src/mod/powerfx.cpp
  src/mod/hazards.cpp
  src/mod/nativehaz.cpp
  src/mod/slidemotion.cpp
  src/mod/powervisual.cpp
  src/mod/perks.cpp
  src/mod/characters.cpp
  src/mod/nativecast.cpp
  src/mod/castload.cpp
  src/mod/bodyparts.cpp
  src/mod/handinprobe.cpp
  src/mod/sharedcargo.cpp
  src/mod/history.cpp
  src/mod/suits.cpp
  src/mod/scanprobe.cpp
  src/mod/scanglow.cpp
  src/mod/shots.cpp
  src/mod/throws.cpp
  src/mod/decoys.cpp
  src/mod/creatures.cpp
  src/mod/swarmtargets.cpp
  src/mod/bossaim.cpp
  src/mod/hookline.cpp
  src/mod/petcat.cpp
  src/mod/truckguns.cpp
  src/mod/footprints.cpp
  src/mod/partnerhits.cpp
  src/mod/watchers.cpp
  src/mod/grabhunters.cpp
  src/mod/looksonly.cpp
  src/mod/specials.cpp
  src/mod/posts.cpp
  src/mod/worldlog.cpp
  src/mod/markers.cpp
  src/mod/quakeprobe.cpp
  src/mod/handprobe.cpp
  src/mod/gunbox.cpp
  src/mod/scenelog.cpp
  src/mod/sceneplay.cpp
  src/mod/shotprobe.cpp
  src/mod/combatprobe.cpp
  src/mod/orderlog.cpp
  src/mod/trace.cpp
  src/mod/facts.cpp
  src/mod/score.cpp
  src/mod/likes.cpp
  src/mod/skinprobe.cpp
  src/mod/voice.cpp
  src/mod/faces.cpp
  src/mod/solid.cpp
  src/mod/motion.cpp
  src/mod/underground.cpp
  src/mod/baggage.cpp
  src/mod/puppet.cpp
  src/mod/overlay.cpp
  src/mod/ingame.cpp
  src/mod/menushaders.cpp
  src/mod/inspector.cpp
  src/mod/testlist.cpp
  src/mod/steam.cpp
  src/mod/music.cpp
  src/mod/session.cpp)
target_include_directories(ds2coop_mod PRIVATE src ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(ds2coop_mod PRIVATE "DS2COOP_PROXY_INC=\"mod/proxy/${DS2COOP_PROXY}.inc\"")
option(DS2COOP_PUBLIC "The players' edition, without the debug tools (src/mod/edition.hpp)" OFF)
if(DS2COOP_PUBLIC)
  target_compile_definitions(ds2coop_mod PRIVATE DS2COOP_PUBLIC)
endif()
target_link_libraries(ds2coop_mod PRIVATE ds2coop_core ds2coop_net minhook imgui iphlpapi shell32 ole32 dbghelp
  dxgi delayimp cabinet)
set_target_properties(ds2coop_mod PROPERTIES OUTPUT_NAME ${DS2COOP_PROXY})
target_link_options(ds2coop_mod PRIVATE /MAP /DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO
  # loaded only when the menu in the game first draws: the proxy is loaded before the game and must not bring in
  # graphics DLLs of its own (docs/re/ingame-overlay-spec.md)
  /DELAYLOAD:dxgi.dll
  # packing a world for a guest: only then
  /DELAYLOAD:cabinet.dll)

add_dependencies(ds2coop_mod ds2coop_build_id)

add_executable(ds2coop-linktest tools/linktest.cpp)
target_link_libraries(ds2coop-linktest PRIVATE ds2coop_net)

enable_testing()
add_executable(ds2coop-tests tests/test_main.cpp)
target_link_libraries(ds2coop-tests PRIVATE minhook ds2coop_core ds2coop_net)
add_test(NAME unit COMMAND ds2coop-tests)

# Exercise the real probe callbacks against synthetic records, no game or DLL.
add_executable(ds2coop-combat-tests tests/combat_probe_test.cpp src/mod/combatprobe.cpp)
target_include_directories(ds2coop-combat-tests PRIVATE src)
target_link_libraries(ds2coop-combat-tests PRIVATE minhook)
add_test(NAME combat-probes COMMAND ds2coop-combat-tests)

add_executable(ds2coop-vfx-tests tests/power_visual_test.cpp src/mod/powervisual.cpp)
target_include_directories(ds2coop-vfx-tests PRIVATE src)
add_test(NAME power-visuals COMMAND ds2coop-vfx-tests)

add_executable(ds2coop-proxytest tests/proxy_test.cpp)
if(DS2COOP_PROXY STREQUAL "version")
  set(_probe GetFileVersionInfoSizeW)
elseif(DS2COOP_PROXY STREQUAL "winhttp")
  set(_probe WinHttpOpen)
endif()
if(_probe)
  add_test(NAME proxy COMMAND ds2coop-proxytest $<TARGET_FILE:ds2coop_mod> ${_probe})
endif()
