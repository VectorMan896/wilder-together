#include "mod/overlay.hpp"
#include "mod/abilities.hpp"
#include "mod/mute.hpp"

#include <windows.h>

#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/ingame.hpp"
#include "mod/log.hpp"
#include "mod/music.hpp"
#include "mod/notice.hpp"
#include "mod/outfit.hpp"
#include "mod/puppet.hpp"
#include "mod/session.hpp"
#include "mod/steam.hpp"
#include "mod/visit.hpp"
#include "net/join_code.hpp"

namespace ds2coop::overlay {

namespace {

constexpr wchar_t kClass[] = L"ds2coop.overlay";

enum : int {
    kIdHost = 101,
    kIdJoin,
    kIdAddressLabel,
    kIdAddress,
    kIdPort,
    kIdConnect,
    kIdDisconnect,
    kIdGoTo,
    kIdHide,
    kIdStatus,
    kIdTarget,
    kIdPlayers,
    kIdFriendly,
    kIdHostNote,
};

// Touched only on the overlay thread (after Start).
Config g_cfg;             // the settings in ds2coop.ini (updated by Connect)
std::wstring g_dir;
int g_key = VK_DELETE;       // overlay_key
std::wstring g_key_name;
HWND g_wnd = nullptr;
HWND g_game = nullptr;    // the game window that had focus when the overlay was shown
HFONT g_font = nullptr;
std::wstring g_note;      // a message from the last button press (a bad port, ...), shown above the status
std::vector<RAWINPUTDEVICE> g_restore;     // the game's raw input settings as the overlay changed them...
std::vector<RAWINPUTDEVICE> g_restore_to;  // ...and as the game had them (put back when the overlay hides)
int g_go_target = bodies::kGoNearest;      // "Go to": the nearest player, or a player number (the ">" button cycles)
DWORD g_thread_id = 0;                     // the overlay thread (requests from the menu in the game are posted to it)
constexpr UINT kMsgRequest = WM_APP + 1, kMsgShowWindow = WM_APP + 2;
SRWLOCK g_view_lock = SRWLOCK_INIT;
View g_view;  // under g_view_lock

std::wstring Wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Text(int id) {
    const HWND h = GetDlgItem(g_wnd, id);
    std::wstring s(static_cast<std::size_t>(GetWindowTextLengthW(h)) + 1, L'\0');
    s.resize(static_cast<std::size_t>(GetWindowTextW(h, s.data(), static_cast<int>(s.size()))));
    return s;
}

// Sets a control's text only when it differs (no flicker, and the caret stays where it is).
void SetText(int id, const std::wstring& s) {
    if (Text(id) != s) SetWindowTextW(GetDlgItem(g_wnd, id), s.c_str());
}

bool Joining() { return IsDlgButtonChecked(g_wnd, kIdJoin) == BST_CHECKED; }
// Before the window is made: as ds2coop.ini says (a saved host address means join).
bool JoinPicked() { return g_wnd ? Joining() : !g_cfg.host_address.empty(); }

bool OurProcessInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// ---- ds2coop.ini ----

bool SaveConfig(const Config& c) {
    const std::wstring path = g_dir + L"\\" + g_ini_name;
    std::string text;
    if (HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                               nullptr);
        h != INVALID_HANDLE_VALUE) {
        static char buf[64 * 1024];
        DWORD got = 0;
        const BOOL ok = ReadFile(h, buf, sizeof(buf), &got, nullptr);
        CloseHandle(h);
        if (!ok || got == sizeof(buf)) return false;  // unread, or too long to keep whole: leave it as it is
        text.assign(buf, got);
    }
    const std::string out = UpdateConfigText(text, c);
    const HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    const BOOL ok = WriteFile(h, out.data(), static_cast<DWORD>(out.size()), &put, nullptr);
    CloseHandle(h);
    return ok && put == out.size();
}

// ---- the controls ----

// The fields as the settings and the running session have them.
void FillFields() {
    if (!g_wnd) return;
    const session::Status st = session::GetStatus();
    const CoopRole role = st.role != CoopRole::off ? st.role : g_cfg.role;
    const bool join = role == CoopRole::guest || (role == CoopRole::off && !g_cfg.host_address.empty());
    CheckRadioButton(g_wnd, kIdHost, kIdJoin, join ? kIdJoin : kIdHost);
    SetText(kIdAddress, Wide(g_cfg.host_address));
    SetText(kIdPort, std::to_wstring(st.role != CoopRole::off ? st.port : g_cfg.port));
}

// Whether this game is (or will be) the host: hosting now, or not connected with Host picked.
bool ActingHost(bool join) {
    const session::Status st = session::GetStatus();
    return st.role == CoopRole::host || (st.role == CoopRole::off && !join);
}
bool ActingHost() { return ActingHost(JoinPicked()); }

// Host: no address to type. Join: the host's address, or empty to find the host on this network. The host settings
// (friendly fire) only for the host: the host decides hits, so a guest's value would change nothing.
void UpdateModeControls() {
    if (!g_wnd) return;
    const bool join = Joining();
    EnableWindow(GetDlgItem(g_wnd, kIdAddress), join);
    EnableWindow(GetDlgItem(g_wnd, kIdAddressLabel), join);
    const bool host = ActingHost();
    CheckDlgButton(g_wnd, kIdFriendly, session::FriendlyFire() ? BST_CHECKED : BST_UNCHECKED);
    EnableWindow(GetDlgItem(g_wnd, kIdFriendly), host);
    SetText(kIdHostNote, host ? L"Host setting, saved at once. Shots between players are not shared yet: it takes effect "
                                L"when they are."
                              : L"Only the host can change this: the host's game decides hits.");
}

void RefreshStatus();

// The friendly fire switch (host only): live at once and saved to ds2coop.ini.
void SetFriendly(bool on, bool join) {
    if (!ActingHost(join)) {
        g_note = L"Only the host can change friendly fire.";
        RefreshStatus();
        return;
    }
    session::SetFriendlyFire(on);
    g_cfg.friendly_fire = on;
    const bool saved = SaveConfig(g_cfg);
    LOG("[overlay] friendly fire set %s by the host%s", on ? "on" : "off", saved ? "" : " (ds2coop.ini could not be saved)");
    g_note = std::wstring(L"Friendly fire ") + (on ? L"on" : L"off") +
             (saved ? L"." : L" (not saved: ds2coop.ini could not be written).");
    RefreshStatus();
}

void RefreshStatus() {
    const session::Status st = session::GetStatus();
    std::wstring s;
    const std::wstring port = std::to_wstring(st.port);
    if (st.role == CoopRole::off) {
        s = L"Not connected. Pick Host or Join, then Connect.";
    } else if (st.state == net::State::connected) {
        // Up to 3 guests: who is here (the host's roster), and the slowest round trip.
        s = (st.partners > 1 ? std::to_wstring(st.partners) + L" partners connected" : std::wstring(L"Partner connected")) +
            (st.players.empty() ? L"" : L" (" + Wide(st.players) + L")") + L". Round trip " +
            std::to_wstring(st.rtt_ms) + L" ms.";
    } else if (st.state == net::State::failed) {
        s = L"Stopped: " + Wide(st.problem) + L"\nPress Reconnect to try again.";
    } else if (!st.problem.empty()) {
        s = Wide(st.problem);
    } else if (st.role == CoopRole::host) {
        s = L"Hosting on UDP port " + port + L". Waiting for your partners (no code needed): on the same network "
            L"they just press Connect; over the internet or Tailscale they type this PC's address.";
    } else if (st.host_address.empty()) {
        s = L"Looking for a host on your network (UDP port " + port + L")...";
    } else {
        s = L"Connecting to " + Wide(st.host_address) + (st.host_address.find(' ') == std::string::npos ? L":" + port : L"") + L"... (keeps trying until the host answers)";
    }
    if (!g_note.empty()) s = g_note + L"\n" + s;
    View v;
    v.toggle = g_cfg.overlay_key;
    v.role = st.role;
    v.join_saved = !g_cfg.host_address.empty();
    v.host_address = g_cfg.host_address;
    v.port = st.role != CoopRole::off ? st.port : g_cfg.port;
    v.status = Narrow(s);
    v.connected = st.state == net::State::connected;
    v.many = v.connected && st.partners > 1;
    v.friendly = session::FriendlyFire();
    v.god = game::GodMode();
    v.welcome = g_cfg.welcome;
    v.listen = g_cfg.listen_together;
    v.visit = g_cfg.visit_host;
    v.suit_colour = g_cfg.suit_colour;
    v.steam = g_cfg.steam;
    v.steam_problem = steam::Problem();
    if (st.role == CoopRole::host && g_cfg.steam && v.steam_problem.empty())
        v.steam_address = join_code::FormatSteam(g_cfg.steam_code, steam::Me());
    if (g_wnd) SetText(kIdStatus, s);
    // The players (up to 4): who, their address (a direct link), round trip, whether their character is in the world.
    bool connected[bodies::kPlayers] = {};
    std::wstring list;
    for (int p = 0; p < session::kMaxPlayers && st.role != CoopRole::off; ++p) {
        const session::Status::Player& pl = st.list[p];
        if (!pl.present) continue;
        connected[p] = !pl.you;
        // Their name (player_name, sent to every game) first when known, then which player they are.
        const std::wstring num = L"player " + std::to_wstring(p + 1);
        const std::wstring role = p == 0 ? std::wstring(L"host") : L"guest " + std::to_wstring(p);
        const std::wstring Role = p == 0 ? std::wstring(L"Host") : L"Guest " + std::to_wstring(p);
        const std::string name = session::PlayerName(p);
        list += (list.empty() ? L"" : L"\n") +
                (name.empty() ? Role + L" (" + num + L")" : Wide(name) + L" (" + role + L", " + num + L")");
        if (pl.you) {
            list += L": you";
            continue;
        }
        if (pl.direct) list += L"  " + Wide(pl.address);
        list += L"  " + std::to_wstring(pl.rtt_ms) + (pl.direct ? L" ms" : L" ms to the host");
        list += pl.elsewhere ? L"  on the other continent" : pl.has_char ? L"  in the world" : L"  loading / no character";
    }
    if (list.empty()) list = L"Players: none yet.";
    else list = L"Players:\n" + list;
    g_go_target = bodies::ValidGoTarget(g_go_target, connected, st.my_player);
    const std::wstring go = g_go_target == bodies::kGoNearest ? std::wstring(L"Go to nearest")
                            : g_go_target == 0                ? std::wstring(L"Go to host")
                                                              : L"Go to guest " + std::to_wstring(g_go_target);
    v.players = Narrow(list);
    v.note = Narrow(g_note);
    v.go_label = Narrow(go);
    AcquireSRWLockExclusive(&g_view_lock);
    g_view = std::move(v);
    ReleaseSRWLockExclusive(&g_view_lock);
    if (!g_wnd) return;
    SetText(kIdPlayers, list);
    SetText(kIdGoTo, go);
    SetText(kIdConnect, st.role == CoopRole::off ? L"Connect" : L"Reconnect");
    EnableWindow(GetDlgItem(g_wnd, kIdDisconnect), st.role != CoopRole::off);
    EnableWindow(GetDlgItem(g_wnd, kIdGoTo), st.state == net::State::connected);
    EnableWindow(GetDlgItem(g_wnd, kIdTarget), st.state == net::State::connected && st.partners > 1);
}

void ConnectWith(bool join, std::string host, const std::wstring& port_text, bool steam) {
    g_note.clear();
    host.erase(0, host.find_first_not_of(" \t"));
    host.erase(host.find_last_not_of(" \t") + 1);
    wchar_t* end = nullptr;
    const long port = std::wcstol(port_text.c_str(), &end, 10);
    if (port_text.empty() || *end || port < 1 || port > 65535) {
        g_note = L"The port must be a number from 1 to 65535.";
    } else if (join && host.find_first_of(" \t;#") != std::string::npos) {
        g_note = L"The host's address cannot have spaces, ';' or '#'.";
    } else if (join_code::SteamAddress a; join && host.find('@') != std::string::npos && !join_code::ParseSteam(host, &a)) {
        g_note = L"The Steam code is not complete: ask the host to copy it again.";
    }
    if (!g_note.empty()) {
        MessageBeep(MB_ICONWARNING);
        RefreshStatus();
        return;
    }
    Config c = g_cfg;
    c.role = join ? CoopRole::guest : CoopRole::host;
    c.port = static_cast<std::uint16_t>(port);
    if (join) c.host_address = host;  // the host keeps the address ds2coop.ini has, for the next time it joins
    if (!join) c.steam = steam;
    if (c.steam && c.steam_code.empty()) c.steam_code = join_code::Generate();
    // No join code to copy: c keeps ds2coop.ini's join_code, empty by default (the players simply connect).
    LOG("[overlay] %s: %s port %u", session::Active() ? "reconnect" : "connect", join ? "join" : "host", c.port);
    session::Stop();
    if (!session::Start(c, g_dir)) g_note = L"The session did not start (see the newest log in ds2coop-logs).\n";
    if (!SaveConfig(c)) {
        g_note += L"ds2coop.ini could not be saved: the next game start uses the old settings.";
        LOG("[overlay] could not save ds2coop.ini (error %lu)", GetLastError());
    }
    while (!g_note.empty() && g_note.back() == L'\n') g_note.pop_back();
    g_cfg = c;
    FillFields();
    UpdateModeControls();
    RefreshStatus();
}

void Connect() { ConnectWith(Joining(), Narrow(Text(kIdAddress)), Text(kIdPort), g_cfg.steam); }

void GoTo() {
    if (g_go_target == bodies::kGoNearest) LOG("[overlay] go to the nearest player");
    else LOG("[overlay] go to player %d (%s)", g_go_target, g_go_target == 0 ? "the host" : "a guest");
    puppet::RequestGoToPartner(g_go_target);
    g_note = L"Moving you next to " +
             (g_go_target == bodies::kGoNearest ? std::wstring(L"the nearest player")
              : g_go_target == 0                ? std::wstring(L"the host")
                                                : L"guest " + std::to_wstring(g_go_target)) +
             L" (see the newest log in ds2coop-logs if nothing happens).";
    RefreshStatus();
}

void NextTarget() {  // nearest -> the host -> guest 1 -> ... (only players connected now)
    const session::Status st = session::GetStatus();
    bool connected[bodies::kPlayers] = {};
    for (int p = 0; p < session::kMaxPlayers; ++p) connected[p] = st.list[p].present && !st.list[p].you;
    g_go_target = bodies::NextGoTarget(g_go_target, connected, st.my_player);
    RefreshStatus();
}

void Disconnect();

struct Req {
    Action action;
    bool join, on;
    std::string host, port;
    int value;
};

void RunRequest(const Req& r) {
    switch (r.action) {
        case Action::connect: ConnectWith(r.join, r.host, Wide(r.port), r.on); break;
        case Action::steam_invite: steam::Invite(GetView().steam_address); break;
        case Action::disconnect: Disconnect(); break;
        case Action::friendly: SetFriendly(r.on, r.join); break;
        case Action::god:
            game::SetGodMode(r.on);
            LOG("[god] god mode %s (this game only; %u damage messages dropped so far)", r.on ? "on" : "off",
                game::GodModeDropped());
            break;
        case Action::go_to: GoTo(); break;
        case Action::welcome:
            g_cfg.welcome = r.on;
            notice::SetWelcome(r.on);
            LOG("[overlay] the welcome message: %s%s", r.on ? "on" : "off", SaveConfig(g_cfg) ? "" : " (ds2coop.ini could not be saved)");
            RefreshStatus();
            break;
        case Action::listen:
            g_cfg.listen_together = r.on;
            music::SetTogether(r.on);
            LOG("[overlay] listen together: %s%s", r.on ? "on" : "off", SaveConfig(g_cfg) ? "" : " (ds2coop.ini could not be saved)");
            RefreshStatus();
            break;
        case Action::visit:
            g_cfg.visit_host = r.on;
            visit::SetOn(r.on);
            LOG("[overlay] visit the host's world: %s%s", r.on ? "on" : "off", SaveConfig(g_cfg) ? "" : " (ds2coop.ini could not be saved)");
            RefreshStatus();
            break;
        case Action::next_target: NextTarget(); break;
        case Action::suit_colour:
            g_cfg.suit_colour = static_cast<std::uint8_t>(r.value >= 0 && r.value <= bodies::kSuitColourChoices ? r.value : 0);
            game::SetSuitChoice(g_cfg.suit_colour);
            LOG("[overlay] your suit colour: %d (0 = by player number)%s", g_cfg.suit_colour,
                SaveConfig(g_cfg) ? "" : " (ds2coop.ini could not be saved)");
            RefreshStatus();
            break;
        case Action::power_key:
            if (KeyName(r.value).empty()) break;
            g_cfg.power_key = KeyName(r.value);
            abilities::SetKey(r.value);
            LOG("[overlay] %s uses the worn character's power%s", g_cfg.power_key.c_str(),
                SaveConfig(g_cfg) ? "" : " (ds2coop.ini could not be saved)");
            break;
    }
}

void Disconnect() {
    g_note.clear();
    LOG("[overlay] disconnect");
    session::Stop();
    RefreshStatus();
}

// ---- input the game may hold ----

// A game that reads the keyboard or mouse as raw input with RIDEV_NOLEGACY stops the normal key and mouse messages
// for every window of the process, the overlay's too. While the overlay is shown, that flag is lifted (and put back).
void LiftNoLegacy() {
    UINT n = 0;
    if (GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE)) != 0 || n == 0) return;
    std::vector<RAWINPUTDEVICE> devs(n);
    if (GetRegisteredRawInputDevices(devs.data(), &n, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1)) return;
    static bool s_logged = false;
    for (UINT i = 0; i < n; ++i) {
        const RAWINPUTDEVICE& d = devs[i];
        if (!s_logged)
            LOG("[overlay] the game's raw input: page %u usage %u flags 0x%lX window %p", d.usUsagePage, d.usUsage,
                d.dwFlags, d.hwndTarget);
        if (!(d.dwFlags & RIDEV_NOLEGACY)) continue;
        RAWINPUTDEVICE lifted = d;
        lifted.dwFlags &= ~(RIDEV_NOLEGACY | RIDEV_APPKEYS | RIDEV_CAPTUREMOUSE);  // the last two need NOLEGACY
        if (RegisterRawInputDevices(&lifted, 1, sizeof(lifted))) g_restore.push_back(lifted), g_restore_to.push_back(d);
        else LOG("[overlay] could not lift no-legacy input for usage %u (error %lu)", d.usUsage, GetLastError());
    }
    s_logged = true;
}

