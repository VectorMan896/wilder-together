#include "mod/session.hpp"
#include "mod/party-jukebox.hpp"
#include "mod/solo_area.hpp"

#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <memory>
#include <fstream>
#include <iterator>
#include <mutex>
#include <thread>

#include "mod/feed.hpp"
#include "mod/floor.hpp"
#include "mod/log.hpp"
#include "mod/saves.hpp"
#include "net/markers.hpp"
#include "net/ordercargo.hpp"
#include "net/recording.hpp"
#include "net/bulk.hpp"
#include "net/crypto.hpp"
#include "net/enemies.hpp"
#include "net/link.hpp"
#include "net/name.hpp"
#include "net/likes.hpp"
#include "net/repair.hpp"
#include "net/weather.hpp"
#include "net/picks.hpp"
#include "net/qpid.hpp"
#include "net/worldtable.hpp"
#include "net/boss.hpp"
#include "net/worldlist.hpp"
#include "net/shots.hpp"
#include "net/posts.hpp"
#include "net/events.hpp"
#include "net/roster.hpp"
#include "mod/orderlog.hpp"
#include "mod/pickups.hpp"
#include "mod/steam.hpp"
#include "net/savedpicks.hpp"
#include "build_id.hpp"
#include "version.hpp"

namespace ds2coop::session {

namespace {

constexpr int kPlayers = net::kMaxPlayers;

std::thread* g_thread = nullptr;  // never destroyed at exit: a joinable std::thread's destructor would end the game
std::mutex g_control_mutex;       // Start and Stop
std::atomic<bool> g_active{false};
std::atomic<bool> g_stop{false};

std::mutex g_status_mutex;
Status g_status;

void SetLinkStatus(net::State state, const std::string& problem, std::uint32_t rtt_ms) {
    std::lock_guard<std::mutex> l(g_status_mutex);
    g_status.state = state;
    g_status.problem = problem;
    g_status.rtt_ms = rtt_ms;
}
std::atomic<bool> g_connected{false};  // any other player is connected (the link's view)
std::atomic<bool> g_present[kPlayers];  // per player number: connected now (never our own)
std::atomic<int> g_my_player{-1};
std::atomic<std::uint16_t> g_host_hour{net::kRosterNoHour};  // host: its own (SetHostHour); guest: the roster's
std::uint32_t NewNumber() {
    std::uint32_t n = 0;
    while (!n)
        if (!crypto::Random({reinterpret_cast<std::uint8_t*>(&n), sizeof(n)})) n = static_cast<std::uint32_t>(GetTickCount64() * 2654435761u) | 1;
    return n;
}
std::atomic<std::uint32_t> g_own_world{NewNumber()}, g_host_world{0}, g_visited{0};  // World(): as the host, as a guest, on a visit
std::atomic<bool> g_world_new{false};                                  // the guests are to be told at once
std::atomic<bool> g_guest_saves{true};  // the guest's game saves (after a backup) while connected

constexpr std::uint64_t kPoseIntervalMs = 33;  // about 30 poses a second

// The newest pose each way, handed between the game thread and the network thread.
std::mutex g_pose_mutex;
net::Pose g_local_pose;
bool g_local_new = false;
game::AnimVars g_local_anim;  // the newest local animation variables (empty: none)
net::Gear g_local_gear;       // what the local player wears (newest)
bool g_have_local_gear = false;
net::Enemies g_local_enemies;  // this game's enemy report (newest; enemies.cpp, log only)
bool g_have_local_enemies = false;
std::vector<net::MulePos> g_local_mules;  // to send once (enemies.cpp)
bool g_local_mules_new = false;
net::Holograms g_local_holograms;  // to send once (decoys.cpp)
bool g_local_holograms_new = false;
net::Rescue g_local_rescue;  // to send once (rescue.cpp)
bool g_local_rescue_new = false;
net::Creatures g_local_creatures;  // to send once (creatures.cpp)
bool g_local_creatures_new = false;
net::TruckGuns g_local_truckguns;  // to send once (truckguns.cpp)
bool g_local_truckguns_new = false;
net::Hooks g_local_hooks;  // to send once (hookline.cpp)
bool g_local_hooks_new = false;
net::Watchers g_local_watchers;  // to send once (watchers.cpp)
bool g_local_watchers_new = false;
net::Grabs g_local_grabs;  // to send once (grabhunters.cpp)
bool g_local_grabs_new = false;
net::Cargo g_local_cargo;
bool g_have_local_cargo = false;
net::Backpack g_local_backpack;
bool g_have_local_backpack = false;
net::Dirt g_local_dirt;
bool g_have_local_dirt = false;
net::Worn g_local_worn;
net::MeshSet g_local_meshes;
bool g_have_local_worn = false;
net::Party g_local_party;
std::uint64_t g_party_updated = 0;
net::Markers g_local_markers;
bool g_have_local_markers = false;
net::OrderCargo g_local_order_cargo;
bool g_have_local_order_cargo = false;
// Player names (net/name.hpp, sanitized): yours from the ini or the game (SetAutoName), the others' from their name
// messages (cleared when they leave).
std::string g_config_name, g_auto_name;
std::string g_names[kPlayers];
// The name typed in the launcher when it asked for one (launcher.json, lib.rs Settings), or "".
std::string LauncherName() {
    char dir[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", dir, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::ifstream f(std::string(dir) + "\\WilderTogether\\launcher.json");
    const std::string text((std::istreambuf_iterator<char>(f)), {});
    return net::JsonText(text, "logName");
}
std::string MyName() {  // under g_pose_mutex
    return !g_config_name.empty() ? g_config_name : g_auto_name;
}
// Each other player's newest, by player number (0 the host, 1..3 the guests), under g_pose_mutex.
struct Mailbox {
    PartyPeer peer;
    net::Pose pose;
    bool pose_new = false;
    net::AnimBlock anim;  // entries received since the game thread last took them
    net::Gear gear;
    bool gear_new = false;
    net::Cargo cargo;
    bool cargo_new = false;
    net::Backpack backpack;
    bool backpack_new = false;
    net::Dirt dirt;
    bool dirt_new = false;
    net::Worn worn;
    bool worn_new = false;
    net::MeshSet meshes;
    bool meshes_new = false;
    net::Likes likes;
    bool have_likes = false;
    net::Music music;
    std::uint64_t music_received_ms = 0;
    bool have_music = false;
    net::Markers markers;
    bool markers_new = false;
    net::OrderCargo order_cargo;
    bool order_cargo_new = false;
    net::Enemies enemies;
    bool enemies_new = false;
    net::Mules mules;
    bool mules_new = false, have_mules = false;
    net::Holograms holograms;
    bool holograms_new = false, have_holograms = false;
    net::Rescue rescue;
    bool rescue_new = false, have_rescue = false;
    net::Creatures creatures;
    bool creatures_new = false, have_creatures = false;
    net::TruckGuns truckguns;
    bool truckguns_new = false, have_truckguns = false;
    net::Hooks hooks;
    bool hooks_new = false, have_hooks = false;
    net::Watchers watchers;
    bool watchers_new = false, have_watchers = false;
    net::Grabs grabs;
    bool grabs_new = false, have_grabs = false;
    std::vector<PartnerPulse> pulses;  // received, not taken by the game thread yet (at most kMaxPartnerPulses)
};
Mailbox g_mail[kPlayers];
// Host: one ground snapshot and one claim mailbox per served guest slot (docs/three-player.md, "Shared floor for every
// guest"). Under g_pose_mutex.
net::Ground g_local_ground[kPlayers];
bool g_have_local_ground[kPlayers] = {};
std::vector<net::FloorClaim> g_partner_claims[kPlayers];
net::Ground g_partner_ground;  // guest
bool g_partner_ground_new = false;
std::vector<net::FloorClaim> g_local_claims;  // guest
bool g_local_claims_changed = false;
std::atomic<std::uint32_t> g_floor_conn{0};               // guest: its floor with the host starts over
std::atomic<unsigned> g_floor_guests{0};                  // host: bit per slot the floor serves
std::atomic<std::uint32_t> g_floor_guest_conn[kPlayers];  // host: per slot, counts up at each connect / leave
std::atomic<bool> g_floor_partner{false};  // host: any guest served; guest: the host serves this guest
std::atomic<bool> g_shared_floor{true};
// record_partner / replay_partner (net/recording.hpp), set by Start for the next session thread.
std::wstring g_record_path;                       // empty: not recording
std::shared_ptr<const net::Recording> g_replay;   // null: no replay
std::string g_replay_name;
std::atomic<bool> g_replaying{false};
constexpr unsigned long long kMaxRecordingBytes = 512ull << 20;  // about 3 hours of two players
struct RecentPickup {
    net::Pickup p;
    std::uint64_t ms;
};
std::vector<RecentPickup> g_recent_pickups;  // the last 10 minutes (at most 256), under g_pose_mutex
std::vector<net::Pickup> g_new_pickups;      // not handed to the network thread yet
std::vector<net::Pickup> g_partner_pickups;
std::vector<std::vector<std::uint8_t>> g_new_steps;  // a cutscene's next steps, encoded, not handed over yet (under g_pose_mutex)
std::vector<net::Score> g_new_scores;         // not handed over yet (under g_pose_mutex)
std::vector<PartnerScore> g_partner_scores;   // received, not taken yet (under g_pose_mutex)
std::array<net::SceneStepsIn, kPlayers> g_partner_steps;  // each player's (under g_pose_mutex)
std::vector<net::OrderNotice> g_new_orders;          // not handed to the network thread yet (under g_pose_mutex)
std::vector<PartnerOrder> g_partner_orders;          // received, not taken yet (under g_pose_mutex)
struct ShotOut {
    net::Shot shot;
    unsigned left;
};
std::vector<ShotOut> g_shots_out;                // your bullets still to be (re)sent (under g_pose_mutex)
std::uint16_t g_shot_id = 0;
std::vector<PartnerShot> g_partner_shots;        // received, not taken yet (under g_pose_mutex)
struct HitOut {
    net::Hit hit;
    unsigned left;
};
std::vector<HitOut> g_hits_out;  // the same for the hits on you
std::uint16_t g_hit_id = 0;
std::vector<PartnerHit> g_partner_hits;
struct LineOut {
    net::Line line;
    unsigned left;
};
std::vector<LineOut> g_lines_out;  // the same for the lines of your voice
std::uint16_t g_line_id = 0;
std::vector<PartnerLine> g_partner_lines;
struct ThrowOut {
    net::Throw t;
    unsigned left;
};
std::vector<ThrowOut> g_throws_out;              // your throws still to be (re)sent (under g_pose_mutex)
std::uint16_t g_throw_id = 0;
std::vector<PartnerThrow> g_partner_throws;      // received, not taken yet (under g_pose_mutex)
struct SpecialOut {
    net::Special s;
    unsigned left;
};
std::vector<SpecialOut> g_specials_out;          // the special weapons' events (under g_pose_mutex), as the throws
std::uint16_t g_special_id = 0;
std::vector<PartnerSpecial> g_partner_specials;
// Posts (issue #29), all under g_pose_mutex: the host's outbox per guest slot; the guest's received posts and key list;
// the guest's ops still to (re)send; the host's received ops per guest slot.
std::vector<std::vector<std::uint8_t>> g_posts_out[kPlayers];
std::vector<net::Post> g_posts_in;
std::atomic<bool> g_bulk_ask{false};            // guest: AskWorld
std::atomic<int> g_bulk_percent{0};
std::atomic<unsigned> g_bulk_asks{0};           // host: a bit per player
std::shared_ptr<const net::Block> g_bulk_out[kPlayers];  // host: not handed over yet (under g_pose_mutex)
std::optional<net::Block> g_bulk_in;            // guest: complete, not taken yet (under g_pose_mutex)
std::vector<ListMessage> g_list_out, g_list_in;  // the shared world's list (under g_pose_mutex)
std::vector<net::PostKey> g_post_keys_in;
bool g_post_keys_new = false;
struct PostOpOut {
    net::PostOp op;
    unsigned left;
};
std::vector<PostOpOut> g_post_ops_out;
std::uint16_t g_post_op_id = 0;
std::vector<net::PostOp> g_post_ops_in[kPlayers];
// World events (under g_pose_mutex): this game's still to (re)send, the others' received.
struct EventOut {
    net::WorldEvent e;
    unsigned left;
};
std::vector<EventOut> g_events_out;
std::uint16_t g_event_id = 0;
std::vector<PartnerEvent> g_partner_events;
std::vector<std::vector<std::uint8_t>> g_weather_out;  // host: the table to send (under g_pose_mutex)
std::array<HostWeatherRegion, net::kWeatherRegions> g_weather_in{};  // guest: the host's (under g_pose_mutex)
bool g_have_weather_in = false;
std::vector<std::vector<std::uint8_t>> g_qpid_out;  // host: the area list to send (under g_pose_mutex)
std::vector<net::Pick> g_picks_out, g_picks_in;    // the host's picked order pieces: to send, received (under g_pose_mutex)
bool g_picks_in_new = false;
std::vector<net::QpidArea> g_qpid_in;              // guest: the host's, not taken yet (under g_pose_mutex)
std::vector<std::vector<std::uint8_t>> g_flights_out;  // the same way
std::vector<net::Flight> g_flights_in;
std::vector<std::pair<int, std::vector<std::uint8_t>>> g_stock_out;  // the stations' materials: to send once (under g_pose_mutex)
StockMail g_stock_in;
std::vector<std::pair<int, std::vector<std::uint8_t>>> g_wheel_out;  // who drives which truck: to send once (under g_pose_mutex)
WheelMail g_wheel_in;
std::vector<std::vector<std::uint8_t>> g_tables_out, g_tables_in;  // host: to send once; guest: not taken yet (under g_pose_mutex)
// The host's boss fight (type 34; under g_pose_mutex). Host: the newest status and when it was published (sent every
// net::kBossEveryMs while it is newer than 1 s). Guest: the host's newest, not taken yet, and its own out, the same way.
// In: by player, the host's own a guest has at 0.
net::Boss g_boss_out;
std::uint64_t g_boss_out_ms = 0;
struct BossIn {
    net::Boss b;
    bool fresh = false, have = false;
};
BossIn g_boss_in[kMaxPlayers];
net::Likes g_local_likes;                            // your totals for the others' boards (under g_pose_mutex)
bool g_have_local_likes = false;
net::Music g_local_music;                            // yours, for Listen together (the same)
bool g_have_local_music = false;
std::vector<std::uint8_t> g_new_likes;               // who you gave a like, not handed to the network thread yet (the same)
std::vector<PartnerLike> g_my_likes;                 // given to you, not taken yet (the same)
std::vector<net::Repair> g_new_repairs;              // not handed to the network thread yet (under g_pose_mutex)
std::vector<net::Repair> g_my_repairs;               // received for this game, not taken yet (under g_pose_mutex)
net::PulseSet g_local_rises{};               // bool rises since the network thread last took the pose
constexpr std::size_t kMaxPartnerPulses = 256;
std::atomic<std::uint64_t> g_tick_rises{0}, g_flush_pulses{0};  // the game thread's capture counts (10 s log)
constexpr std::size_t kMaxPendingAnim = 16384;
constexpr std::uint64_t kGuestRetryMs = 3000, kGuestRefusedRetryMs = 10000;

char g_build[net::kBuildIdSize + 1] = "";
// The [3p] summary's counts (TakeTraffic): per origin player and message type; the network thread adds, the game
// thread takes them every 10 s.
std::atomic<std::uint32_t> g_traffic_in[kPlayers][32];
std::atomic<std::uint32_t> g_traffic_relayed[kPlayers][32];

const char* StateName(net::State s) {
    switch (s) {
        case net::State::idle: return "idle";
        case net::State::listening: return "listening";
        case net::State::connecting: return "connecting";
        case net::State::connected: return "connected";
        case net::State::failed: return "failed";
    }
    return "?";
}

// "the host" / "guest 2", for the log.
std::string Who(int player) { return player == 0 ? "the host" : "guest " + std::to_string(player); }

// Which process has this UDP port open (for the log), or "" if none is found.
std::string UdpPortOwner(std::uint16_t port) {
    ULONG size = 0;
    GetExtendedUdpTable(nullptr, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    std::string buf(size + 1024, '\0');
    size = static_cast<ULONG>(buf.size());
    if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) != NO_ERROR) return "";
    const auto* table = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
    for (DWORD i = 0; i < table->dwNumEntries; ++i) {
        if (ntohs(static_cast<u_short>(table->table[i].dwLocalPort)) != port) continue;
        const DWORD pid = table->table[i].dwOwningPid;
        char name[MAX_PATH] = "?";
        if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
            DWORD n = MAX_PATH;
            QueryFullProcessImageNameA(h, 0, name, &n);
            CloseHandle(h);
        }
        return "process " + std::to_string(pid) + " (" + name + ")" + (pid == GetCurrentProcessId() ? ", this game" : "");
    }
    return "";
}

// Drops what the game thread has not taken from player `player` (they left, or start over).
void ClearMailbox(int player) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_mail[player] = Mailbox{};
}

