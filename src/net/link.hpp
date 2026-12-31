#pragma once
// The co-op link over plain UDP (LAN, VPN such as Tailscale / ZeroTier, or a forwarded port): a star. The host talks to
// up to kMaxGuests guests, each in a slot 1..3 of its own; a guest talks only to the host, which relays the other
// guests' messages to it (docs/three-player.md, "Network"). No new ports or NAT work for the guests.
//
// Wire format (docs/link-protocol.md, version 8):
//   every packet   "D2" magic, protocol version, type                                   (4 bytes)
//   HELLO    g->h  header, guest nonce[16], build id[32], HMAC(psk, header|nonce|build)
//   WELCOME  h->g  header, guest nonce[16], host nonce[16], slot, build id[32], HMAC(psk, ...)
//   DATA     both  header, counter u64 LE, AES-256-GCM(kind | body), tag[16]  (aad = header|counter)
//   FULL     h->g  header, guest nonce[16], max guests, HMAC(psk, ...): every guest slot is taken
//   VERSION  h->g  header (with the HOST's version), the guest's version: the guest runs another protocol version
// DATA kinds: 0 ping, 1 pong, 2 app (the sender's own message), 3 bye, 4 relayed (host->guest only: origin byte, then
// another player's message; the host sets the origin from the link it came in on, never from its bytes).
// psk = HMAC("ds2coop/psk/v1", join code); with no code (the default) the code is empty, so anyone who can reach the
// host's port can join. Session keys come from the psk and both nonces, one key per direction and per guest, so a new
// session never reuses a nonce. A wrong code gets no answer at all.
// A guest with no host address looks for the host: it broadcasts its HELLO on every IPv4 network of this PC, and
// takes the first host that answers.
//
// Single-threaded: call everything from one thread (Tick drives the socket; it never blocks).
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "net/crypto.hpp"

