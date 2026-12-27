#include "net/link.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#include <algorithm>
#include <cstring>
#include <mutex>

#include "net/join_code.hpp"

namespace ds2coop::net {

namespace {

// 2: the cargo piece's flags byte (delivery glow); 3: the scan direction, no join code; 4: gun flags; 5: suit dirt;
// 6: shared floor cargo; 7: world pick-ups, anim pulses (type 10); 8: up to 3 guests (slots, roster, relay envelope,
// build id in HELLO / WELCOME, FULL and VERSION answers)
constexpr std::uint8_t kMagic0 = 'D', kMagic1 = '2', kVersion = kProtocolVersion;
// Packet types. HELLO (1) and VERSION (5) keep their numbers in every version: a host answers a HELLO of any
// version with VERSION, which any later guest can read.
constexpr std::uint8_t kHello = 1, kWelcome = 2, kData = 3, kFull = 4, kOtherVersion = 5, kOtherBuild = 6;
constexpr std::uint8_t kPing = 0, kPong = 1, kApp = 2, kBye = 3, kRelay = 4;

constexpr std::size_t kHeader = 4;
constexpr std::size_t kNonce = 16;
constexpr std::size_t kHelloSize = kHeader + kNonce + kBuildIdSize + crypto::kHmacSize;
constexpr std::size_t kWelcomeSize = kHeader + 2 * kNonce + 1 + kBuildIdSize + crypto::kHmacSize;
constexpr std::size_t kFullSize = kHeader + kNonce + 1 + crypto::kHmacSize;
constexpr std::size_t kOtherBuildSize = kHeader + kNonce + kBuildIdSize + crypto::kHmacSize;
constexpr std::size_t kOtherVersionSize = kHeader + 1;
constexpr std::size_t kDataOverhead = kHeader + 8 + crypto::kTagSize;

constexpr std::uint64_t kHelloEveryMs = 500;
constexpr std::uint64_t kConnectGiveUpMs = 15000;
constexpr std::uint64_t kPingEveryMs = 1000;
constexpr std::uint64_t kTimeoutMs = 10000;
constexpr std::uint64_t kReclaimMs = 7000;  // a same-IP slot silent this long is taken back by a new HELLO
constexpr std::uint64_t kReclaimPendingMs = 2000;  // the same for a slot whose handshake never finished
constexpr std::uint64_t kRefusedLogMs = 10000;
constexpr double kHelloBurst = 20, kHelloPerMs = 20.0 / 1000.0;

constexpr char kPskLabel[] = "ds2coop/psk/v1";

using crypto::Bytes;

Bytes B(const void* p, std::size_t n) { return Bytes(static_cast<const std::uint8_t*>(p), n); }
template <std::size_t N>
Bytes Str(const char (&s)[N]) { return B(s, N - 1); }

void PutU64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
std::uint64_t GetU64(const std::uint8_t* p) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
    return v;
}
void Header(std::uint8_t* p, std::uint8_t type) { p[0] = kMagic0, p[1] = kMagic1, p[2] = kVersion, p[3] = type; }
void NonceFor(std::uint64_t counter, std::uint8_t (&n)[crypto::kNonceSize]) {
    std::memset(n, 0, sizeof(n));
    PutU64(n + 4, counter);
}
// A build id field as text: up to the first zero, printable ASCII only (it comes from the other side).
std::string BuildText(const std::uint8_t* p) {
    std::string s;
    for (std::size_t i = 0; i < kBuildIdSize && p[i]; ++i) s += p[i] >= 32 && p[i] < 127 ? static_cast<char>(p[i]) : '?';
    return s;
}

bool WinsockUp() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, [] {
        WSADATA w;
        ok = WSAStartup(MAKEWORD(2, 2), &w) == 0;
    });
    return ok;
}

}  // namespace

Link::Link() = default;
Link::~Link() { Stop(); }