void RestoreNoLegacy() {
    UINT n = 0;
    std::vector<RAWINPUTDEVICE> now;
    if (GetRegisteredRawInputDevices(nullptr, &n, sizeof(RAWINPUTDEVICE)) == 0 && n > 0) {
        now.resize(n);
        if (GetRegisteredRawInputDevices(now.data(), &n, sizeof(RAWINPUTDEVICE)) == static_cast<UINT>(-1)) now.clear();
    }
    for (std::size_t i = 0; i < g_restore.size(); ++i) {
        const RAWINPUTDEVICE& lifted = g_restore[i];
        bool unchanged = false;
        for (const RAWINPUTDEVICE& d : now)
            unchanged |= d.usUsagePage == lifted.usUsagePage && d.usUsage == lifted.usUsage &&
                         d.dwFlags == lifted.dwFlags && d.hwndTarget == lifted.hwndTarget;
        if (!unchanged) continue;  // the game set it again itself
        if (!RegisterRawInputDevices(&g_restore_to[i], 1, sizeof(RAWINPUTDEVICE)))
            LOG("[overlay] could not restore raw input (error %lu)", GetLastError());
    }
    g_restore.clear();
    g_restore_to.clear();
}

// ---- the window ----

LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp);

int Scale(int v, UINT dpi) { return MulDiv(v, static_cast<int>(dpi), 96); }