namespace ds2coop::net {

enum class Role { host, guest };
enum class State { idle, listening, connecting, connected, failed };

inline constexpr std::uint8_t kProtocolVersion = 98;  // 98: a truck's wheels as drawn and its lift; the lines of a player's voice (message 58); what their blows strike (message 54, flag 0x80). 97: a takedown is told as it begins (message 14, types 5 to 7). 96: a vehicle shown for another player is told by its name. 95: a vehicle's news has its name. 94: main's 93 with the boss test. 93: bounded delivery line values.
  // 92: scope order cargo to the host world. 91: 90 with the boss test.
  // 90: a vehicle's number and kind for the driver of new trucks, bikes and stand-ins (type 55), who holds a rope; 89 is 88 with the boss test. 88: a sticky gun's hook and line (type 56), the materials of boxes players built (type 50, kind 4); 87 is 86 with the boss test. 86: who sits at a truck's wheel (type 55), a bike's cargo (an entry's flag 8 beside 0x80, a load claim's terminal 1), a pose's area for a fight or place of one's own (0xFFFD); 85 is 84 with the boss test. 84: the materials kept in stations (type 50), a partner gets a knocked-out player up (type 51), the bola, the maser and a MULE's state (type 52), a truck's own guns (type 53), hits on a player (type 54), light dirt (type 6: a level is a root now); 83 is 82 with the boss test. 82: hot springs and sandstorms (event kind 13), mines (kind 6 carries more), chiral creatures (kind 15, type 49), Watchers (type 48), mechs in type 30, floods, fires and slides as the host has them (kind 9, flags 0xD1 to 0xD3); 81 is 80 with the boss test. 80: fast travel and wild animals (event kinds 10, 11), avalanches, floods and wildfires (kind 9, flag 0xD0), the holograms of thrown devices (type 45), the oxygen mask's shield (gear byte 49, bit 2); 79 is 78 with the boss test. 78: cargo on a truck's bed (floor claim 9, load; an entry's flag 0x80 without 0x02); 77 is 76 with the boss test. 76: a box's Private locker is a post of its own (key node + 0x100), and the backpack message says where a backpack stands that was taken off (byte 21 and 60 bytes); 75 is 74 with the boss test. 74: a truck event's byte 22 also says whether it boosts; 73 is 72 with the boss test. 72: a truck event's byte 12 also carries its stance and how far the cabin is raised, and a truck its driver left is told again when it changed; 71 is 70 with the boss test. 70: a pose says where on a vehicle its player sits; 69 is 68 with the boss test. 68: an anchor's rope carries where it ends and the rest a save keeps (structure events with flag 2: bit 1 of guid[3], two more points); 67 is 66 with the boss test. 66: the corpus' entries and worn roads and rails (type 43, event kind 9), the host's cargo on its way (type 44); 65 is the boss test's. 64: the number of the world a player is in (roster, type 12, type 35), a delivery's connection points (type 35), the host's world for a visit (type 42), its orders and facilities (type 43). 63: a player's grenades and rockets (type 41). 62: the areas a hand-in connected and what its finish set (type 33); the ranks of the grading page's lines (type 35). 61: the map (continent) a structure stands on. 60: the map (continent) a player is on, in the pose. 59: a player's music, for Listen together (type 40). 58: the BT boss area a player is in (type 14, a camp entry of kind 3); a BT's own name in its defeat. 57: where a lost parcel goes (floor entries). 56: the case a gun is drawn out of (event kind 7). 55: chiral bridges and transponders are shared structures; what of Sam's stays on a worn character. 54: a sign's likes, and a new drop's order link. 53: a building's likes (its flag 3 event) and those a guest's game added (flag 3, guid[8] = 1). 52: which hat or glasses a worn part is, and its colours (type 16, flag 64). 51: lost cargo is its carrier's extra (type 35 names the carrier). 50: the host's order pieces that were picked up (type 39); Post Boxes, safehouses and catapults players built (structure kinds 3, 2, 5); a post key's node is 1 for a built box; stations' shared lockers (carrier 8). 49: what is paid into the game's own postboxes and safehouses (event kind 6, in the host's list). 48: the likes received on the board (type 37 is longer). 47: likes, the board (type 37) and one for a player (type 38). 46: a finished order's score (type 35). 45: the host's boss fight (type 34, log only on the guests). 44: what a hand-in's cutscene goes on to (type 33); an anchor's rope points carry a 12-bit joint, 4 points an event. 43: a player's picked suit colour (gear byte 41). 42: a hand-in's cutscene is told to the others (type 12, what 6). 41: the host's network areas (type 32). 40: a guest at a terminal asks the host to hand in the host's cargo it carries (floor claim 8, result 3). 39: a story order's finish is asked, answered and given (type 12, what 3 to 5). 38: structures and signs go as the host's list (type 31), confirmed and repaired. 37: the flashlight's direction (gear scan_yaw and byte 47) while it is on. 36: the Odradek flashlight in the gear's shown bits (31), placed signs (event kind 5). 35: the name of who dropped a piece on ground entries. 34: materials put into structures. 33: the character a player wears. 32: a structure carries its owner's name and its wear. 31: a vehicle event carries its sender's clock, 30 a second; MULE positions 10 a second. 30: "in the private room" in the gear's shown bits (23). 29: party status and skip votes (type 29), a post piece's order link, cargo MULEs took from a guest (post ops made and stow), MULE positions (type 30). 28: a ladder's resting state and an anchor's rope points. 27: world events carry a structure's own fields and removals. 26: a host refuses a guest of another build (OTHER BUILD, packet 6); no log transfer (types 25, 26 gone). 25: the host's saved pick-ups (type 27, #85). 24: the Strand parts in the gear's shown bits (19..22). 23: a guest's earlier logs to the host (types 25, 26). 22: enemy event age. 21: MULE storage claim. 20: post withdrawals require host grants. 19: a carried piece can be marked as the host's (kCargoHostPiece); 18: a GONE claim carries the hand-in's terminal; 17: floor pieces carry their order link; 16: shared order cargo (type 24); 15: map markers (type 23), the floor wear claim; 14: world events (type 22); 13: shots carry the bullet record's data; 12: the floor sends each piece's saved state; 11: worn parts (type 16), the weapon id in the gear
inline constexpr std::uint16_t kDefaultPort = 47823;
inline constexpr std::size_t kMaxPayload = 1100;  // app bytes per packet (fits a 1280-byte path MTU)
// A relayed message carries one more byte (its origin) in the same packet: every message that can be relayed must
// fit in kMaxRelayed (the pose + anim budget is cut by it).
inline constexpr std::size_t kRelayOverhead = 1;
inline constexpr std::size_t kMaxRelayed = kMaxPayload - kRelayOverhead;
inline constexpr int kMaxGuests = 3;    // guest slots 1..3 (4 players); LinkConfig::max_guests may lower it
inline constexpr std::size_t kBuildIdSize = 32;

// The other way for the link's datagrams, beside the UDP socket: Steam (mod/steam.cpp; the tests have one without Steam). Peers are
// Steam accounts. Called from the link's thread.
class SteamLine {
public:
    virtual ~SteamLine() = default;
    virtual void Open(bool strangers) = 0;  // whether accounts we have not written to may write to us (a host)
    virtual void Send(std::uint64_t to, const std::uint8_t* data, std::size_t size) = 0;
    virtual std::size_t Receive(std::uint64_t* from, std::uint8_t* data, std::size_t room) = 0;  // one datagram's size, 0 = none
};
std::string SteamName(std::uint64_t id);  // for logs and the menu: "Steam ...1234"

struct LinkConfig {
    Role role = Role::host;
    std::uint16_t port = kDefaultPort;  // host: the port to listen on (0 = any free port); guest: the host's port
    std::string host_address;           // guest only: IPv4 address or host name of the host; empty: find it on the LAN;
                                        // or its Steam address (join_code::SteamAddress), which needs `steam`
    std::string join_code;              // as typed; normalized inside; empty: no code (anyone who reaches the port)
    bool loopback_only = false;         // host: listen on 127.0.0.1 only (tests)
    int max_guests = 2;                 // host: guests at once (1..kMaxGuests); one more gets FULL
    SteamLine* steam = nullptr;         // host: guests may join over Steam too, with steam_code. Must outlive the link
    std::string steam_code;             // host: a guest on Steam always needs it (join_code is for the port alone)
    std::string build_id;               // sent in HELLO / WELCOME and logged by the other side (at most 32 bytes)
};

struct LinkEvent {
    enum class Kind {
        connected,     // peer: the guest slot that connected (host) / 0 (guest); text: the other side's build id
        disconnected,  // peer; text: why
        data,          // peer: who sent the packet; origin: whose message it is (0 the host, 1..3 a guest)
        refused,       // a join that did not happen (full, another protocol version): text says why
    } kind;
    std::string reason;              // disconnected / refused: why; connected: the other side's build id
    std::vector<std::uint8_t> data;  // data: the payload
    int peer = 0;
    int origin = 0;
};

// Per guest (host) or for the host (guest): what went over the wire, for the bandwidth log.
struct PeerStats {
    std::uint64_t bytes_out = 0, bytes_in = 0, packets_out = 0, packets_in = 0;
};

class Link {
public:
    Link();
    ~Link();
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // Opens the socket. false and *error on a bad code, address or socket.
    bool Start(const LinkConfig& config, std::string* error);
    void Stop();  // sends BYE to everyone connected