bool Link::Start(const LinkConfig& config, std::string* error) {
    Stop();
    auto fail = [&](const std::string& why) {
        if (error) *error = why;
        Stop();
        return false;
    };
    cfg_ = config;
    cfg_.max_guests = std::clamp(config.max_guests, 1, kMaxGuests);
    std::memset(build_, 0, sizeof(build_));
    std::memcpy(build_, config.build_id.data(), std::min(config.build_id.size(), kBuildIdSize));
    const std::string code = config.join_code.empty() ? std::string() : join_code::Normalize(config.join_code);
    if (!config.join_code.empty() && code.empty())
        return fail("the join code is not valid (20 letters and digits, like ABCDE-FGHJK-MNPQR-STVWX)");
    if (!crypto::Hmac(Str(kPskLabel), {B(code.data(), code.size())}, psk_)) return fail("could not derive the link key");
    join_code::SteamAddress on_steam;
    const bool over_steam = config.role == Role::guest && config.host_address.find('@') != std::string::npos;
    if (over_steam && !join_code::ParseSteam(config.host_address, &on_steam))
        return fail("the Steam code is not complete: ask the host to copy it again");
    if (over_steam && !config.steam) return fail("this game cannot join over Steam");
    if (config.role == Role::host && config.steam && (on_steam.code = join_code::Normalize(config.steam_code)).empty())
        return fail("the Steam code is not valid: empty steam_code in ds2coop.ini for a new one");
    if (!over_steam && config.role == Role::guest) cfg_.steam = nullptr;
    if (cfg_.steam && !crypto::Hmac(Str(kPskLabel), {B(on_steam.code.data(), on_steam.code.size())}, steam_psk_))
        return fail("could not derive the link key");
    if (!WinsockUp()) return fail("could not start Windows networking (WSAStartup)");

    Addr host_addr;
    searching_ = config.role == Role::guest && config.host_address.empty();
    if (config.role == Role::guest) {
        if (config.port == 0) return fail("no host port");
    }
    if (over_steam) {
        host_addr.steam = on_steam.host;
    } else if (config.role == Role::guest && !searching_) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(config.host_address.c_str(), nullptr, &hints, &res) != 0 || !res)
            return fail("could not find the host address '" + config.host_address + "' (IPv4 address or host name)");
        host_addr.ip = reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr;
        host_addr.port = htons(config.port);
        freeaddrinfo(res);
    }

    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return fail("could not open a UDP socket (error " + std::to_string(WSAGetLastError()) + ")");
    sock_ = static_cast<std::uintptr_t>(s);
    u_long nonblocking = 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
    // Windows reports an ICMP "port unreachable" as WSAECONNRESET on the next recvfrom: ignore those.
    BOOL report = FALSE;
    DWORD bytes = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &report, sizeof(report), nullptr, 0, &bytes, nullptr, nullptr);
    if (searching_) {
        BOOL on = TRUE;
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&on), sizeof(on));
    }

    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = config.role == Role::host ? htons(config.port) : 0;
    local.sin_addr.s_addr = config.role == Role::host && config.loopback_only ? htonl(INADDR_LOOPBACK) : htonl(INADDR_ANY);
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        const int e = WSAGetLastError();
        return fail(e == WSAEADDRINUSE ? "UDP port " + std::to_string(config.port) + " is already in use"
                                       : "could not open UDP port " + std::to_string(config.port) + " (error " + std::to_string(e) + ")");
    }
    sockaddr_in bound{};
    int len = sizeof(bound);
    getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len);
    local_port_ = ntohs(bound.sin_port);

    if (config.role == Role::guest) {
        Peer& h = peers_[0];
        h.addr = host_addr;
        h.used = !searching_;
        if (!crypto::Random(h.guest_nonce)) return fail("the system random number generator failed");
        state_ = State::connecting;
    } else {
        state_ = State::listening;
    }
    if (cfg_.steam) cfg_.steam->Open(config.role == Role::host);
    started_clock_ = false;
    last_hello_ms_ = 0;
    my_slot_ = 0;
    other_version_note_.clear();
    fail_reason_.clear();
    host_build_.clear();
    return true;
}

void Link::Stop() {
    for (int i = 0; i <= kMaxGuests; ++i)
        if (peers_[i].connected) {
            SendKind(i, kBye, {});
            SendKind(i, kBye, {});
        }
    if (sock_ != ~std::uintptr_t{0}) closesocket(static_cast<SOCKET>(sock_));
    if (cfg_.steam) cfg_.steam->Open(false);
    cfg_.steam = nullptr;
    sock_ = ~std::uintptr_t{0};
    for (Peer& p : peers_) p = Peer{};
    SecureZeroMemory(psk_, sizeof(psk_));
    SecureZeroMemory(steam_psk_, sizeof(steam_psk_));
    state_ = State::idle;
    local_port_ = 0;
    my_slot_ = 0;
}

