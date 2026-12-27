#include "mod/config.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <iterator>
#include <utility>
#include <vector>

#include "mod/bodies_logic.hpp"

namespace ds2coop {

std::wstring g_ini_name = L"ds2coop.ini";

const char kDefaultConfigText[] =
    "; DS2 co-op settings, kept across updates: a new version only adds the settings it brings, at the end.\n"
    "\n"
    "; off | host | guest. The host changes this to host; guests leave it\n"
    "role=guest\n"
    "\n"
    "; UDP port. The host's firewall (and router, without a VPN) must let it in.\n"
    "port=47823\n"
    "\n"
    "; guest only: the host's address (a Tailscale / ZeroTier address, or a public IP with a forwarded port);\n"
    "; leave it empty to find the host on your network. Or the code a host on Steam gave you\n"
    "host_address=\n"
    "\n"
    "; host only: players at once, you included (2, 3 or 4). Guests beyond it are told the session is full\n"
    "max_players=3\n"
    "\n"
    "; optional, both players: a fixed join code (the same on every PC). Empty = no code: anyone who reaches the\n"
    "; host's port can join, and the guests simply connect (no code to copy)\n"
    "join_code=\n"
    "\n"
    "; host only: 1 = friends can join over Steam too, with a code or an invitation from the co-op menu. Everybody\n"
    "; needs the game from Steam, signed in\n"
    "steam=0\n"
    "\n"
    "; host only: the secret part of your Steam code, made by the mod. Empty it before the game starts for a new one\n"
    "steam_code=\n"
    "\n"
    "; the key that shows / hides the co-op window in the game: F1..F24, Home, End, PageUp, PageDown, Insert, ...\n"
    "overlay_key=Delete\n"
    "\n"
    "; the key that gives the nearest player (within 10 m) a like, a real one in their game: a name as above, or off\n"
    "like_key=Home\n"
    "\n"
    "; the key that uses the power of the character you wear (Fragile, Tomorrow, Rainy): a name as above, or off\n"
    "power_key=F\n"
    "\n"
    "; guest only: 1 = your game saves as usual while connected (your saves are first backed up into\n"
    "; Documents\\DEATH STRANDING 2 - ON THE BEACH\\ds2coop-backups);\n"
    "; 0 = it saves nothing from your first connection until you close the game\n"
    "guest_saves=1\n"
    "\n"
    "; both players: 1 = cargo on the host's floor shows in the guest's world and either can pick it up (first version:\n"
    "; the guest's game saves nothing while connected); 0 = off\n"
    "shared_floor=1\n"
    "\n"
    "; optional, both players: the name the others see on cargo you put down and in the co-op window. Empty =\n"
    "; Player 1, 2, ... (your number in the session). Text after ; or # is a comment\n"
    "player_name=\n"
    "\n"
    "; both players: 1 = a chiral crystal or cryptobiote one of you picks up vanishes in the other's world too\n"
    "shared_pickups=1\n"
    "\n"
    "; every player (experiment, set it the same on all PCs): 1 = shared orders with split cargo: the host's standard\n"
    "; orders start in every game WITH their cargo; whoever takes a piece has it, and its copies in the other games are\n"
    "; put away, put down and handed in where that player does. 0 = the host's orders start without cargo\n"
    "order_cargo=0\n"
    "\n"
    "; guests: 1 = the network areas the host has connected (and their network level) are connected in your game too;\n"
    "; never disconnected or lowered, never an area you have not found. 0 = your areas stay as your save has them\n"
    "area_sync=1\n"
    "\n"
    "; tests: 1 = record what the other players' games send into ds2coop-logs\\partner-<date-time>.rec (a few MB a\n"
    "; minute); 0 = off\n"
    "record_partner=0\n"
    "\n"
    "; tests on your own: the name of a recording in ds2coop-logs (or a full path) to play back as a ghost partner,\n"
    "; again and again; this game hosts while it plays. Empty = off\n"
    "replay_partner=\n"
    "\n"
    "; both players: 1 = log enemies (knock-outs, camp alert, MULEs near you) for the enemy sync work; changes nothing\n"
    "enemy_log=1\n"
    "\n"
    "; each player, for their own world (needs enemy_log=1): 1 = a MULE another player knocks out is knocked out in\n"
    "; your world too (a kill as a faint; only the same MULE, within 5 m, still standing here), and a camp another\n"
    "; player sets off goes on alert here too when you are both within 150 m of it. Test feature: 0 = off\n"
    "enemy_sync=1\n"
    "\n"
    "; host only (the host decides hits): 1 = players' shots hurt each other. Also a switch in the co-op window\n"
    "friendly_fire=0\n"
    "; remote firing cue through Windows default audio output (independent of game volume): 0 off, 1 on\n"
    "partner_shot_audio=1\n"
    "\n"
    "; each player: 1 = co-op messages (players joining and leaving, a partner's knock-out or alarm, faults) in the\n"
    "; game's own feed at the left of the screen; feed_debug=1 adds test lines there\n"
    "feed=1\n"
    "feed_debug=0\n"
    "\n"
    "; each player: 1 = the menu key opens the co-op menu drawn inside the game's own frames; 0 = the separate co-op\n"
    "; window (also used whenever the menu in the game cannot start)\n"
    "ingame_menu=1\n"
    "\n"
    "; both players: 1 = log how the game draws (swapchain, frame generation), its window input and its own toast\n"
    "; messages, for drawing the co-op window inside the game later; changes nothing\n"
    "overlay_log=1\n"
    "\n"
    "; both: 1 = log which game code shows player names (on cargo, floating names) and what a cargo record carries,\n"
    "; to build the owner names on dropped cargo; log only, a few hundred lines at most; 0 = off\n"
    "label_probe=1\n"
    "\n"
    "; both: 1 = cargo another player put down shows their name (player_name) on its floating label, the way the\n"
    "; game shows other porters' cargo online; 0 = off\n"
    "porter_names=1\n"
    "\n"
    "; each game: 1 = the game's own online system (other porters' structures, likes, signs) never signs in, so it\n"
    "; raises no network errors; the host shares the structures you place instead; 0 = leave it alone\n"
    "block_online=1\n"
    "\n"
    "; each game: 1 = after an update, what is new and the known issues show once in the game's own dialog; 0 = never\n"
    "welcome=1\n"
    "\n"
    "; each game: 1 = listen together: a song one player starts plays for the others who have this on too\n"
    "listen_together=0\n"
    "\n"
    "; each game: your suit's light colour, as the others see it too: 0 = by player number (host blue, guests purple\n"
    "; and amber), 1 blue, 2 purple, 3 amber, 4 teal, 5 green, 6 red, 7 pink, 8 yellow, 9 lime, 10 white.\n"
    "; The Settings tab of the menu changes it\n"
    "suit_colour=0\n"
    "\n"
    "; test builds: 1 writes the play-session log (cargo, menus, tutorials, story flags) into the run's log\n"
    "trace=1\n"
    "\n"
    "; test keys: 1 = F6 probe, F7/F8 make test bodies (stand-ins), F9 removes the newest body, F10 bodies follow you,\n"
    "; F11 skeleton log. Only for one-PC tests. Keep 0 otherwise\n"
    "debug_keys=0\n";

namespace {
std::string Trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
}  // namespace

Config ParseConfig(const std::string& text, std::string* warnings) {
    Config c;
    auto warn = [&](const std::string& w) {
        if (warnings) *warnings += w + "\n";
    };
    std::size_t pos = 0;
    int line_no = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(pos, end - pos);
        pos = end + 1;
        ++line_no;
        if (const auto cut = line.find_first_of(";#"); cut != std::string::npos) line.resize(cut);
        line = Trim(line);
        if (line.empty()) continue;
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            warn("line " + std::to_string(line_no) + ": no '='");
            continue;
        }
        const std::string k = Trim(line.substr(0, eq)), v = Trim(line.substr(eq + 1));
        if (k == "role") {
            if (v == "off") c.role = CoopRole::off;
            else if (v == "host") c.role = CoopRole::host;
            else if (v == "guest") c.role = CoopRole::guest;
            else warn("role: '" + v + "' is not off, host or guest");
        } else if (k == "port") {
            char* e = nullptr;
            const long p = std::strtol(v.c_str(), &e, 10);
            if (v.empty() || *e || p < 1 || p > 65535) warn("port: '" + v + "' is not 1-65535");
            else c.port = static_cast<std::uint16_t>(p);
        } else if (k == "host_address") {
            c.host_address = v;
        } else if (k == "listen_together") {
            if (v == "0") c.listen_together = false;
            else if (v == "1") c.listen_together = true;
            else warn("listen_together: '" + v + "' is not 0 or 1");
        } else if (k == "steam") {
            if (v == "0") c.steam = false;
            else if (v == "1") c.steam = true;
            else warn("steam: '" + v + "' is not 0 or 1");
        } else if (k == "steam_code") {
            c.steam_code = v;
        } else if (k == "join_code") {
            c.join_code = v;
        } else if (k == "max_players") {
            char* e = nullptr;
            const long m = std::strtol(v.c_str(), &e, 10);
            if (v.empty() || *e || m < 2 || m > 4) warn("max_players: '" + v + "' is not 2, 3 or 4");
            else c.max_players = static_cast<int>(m);
        } else if (k == "overlay_key") {
            if (OverlayKeyCode(v)) c.overlay_key = v;
            else warn("overlay_key: '" + v + "' is not a key name (F1..F24, Home, End, PageUp, PageDown, ...)");
        } else if (k == "like_key") {
            if (OverlayKeyCode(v) || v == "off") c.like_key = v;
            else warn("like_key: '" + v + "' is not a key name or off");
        } else if (k == "power_key") {
            if (OverlayKeyCode(v) || v == "off") c.power_key = v;
            else warn("power_key: '" + v + "' is not a key name or off");
        } else if (k == "guest_saves") {
            if (v == "0") c.guest_saves = false;
            else if (v == "1") c.guest_saves = true;
            else warn("guest_saves: '" + v + "' is not 0 or 1");
        } else if (k == "shared_floor") {
            if (v == "0") c.shared_floor = false;
            else if (v == "1") c.shared_floor = true;
            else warn("shared_floor: '" + v + "' is not 0 or 1");
        } else if (k == "porter_names") {
            if (v == "0") c.porter_names = false;
            else if (v == "1") c.porter_names = true;
            else warn("porter_names: '" + v + "' is not 0 or 1");
        } else if (k == "suit_colour") {
            int n = -1;
            const auto [end, error] = std::from_chars(v.data(), v.data() + v.size(), n);
            if (error == std::errc{} && end == v.data() + v.size() && n >= 0 && n <= bodies::kSuitColourChoices) c.suit_colour = static_cast<std::uint8_t>(n);
            else warn("suit_colour: '" + v + "' is not 0 to " + std::to_string(bodies::kSuitColourChoices));
        } else if (k == "welcome") {
            if (v == "0") c.welcome = false;
            else if (v == "1") c.welcome = true;
            else warn("welcome: '" + v + "' is not 0 or 1");
        } else if (k == "block_online") {
            if (v == "0") c.block_online = false;
            else if (v == "1") c.block_online = true;
            else warn("block_online: '" + v + "' is not 0 or 1");
        } else if (k == "label_probe") {
            if (v == "0") c.label_probe = false;
            else if (v == "1") c.label_probe = true;
            else warn("label_probe: '" + v + "' is not 0 or 1");
        } else if (k == "ingame_menu") {
            if (v == "0") c.ingame_menu = false;
            else if (v == "1") c.ingame_menu = true;
            else warn("ingame_menu: '" + v + "' is not 0 or 1");
        } else if (k == "overlay_log") {
            if (v == "0") c.overlay_log = false;
            else if (v == "1") c.overlay_log = true;
            else warn("overlay_log: '" + v + "' is not 0 or 1");
        } else if (k == "enemy_sync") {
            if (v == "0") c.enemy_sync = false;
            else if (v == "1") c.enemy_sync = true;
            else warn("enemy_sync: '" + v + "' is not 0 or 1");
        } else if (k == "enemy_outcomes") {
            // The test switch before enemy_sync: every ini written before 2026-12-11 evening says 0. Ignored.
        } else if (k == "partner_shot_audio") {
            if (v == "0" || v == "1") c.partner_shot_audio = v == "1";
            else warn("partner_shot_audio must be 0 or 1");
        } else if (k == "friendly_fire") {
            if (v == "0") c.friendly_fire = false;
            else if (v == "1") c.friendly_fire = true;
            else warn("friendly_fire: '" + v + "' is not 0 or 1");
        } else if (k == "feed") {
            if (v == "0") c.feed = false;
            else if (v == "1") c.feed = true;
            else warn("feed: '" + v + "' is not 0 or 1");
        } else if (k == "feed_debug") {
            if (v == "0") c.feed_debug = false;
            else if (v == "1") c.feed_debug = true;
            else warn("feed_debug: '" + v + "' is not 0 or 1");
        } else if (k == "enemy_log") {
            if (v == "0") c.enemy_log = false;
            else if (v == "1") c.enemy_log = true;
            else warn("enemy_log: '" + v + "' is not 0 or 1");
        } else if (k == "shared_pickups") {
            if (v == "0") c.shared_pickups = false;
            else if (v == "1") c.shared_pickups = true;
            else warn("shared_pickups: '" + v + "' is not 0 or 1");
        } else if (k == "send_dumps") {
            // The guest-to-host log transfer was removed (the owner, 2026-12-18); old inis still have it. Ignored.
        } else if (k == "order_cargo") {
            if (v == "0") c.order_cargo = false;
            else if (v == "1") c.order_cargo = true;
            else warn("order_cargo: '" + v + "' is not 0 or 1");
        } else if (k == "area_sync") {
            if (v == "0") c.area_sync = false;
            else if (v == "1") c.area_sync = true;
            else warn("area_sync: '" + v + "' is not 0 or 1");
        } else if (k == "record_partner") {
            if (v == "0") c.record_partner = false;
            else if (v == "1") c.record_partner = true;
            else warn("record_partner: '" + v + "' is not 0 or 1");
        } else if (k == "replay_partner") {
            c.replay_partner = v;
        } else if (k == "player_name") {
            c.player_name = v;
        } else if (k == "trace") {
            if (v == "0") c.trace = false;
            else if (v == "1") c.trace = true;
            else warn("trace: '" + v + "' is not 0 or 1");
        } else if (k == "debug_keys") {
            if (v == "0") c.debug_keys = false;
            else if (v == "1") c.debug_keys = true;
            else warn("debug_keys: '" + v + "' is not 0 or 1");
        } else {
            warn("unknown setting '" + k + "'");
        }
        if (end == text.size()) break;
    }
    return c;
}