void Create(UINT dpi) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW;
    RECT r{0, 0, Scale(420, dpi), Scale(436, dpi)};
    AdjustWindowRectEx(&r, style, FALSE, ex);
    g_wnd = CreateWindowExW(ex, kClass, L"DS2 co-op", style, 0, 0, r.right - r.left, r.bottom - r.top, nullptr, nullptr,
                            wc.hInstance, nullptr);
    if (!g_wnd) {
        LOG("[overlay] the window could not be made (error %lu)", GetLastError());
        return;
    }
    g_font = CreateFontW(-MulDiv(9, static_cast<int>(dpi), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    const auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD st, DWORD exs, int id, int x, int y, int w, int h) {
        const HWND c = CreateWindowExW(exs, cls, text, WS_CHILD | WS_VISIBLE | st, Scale(x, dpi), Scale(y, dpi), Scale(w, dpi),
                                       Scale(h, dpi), g_wnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       wc.hInstance, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE);
    };
    add(L"BUTTON", L"Host (your partner joins you)", BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 0, kIdHost, 16, 12, 200, 22);
    add(L"BUTTON", L"Join your partner", BS_AUTORADIOBUTTON, 0, kIdJoin, 230, 12, 170, 22);
    add(L"STATIC", L"Host's address", SS_LEFT, 0, kIdAddressLabel, 16, 48, 110, 20);
    add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP | WS_GROUP, WS_EX_CLIENTEDGE, kIdAddress, 130, 44, 270, 24);
    add(L"STATIC", L"Port", SS_LEFT, 0, 0, 16, 80, 110, 20);
    add(L"EDIT", L"", ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP, WS_EX_CLIENTEDGE, kIdPort, 130, 76, 80, 24);
    add(L"BUTTON", L"Go to nearest", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdGoTo, 230, 74, 136, 28);
    add(L"BUTTON", L">", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdTarget, 370, 74, 30, 28);  // the next player to go to
    add(L"STATIC", L"Joining: leave the address empty to find the host on your network.", SS_LEFT, 0, 0, 16, 112,
        384, 20);
    add(L"BUTTON", L"Connect", BS_DEFPUSHBUTTON | WS_TABSTOP, 0, kIdConnect, 16, 146, 120, 30);
    add(L"BUTTON", L"Disconnect", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdDisconnect, 146, 146, 120, 30);
    add(L"BUTTON", L"Hide (Esc)", BS_PUSHBUTTON | WS_TABSTOP, 0, kIdHide, 276, 146, 124, 30);
    add(L"BUTTON", L"Host settings", BS_GROUPBOX, 0, 0, 10, 184, 396, 66);
    add(L"BUTTON", L"Friendly fire: players' shots hurt each other", BS_AUTOCHECKBOX | WS_TABSTOP, 0, kIdFriendly, 22,
        202, 370, 22);
    add(L"STATIC", L"", SS_LEFT, 0, kIdHostNote, 22, 224, 378, 22);
    add(L"STATIC", L"", SS_LEFT, 0, kIdStatus, 16, 258, 384, 64);
    add(L"STATIC", L"", SS_LEFT, 0, kIdPlayers, 16, 322, 384, 72);
    const std::wstring hint = g_key_name + L" shows or hides this window. Connect also saves the settings for the next game start.";
    add(L"STATIC", hint.c_str(),
        SS_LEFT, 0, 0, 16, 398, 384, 32);
}

