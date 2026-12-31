// The mod DLL. It is named like a system DLL the game exe imports (the "proxy", version.dll by default), so Windows
// loads it from the game folder; every export of that system DLL is forwarded to the real one (proxy/<name>.inc).
//
// DllMain only starts a thread: nothing heavy may run under the loader lock. The mod does nothing but forward
// unless it is loaded by DS2.exe. It keeps ds2coop.ini next to it: made at the first start, and given the settings a
// new version brings, the players' own lines kept (the package ships no ini, so an update never resets them).
#include <windows.h>

#include <string>

#include "mod/testlist.hpp"
#include "mod/probe.hpp"
#include "mod/saves.hpp"
#include "mod/config.hpp"
#include "mod/edition.hpp"
#include "mod/passenger.hpp"
#include "mod/prompts.hpp"
#include "mod/facts.hpp"
#include "mod/floor.hpp"
#include "mod/footprints.hpp"
#include "mod/crashlog.hpp"
#include "mod/enemies.hpp"
#include "mod/feed.hpp"
#include "mod/files.hpp"
#include "mod/pickups.hpp"
#include "mod/frame.hpp"
#include "mod/gfxlog.hpp"
#include "mod/ingame.hpp"
#include "mod/labelprobe.hpp"
#include "mod/porters.hpp"
#include "mod/stationstock.hpp"
#include "mod/storage.hpp"
#include "mod/envprobe.hpp"
#include "mod/signprobe.hpp"
#include "mod/weather.hpp"
#include "mod/orderpicks.hpp"
#include "mod/qpid.hpp"
#include "mod/scanglow.hpp"
#include "mod/scanprobe.hpp"
#include "mod/constructprobe.hpp"
#include "mod/notice.hpp"
#include "mod/offline.hpp"
#include "mod/featureprobe.hpp"
#include "mod/fxprobe.hpp"
#include "mod/looksonly.hpp"
#include "mod/quakeprobe.hpp"
#include "mod/nativehaz.hpp"
#include "mod/slidemotion.hpp"
#include "mod/gunbox.hpp"
#include "mod/handprobe.hpp"
#include "mod/scenelog.hpp"
#include "mod/sceneplay.hpp"
#include "mod/visit.hpp"
#include "mod/worldlog.hpp"
#include "mod/worldslot.hpp"
#include "mod/shotprobe.hpp"
#include "mod/shots.hpp"
#include "mod/decoys.hpp"
#include "mod/specials.hpp"
#include "mod/throws.hpp"
#include "mod/game.hpp"
#include "mod/hookline.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/markers.hpp"
#include "mod/party.hpp"
#include "mod/combatprobe.hpp"
#include "mod/mirror.hpp"
#include "mod/motion.hpp"
#include "mod/music.hpp"
#include "mod/handinprobe.hpp"
#include "mod/orderlog.hpp"
#include "mod/score.hpp"
#include "mod/abilities.hpp"
#include "mod/likes.hpp"
#include "mod/skinprobe.hpp"
#include "mod/truckguns.hpp"
#include "mod/partnerhits.hpp"
#include "mod/swarmtargets.hpp"
#include "mod/vehicleprobe.hpp"
#include "mod/voice.hpp"
#include "mod/faces.hpp"
#include "mod/orders.hpp"
#include "mod/overlay.hpp"
#include "mod/pad.hpp"
#include "mod/session.hpp"
#include "mod/trace.hpp"
#include "mod/travel.hpp"
#include "build_id.hpp"
#include "version.hpp"
#include "net/join_code.hpp"

#include DS2COOP_PROXY_INC

namespace {

std::string Narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

bool ReadFileText(const std::wstring& path, std::string* out) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    char buf[64 * 1024];
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf, sizeof(buf), &got, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    if (got == sizeof(buf)) return false;  // too long to have read whole
    out->assign(buf, got);
    return true;
}

bool WriteFileText(const std::wstring& path, const std::string& text) {
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const BOOL ok = WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &put, nullptr);
    CloseHandle(h);
    return ok && put == text.size();
}