// The network thread: one link (re-made after a guest's failure) and every player's state.
class Net {
public:
    explicit Net(net::LinkConfig lc) : lc_(std::move(lc)) {}
    void Run();

private:
    bool host() const { return lc_.role == net::Role::host; }
    bool StartLink();
    void RunLink();
    void OnConnected(const net::LinkEvent& e, std::uint64_t now);
    void OnDisconnected(const net::LinkEvent& e);
    void OnData(net::LinkEvent& e, std::uint64_t now);
    void OnMessage(int origin, const std::vector<std::uint8_t>& data, std::uint64_t now);
    void OnRoster(const std::vector<std::uint8_t>& data);
    void SetPresent(int player, bool present, const char* why);
    void Record(int origin, const std::vector<std::uint8_t>& data, std::uint64_t now);
    void TickReplay(std::uint64_t now);
    void RunReplay();
    void ChooseFloorGuests();
    void ResetFloorSlot(int slot);
    void SendRosters(std::uint64_t now, bool changed);
    void SendLocal(std::uint64_t now);
    void QueueHistory(int peer, std::uint64_t now);
    void LogBandwidth(std::uint64_t now);
    void LogPulses(std::uint64_t now);
    void Bad(const char* what, std::size_t size, int origin) {
        if (++bad_messages_ <= 5 || bad_messages_ % 1000 == 0)
            LOG("[session] ignored a malformed %s message from %s (%zu bytes; %u so far)", what, Who(origin).c_str(),
                size, bad_messages_);
    }

    // Said in a world the host has left, or before the roster told this guest which one it is (each is sent 3 times).
    bool OtherWorld(const char* what, std::uint32_t world, int origin) {
        if (world == World()) return false;
        if (++other_world_ <= 20)
            LOG("[session] %s from %s not used: of the world %08X, the host's is %08X", what, Who(origin).c_str(), world, World());
        return true;
    }
    unsigned other_world_ = 0;

    std::optional<net::BulkSend> bulk_out_[kPlayers];  // host: a world on its way
    std::uint64_t bulk_since_[kPlayers] = {};
    net::BulkReceive bulk_in_;                         // guest
    std::uint64_t bulk_ask_ms_ = 0;
    void OnBulk(const std::vector<std::uint8_t>& data, int origin, std::uint64_t now);
    void SendBulk(std::uint64_t now);

    net::LinkConfig lc_;
    net::Link link_;
    // record_partner: every message other players sent, as OnMessage got it.
    FILE* rec_ = nullptr;
    bool rec_failed_ = false;
    std::uint64_t rec_start_ms_ = 0, rec_bytes_ = 0, rec_flush_ms_ = 0;
    // replay_partner: the recording's messages as if its players were here, at their recorded times; again and again.
    std::shared_ptr<const net::Recording> replay_ = g_replay;
    std::size_t replay_next_ = 0;
    std::uint64_t replay_start_ms_ = 0, replay_wait_ms_ = 0;  // start 0: waiting (for your character, then 10 s)
    unsigned replay_runs_ = 0;
    bool replay_players_[kPlayers] = {};
    unsigned bad_messages_ = 0;
    bool quiet_ = false;  // guest retries with the same failure: the start lines are not logged again
    std::uint64_t last_rtt_log_ = 0, next_pose_ms_ = 0, last_status_ms_ = 0;
    net::State last_ = net::State::idle;

    // Receive state per origin player.
    struct Recv {
        bool have_pose = false, have_gear = false, have_cargo = false, have_backpack = false, have_dirt = false,
             have_enemies = false;
        std::uint32_t pose_seq = 0, gear_seq = 0, cargo_seq = 0, backpack_seq = 0, dirt_seq = 0, enemies_seq = 0;
        std::uint8_t pose_flags = 0;
        bool player_mismatch_logged = false;
        net::PickupDedup pickups;
        net::PickupDedup orders;  // order notice events (the same rule: each event once)
        net::PickupDedup scores;  // finished orders' scores (the same rule)
        net::PickupDedup repairs;  // repair events (the same rule)
        net::PickupDedup likes;    // likes given (the same rule)
        net::PulseDedup pulses;
        net::PulseDedup shots;  // shot ids (u16, the same window rule)
        net::PulseDedup hits;
        net::PulseDedup lines;
        net::PulseDedup throws;  // throw message ids (the same rule)
        net::PulseDedup specials;  // special weapons' (the same rule)
        net::PulseDedup post_ops;
        net::PulseDedup events;  // world event ids  // a guest's post op ids (u16, the same window rule)
        std::uint64_t pulses_received = 0, pulse_dupes = 0;
        bool have_meshes = false;
        std::uint32_t mesh_seq = 0;
        net::WornAssembler worn;  // the worn-parts set's chunks
        bool have_markers = false;
        std::uint32_t markers_seq = 0;
        bool have_order_cargo = false;
        std::uint32_t order_cargo_seq = 0;
    };
    Recv recv_[kPlayers];
    bool present_[kPlayers] = {};
    unsigned floor_guests_ = 0;  // host: bit per guest slot the shared floor serves
    std::uint32_t roster_seq_ = 0;
    std::uint64_t roster_ms_ = 0;
    bool roster_dirty_ = false;
    net::Roster roster_in_;  // guest: the newest
    bool have_roster_ = false;
    std::uint64_t claims_logged_ms_[kPlayers] = {};

    // Send state: the local player's messages go to everyone (the same stream).
    std::uint32_t send_seq_ = 0;
    std::uint32_t worn_seq_ = 0;
    bool have_worn_sent_ = false;
    net::Worn worn_sent_;
    net::MeshSet meshes_sent_;
    std::uint64_t worn_sent_ms_ = 0;
    std::uint32_t party_seq_ = 0;
    std::uint64_t party_ms_ = 0;
    net::SceneKey party_scene_{};
    std::uint32_t markers_seq_ = 0;
    bool have_markers_sent_ = false;
    net::Markers markers_sent_;
    std::uint64_t markers_sent_ms_ = 0;
    std::uint32_t order_cargo_seq_ = 0;
    bool have_order_cargo_sent_ = false;
    net::OrderCargo order_cargo_sent_;
    std::uint64_t order_cargo_sent_ms_ = 0;
    std::uint32_t gear_seq_ = 0, cargo_seq_ = 0, backpack_seq_ = 0, dirt_seq_ = 0, ground_seq_ = 0, claims_seq_ = 0;
    bool have_gear_sent_ = false, have_cargo_sent_ = false, have_backpack_sent_ = false, have_dirt_sent_ = false;
    bool have_ground_sent_[kPlayers] = {};  // host: per served guest slot
    net::Gear gear_sent_;
    net::Enemies enemies_sent_;
    bool have_enemies_sent_ = false;
    std::uint64_t enemies_sent_ms_ = 0;
    std::uint32_t enemies_seq_ = 0;
    std::uint32_t mules_seq_ = 0;
    std::uint32_t holograms_seq_ = 0;
    std::uint32_t rescue_seq_ = 0;
    std::uint32_t creatures_seq_ = 0;
    std::uint32_t truckguns_seq_ = 0;
    std::uint32_t hooks_seq_ = 0;
    std::uint32_t watchers_seq_ = 0;
    std::uint32_t grabs_seq_ = 0;
    net::Cargo cargo_sent_;
    net::Backpack backpack_sent_;
    net::Dirt dirt_sent_;
    net::Ground ground_sent_[kPlayers];
    std::uint64_t ground_sent_ms_[kPlayers] = {};
    std::uint64_t gear_sent_ms_ = 0, cargo_sent_ms_ = 0, backpack_sent_ms_ = 0, dirt_sent_ms_ = 0, claims_sent_ms_ = 0;
    std::uint64_t name_sent_ms_ = 0;
    std::uint64_t joined_ms_[kPlayers] = {};  // host: this guest's joining is still to be posted
    void PostJoined(int peer);
    net::GroundAssembler ground_in_;
    net::PickupOutbox pickups_out_[kPlayers];  // per peer (host: guest slots; guest: [0] the host)
    // Issue #85, host: each guest gets this save's saved pick-ups after it connects (read once the world is there).
    struct SavedOut {
        std::uint64_t read_until = 0, read_next = 0;  // reading: retried every second until read_until (0: not reading)
        std::vector<std::vector<std::uint8_t>> parts;
        std::size_t next_part = 0;
        int rounds = 0;
        std::uint64_t next_ms = 0;
    };
    SavedOut saved_out_[kPlayers];
    void SendSaved(std::uint64_t now);
    std::uint32_t pickup_event_ = 0, pickups_seq_ = 0;
    struct OrderOut {
        std::vector<std::uint8_t> msg;
        std::uint64_t next = 0;
        unsigned left = 0;
    };
    std::vector<OrderOut> orders_out_;  // each order notice, sent net::kOrderSends times to every connected peer
    std::vector<OrderOut> repairs_out_;  // each repair, sent net::kRepairSends times to every connected peer
    std::uint32_t repair_event_ = 0;
    std::vector<OrderOut> likes_out_;  // each like given, sent net::kLikeSends times to every connected peer
    std::uint32_t like_event_ = 0;
    std::uint32_t likes_seq_ = 0;
    net::Likes likes_sent_;
    net::Music music_sent_;
    std::uint32_t music_seq_ = 0;
    std::uint64_t music_sent_ms_ = 0;
    std::uint64_t likes_sent_ms_ = 0;
    std::uint64_t weather_sent_ms_ = 0;
    std::uint64_t qpid_sent_ms_ = 0, picks_sent_ms_ = 0;
    std::uint64_t boss_sent_ms_ = 0;
    std::uint32_t boss_seq_ = 0;
    std::uint32_t order_event_ = 0;
    std::uint32_t score_event_ = 0;
    net::AnimEncoder encoder_;
    game::AnimVars anim_;  // the network thread's copy of the newest local variables
    // Animation pulses (type 10): made at each send from the rises since the last one, resent kPulseSends times.
    net::PulseSet rises_{};
    net::PulseWindow pulse_window_;
    std::uint32_t pulse_hash_ = 0;
    std::vector<std::uint16_t> made_;
    std::vector<net::Pulse> pulse_items_;
    struct {
        std::uint64_t made = 0, as_value = 0, messages = 0;
        unsigned unlogged = 0;
        std::uint64_t since = 0;
    } pc_;
    // Bandwidth per peer (10 s), relays.
    net::PeerStats bw_last_[kPlayers];
    std::uint64_t bw_ms_ = 0;
    std::uint64_t relayed_[kPlayers] = {}, relay_failed_ = 0;
    std::uint64_t roster_dropped_[kPlayers] = {}, relay_dropped_logged_ = 0;
};

bool Net::StartLink() {
    std::string error;
    // The port can be busy for a moment (another program, or a game that has not quite closed): keep trying.
    for (int attempt = 0; !link_.Start(lc_, &error); ++attempt) {
        if (attempt == 0) {
            const std::string owner = host() ? UdpPortOwner(lc_.port) : "";
            LOG("[session] the link did not start: %s%s%s; trying again every 5 s", error.c_str(),
                owner.empty() ? "" : ", held by ", owner.c_str());
            SetLinkStatus(net::State::idle, error + (owner.empty() ? "" : ", held by " + owner) + "; trying again every 5 s", 0);
        }
        for (int i = 0; i < 50; ++i) {
            if (g_stop.load()) return false;
            Sleep(100);
        }
    }
    if (quiet_) return true;  // a guest's retry after the same failure: logged by Run
    if (host())
        LOG("[session] hosting on UDP port %u for up to %d guest(s), %s; build %s", link_.local_port(), lc_.max_guests,
            lc_.join_code.empty() ? "no join code (anyone who reaches the port joins)" : "with the join code in ds2coop.ini",
            g_build);
    else if (lc_.host_address.empty())
        LOG("[session] looking for a host on this PC's networks (UDP port %u); build %s", lc_.port, g_build);
    else if (lc_.steam)
        LOG("[session] joining a host over Steam; build %s", g_build);  // the address holds the code: never in the log
    else
        LOG("[session] joining %s:%u; build %s", lc_.host_address.c_str(), lc_.port, g_build);
    if (host() && lc_.steam) LOG("[session] guests can join over Steam too, with the Steam code");
    return true;
}

void Net::Run() {
    if (replay_) return RunReplay();
    for (int p = 0; p < kPlayers; ++p) g_present[p] = false;
    g_my_player = host() ? 0 : -1;
    {
        std::lock_guard<std::mutex> l(g_status_mutex);
        g_status.my_player = g_my_player;
    }
    std::string last_fail;
    unsigned same_fail = 0;
    while (!g_stop.load()) {
        if (!StartLink()) break;
        RunLink();
        if (g_stop.load() || host()) break;
        // A guest keeps trying: the same host_address (or the LAN search), with a new link (a new nonce).
        const std::string why = link_.fail_reason();
        const bool refused = why.find("full") != std::string::npos || why.find("version mismatch") != std::string::npos;
        const std::uint64_t wait = refused ? kGuestRefusedRetryMs : kGuestRetryMs;
        same_fail = why == last_fail ? same_fail + 1 : 0;
        last_fail = why;
        if (same_fail < 3 || same_fail % 20 == 0)
            LOG("[session] the link to the host stopped: %s; trying again in %llu s%s", why.c_str(), wait / 1000,
                same_fail >= 3 ? " (the same reason again; logged every 20th time)" : "");
        SetLinkStatus(net::State::connecting, why + "; trying again in " + std::to_string(wait / 1000) + " s", 0);
        link_.Stop();
        for (std::uint64_t t = 0; t < wait && !g_stop.load(); t += 100) Sleep(100);
        quiet_ = same_fail >= 2;
        for (Recv& r : recv_) r = Recv{};
        have_roster_ = false;
        if (!host()) g_host_hour = net::kRosterNoHour, g_host_world = 0;
        if (!host()) {  // a new connection starts from the host's next table
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_have_weather_in = false;
            g_weather_in = {};
        }
    }
    g_connected = false;
    for (int p = 0; p < kPlayers; ++p) g_present[p] = false;
    g_floor_partner = false;
    g_floor_guests = 0;
    link_.Stop();
    if (rec_) {
        std::fclose(rec_), rec_ = nullptr;
        LOG("[record] recording closed (%llu KB)", static_cast<unsigned long long>(rec_bytes_ >> 10));
    }
    LOG("[session] stopped");
}

void Net::SetPresent(int player, bool present, const char* why) {
    if (player < 0 || player >= kPlayers || player == g_my_player.load() || present_[player] == present) return;
    present_[player] = present;
    g_present[player] = present;
    recv_[player] = Recv{};  // a player who comes back numbers from scratch
    ClearMailbox(player);
    if (!present) {  // another player may take this slot: their name comes with their own messages
        std::lock_guard<std::mutex> l(g_pose_mutex);
        g_names[player].clear();
    }
    LOG("[session] %s %s (%s)", Who(player).c_str(), present ? "is here" : "is gone", why);
}

void Net::OnConnected(const net::LinkEvent& e, std::uint64_t now) {
    const int peer = e.peer;
    if (!host()) {
        const int me = link_.my_slot();
        g_my_player = me;
        LOG("[session] connected to the host (%s), build %s; this game is guest %d (player %d)",
            link_.peer_address().c_str(), e.reason.c_str(), me, me + 1);
        feed::Post("Wilder Together: connected to the host");
        if (e.reason != lc_.build_id) {
            LOG("[session] note: the host's build differs from this one (%s here); the protocol version is the same (%u)",
                lc_.build_id.c_str(), net::kProtocolVersion);
            feed::Post("Wilder Together: the host has another build (%s, here %s)", e.reason.c_str(), lc_.build_id.c_str());
        }
        // Saved, after a backup; with the shared floor, the save view leaves the host's pieces out of the save
        // (issue #2: with the defaults, saves used to stay blocked until the game was closed).
        if (g_guest_saves && (!g_shared_floor || floor::GuestSavesSafe())) saves::BackupThenSave();
        else saves::BlockUntilExit();
        {
            std::lock_guard<std::mutex> l(g_status_mutex);
            g_status.my_player = me;
        }
        for (Recv& r : recv_) r = Recv{};
        for (int p = 0; p < kPlayers; ++p)
            if (p != me) SetPresent(p, false, "a new connection");
        SetPresent(0, true, "connected");
        // The floor: with the host, once the roster says this guest is its floor guest.
        ground_in_.Reset();
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_partner_ground_new = false;
            g_local_claims.clear();
            g_post_ops_in[0].clear();
            g_post_ops_out.clear();
            g_posts_in.clear();
            g_post_keys_in.clear();
            g_post_keys_new = false;
        }
        ++g_floor_conn;
    } else {
        orderlog::ResendActive();  // the orders the host already has in progress, for a late joiner
        LOG("[session] guest %d connected (%s), build %s; %d guest(s) now", peer, link_.peer_address(peer).c_str(),
            e.reason.c_str(), link_.connected_count());
        saves::BackupThenSave(true);
        joined_ms_[peer] = now;  // said once their name is in
        if (e.reason != lc_.build_id) {
            LOG("[session] note: guest %d's build differs from this one (%s here); the protocol version is the same (%u)",
                peer, lc_.build_id.c_str(), net::kProtocolVersion);
            feed::Post("Wilder Together: guest %d has another build (%s, here %s)", peer, e.reason.c_str(), lc_.build_id.c_str());
        }
        bulk_out_[peer].reset();  // what it had of a world is gone: it asks again
        SetPresent(peer, false, "reconnected");
        SetPresent(peer, true, "connected");
        ResetFloorSlot(peer);  // a guest (re)connecting: its floor state starts over (what it held goes back)
        roster_dirty_ = true;
    }
    g_connected = true;
    name_sent_ms_ = 0;
    // Everything local is sent again at once (the new player has none of it); the others get it twice, harmless.
    have_gear_sent_ = have_cargo_sent_ = have_backpack_sent_ = have_dirt_sent_ = have_worn_sent_ = have_markers_sent_ = have_order_cargo_sent_ = false;
    encoder_.Reset();
    pulse_window_.Reset(static_cast<std::uint16_t>(GetTickCount64() * 40503u ^ GetCurrentProcessId()));
    QueueHistory(host() ? peer : 0, now);
    if (host() && peer > 0) saved_out_[peer] = SavedOut{now + 60000, now};  // #85: the host's saved pick-ups
}