void Hide() {
    if (!g_wnd || !IsWindowVisible(g_wnd)) return;
    ShowWindow(g_wnd, SW_HIDE);
    RestoreNoLegacy();
    if (g_game && IsWindow(g_game)) SetForegroundWindow(g_game);
}

void Show() {
    g_game = GetForegroundWindow();  // the game's window (its process is in front)
    const UINT dpi = g_game ? GetDpiForWindow(g_game) : 96;
    if (!g_wnd) Create(dpi ? dpi : 96);
    if (!g_wnd) return;
    g_note.clear();
    FillFields();
    UpdateModeControls();
    RefreshStatus();
    RECT game{}, me{};
    if (!g_game || !GetWindowRect(g_game, &game)) SystemParametersInfoW(SPI_GETWORKAREA, 0, &game, 0);
    GetWindowRect(g_wnd, &me);
    const int w = me.right - me.left, h = me.bottom - me.top;
    SetWindowPos(g_wnd, HWND_TOPMOST, game.left + (game.right - game.left - w) / 2, game.top + (game.bottom - game.top - h) / 2,
                 0, 0, SWP_NOSIZE);
    LiftNoLegacy();
    ClipCursor(nullptr);  // the game may hold the mouse inside its window
    ShowWindow(g_wnd, SW_SHOW);
    SetForegroundWindow(g_wnd);
    SetFocus(GetDlgItem(g_wnd, Joining() ? kIdAddress : kIdConnect));
}

