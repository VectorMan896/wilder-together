#pragma once
// ds2coop.ini next to the mod DLL. The game's first start with the mod writes it (kDefaultConfigText); later versions only
// add the settings it lacks (AddMissingSettings), so the players' own settings stay across updates.
#include <cstdint>
#include <string>

namespace ds2coop {

enum class CoopRole { off, host, guest };

struct Config {
    CoopRole role = CoopRole::off;
    std::uint16_t port = 47823;
    std::string host_address;  // guest: the host's IPv4 address or host name
    std::string join_code;     // optional, both: empty (the default) = no code, anyone who reaches the host's port joins;
                               // a fixed code here must be the same on every PC (it is the link key)
    bool steam = false;        // host: friends may join over Steam too, with steam_code (steam.cpp)
    std::string steam_code;    // host: made when it is first needed, then kept, so a guest's saved address stays good
    int max_players = 3;       // host: players at once, the host included (2..4; 4 only for tests): one guest more is
                               // told "full". 2 = the two-player mod's limit
    std::string overlay_key = "Delete";  // the key that shows / hides the co-op window (a name from OverlayKeyCode)
    std::string like_key = "Home";  // the key that gives the nearest player a like (as overlay_key), or "off" (likes.cpp)
    std::string power_key = "F";  // the key that uses the worn character's power, or "off" (abilities.cpp)
    bool debug_keys = false;   // test hotkeys in the game (F7 partner Player, F8 / F9 create / remove the partner's body,
                               // F10 the body follows you, for tests on one PC)
    bool guest_saves = true;   // guest: the game saves as usual (after a backup of the saves at the first connection);
                               // false: no save is written while a session has been up (the old rule)
    bool shared_floor = true;  // both: cargo on the host's floor is shared (docs/re/floor-cargo-spec.md, M1); while it is
                               // on, the guest's saves are blocked during a session (as guest_saves=0)
    bool label_probe = true;     // both: log who shows player names and what cargo records carry (labelprobe.cpp)
    bool porter_names = true;    // both: a piece another player put down shows their name on its label (porters.cpp)
    bool block_online = true;    // each game: the game's own online system never signs in (offline.cpp)
    bool welcome = true;         // each game: what is new in a build, once, in the game's dialog (notice.cpp)
    bool listen_together = false;  // each game: the song another player starts plays here too, and yours there (music.cpp)
    std::uint8_t suit_colour = 0;  // each game: your suit's colour, 0 = by player number, else bodies::SuitColour + 1
    bool ingame_menu = true;     // each game: overlay_key opens the co-op menu drawn inside the game (0: the separate window)
    bool overlay_log = true;     // both: log the swapchain, window input and the game's toasts (in-game overlay stage 0)
    bool enemy_log = true;       // both: log enemies' knock-outs, camps' alert and nearby MULEs (reads only)
    bool partner_shot_audio = true;  // local positional sound cue for remote shots
    bool friendly_fire = false;  // host: players' shots hurt each other (the host decides hits; guests' value unused).
                                 // Set in the co-op window (F12) by the host; not built into combat yet (issue #7)
    bool feed = true;            // each game: co-op messages in the game's info log at the left of the screen
    bool feed_debug = false;     // each game: test lines there too (takes, matches, misses)
    bool enemy_sync = true;      // each game: the partners' MULE knock-outs and camp alerts happen here too (needs
                                 // enemy_log). Replaces enemy_outcomes (old inis wrote 0 there; it is now ignored)
    bool shared_pickups = true;  // both: a crystal or cryptobiote one picks up vanishes in the other's world too
    bool order_cargo = false;  // every player (experiment): shared orders with split cargo (sharedcargo.cpp,
                               // docs/re/shared-orders-design.md); false: the host's orders start without cargo on guests
    bool area_sync = true;     // guests: the host's connected network areas are connected in this game too (qpid.cpp;
                               // upgrade only); false: this game's areas stay as its own save has them
    bool record_partner = false;  // each game: the other players' messages into ds2coop-logs\partner-<time>.rec
    std::string replay_partner;   // a recording to play back as a ghost partner (this game hosts); empty: off
    bool trace = false;        // the play-session logger: cargo, menus, missions and pausing into ds2coop.log
    std::string player_name;   // both: the name the others see on cargo you put down (empty: your online name in the
                               // game if it has one, else "Player N"); cut to 32 bytes, no markup characters
};

// Parses `text` (key=value lines; ';' or '#' starts a comment). Unknown keys and bad values are reported in *warnings.
Config ParseConfig(const std::string& text, std::string* warnings);

// `text` (a ds2coop.ini) with role, port, host_address and join_code set to `c`'s: each key's line is replaced (its
// comment goes), missing keys are added at the end; every other line stays as it is.
std::string UpdateConfigText(const std::string& text, const Config& c);

// The Windows virtual-key code of a key name for overlay_key: F1..F24, Insert, Delete, Home, End, PageUp, PageDown,
// Pause, ScrollLock, NumLock, or a letter / digit (case does not matter). 0 if the name is not one of those.
int OverlayKeyCode(const std::string& name);
std::string KeyName(int vk);  // the other way; "" for a key without a name

// `text` (a ds2coop.ini) with every setting of kDefaultConfigText it lacks added at the end, each with the comment
// above it there; every line it has stays as it is. `text` itself when nothing is missing. "" gives the whole default.
std::string AddMissingSettings(const std::string& text);

// The file a fresh install gets.
extern const char kDefaultConfigText[];

// The ini this game uses, next to the DLL: ds2coop.ini, or ds2coop.<N>.ini when this is the Nth copy of DS2 running
// on this PC (tests on one PC; set at start-up by dllmain.cpp).
extern std::wstring g_ini_name;

// For a second copy on this PC: `text` (the first copy's ini) set to join the first copy at 127.0.0.1 as a guest that
// never saves (guest_saves=0). The rest stays as it is.
std::string SecondCopyConfigText(const std::string& text);

}  // namespace ds2coop
