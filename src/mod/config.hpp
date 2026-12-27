#pragma once
// ds2coop.ini next to the mod DLL. The game's first start with the mod writes it (kDefaultConfigText); later versions only
// add the settings it lacks (AddMissingSettings), so the players' own settings stay across updates.
#include <cstdint>
#include <string>

namespace ds2coop {

enum class CoopRole { off, host, guest };

struct Config {
    // Not settings: the same in every game, so that players and tests compare like with like (the owner, 2026-12-27:
    // "baked in settings work best for consistent testing"; two players without order_cargo never got the other's order).
    static constexpr bool shared_floor = true;    // cargo on the host's floor is shared (docs/re/floor-cargo-spec.md)
    static constexpr bool shared_pickups = true;  // a crystal or cryptobiote one picks up vanishes in the other's world too
    static constexpr bool order_cargo = true;     // orders are shared (sharedcargo.cpp, docs/re/shared-orders-design.md)
    static constexpr bool area_sync = true;       // the host's network areas are connected in a guest's game (qpid.cpp)
    static constexpr bool enemy_sync = true;      // the partners' MULE knock-outs and camp alerts happen here too
    static constexpr bool enemy_log = true;       // log enemies' knock-outs, alerts and nearby MULEs (enemy_sync needs it)
    static constexpr bool porter_names = true;    // a piece another player put down shows their name (porters.cpp)
    static constexpr bool block_online = true;    // the game's own online system never signs in (offline.cpp)
    static constexpr bool partner_shot_audio = true;  // a sound where a partner shoots
    static constexpr bool feed = true;            // co-op messages in the game's own feed
    static constexpr bool ingame_menu = true;     // the menu inside the game (the window when that cannot start)
    static constexpr bool overlay_log = true;     // log the swapchain, window input and the game's toasts
    static constexpr bool label_probe = true;     // log who shows player names (labelprobe.cpp)
    static constexpr bool trace = true;           // the play-session log (trace.cpp)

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
    bool welcome = true;         // each game: what is new in a build, once, in the game's dialog (notice.cpp)
    bool listen_together = false;  // each game: the song another player starts plays here too, and yours there (music.cpp)
    bool visit_host = false;     // each game: joining, play in the host's world; your own is not changed (visit.cpp)
    std::uint8_t suit_colour = 0;  // each game: your suit's colour, 0 = by player number, else bodies::SuitColour + 1
    bool friendly_fire = false;  // host: players' shots hurt each other (the host decides hits; guests' value unused).
                                 // Set in the co-op window (F12) by the host; not built into combat yet (issue #7)
    bool feed_debug = false;     // each game: test lines there too (takes, matches, misses)
    bool record_partner = false;  // each game: the other players' messages into ds2coop-logs\partner-<time>.rec
    std::string replay_partner;   // a recording to play back as a ghost partner (this game hosts); empty: off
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