static constexpr std::pair<const char*, int> kNamedKeys[] = {{"INSERT", 0x2D}, {"DELETE", 0x2E}, {"DEL", 0x2E}, {"HOME", 0x24}, {"END", 0x23},
                                                             {"PAGEUP", 0x21}, {"PAGEDOWN", 0x22}, {"PAUSE", 0x13},
                                                             {"SCROLLLOCK", 0x91}, {"NUMLOCK", 0x90}};

std::string KeyName(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, static_cast<char>(vk));
    if (vk >= 0x70 && vk < 0x70 + 24) return "F" + std::to_string(vk - 0x70 + 1);
    for (const auto& [key, code] : kNamedKeys)
        if (vk == code) return key;
    return "";
}

int OverlayKeyCode(const std::string& name) {
    std::string n;
    for (const char ch : name) n += static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    if (n.size() == 1 && ((n[0] >= 'A' && n[0] <= 'Z') || (n[0] >= '0' && n[0] <= '9'))) return n[0];
    if (n.size() >= 2 && n[0] == 'F') {
        char* end = nullptr;
        const long f = std::strtol(n.c_str() + 1, &end, 10);
        if (!*end && f >= 1 && f <= 24) return 0x70 + static_cast<int>(f - 1);  // VK_F1..VK_F24
    }
    for (const auto& [key, vk] : kNamedKeys)
        if (n == key) return vk;
    return 0;
}