// Issue #85: the host's saved pick-ups to each guest that connected, every part net::kSavedRounds times.
void Net::SendSaved(std::uint64_t now) {
    if (!host()) return;
    for (int peer = 1; peer < kPlayers; ++peer) {
        SavedOut& o = saved_out_[peer];
        if (!link_.peer_connected(peer)) {
            o = SavedOut{};
            continue;
        }
        if (o.read_until && now >= o.read_next) {
            std::vector<std::uint32_t> ids, groups;
            if (pickups::ReadSavedLists(&ids, &groups)) {
                o.parts = net::EncodeSavedPicks(0, ids);
                for (auto& m : net::EncodeSavedPicks(1, groups)) o.parts.push_back(std::move(m));
                o.read_until = 0, o.next_part = 0, o.rounds = net::kSavedRounds, o.next_ms = now;
                LOG("[session] this save's saved pick-ups for %s: %zu id(s), %zu group(s), %zu part(s), each sent %d "
                    "times (#85)", Who(peer).c_str(), ids.size(), groups.size(), o.parts.size(), net::kSavedRounds);
                if (o.parts.empty()) o.rounds = 0;
            } else if (now >= o.read_until) {
                LOG("[session] the saved pick-ups could not be read for %s in 60 s (no world yet, or "
                    "shared_pickups=0): not sent (#85)", Who(peer).c_str());
                o = SavedOut{};
            } else {
                o.read_next = now + 1000;
            }
        }
        if (o.rounds > 0 && !o.parts.empty() && now >= o.next_ms) {
            link_.SendTo(peer, o.parts[o.next_part]);
            o.next_ms = now + net::kSavedPartMs;
            if (++o.next_part == o.parts.size()) o.next_part = 0, --o.rounds;
        }
    }
}

// The pick-ups of the last 10 minutes, for a player who was not there (on the host: the guests' too, as its own).
void Net::QueueHistory(int peer, std::uint64_t now) {
    if (!pickup_event_) pickup_event_ = static_cast<std::uint32_t>(GetTickCount64() * 2654435761u) ^ GetCurrentProcessId();
    net::PickupOutbox& out = pickups_out_[peer];
    out.Clear();
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!host()) g_new_pickups.clear();
    std::size_t n = 0;
    for (const RecentPickup& r : g_recent_pickups)
        if (now - r.ms < 600000) {
            net::Pickup p = r.p;
            p.event = ++pickup_event_;
            out.Add(p, now);
            ++n;
        }
    if (!out.Empty()) out.Fresh();
    if (n) LOG("[session] %zu recent pick-up(s) queued for %s", n, Who(peer).c_str());
}

void Net::PostJoined(int peer) {
    if (!std::exchange(joined_ms_[peer], 0)) return;
    feed::Post("Wilder Together: %s joined", DisplayName(peer).c_str());
}

void Net::OnDisconnected(const net::LinkEvent& e) {
    if (host()) {
        joined_ms_[e.peer] = 0;
        bulk_out_[e.peer].reset();
        LOG("[session] guest %d disconnected: %s; %d guest(s) left", e.peer, e.reason.c_str(), link_.connected_count());
        feed::Post("Wilder Together: %s left (%s)", DisplayName(e.peer).c_str(), e.reason.c_str());
        SetPresent(e.peer, false, e.reason.c_str());
        pickups_out_[e.peer].Clear();
        saved_out_[e.peer] = SavedOut{};
        ResetFloorSlot(e.peer);
        roster_dirty_ = true;
    } else {
        LOG("[session] the host disconnected: %s", e.reason.c_str());
        {
            std::lock_guard<std::mutex> lock(g_pose_mutex);
            g_partner_orders.clear();  // deferred notices belong to the disconnected host
        }
        pickups::ClearHostSaved();  // #85: they were that host's
        feed::Post("Wilder Together: the host left (%s)", e.reason.c_str());
        for (int p = 0; p < kPlayers; ++p) SetPresent(p, false, "the host is gone");
        g_floor_partner = false;
    }
    g_connected = link_.connected_count() > 0;
}

void Net::OnData(net::LinkEvent& e, std::uint64_t now) {
    if (e.data.empty()) return;
    const int origin = e.origin;
    if (origin < 0 || origin >= kPlayers || origin == g_my_player.load()) return;
    g_traffic_in[origin][e.data[0] & 31].fetch_add(1, std::memory_order_relaxed);
    if (host() && net::Relayed(e.data[0])) {
        // The relay: this guest's message to every other guest, its origin set from the link (StampOrigin).
        std::vector<std::uint8_t> copy = e.data;
        net::StampOrigin(&copy, origin);
        for (int g = 1; g <= net::kMaxGuests; ++g) {
            if (g == origin || !link_.peer_connected(g)) continue;
            if (copy[0] == net::kMsgMeshes && link_.peer_build(g) != lc_.build_id) continue;
            if (link_.SendRelay(g, origin, copy))
                ++relayed_[origin], g_traffic_relayed[origin][e.data[0] & 31].fetch_add(1, std::memory_order_relaxed);
            else if (++relay_failed_ <= 5)
                LOG("[relay] could not relay a type %u message (%zu bytes) from guest %d to guest %d (too big for the "
                    "envelope: at most %zu)", e.data[0], e.data.size(), origin, g, net::kMaxRelayed);
        }
    }
    // A relayed message from a guest the roster does not list (yet, or any more: UDP can reorder them): dropped. The
    // host sends the roster at once on every change, so at most a few poses are lost.
    if (!host() && origin != 0 && !present_[origin]) {
        ++roster_dropped_[origin];  // logged in the 10 s [net] lines
        return;
    }
    Record(origin, e.data, now);
    OnMessage(origin, e.data, now);
}