LRESULT CALLBACK WndProc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CLOSE:
            Hide();
            return 0;
        case WM_COMMAND:
            switch (LOWORD(wp)) {
                case IDCANCEL:
                case kIdHide: Hide(); return 0;
                case IDOK:
                case kIdConnect: Connect(); return 0;
                case kIdDisconnect: Disconnect(); return 0;
                case kIdGoTo: GoTo(); return 0;
                case kIdTarget: NextTarget(); return 0;
                case kIdFriendly:
                    if (HIWORD(wp) == BN_CLICKED)
                        SetFriendly(IsDlgButtonChecked(g_wnd, kIdFriendly) == BST_CHECKED, Joining());
                    return 0;
                case kIdHost:
                case kIdJoin:
                    if (HIWORD(wp) == BN_CLICKED) {
                        UpdateModeControls();
                        RefreshStatus();
                    }
                    return 0;
            }
            break;
    }
    return DefWindowProcW(wnd, msg, wp, lp);
}

DWORD WINAPI Thread(LPVOID) {
    bool was_down = false;
    int ignored_logs = 0;
    ULONGLONG last_refresh = 0;
    for (;;) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (!m.hwnd && m.message == kMsgRequest) {  // from the menu in the game
                std::unique_ptr<Req> r(reinterpret_cast<Req*>(m.lParam));
                RunRequest(*r);
                continue;
            }
            if (!m.hwnd && m.message == kMsgShowWindow) {
                if (!g_wnd || !IsWindowVisible(g_wnd)) Show();
                continue;
            }
            if (g_wnd && IsDialogMessageW(g_wnd, &m)) continue;  // Tab, Enter, Esc
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        // The key is read, not hooked: the game sees the press too.
        const bool down = (GetAsyncKeyState(g_key) & 0x8000) != 0;
        if (down && !was_down) {
            if (OurProcessInFront() && ingame::Ready() && !(g_wnd && IsWindowVisible(g_wnd))) {
                RefreshStatus();  // the menu in the game opens with the status of now
                ingame::Toggle();
            } else if (OurProcessInFront()) {
                if (g_wnd && IsWindowVisible(g_wnd)) Hide();
                else Show();
                LOG("[overlay] %s pressed: the window is %s%s", g_cfg.overlay_key.c_str(),
                    g_wnd && IsWindowVisible(g_wnd) ? "shown" : "hidden",
                    ingame::Ready() ? "" : " (the menu in the game is not ready: off, or no swapchain of the game seen)");
            } else if (ignored_logs < 10) {  // another program's window is in front (the key is left to it)
                ++ignored_logs;
                const HWND fg = GetForegroundWindow();
                DWORD pid = 0;
                GetWindowThreadProcessId(fg, &pid);
                wchar_t cls[128] = L"";
                if (fg) GetClassNameW(fg, cls, 128);
                LOG("[overlay] %s pressed but the game is not in front (window %p, class %ls, process %lu; the game is %lu)",
                    g_cfg.overlay_key.c_str(), static_cast<void*>(fg), cls, pid, GetCurrentProcessId());
            }
        }
        was_down = down;
        const ULONGLONG now = GetTickCount64();
        if (((g_wnd && IsWindowVisible(g_wnd)) || ingame::Visible()) && now - last_refresh >= 250) {
            last_refresh = now;
            RefreshStatus();
        }
    }
}

}  // namespace