    void Tick(std::uint64_t now_ms);

    // Unreliable, unordered datagrams (at most kMaxPayload bytes). false when nobody got it.
    // Send: a guest's to the host; the host's to every connected guest.
    bool Send(std::span<const std::uint8_t> payload);
    // Host: to one guest slot. Guest: peer 0 is the host.
    bool SendTo(int peer, std::span<const std::uint8_t> payload);
    // Host: another player's message (`origin` 0..3) to guest `peer`, in the relay envelope (at most kMaxRelayed).
    bool SendRelay(int peer, int origin, std::span<const std::uint8_t> payload);

    std::vector<LinkEvent> TakeEvents();
    // Host: listening, or connected while any guest is. Guest: connecting, connected or failed.
    State state() const { return state_; }
    std::uint16_t local_port() const { return local_port_; }
    // Guest: to the host. Host: the largest of the guests'.
    std::uint32_t rtt_ms() const;
    const std::string& fail_reason() const { return fail_reason_; }
    // Guest: the build id a host refused us with (OTHER BUILD), or "". The linktest uses it to join any build.
    const std::string& host_build() const { return host_build_; }
    // "a.b.c.d:port" of the host (guest) or of the first connected guest (host), or "" before one is known.
    std::string peer_address() const;
    // Per peer (host: slots 1..3; guest: 0 the host).
    bool peer_connected(int peer) const;
    std::uint32_t peer_rtt_ms(int peer) const;
    std::string peer_address(int peer) const;
    std::string peer_build(int peer) const;
    PeerStats peer_stats(int peer) const;
    int connected_count() const;
    std::uint64_t relay_dropped() const { return relay_dropped_; }  // host: relayed packets a guest sent
    // Guest: the slot the host gave this guest in its WELCOME (0 before). Host: 0.
    int my_slot() const { return my_slot_; }

private:
    struct Addr {
        std::uint32_t ip = 0;    // network order
        std::uint16_t port = 0;  // network order
        std::uint64_t steam = 0; // on Steam: the account; ip and port are 0
        bool operator==(const Addr&) const = default;
    };
    struct Peer {
        bool used = false;       // a handshake started (host) or the host is known (guest)
        bool connected = false;
        Addr addr;
        bool keys = false;
        std::uint8_t guest_nonce[16] = {};
        std::uint8_t host_nonce[16] = {};
        crypto::AeadKey send_key, recv_key;
        std::uint64_t send_counter = 0;
        crypto::ReplayWindow replay;
        std::uint64_t last_recv_ms = 0, last_ping_ms = 0;
        std::uint32_t rtt_ms = 0;
        std::string build;
        PeerStats stats;
    };

