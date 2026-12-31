#pragma once
// The co-op session inside the game: the link to the other players on its own thread (host + up to 3 guests).
// The game thread hands it the local player's pose and takes each other player's; only the newest of each is kept.
#include <memory>
#include <string>

#include "mod/config.hpp"
#include "mod/motion.hpp"
#include "net/boss.hpp"
#include "net/creatures.hpp"
#include "net/truckguns.hpp"
#include "net/hookline.hpp"
#include "net/hits.hpp"
#include "net/voicelines.hpp"
#include "net/decoys.hpp"
#include "net/watchers.hpp"
#include "net/grabs.hpp"
#include "net/mules.hpp"
#include "net/party.hpp"
#include "net/rescue.hpp"
#include "net/markers.hpp"
#include "net/ordercargo.hpp"
#include "net/anim.hpp"
#include "net/gear.hpp"
#include "net/cargo.hpp"
#include "net/backpack.hpp"
#include "net/dirt.hpp"
#include "net/worn.hpp"
#include "net/weather.hpp"
#include "net/picks.hpp"
#include "net/qpid.hpp"
#include "net/shots.hpp"
#include "net/throws.hpp"
#include "net/specials.hpp"
#include "net/posts.hpp"
#include "net/events.hpp"
#include "net/enemies.hpp"
#include "net/flight.hpp"
#include "net/floor.hpp"
#include "net/orders.hpp"
#include "net/scenesteps.hpp"
#include "net/stock.hpp"
#include "net/wheel.hpp"
#include "net/score.hpp"
#include "net/pickups.hpp"
#include "net/pulses.hpp"
#include "net/likes.hpp"
#include "net/music.hpp"
#include "net/repair.hpp"
#include "net/link.hpp"
#include "net/pose.hpp"
#include "net/roster.hpp"