void Net::OnMessage(int origin, const std::vector<std::uint8_t>& data, std::uint64_t now) {
    Recv& r = recv_[origin];
    Mailbox& m = g_mail[origin];
    const std::uint8_t type = data[0];
    if (type == net::kMsgRoster) {
        if (!host() && origin == 0) OnRoster(data);
    } else if (type == net::kMsgName) {
        std::string name;
        if (!net::DecodeName(data, &name)) {
            Bad("name", data.size(), origin);
        } else {
            bool changed = false;
            {
                std::lock_guard<std::mutex> l(g_pose_mutex);
                changed = g_names[origin] != name;
                g_names[origin] = name;
            }
            if (changed) LOG("[session] %s is called \"%s\"", Who(origin).c_str(), name.c_str());
            PostJoined(origin);
        }
    } else if (type == net::kMsgEnemies) {
        net::Enemies e;
        if (!net::DecodeEnemies(data, &e, GetTickCount64())) {
            Bad("enemies", data.size(), origin);
        } else if (!r.have_enemies || net::SeqAccept(e.seq, r.enemies_seq)) {
            r.have_enemies = true;
            r.enemies_seq = e.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.enemies = std::move(e);
            m.enemies_new = true;
        }
    } else if (type == net::kMsgMules) {
        net::Mules x;
        if (!net::DecodeMules(data, &x)) {
            Bad("MULE positions", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_mules || net::SeqAccept(x.seq, m.mules.seq)) m.mules = std::move(x), m.mules_new = m.have_mules = true;
        }
    } else if (type == net::kMsgHolograms) {
        net::Holograms x;
        if (!net::DecodeHolograms(data, &x)) {
            Bad("holograms", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_holograms || net::SeqAccept(x.seq, m.holograms.seq))
                m.holograms = std::move(x), m.holograms_new = m.have_holograms = true;
        }
    } else if (type == net::kMsgRescue) {
        net::Rescue x;
        if (!net::DecodeRescue(data, &x)) {
            Bad("rescue", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_rescue || net::SeqAccept(x.seq, m.rescue.seq)) m.rescue = x, m.rescue_new = m.have_rescue = true;
        }
    } else if (type == net::kMsgCreatures) {
        net::Creatures x;
        if (!net::DecodeCreatures(data, &x)) {
            Bad("creatures", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_creatures || net::SeqAccept(x.seq, m.creatures.seq))
                m.creatures = std::move(x), m.creatures_new = m.have_creatures = true;
        }
    } else if (type == net::kMsgTruckGuns) {
        net::TruckGuns x;
        if (!net::DecodeTruckGuns(data, &x)) {
            Bad("truck guns", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_truckguns || net::SeqAccept(x.seq, m.truckguns.seq))
                m.truckguns = std::move(x), m.truckguns_new = m.have_truckguns = true;
        }
    } else if (type == net::kMsgHooks) {
        net::Hooks x;
        if (!net::DecodeHooks(data, &x)) {
            Bad("hooks", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_hooks || net::SeqAccept(x.seq, m.hooks.seq)) m.hooks = std::move(x), m.hooks_new = m.have_hooks = true;
        }
    } else if (type == net::kMsgWatchers) {
        net::Watchers x;
        if (!net::DecodeWatchers(data, &x)) {
            Bad("Watchers", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_watchers || net::SeqAccept(x.seq, m.watchers.seq))
                m.watchers = std::move(x), m.watchers_new = m.have_watchers = true;
        }
    } else if (type == net::kMsgGrabs) {
        net::Grabs x;
        if (!net::DecodeGrabs(data, &x)) {
            Bad("grabs", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (!m.have_grabs || net::SeqAccept(x.seq, m.grabs.seq))
                m.grabs = std::move(x), m.grabs_new = m.have_grabs = true;
        }
    } else if (type == net::kMsgGear) {
        net::Gear g;
        if (!net::DecodeGear(data, &g)) {
            Bad("gear", data.size(), origin);
        } else if (!r.have_gear || net::SeqAccept(g.seq, r.gear_seq)) {
            r.have_gear = true;
            r.gear_seq = g.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.gear = g;
            m.gear_new = true;
        }
    } else if (type == net::kMsgCargo) {
        net::Cargo c;
        if (!net::DecodeCargo(data, &c)) {
            Bad("cargo", data.size(), origin);
        } else if (!r.have_cargo || net::SeqAccept(c.seq, r.cargo_seq)) {
            r.have_cargo = true;
            r.cargo_seq = c.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.cargo = std::move(c);
            m.cargo_new = true;
        }
    } else if (type == net::kMsgBackpack) {
        net::Backpack b;
        if (!net::DecodeBackpack(data, &b)) {
            Bad("backpack", data.size(), origin);
        } else if (!r.have_backpack || net::SeqAccept(b.seq, r.backpack_seq)) {
            r.have_backpack = true;
            r.backpack_seq = b.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.backpack = std::move(b);
            m.backpack_new = true;
        }
    } else if (type == net::kMsgGround) {
        // Only from the host, to its floor guest (never relayed).
        net::Ground g;
        if (host() || origin != 0 || !g_shared_floor) {
        } else if (!ground_in_.Add(data)) {
            Bad("ground", data.size(), origin);
        } else if (ground_in_.Take(&g)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_partner_ground = std::move(g);
            g_partner_ground_new = true;
        }
    } else if (type == net::kMsgFloorClaims) {
        net::FloorClaims c;
        if (!host() || !g_shared_floor) {
        } else if (!net::DecodeFloorClaims(data, &c)) {
            Bad("floor claims", data.size(), origin);
        } else if (origin < 1 || !(floor_guests_ & (1u << origin))) {
            // Not served (yet, or any more: UDP can reorder a claim past the leave): dropped, logged now and then.
            if (now - claims_logged_ms_[origin] >= 2000) {
                claims_logged_ms_[origin] = now;
                LOG("[floor] %zu claim(s) from %s, whom the shared floor does not serve now: ignored", c.claims.size(),
                    Who(origin).c_str());
            }
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            std::vector<net::FloorClaim>& box = g_partner_claims[origin];
            if (box.size() < 512) box.insert(box.end(), c.claims.begin(), c.claims.end());
        }
    } else if (type == net::kMsgPickups) {
        net::Pickups p;
        if (!net::DecodePickups(data, &p)) {
            Bad("pickups", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (const net::Pickup& x : p.items) {
                if (!r.pickups.First(x.event)) continue;
                static unsigned s_logged = 0;  // whose pick-up it was (the game thread's lines do not know)
                if (s_logged < 200)
                    ++s_logged, LOG("[pickups] received %08X (type %u) from %s, event %u%s", x.id, x.type,
                                    Who(origin).c_str(), x.event, host() ? "" : origin ? " (relayed by the host)" : "");
                if (g_partner_pickups.size() < 1024) g_partner_pickups.push_back(x);
                if (host()) {  // the host's history (for a guest who joins later) holds the guests' pick-ups too
                    std::erase_if(g_recent_pickups, [&](const RecentPickup& rp) { return now - rp.ms >= 600000; });
                    if (g_recent_pickups.size() >= 256) g_recent_pickups.erase(g_recent_pickups.begin());
                    g_recent_pickups.push_back({x, now});
                }
            }
        }
    } else if (type == net::kMsgSavedPicks) {  // #85: the host's saved pick-ups (to a guest only)
        net::SavedPicks sp;
        if (!net::DecodeSavedPicks(data, &sp)) {
            Bad("saved pick-ups", data.size(), origin);
        } else if (!host() && origin == 0) {
            pickups::AddHostSaved(sp.list, sp.ids);
            static unsigned s_logged = 0;
            if (s_logged < 20 && sp.part + 1 == sp.parts)
                ++s_logged, LOG("[pickups] the host's saved %s: last part %u/%u received (%zu in it)",
                                sp.list ? "group ids" : "ids", sp.part + 1, sp.parts, sp.ids.size());
        }
    } else if (type == net::kMsgOrders) {
        net::OrderNotice n;
        if (!net::DecodeOrder(data, &n)) {
            Bad("orders", data.size(), origin);
        } else if (OtherWorld("an order", n.world, origin)) {
        } else if (r.orders.First(n.event)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_partner_orders.size() < 64) g_partner_orders.push_back({origin, n});
        }
    } else if (type == net::kMsgSceneSteps) {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (!g_partner_steps[origin].Add(data)) Bad("scene steps", data.size(), origin);
    } else if (type == net::kMsgScore) {
        net::Score s;
        if (!net::DecodeScore(data, &s)) {
            Bad("score", data.size(), origin);
        } else if (OtherWorld("a score", s.world, origin)) {
        } else if (r.scores.First(s.event)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_partner_scores.size() < 64) g_partner_scores.push_back({origin, std::move(s)});
        }
    } else if (type == net::kMsgShots) {
        std::vector<net::Shot> shots;
        if (!net::DecodeShots(data, &shots)) {
            Bad("shots", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (const net::Shot& s : shots)
                if (r.shots.First(s.id) && g_partner_shots.size() < 256) g_partner_shots.push_back({origin, s});
        }
    } else if (type == net::kMsgHit) {
        net::Hit h;
        if (!net::DecodeHit(data, &h)) {
            Bad("hit", data.size(), origin);
        } else if (r.hits.First(h.id)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_partner_hits.size() < 64) g_partner_hits.push_back({origin, h});
        }
    } else if (type == net::kMsgLine) {
        net::Line l;
        if (!net::DecodeLine(data, &l)) {
            Bad("voice line", data.size(), origin);
        } else if (r.lines.First(l.id)) {
            std::lock_guard<std::mutex> lock(g_pose_mutex);
            if (g_partner_lines.size() < 32) g_partner_lines.push_back({origin, l});
        }
    } else if (type == net::kMsgThrow) {
        net::Throw t;
        if (!net::DecodeThrow(data, &t)) {
            Bad("throw", data.size(), origin);
        } else if (r.throws.First(t.id)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_partner_throws.size() < 128) g_partner_throws.push_back({origin, t});
        }
    } else if (type == net::kMsgSpecial) {
        net::Special s;
        if (!net::DecodeSpecial(data, &s)) {
            Bad("special weapon", data.size(), origin);
        } else if (r.specials.First(s.id)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_partner_specials.size() < 128) g_partner_specials.push_back({origin, s});
        }
    } else if (type == net::kMsgEvents) {
        std::vector<net::WorldEvent> ev;
        if (!net::DecodeEvents(data, &ev)) {
            Bad("events", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (const net::WorldEvent& e : ev)
                if (r.events.First(e.id) && g_partner_events.size() < 128) g_partner_events.push_back({origin, e});
        }
    } else if (type == net::kMsgBulk) {
        OnBulk(data, origin, now);
    } else if (type == net::kMsgList) {  // between the host and one guest (never relayed)
        if (host() || origin == 0) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_list_in.size() < 1024) g_list_in.push_back({origin, {data.begin(), data.end()}});
        }
    } else if (type == net::kMsgPost) {  // only from the host (never relayed)
        net::Post p;
        if (host() || origin != 0) {
        } else if (!net::DecodePost(data, &p)) {
            Bad("post", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_posts_in.size() < 256) g_posts_in.push_back(std::move(p));
        }
    } else if (type == net::kMsgPostKeys) {
        std::vector<net::PostKey> keys;
        if (host() || origin != 0) {
        } else if (!net::DecodePostKeys(data, &keys)) {
            Bad("post keys", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_post_keys_in = std::move(keys), g_post_keys_new = true;
        }
    } else if (type == net::kMsgPostOps) {  // guest requests and direct host replies
        std::vector<net::PostOp> ops;
        if (host() ? origin < 1 || origin >= kPlayers : origin != 0) {
        } else if (!net::DecodePostOps(data, &ops)) {
            Bad("post ops", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (const net::PostOp& o : ops)
                if (net::PostReply(o.kind) == !host() && (!host() || r.post_ops.First(o.id)) &&
                    g_post_ops_in[origin].size() < 256)
                    g_post_ops_in[origin].push_back(o);
        }
    } else if (type == net::kMsgWeather) {
        net::WeatherChunk wc;
        if (!net::DecodeWeather(data, &wc)) {
            Bad("weather", data.size(), origin);
        } else if (origin == 0 && !host()) {  // only the host's counts
            std::lock_guard<std::mutex> l(g_pose_mutex);
            const unsigned long long tick = GetTickCount64();  // the game thread's clock (frame.cpp), not the link's
            for (std::size_t k = 0; k < wc.entries.size(); ++k)
                g_weather_in[wc.first + k] = {true, wc.map, wc.host_seconds, tick, wc.entries[k]};
            g_have_weather_in = true;
        }
    } else if (type == net::kMsgBoss) {
        net::Boss b;
        if (!net::DecodeBoss(data, &b)) {
            Bad("boss", data.size(), origin);
        } else if ((origin == 0) != host()) {  // the host's to a guest, a guest's to the host
            std::lock_guard<std::mutex> l(g_pose_mutex);
            BossIn& in = g_boss_in[origin];
            if (!in.have || net::SeqAccept(b.seq, in.b.seq)) in = {b, true, true};
        }
    } else if (type == net::kMsgPicks) {
        std::vector<net::Pick> picks;
        if (!net::DecodePicks(data, &picks)) {
            Bad("picks", data.size(), origin);
        } else if (origin == 0 && !host()) {  // only the host's counts
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_picks_in = std::move(picks), g_picks_in_new = true;
        }
    } else if (type == net::kMsgQpid) {
        std::vector<net::QpidArea> areas;
        if (!net::DecodeQpid(data, &areas)) {
            Bad("qpid", data.size(), origin);
        } else if (origin == 0 && !host()) {  // only the host's counts
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_qpid_in.size() < 8192) g_qpid_in.insert(g_qpid_in.end(), areas.begin(), areas.end());
        }
    } else if (type == net::kMsgTable) {
        if (origin == 0 && !host()) {  // only the host's counts
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_tables_in.size() < 64) g_tables_in.push_back(data);
        }
    } else if (type == net::kMsgStock) {
        net::StockOrder o;
        net::StockAnswer a;
        net::Stocks s;
        net::StockBoxes boxes;
        const bool order = host() && net::DecodeStockOrder(data, &o), answer = !host() && origin == 0 && net::DecodeStockAnswer(data, &a),
                   boxed = !host() && origin == 0 && net::DecodeStockBoxes(data, &boxes);
        if (!order && !answer && !boxed && (host() || origin != 0 || !net::DecodeStocks(data, &s))) {
            Bad("station stock", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (order && g_stock_in.orders.size() < 64) g_stock_in.orders.push_back({origin, o});
            if (answer && g_stock_in.answers.size() < 64) g_stock_in.answers.push_back(a);
            if (boxed && g_stock_in.boxes.size() < 64) g_stock_in.boxes.push_back(std::move(boxes));
            if (!order && !answer && !boxed && g_stock_in.stocks.size() < 64) g_stock_in.stocks.push_back(std::move(s));
        }
    } else if (type == net::kMsgWheel) {
        net::WheelSay s;
        net::WheelWord w;
        const bool said = host() && net::DecodeWheelSay(data, &s);
        if (!said && (host() || origin != 0 || !net::DecodeWheelWord(data, &w))) {
            Bad("truck driver", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_wheel_in.said.size() >= 64) g_wheel_in.said.erase(g_wheel_in.said.begin());  // the newest count
            if (g_wheel_in.words.size() >= 64) g_wheel_in.words.erase(g_wheel_in.words.begin());
            if (said) g_wheel_in.said.push_back({origin, s});
            else g_wheel_in.words.push_back(w);
        }
    } else if (type == net::kMsgFlight) {
        net::Flight f;
        if (!net::DecodeFlight(data, &f)) {
            Bad("flight", data.size(), origin);
        } else if (origin == 0 && !host()) {  // only the host's counts
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_flights_in.size() < 128) g_flights_in.push_back(std::move(f));
        }
    } else if (type == net::kMsgRepair) {
        net::Repair rp;
        if (!net::DecodeRepair(data, &rp)) {
            Bad("repair", data.size(), origin);
        } else if (r.repairs.First(rp.event) && rp.target == g_my_player.load()) {
            rp.from = origin;  // for the owner's "fully restored" line (#76)
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_my_repairs.size() < 64) g_my_repairs.push_back(std::move(rp));
        }
    } else if (type == net::kMsgLikes) {
        net::Likes l;
        if (!net::DecodeLikes(data, &l)) {
            Bad("likes", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> lock(g_pose_mutex);
            if (!m.have_likes || net::PoseNewer(l.seq, m.likes.seq)) m.likes = l, m.have_likes = true;
        }
    } else if (type == net::kMsgMusic) {
        net::Music mu;
        if (!net::DecodeMusic(data, &mu)) {
            Bad("music", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> lock(g_pose_mutex);
            if (!m.have_music || net::PoseNewer(mu.seq, m.music.seq)) {
                m.music = std::move(mu);
                m.have_music = true;
                m.music_received_ms = GetTickCount64();
            }
        }
    } else if (type == net::kMsgLike) {
        std::uint8_t target = 0;
        std::uint32_t event = 0;
        if (!net::DecodeLike(data, &target, &event)) {
            Bad("like", data.size(), origin);
        } else if (r.likes.First(event) && target == g_my_player.load()) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_my_likes.size() < 64) g_my_likes.push_back({origin, now});
        }
    } else if (type == net::kMsgPulses) {
        net::Pulses ps;
        if (!net::DecodePulses(data, &ps)) {
            Bad("pulses", data.size(), origin);
        } else {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (const net::Pulse& x : ps.items) {
                if (!r.pulses.First(x.id)) {
                    ++r.pulse_dupes;  // a resend (each pulse rides in kPulseSends messages)
                    continue;
                }
                ++r.pulses_received;
                if (m.pulses.size() >= kMaxPartnerPulses) m.pulses.erase(m.pulses.begin());
                m.pulses.push_back({x, ps.hash});
            }
        }
    } else if (type == net::kMsgMeshes) {
        net::MeshSet models;
        std::uint32_t seq = 0;
        if (!net::DecodeMeshes(data, &models, &seq)) {
            Bad("mesh switches", data.size(), origin);
        } else if (!r.have_meshes || net::SeqAccept(seq, r.mesh_seq)) {
            r.have_meshes = true;
            r.mesh_seq = seq;
            std::lock_guard lock(g_pose_mutex);
            m.meshes = std::move(models);
            m.meshes_new = true;
        }
    } else if (type == net::kMsgWorn) {
        net::WornChunk c;
        net::Worn w;
        if (!net::DecodeWornChunk(data, &c)) {
            Bad("worn parts", data.size(), origin);
        } else if (r.worn.Add(c, &w)) {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.peer.character = w.CharacterKey();
            m.peer.character_ms = now;
            m.worn = std::move(w);
            m.worn_new = true;
        }
    } else if (type == net::kMsgParty) {
        net::Party p;
        if (!net::DecodeParty(data, origin, p)) {
            Bad("party", data.size(), origin);
        } else {
            std::lock_guard lock(g_pose_mutex);
            if (!m.peer.status_ms || net::PoseNewer(p.seq, m.peer.status.seq)) {
                m.peer.status = p;
                m.peer.status_ms = now;
            }
        }
    } else if (type == net::kMsgOrderCargo) {
        net::OrderCargo oc;
        if (!net::DecodeOrderCargo(data, &oc)) {
            Bad("order cargo", data.size(), origin);
        } else if (!r.have_order_cargo || net::SeqAccept(oc.seq, r.order_cargo_seq)) {
            r.have_order_cargo = true;
            r.order_cargo_seq = oc.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.order_cargo = std::move(oc);
            m.order_cargo_new = true;
        }
    } else if (type == net::kMsgMarkers) {
        net::Markers mk;
        if (!net::DecodeMarkers(data, &mk)) {
            Bad("map markers", data.size(), origin);
        } else if (!r.have_markers || net::SeqAccept(mk.seq, r.markers_seq)) {
            r.have_markers = true;
            r.markers_seq = mk.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.markers = std::move(mk);
            m.markers_new = true;
        }
    } else if (type == net::kMsgDirt) {
        net::Dirt d;
        if (!net::DecodeDirt(data, &d)) {
            Bad("dirt", data.size(), origin);
        } else if (!r.have_dirt || net::SeqAccept(d.seq, r.dirt_seq)) {
            r.have_dirt = true;
            r.dirt_seq = d.seq;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.dirt = d;
            m.dirt_new = true;
        }
    } else {
        net::Pose p;
        std::span<const std::uint8_t> anim_bytes;
        net::AnimBlock block;
        if (!net::DecodePose(data, &p, &anim_bytes) || (!anim_bytes.empty() && !net::DecodeAnim(anim_bytes, &block))) {
            Bad("pose", data.size(), origin);
        } else if (!r.have_pose || net::SeqAccept(p.seq, r.pose_seq)) {  // older ones arrived out of order
            if (p.player != origin && !r.player_mismatch_logged) {
                r.player_mismatch_logged = true;  // the link's origin counts, not the byte
                LOG("[session] %s's pose says player %u: taken as %s's (the link's origin)", Who(origin).c_str(),
                    p.player, Who(origin).c_str());
            }
            p.player = static_cast<std::uint8_t>(origin);
            {  // on another continent: no body, name, floor or marker of theirs here
                std::lock_guard<std::mutex> l(g_pose_mutex);
                if ((p.flags & net::Pose::kHasEntity) && solo::Apart(p.area, g_local_pose.area))
                    p.flags = static_cast<std::uint8_t>((p.flags & ~net::Pose::kHasEntity) | net::Pose::kElsewhere);
            }
            if (r.have_pose && (p.flags & net::Pose::kHasEntity) != (r.pose_flags & net::Pose::kHasEntity))
                roster_dirty_ = host();  // the roster says who has a character
            r.have_pose = true;
            r.pose_seq = p.seq;
            r.pose_flags = p.flags;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m.peer.pose = p;
            m.peer.pose_ms = now;
            m.pose = p;
            m.pose_new = true;
            static std::uint64_t s_dropped = 0;
            if (block.dropped && s_dropped == 0)
                LOG("[session] %s's animation has values that are not finite or are huge: skipped (%u in this block)",
                    Who(origin).c_str(), block.dropped);
            s_dropped += block.dropped;
            if (!anim_bytes.empty()) {
                if (m.anim.entries.size() + block.entries.size() > kMaxPendingAnim)
                    m.anim.entries.clear();  // the game thread is not taking them: start over
                m.anim.count = block.count;
                m.anim.hash = block.hash;
                m.anim.entries.insert(m.anim.entries.end(), block.entries.begin(), block.entries.end());
            }
        }
    }
}

// Guest: the host's roster. Takes this guest's slot from it and who else is here.
void Net::OnRoster(const std::vector<std::uint8_t>& data) {
    net::Roster ro;
    if (!net::DecodeRoster(data, &ro)) {
        Bad("roster", data.size(), 0);
        return;
    }
    if (have_roster_ && !net::PoseNewer(ro.seq, roster_in_.seq)) return;
    const int me = g_my_player.load();
    if (ro.you != me) {
        LOG("[session] the roster says this game is guest %u (the WELCOME said %d): taking the roster's", ro.you, me);
        g_my_player = ro.you;
        std::lock_guard<std::mutex> l(g_status_mutex);
        g_status.my_player = ro.you;
    }
    const bool first = !have_roster_;
    const bool changed = first || ro.guests.size() != roster_in_.guests.size() || ro.floor_guest != roster_in_.floor_guest;
    bool slots_changed = changed;
    for (int s = 1; s <= net::kMaxGuests && !slots_changed; ++s) slots_changed = ro.Has(s) != roster_in_.Has(s);
    roster_in_ = ro;
    have_roster_ = true;
    g_host_hour = ro.host_hour;
    if (const std::uint32_t old = g_host_world.exchange(ro.world); old != ro.world)
        LOG("[session] the host's world is %08X now (was %08X)", ro.world, old);
    for (int s = 1; s <= net::kMaxGuests; ++s)
        if (s != ro.you) SetPresent(s, ro.Has(s), "the host's roster");
    const bool floor_me = ro.floor_guest == ro.you;
    if (floor_me != g_floor_partner.load()) {
        if (g_shared_floor)
            LOG("[floor] this guest (%d) %s the host's floor guest%s", ro.you, floor_me ? "is now" : "is not",
                floor_me ? "" : ro.floor_guest ? ": shared floor cargo is off in this game (the host's build serves "
                                                 "one guest only: update it)"
                                               : "");
        if (floor_me) ++g_floor_conn;
        g_floor_partner = floor_me;
    }
    if (slots_changed) {
        char line[160];
        int len = std::snprintf(line, sizeof(line), "host");
        for (const net::RosterEntry& e : ro.guests)
            len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), ", guest %u%s (%u ms%s)",
                                 e.slot, e.slot == ro.you ? " = you" : "", e.rtt_ms,
                                 e.flags & net::kRosterHasCharacter ? "" : ", no character");
        LOG("[session] roster %u: %s; floor guest %u; at most %u guest(s)", ro.seq, line, ro.floor_guest, ro.max_guests);
    }
}

// Host: the shared floor serves every connected guest (docs/three-player.md, "Shared floor for every guest").
void Net::ChooseFloorGuests() {
    unsigned mask = 0;
    if (g_shared_floor)
        for (int s = 1; s <= net::kMaxGuests; ++s)
            if (link_.peer_connected(s)) mask |= 1u << s;
    if (mask != floor_guests_) {
        char line[32] = "none";
        int len = 0;
        for (int s = 1; s <= net::kMaxGuests; ++s)
            if (mask & (1u << s))
                len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), "%s%d", len ? ", " : "", s);
        LOG("[floor] the shared floor serves guest(s): %s", line);
        floor_guests_ = mask;
        roster_dirty_ = true;  // each guest learns from its roster whether it is served
    }
    g_floor_guests = floor_guests_;
    g_floor_partner = floor_guests_ != 0;
}

// Host: guest `slot` connected or left: its floor state starts over on both sides of the session (the floor gives back
// what it held when it sees the slot's connection count change).
void Net::ResetFloorSlot(int slot) {
    if (slot < 1 || slot >= kPlayers) return;
    g_floor_guest_conn[slot].fetch_add(1);
    have_ground_sent_[slot] = false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_have_local_ground[slot] = false;
    g_partner_claims[slot].clear();
    g_post_ops_in[slot].clear();
    g_posts_out[slot].clear();
}

void Net::OnBulk(const std::vector<std::uint8_t>& data, int origin, std::uint64_t now) {
    if (host() && origin > 0) {
        if (!net::IsBulkAsk(data)) {
            if (bulk_out_[origin]) bulk_out_[origin]->OnGot(data, now);
        } else if (!bulk_out_[origin]) {
            g_bulk_asks |= 1u << origin;
        }
    } else if (!host() && origin == 0) {
        if (!bulk_in_.OnPart(data, now)) return Bad("world", data.size(), origin);
        g_bulk_percent = bulk_in_.Percent();
        if (auto block = bulk_in_.TakeBlock(); block && g_bulk_ask.load()) {
            LOG("[visit] the host's world is here: %zu KB", block->size() / 1024);
            g_bulk_ask = false;
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g_bulk_in = std::move(block);
        }
    }
}

void Net::SendBulk(std::uint64_t now) {
    if (!host()) {
        if (const auto got = bulk_in_.Take(now)) link_.SendTo(0, *got);
        if (g_bulk_ask.load() && !bulk_in_.Receiving(now) && now - bulk_ask_ms_ >= net::kBulkAskMs) bulk_ask_ms_ = now, link_.SendTo(0, net::BulkAsk());
        return;
    }
    for (int p = 1; p < kPlayers; ++p) {
        std::shared_ptr<const net::Block> block;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            block = std::exchange(g_bulk_out[p], nullptr);
        }
        if (!link_.peer_connected(p)) continue;
        if (block) {
            std::uint32_t id = 0;
            crypto::Random({reinterpret_cast<std::uint8_t*>(&id), sizeof(id)});
            bulk_out_[p].emplace(id, std::move(block)), bulk_since_[p] = now;
        }
        if (!bulk_out_[p]) continue;
        for (const auto& m : bulk_out_[p]->Take(now)) link_.SendTo(p, m);
        if (!bulk_out_[p]->Done()) continue;
        LOG("[visit] guest %d has the whole copy of this world after %.1f s", p, (now - bulk_since_[p]) / 1000.0);
        bulk_out_[p].reset();
        orderlog::ResendActive(true);  // what was started or finished since the copy
    }
}