namespace {
// The key of one ini line ("" for a comment, a blank line or a line without '=').
std::string LineKey(std::string line) {
    if (const auto cut = line.find_first_of(";#"); cut != std::string::npos) line.resize(cut);
    const auto eq = line.find('=');
    return eq == std::string::npos ? "" : Trim(line.substr(0, eq));
}
}  // namespace

std::string AddMissingSettings(const std::string& text) {
    std::vector<std::string> have;
    for (std::size_t pos = 0; pos < text.size();) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        if (std::string k = LineKey(text.substr(pos, end - pos)); !k.empty()) have.push_back(std::move(k));
        pos = end + 1;
    }
    const std::string nl = text.find("\r\n") != std::string::npos || text.empty() ? "\r\n" : "\n";
    std::string out = text, block;  // block: the comment lines above the next default key
    const std::string def = kDefaultConfigText;
    for (std::size_t pos = 0; pos < def.size();) {
        std::size_t end = def.find('\n', pos);
        if (end == std::string::npos) end = def.size();
        const std::string line = def.substr(pos, end - pos);
        pos = end + 1;
        const std::string k = LineKey(line);
        if (k.empty()) {
            block = Trim(line).empty() ? "" : block + line + nl;
            continue;
        }
        if (std::find(have.begin(), have.end(), k) == have.end()) {
            if (!out.empty() && out.back() != '\n') out += nl;
            if (!out.empty()) out += nl;
            out += block + line + nl;
        }
        block.clear();
    }
    return out;
}