    void OnPacket(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now);
    void OnOtherVersion(const Addr& from, const std::uint8_t* p, std::size_t n);
    void OnHello(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now);
    void OnWelcome(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now);
    void OnFull(const Addr& from, const std::uint8_t* p, std::size_t n);
    void OnOtherBuild(const Addr& from, const std::uint8_t* p, std::size_t n);
    void OnData(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now);
    int PeerAt(const Addr& from) const;  // host: the slot with this address, or -1
    bool DeriveKeys(Peer& peer);
    void SendHello();
    void SendWelcome(int slot);
    void SendFull(const Addr& to, const std::uint8_t* guest_nonce);
    void SendOtherBuild(const Addr& to, const std::uint8_t* guest_nonce);
    bool SendKind(int peer, std::uint8_t kind, std::span<const std::uint8_t> body);
    void SendRaw(const Addr& to, const std::uint8_t* p, std::size_t n);
    void Connected(int peer, std::uint64_t now);
    void Disconnect(int peer, const std::string& reason);
    void Fail(const std::string& reason);
    void UpdateState();
    static std::string AddrText(const Addr& a);
    std::span<const std::uint8_t> Key(const Addr& a) const;  // the key from the code for that way in

    LinkConfig cfg_;
    State state_ = State::idle;
    std::uintptr_t sock_ = ~std::uintptr_t{0};
    std::uint16_t local_port_ = 0;
    std::uint8_t psk_[crypto::kHmacSize] = {};
    std::uint8_t steam_psk_[crypto::kHmacSize] = {};
    std::uint8_t build_[kBuildIdSize] = {};

    // peers_[0]: the host (guest side); peers_[1..max_guests]: the guests (host side)
    Peer peers_[kMaxGuests + 1];
    bool searching_ = false;  // guest: looking for the host by broadcast (peers_[0].addr is set by its answer)
    int my_slot_ = 0;
    std::uint64_t last_hello_ms_ = 0, start_ms_ = 0;
    std::uint64_t now_ms_ = 0;
    bool started_clock_ = false;
    std::string other_version_note_;  // guest: a host answered with another protocol version (for the give-up text)

    // host: recent guest nonces (a replayed HELLO never restarts a session) and the HELLO rate limit
    std::uint8_t seen_nonces_[16][16] = {};
    unsigned seen_next_ = 0;
    double hello_tokens_ = 20;
    std::uint64_t hello_refill_ms_ = 0;
    // host: the last refusal told to the log (one line per address every 10 s, not one per HELLO)
    Addr refused_addr_;
    std::uint64_t refused_ms_ = 0;
    std::uint64_t relay_dropped_ = 0;  // host: relayed packets a guest sent (never valid)

    std::string fail_reason_;
    std::string host_build_;
    std::vector<LinkEvent> events_;
};

}  // namespace ds2coop::net