void Link::Tick(std::uint64_t now) {
    if (state_ == State::idle || state_ == State::failed) return;
    now_ms_ = now;
    if (!started_clock_) {
        started_clock_ = true;
        start_ms_ = hello_refill_ms_ = now;
    }
    hello_tokens_ = std::min(kHelloBurst, hello_tokens_ + static_cast<double>(now - hello_refill_ms_) * kHelloPerMs);
    hello_refill_ms_ = now;

    std::uint8_t buf[1500];
    for (int i = 0; i < 256 && sock_ != ~std::uintptr_t{0}; ++i) {
        sockaddr_in from{};
        int flen = sizeof(from);
        const int n = recvfrom(static_cast<SOCKET>(sock_), reinterpret_cast<char*>(buf), sizeof(buf), 0,
                               reinterpret_cast<sockaddr*>(&from), &flen);
        if (n < 0) break;  // WSAEWOULDBLOCK: drained (other errors: try again next tick)
        if (flen != sizeof(from) || from.sin_family != AF_INET) continue;
        OnPacket(Addr{from.sin_addr.s_addr, from.sin_port, 0}, buf, static_cast<std::size_t>(n), now);
        if (state_ == State::idle || state_ == State::failed) return;
    }
    for (int i = 0; i < 256 && cfg_.steam; ++i) {
        std::uint64_t from = 0;
        const std::size_t n = cfg_.steam->Receive(&from, buf, sizeof(buf));
        if (!n) break;
        OnPacket(Addr{0, 0, from}, buf, n, now);
        if (state_ == State::idle || state_ == State::failed) return;
    }

    if (cfg_.role == Role::guest) {
        Peer& h = peers_[0];
        if (state_ == State::connecting) {
            if (now - start_ms_ >= kConnectGiveUpMs) {
                if (!other_version_note_.empty())
                    Fail(other_version_note_);
                else if (h.addr.steam)
                    Fail("no answer from the host over Steam: are they hosting with Steam on, is their code still this one, and is "
                         "Steam running and signed in on both PCs?");
                else
                    Fail(searching_ ? "no host found on this network: is your partner hosting, on the same network (LAN or "
                                      "ZeroTier), and does their firewall allow UDP port " + std::to_string(cfg_.port) +
                                      "? Over the internet or Tailscale, type their address"
                                    : "no answer from the host: check the address, the port, the join code, and that the "
                                      "host's firewall allows UDP port " + std::to_string(cfg_.port));
                return;
            }
            if (!last_hello_ms_ || now - last_hello_ms_ >= kHelloEveryMs) SendHello();
        } else if (state_ == State::connected) {
            if (now - h.last_recv_ms >= kTimeoutMs) {
                Disconnect(0, "the host timed out (no packets for 10 s)");
                return;
            }
            if (!h.last_ping_ms || now - h.last_ping_ms >= kPingEveryMs) {
                std::uint8_t t[8];
                PutU64(t, now);
                SendKind(0, kPing, t);
                h.last_ping_ms = now;
            }
        }
        return;
    }
    // host: each guest on its own clock
    for (int slot = 1; slot <= cfg_.max_guests; ++slot) {
        Peer& g = peers_[slot];
        if (!g.used) continue;
        if (!g.connected) {
            if (now - g.last_recv_ms >= kTimeoutMs) peers_[slot] = Peer{};  // a guest that never finished the handshake
            continue;
        }
        if (now - g.last_recv_ms >= kTimeoutMs) {
            Disconnect(slot, "the partner timed out (no packets for 10 s)");
            continue;
        }
        if (!g.last_ping_ms || now - g.last_ping_ms >= kPingEveryMs) {
            std::uint8_t t[8];
            PutU64(t, now);
            SendKind(slot, kPing, t);
            g.last_ping_ms = now;
        }
    }
}

bool Link::Send(std::span<const std::uint8_t> payload) {
    if (payload.size() > kMaxPayload) return false;
    if (cfg_.role == Role::guest) return peers_[0].connected && SendKind(0, kApp, payload);
    bool any = false;
    for (int slot = 1; slot <= cfg_.max_guests; ++slot)
        if (peers_[slot].connected) any |= SendKind(slot, kApp, payload);
    return any;
}

bool Link::SendTo(int peer, std::span<const std::uint8_t> payload) {
    if (peer < 0 || peer > kMaxGuests || payload.size() > kMaxPayload || !peers_[peer].connected) return false;
    return SendKind(peer, kApp, payload);
}

bool Link::SendRelay(int peer, int origin, std::span<const std::uint8_t> payload) {
    if (cfg_.role != Role::host || peer < 1 || peer > kMaxGuests || origin < 0 || origin > kMaxGuests ||
        payload.size() > kMaxRelayed || !peers_[peer].connected)
        return false;
    std::uint8_t body[kMaxPayload];
    body[0] = static_cast<std::uint8_t>(origin);
    if (!payload.empty()) std::memcpy(body + 1, payload.data(), payload.size());
    return SendKind(peer, kRelay, std::span<const std::uint8_t>(body, 1 + payload.size()));
}

std::vector<LinkEvent> Link::TakeEvents() {
    std::vector<LinkEvent> out;
    out.swap(events_);
    return out;
}

void Link::OnPacket(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now) {
    if (n < kHeader || p[0] != kMagic0 || p[1] != kMagic1) return;
    if (p[2] != kVersion) {
        OnOtherVersion(from, p, n);
        return;
    }
    switch (p[3]) {
        case kHello:
            if (cfg_.role == Role::host) OnHello(from, p, n, now);
            break;
        case kWelcome:
            if (cfg_.role == Role::guest) OnWelcome(from, p, n, now);
            break;
        case kFull:
            if (cfg_.role == Role::guest) OnFull(from, p, n);
            break;
        case kOtherBuild:
            if (cfg_.role == Role::guest) OnOtherBuild(from, p, n);
            break;
        case kData:
            OnData(from, p, n, now);
            break;
        default:
            break;
    }
}