std::string UpdateConfigText(const std::string& text, const Config& c) {
    const char* role = c.role == CoopRole::host ? "host" : c.role == CoopRole::guest ? "guest" : "off";
    const std::pair<std::string, std::string> keys[] = {
        {"role", role}, {"port", std::to_string(c.port)}, {"host_address", c.host_address}, {"join_code", c.join_code},
        {"steam", c.steam ? "1" : "0"}, {"steam_code", c.steam_code},
        {"friendly_fire", c.friendly_fire ? "1" : "0"}, {"welcome", c.welcome ? "1" : "0"},
        {"listen_together", c.listen_together ? "1" : "0"},
        {"suit_colour", std::to_string(c.suit_colour)}, {"power_key", c.power_key}};
    bool done[std::size(keys)] = {};
    const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::string out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = text.find('\n', pos);
        const std::size_t next = end == std::string::npos ? text.size() : end + 1;
        if (end == std::string::npos) end = text.size();
        std::string code = text.substr(pos, end - pos);
        if (const auto cut = code.find_first_of(";#"); cut != std::string::npos) code.resize(cut);
        const auto eq = code.find('=');
        const std::string k = eq == std::string::npos ? "" : Trim(code.substr(0, eq));
        bool replaced = false;
        for (std::size_t i = 0; i < std::size(keys); ++i) {
            if (k != keys[i].first) continue;
            if (!done[i]) out += keys[i].first + "=" + keys[i].second + nl;  // a repeated key: only the first stays
            done[i] = replaced = true;
        }
        if (!replaced) out += text.substr(pos, next - pos);
        pos = next;
    }
    if (!out.empty() && out.back() != '\n') out += nl;
    for (std::size_t i = 0; i < std::size(keys); ++i)
        if (!done[i]) out += keys[i].first + "=" + keys[i].second + nl;
    return out;
}

std::string SecondCopyConfigText(const std::string& text) {
    std::string warnings;
    Config c = ParseConfig(text, &warnings);
    c.role = CoopRole::guest;
    c.host_address = "127.0.0.1";
    std::string out = UpdateConfigText(text, c);
    // guest_saves=0 (AddMissingSettings has put the line in already when it was missing).
    for (std::size_t at = 0; (at = out.find("guest_saves=", at)) != std::string::npos; at += 12)
        if (at == 0 || out[at - 1] == '\n') {
            const std::size_t end = out.find('\n', at);
            out.replace(at, (end == std::string::npos ? out.size() : end) - at, "guest_saves=0");
        }
    return out;
}

}  // namespace ds2coop