namespace ds2coop::session {

// Starts the network thread. `mod_dir` is the ds2coop folder (files.hpp). No join code by default (the players simply
// connect); a fixed join_code in ds2coop.ini is used as it is. A guest that loses or cannot reach the host keeps
// trying again (host_address, or the LAN search) until Stop. False if role is off or a session is running. Start and Stop may be called from any thread (not the game thread: Stop waits for the network
// thread).
bool Start(const Config& config, const std::wstring& mod_dir);
// Friendly fire (players' shots hurt each other): the host's setting decides, as the host decides hits. Any thread.
// Set at Start from the ini and by the co-op window's switch.
void SetFriendlyFire(bool on);
bool FriendlyFire();
void Stop();
// Whether a session is running (co-op on).
bool Active();

// Players are numbered by link slot (docs/three-player.md, "Network"): 0 the host, 1..3 the guests. The host relays
// the guests' messages to each other, so every game gets every other player's pose, gear, cargo, backpack, dirt,
// pulses and pick-ups, each in that player's own mailbox. Up to max_players (ds2coop.ini) at once.
inline constexpr int kMaxPlayers = net::kMaxPlayers;

// For the overlay: what the session is doing now.
struct Status {
    CoopRole role = CoopRole::off;  // off: no session
    net::State state = net::State::idle;
    std::uint16_t port = 0;
    std::string host_address;  // guest
    std::string join_code;     // the code in use ("" = none)
    std::string problem;       // why the link failed or does not start, or ""
    std::uint32_t rtt_ms = 0;  // guest: to the host; host: the largest of the guests'
    int partners = 0;          // other players connected now
    int my_player = -1;        // 0 host, 1..3 a guest's slot, -1 not known yet
    std::string players;       // "host, guest 1 (you), guest 2", or ""
    // Per player number (0 the host, 1..3 the guests), for the co-op window's player list (updated every second).
    struct Player {
        bool present = false;   // connected now (or, for `you`, this game)
        bool you = false;       // this game
        bool has_char = false;  // their newest pose has a character (not loading); unknown for you
        bool elsewhere = false; // they are on another continent
        bool direct = false;    // a link of this game's own (the host's guests; a guest's host): address and rtt are
                                // measured here; else (another guest, seen on a guest) the host's roster's rtt
        std::string address;    // "ip:port" of a direct link, else ""
        std::uint32_t rtt_ms = 0;
    };
    Player list[kMaxPlayers];
};
Status GetStatus();
// Whether any other player is connected now (false again once they leave or the link times out, 10 s without
// packets). On a guest: the host.
bool PartnerConnected();
// This game's player number: 0 the host, 1..3 a guest's slot (from the host's WELCOME / ROSTER), -1 not known yet.
int MyPlayer();
// The number of the host's world (net/roster.hpp): yours when you host, else the roster's; 0 not known. Any thread.
// NewWorld: this game goes to another save or to the title. What was said in the old world is not used any more.
std::uint32_t World();
// Guest: the number of the world the host plays (0: not known), whichever this game stands in.
std::uint32_t HostWorld();
// Guest: the world this game visits (visit.cpp), 0: its own, where the host's orders are followed as they come. Another one than the
// host plays now: what it tells of orders is not used, until that one is loaded here.
void SetVisited(std::uint32_t world);
// The host's world as one block (net/bulk.hpp). Guest: asked for while on; it comes whole, or not at all. Host: who asks (a bit per
// player) since the last call, and the block for one of them.
void AskWorld(bool on);
int WorldPercent();
bool TakeWorld(std::vector<std::uint8_t>* out);
unsigned TakeWorldAsks();
void SendWorld(int player, std::shared_ptr<const std::vector<std::uint8_t>> block);
void NewWorld(const char* why);
// The world clock (issue #25): the host's time of day goes to the guests in its roster. Host, game thread: its hour
// now (0..24; anything else: not known). Ignored on a guest.
void SetHostHour(float hour);
// Weather (issue #35). Host, game thread: its forecast table as messages (net::EncodeWeather), sent to the guests every
// net::kWeatherEveryMs; an empty list stops sending. Ignored on a guest.
void SetHostWeather(std::vector<std::vector<std::uint8_t>> msgs);
// Guest: the host's newest entry for each region, with the host's game seconds and the tick it arrived.
struct HostWeatherRegion {
    bool have = false;
    std::uint8_t map = 0;
    float host_seconds = 0.0f;
    unsigned long long received_ms = 0;
    net::WeatherEntry entry{};
};
// Copies the host's table (64 regions); false on the host or before any arrived this connection.
bool HostWeather(std::array<HostWeatherRegion, net::kWeatherRegions>* out);

// Network areas (progress-sync-spec part c). Host, game thread: its area list as messages (net::EncodeQpid), sent to
// the guests every net::kQpidEveryMs; an empty list stops sending. Guest: the host's areas received since the last
// call, appended to *out. Ignored on the other side.
void SetHostQpid(std::vector<std::vector<std::uint8_t>> msgs);
void TakeHostQpid(std::vector<net::QpidArea>* out);
// The host's orders and facilities (net/worldtable.hpp). Host, game thread: one round for every guest, sent once. Guest: what came.
void QueueTables(std::vector<std::vector<std::uint8_t>> msgs);
void TakeTables(std::vector<std::vector<std::uint8_t>>* out);
// The host's cargo on its way (net/flight.hpp). Host, game thread: to every guest, once. Guest: what came.
void QueueFlight(std::vector<std::uint8_t> msg);
void TakeFlights(std::vector<net::Flight>* out);
// The stations' materials (net/stock.hpp), checked. Guest: an order to the host, once. Host: a message to one guest, once; what came.
void SendStock(int player, std::vector<std::uint8_t> msg);
struct StockMail {
    std::vector<std::pair<int, net::StockOrder>> orders;  // host
    std::vector<net::StockAnswer> answers;                // guest
    std::vector<net::Stocks> stocks;                      // guest
    std::vector<net::StockBoxes> boxes;                   // guest
};
StockMail TakeStock();
// Who drives which truck (net/wheel.hpp), checked: a message to one player, once; what came since the last call, oldest first.
void SendWheel(int player, std::vector<std::uint8_t> msg);
struct WheelMail {
    std::vector<std::pair<int, net::WheelSay>> said;  // host
    std::vector<net::WheelWord> words;                // guest
};
WheelMail TakeWheels();
// Order pieces picked up in the host's world (net/picks.hpp). Host, game thread: the list to send. Guest: the newest one;
// false when none came since the last call.
void SetHostPicks(std::vector<net::Pick> picks);
bool TakeHostPicks(std::vector<net::Pick>* out);
// The host's boss fight (net/boss.hpp, type 34; log only on the guests). Host, game thread: its newest status, sent to
// the guests every net::kBossEveryMs while it is newer than 1 s (so it stops by itself when no longer published).
// Guest: the host's newest since the last call.
void PublishBoss(const net::Boss& b);
bool TakeHostBoss(net::Boss* out);
// Host: the guests' own, sent the same way, since the last call (boss-sync.md, section 10).
std::vector<net::Boss> TakeGuestBosses();
// Guest: the host's hour from its newest roster; false on the host, before a roster, or when the host's is not known.
bool HostHour(float* hour);
// Player `player`'s name (yours: player_name from the ini, else the game's online name, see SetAutoName; the others':
// from their name messages), "" while not known. Any thread; it copies under a lock.
std::string PlayerName(int player);
// PlayerName, or net::DefaultName ("Player N") while that player has sent no name: what a label shows.
std::string DisplayName(int player);
// Your name when the ini sets no player_name: the one given to the launcher.
void SetAutoName(const std::string& name);
// Whether player `player` (another one) is connected now: on the host each guest; on a guest the host, and the other
// guests while the host's roster lists them.
bool PlayerConnected(int player);
struct PartyPeer {
    net::Party status;
    net::Pose pose;
    std::uint64_t status_ms = 0, pose_ms = 0;
    // Local snapshot from the latest complete Worn set. No addition to Party on the wire.
    std::array<std::uint8_t, 16> character{};
    std::uint64_t character_ms = 0;
};
void PublishParty(const net::Party& p);
PartyPeer ReadParty(int player);
bool Replaying();

// Game thread, every frame: the local player's pose (seq is set by the session) and, if read, its animation
// variables. Sent about 30 times a second; the animation as the changes since the last packets (src/net/anim.hpp).
// `rises` (or null): bool variables that went to 1 since the last call (the tick sampler and the anim_flush hook,
// docs/re/partner-actions-spec.md (5.1)); ORed until the next send, where those that are 0 again become pulses.
void PublishLocalPose(const net::Pose& pose, const game::AnimVars* anim, const net::PulseSet* rises = nullptr);
// Game thread: what the pulse capture saw this tick, for the [pulse] counts the network thread logs every 10 s.
void NotePulseCapture(unsigned tick_rises, unsigned flush_pulses);
// Game thread: player `player`'s pulses received since the last call (each id once), with the table hash they were
// sent for. Cleared when that player connects again; at most 256 kept per player.
struct PartnerPulse {
    net::Pulse pulse;
    std::uint32_t hash = 0;
};
void TakePartnerPulses(int player, std::vector<PartnerPulse>* out);
// Game thread: player `player`'s newest pose, if one arrived since the last call. *anim gets every animation entry
// that arrived since the last call, oldest first (later entries win), with the newest table size and hash.
bool TakePartnerPose(int player, net::Pose* out, net::AnimBlock* anim);

// Game thread: what the local player wears now (seq is set by the session). Sent when it changes, at most every
// net::kGearMinMs, and again every net::kGearRepeatMs.
void PublishLocalGear(const net::Gear& gear);
// Game thread: player `player`'s newest gear, if it changed since the last call. Cleared when they connect again.
bool TakePartnerGear(int player, net::Gear* out);
// Enemy reports (net/enemies.hpp, log only). Game thread: this game's newest report (the session sends it on a change,
// at most every net::kEnemyMinMs, and every net::kEnemyRepeatMs; the host relays the guests').
void PublishLocalEnemies(const net::Enemies& enemies);
// Game thread: player `player`'s newest report, if one arrived since the last call.
bool TakePartnerEnemies(int player, net::Enemies* out);
// Game thread: the MULEs this game runs (net/mules.hpp), sent once per call; player `player`'s newest since the last call.
void PublishMules(std::vector<net::MulePos> mules);
bool TakeMules(int player, net::Mules* out);
// Game thread: the holograms of your thrown devices (net/decoys.hpp), sent once per call; player `player`'s newest since the last call.
void PublishHolograms(net::Holograms holograms);
bool TakeHolograms(int player, net::Holograms* out);
// Game thread: you are knocked out and wait for a partner (net/rescue.hpp), sent once per call; player `player`'s newest since the last call.
void PublishRescue(const net::Rescue& rescue);
bool TakeRescue(int player, net::Rescue* out);
// The same for the chiral creatures on a player (net/creatures.hpp).
void PublishCreatures(net::Creatures creatures);
bool TakeCreatures(int player, net::Creatures* out);
// The same for the weapons on the truck a player drives (net/truckguns.hpp).
void PublishTruckGuns(net::TruckGuns guns);
bool TakeTruckGuns(int player, net::TruckGuns* out);
// The same for the hooks of a player's sticky guns that are out (net/hookline.hpp).
void PublishHooks(net::Hooks hooks);
bool TakeHooks(int player, net::Hooks* out);
// Game thread: the Watchers near you and those that died (net/watchers.hpp), sent once per call; player `player`'s newest since the last call.
void PublishWatchers(net::Watchers watchers);
bool TakeWatchers(int player, net::Watchers* out);
// The same for the tar puddle and the hunters of a caught player (net/grabs.hpp).
void PublishGrabs(net::Grabs grabs);
bool TakeGrabs(int player, net::Grabs* out);

// Game thread: what the local player carries now (seq is set by the session). Sent when it changes, at most every
// net::kCargoMinMs, and again every net::kCargoRepeatMs.
void PublishLocalCargo(const net::Cargo& cargo);
// Game thread: player `player`'s newest cargo list, if it changed since the last call.
bool TakePartnerCargo(int player, net::Cargo* out);
// The same for the backpack's look (net::kBackpackMinMs, net::kBackpackRepeatMs).
void PublishLocalBackpack(const net::Backpack& look);
bool TakePartnerBackpack(int player, net::Backpack* out);
// The same for the suit's dirt (net::kDirtMinMs, net::kDirtRepeatMs).
void PublishLocalDirt(const net::Dirt& dirt);
bool TakePartnerDirt(int player, net::Dirt* out);
// The same for the worn parts (net::kWornMinMs, net::kWornRepeatMs; issue #36). A set goes in as many chunks as it needs.
void PublishLocalWorn(const net::Worn& worn, const net::MeshSet& meshes);
bool TakePartnerWorn(int player, net::Worn* out);
bool TakePartnerMeshes(int player, net::MeshSet* out);
// Map markers (net/markers.hpp): your own list (game thread; sent on change, at most net::kMarkersMinMs apart, and
// every net::kMarkersRepeatMs), and each other player's newest (true once per new list).
void PublishLocalMarkers(const net::Markers& markers);
bool TakePartnerMarkers(int player, net::Markers* out);
// Shared order cargo (net/ordercargo.hpp, order_cargo=1): your own list (game thread; sent on change, at most
// net::kOrderCargoMinMs apart, and every net::kOrderCargoRepeatMs), and each other player's newest (true once per new list).
void PublishLocalOrderCargo(const net::OrderCargo& cargo);
bool TakePartnerOrderCargo(int player, net::OrderCargo* out);

// Shared floor cargo (net/floor.hpp) is between the host and EVERY connected guest (docs/three-player.md, "Shared
// floor for every guest"): the host keeps one view of its floor per guest; each guest sees only the host.
// Guest: counts up whenever its floor with the host starts over (a new connection, or the roster starts or stops
// serving it): floor state from an older one is stale.
std::uint32_t FloorConnection();
// Whether the shared floor has a partner now: host, at least one guest is served; guest, the host serves it.
bool FloorPartnerConnected();
// Host: a bit per guest slot (1 << slot) the floor serves now (every connected guest while shared_floor is on);
// 0 on a guest.
unsigned FloorGuests();
// Host: counts up each time guest `slot` connects, reconnects or leaves: that guest's floor state starts over (what it
// held goes back on the floor).
std::uint32_t FloorGuestConnection(int slot);
// Whether shared_floor is on (every player needs it).
bool SharedFloor();
// Host, game thread: the newest ground snapshot for guest `slot` (seq set by the session). Sent to that guest when it
// changes (at most every net::kGroundMinMs) and every net::kGroundRepeatMs, before the cargo message.
void PublishGround(int slot, const net::Ground& ground);
// Guest, game thread: the newest whole ground snapshot, if one arrived since the last call.
bool TakeGround(net::Ground* out);
// Guest, game thread: every open claim (an empty list: none). Sent every net::kClaimRepeatMs while not empty, and
// at once when the list changes; before the cargo message.
void PublishFloorClaims(const std::vector<net::FloorClaim>& claims);
// Host, game thread: guest `slot`'s claims received since the last call (repeats included: the caller handles each
// req once). Claims from a guest the floor does not serve are dropped by the session.
void TakeFloorClaims(int slot, std::vector<net::FloorClaim>* out);

// World pick-ups (net/pickups.hpp). Any thread: a pick-up of the local player (event set by the session). Kept 10
// minutes: a player who connects later gets them too (on the host: the guests' too, as the host's).
void QueuePickup(const net::Pickup& p);
// Any thread: every other player's pick-ups received since the last call, each once.
void TakePartnerPickups(std::vector<net::Pickup>* out);

// Order notices (net/orders.hpp, log only). Any thread: a mission this game started or completed (event set by the
// session), sent to every other player while connected.
void QueueOrderNotice(const net::OrderNotice& n);
struct PartnerOrder {
    int player = 0;  // who sent it
    net::OrderNotice notice;
};
// Any thread: every other player's notices received since the last call, each once.
void TakePartnerOrders(std::vector<PartnerOrder>* out);
// What a hand-in's cutscene here goes on to (net/scenesteps.hpp), sent to every other player while connected. Any thread.
void QueueSceneSteps(const net::SceneSteps& s);
// Any thread: what player `player`'s cutscene of that order goes on to, once all of it is here.
bool TakeSceneSteps(int player, std::uint64_t handle, net::SceneSteps* out);
// A finished order's score (net/score.hpp; event set by the session), sent to every other player while connected. Any thread.
void QueueScore(const net::Score& s);
struct PartnerScore {
    int player = 0;  // who sent it
    net::Score score;
};
// Any thread: the other players' scores received since the last call, each once.
void TakePartnerScores(std::vector<PartnerScore>* out);

// Repairs (net/repair.hpp, issue #28). Any thread: this game's spray mended pieces shown on player r.target's copy
// (event set by the session); sent to every other player while connected (only the target applies it).
void QueueRepair(const net::Repair& r);
// Any thread: the repairs other players sent for this game's cargo since the last call, each once.
void TakeRepairs(std::vector<net::Repair>* out);

// Likes (net/likes.hpp). Any thread: your own totals, for the others' boards (sent on change, at most net::kLikesMinMs
// apart, and every net::kLikesRepeatMs); player `player`'s newest, false while none came.
void PublishLikes(const net::Likes& likes);
bool ReadLikes(int player, net::Likes* out);
// Listen together (net/music.hpp), the same way: your music as it is, and another player's newest.
void PublishMusic(const net::Music& music);
bool ReadMusic(int player, net::Music* out);
// Any thread: one like for player `target`; and the likes given to you since the last call, each once.
void QueueLike(int target);
struct PartnerLike {
    int player = 0;        // who gave it
    std::uint64_t at = 0;  // when it came (GetTickCount64)
};
void TakeLikes(std::vector<PartnerLike>* out);

// Shots (net/shots.hpp, issue #7). Any thread (the game's bullet threads): one of your bullets (id set by the session),
// sent to every other player while connected.
void QueueShot(const net::Shot& s);
// Any thread: the other players' bullets received since the last call, each once, with the shooter's player number.
// The effect of a hit on you, for the others (net/hits.hpp), and theirs.
struct PartnerHit {
    int player = -1;
    net::Hit hit;
};
void QueueHit(const net::Hit& h);
void TakePartnerHits(std::vector<PartnerHit>* out);
// A line of your voice that began (net/voicelines.hpp; id set by the session), and theirs.
struct PartnerLine {
    int player = -1;
    net::Line line;
};
void QueueLine(const net::Line& l);
void TakePartnerLines(std::vector<PartnerLine>* out);
struct PartnerShot {
    int player = -1;
    net::Shot shot;
};
void TakePartnerShots(std::vector<PartnerShot>* out);

// Throws (net/throws.hpp, public issue 30). Game thread: one of your launches or ends (id set by the session), sent to
// every other player net::kThrowSends times while connected.
void QueueThrow(const net::Throw& t);
struct PartnerThrow {
    int player = -1;
    net::Throw t;
};
// Any thread: the other players' throws received since the last call, each once.
void TakePartnerThrows(std::vector<PartnerThrow>* out);

// Special weapons (net/specials.hpp, public issue 48). Game thread: one of yours (id set by the session), sent `sends` times; the others',
// each once.
void QueueSpecial(const net::Special& s, unsigned sends);
struct PartnerSpecial {
    int player;
    net::Special s;
};
void TakePartnerSpecials(std::vector<PartnerSpecial>* out);

// World events (net/events.hpp): earthquakes, structures. Any thread: one of this game's (id set by the session), to
// every other player, `sends` times (the vehicle updates: once).
void QueueEvent(const net::WorldEvent& e, unsigned sends = net::kEventSends);
struct PartnerEvent {
    int player = -1;
    net::WorldEvent event;
};
// Any thread: the other players' events since the last call, each once.
void TakePartnerEvents(std::vector<PartnerEvent>* out);

// Postboxes and MULE posts (net/posts.hpp, issue #29). Host, game thread: what guest `slot` (1..3) gets next: its
// posts' messages (POST / POST_KEYS, already encoded), sent once by the network thread.
void SendPostsTo(int slot, std::vector<std::vector<std::uint8_t>> msgs);
// Guest, game thread: the host's posts and post key lists received since the last call (the newest list only).
void TakeHostPosts(std::vector<net::Post>* posts, std::vector<net::PostKey>* keys, bool* keys_new);
// Guest, game thread: an op to the host (id set by the session), sent net::kPostOpSends times.
void QueuePostOp(const net::PostOp& op);
// Host, game thread: guest `slot`'s ops since the last call, each once.
void TakePostOps(int slot, std::vector<net::PostOp>* out);

// The shared world's list (net/worldlist.hpp). Frame thread: messages to `player` (a guest: 0, the host), sent once by the
// network thread; those received since the last call.
struct ListMessage {
    int player = -1;
    std::vector<std::uint8_t> bytes;
};
void SendList(int player, std::vector<std::vector<std::uint8_t>> msgs);
std::vector<ListMessage> TakeList();

// For the [3p] summary (frame.cpp, every 10 s): the messages received from each player by type (threep::kTypes),
// and on the host those it relayed on to the other guests (per origin, counted once per guest it went to), since the
// last call. Any thread.
struct Traffic {
    std::uint32_t in[kMaxPlayers][32] = {};
    std::uint32_t relayed[kMaxPlayers][32] = {};
};
void TakeTraffic(Traffic* out);

// The build id this mod sends in HELLO / WELCOME (version, commit, compile time), for the log.
const char* BuildId();

}  // namespace ds2coop::session