// Another protocol version. Before version 8 such packets were dropped without a word, so a mismatched pair just
// never connected. Now the host answers a HELLO of any version with VERSION (its own version in the header), and
// both sides say so in the log. Not authenticated (another version's MAC layout is unknown): the guest only notes it
// and keeps trying (a stale host of another version on the LAN must not stop it from finding the right one).
void Link::OnOtherVersion(const Addr& from, const std::uint8_t* p, std::size_t n) {
    if (cfg_.role == Role::host && p[3] == kHello) {
        if (hello_tokens_ < 1) return;  // the same flood bound as a HELLO
        hello_tokens_ -= 1;
        std::uint8_t r[kOtherVersionSize];
        Header(r, kOtherVersion);
        r[kHeader] = p[2];
        SendRaw(from, r, sizeof(r));
        if (!(from == refused_addr_) || now_ms_ - refused_ms_ >= kRefusedLogMs) {
            refused_addr_ = from, refused_ms_ = now_ms_;
            events_.push_back(LinkEvent{LinkEvent::Kind::refused,
                                        "a guest at " + AddrText(from) + " runs link protocol version " +
                                            std::to_string(p[2]) + ", this host " + std::to_string(kVersion) +
                                            ": version mismatch, both players need the same mod build and game version",
                                        {}, 0, 0});
        }
        return;
    }
    if (cfg_.role == Role::guest && p[3] == kOtherVersion && n >= kOtherVersionSize && state_ == State::connecting &&
        p[kHeader] == kVersion) {
        const std::string note = "version mismatch: the host at " + AddrText(from) + " runs link protocol version " +
                                 std::to_string(p[2]) + ", this mod " + std::to_string(kVersion) +
                                 ": both players need the same mod build and game version";
        if (note != other_version_note_) {
            other_version_note_ = note;
            events_.push_back(LinkEvent{LinkEvent::Kind::refused, note, {}, 0, 0});
        }
    }
}

int Link::PeerAt(const Addr& from) const {
    for (int slot = 1; slot <= kMaxGuests; ++slot)
        if (peers_[slot].used && peers_[slot].addr == from) return slot;
    return -1;
}

void Link::OnHello(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now) {
    if (n != kHelloSize) return;
    if (hello_tokens_ < 1) return;  // bounds the HMAC work a flood can cause
    hello_tokens_ -= 1;
    std::uint8_t mac[crypto::kHmacSize];
    if (!crypto::Hmac(Key(from), {B(p, kHeader + kNonce + kBuildIdSize)}, mac) ||
        !crypto::Equal(mac, p + kHeader + kNonce + kBuildIdSize, sizeof(mac)))
        return;  // wrong code or garbage: no answer
    const std::uint8_t* gn = p + kHeader;

    int slot = PeerAt(from);
    if (slot > 0 && peers_[slot].keys && crypto::Equal(gn, peers_[slot].guest_nonce, kNonce)) {
        if (!peers_[slot].connected) SendWelcome(slot);  // our WELCOME was lost
        return;
    }
    for (const auto& seen : seen_nonces_)
        if (crypto::Equal(seen, gn, kNonce)) return;  // a replayed HELLO
    // Everyone in a session runs the same build (the owner, 2026-12-18): the same protocol is not enough, two builds
    // of one protocol can disagree on what a message means. Authenticated, so only a guest with the code learns it.
    if (!crypto::Equal(p + kHeader + kNonce, build_, kBuildIdSize)) {
        SendOtherBuild(from, gn);
        if (!(from == refused_addr_) || now - refused_ms_ >= kRefusedLogMs) {
            refused_addr_ = from, refused_ms_ = now;
            events_.push_back(LinkEvent{LinkEvent::Kind::refused,
                                        "a guest at " + AddrText(from) + " runs build " + BuildText(p + kHeader + kNonce) +
                                            ", this host " + BuildText(build_) +
                                            ": version mismatch, both players need the same mod build and game version",
                                        {}, 0, 0});
        }
        return;
    }
    if (slot > 0) {
        // The same address with a new nonce: that guest's game restarted its link (a reconnect): its slot starts over.
        if (peers_[slot].connected) Disconnect(slot, "the partner reconnected");
    } else {
        // A guest whose game crashed or restarted comes back from a new port before its old session times out: the
        // same IP, and its slot silent for kReclaimMs, is that guest again. It gets its slot back (as the two-player
        // link, which ignored it until the timeout, then let it in as the same partner), not a new slot. Not sooner:
        // two guests behind one public IP (port forwarding) share it, and a Wi-Fi gap of a few seconds on one of
        // them must not hand its slot to the other joining (issue #5). A game restart takes longer than that anyway.
        // A slot of the same IP that never finished its handshake is taken back sooner (kReclaimPendingMs): a guest
        // retrying from a new port after a lost WELCOME was told "full" for 7 s with one other guest there
        // (2026-12-19 03:21:47). Not at once: a second guest behind that IP mid-handshake keeps its slot.
        for (int s = 1; s <= kMaxGuests && slot < 0; ++s)
            if (!from.steam && !peers_[s].addr.steam && peers_[s].used && peers_[s].addr.ip == from.ip &&
                now - peers_[s].last_recv_ms >= (peers_[s].connected ? kReclaimMs : kReclaimPendingMs)) {
                slot = s;
                if (peers_[s].connected)
                    Disconnect(s, "the partner came back from a new port (a restart: the same address, silent for " +
                                      std::to_string((now - peers_[s].last_recv_ms) / 1000) + " s)");
            }
        for (int s = 1; s <= cfg_.max_guests && slot < 0; ++s)
            if (!peers_[s].used) slot = s;
    }
    if (slot < 0) {  // every slot is taken: FULL (authenticated: only a guest with the code learns it)
        SendFull(from, gn);
        if (!(from == refused_addr_) || now - refused_ms_ >= kRefusedLogMs) {
            refused_addr_ = from, refused_ms_ = now;
            events_.push_back(LinkEvent{LinkEvent::Kind::refused,
                                        "a guest at " + AddrText(from) + " was told the session is full (" +
                                            std::to_string(cfg_.max_guests) + " guest" +
                                            (cfg_.max_guests == 1 ? "" : "s") + " at most)",
                                        {}, 0, 0});
        }
        return;
    }
    Peer& g = peers_[slot];
    g = Peer{};
    g.used = true;
    g.addr = from;
    g.build = BuildText(p + kHeader + kNonce);
    std::memcpy(g.guest_nonce, gn, kNonce);
    std::memcpy(seen_nonces_[seen_next_++ % 16], gn, kNonce);
    if (!crypto::Random(g.host_nonce) || !DeriveKeys(g)) {
        g = Peer{};
        return;
    }
    g.last_recv_ms = now;
    SendWelcome(slot);
}

