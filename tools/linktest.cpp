// ds2coop-linktest: checks that two PCs can reach each other with the mod's link, without the game.
//
//   ds2coop-linktest host [port]                  waits for guests (no join code: they simply connect; --code CODE
//                                                 for a fixed one, --max N for at most N guests, default 2)
//   ds2coop-linktest join [address] [port]        connects to the host (no address: finds it on this network);
//                                                 --code CODE if the host has one (a code right after the address
//                                                 still works, as before)
//   ... --echo                                    sends the other side's own messages back instead
//
// Three players on two PCs (docs/three-player.md, "Network"): the game hosts on PC A, the game joins from PC B, and
// "ds2coop-linktest join <A's address> --echo" on either PC is the third player. As a guest it uses the slot the host
// gives it (its poses say that player), echoes only the HOST's own messages (not the other guest's, which the host
// relays to it), and prints every player's pose with its origin.
//   ... --lag MS --jitter MS --loss PERCENT       a bad network: what it sends is held MS (+ 0..jitter, so some
//                                                 arrive out of order) and PERCENT of it is dropped
//
// A game host lets in only its own build: refused with OTHER BUILD, the tool joins again as the build the host named.
//
// --boots-swap: the stand-in partner wears the other side's boots, then none, switching every 5 s (tests boots
// changes on the partner's body without equipping anything in the game).
// --echo: every pose (and animation block) the other side sends comes back 1.5 s later, 2 m to its right, as if a
// partner were copying it: the game's whole network path, animation included, on one PC.
// --suit N / --camo N (with --echo): the echoed gear says the copy wears suit N (0 Suit, 1 Porter, 2 PrivateRoom,
// 3 SkeletonOnly, 4 Apathetic, 5 Naked, 6 Jacket, 7 NakedTop, 8 DeadbodyBag) / camouflage N (0..14, 15 none), so the
// copy loads a suit you are not wearing.
// --echo also sends the other side's map markers back, 30 m east, as the stand-in's own (partner markers on one PC).
// --wear PERCENT (with --echo): the echoed backpack says it is that worn by timefall (0 = clean, 100 = all rust).
// Once connected, it acts as a stand-in partner: it sends poses 30 times a second (walking a 5 m circle around the
// first position the other side sends) and prints the other side's pose every 2 s. So it can stand in for the second
// PC against the game (role=host in ds2coop.ini, then "join 127.0.0.1 <code>" on the same PC). Ctrl+C ends it.
#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "net/join_code.hpp"
#include "net/markers.hpp"
#include "net/backpack.hpp"
#include "net/cargo.hpp"
#include "net/gear.hpp"
#include "net/link.hpp"
#include "net/pose.hpp"
#include "net/roster.hpp"

using namespace ds2coop;

namespace {
std::atomic<bool> g_quit{false};
BOOL WINAPI OnCtrl(DWORD) {
    g_quit = true;
    return TRUE;
}
int Usage() {
    std::printf("usage:\n  ds2coop-linktest host [port] [options]\n  ds2coop-linktest join [address] [port] [options]\n"
                "options: --code CODE  --max N (host)  --echo  --suit N  --camo N  --wear PERCENT  --boots-swap  --lag MS  --jitter MS  --loss PERCENT\n");
    return 2;
}
}  // namespace