// Host: the roster to each guest (its own slot in it), on a change and every kRosterEveryMs.
void Net::SendRosters(std::uint64_t now, bool changed) {
    if (!changed && now - roster_ms_ < net::kRosterEveryMs) return;
    roster_ms_ = now;
    net::Roster ro;
    ro.max_guests = static_cast<std::uint8_t>(lc_.max_guests);
    ro.seq = ++roster_seq_;
    ro.host_hour = g_host_hour.load();
    ro.world = g_own_world.load();
    for (int s = 1; s <= net::kMaxGuests; ++s)
        if (link_.peer_connected(s))
            ro.guests.push_back({static_cast<std::uint8_t>(s),
                                 static_cast<std::uint8_t>(recv_[s].pose_flags & net::Pose::kHasEntity
                                                               ? net::kRosterHasCharacter
                                                               : 0),
                                 static_cast<std::uint16_t>(std::min<std::uint32_t>(link_.peer_rtt_ms(s), 65535))});
    for (const net::RosterEntry& e : ro.guests) {
        ro.you = e.slot;
        // Every served guest is told it is "the floor guest" (the roster's field per guest): no protocol change.
        ro.floor_guest = static_cast<std::uint8_t>(floor_guests_ & (1u << e.slot) ? e.slot : 0);
        link_.SendTo(e.slot, net::EncodeRoster(ro));
    }
    if (changed) {
        char line[160];
        int len = std::snprintf(line, sizeof(line), "host (you)");
        for (const net::RosterEntry& e : ro.guests)
            len += std::snprintf(line + len, sizeof(line) - static_cast<std::size_t>(len), ", guest %u (%s, %u ms)",
                                 e.slot, link_.peer_address(e.slot).c_str(), e.rtt_ms);
        LOG("[session] roster %u: %s; floor guests mask %02X", ro.seq, line, floor_guests_);
    }
    std::lock_guard<std::mutex> l(g_status_mutex);
    g_status.players = "host";
    for (const net::RosterEntry& e : ro.guests) g_status.players += ", guest " + std::to_string(e.slot);
}

void Net::SendLocal(std::uint64_t now) {
    const int me = g_my_player.load();
    if (now >= next_pose_ms_) {
        net::Pose p;
        bool send = false;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_local_new) {
                p = g_local_pose, g_local_new = false, send = true;
                anim_.values.swap(g_local_anim.values);  // the newest; the game thread refills its copy
                anim_.types.swap(g_local_anim.types);
                anim_.hash = g_local_anim.hash;
                g_local_anim.values.clear();
                rises_ = g_local_rises;
                g_local_rises.fill(0);
            }
        }
        if (send) {
            p.seq = ++send_seq_;
            p.player = static_cast<std::uint8_t>(me < 0 ? 0 : me);
            std::vector<std::uint8_t> buf(net::kPoseSize);
            const bool with_anim = (p.flags & net::Pose::kHasEntity) && !anim_.values.empty() &&
                                   anim_.types.size() == anim_.values.size();
            net::EncodePose(p, buf.data(), with_anim ? net::kMsgPoseAnim : net::kMsgPose);
            // The budget leaves room for the relay's origin byte: the host may pass this on to the other guests.
            if (with_anim)
                encoder_.Encode(anim_.types.data(), anim_.values.data(), anim_.values.size(), anim_.hash,
                                net::kMaxRelayed - net::kPoseSize, &buf);
            link_.Send(buf);
            // Pulses: the rises since the last send that are 0 again now, tied to this pose; then the message,
            // right after the pose + anim packet, while any pulse is still to be (re)sent.
            if (with_anim && anim_.hash != pulse_hash_) pulse_hash_ = anim_.hash, pulse_window_.Drop();  // another table
            made_.clear();
            unsigned as_value = 0;
            if (with_anim)
                net::PulsesFromRises(rises_, anim_.types.data(), anim_.values.data(), anim_.values.size(), &made_, &as_value);
            pc_.as_value += as_value;
            for (const std::uint16_t index : made_) {
                const std::uint16_t id = pulse_window_.Add(index, p.seq);
                ++pc_.made;
                static unsigned s_sent_logs = 0;  // per game run: foot flags alone would fill a per-window cap
                if (s_sent_logs < 200) {
                    ++s_sent_logs;
                    char name[64];
                    game::AnimVarName(anim_.hash, index, name, sizeof(name));
                    LOG("[pulse] sent: index %u %s, id %u, pose seq %u", index, name, id, p.seq);
                } else {
                    ++pc_.unlogged;
                }
            }
            if (with_anim && pulse_window_.Build(&pulse_items_)) {
                net::Pulses msg;
                msg.hash = pulse_hash_;
                msg.items = pulse_items_;
                link_.Send(net::EncodePulses(msg));
                ++pc_.messages;
            }
            {  // shots (issue #7): each of your bullets rides in net::kShotSends of these, one per pose packet
                std::vector<net::Shot> batch;
                {
                    std::lock_guard<std::mutex> l(g_pose_mutex);
                    for (ShotOut& o : g_shots_out)
                        if (batch.size() < net::kShotsMax) batch.push_back(o.shot), --o.left;
                    std::erase_if(g_shots_out, [](const ShotOut& o) { return o.left == 0; });
                }
                if (!batch.empty()) link_.Send(net::EncodeShots(batch));
            }
            {  // the hits on you, the same way
                std::vector<net::Hit> hits;
                {
                    std::lock_guard<std::mutex> l(g_pose_mutex);
                    for (HitOut& o : g_hits_out)
                        if (hits.size() < 4) hits.push_back(o.hit), --o.left;
                    std::erase_if(g_hits_out, [](const HitOut& o) { return o.left == 0; });
                }
                for (const net::Hit& h : hits) link_.Send(net::EncodeHit(h));
            }
            {  // the lines of your voice, the same way
                std::vector<net::Line> lines;
                {
                    std::lock_guard<std::mutex> l(g_pose_mutex);
                    for (LineOut& o : g_lines_out) lines.push_back(o.line), --o.left;
                    std::erase_if(g_lines_out, [](const LineOut& o) { return o.left == 0; });
                }
                for (const net::Line& l : lines) link_.Send(net::EncodeLine(l));
            }
            // on schedule, not "33 ms after the last one": Sleep wakes in ~16 ms steps, which would give ~21 a second
            next_pose_ms_ = next_pose_ms_ + kPoseIntervalMs < now ? now : next_pose_ms_ + kPoseIntervalMs;
        }
    }
    for (int p = 1; p < kPlayers; ++p)  // no name came: "Player 2"
        if (now - joined_ms_[p] >= 3000) PostJoined(p);
    if (now - name_sent_ms_ >= net::kNameEveryMs) {  // your name, now and then (each message stands alone)
        name_sent_ms_ = now;
        std::string name;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            name = MyName();
        }
        if (!name.empty()) link_.Send(net::EncodeName(name));
    }
    {  // gear: on a change (not too often), and again now and then
        net::Gear g;
        bool have = false;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            g = g_local_gear, have = g_have_local_gear;
        }
        const bool changed = !have_gear_sent_ || !g.SameAs(gear_sent_);
        constexpr unsigned strand = (1u << net::Gear::kToolShift) | net::Gear::kStrandPartsKnown |
                                    (7u << net::Gear::kStrandPartShift);
        const bool hand_change = have && ((g.equip_shown ^ gear_sent_.equip_shown) & strand);
        const auto interval = hand_change ? 100u : net::kGearMinMs;
        if (have && ((changed && now - gear_sent_ms_ >= interval) || now - gear_sent_ms_ >= net::kGearRepeatMs)) {
            g.seq = ++gear_seq_;
            std::vector<std::uint8_t> buf(net::kGearSize);
            net::EncodeGear(g, buf.data());
            link_.Send(buf);
            gear_sent_ = g, have_gear_sent_ = true, gear_sent_ms_ = now;
        }
    }
    {
        net::Mules x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_mules_new, false);
            if (have) x.list = std::move(g_local_mules);
        }
        if (have) x.seq = ++mules_seq_, link_.Send(net::EncodeMules(x));
    }
    {
        net::Holograms x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_holograms_new, false);
            if (have) x = std::move(g_local_holograms);
        }
        if (have) x.seq = ++holograms_seq_, link_.Send(net::EncodeHolograms(x));
    }
    {
        net::Rescue x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_rescue_new, false);
            x = g_local_rescue;
        }
        if (have) x.seq = ++rescue_seq_, link_.Send(net::EncodeRescue(x));
    }
    {
        net::Creatures x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_creatures_new, false);
            if (have) x = std::move(g_local_creatures);
        }
        if (have) x.seq = ++creatures_seq_, link_.Send(net::EncodeCreatures(x));
    }
    {
        net::TruckGuns x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_truckguns_new, false);
            if (have) x = std::move(g_local_truckguns);
        }
        if (have) x.seq = ++truckguns_seq_, link_.Send(net::EncodeTruckGuns(x));
    }
    {
        net::Hooks x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_hooks_new, false);
            if (have) x = std::move(g_local_hooks);
        }
        if (have) x.seq = ++hooks_seq_, link_.Send(net::EncodeHooks(x));
    }
    {
        net::Watchers x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_watchers_new, false);
            if (have) x = std::move(g_local_watchers);
        }
        if (have) x.seq = ++watchers_seq_, link_.Send(net::EncodeWatchers(x));
    }
    {
        net::Grabs x;
        bool have;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            have = std::exchange(g_local_grabs_new, false);
            if (have) x = std::move(g_local_grabs);
        }
        if (have) x.seq = ++grabs_seq_, link_.Send(net::EncodeGrabs(x));
    }
    {  // the enemy report (log only): on a change (not too often), and again now and then; relayed by the host
        net::Enemies e;
        bool have = false;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            if (g_have_local_enemies) e = g_local_enemies, have = true;
        }
        // A paused game can leave the last report published indefinitely.
        // Recalculate age at each transmission, even without a game tick.
        const auto tick = GetTickCount64();
        std::erase_if(e.defeats, [tick](const auto& d) {
            return tick >= d.since_ms && tick - d.since_ms >= net::kKnockoutMs;
        });
        const auto repeat = e.defeats.empty() ? net::kEnemyRepeatMs : net::kDefeatRepeatMs;
        const bool changed = !have_enemies_sent_ || !e.SameAs(enemies_sent_);
        if (have && ((changed && now - enemies_sent_ms_ >= net::kEnemyMinMs) ||
                     now - enemies_sent_ms_ >= repeat)) {
            e.seq = ++enemies_seq_;
            link_.Send(net::EncodeEnemies(e, tick));
            enemies_sent_ = std::move(e), have_enemies_sent_ = true, enemies_sent_ms_ = now;
        }
    }
    if (g_shared_floor && host()) {  // each served guest's ground, before the cargo (spec (7)); to that guest only
        for (int slot = 1; slot <= net::kMaxGuests; ++slot) {
            if (!(floor_guests_ & (1u << slot))) continue;
            net::Ground ground;
            bool have_ground = false;
            {
                std::lock_guard<std::mutex> l(g_pose_mutex);
                if (g_have_local_ground[slot]) ground = g_local_ground[slot], have_ground = true;
            }
            const bool changed = !have_ground_sent_[slot] || !ground.SameAs(ground_sent_[slot]);
            if (have_ground && ((changed && now - ground_sent_ms_[slot] >= net::kGroundMinMs) ||
                                now - ground_sent_ms_[slot] >= net::kGroundRepeatMs)) {
                ground.seq = ++ground_seq_;  // one counter for all: still rising for each guest
                for (const auto& chunk : net::EncodeGround(ground)) link_.SendTo(slot, chunk);
                ground_sent_[slot] = std::move(ground), have_ground_sent_[slot] = true, ground_sent_ms_[slot] = now;
            }
        }
    } else if (g_shared_floor && g_floor_partner) {  // the floor guest's claims
        net::FloorClaims c;
        bool claims_changed = false;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            c.claims = g_local_claims;
            claims_changed = g_local_claims_changed;
            g_local_claims_changed = false;
        }
        if (!c.claims.empty() && (claims_changed || now - claims_sent_ms_ >= net::kClaimRepeatMs)) {
            // net::kClaimsMax a message: one message used to carry the first 8 and leave the rest out.
            for (std::size_t at = 0; at < c.claims.size(); at += net::kClaimsMax) {
                net::FloorClaims part;
                part.seq = ++claims_seq_;
                const std::size_t end = std::min(c.claims.size(), at + net::kClaimsMax);
                part.claims.assign(c.claims.begin() + at, c.claims.begin() + end);
                link_.Send(net::EncodeFloorClaims(part));
            }
            claims_sent_ms_ = now;
        }
    }
    {  // world events: each sent net::kEventSends times, to every peer (the host relays)
        std::vector<net::WorldEvent> ev;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (EventOut& o : g_events_out)
                if (ev.size() < net::kEventsMax) ev.push_back(o.e), --o.left;
            std::erase_if(g_events_out, [](const EventOut& o) { return o.left == 0; });
        }
        if (!ev.empty()) link_.Send(net::EncodeEvents(ev));
    }
    {  // throws (public issue 30): each sent net::kThrowSends times, to every peer (the host relays)
        std::vector<net::Throw> out;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (ThrowOut& o : g_throws_out)
                if (out.size() < 8) out.push_back(o.t), --o.left;
            std::erase_if(g_throws_out, [](const ThrowOut& o) { return o.left == 0; });
        }
        for (const net::Throw& t : out) link_.Send(net::EncodeThrow(t));
    }
    {  // special weapons (public issue 48), as the throws
        std::vector<net::Special> out;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (SpecialOut& o : g_specials_out)
                if (out.size() < 8) out.push_back(o.s), --o.left;
            std::erase_if(g_specials_out, [](const SpecialOut& o) { return o.left == 0; });
        }
        for (const net::Special& s : out) link_.Send(net::EncodeSpecial(s));
    }
    {  // posts (issue #29): the host's per guest, the guest's ops
        std::vector<std::vector<std::uint8_t>> out[kPlayers];
        std::vector<net::PostOp> ops;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            for (int s = 1; s < kPlayers; ++s) out[s].swap(g_posts_out[s]);
            for (PostOpOut& o : g_post_ops_out)
                if (ops.size() < net::kPostOpsMax) ops.push_back(o.op), --o.left;
            std::erase_if(g_post_ops_out, [](const PostOpOut& o) { return o.left == 0; });
        }
        if (host())
            for (int s = 1; s < kPlayers; ++s)
                for (const auto& m : out[s]) link_.SendTo(s, m);
        if (!host() && !ops.empty()) link_.Send(net::EncodePostOps(ops));
    }
    {  // the shared world's list: what is lost is asked for again (net/worldlist.hpp)
        std::vector<ListMessage> out;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            out.swap(g_list_out);
        }
        for (const ListMessage& m : out)
            if (link_.peer_connected(m.player)) link_.SendTo(m.player, m.bytes);
    }
    {  // the stations' materials: an order is asked again until answered (stationstock.cpp)
        std::vector<std::pair<int, std::vector<std::uint8_t>>> out;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            out.swap(g_stock_out);
        }
        for (const auto& [player, m] : out)
            if (link_.peer_connected(player)) link_.SendTo(player, m);
    }
    {  // who drives which truck: said again every 250 ms (truckowner.cpp)
        std::vector<std::pair<int, std::vector<std::uint8_t>>> out;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            out.swap(g_wheel_out);
        }
        for (const auto& [player, m] : out)
            if (link_.peer_connected(player)) link_.SendTo(player, m);
    }
    {  // world pick-ups: each resent for net::kPickupResendMs, to every peer
        std::lock_guard<std::mutex> l(g_pose_mutex);
        for (net::Pickup p : g_new_pickups) {
            if (!pickup_event_) pickup_event_ = static_cast<std::uint32_t>(GetTickCount64() * 2654435761u) ^ GetCurrentProcessId();
            p.event = ++pickup_event_;
            for (int peer = 0; peer < kPlayers; ++peer)
                if (link_.peer_connected(peer)) pickups_out_[peer].Add(p, now), pickups_out_[peer].Fresh();
        }
        g_new_pickups.clear();
    }
    {  // order notices (log only): each sent net::kOrderSends times, net::kOrderRepeatMs apart, to every peer
        std::lock_guard<std::mutex> l(g_pose_mutex);
        for (net::OrderNotice n : g_new_orders) {
            if (!order_event_) order_event_ = static_cast<std::uint32_t>(GetTickCount64() * 40503u) ^ GetCurrentProcessId();
            n.event = ++order_event_;
            if (orders_out_.size() < 64) orders_out_.push_back({net::EncodeOrder(n), now, net::kOrderSends});
        }
        g_new_orders.clear();
        for (auto& m : g_new_steps) orders_out_.push_back({std::move(m), now, net::kOrderSends});
        g_new_steps.clear();
        for (net::Score& s : g_new_scores) {
            if (!score_event_) score_event_ = static_cast<std::uint32_t>(GetTickCount64() * 40503u) ^ GetCurrentProcessId();
            s.event = ++score_event_;
            orders_out_.push_back({net::EncodeScore(s), now, net::kOrderSends});
        }
        g_new_scores.clear();
    }
    for (OrderOut& o : orders_out_)
        if (o.left && now >= o.next) {
            for (int peer = 0; peer < kPlayers; ++peer)
                if (link_.peer_connected(peer)) link_.SendTo(peer, o.msg);
            --o.left, o.next = now + net::kOrderRepeatMs;
        }
    std::erase_if(orders_out_, [](const OrderOut& o) { return o.left == 0; });
    if (host() && now - weather_sent_ms_ >= net::kWeatherEveryMs) {  // weather (issue #35): the whole table to every guest
        weather_sent_ms_ = now;
        std::vector<std::vector<std::uint8_t>> w;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            w = g_weather_out;
        }
        for (int peer = 0; peer < kPlayers; ++peer)
            if (link_.peer_connected(peer))
                for (const auto& m : w) link_.SendTo(peer, m);
    }
    if (now - boss_sent_ms_ >= net::kBossEveryMs) {  // the boss fight
        net::Boss b;
        bool fresh;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            b = g_boss_out, fresh = g_boss_out_ms && now - g_boss_out_ms < 1000;
        }
        if (fresh) {
            boss_sent_ms_ = now;
            b.seq = ++boss_seq_;
            const auto m = net::EncodeBoss(b);
            for (int peer = 0; peer < kPlayers; ++peer)
                if (link_.peer_connected(peer)) link_.SendTo(peer, m);
        }
    }
    if (host() && now - picks_sent_ms_ >= net::kPicksEveryMs) {  // order pieces picked up: the whole list, also when empty
        picks_sent_ms_ = now;
        std::vector<std::uint8_t> m;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            m = net::EncodePicks(g_picks_out);
        }
        for (int peer = 0; peer < kPlayers; ++peer)
            if (link_.peer_connected(peer)) link_.SendTo(peer, m);
    }
    if (host() && now - qpid_sent_ms_ >= net::kQpidEveryMs) {  // network areas: the whole list to every guest
        qpid_sent_ms_ = now;
        std::vector<std::vector<std::uint8_t>> q;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            q = g_qpid_out;
        }
        for (int peer = 0; peer < kPlayers; ++peer)
            if (link_.peer_connected(peer))
                for (const auto& m : q) link_.SendTo(peer, m);
    }
    if (host()) {  // the world's tables and cargo on its way, for guests in this world
        std::vector<std::vector<std::uint8_t>> tables;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            tables.swap(g_tables_out);
            tables.insert(tables.end(), std::make_move_iterator(g_flights_out.begin()), std::make_move_iterator(g_flights_out.end()));
            g_flights_out.clear();
        }
        for (int peer = 0; peer < kPlayers; ++peer)
            if (link_.peer_connected(peer))
                for (const auto& m : tables) link_.SendTo(peer, m);
    }
    {  // repairs (issue #28): each sent net::kRepairSends times, net::kRepairRepeatMs apart, to every peer
        std::lock_guard<std::mutex> l(g_pose_mutex);
        for (net::Repair rp : g_new_repairs) {
            if (!repair_event_) repair_event_ = static_cast<std::uint32_t>(GetTickCount64() * 2654435761u) ^ GetCurrentProcessId();
            rp.event = ++repair_event_;
            if (repairs_out_.size() < 64) repairs_out_.push_back({net::EncodeRepair(rp), now, net::kRepairSends});
        }
        g_new_repairs.clear();
    }
    for (OrderOut& o : repairs_out_)
        if (o.left && now >= o.next) {
            for (int peer = 0; peer < kPlayers; ++peer)
                if (link_.peer_connected(peer)) link_.SendTo(peer, o.msg);
            --o.left, o.next = now + net::kRepairRepeatMs;
        }
    std::erase_if(repairs_out_, [](const OrderOut& o) { return o.left == 0; });
    {  // likes: each one given, the same way; and your totals for the boards
        std::lock_guard<std::mutex> l(g_pose_mutex);
        for (const std::uint8_t target : g_new_likes) {
            if (!like_event_) like_event_ = static_cast<std::uint32_t>(GetTickCount64() * 2246822519u) ^ GetCurrentProcessId();
            likes_out_.push_back({net::EncodeLike(target, ++like_event_), now, net::kLikeSends});
        }
        g_new_likes.clear();
        if (g_have_local_likes && now - likes_sent_ms_ >= (g_local_likes.SameAs(likes_sent_) ? net::kLikesRepeatMs : net::kLikesMinMs)) {
            likes_sent_ = g_local_likes, likes_sent_.seq = ++likes_seq_, likes_sent_ms_ = now;
            link_.Send(net::EncodeLikes(likes_sent_));
        }
        if (g_have_local_music && now - music_sent_ms_ >= (g_local_music.SameAs(music_sent_) ? net::kMusicRepeatMs : net::kMusicMinMs)) {
            music_sent_ = g_local_music, music_sent_.seq = ++music_seq_, music_sent_ms_ = now;
            link_.Send(net::EncodeMusic(music_sent_));
        }
    }
    for (OrderOut& o : likes_out_)
        if (o.left && now >= o.next) {
            link_.Send(o.msg);
            --o.left, o.next = now + net::kLikeRepeatMs;
        }
    std::erase_if(likes_out_, [](const OrderOut& o) { return o.left == 0; });
    for (int peer = 0; peer < kPlayers; ++peer)
        if (net::Pickups pk; link_.peer_connected(peer) && pickups_out_[peer].Due(now, &pk)) {
            pk.seq = ++pickups_seq_;
            link_.SendTo(peer, net::EncodePickups(pk));
        }
    SendSaved(now);
    net::Cargo c;  // cargo: the same rule
    bool have_cargo = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_cargo) c = g_local_cargo, have_cargo = true;
    }
    const bool cargo_changed = !have_cargo_sent_ || !c.SameAs(cargo_sent_);
    if (have_cargo && ((cargo_changed && now - cargo_sent_ms_ >= net::kCargoMinMs) || now - cargo_sent_ms_ >= net::kCargoRepeatMs)) {
        c.seq = ++cargo_seq_;
        link_.Send(net::EncodeCargo(c));
        cargo_sent_ = std::move(c), have_cargo_sent_ = true, cargo_sent_ms_ = now;
    }
    net::Backpack b;  // the backpack: the same rule
    bool have_backpack = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_backpack) b = g_local_backpack, have_backpack = true;
    }
    const bool backpack_changed = !have_backpack_sent_ || !b.SameAs(backpack_sent_);
    if (have_backpack && ((backpack_changed && now - backpack_sent_ms_ >= net::kBackpackMinMs) ||
                          now - backpack_sent_ms_ >= net::kBackpackRepeatMs)) {
        b.seq = ++backpack_seq_;
        link_.Send(net::EncodeBackpack(b));
        backpack_sent_ = std::move(b), have_backpack_sent_ = true, backpack_sent_ms_ = now;
    }
    net::Dirt d;  // the suit's dirt: the same rule
    bool have_dirt = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_dirt) d = g_local_dirt, have_dirt = true;
    }
    if (have_dirt && (((!have_dirt_sent_ || !d.SameAs(dirt_sent_)) && now - dirt_sent_ms_ >= net::kDirtMinMs) ||
                      now - dirt_sent_ms_ >= net::kDirtRepeatMs)) {
        d.seq = ++dirt_seq_;
        link_.Send(net::EncodeDirt(d));
        dirt_sent_ = d, have_dirt_sent_ = true, dirt_sent_ms_ = now;
    }
    net::Party p;
    std::uint64_t updated;
    {
        std::lock_guard lock(g_pose_mutex);
        p = g_local_party;
        updated = g_party_updated;
    }
    if (now - party_ms_ >= (p.scene == party_scene_ ? 150 : 10)) {  // a new scene at once: one that waits for all starts on it
        party_ms_ = now, party_scene_ = p.scene;
        // A stalled simulation must not renew its last vote indefinitely.
        if (updated && updated <= now && now - updated < 750) {
            p.seq = ++party_seq_;
            link_.Send(net::EncodeParty(p));
        }
    }
    net::Markers mk;  // the map markers: the same rule
    bool have_markers = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_markers) mk = g_local_markers, have_markers = true;
    }
    if (have_markers && (((!have_markers_sent_ || !mk.SameAs(markers_sent_)) && now - markers_sent_ms_ >= net::kMarkersMinMs) ||
                         now - markers_sent_ms_ >= net::kMarkersRepeatMs)) {
        mk.seq = ++markers_seq_;
        link_.Send(net::EncodeMarkers(mk));
        markers_sent_ = std::move(mk), have_markers_sent_ = true, markers_sent_ms_ = now;
    }
    net::OrderCargo oc;  // the shared order cargo you hold: the same rule
    bool have_oc = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_order_cargo) oc = g_local_order_cargo, have_oc = true;
    }
    if (have_oc && (((!have_order_cargo_sent_ || !oc.SameAs(order_cargo_sent_)) && now - order_cargo_sent_ms_ >= net::kOrderCargoMinMs) ||
                    now - order_cargo_sent_ms_ >= net::kOrderCargoRepeatMs)) {
        oc.seq = ++order_cargo_seq_;
        link_.Send(net::EncodeOrderCargo(oc));
        order_cargo_sent_ = std::move(oc), have_order_cargo_sent_ = true, order_cargo_sent_ms_ = now;
    }
    net::Worn w;  // the worn parts: the same rule, in as many chunks as the set needs
    net::MeshSet meshes;
    bool have_worn = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        if (g_have_local_worn) {
            w = g_local_worn;
            meshes = g_local_meshes;
            have_worn = true;
        }
    }
    if (have_worn && (((!have_worn_sent_ || !w.SameAs(worn_sent_) || meshes != meshes_sent_) && now - worn_sent_ms_ >= net::kWornMinMs) ||
                      now - worn_sent_ms_ >= net::kWornRepeatMs)) {
        w.seq = ++worn_seq_;
        // Unknown app types are counted as bad poses by earlier builds. Only
        // send this optional companion where both ends know its layout.
        const auto packet = net::EncodeMeshes(meshes, w.seq);
        for (int peer = host() ? 1 : 0; peer <= (host() ? net::kMaxGuests : 0); ++peer)
            if (link_.peer_connected(peer) && link_.peer_build(peer) == lc_.build_id)
                link_.SendTo(peer, packet);
        meshes_sent_ = std::move(meshes);
        for (const auto& chunk : net::EncodeWorn(w, net::kMaxRelayed)) link_.Send(chunk);
        worn_sent_ = std::move(w), have_worn_sent_ = true, worn_sent_ms_ = now;
    }
}

