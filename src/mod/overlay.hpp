#pragma once
// The co-op window: overlay_key (Delete by default) shows it over the game (and hides it again; Esc hides it too). Host or join, the host's
// address, port and join code, Connect / Reconnect / Disconnect, and what the link is doing. Connect saves the
// settings to ds2coop.ini, so the next game start connects the same way.
//
// It is a plain window kept above the game on its own thread, not drawn into the game's frames: it cannot clash with
// the game's renderer, frame generation or the Steam overlay. It shows over a borderless or windowed game, not over
// exclusive fullscreen.
#include <string>

#include "mod/config.hpp"

namespace ds2coop::overlay {

// Starts the window's thread (the window is made the first time it is shown). `config`: the settings the game
// started with; `mod_dir`: the folder of ds2coop.ini.
void Start(const Config& config, const std::wstring& mod_dir);

// ---- For the menu drawn inside the game (ingame.cpp): the same status and the same actions as this window ----

// What the co-op window shows, kept up to date (every 250 ms while either menu is open). UTF-8. Any thread.
struct View {
    std::string toggle = "Delete";
    CoopRole role = CoopRole::off;     // the running session's (off: none)
    bool join_saved = false;           // not connected: ds2coop.ini says join (a host address is saved)
    std::string host_address;          // ds2coop.ini's
    unsigned port = 0;                 // the session's, else ds2coop.ini's
    std::string status, players, note; // as in the window
    std::string go_label = "Go to nearest";
    bool connected = false, many = false, friendly = false, god = false, welcome = true, listen = false, visit = false;
    bool steam = false;         // ds2coop.ini's: a host lets friends join over Steam
    std::string steam_problem;  // why Steam cannot be used now, "" when it can
    std::string steam_address;  // hosting with Steam on: what friends paste as the host's address (a secret)
    int suit_colour = 0;  // ds2coop.ini's (bodies::PickedColour)
};
View GetView();

enum class Action { connect, disconnect, friendly, go_to, next_target, god, welcome, listen, visit, suit_colour, power_key, steam_invite };
// Runs the action on this window's thread, as its buttons do. god: `on` (this game only, a testing switch). connect: `join`, `host`, `port` as typed, a host's `on` = friends may join over Steam; steam_invite: Steam's friend picker; friendly:
// `on` (refused unless this game is or will be the host: `join` false when not connected).
// suit_colour: `value` (0 = by player number, else bodies::SuitColour + 1), saved in ds2coop.ini. power_key: `value` is a key KeyName names, saved too.
void Request(Action action, bool join = false, const std::string& host = {}, const std::string& port = {}, bool on = false,
             int value = 0);

// The menu inside the game could not start: show this window instead (any thread).
void ShowWindowInstead();

}  // namespace ds2coop::overlay