void Link::OnWelcome(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now) {
    Peer& h = peers_[0];
    if (state_ != State::connecting || n != kWelcomeSize || (!searching_ && !(from == h.addr))) return;
    std::uint8_t mac[crypto::kHmacSize];
    const std::size_t signed_n = kHeader + 2 * kNonce + 1 + kBuildIdSize;
    if (!crypto::Hmac(Key(from), {B(p, signed_n)}, mac) || !crypto::Equal(mac, p + signed_n, sizeof(mac)))
        return;
    if (!crypto::Equal(p + kHeader, h.guest_nonce, kNonce)) return;  // an answer to another HELLO
    const int slot = p[kHeader + 2 * kNonce];
    if (slot < 1 || slot > kMaxGuests) return;
    std::memcpy(h.host_nonce, p + kHeader + kNonce, kNonce);
    if (searching_) h.addr = from, h.used = true, searching_ = false;  // the first host that answered
    h.build = BuildText(p + kHeader + 2 * kNonce + 1);
    my_slot_ = slot;
    if (!DeriveKeys(h)) {
        Fail("could not derive the session keys");
        return;
    }
    Connected(0, now);
}

void Link::OnFull(const Addr& from, const std::uint8_t* p, std::size_t n) {
    Peer& h = peers_[0];
    if (state_ != State::connecting || n != kFullSize || (!searching_ && !(from == h.addr))) return;
    std::uint8_t mac[crypto::kHmacSize];
    const std::size_t signed_n = kHeader + kNonce + 1;
    if (!crypto::Hmac(Key(from), {B(p, signed_n)}, mac) || !crypto::Equal(mac, p + signed_n, sizeof(mac)))
        return;
    if (!crypto::Equal(p + kHeader, h.guest_nonce, kNonce)) return;
    const unsigned max = p[kHeader + kNonce];
    const std::string why = "the host at " + AddrText(from) + " is full (" + std::to_string(max) + " guest" +
                            (max == 1 ? "" : "s") + " at most, max_players on the host)";
    events_.push_back(LinkEvent{LinkEvent::Kind::refused, why, {}, 0, 0});
    Fail(why);
}