int main(int argc, char** argv) {
    bool echo = false, boots_swap = false;
    std::string fixed_code;  // --code: the host uses this join code instead of a new one
    int suit = -1, camo = -1;  // --suit / --camo: overrides in the echoed gear
    int wear = -1;             // --wear: override in the echoed backpack (percent)
    int lag_ms = 0, jitter_ms = 0;
    int max_guests = 2;
    double loss = 0;
    std::vector<char*> args;  // the positional ones
    for (int i = 0; i < argc; ++i) {
        double v = 0;
        const auto value = [&](double lo, double hi) {
            if (i + 1 >= argc) return false;
            char* end = nullptr;
            v = std::strtod(argv[++i], &end);
            return !*end && v >= lo && v <= hi;
        };
        if (std::strcmp(argv[i], "--echo") == 0) {
            echo = true;
        } else if (std::strcmp(argv[i], "--code") == 0 && i + 1 < argc) {
            fixed_code = join_code::Normalize(argv[++i]);
            if (fixed_code.empty()) {
                std::printf("--code: not a valid join code\n");
                return 1;
            }
        } else if (std::strcmp(argv[i], "--max") == 0) {
            if (!value(1, net::kMaxGuests)) return Usage();
            max_guests = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--suit") == 0) {
            if (!value(0, 8)) return Usage();
            suit = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--wear") == 0) {
            if (!value(0, 100)) return Usage();
            wear = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--camo") == 0) {
            if (!value(0, 15)) return Usage();
            camo = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--boots-swap") == 0) {
            boots_swap = true;
        } else if (std::strcmp(argv[i], "--lag") == 0) {
            if (!value(0, 10000)) return Usage();
            lag_ms = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--jitter") == 0) {
            if (!value(0, 10000)) return Usage();
            jitter_ms = static_cast<int>(v);
        } else if (std::strcmp(argv[i], "--loss") == 0) {
            if (!value(0, 100)) return Usage();
            loss = v / 100;
        } else if (std::strncmp(argv[i], "--", 2) == 0) {
            return Usage();
        } else {
            args.push_back(argv[i]);
        }
    }
    argc = static_cast<int>(args.size());
    argv = args.data();
    if (argc < 2) return Usage();
    net::LinkConfig cfg;
    cfg.build_id = "linktest";
    cfg.max_guests = max_guests;
    const std::string mode = argv[1];
    const auto is_port = [](const char* a) {
        char* end = nullptr;
        const long p = std::strtol(a, &end, 10);
        return !*end && p >= 1 && p <= 65535;
    };
    if (mode == "host") {
        cfg.role = net::Role::host;
        if (argc > 2) cfg.port = static_cast<std::uint16_t>(std::atoi(argv[2]));
        if (!fixed_code.empty()) cfg.join_code = join_code::Format(fixed_code);  // none by default: guests simply connect
    } else if (mode == "join") {
        cfg.role = net::Role::guest;
        int at = 2;
        if (argc > at && !is_port(argv[at])) cfg.host_address = argv[at++];  // none: find the host on this network
        if (argc > at && !join_code::Normalize(argv[at]).empty()) cfg.join_code = argv[at++];  // the old order
        if (argc > at) {
            if (!is_port(argv[at])) return Usage();
            cfg.port = static_cast<std::uint16_t>(std::atoi(argv[at++]));
        }
        if (argc > at) return Usage();
        if (!fixed_code.empty()) cfg.join_code = join_code::Format(fixed_code);
    } else {
        return Usage();
    }
    SetConsoleCtrlHandler(OnCtrl, TRUE);
    setvbuf(stdout, nullptr, _IONBF, 0);  // lines show at once, also through a pipe

    net::Link link;
    std::string error;
    if (!link.Start(cfg, &error)) {
        std::printf("could not start: %s\n", error.c_str());
        return 1;
    }
    if (cfg.role == net::Role::host)
        std::printf("hosting on UDP port %u for up to %d guest(s)\njoin code: %s\nwaiting for guests...\n", link.local_port(),
                    cfg.max_guests, cfg.join_code.empty() ? "none (guests simply connect)" : cfg.join_code.c_str());
    else if (cfg.host_address.empty())
        std::printf("looking for a host on this network (UDP port %u)...\n", cfg.port);
    else
        std::printf("connecting to %s:%u...\n", cfg.host_address.c_str(), cfg.port);
    std::uint32_t other_seq[net::kMaxPlayers] = {};
    std::uint64_t other_print[net::kMaxPlayers] = {};

    std::uint64_t next_send = 0, last_print = 0;
    std::uint32_t seq = 0, recv_seq = 0, printed_seq = 0;
    bool have_recv = false, have_center = false;
    double center[3] = {};
    net::Pose theirs;
    // Everything sent waits here until its time: 1.5 s for --echo, plus --lag and a random part of --jitter.
    std::multimap<std::uint64_t, std::vector<std::uint8_t>> outbox;
    std::mt19937 rng(12345);
    std::uint64_t echoed = 0, sent = 0, dropped = 0;
    net::Gear gear;  // the other side's newest, for the console
    bool have_gear = false, last_bare = true;
    std::size_t cargo_count = static_cast<std::size_t>(-1);
    std::size_t marker_count = static_cast<std::size_t>(-1);
    std::size_t backpack_cells = static_cast<std::size_t>(-1);
    std::uint64_t next_gear = 0;
    std::uint32_t gear_seq = 0;
    if (boots_swap) std::printf("boots swap: the stand-in partner switches between your boots and none every 5 s\n");
    const auto send = [&](std::uint64_t now, std::vector<std::uint8_t> data, std::uint64_t delay) {
        if (loss > 0 && std::uniform_real_distribution<double>(0, 1)(rng) < loss) return (void)++dropped;
        if (jitter_ms > 0) delay += std::uniform_int_distribution<int>(0, jitter_ms)(rng);
        if (outbox.size() < 8192) outbox.emplace(now + delay + lag_ms, std::move(data));
    };
    if (echo) std::printf("echo: the other side's messages come back 1.5 s later, 2 m to the right\n");
    if (lag_ms || jitter_ms || loss > 0)
        std::printf("bad network: %d ms late, + 0..%d ms, %.0f%% lost\n", lag_ms, jitter_ms, loss * 100);
    while (!g_quit) {
        const std::uint64_t now = GetTickCount64();
        link.Tick(now);
        for (const auto& e : link.TakeEvents()) {
            if (e.kind == net::LinkEvent::Kind::connected) {
                if (cfg.role == net::Role::guest)
                    std::printf("connected: this is guest %d (the host's build: %s)\n", link.my_slot(), e.reason.c_str());
                else
                    std::printf("guest %d connected (build %s)\n", e.peer, e.reason.c_str());
                have_recv = false;
            } else if (e.kind == net::LinkEvent::Kind::disconnected) {
                std::printf("disconnected%s: %s\n", cfg.role == net::Role::host ? (" guest " + std::to_string(e.peer)).c_str() : "",
                            e.reason.c_str());
            } else if (e.kind == net::LinkEvent::Kind::refused) {
                std::printf("refused: %s\n", e.reason.c_str());
            } else if (!e.data.empty() && e.data[0] == net::kMsgRoster) {
                net::Roster ro;
                if (net::DecodeRoster(e.data, &ro)) {
                    static std::size_t s_guests = 99;
                    if (ro.guests.size() != s_guests) {
                        s_guests = ro.guests.size();
                        std::printf("roster: you are guest %u; guests here:", ro.you);
                        for (const auto& g : ro.guests) std::printf(" %u (%u ms)", g.slot, g.rtt_ms);
                        std::printf("; floor guest %u\n", ro.floor_guest);
                    }
                }
            } else if (e.origin != 0 && cfg.role == net::Role::guest) {
                // Another guest's message, relayed by the host: printed (poses every 2 s), never echoed.
                net::Pose p;
                if (net::DecodePose(e.data, &p) && net::PoseNewer(p.seq, other_seq[e.origin]) &&
                    GetTickCount64() - other_print[e.origin] >= 2000) {
                    other_print[e.origin] = GetTickCount64();
                    std::printf("guest %d (relayed; its pose says player %u) pos %.2f %.2f %.2f\n", e.origin, p.player,
                                p.pos[0], p.pos[1], p.pos[2]);
                }
                if (net::DecodePose(e.data, &p)) other_seq[e.origin] = p.seq;
            } else if (!e.data.empty() && e.data[0] == net::kMsgGear) {
                net::Gear g;
                if (!net::DecodeGear(e.data, &g)) {
                    std::printf("malformed gear message (%zu bytes)\n", e.data.size());
                } else {
                    if (!have_gear || !g.SameAs(gear))
                        std::printf("partner's gear: flags %X, boots types %02X/%02X, hide bits %X, suit %u, camouflage %u\n",
                                    g.flags, g.boots[1], g.boots[2], g.shoe_hide, g.suit, g.camo);
                    have_gear = true, gear = g;
                    if (echo && suit < 0 && camo < 0) {
                        send(now, e.data, 1500);  // their own gear on their copy, like their poses
                    } else if (echo) {  // with another suit or camouflage
                        net::Gear c = g;
                        if (c.flags & net::Gear::kHasLook) {
                            if (suit >= 0) c.suit = static_cast<std::uint8_t>(suit);
                            if (camo >= 0) c.camo = static_cast<std::uint8_t>(camo);
                        }
                        std::vector<std::uint8_t> buf(net::kGearSize);
                        net::EncodeGear(c, buf.data());
                        send(now, std::move(buf), 1500);
                    }
                }
            } else if (!e.data.empty() && e.data[0] == net::kMsgBackpack) {
                net::Backpack b;
                if (!net::DecodeBackpack(e.data, &b)) {
                    std::printf("malformed backpack message (%zu bytes)\n", e.data.size());
                } else {
                    if (b.cells.size() != backpack_cells) std::printf("partner's backpack: %zu cell(s)\n", b.cells.size());
                    backpack_cells = b.cells.size();
                    if (echo && wear < 0) {
                        send(now, e.data, 1500);  // their own backpack on their copy
                    } else if (echo) {  // with another timefall wear
                        b.wear = static_cast<std::uint16_t>(wear * 65535 / 100);
                        send(now, net::EncodeBackpack(b), 1500);
                    }
                }
            } else if (!e.data.empty() && e.data[0] == net::kMsgMarkers) {
                net::Markers mk;
                if (!net::DecodeMarkers(e.data, &mk)) {
                    std::printf("malformed map markers message (%zu bytes)\n", e.data.size());
                } else {
                    if (mk.points.size() != marker_count) std::printf("partner's map markers: %zu point(s)\n", mk.points.size());
                    marker_count = mk.points.size();
                    if (echo) {  // their own markers back as the stand-in's, 30 m east: shown as a partner's set
                        for (net::MarkerPoint& pt : mk.points) pt.pos[0] += 30.f;
                        send(now, net::EncodeMarkers(mk), 1500);
                    }
                }
            } else if (!e.data.empty() && e.data[0] == net::kMsgCargo) {
                net::Cargo c;
                if (!net::DecodeCargo(e.data, &c)) {
                    std::printf("malformed cargo message (%zu bytes)\n", e.data.size());
                } else {
                    if (c.pieces.size() != cargo_count) std::printf("partner carries %zu piece(s)\n", c.pieces.size());
                    cargo_count = c.pieces.size();
                    if (echo) send(now, e.data, 1500);  // their own cargo on their copy
                }
            } else {
                net::Pose p;
                if (echo && net::DecodePose(e.data, &p) && p.flags) {
                    for (int i = 0; i < 3; ++i) p.pos[i] += 2.0 * p.rot[i];  // rot[0..2]: right
                    p.player = static_cast<std::uint8_t>(cfg.role == net::Role::host ? 0 : link.my_slot());  // ours now
                    std::vector<std::uint8_t> copy = e.data;
                    net::EncodePose(p, copy.data(), copy[0]);  // same type and sequence; the anim block stays
                    send(now, std::move(copy), 1500), ++echoed;
                }
                if (!net::DecodePose(e.data, &p)) {
                    std::printf("malformed message (%zu bytes)\n", e.data.size());
                } else if (!have_recv || net::PoseNewer(p.seq, recv_seq)) {
                    if (!have_recv) printed_seq = p.seq, last_print = now;
                    have_recv = true, recv_seq = p.seq, theirs = p;
                    if (!have_center && p.flags) {
                        have_center = true;
                        for (int i = 0; i < 3; ++i) center[i] = p.pos[i];
                        std::printf("walking a circle around %.2f %.2f %.2f\n", center[0], center[1], center[2]);
                    }
                }
            }
        }
        if (have_recv && now - last_print >= 2000) {
            if (theirs.flags)
                std::printf("partner pos %.2f %.2f %.2f  facing %.2f %.2f  (%u poses in 2 s, round trip %u ms)\n", theirs.pos[0],
                            theirs.pos[1], theirs.pos[2], theirs.rot[3], theirs.rot[4], theirs.seq - printed_seq, link.rtt_ms());
            else
                std::printf("partner has no character (%u poses in 2 s)\n", theirs.seq - printed_seq);
            if (echo) std::printf("  %llu messages echoed back so far\n", echoed);
            if (dropped) std::printf("  %llu of %llu messages dropped on purpose\n", dropped, dropped + sent + outbox.size());
            printed_seq = theirs.seq, last_print = now;
        }
        // A game host lets in only its own build, and this tool has none: it takes the build the host named and
        // tries again, once (the refusal is signed with the code, so only a host we may join can name one).
        if (link.state() == net::State::failed && !link.host_build().empty() && cfg.build_id != link.host_build()) {
            cfg.build_id = link.host_build();
            std::printf("joining again as the host's build %s\n", cfg.build_id.c_str());
            if (!link.Start(cfg, &error)) {
                std::printf("could not start: %s\n", error.c_str());
                return 1;
            }
            continue;
        }
        if (link.state() == net::State::failed) {
            std::printf("failed: %s\n", link.fail_reason().c_str());
            return 1;
        }
        while (!outbox.empty() && outbox.begin()->first <= now) {
            if (link.state() == net::State::connected) link.Send(outbox.begin()->second), ++sent;
            outbox.erase(outbox.begin());
        }
        if (!echo && link.state() == net::State::connected && now >= next_send) {
            next_send = next_send + 33 < now ? now : next_send + 33;  // on schedule (Sleep wakes in ~16 ms steps)
            const double a = static_cast<double>(now % 12566) / 2000.0;  // one lap in about 12.6 s, 2.5 m/s
            net::Pose p;
            p.flags = net::Pose::kHasEntity;
            p.seq = ++seq;
            p.player = static_cast<std::uint8_t>(cfg.role == net::Role::host ? 0 : link.my_slot());
            p.pos[0] = center[0] + 5 * std::cos(a), p.pos[1] = center[1] + 5 * std::sin(a), p.pos[2] = center[2];
            const float fx = static_cast<float>(-std::sin(a)), fy = static_cast<float>(std::cos(a));  // along the circle
            const float rot[9] = {fy, -fx, 0, fx, fy, 0, 0, 0, 1};  // right, forward, up
            std::memcpy(p.rot, rot, sizeof(rot));
            std::vector<std::uint8_t> buf(net::kPoseSize);
            net::EncodePose(p, buf.data());
            send(now, std::move(buf), 0);
        }
        // Gear: the other side's boots, then none, switching every 5 s; sent every second like the mod does.
        if (boots_swap && !echo && have_gear && link.state() == net::State::connected && now >= next_gear) {
            next_gear = now + 1000;
            const bool bare = (now / 5000) % 2 == 1;
            net::Gear g = gear;
            g.flags = net::Gear::kHasBoots;
            if (bare) g.boots[1] = g.boots[2] = 0x48;  // the game's "no boots" type
            g.seq = ++gear_seq;
            if (bare != last_bare) std::printf("stand-in partner now wears %s\n", bare ? "no boots" : "your boots");
            last_bare = bare;
            std::vector<std::uint8_t> buf(net::kGearSize);
            net::EncodeGear(g, buf.data());
            send(now, std::move(buf), 0);
        }
        Sleep(5);
    }
    link.Stop();
    return 0;
}