// Every 10 s while anyone is connected: what went to and came from each peer, and what the host relayed.
void Net::LogBandwidth(std::uint64_t now) {
    if (!bw_ms_) bw_ms_ = now;
    if (now - bw_ms_ < 10000) return;
    const double secs = static_cast<double>(now - bw_ms_) / 1000.0;
    bw_ms_ = now;
    for (int peer = 0; peer < kPlayers; ++peer) {
        const net::PeerStats s = link_.peer_stats(peer);
        const net::PeerStats& was = bw_last_[peer];
        if (link_.peer_connected(peer)) {
            const bool restarted = s.bytes_out < was.bytes_out || s.bytes_in < was.bytes_in;  // a new peer in the slot
            const net::PeerStats& base = restarted ? net::PeerStats{} : was;
            LOG("[net] 10 s, %s (%s): out %.1f kB/s (%.0f packets/s), in %.1f kB/s (%.0f packets/s), round trip %u ms%s",
                Who(peer).c_str(), link_.peer_address(peer).c_str(), (s.bytes_out - base.bytes_out) / 1024.0 / secs,
                (s.packets_out - base.packets_out) / secs, (s.bytes_in - base.bytes_in) / 1024.0 / secs,
                (s.packets_in - base.packets_in) / secs, link_.peer_rtt_ms(peer),
                host() && relayed_[peer] ? (", relayed " + std::to_string(relayed_[peer]) + " of its messages").c_str()
                                         : "");
        }
        bw_last_[peer] = s;
        relayed_[peer] = 0;
        if (roster_dropped_[peer])
            LOG("[net] 10 s: %llu relayed message(s) from %s dropped: the roster does not list that player (yet)",
                roster_dropped_[peer], Who(peer).c_str());
        roster_dropped_[peer] = 0;
    }
    if (link_.relay_dropped() != relay_dropped_logged_) {
        LOG("[net] 10 s: %llu relay packet(s) sent by a guest dropped (only the host relays)",
            link_.relay_dropped() - relay_dropped_logged_);
        relay_dropped_logged_ = link_.relay_dropped();
    }
}

void Net::LogPulses(std::uint64_t now) {
    if (!pc_.since) pc_.since = now;
    if (now - pc_.since < 10000) return;
    std::uint64_t flush_calls = 0;
    double flush_us = 0;
    bool flush_off = false;
    game::TakeFlushCost(&flush_calls, &flush_us, &flush_off);
    const std::uint64_t tick_rises = g_tick_rises.exchange(0), flush_pulses = g_flush_pulses.exchange(0);
    std::uint64_t received = 0, dupes = 0, gaps = 0;
    char per[128] = "";
    int len = 0;
    for (int o = 0; o < kPlayers; ++o) {
        received += recv_[o].pulses_received, dupes += recv_[o].pulse_dupes, gaps += recv_[o].pulses.Gaps();
        if (recv_[o].pulses_received && len < 100)
            len += std::snprintf(per + len, sizeof(per) - static_cast<std::size_t>(len), " %s %llu;", Who(o).c_str(),
                                 recv_[o].pulses_received);
        recv_[o].pulses_received = recv_[o].pulse_dupes = 0;
    }
    if (tick_rises || flush_pulses || pc_.made || received || dupes)
        LOG("[pulse] 10 s: tick-sampler rises %llu, anim_flush pulses %llu (detour %llu calls, %.2f us each%s); "
            "pulses sent %llu (%u not logged), rises still 1 at send (sent as values) %llu, messages %llu, "
            "window %zu (dropped %u); received %llu (%s), dupes %llu, id gaps %llu",
            tick_rises, flush_pulses, flush_calls, flush_calls ? flush_us / flush_calls : 0.0,
            flush_off ? ", STOPPED after a fault" : "", pc_.made, pc_.unlogged, pc_.as_value, pc_.messages,
            pulse_window_.Pending(), pulse_window_.Dropped(), received, len ? per + 1 : "none", dupes, gaps);
    pc_ = {};
    pc_.since = now;
}

void Net::RunLink() {
    last_ = link_.state();
    have_roster_ = false;
    while (!g_stop.load()) {
        const std::uint64_t now = GetTickCount64();
        link_.Tick(now);
        for (auto& e : link_.TakeEvents()) {
            switch (e.kind) {
                case net::LinkEvent::Kind::connected: OnConnected(e, now); break;
                case net::LinkEvent::Kind::disconnected: OnDisconnected(e); break;
                case net::LinkEvent::Kind::refused: LOG("[session] refused: %s", e.reason.c_str()); break;
                case net::LinkEvent::Kind::data: OnData(e, now); break;
            }
        }
        g_connected = link_.state() == net::State::connected;
        if (host()) {
            ChooseFloorGuests();
            if (g_world_new.exchange(false)) roster_dirty_ = true;
            if (link_.state() == net::State::connected) SendRosters(now, roster_dirty_);
            else if (roster_dirty_) {
                std::lock_guard<std::mutex> l(g_status_mutex);
                g_status.players.clear();
            }
            roster_dirty_ = false;
        }
        if (link_.state() == net::State::connected) {
            SendLocal(now);
            SendBulk(now);
            LogBandwidth(now);
        }
        LogPulses(now);
        if (link_.state() != last_ || now - last_status_ms_ >= 1000) {
            last_status_ms_ = now;
            SetLinkStatus(link_.state(), link_.state() == net::State::failed ? link_.fail_reason() : "", link_.rtt_ms());
            std::lock_guard<std::mutex> l(g_status_mutex);
            g_status.partners = 0;
            for (int p = 0; p < kPlayers; ++p) g_status.partners += present_[p] ? 1 : 0;
            for (int p = 0; p < kPlayers; ++p) {  // the co-op window's player list
                Status::Player& pl = g_status.list[p];
                pl = Status::Player{};
                pl.you = p == g_my_player.load();
                pl.present = pl.you || present_[p];
                if (!present_[p] || pl.you) continue;
                pl.has_char = (recv_[p].pose_flags & net::Pose::kHasEntity) != 0;
                pl.elsewhere = (recv_[p].pose_flags & net::Pose::kElsewhere) != 0;
                pl.direct = host() || p == 0;
                if (pl.direct) {
                    pl.address = host() ? link_.peer_address(p) : link_.peer_address();
                    pl.rtt_ms = host() ? link_.peer_rtt_ms(p) : link_.rtt_ms();
                } else {
                    for (const net::RosterEntry& e : roster_in_.guests)
                        if (e.slot == p) pl.rtt_ms = e.rtt_ms, pl.has_char = pl.has_char || (e.flags & net::kRosterHasCharacter);
                }
            }
            if (!host()) {
                g_status.players.clear();
                if (link_.state() == net::State::connected) {
                    g_status.players = "host";
                    for (int s = 1; s <= net::kMaxGuests; ++s)
                        if (s == g_my_player.load() || present_[s])
                            g_status.players += ", guest " + std::to_string(s) + (s == g_my_player.load() ? " (you)" : "");
                }
            }
        }
        if (link_.state() != last_) {
            last_ = link_.state();
            LOG("[session] link %s%s%s", StateName(last_), last_ == net::State::failed ? ": " : "",
                last_ == net::State::failed ? link_.fail_reason().c_str() : "");
        }
        if (last_ == net::State::connected && now - last_rtt_log_ >= 30000) {
            last_rtt_log_ = now;
            LOG("[session] round trip %u ms (%d other player(s))", link_.rtt_ms(), link_.connected_count());
        }
        if (last_ == net::State::failed) break;
        Sleep(5);
    }
    g_connected = false;
    for (int p = 0; p < kPlayers; ++p) SetPresent(p, false, g_stop.load() ? "the session stopped" : "the link stopped");
    for (bool& b : replay_players_) b = false;
    replay_start_ms_ = replay_wait_ms_ = 0;

    g_floor_partner = false;
    g_floor_guests = 0;
    floor_guests_ = 0;
}