void Link::OnOtherBuild(const Addr& from, const std::uint8_t* p, std::size_t n) {
    Peer& h = peers_[0];
    if (state_ != State::connecting || n != kOtherBuildSize || (!searching_ && !(from == h.addr))) return;
    std::uint8_t mac[crypto::kHmacSize];
    const std::size_t signed_n = kHeader + kNonce + kBuildIdSize;
    if (!crypto::Hmac(Key(from), {B(p, signed_n)}, mac) || !crypto::Equal(mac, p + signed_n, sizeof(mac)))
        return;
    if (!crypto::Equal(p + kHeader, h.guest_nonce, kNonce)) return;
    const std::string why = "version mismatch: the host at " + AddrText(from) + " runs build " +
                            BuildText(p + kHeader + kNonce) + ", this game " + BuildText(build_) +
                            ": both players need the same mod build and game version";
    const std::uint8_t* b = p + kHeader + kNonce;
    host_build_.assign(reinterpret_cast<const char*>(b), std::find(b, b + kBuildIdSize, 0) - b);
    events_.push_back(LinkEvent{LinkEvent::Kind::refused, why, {}, 0, 0});
    Fail(why);
}

void Link::OnData(const Addr& from, const std::uint8_t* p, std::size_t n, std::uint64_t now) {
    int slot = 0;
    if (cfg_.role == Role::host) {
        slot = PeerAt(from);
        if (slot < 0) return;
    } else if (!peers_[0].used || !(from == peers_[0].addr)) {
        return;
    }
    Peer& peer = peers_[slot];
    if (!peer.keys || n < kDataOverhead + 1 || n > kDataOverhead + 1 + kMaxPayload) return;
    const std::uint64_t counter = GetU64(p + kHeader);
    if (!peer.replay.Check(counter)) return;
    std::uint8_t nonce[crypto::kNonceSize];
    NonceFor(counter, nonce);
    const std::size_t body = n - kDataOverhead;
    std::uint8_t tag[crypto::kTagSize];
    std::memcpy(tag, p + n - crypto::kTagSize, sizeof(tag));
    std::uint8_t plain[1 + kMaxPayload];
    if (!peer.recv_key.Open(nonce, B(p, kHeader + 8), B(p + kHeader + 8, body), tag, plain)) return;
    peer.replay.Accept(counter);
    peer.last_recv_ms = now;
    peer.stats.bytes_in += n, ++peer.stats.packets_in;
    if (!peer.connected) Connected(slot, now);  // host: the guest proved it holds the keys

    const std::uint8_t* rest = plain + 1;
    const std::size_t rest_n = body - 1;
    switch (plain[0]) {
        case kPing:
            if (rest_n == 8) SendKind(slot, kPong, std::span<const std::uint8_t>(rest, 8));
            break;
        case kPong:
            if (rest_n == 8) {
                const std::uint64_t t = GetU64(rest);
                if (t <= now) peer.rtt_ms = static_cast<std::uint32_t>(now - t);
            }
            break;
        case kApp:  // the sender's own message: on the host, a guest's (its slot); on a guest, the host's (0)
            events_.push_back(
                LinkEvent{LinkEvent::Kind::data, {}, std::vector<std::uint8_t>(rest, rest + rest_n), slot, slot});
            break;
        case kRelay:
            // Only the host relays. A guest that sends one is trying to speak for someone else: dropped.
            if (cfg_.role == Role::host) {
                ++relay_dropped_;
            } else if (rest_n >= 1 && rest[0] <= kMaxGuests && rest[0] != my_slot_) {
                events_.push_back(LinkEvent{LinkEvent::Kind::data, {},
                                            std::vector<std::uint8_t>(rest + 1, rest + rest_n), 0, rest[0]});
            }
            break;
        case kBye:
            Disconnect(slot, cfg_.role == Role::host ? "the partner left" : "the host ended the session");
            break;
        default:
            break;
    }
}

bool Link::DeriveKeys(Peer& peer) {
    std::uint8_t k[crypto::kHmacSize], h2g[crypto::kHmacSize], g2h[crypto::kHmacSize];
    const bool ok =
        crypto::Hmac(Key(peer.addr), {Str("keys"), B(peer.guest_nonce, kNonce), B(peer.host_nonce, kNonce)}, k) &&
        crypto::Hmac(B(k, sizeof(k)), {Str("h2g")}, h2g) && crypto::Hmac(B(k, sizeof(k)), {Str("g2h")}, g2h) &&
        peer.send_key.Set(cfg_.role == Role::host ? h2g : g2h) && peer.recv_key.Set(cfg_.role == Role::host ? g2h : h2g);
    SecureZeroMemory(k, sizeof(k));
    SecureZeroMemory(h2g, sizeof(h2g));
    SecureZeroMemory(g2h, sizeof(g2h));
    peer.send_counter = 0;
    peer.replay.Reset();
    peer.keys = ok;
    return ok;
}