View GetView() {
    AcquireSRWLockShared(&g_view_lock);
    View v = g_view;
    ReleaseSRWLockShared(&g_view_lock);
    return v;
}

void Request(Action action, bool join, const std::string& host, const std::string& port, bool on, int value) {
    auto* r = new Req{action, join, on, host, port, value};
    if (!g_thread_id || !PostThreadMessageW(g_thread_id, kMsgRequest, 0, reinterpret_cast<LPARAM>(r))) delete r;
}

void ShowWindowInstead() {
    if (g_thread_id) PostThreadMessageW(g_thread_id, kMsgShowWindow, 0, 0);
}

void Start(const Config& config, const std::wstring& mod_dir) {
    g_cfg = config;
    game::SetSuitChoice(config.suit_colour);
    {
        View v;
        v.join_saved = !config.host_address.empty();
        v.host_address = config.host_address;
        v.port = config.port;
        v.steam = config.steam;
        v.status = "Not connected.";
        g_view = v;
    }
    g_dir = mod_dir;
    g_key = OverlayKeyCode(config.overlay_key);
    g_key_name = Wide(config.overlay_key);
    if (HANDLE t = CreateThread(nullptr, 0, Thread, nullptr, 0, &g_thread_id)) {
        CloseHandle(t);
        LOG("[overlay] %s opens the co-op window", config.overlay_key.c_str());
    }
}

}  // namespace ds2coop::overlay