// record_partner: the file opens at the first message (a session with nobody else leaves no file).
void Net::Record(int origin, const std::vector<std::uint8_t>& data, std::uint64_t now) {
    if (g_record_path.empty() || rec_failed_ || replay_) return;
    if (!rec_) {
        rec_ = _wfopen(g_record_path.c_str(), L"wb");
        const auto header = net::EncodeRecordingHeader(net::kProtocolVersion, static_cast<std::uint8_t>(g_my_player.load()));
        if (!rec_ || std::fwrite(header.data(), 1, header.size(), rec_) != header.size()) {
            rec_failed_ = true;
            LOG("[record] could not write the recording file: recording is off for this session");
            return;
        }
        rec_start_ms_ = now;
        LOG("[record] recording the other players' messages to %ls", g_record_path.c_str());
    }
    if (rec_bytes_ > kMaxRecordingBytes) return;
    const auto entry = net::EncodeRecordedMessage(static_cast<std::uint32_t>(now - rec_start_ms_),
                                                  static_cast<std::uint8_t>(origin), data);
    if (entry.empty()) return;
    std::fwrite(entry.data(), 1, entry.size(), rec_);
    rec_bytes_ += entry.size();
    if (now - rec_flush_ms_ >= 1000) std::fflush(rec_), rec_flush_ms_ = now;  // a crash loses at most a second
    if (rec_bytes_ > kMaxRecordingBytes) LOG("[record] the recording reached %llu MB: it stops here", kMaxRecordingBytes >> 20);  // the file stays whole
}

// replay_partner: this game takes the recorder's place (its player number and role) with no link; once your character
// is in the world (and 10 s more), the recording plays from its start, each recorded player counting as here while it
// plays. At its end they leave, and it starts again 15 s after that.
void Net::TickReplay(std::uint64_t now) {
    if (!replay_) return;
    if (!replay_start_ms_) {
        bool in_world;
        {
            std::lock_guard<std::mutex> l(g_pose_mutex);
            in_world = (g_local_pose.flags & net::Pose::kHasEntity) != 0;
        }
        if (!in_world) {
            replay_wait_ms_ = 0;
            return;
        }
        if (!replay_wait_ms_) replay_wait_ms_ = now + (replay_runs_ ? 15000 : 10000);
        if (now < replay_wait_ms_) return;
        replay_start_ms_ = now, replay_next_ = 0, replay_wait_ms_ = 0;
        ++replay_runs_;
        for (Recv& r : recv_) r = Recv{};  // each run numbers from scratch
        if (!host()) ground_in_.Reset(), ++g_floor_conn;  // a new "connection" for the floor, as OnConnected
        LOG("[replay] playing %s (run %u): %zu message(s) over %u s", g_replay_name.c_str(), replay_runs_,
            replay_->messages.size(), replay_->messages.empty() ? 0u : replay_->messages.back().ms / 1000);
    }
    const auto& msgs = replay_->messages;
    for (; replay_next_ < msgs.size() && msgs[replay_next_].ms <= now - replay_start_ms_; ++replay_next_) {
        const net::RecordedMessage& m = msgs[replay_next_];
        const int origin = m.origin;
        if (origin >= kPlayers || origin == g_my_player.load()) continue;
        if (!replay_players_[origin]) {
            replay_players_[origin] = true;
            SetPresent(origin, true, "replay");
        }
        OnMessage(origin, m.data, now);
    }
    if (replay_next_ < msgs.size()) return;
    LOG("[replay] the recording ended (run %u); it plays again 15 s after your character is in the world", replay_runs_);
    for (int p = 0; p < kPlayers; ++p)
        if (replay_players_[p]) replay_players_[p] = false, SetPresent(p, false, "the replay ended");
    replay_start_ms_ = 0;
}

void Net::RunReplay() {
    g_my_player = replay_->recorder;
    {
        std::lock_guard<std::mutex> l(g_status_mutex);
        g_status.my_player = g_my_player;
    }
    LOG("[replay] this game plays player %u (%s) with no link; the recording's players are ghosts",
        replay_->recorder, host() ? "the host" : "a guest");
    if (!host()) {  // as a guest's first connection (OnConnected)
        if (g_guest_saves && (!g_shared_floor || floor::GuestSavesSafe())) saves::BackupThenSave();
        else saves::BlockUntilExit();
    }
    while (!g_stop.load()) {
        const std::uint64_t now = GetTickCount64();
        TickReplay(now);
        g_connected = replay_start_ms_ != 0;
        LogPulses(now);
        if (now - last_status_ms_ >= 1000) {
            last_status_ms_ = now;
            SetLinkStatus(g_connected ? net::State::connected : net::State::connecting,
                          g_connected ? "replay " + g_replay_name : "replay: waiting for your character", 0);
            std::lock_guard<std::mutex> l(g_status_mutex);
            g_status.partners = 0;
            for (int p = 0; p < kPlayers; ++p) {
                g_status.partners += present_[p] ? 1 : 0;
                Status::Player& pl = g_status.list[p];
                pl = Status::Player{};
                pl.you = p == g_my_player.load();
                pl.present = pl.you || present_[p];
                pl.has_char = !pl.you && present_[p] && (recv_[p].pose_flags & net::Pose::kHasEntity) != 0;
            }
        }
        Sleep(5);
    }
    g_connected = false;
    for (int p = 0; p < kPlayers; ++p) SetPresent(p, false, "the session stopped");
    LOG("[session] stopped");
}

void Run(net::LinkConfig lc) {
    static Net* s_running = nullptr;  // one at a time (Start / Stop): kept off the thread's small stack
    delete s_running;
    s_running = new Net(std::move(lc));
    s_running->Run();
}

}  // namespace

void TakeTraffic(Traffic* out) {
    for (int p = 0; p < kPlayers; ++p)
        for (int t = 0; t < 32; ++t) {
            out->in[p][t] = g_traffic_in[p][t].exchange(0, std::memory_order_relaxed);
            out->relayed[p][t] = g_traffic_relayed[p][t].exchange(0, std::memory_order_relaxed);
        }
}

const char* BuildId() {
    if (!g_build[0]) {
        std::snprintf(g_build, sizeof(g_build), "%s+%s.%s", DS2COOP_VERSION, DS2COOP_GIT, DS2COOP_SOURCE_HASH);
    }
    return g_build;
}

std::atomic<bool> g_friendly_fire{false};
void SetFriendlyFire(bool on) {
    if (g_friendly_fire.exchange(on) != on) LOG("[session] friendly fire %s", on ? "ON: players' shots hurt each other" : "off");
}
bool FriendlyFire() { return g_friendly_fire.load(); }

bool Start(const Config& in, const std::wstring& mod_dir) {
    Config config = in;
    SetFriendlyFire(config.friendly_fire);
    g_replaying = false;
    g_replay.reset();
    g_record_path.clear();
    if (!config.replay_partner.empty()) {
        // A name without a folder is in ds2coop-logs.
        std::wstring path(config.replay_partner.begin(), config.replay_partner.end());
        if (path.find_first_of(L"\\/:") == std::wstring::npos) path = mod_dir + L"\\ds2coop-logs\\" + path;
        std::vector<std::uint8_t> bytes;
        if (FILE* f = _wfopen(path.c_str(), L"rb")) {
            std::uint8_t buf[65536];
            for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) bytes.insert(bytes.end(), buf, buf + n);
            std::fclose(f);
        }
        auto rec = std::make_shared<net::Recording>();
        if (bytes.empty()) {
            LOG("[replay] replay_partner: could not read %ls; no replay", path.c_str());
        } else if (!net::DecodeRecording(bytes, rec.get())) {
            LOG("[replay] replay_partner: %ls is not a recording; no replay", path.c_str());
        } else if (rec->protocol != net::kProtocolVersion) {
            LOG("[replay] replay_partner: %ls was recorded with protocol %u (this build: %u); no replay", path.c_str(),
                rec->protocol, net::kProtocolVersion);
        } else {
            LOG("[replay] replay_partner: %ls, recorded by player %u: %zu message(s)%s", path.c_str(), rec->recorder,
                rec->messages.size(), rec->cut_short ? " (the file was cut short: up to its last whole message)" : "");
            config.role = rec->recorder == 0 ? CoopRole::host : CoopRole::guest;
            g_replay_name = config.replay_partner;
            g_replay = std::move(rec);
            g_replaying = true;
        }
    } else if (config.record_partner && config.role != CoopRole::off) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t name[64];
        std::swprintf(name, std::size(name), L"\\partner-%04u-%02u-%02u-%02u-%02u-%02u.rec", t.wYear, t.wMonth, t.wDay,
                      t.wHour, t.wMinute, t.wSecond);
        g_record_path = mod_dir + L"\\ds2coop-logs" + name;
    }
    if (config.role == CoopRole::off) return false;
    std::lock_guard<std::mutex> control(g_control_mutex);
    if (g_thread) return false;
    if (config.role == CoopRole::guest && !saves::Installed()) {  // its own save would be written in the host's world
        LOG("[session] cannot join as guest: the save guard is not installed (see [save] above)");
        return false;
    }
    g_guest_saves = config.guest_saves;
    g_shared_floor = config.shared_floor;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        g_config_name = net::SanitizeName(config.player_name);
        if (!g_config_name.empty()) LOG("[session] your name for the others: \"%s\" (player_name)", g_config_name.c_str());
        else if (!config.player_name.empty()) LOG("[session] player_name has no usable characters: ignored");
    }
    // No player_name: everyone saw "Player 2" on that player's signs and cargo (2026-12-24, #69).
    if (net::SanitizeName(config.player_name).empty()) SetAutoName(LauncherName());
    net::LinkConfig lc;
    lc.role = config.role == CoopRole::host ? net::Role::host : net::Role::guest;
    lc.port = config.port;
    lc.host_address = config.host_address;
    lc.join_code = config.join_code;  // empty by default: no code, the players simply connect
    const bool on_steam = lc.role == net::Role::host ? config.steam : lc.host_address.find('@') != std::string::npos;
    if (on_steam) lc.steam = &steam::Line();
    lc.steam_code = config.steam_code;
    lc.max_guests = std::clamp(config.max_players, 2, net::kMaxPlayers) - 1;
    lc.build_id = std::string(BuildId()) + "/" + game::GameVersion();  // another game version is refused too
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);  // nothing from an earlier session
        g_local_new = g_have_local_gear = false;
        g_have_local_enemies = g_local_mules_new = g_local_holograms_new = g_local_rescue_new = g_local_truckguns_new = g_local_hooks_new = g_local_creatures_new = g_local_watchers_new = g_local_grabs_new = false;
        g_boss_out_ms = 0;
        for (BossIn& in : g_boss_in) in = {};
        g_have_local_cargo = false;
        g_have_local_backpack = false;
        g_have_local_dirt = false;
        g_have_local_worn = false;
        g_have_local_markers = false;
        for (Mailbox& m : g_mail) m = Mailbox{};
        for (int p = 0; p < kPlayers; ++p) g_have_local_ground[p] = false, g_partner_claims[p].clear();
        g_partner_ground_new = false;
        g_local_claims.clear();
        g_new_pickups.clear(), g_partner_pickups.clear();
        pickups::ClearHostSaved();
        g_new_orders.clear(), g_partner_orders.clear();
        g_new_steps.clear(), g_partner_steps = {};
        g_new_scores.clear(), g_partner_scores.clear();
        g_new_repairs.clear(), g_my_repairs.clear();
        g_new_likes.clear(), g_my_likes.clear(), g_have_local_likes = false;
        g_have_local_music = false;
        g_stock_out.clear(), g_stock_in = {};
        g_wheel_out.clear(), g_wheel_in = {};
        g_local_rises.fill(0);
    }
    g_floor_guests = 0;
    g_floor_partner = false;
    g_my_player = lc.role == net::Role::host ? 0 : -1;
    {
        std::lock_guard<std::mutex> l(g_status_mutex);
        g_status = Status{};
        g_status.role = config.role;
        g_status.port = lc.port;
        g_status.host_address = lc.role != net::Role::guest ? "" : on_steam ? "a host over Steam" : lc.host_address;
        g_status.join_code = lc.join_code;
        g_status.my_player = g_my_player;
    }
    g_stop = false;
    g_thread = new std::thread(Run, lc);
    g_active = true;
    return true;
}

void PublishLocalPose(const net::Pose& pose, const game::AnimVars* anim, const net::PulseSet* rises) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_pose = pose;
    g_local_new = true;
    if (rises && g_connected.load())  // nobody to send them to: not gathered (a burst of stale pulses at connect)
        for (std::size_t w = 0; w < net::kPulseWords; ++w) g_local_rises[w] |= (*rises)[w];
    if (anim) {
        g_local_anim.values = anim->values;
        g_local_anim.types = anim->types;
        g_local_anim.hash = anim->hash;
    } else {
        g_local_anim.values.clear();
    }
}

bool TakePartnerPose(int player, net::Pose* out, net::AnimBlock* anim) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.pose_new) return false;
    *out = m.pose;
    m.pose_new = false;
    anim->count = m.anim.count;
    anim->hash = m.anim.hash;
    anim->entries.swap(m.anim.entries);
    m.anim.entries.clear();
    return true;
}

void PublishLocalGear(const net::Gear& gear) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_gear = gear;
    g_have_local_gear = true;
}

bool TakePartnerGear(int player, net::Gear* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.gear_new) return false;
    *out = m.gear;
    m.gear_new = false;
    return true;
}

void PublishLocalEnemies(const net::Enemies& enemies) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_enemies = enemies;
    g_have_local_enemies = true;
}

void PublishMules(std::vector<net::MulePos> mules) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_mules = std::move(mules);
    g_local_mules_new = true;
}

bool TakeMules(int player, net::Mules* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.mules_new, false)) return false;
    *out = m.mules;
    return true;
}

void PublishWatchers(net::Watchers watchers) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_watchers = std::move(watchers);
    g_local_watchers_new = true;
}

bool TakeWatchers(int player, net::Watchers* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.watchers_new, false)) return false;
    *out = m.watchers;
    return true;
}

void PublishGrabs(net::Grabs grabs) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_grabs = std::move(grabs);
    g_local_grabs_new = true;
}

bool TakeGrabs(int player, net::Grabs* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.grabs_new, false)) return false;
    *out = m.grabs;
    return true;
}

void PublishHolograms(net::Holograms holograms) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_holograms = std::move(holograms);
    g_local_holograms_new = true;
}

void PublishRescue(const net::Rescue& rescue) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_rescue = rescue;
    g_local_rescue_new = true;
}

bool TakeRescue(int player, net::Rescue* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.rescue_new, false)) return false;
    *out = m.rescue;
    return true;
}

void PublishCreatures(net::Creatures creatures) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_creatures = std::move(creatures);
    g_local_creatures_new = true;
}

bool TakeCreatures(int player, net::Creatures* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.creatures_new, false)) return false;
    *out = m.creatures;
    return true;
}

void PublishTruckGuns(net::TruckGuns truckguns) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_truckguns = std::move(truckguns);
    g_local_truckguns_new = true;
}

bool TakeTruckGuns(int player, net::TruckGuns* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.truckguns_new, false)) return false;
    *out = m.truckguns;
    return true;
}

void PublishHooks(net::Hooks hooks) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_hooks = std::move(hooks);
    g_local_hooks_new = true;
}

bool TakeHooks(int player, net::Hooks* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.hooks_new, false)) return false;
    *out = m.hooks;
    return true;
}

bool TakeHolograms(int player, net::Holograms* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!std::exchange(m.holograms_new, false)) return false;
    *out = m.holograms;
    return true;
}

bool TakePartnerEnemies(int player, net::Enemies* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.enemies_new) return false;
    *out = std::move(m.enemies);
    m.enemies = net::Enemies{};
    m.enemies_new = false;
    return true;
}

void PublishLocalCargo(const net::Cargo& cargo) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_cargo = cargo;
    g_have_local_cargo = true;
}

bool TakePartnerCargo(int player, net::Cargo* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.cargo_new) return false;
    *out = std::move(m.cargo);
    m.cargo_new = false;
    return true;
}

void PublishLocalBackpack(const net::Backpack& look) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_backpack = look;
    g_have_local_backpack = true;
}

bool TakePartnerBackpack(int player, net::Backpack* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.backpack_new) return false;
    *out = std::move(m.backpack);
    m.backpack_new = false;
    return true;
}

void PublishLocalDirt(const net::Dirt& dirt) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_dirt = dirt;
    g_have_local_dirt = true;
}

bool TakePartnerDirt(int player, net::Dirt* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.dirt_new) return false;
    *out = m.dirt;
    m.dirt_new = false;
    return true;
}