void Link::SendHello() {
    const Peer& h = peers_[0];
    std::uint8_t p[kHelloSize];
    Header(p, kHello);
    std::memcpy(p + kHeader, h.guest_nonce, kNonce);
    std::memcpy(p + kHeader + kNonce, build_, kBuildIdSize);
    std::uint8_t mac[crypto::kHmacSize];
    if (!crypto::Hmac(Key(h.addr), {B(p, kHeader + kNonce + kBuildIdSize)}, mac)) return;
    std::memcpy(p + kHeader + kNonce + kBuildIdSize, mac, sizeof(mac));
    last_hello_ms_ = now_ms_;
    if (!searching_) {
        SendRaw(h.addr, p, sizeof(p));
        return;
    }
    // Every IPv4 network's broadcast address (Windows sends 255.255.255.255 on one network only), then that too.
    const Addr all{htonl(INADDR_BROADCAST), htons(cfg_.port), 0};
    INTERFACE_INFO nets[32];
    DWORD got = 0;
    if (WSAIoctl(static_cast<SOCKET>(sock_), SIO_GET_INTERFACE_LIST, nullptr, 0, nets, sizeof(nets), &got, nullptr,
                 nullptr) == 0) {
        for (DWORD i = 0; i < got / sizeof(INTERFACE_INFO); ++i) {
            const INTERFACE_INFO& f = nets[i];
            if (!(f.iiFlags & IFF_UP) || !(f.iiFlags & IFF_BROADCAST) || (f.iiFlags & IFF_LOOPBACK)) continue;
            const std::uint32_t ip = f.iiAddress.AddressIn.sin_addr.s_addr, mask = f.iiNetmask.AddressIn.sin_addr.s_addr;
            const Addr b{(ip & mask) | ~mask, htons(cfg_.port), 0};
            if (!(b == all)) SendRaw(b, p, sizeof(p));
        }
    }
    SendRaw(all, p, sizeof(p));
    SendRaw(Addr{htonl(INADDR_LOOPBACK), htons(cfg_.port), 0}, p, sizeof(p));  // a host on this PC (tests)
}

void Link::SendWelcome(int slot) {
    const Peer& g = peers_[slot];
    std::uint8_t p[kWelcomeSize];
    Header(p, kWelcome);
    std::memcpy(p + kHeader, g.guest_nonce, kNonce);
    std::memcpy(p + kHeader + kNonce, g.host_nonce, kNonce);
    p[kHeader + 2 * kNonce] = static_cast<std::uint8_t>(slot);
    std::memcpy(p + kHeader + 2 * kNonce + 1, build_, kBuildIdSize);
    const std::size_t signed_n = kHeader + 2 * kNonce + 1 + kBuildIdSize;
    std::uint8_t mac[crypto::kHmacSize];
    if (!crypto::Hmac(Key(g.addr), {B(p, signed_n)}, mac)) return;
    std::memcpy(p + signed_n, mac, sizeof(mac));
    SendRaw(g.addr, p, sizeof(p));
}

void Link::SendFull(const Addr& to, const std::uint8_t* guest_nonce) {
    std::uint8_t p[kFullSize];
    Header(p, kFull);
    std::memcpy(p + kHeader, guest_nonce, kNonce);
    p[kHeader + kNonce] = static_cast<std::uint8_t>(cfg_.max_guests);
    const std::size_t signed_n = kHeader + kNonce + 1;
    std::uint8_t mac[crypto::kHmacSize];
    if (!crypto::Hmac(Key(to), {B(p, signed_n)}, mac)) return;
    std::memcpy(p + signed_n, mac, sizeof(mac));
    SendRaw(to, p, sizeof(p));
}

void Link::SendOtherBuild(const Addr& to, const std::uint8_t* guest_nonce) {
    std::uint8_t p[kOtherBuildSize];
    Header(p, kOtherBuild);
    std::memcpy(p + kHeader, guest_nonce, kNonce);
    std::memcpy(p + kHeader + kNonce, build_, kBuildIdSize);
    const std::size_t signed_n = kHeader + kNonce + kBuildIdSize;
    std::uint8_t mac[crypto::kHmacSize];
    if (!crypto::Hmac(Key(to), {B(p, signed_n)}, mac)) return;
    std::memcpy(p + signed_n, mac, sizeof(mac));
    SendRaw(to, p, sizeof(p));
}

bool Link::SendKind(int peer_index, std::uint8_t kind, std::span<const std::uint8_t> body) {
    if (peer_index < 0 || peer_index > kMaxGuests) return false;
    Peer& peer = peers_[peer_index];
    if (!peer.keys || !peer.used || body.size() > kMaxPayload) return false;
    std::uint8_t plain[1 + kMaxPayload];
    plain[0] = kind;
    if (!body.empty()) std::memcpy(plain + 1, body.data(), body.size());
    const std::size_t plain_n = 1 + body.size();

    std::uint8_t p[kDataOverhead + 1 + kMaxPayload];
    Header(p, kData);
    const std::uint64_t counter = ++peer.send_counter;
    PutU64(p + kHeader, counter);
    std::uint8_t nonce[crypto::kNonceSize];
    NonceFor(counter, nonce);
    std::uint8_t tag[crypto::kTagSize];
    if (!peer.send_key.Seal(nonce, B(p, kHeader + 8), B(plain, plain_n), p + kHeader + 8, tag)) return false;
    std::memcpy(p + kHeader + 8 + plain_n, tag, sizeof(tag));
    SendRaw(peer.addr, p, kDataOverhead + plain_n);
    peer.stats.bytes_out += kDataOverhead + plain_n, ++peer.stats.packets_out;
    return true;
}