void LogGameExe() {
    wchar_t exe[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const auto* base = reinterpret_cast<const std::uint8_t*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    LOG("[mod] process %s", Narrow(std::wstring(exe, n)).c_str());
    LOG("[mod] exe PE timestamp %lu, image size 0x%lX", nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage);
    if (const auto wine = reinterpret_cast<const char*(*)()>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version")))
        LOG("[mod] running under Wine %s (Proton)", wine());
}

// Other programs in the game folder load this DLL too (the crash reporter crs-handler.exe imports version.dll):
// the mod runs only in the game itself.
bool InGame() {
    wchar_t exe[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
    const std::wstring path(exe, n);
    return _wcsicmp(path.substr(path.find_last_of(L"\\/") + 1).c_str(), L"DS2.exe") == 0;
}

DWORD WINAPI Init(LPVOID) {
    if (!InGame()) return 0;  // stay a plain proxy
    const std::wstring dir = ds2coop::files::Folder();
    // Copies of DS2 running on this PC (tests): the Nth takes ds2coop.<N>.ini (made from the first's: a guest of the
    // first at 127.0.0.1 that never saves) and its own run logs; the handle stays open while this game runs.
    int copy = 1;
    for (; copy <= 4; ++copy) {
        const std::wstring name = L"Local\\ds2coop-copy-" + std::to_wstring(copy);
        const HANDLE m = CreateMutexW(nullptr, FALSE, name.c_str());
        if (m && GetLastError() != ERROR_ALREADY_EXISTS) break;
        if (m) CloseHandle(m);
    }
    if (copy > 4) return 0;  // four copies already: stay a plain proxy
    if (copy > 1) ds2coop::g_ini_name = L"ds2coop." + std::to_wstring(copy) + L".ini";
    std::vector<std::string> moved;
    if (!ds2coop::files::MoveIn(ds2coop::files::GameFolder(), dir, &moved)) {
        MessageBoxW(nullptr, L"Wilder Together keeps its files in the ds2coop folder now, but could not move all of them there, so it stays off. "
                             L"Nothing was lost.\n\nThe game runs as normal, without co-op. Close programs that have the mod's files open, "
                             L"then start the game again.",
                    L"Wilder Together", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
        return 0;
    }
    const std::wstring ini = dir + L"\\" + ds2coop::g_ini_name;
    std::string text;
    bool had_ini = GetFileAttributesW(ini.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (had_ini && !ReadFileText(ini, &text)) return 0;  // there but unreadable: leave it, and stay a plain proxy
    bool made_copy_ini = false;
    if (!had_ini && copy > 1 && ReadFileText(dir + L"\\ds2coop.ini", &text))
        text = ds2coop::SecondCopyConfigText(ds2coop::AddMissingSettings(text)), had_ini = made_copy_ini = true;
    const std::string full = ds2coop::AddMissingSettings(text);
    const bool saved = (full != text || made_copy_ini) && WriteFileText(ini, full);

    const std::wstring tag = copy > 1 ? L"-copy" + std::to_wstring(copy) : L"";
    ds2coop::log::Open((dir + (copy > 1 ? L"\\ds2coop" + tag + L".log" : L"\\ds2coop.log")).c_str(),
                       (dir + L"\\ds2coop-logs").c_str(), tag.c_str());  // the log is in ds2coop-logs
    if (copy > 1)
        LOG("[mod] copy %d of DS2 on this PC: settings in %ls%s; this game never saves", copy,
            ds2coop::g_ini_name.c_str(), made_copy_ini ? " (made from ds2coop.ini: guest of 127.0.0.1)" : "");
    LOG("[mod] ds2coop %s+%s.%s (proxy %s)", DS2COOP_VERSION, DS2COOP_GIT, DS2COOP_SOURCE_HASH, DS2COOP_PROXY_NAME);
    LogGameExe();
    for (const std::string& line : moved) LOG("[files] %s", line.c_str());
    if (ds2coop::game::GameBuild() == ds2coop::game::Build::unknown) {
        LOG("[mod] this game version is not known: the mod stays off");
        MessageBoxW(nullptr, L"Wilder Together does not know this version of Death Stranding 2, so it stays off.\n\n"
                             L"The game runs as normal, without co-op. Update the mod.",
                    L"Wilder Together", MB_OK | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST);
        return 0;
    }
    if (full != text) {
        LOG("[config] %s %ls%s", !had_ini ? "made" : "added this version's new settings to", ds2coop::g_ini_name.c_str(),
            saved ? "" : ": could not save it (these settings are used anyway)");
        text = full;
    }

    std::string warnings;
    ds2coop::Config cfg = ds2coop::ParseConfig(text, &warnings);
    cfg.debug_keys &= ds2coop::kDevTools;
    if (cfg.steam && cfg.steam_code.empty()) {
        cfg.steam_code = ds2coop::join_code::Generate();
        WriteFileText(ini, ds2coop::UpdateConfigText(text, cfg));
    }
    // Steam started the game for an invitation its player accepted: this run joins that host.
    if (const std::string host = ds2coop::join_code::FromInvite(GetCommandLineA()); !host.empty() && copy == 1) {
        LOG("[steam] started from an invitation: joining");
        cfg.role = ds2coop::CoopRole::guest;
        cfg.host_address = host;
    }
    LOG("[mod] %s", ds2coop::kEdition);
    if (!warnings.empty()) LOG("[config] %s", warnings.c_str());
    if (cfg.debug_keys) LOG("[config] debug keys on: F6 probe, F7 partner Player, F8 a new body each press (slot 1 the partner's, 2 and 3 stand-ins: they mirror the partner, or follow you), F9 removes the newest, F10 every body follows you, F11 skeletons near you");
    LOG("[config] role=%s port=%u", cfg.role == ds2coop::CoopRole::host ? "host" : cfg.role == ds2coop::CoopRole::guest ? "guest" : "off",
        cfg.port);

    ds2coop::crashlog::Install(dir + L"\\ds2coop-logs");
    const bool hooks_ready = ds2coop::hooks::Init();
    if (hooks_ready) ds2coop::notice::Install(cfg.block_online, cfg.welcome);  // before the address search: the first error can come during it
    if (hooks_ready) ds2coop::gfxlog::WatchSwapchains();
    ds2coop::game::Resolve();
    if (hooks_ready) {
        ds2coop::saves::Install();  // before any session: a guest's saves must be protected
        if (copy > 1) ds2coop::saves::BlockUntilExit();  // the same save files as copy 1: only copy 1 writes them
        ds2coop::worldslot::Install();  // which world this is: a new number for every save loaded
        ds2coop::orders::Install(cfg.order_cargo);  // the host takes orders (acts only while a guest is connected)
        ds2coop::orderlog::Install();
        ds2coop::score::Install();                      // the same score and likes for everyone (#99)
        ds2coop::handinprobe::Install();  // log only: a terminal's hand-in list with only the partners' bodies as carriers  // log only: orders, their cargo, the other players' copies, porter levels
        ds2coop::floor::Install(cfg.replay_partner.empty() ? ini : std::wstring{});
        ds2coop::pickups::Install(cfg.shared_pickups);  // crystals and cryptobiotes vanish in both worlds
        ds2coop::feed::Install(cfg.feed, cfg.feed_debug);  // before the features that post to it
        ds2coop::enemies::Install(cfg.enemy_log, cfg.enemy_sync);  // M1a log; M1b behind enemy_sync
        if (!ds2coop::frame::Install(cfg.debug_keys)) LOG("[mod] no frame tick: the game-side features stay off");
        // The partner's body (both players need these; the debug keys only add test keys and logs)
        if (!ds2coop::game::InstallResourceWatch()) LOG("[mod] no resource watch: the partner's body cannot be made");
        ds2coop::game::InstallBodyMotion();
        ds2coop::game::InstallPulseCapture();  // the partner's one-shot actions (a missing address: Step A alone)
        if (!ds2coop::game::InstallScanAim())
            LOG("[mod] no scan aim: the partner's scans go where your camera looks");
        if (cfg.debug_keys) ds2coop::probe::InstallLoadWatch();
        ds2coop::trace::Install(cfg.trace);
        ds2coop::sceneplay::Install();                  // the connection scenes for who joins a hand-in
        ds2coop::facts::Install();                      // what a scene graph sets, for the others at a hand-in (#99)
        ds2coop::labelprobe::Install(cfg.label_probe);  // log only: who shows player names (porter names research)
        ds2coop::porters::Install(cfg.porter_names);    // another player's name on the cargo they put down
        ds2coop::storage::Install();                    // guests do not take from postboxes (#29)
        ds2coop::envprobe::Install();                   // log each destroyed thing (#9, log only)
        ds2coop::weather::Install();                    // the host's weather in every world, and its log (#35)
        ds2coop::orderpicks::Install();                 // an order's cargo picked up by one counts for every player's To-Do
        ds2coop::qpid::Install(cfg.area_sync);          // the host's connected network areas in every world
        ds2coop::worldlog::Install();                   // log the game's feed lines, map markers, cargo wear (log only)
        ds2coop::scanglow::Install();                   // the scan glow on teammates (#39)
        ds2coop::scanprobe::Install();                  // log what a scan finds (#39, log only)
        ds2coop::markers::Install();                    // the other players, their markers and routes on the map
        ds2coop::signprobe::Install();                  // log placed signs as they are made and removed (#69, log only)
        ds2coop::featureprobe::Install();               // game states, sandstorms, decoys (#44-#50, log only)
        ds2coop::constructprobe::Install();             // placed structures, shared by the host (#30, #15)
        ds2coop::offline::Install(cfg.block_online);    // the game's own online system never signs in
        if constexpr (ds2coop::kDevTools) {  // not in the players' edition until tested (docs/re/native-hazards.md, slides.md)
            ds2coop::stationstock::Install();           // one stock of materials per station, the host's (public #39)
            ds2coop::nativehaz::Install();
            ds2coop::slides::Install();
            ds2coop::footprints::Install();             // the other players' footprints, in their colour
            ds2coop::specials::Install();  // the bola and the maser on the copies (public #48, docs/re/special-weapons.md)
        }
        ds2coop::quakeprobe::Install();                 // log earthquake starts (#14, log only)
        ds2coop::scenelog::Install();                   // log room scenes and stain brushes (#27, #16, log only)
        ds2coop::fxprobe::Install();                    // log the effects that start in cutscenes (#33, log only)
        if constexpr (ds2coop::kDevTools) ds2coop::looksonly::Install();  // pictures of the hunters that hold a caught player
        ds2coop::handprobe::Install();                  // log what puts a tool in your hand (#24, log only)
        ds2coop::gunbox::Install();                     // the case a gun is drawn out of, on the copies (#8)
        ds2coop::shots::EnableAudio(cfg.partner_shot_audio);
        ds2coop::decoys::Install();                     // the holograms of thrown devices (public #24)
        ds2coop::throws::Install();                     // the others' grenades and rockets, without harm (public #30)
        ds2coop::combatprobe::Install();                // also the throwable maker's hook, which throws.cpp uses
        ds2coop::shotprobe::Install();                  // log fire requests (#7, log only)
        ds2coop::testlist::Install();  // the F12 Tests tab: watches the log from here on
        ds2coop::ingame::Install(cfg.ingame_menu);  // the co-op menu drawn inside the game (stage 2)
        ds2coop::gfxlog::Install(cfg.overlay_log);  // focus and mouse handling also run without the overlay
        ds2coop::party::Install();
        ds2coop::travel::Install();     // fast travel: its log, and "travel together?" (public #22)
        ds2coop::music::SetTogether(cfg.listen_together);
        ds2coop::abilities::Install(cfg.power_key);  // the worn character's power on a key
        if constexpr (ds2coop::kDevTools) ds2coop::pad::Install();  // and on a controller
        ds2coop::likes::Install(cfg.like_key);  // the likes board and the key that gives one
        ds2coop::voice::Install();      // Sam says nothing while you wear another character
        ds2coop::faces::Install();      // a worn character's face moves with Sam's
        ds2coop::skinprobe::Install();  // log what Sam's body has that a worn character lacks (log only)
        ds2coop::vehicleprobe::Install();
        ds2coop::truckguns::Install();
        ds2coop::hookline::Install();
        ds2coop::partnerhits::Install();
        ds2coop::swarmtargets::Install();
        ds2coop::passenger::InstallSave();
        ds2coop::passenger::Install(), ds2coop::prompts::Install();
        ds2coop::hooks::EnableAll();
    }
    if (!ds2coop::session::Start(cfg, dir)) LOG("[mod] co-op is off (role=off in ds2coop.ini)");
    ds2coop::overlay::Start(cfg, dir);
    return 0;
}

}  // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        if (HANDLE t = CreateThread(nullptr, 0, Init, nullptr, 0, nullptr)) CloseHandle(t);
    }
    // DLL_PROCESS_DETACH: the process is ending; its threads are already gone. Nothing to do.
    return TRUE;
}