void PublishLocalMarkers(const net::Markers& markers) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_markers = markers;
    g_have_local_markers = true;
}

bool TakePartnerMarkers(int player, net::Markers* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.markers_new) return false;
    *out = m.markers;
    m.markers_new = false;
    return true;
}

void PublishLocalOrderCargo(const net::OrderCargo& cargo) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_order_cargo = cargo;
    g_have_local_order_cargo = true;
}

bool TakePartnerOrderCargo(int player, net::OrderCargo* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.order_cargo_new) return false;
    *out = m.order_cargo;
    m.order_cargo_new = false;
    return true;
}

void PublishLocalWorn(const net::Worn& worn, const net::MeshSet& meshes) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_worn = worn;
    g_local_meshes = meshes;
    g_have_local_worn = true;
}

bool TakePartnerMeshes(int player, net::MeshSet* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard lock(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.meshes_new) return false;
    *out = std::move(m.meshes);
    m.meshes_new = false;
    return true;
}

bool TakePartnerWorn(int player, net::Worn* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    if (!m.worn_new) return false;
    *out = m.worn;
    m.worn_new = false;
    return true;
}

void QueuePickup(const net::Pickup& p) {
    const std::uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_pose_mutex);
    std::erase_if(g_recent_pickups, [&](const RecentPickup& r) { return now - r.ms >= 600000; });
    if (g_recent_pickups.size() >= 256) g_recent_pickups.erase(g_recent_pickups.begin());
    g_recent_pickups.push_back({p, now});
    if (g_connected.load() && g_new_pickups.size() < 256) g_new_pickups.push_back(p);
}

void NotePulseCapture(unsigned tick_rises, unsigned flush_pulses) {
    if (tick_rises) g_tick_rises.fetch_add(tick_rises, std::memory_order_relaxed);
    if (flush_pulses) g_flush_pulses.fetch_add(flush_pulses, std::memory_order_relaxed);
}

void TakePartnerPulses(int player, std::vector<PartnerPulse>* out) {
    if (player < 0 || player >= kPlayers) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    Mailbox& m = g_mail[player];
    out->insert(out->end(), m.pulses.begin(), m.pulses.end());
    m.pulses.clear();
}

void TakePartnerPickups(std::vector<net::Pickup>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_pickups.begin(), g_partner_pickups.end());
    g_partner_pickups.clear();
}

void QueueOrderNotice(const net::OrderNotice& n) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_connected.load() && g_new_orders.size() < 64) g_new_orders.push_back(n), g_new_orders.back().world = World();
}

void QueueSceneSteps(const net::SceneSteps& s) {
    auto parts = net::EncodeSceneSteps(s);
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_connected.load()) g_new_steps = std::move(parts);
}

bool TakeSceneSteps(int player, std::uint64_t handle, net::SceneSteps* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    return player >= 0 && player < kPlayers && g_partner_steps[player].Take(handle, out);
}

void QueueScore(const net::Score& s) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_connected.load() && g_new_scores.size() < 64) g_new_scores.push_back(s), g_new_scores.back().world = World();
}

void TakePartnerScores(std::vector<PartnerScore>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_scores.begin(), g_partner_scores.end());
    g_partner_scores.clear();
}

void QueueShot(const net::Shot& s) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_shot_id) g_shot_id = static_cast<std::uint16_t>(GetTickCount64() * 40503u ^ GetCurrentProcessId()) | 1;
    if (g_shots_out.size() >= 64) g_shots_out.erase(g_shots_out.begin());  // a burst: the oldest go
    net::Shot x = s;
    x.id = g_shot_id++;
    g_shots_out.push_back({x, net::kShotSends});
}

void TakePartnerShots(std::vector<PartnerShot>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_shots.begin(), g_partner_shots.end());
    g_partner_shots.clear();
}

void QueueHit(const net::Hit& h) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_hit_id) g_hit_id = static_cast<std::uint16_t>(GetTickCount64() * 40503u ^ GetCurrentProcessId()) | 1;
    if (g_hits_out.size() >= 16) return;  // more than can be seen
    g_hits_out.push_back({h, net::kHitSends});
    g_hits_out.back().hit.id = g_hit_id++;
}

void TakePartnerHits(std::vector<PartnerHit>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_hits.begin(), g_partner_hits.end());
    g_partner_hits.clear();
}

void QueueLine(const net::Line& line) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_line_id) g_line_id = static_cast<std::uint16_t>(GetTickCount64() * 40503u ^ GetCurrentProcessId()) | 1;
    if (g_lines_out.size() >= 4) return;  // one voice says one thing at a time
    g_lines_out.push_back({line, net::kLineSends});
    g_lines_out.back().line.id = g_line_id++;
}

void TakePartnerLines(std::vector<PartnerLine>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_lines.begin(), g_partner_lines.end());
    g_partner_lines.clear();
}

void QueueThrow(const net::Throw& t) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_throw_id) g_throw_id = static_cast<std::uint16_t>(GetTickCount64() * 2654435761u ^ GetCurrentProcessId()) | 1;
    if (g_throws_out.size() >= 64) g_throws_out.erase(g_throws_out.begin());
    net::Throw x = t;
    x.id = g_throw_id++;
    g_throws_out.push_back({x, net::kThrowSends});
}

void TakePartnerThrows(std::vector<PartnerThrow>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_throws.begin(), g_partner_throws.end());
    g_partner_throws.clear();
}

void QueueSpecial(const net::Special& s, unsigned sends) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_special_id) g_special_id = static_cast<std::uint16_t>(GetTickCount64() * 2654435761u ^ GetCurrentProcessId()) | 1;
    if (g_specials_out.size() >= 64) g_specials_out.erase(g_specials_out.begin());
    net::Special x = s;
    x.id = g_special_id++;
    g_specials_out.push_back({x, sends});
}

void TakePartnerSpecials(std::vector<PartnerSpecial>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_specials.begin(), g_partner_specials.end());
    g_partner_specials.clear();
}

void QueueEvent(const net::WorldEvent& e, unsigned sends) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_event_id) g_event_id = static_cast<std::uint16_t>(GetTickCount64() * 2246822519u ^ GetCurrentProcessId()) | 1;
    if (g_events_out.size() >= 64) g_events_out.erase(g_events_out.begin());
    net::WorldEvent x = e;
    x.id = g_event_id++;
    g_events_out.push_back({x, sends ? sends : 1u});
}

void TakePartnerEvents(std::vector<PartnerEvent>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_events.begin(), g_partner_events.end());
    g_partner_events.clear();
}

void SendList(int player, std::vector<std::vector<std::uint8_t>> msgs) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    for (auto& m : msgs)
        if (g_list_out.size() < 256) g_list_out.push_back({player, std::move(m)});
}

std::vector<ListMessage> TakeList() {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    return std::exchange(g_list_in, {});
}

void SendPostsTo(int slot, std::vector<std::vector<std::uint8_t>> msgs) {
    if (slot < 1 || slot >= kPlayers || !g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_posts_out[slot].size() < 128)
        for (auto& m : msgs) g_posts_out[slot].push_back(std::move(m));
}

void TakeHostPosts(std::vector<net::Post>* posts, std::vector<net::PostKey>* keys, bool* keys_new) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    for (net::Post& p : g_posts_in) posts->push_back(std::move(p));
    g_posts_in.clear();
    *keys_new = g_post_keys_new;
    if (g_post_keys_new) *keys = g_post_keys_in, g_post_keys_new = false;
}

void QueuePostOp(const net::PostOp& op) {
    if (!g_connected.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_post_op_id) g_post_op_id = static_cast<std::uint16_t>(GetTickCount64() * 2654435761u ^ GetCurrentProcessId()) | 1;
    if (g_post_ops_out.size() >= 64) g_post_ops_out.erase(g_post_ops_out.begin());
    net::PostOp x = op;
    x.id = g_post_op_id++;
    g_post_ops_out.push_back({x, net::kPostOpSends});
}

void TakePostOps(int slot, std::vector<net::PostOp>* out) {
    if (slot < 0 || slot >= kPlayers) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_post_ops_in[slot].begin(), g_post_ops_in[slot].end());
    g_post_ops_in[slot].clear();
}

void SetHostWeather(std::vector<std::vector<std::uint8_t>> msgs) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_weather_out = std::move(msgs);
}

bool HostWeather(std::array<HostWeatherRegion, net::kWeatherRegions>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_have_weather_in) return false;
    *out = g_weather_in;
    return true;
}

void SetHostQpid(std::vector<std::vector<std::uint8_t>> msgs) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_qpid_out = std::move(msgs);
}

void QueueTables(std::vector<std::vector<std::uint8_t>> msgs) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_tables_out = std::move(msgs);
}

void TakeTables(std::vector<std::vector<std::uint8_t>>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->swap(g_tables_in);
    g_tables_in.clear();
}

void QueueFlight(std::vector<std::uint8_t> msg) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_flights_out.size() < 64) g_flights_out.push_back(std::move(msg));
}

void TakeFlights(std::vector<net::Flight>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->swap(g_flights_in);
    g_flights_in.clear();
}

void SendStock(int player, std::vector<std::uint8_t> msg) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_stock_out.size() < 64) g_stock_out.push_back({player, std::move(msg)});
}

StockMail TakeStock() {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    return std::exchange(g_stock_in, {});
}

void SendWheel(int player, std::vector<std::uint8_t> msg) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_wheel_out.size() < 64) g_wheel_out.push_back({player, std::move(msg)});
}

WheelMail TakeWheels() {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    return std::exchange(g_wheel_in, {});
}

void SetHostPicks(std::vector<net::Pick> picks) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_picks_out = std::move(picks);
}

bool TakeHostPicks(std::vector<net::Pick>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!std::exchange(g_picks_in_new, false)) return false;
    *out = std::move(g_picks_in);
    return true;
}

void PublishBoss(const net::Boss& b) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_boss_out = b, g_boss_out_ms = GetTickCount64();
}

bool TakeHostBoss(net::Boss* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!std::exchange(g_boss_in[0].fresh, false)) return false;
    *out = g_boss_in[0].b;
    return true;
}

std::vector<net::Boss> TakeGuestBosses() {
    std::vector<net::Boss> out;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    for (int p = 1; p < kMaxPlayers; ++p)
        if (std::exchange(g_boss_in[p].fresh, false)) out.push_back(g_boss_in[p].b);
    return out;
}

void TakeHostQpid(std::vector<net::QpidArea>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_qpid_in.begin(), g_qpid_in.end());
    g_qpid_in.clear();
}

void QueueRepair(const net::Repair& r) {
    if (r.pieces.empty() || r.target > 3 || static_cast<int>(r.target) == g_my_player.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_connected.load() && g_new_repairs.size() < 64) g_new_repairs.push_back(r);
}

void TakeRepairs(std::vector<net::Repair>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_my_repairs.begin(), g_my_repairs.end());
    g_my_repairs.clear();
}

void PublishLikes(const net::Likes& likes) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_likes = likes, g_have_local_likes = true;
}

bool ReadLikes(int player, net::Likes* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_mail[player].have_likes) *out = g_mail[player].likes;
    return g_mail[player].have_likes;
}

void PublishMusic(const net::Music& music) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_music = music, g_have_local_music = true;
}

bool ReadMusic(int player, net::Music* out) {
    if (player < 0 || player >= kPlayers) return false;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    const auto& m = g_mail[player];
    if (!m.have_music || !jukebox::Fresh(GetTickCount64(),m.music_received_ms)) return false;
    *out = m.music;
    return true;
}

void QueueLike(int target) {
    if (target < 0 || target >= kPlayers || target == g_my_player.load()) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (g_connected.load() && g_new_likes.size() < 64) g_new_likes.push_back(static_cast<std::uint8_t>(target));
}

void TakeLikes(std::vector<PartnerLike>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_my_likes.begin(), g_my_likes.end());
    g_my_likes.clear();
}

void TakePartnerOrders(std::vector<PartnerOrder>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_orders.begin(), g_partner_orders.end());
    g_partner_orders.clear();
}

std::uint32_t FloorConnection() { return g_floor_conn.load(); }
bool FloorPartnerConnected() { return g_connected.load() && g_floor_partner.load(); }
unsigned FloorGuests() { return g_my_player.load() == 0 ? g_floor_guests.load() : 0u; }
std::uint32_t FloorGuestConnection(int slot) {
    return slot >= 1 && slot < kPlayers ? g_floor_guest_conn[slot].load() : 0u;
}
bool SharedFloor() { return g_shared_floor.load(); }

void PublishGround(int slot, const net::Ground& ground) {
    if (slot < 1 || slot >= kPlayers) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_local_ground[slot] = ground;
    g_have_local_ground[slot] = true;
}

bool TakeGround(net::Ground* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_partner_ground_new) return false;
    *out = std::move(g_partner_ground);
    g_partner_ground_new = false;
    return true;
}

void PublishFloorClaims(const std::vector<net::FloorClaim>& claims) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    auto same = [](const net::FloorClaim& a, const net::FloorClaim& b) { return a.req == b.req && a.op == b.op; };
    if (claims.size() != g_local_claims.size() ||
        !std::equal(claims.begin(), claims.end(), g_local_claims.begin(), same))
        g_local_claims_changed = true;
    g_local_claims = claims;
}

void TakeFloorClaims(int slot, std::vector<net::FloorClaim>* out) {
    if (slot < 1 || slot >= kPlayers) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    out->insert(out->end(), g_partner_claims[slot].begin(), g_partner_claims[slot].end());
    g_partner_claims[slot].clear();
}

void PublishParty(const net::Party& p) {
    std::lock_guard lock(g_pose_mutex);
    g_local_party = p;
    g_party_updated = GetTickCount64();
}
PartyPeer ReadParty(int player) {
    std::lock_guard lock(g_pose_mutex);
    return player >= 0 && player < kPlayers ? g_mail[player].peer : PartyPeer{};
}
bool Replaying() { return g_replaying.load(); }
bool Active() { return g_active.load(); }

Status GetStatus() {
    std::lock_guard<std::mutex> l(g_status_mutex);
    return g_status;
}

bool PartnerConnected() { return g_connected.load(); }
int MyPlayer() { return g_my_player.load(); }

std::uint32_t World() {
    const int me = g_my_player.load();
    if (me <= 0) return me == 0 ? g_own_world.load() : 0;
    const std::uint32_t visited = g_visited.load();
    return visited ? visited : g_host_world.load();
}
std::uint32_t HostWorld() { return g_my_player.load() > 0 ? g_host_world.load() : 0; }
void SetVisited(std::uint32_t world) { g_visited = world; }

void AskWorld(bool on) {
    if (on) g_bulk_percent = 0;
    g_bulk_ask = on;
}
int WorldPercent() { return g_bulk_percent.load(); }
bool TakeWorld(std::vector<std::uint8_t>* out) {
    std::lock_guard<std::mutex> l(g_pose_mutex);
    if (!g_bulk_in) return false;
    *out = std::move(*std::exchange(g_bulk_in, std::nullopt));
    return true;
}
unsigned TakeWorldAsks() { return g_bulk_asks.exchange(0); }
void SendWorld(int player, std::shared_ptr<const std::vector<std::uint8_t>> block) {
    if (player < 1 || player >= kPlayers) return;
    std::lock_guard<std::mutex> l(g_pose_mutex);
    g_bulk_out[player] = std::move(block);
}

void NewWorld(const char* why) {
    const std::uint32_t n = NewNumber();
    g_own_world = n, g_world_new = true;
    LOG("[session] this game's world is %08X from here: %s", n, why);
}

void SetHostHour(float hour) {
    if (g_my_player.load() != 0) return;  // only the host's clock goes out
    const bool ok = hour >= 0.0f && hour < 24.0f;
    g_host_hour = ok ? static_cast<std::uint16_t>(std::min(2399.0f, hour * 100.0f)) : net::kRosterNoHour;
}

bool HostHour(float* hour) {
    if (g_my_player.load() <= 0) return false;
    const std::uint16_t h = g_host_hour.load();
    if (h == net::kRosterNoHour) return false;
    *hour = h / 100.0f;
    return true;
}

std::string PlayerName(int player) {
    if (player < 0 || player >= kPlayers) return {};
    std::lock_guard<std::mutex> l(g_pose_mutex);
    return player == g_my_player.load() ? MyName() : g_names[player];
}

std::string DisplayName(int player) {
    const std::string name = PlayerName(player);
    return name.empty() ? net::DefaultName(player) : name;
}

void SetAutoName(const std::string& name) {
    const std::string clean = net::SanitizeName(name);
    bool changed = false;
    {
        std::lock_guard<std::mutex> l(g_pose_mutex);
        changed = clean != g_auto_name;
        g_auto_name = clean;
    }
    if (changed) LOG("[session] your name for the others: \"%s\" (from the launcher)", clean.c_str());
}
bool PlayerConnected(int player) { return player >= 0 && player < kPlayers && g_present[player].load(); }

void Stop() {
    std::lock_guard<std::mutex> control(g_control_mutex);
    if (!g_thread) return;
    g_stop = true;
    g_thread->join();
    delete g_thread;
    g_thread = nullptr;
    g_active = false;
    g_connected = false;
    for (int p = 0; p < kPlayers; ++p) g_present[p] = false;
    std::lock_guard<std::mutex> l(g_status_mutex);
    g_status = Status{};
}

}  // namespace ds2coop::session