void Link::SendRaw(const Addr& to, const std::uint8_t* p, std::size_t n) {
    if (to.steam) {
        if (cfg_.steam) cfg_.steam->Send(to.steam, p, n);
        return;
    }
    if (sock_ == ~std::uintptr_t{0}) return;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = to.ip;
    a.sin_port = to.port;
    sendto(static_cast<SOCKET>(sock_), reinterpret_cast<const char*>(p), static_cast<int>(n), 0,
           reinterpret_cast<const sockaddr*>(&a), sizeof(a));
}

std::string SteamName(std::uint64_t id) {
    const std::string s = std::to_string(id);
    return "Steam ..." + s.substr(s.size() > 4 ? s.size() - 4 : 0);
}

std::span<const std::uint8_t> Link::Key(const Addr& a) const { return a.steam ? steam_psk_ : psk_; }

std::string Link::AddrText(const Addr& a) {
    if (a.steam) return SteamName(a.steam);
    const std::uint32_t ip = ntohl(a.ip);
    return std::to_string(ip >> 24) + "." + std::to_string(ip >> 16 & 255) + "." + std::to_string(ip >> 8 & 255) + "." +
           std::to_string(ip & 255) + ":" + std::to_string(ntohs(a.port));
}

std::string Link::peer_address() const {
    if (cfg_.role == Role::guest) return peers_[0].used ? AddrText(peers_[0].addr) : std::string();
    for (int slot = 1; slot <= kMaxGuests; ++slot)
        if (peers_[slot].connected) return AddrText(peers_[slot].addr);
    return {};
}

std::string Link::peer_address(int peer) const {
    if (peer < 0 || peer > kMaxGuests || !peers_[peer].used) return {};
    return AddrText(peers_[peer].addr);
}

bool Link::peer_connected(int peer) const { return peer >= 0 && peer <= kMaxGuests && peers_[peer].connected; }

std::uint32_t Link::peer_rtt_ms(int peer) const {
    return peer >= 0 && peer <= kMaxGuests && peers_[peer].connected ? peers_[peer].rtt_ms : 0;
}

std::string Link::peer_build(int peer) const {
    return peer >= 0 && peer <= kMaxGuests ? peers_[peer].build : std::string();
}

PeerStats Link::peer_stats(int peer) const {
    return peer >= 0 && peer <= kMaxGuests ? peers_[peer].stats : PeerStats{};
}

int Link::connected_count() const {
    int n = 0;
    for (const Peer& p : peers_) n += p.connected ? 1 : 0;
    return n;
}

std::uint32_t Link::rtt_ms() const {
    std::uint32_t r = 0;
    for (const Peer& p : peers_)
        if (p.connected) r = std::max(r, p.rtt_ms);
    return r;
}

void Link::UpdateState() {
    if (state_ == State::idle || state_ == State::failed) return;
    if (cfg_.role == Role::host) state_ = connected_count() > 0 ? State::connected : State::listening;
}

void Link::Connected(int peer_index, std::uint64_t now) {
    Peer& peer = peers_[peer_index];
    peer.connected = true;
    peer.last_recv_ms = now;
    if (cfg_.role == Role::guest) state_ = State::connected;
    else UpdateState();
    events_.push_back(LinkEvent{LinkEvent::Kind::connected, peer.build, {}, peer_index, peer_index});
    std::uint8_t t[8];
    PutU64(t, now);
    SendKind(peer_index, kPing, t);  // ping right away: the host learns the guest has the keys
    peer.last_ping_ms = now;
}

void Link::Disconnect(int peer_index, const std::string& reason) {
    events_.push_back(LinkEvent{LinkEvent::Kind::disconnected, reason, {}, peer_index, peer_index});
    if (cfg_.role == Role::host) {
        peers_[peer_index] = Peer{};  // the other guests stay
        UpdateState();
    } else {
        Fail(reason);
    }
}

void Link::Fail(const std::string& reason) {
    fail_reason_ = reason;
    state_ = State::failed;
    Peer& h = peers_[0];
    h.send_key.Clear();
    h.recv_key.Clear();
    h.keys = false;
    h.connected = false;
}

}  // namespace ds2coop::net
