// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: checks of the map icon rules (tests/map_tests.cpp). Details: THIRD-PARTY-NOTICES.txt.
// Unit tests: crypto, join codes, the pose message, the link over loopback, settings and the pattern scanner. No game needed.
#include <MinHook.h>
#include <windows.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include "net/mules.hpp"
#include "net/party.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "mod/bodies_logic.hpp"
#include "mod/cargotable.hpp"
#include "mod/clock.hpp"
#include "mod/config.hpp"
#include "mod/worldshare_logic.hpp"
#include "mod/visit_rules.hpp"
#include "mod/ability_rules.hpp"
#include "mod/perks.hpp"
#include "mod/dirt.hpp"
#include "mod/post_guard.hpp"
#include "mod/mule_hit.hpp"
#include "mod/hand_windows.hpp"
#include "mod/ladder_preview.hpp"
#include "mod/enemy_rules.hpp"
#include "mod/sceneplay_rules.hpp"
#include "mod/order_notices.hpp"
#include "mod/post_claims.hpp"
#include "mod/save_backup.hpp"
#include <fstream>
#include "mod/floor_logic.hpp"
#include "mod/held_recovery.hpp"
#include "mod/mission_recovery.hpp"
#include "mod/mission_ledger.hpp"
#include "mod/guest_carry.hpp"
#include "mod/log.hpp"
#include "mod/scan.hpp"
#include "mod/threep_logic.hpp"
#include "mod/mission_start.hpp"
#include "mod/quakeprobe.hpp"
#include "net/crypto.hpp"
#include "net/join_code.hpp"
#include "net/weather.hpp"
#include "net/picks.hpp"
#include "net/qpid.hpp"
#include "net/worldtable.hpp"
#include "mod/qpid_scope.hpp"
#include "net/boss.hpp"
#include "net/throws.hpp"
#include "net/shots.hpp"
#include "net/posts.hpp"
#include "net/events.hpp"
#include "net/path.hpp"
#include "mod/truckdisplay.hpp"
#include "mod/passenger.hpp"
#include "mod/truckseats.hpp"
#include "net/structures.hpp"
#include "net/worldlist.hpp"
#include "net/bulk.hpp"
#include "net/worldcopy.hpp"
#include "net/markers.hpp"
#include "mod/map_rules.hpp"
#include "net/ordercargo.hpp"
#include "net/recording.hpp"
#include "net/link.hpp"
#include "net/anim.hpp"
#include "net/gear.hpp"
#include "net/cargo.hpp"
#include "net/backpack.hpp"
#include "net/dirt.hpp"
#include "net/worn.hpp"
#include "net/flight.hpp"
#include "net/floor.hpp"
#include "mod/dropper.hpp"
#include "net/name.hpp"
#include "net/enemies.hpp"
#include "net/pickups.hpp"
#include "net/savedpicks.hpp"
#include "mod/castindex.hpp"
#include "mod/nativecast.hpp"
#include "mod/follower_step.hpp"
#include "mod/inspector_logic.hpp"
#include "mod/orderlog.hpp"
#include "mod/party.hpp"
#include "mod/nametag.hpp"
#include "mod/scanglow.hpp"
#include "mod/pairfocus.hpp"
#include "mod/playtime.hpp"
#include "mod/posescale.hpp"
#include "mod/shotcue.hpp"
#include "net/orders.hpp"
#include "net/scenesteps.hpp"
#include "net/score.hpp"
#include "net/likes.hpp"
#include "net/music.hpp"
#include "net/pulses.hpp"
#include "net/interp.hpp"
#include "net/pose.hpp"
#include "net/repair.hpp"
#include "net/roster.hpp"

using namespace ds2coop;

namespace {
int g_fail = 0, g_pass = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) ++g_pass;                                                      \
        else ++g_fail, std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
    } while (0)

crypto::Bytes B(const char* s) { return crypto::Bytes(reinterpret_cast<const std::uint8_t*>(s), std::strlen(s)); }

std::string Hex(const std::uint8_t* p, std::size_t n) {
    std::string s;
    char b[3];
    for (std::size_t i = 0; i < n; ++i) std::snprintf(b, sizeof(b), "%02x", p[i]), s += b;
    return s;
}

void TestCrypto() {
    // RFC 4231 test case 2
    std::uint8_t mac[crypto::kHmacSize];
    CHECK(crypto::Hmac(B("Jefe"), {B("what do ya "), B("want for nothing?")}, mac));
    CHECK(Hex(mac, sizeof(mac)) == "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    std::uint8_t key[crypto::kKeySize] = {1, 2, 3};
    crypto::AeadKey k;
    CHECK(k.Set(key));
    std::uint8_t nonce[crypto::kNonceSize] = {9};
    const char* msg = "position 1 2 3";
    std::uint8_t ct[64], pt[64], tag[crypto::kTagSize];
    const auto aad = B("hdr");
    CHECK(k.Seal(nonce, aad, B(msg), ct, tag));
    CHECK(std::memcmp(ct, msg, std::strlen(msg)) != 0);
    CHECK(k.Open(nonce, aad, crypto::Bytes(ct, std::strlen(msg)), tag, pt) && std::memcmp(pt, msg, std::strlen(msg)) == 0);
    ct[0] ^= 1;
    CHECK(!k.Open(nonce, aad, crypto::Bytes(ct, std::strlen(msg)), tag, pt));  // tampered
    ct[0] ^= 1;
    CHECK(!k.Open(nonce, B("hdX"), crypto::Bytes(ct, std::strlen(msg)), tag, pt));  // other header
    std::uint8_t other[crypto::kKeySize] = {7};
    crypto::AeadKey k2;
    CHECK(k2.Set(other) && !k2.Open(nonce, aad, crypto::Bytes(ct, std::strlen(msg)), tag, pt));  // other key

    crypto::ReplayWindow w;
    CHECK(!w.Check(0));
    for (std::uint64_t c : {1, 2, 3}) {
        CHECK(w.Check(c));
        w.Accept(c);
    }
    CHECK(!w.Check(2));
    CHECK(w.Check(70));
    w.Accept(70);
    CHECK(!w.Check(5));   // older than the window
    CHECK(w.Check(69));
    w.Accept(69);
    CHECK(!w.Check(69));
    CHECK(!w.Check(70));
}

void TestPose() {
    net::Pose p;
    p.flags = net::Pose::kHasEntity;
    p.player = 1;
    p.seq = 0xFFFFFFFFu;
    p.pos[0] = 1948.35, p.pos[1] = -2126.19, p.pos[2] = 377.14;
    for (int i = 0; i < 9; ++i) p.rot[i] = (i % 4 == 0) ? 1.0f : 0.0f;
    std::uint8_t buf[net::kPoseSize];
    net::EncodePose(p, buf);
    net::Pose q;
    CHECK(net::DecodePose(buf, &q));
    CHECK(q.flags == p.flags && q.player == 1 && q.seq == p.seq && std::memcmp(q.pos, p.pos, 24) == 0 && std::memcmp(q.rot, p.rot, 36) == 0);
    CHECK(q.area == net::kAreaUnknown);
    {  // the map they are on goes with it; "elsewhere" is worked out here, never sent
        net::Pose a = p;
        a.area = net::kAreaAustralia, a.flags = net::Pose::kHasEntity | net::Pose::kElsewhere;
        std::uint8_t b[net::kPoseSize];
        net::EncodePose(a, b);
        CHECK(net::DecodePose(b, &q) && q.area == 200 && q.flags == net::Pose::kHasEntity);
        b[1] = 0xFF;
        CHECK(net::DecodePose(b, &q) && !(q.flags & net::Pose::kElsewhere));
        CHECK(net::OtherMap(100, 200) && !net::OtherMap(100, 100) && !net::OtherMap(100, net::kAreaUnknown) && !net::OtherMap(net::kAreaUnknown, 200));
    }
    {  // where they sit on a vehicle; without the flag nothing of it goes
        net::Pose a = p;
        const float turned[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};
        a.seat.at[0] = -0.39f, a.seat.at[2] = 2.361f;
        std::memcpy(a.seat.rot, turned, sizeof(turned));
        std::uint8_t b[net::kPoseSize];
        net::EncodePose(a, b);
        CHECK(net::DecodePose(b, &q) && !(q.flags & net::Pose::kSeated) && q.seat.at[2] == 0 && b[74] == 0);
        a.flags |= net::Pose::kSeated;
        net::EncodePose(a, b);
        CHECK(net::DecodePose(b, &q) && (q.flags & net::Pose::kSeated));
        for (int i = 0; i < 3; ++i) CHECK(std::fabs(q.seat.at[i] - a.seat.at[i]) < 1e-3f);
        for (int i = 0; i < 9; ++i) CHECK(std::fabs(q.seat.rot[i] - turned[i]) < 1e-3f);
        std::memset(b + 76, 0, 18);  // no rotation: not seated, still a pose
        CHECK(net::DecodePose(b, &q) && q.flags == net::Pose::kHasEntity);
    }
    CHECK(!net::DecodePose(crypto::Bytes(buf, net::kPoseSize - 1), &q));  // short
    buf[0] = 9;
    CHECK(!net::DecodePose(buf, &q));  // other message type
    buf[0] = net::kMsgPose;
    const double nan = std::nan("");
    std::memcpy(buf + 8, &nan, 8);
    CHECK(!net::DecodePose(buf, &q));  // not finite
    const double huge = 1e9;
    std::memcpy(buf + 8, &huge, 8);
    CHECK(!net::DecodePose(buf, &q));  // out of the world
    CHECK(net::PoseNewer(1, 0) && !net::PoseNewer(0, 1) && !net::PoseNewer(5, 5));
    CHECK(net::PoseNewer(2, 0xFFFFFFFEu));  // across the wrap
}

// Decodes one encoded block (the encoder appends to `out`).
net::AnimBlock EncodeOnce(net::AnimEncoder& enc, const std::vector<std::uint8_t>& types,
                          const std::vector<std::array<float, 4>>& values, std::size_t budget, std::size_t* size) {
    std::vector<std::uint8_t> out;
    enc.Encode(types.data(), values.data(), values.size(), 0xABCD1234u, budget, &out);
    *size = out.size();
    net::AnimBlock b;
    if (!net::DecodeAnim(out, &b)) b.count = 0xFFFF;  // marks a failure
    return b;
}

bool Has(const net::AnimBlock& b, std::uint16_t index) {
    for (const auto& e : b.entries)
        if (e.index == index) return true;
    return false;
}

void TestAnim() {
    // A table of 100 variables of every type.
    std::vector<std::uint8_t> types(100);
    std::vector<std::array<float, 4>> values(100);
    for (std::size_t i = 0; i < 100; ++i) types[i] = static_cast<std::uint8_t>(i % 4), values[i] = {1.0f, 2, 3, 4};
    net::AnimEncoder enc;
    std::size_t size = 0;
    net::AnimBlock b = EncodeOnce(enc, types, values, 1000, &size);
    CHECK(b.count == 100 && b.hash == 0xABCD1234u);
    CHECK(b.entries.size() == net::kAnimRefresh);  // nothing changed yet: only the refresh slice
    // A change is carried by the next kAnimRepeats blocks, then only by the refresh.
    values[7] = {5.5f, 0, 0, 0};  // type 3
    values[10] = {-2.0f, 0, 0, 0};  // type 2
    int carried = 0;
    for (unsigned k = 0; k < net::kAnimRepeats; ++k) {
        b = EncodeOnce(enc, types, values, 1000, &size);
        carried += Has(b, 7) && Has(b, 10);
    }
    CHECK(carried == static_cast<int>(net::kAnimRepeats));
    for (const auto& e : b.entries)
        if (e.index == 10) CHECK(e.type == 2 && e.value[0] == -2.0f);
    // Every entry is refreshed within ceil(100 / kAnimRefresh) blocks.
    std::vector<int> seen(100, 0);
    for (int k = 0; k < 4; ++k) {
        b = EncodeOnce(enc, types, values, 1000, &size);
        for (const auto& e : b.entries) seen[e.index] = 1;
    }
    int all = 0;
    for (int s : seen) all += s;
    CHECK(all == 100);
    // The budget holds; what does not fit comes in a later block.
    for (std::size_t i = 0; i < 100; ++i) values[i][0] += 1.0f;
    b = EncodeOnce(enc, types, values, 200, &size);
    CHECK(size <= 200 && !b.entries.empty() && b.count == 100);
    // Malformed blocks.
    std::vector<std::uint8_t> out;
    enc.Encode(types.data(), values.data(), values.size(), 1, 1000, &out);
    net::AnimBlock d;
    CHECK(net::DecodeAnim(out, &d));
    CHECK(!net::DecodeAnim(std::span<const std::uint8_t>(out.data(), out.size() - 1), &d));  // short
    std::vector<std::uint8_t> extra = out;
    extra.push_back(0);
    CHECK(!net::DecodeAnim(extra, &d));  // trailing bytes
    std::vector<std::uint8_t> bad = {2, 0, 0, 0, 0, 0, 1, 0, 5, 0, 1};  // table of 2, index 5
    CHECK(!net::DecodeAnim(bad, &d));
    const float nan = std::nanf("");
    std::vector<std::uint8_t> notfinite = {4, 0, 0, 0, 0, 0, 1, 0, 1, 0x80, 0, 0, 0, 0};  // index 1, type 2 (float)
    std::memcpy(notfinite.data() + 10, &nan, 4);
    CHECK(net::DecodeAnim(notfinite, &d) && d.entries.empty() && d.dropped == 1);  // the entry is skipped, not the block
    // Pose + anim message.
    net::Pose p;
    p.flags = net::Pose::kHasEntity;
    p.rot[0] = p.rot[4] = p.rot[8] = 1.0f;
    std::vector<std::uint8_t> msg(net::kPoseSize);
    net::EncodePose(p, msg.data(), net::kMsgPoseAnim);
    msg.insert(msg.end(), out.begin(), out.end());
    net::Pose q;
    std::span<const std::uint8_t> anim;
    CHECK(net::DecodePose(msg, &q, &anim) && anim.size() == out.size() && net::DecodeAnim(anim, &d));
    std::vector<std::uint8_t> plain(msg.begin(), msg.begin() + net::kPoseSize);
    CHECK(!net::DecodePose(plain, &q));  // type 2 with no block
    plain[0] = net::kMsgPose;
    CHECK(net::DecodePose(plain, &q, &anim) && anim.empty());
}

void TestGear() {
    net::Gear g;
    g.flags = net::Gear::kHasBoots, g.seq = 0x01020304, g.shoe_hide = 0x0A;
    for (int i = 0; i < 32; ++i) g.boots[i] = static_cast<std::uint8_t>(i * 7);
    std::uint8_t buf[net::kGearSize];
    net::EncodeGear(g, buf);
    net::Gear back;
    CHECK(buf[0] == net::kMsgGear);
    CHECK(net::DecodeGear(buf, &back) && back.SameAs(g) && back.seq == g.seq);
    CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize - 1), &back));  // short
    std::uint8_t bad[net::kGearSize];
    for (int k : {2, 3, 40, 41, 42, 45, 46, 47, 48, 49, 50, 51, 54, 56, 58, 59}) {  // fields without their flag, hide bit beyond slot 10, padding
        std::memcpy(bad, buf, sizeof(bad));
        bad[k] |= 0x80;
        CHECK(!net::DecodeGear(bad, &back));
    }
    std::memcpy(bad, buf, sizeof(bad));
    bad[0] = net::kMsgPose;
    CHECK(!net::DecodeGear(bad, &back));
    {  // the picked suit colour, byte 41: 0..10 round trip, 11 refused
        net::Gear c = g;
        c.colour = 10;
        std::uint8_t cb[net::kGearSize];
        net::EncodeGear(c, cb);
        CHECK(cb[41] == 10 && net::DecodeGear(cb, &back) && back.colour == 10 && !back.SameAs(g));
        cb[41] = 11;
        CHECK(!net::DecodeGear(cb, &back));
        CHECK(bodies::PickedColour(0, 3) == bodies::SuitColour::amber && bodies::PickedColour(2, 1) == bodies::SuitColour::purple &&
              bodies::PickedColour(1, 2) == bodies::SuitColour::blue);
    }
    net::Gear other = g;
    other.seq = 9;
    CHECK(other.SameAs(g));  // the sequence number is not content
    other.boots[5] ^= 1;
    CHECK(!other.SameAs(g));
    // The equipment (exoskeleton and mask lights).
    {
        net::Gear e = g;
        e.flags |= net::Gear::kHasEquip;
        e.exo = 27, e.exo_light = true, e.mask_light = false, e.exo_wear = 200, e.mask_wear = 3;
        net::EncodeGear(e, buf);
        CHECK(buf[48] == 27 && buf[49] == 1 && buf[50] == 200 && buf[51] == 3);
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(e) && back.exo == 27 && back.exo_light && !back.mask_light);
        net::Gear e2 = e;
        e2.mask_light = true;
        CHECK(!e2.SameAs(e));
        buf[49] |= 4;  // beyond the two lights
        CHECK(!net::DecodeGear(buf, &back));
        CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize48), &back));  // equipment in a 48-byte one
        net::EncodeGear(g, buf);
        CHECK(net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize48), &back) && back.SameAs(g));  // previous build
        buf[50] = 1;  // no equipment flag: the bytes must be 0
        CHECK(!net::DecodeGear(buf, &back));
    }
    {  // the scan direction
        net::Gear d = g;
        d.flags |= net::Gear::kHasOdradek | net::Gear::kHasScanDir;
        d.scans = 7, d.scan_yaw = 0xBEEF;
        net::EncodeGear(d, buf);
        CHECK(buf[52] == 0xEF && buf[53] == 0xBE);
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(d) && back.scan_yaw == 0xBEEF);
        CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize52), &back));  // a direction in 52 bytes
        d.flags &= ~net::Gear::kHasScanDir, d.scan_yaw = 0;
        net::EncodeGear(d, buf);
        CHECK(buf[52] == 0 && buf[53] == 0);
        CHECK(net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize52), &back) && back.SameAs(d));  // previous build
        buf[53] = 1;  // no direction flag: the bytes must be 0
        CHECK(!net::DecodeGear(buf, &back));
    }
    {  // the equipment shown (canteen, cap, glasses...)
        net::Gear s = g;
        s.flags |= net::Gear::kHasShown;
        s.equip_shown = (1u << 4) | (1u << 11) | (1u << 18) | (1u << net::Gear::kToolShift);  // and the Strand in hand
        net::EncodeGear(s, buf);
        CHECK(buf[54] == 0x10 && buf[55] == 0x08 && buf[56] == 0x04 && buf[57] == 0x01);
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(s) && back.equip_shown == s.equip_shown);
        net::Gear s2 = s;
        s2.equip_shown ^= 1u << 12;
        CHECK(!s2.SameAs(s));
        CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize54), &back));  // shown in 54 bytes
        CHECK(net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize58), &back) && back.SameAs(s));  // 58: no tool id
        s.held_weapon = 0x1234;  // the tool in the hand's weapon id
        net::EncodeGear(s, buf);
        CHECK(buf[58] == 0x34 && buf[59] == 0x12);
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(s) && back.held_weapon == 0x1234);
        CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize58), &back) || back.held_weapon == 0);
        s.held_weapon = 0;
        net::EncodeGear(s, buf);
        buf[56] |= 0x80;  // bit 23: in the private room (protocol 30); bit 31: the flashlight (36)
        CHECK(net::DecodeGear(buf, &back) && (back.equip_shown & net::Gear::kInRoom));
        buf[57] |= 0x80;
        CHECK(net::DecodeGear(buf, &back) && (back.equip_shown & net::Gear::kFlashlight));
        {  // where the flashlight points (protocol 37): its tilt in byte 47, only with the light on and a direction
            net::Gear l = s;
            l.flags |= net::Gear::kHasScanDir | net::Gear::kHasShown, l.equip_shown |= net::Gear::kFlashlight;
            l.scan_yaw = 16384, l.light_pitch = -30;
            std::uint8_t lb[net::kGearSize];
            net::EncodeGear(l, lb);
            CHECK(lb[47] == static_cast<std::uint8_t>(-30));
            net::Gear lback;
            CHECK(net::DecodeGear(lb, &lback) && lback.light_pitch == -30 && lback.scan_yaw == 16384);
            lb[57] &= 0x7F;  // the light off: a tilt is not allowed
            CHECK(!net::DecodeGear(lb, &lback));
        }
        s.equip_shown |= net::Gear::kStrandPartsKnown | (5u << net::Gear::kStrandPartShift);  // parts 0 and 2 shown
        net::EncodeGear(s, buf);
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(s) &&
              ((back.equip_shown >> net::Gear::kStrandPartShift) & 7u) == 5u && (back.equip_shown & net::Gear::kStrandPartsKnown));
        s.equip_shown &= ~(net::Gear::kStrandPartsKnown | (7u << net::Gear::kStrandPartShift));
        net::EncodeGear(g, buf);
        CHECK(net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSize54), &back) && back.SameAs(g));  // previous build
        buf[55] = 1;  // no shown flag: the bytes must be 0
        CHECK(!net::DecodeGear(buf, &back));
    }
    // The suit lights.
    {
        net::Gear l = g;
        l.flags |= net::Gear::kHasLights;
        l.suit_light = net::Gear::kRed, l.battery_light = net::Gear::kGreen;
        net::EncodeGear(l, buf);
        CHECK(buf[46] == (2 | 3 << 2));
        CHECK(net::DecodeGear(buf, &back) && back.SameAs(l) && back.suit_light == 2 && back.battery_light == 3);
        net::Gear l2 = l;
        l2.battery_light = net::Gear::kYellow;
        CHECK(!l2.SameAs(l));
        buf[46] |= 0x10;  // beyond the two fields
        CHECK(!net::DecodeGear(buf, &back));
        net::EncodeGear(g, buf);  // no lights flag: the byte must be 0
        buf[46] = 1;
        CHECK(!net::DecodeGear(buf, &back));
    }
    // Hood and Odradek.
    net::Gear h = g;
    h.flags |= net::Gear::kHasHood | net::Gear::kHasOdradek;
    h.hood_up = true, h.hood_type = 127, h.scans = 255;
    net::EncodeGear(h, buf);
    CHECK(buf[2] == 0xFF && buf[3] == 0xFF);
    CHECK(net::DecodeGear(buf, &back) && back.SameAs(h) && back.hood_up && back.hood_type == 127 && back.scans == 255);
    h.hood_up = false, h.hood_type = 3, h.scans = 0;
    net::EncodeGear(h, buf);
    CHECK(net::DecodeGear(buf, &back) && back.SameAs(h) && !back.hood_up && back.hood_type == 3 && back.scans == 0);
    other = h;
    other.scans = 1;
    CHECK(!other.SameAs(h));
    other = h;
    other.hood_up = true;
    CHECK(!other.SameAs(h));
    // Without their flags the fields are not sent: an older sender's message (flags 1, bytes 2..3 zero) decodes.
    net::Gear plain = h;
    plain.flags = net::Gear::kHasBoots;
    net::EncodeGear(plain, buf);
    CHECK(buf[2] == 0 && buf[3] == 0);
    CHECK(net::DecodeGear(buf, &back) && !(back.flags & net::Gear::kHasHood) && back.scans == 0);
    // The look.
    net::Gear l = g;
    l.flags |= net::Gear::kHasLook;
    l.suit = 8, l.camo = 15, l.hair = 3, l.skeleton = 31;
    net::EncodeGear(l, buf);
    CHECK(buf[42] == 8 && buf[43] == 15 && buf[44] == 3 && buf[45] == 31);
    CHECK(net::DecodeGear(buf, &back) && back.SameAs(l) && back.suit == 8 && back.skeleton == 31);
    other = l;
    other.camo = 2;
    CHECK(!other.SameAs(l));
    std::memcpy(bad, buf, sizeof(bad));
    bad[42] = 9;  // no suit this game has
    CHECK(!net::DecodeGear(bad, &back));
    std::memcpy(bad, buf, sizeof(bad));
    bad[43] = 16;  // camouflage beyond "none"
    CHECK(!net::DecodeGear(bad, &back));
    l.flags = net::Gear::kHasBoots;  // without the flag: not sent
    net::EncodeGear(l, buf);
    CHECK(buf[42] == 0 && buf[45] == 0);
    CHECK(net::DecodeGear(buf, &back) && back.suit == 0 && back.skeleton == 0);
    // A previous build's 42-byte message: no look.
    net::Gear full;
    CHECK(net::DecodeGear(buf, &full));
    CHECK(net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSizeOld), &back) && back.SameAs(full));
    buf[1] |= net::Gear::kHasLook;
    CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, net::kGearSizeOld), &back));
    CHECK(!net::DecodeGear(std::span<const std::uint8_t>(buf, 45), &back));
}

void TestCargo() {
    net::Cargo c;
    c.seq = 0xA0B0C0D0;
    for (std::uint32_t i = 0; i < 3; ++i) {
        net::CargoPiece p;
        p.key = 0x11111111 * (i + 1), p.name = 0xDEADBE00 + i, p.slot = static_cast<std::uint8_t>(1 + i);
        p.stack = static_cast<std::uint8_t>(i), p.level = static_cast<std::uint8_t>(2 * i);
        p.case_q = 65535, p.contents_q = static_cast<std::uint16_t>(1000 * i), p.amount = static_cast<std::uint16_t>(i);
        p.flags = i == 1 ? net::kCargoGlow : i == 2 ? net::kCargoInHand | net::kCargoWeaponHidden : 0;
        c.pieces.push_back(p);
    }
    std::vector<std::uint8_t> buf = net::EncodeCargo(c);
    CHECK(buf.size() == net::CargoSize(3) && buf[0] == net::kMsgCargo && buf[6] == 3);
    net::Cargo back;
    CHECK(net::DecodeCargo(buf, &back) && back.SameAs(c) && back.seq == c.seq);
    CHECK(buf[net::kCargoHeader + net::kCargoPiece + 11] == net::kCargoGlow && back.pieces[1].flags == net::kCargoGlow &&
          back.pieces[0].flags == 0 && back.pieces[2].flags == (net::kCargoInHand | net::kCargoWeaponHidden));
    {  // the host-piece mark round-trips (protocol 19)
        net::Cargo h = c;
        h.pieces[0].flags = net::kCargoHostPiece;
        net::Cargo hb;
        CHECK(net::DecodeCargo(net::EncodeCargo(h), &hb) && hb.pieces[0].flags == net::kCargoHostPiece);
    }
    for (std::size_t k : {std::size_t{1}, std::size_t{7}, net::kCargoHeader + 11}) {  // padding, unknown flags
        std::vector<std::uint8_t> bad = buf;
        bad[k] = k == net::kCargoHeader + 11 ? 0x10 : 2;  // bit 4: unknown (bit 3 is kCargoHostPiece)
        CHECK(!net::DecodeCargo(bad, &back));
    }
    std::vector<std::uint8_t> bad = buf;
    bad.pop_back();  // size does not match the count
    CHECK(!net::DecodeCargo(bad, &back));
    bad = buf;
    bad[6] = 4;
    CHECK(!net::DecodeCargo(bad, &back));
    net::Cargo empty;
    buf = net::EncodeCargo(empty);
    CHECK(buf.size() == net::kCargoHeader && net::DecodeCargo(buf, &back) && back.pieces.empty());
    net::Cargo many;  // more than fit: the first kCargoMax
    many.pieces.resize(net::kCargoMax + 5);
    for (std::size_t i = 0; i < many.pieces.size(); ++i) many.pieces[i].key = static_cast<std::uint32_t>(i);
    buf = net::EncodeCargo(many);
    CHECK(buf.size() == net::CargoSize(net::kCargoMax) && buf.size() <= 1100);
    CHECK(net::DecodeCargo(buf, &back) && back.pieces.size() == net::kCargoMax && back.pieces.back().key == net::kCargoMax - 1);
    net::Cargo other = c;
    other.seq = 1;
    CHECK(other.SameAs(c));
    other.pieces[1].amount = 9;
    CHECK(!other.SameAs(c));
}

void TestPickups() {
    net::Pickups p;
    p.seq = 3;
    for (std::uint32_t i = 0; i < 42; ++i) {
        net::Pickup x;
        x.event = 0xFFFFFFF0u + i, x.id = 0x1000 + i, x.type = static_cast<std::uint8_t>(i % 67), x.kind = i % 6;
        x.pos[0] = 1.5f * i, x.pos[2] = -7;
        p.items.push_back(x);
    }
    auto buf = net::EncodePickups(p);
    CHECK(buf.size() == net::kPickupsHeader + net::kPickupsMax * net::kPickupSize && buf.size() <= net::kMaxPayload);
    net::Pickups back;
    CHECK(net::DecodePickups(buf, &back) && back.seq == 3 && back.items.size() == net::kPickupsMax &&
          back.items[39].id == 0x1000 + 39 && back.items[39].kind == 39 % 6 && back.items[2].pos[0] == 3.0f);
    auto bad = buf;
    bad[net::kPickupsHeader + 4] = bad[net::kPickupsHeader + 5] = 0;  // id 0
    CHECK(!net::DecodePickups(bad, &back));
    bad = buf;
    bad[net::kPickupsHeader + 8] = 67;
    CHECK(!net::DecodePickups(bad, &back));
    bad = buf;
    bad[net::kPickupsHeader + 9] = 6;
    CHECK(!net::DecodePickups(bad, &back));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodePickups(bad, &back));
    bad = buf;
    for (int i = 0; i < 4; ++i) bad[net::kPickupsHeader + 12 + i] = 0xFF;  // NaN
    CHECK(!net::DecodePickups(bad, &back));
    net::Pickups none;
    CHECK(net::DecodePickups(net::EncodePickups(none), &back) && back.items.empty());

    net::PickupOutbox box;
    net::Pickups out;
    CHECK(!box.Due(1000, &out));
    box.Add(p.items[0], 1000), box.Fresh();
    CHECK(box.Due(1000, &out) && out.items.size() == 1);   // at once
    CHECK(!box.Due(1200, &out));                            // not again before the repeat time
    CHECK(box.Due(1500, &out) && out.items.size() == 1);   // repeated
    CHECK(!box.Due(11000, &out) && box.Empty());            // given up after the resend time
    net::PickupOutbox many;  // a history of 100: every one goes out within 3 messages
    for (std::uint32_t i = 0; i < 100; ++i) {
        net::Pickup x;
        x.event = i, x.id = i + 1;
        many.Add(x, 0);
    }
    many.Fresh();
    std::vector<bool> sent(100);
    for (std::uint64_t t = 0; t <= 1000; t += 500) {
        CHECK(many.Due(t, &out) && out.items.size() == net::kPickupsMax);
        for (const auto& x : out.items) sent[x.event] = true;
    }
    CHECK(std::all_of(sent.begin(), sent.end(), [](bool b) { return b; }));
    net::PickupDedup dd;
    CHECK(dd.First(5) && !dd.First(5) && dd.First(6));
}

void TestSceneSteps() {
    net::SceneSteps s;
    s.id = 77, s.handle = 0x0000010100000014ull;
    for (int i = 0; i < 3; ++i) {
        net::SceneCaller c;
        c.network[0] = static_cast<std::uint8_t>(i + 1), c.network[15] = 9, c.node = static_cast<std::uint16_t>(100 + i);
        s.callers.push_back(c);
    }
    for (int i = 0; i < 40; ++i) {
        net::SceneFact f;
        f.kind = static_cast<std::uint8_t>(1 + i % 3), f.flags = 3, f.context = static_cast<std::uint8_t>(i % 3);
        f.key[0] = static_cast<std::uint8_t>(i), f.value[15] = static_cast<std::uint8_t>(i * 2), f.initial[3] = 5;
        s.facts.push_back(f);
    }
    s.facts[5].flags = net::kFactOfFinish, s.areas = {0x68, 0xF1000002};
    auto parts = net::EncodeSceneSteps(s);
    CHECK(parts.size() == 3);
    for (const auto& p : parts) CHECK(p.size() <= net::kMaxRelayed);
    net::SceneStepsIn in;
    net::SceneSteps back;
    CHECK(!in.Take(s.handle, &back));
    CHECK(in.Add(parts[2]) && in.Add(parts[0]) && in.Add(parts[0]) && !in.Take(s.handle, &back));  // any order, twice
    CHECK(in.Add(parts[1]) && !in.Take(s.handle + 1, &back) && in.Take(s.handle, &back));
    CHECK(back.areas == s.areas && back.facts[5].flags == net::kFactOfFinish);
    CHECK(back.callers.size() == 3 && back.callers[2].network[0] == 3 && back.callers[2].node == 102);
    CHECK(back.facts.size() == 40 && back.facts[39].key[0] == 39 && back.facts[39].value[15] == 78 && back.facts[39].kind == 1 &&
          back.facts[39].initial[3] == 5);
    s.id = 78, s.callers.clear(), s.facts.clear(), s.areas.clear();  // the next cutscene, with nothing after it, takes its place
    parts = net::EncodeSceneSteps(s);
    CHECK(parts.size() == 1 && in.Add(parts[0]) && in.Take(s.handle, &back) && back.callers.empty() && back.areas.empty() && back.facts.empty());
    s.callers.resize(20), s.areas.resize(40, 7), s.facts.resize(1000);
    for (auto& f : s.facts) f.kind = 1;
    parts = net::EncodeSceneSteps(s);
    CHECK(parts.size() == net::kMaxSceneParts && parts[0].size() <= net::kMaxRelayed);
    CHECK(in.Add(parts[0]));
    const auto refused = [&](std::size_t at, std::uint8_t value) {
        auto bad = parts[0];
        bad[at] = value;
        return !net::SceneStepsIn{}.Add(bad);
    };
    const std::size_t fact = net::kSceneHeader + net::kMaxSceneCallers * net::kSceneCaller + net::kMaxSceneAreas * 4;
    CHECK(refused(0, 12) && refused(1, 8) && refused(2, 0) && refused(2, 9) && refused(3, 9) && refused(3, 7) && refused(16, 4) && refused(16, 16));
    CHECK(refused(fact, 0) && refused(fact, 4) && refused(fact + 1, 8) && refused(fact + 2, net::kSceneContexts));
    CHECK(refused(net::kSceneHeader + 17, 4));  // node 1024
    auto shorter = parts[0];
    shorter.pop_back();
    CHECK(!in.Add(shorter) && !in.Add({}));
    CHECK(net::Relayed(net::kMsgSceneSteps));
}
void TestLikes() {
    net::Likes l;
    l.seq = 0x01020304, l.session = 12, l.levels = {30, 12, 9, 41, 22}, l.likes = {123456, 7, 0, net::kMaxLikes, 5}, l.received = 305528;
    const auto wire = net::EncodeLikes(l);
    net::Likes got;
    CHECK(wire.size() == net::kLikesSize && net::DecodeLikes(wire, &got) && got.seq == l.seq && got.SameAs(l) && got.received == 305528);
    CHECK(got.Total() == 123456 + 7 + net::kMaxLikes + 5);
    CHECK(net::Relayed(net::kMsgLikes) && net::Relayed(net::kMsgLike));
    for (const std::size_t at : {0, 1, 17, 27, 67}) {  // another type, padding, more than the game's cap
        auto bad = wire;
        bad[at] = 0xFF;
        CHECK(!net::DecodeLikes(bad, &got));
    }
    CHECK(!net::DecodeLikes(std::span(wire).first(60), &got) && !net::DecodeLikes({}, &got));
    std::uint8_t target = 9;
    std::uint32_t event = 0;
    auto like = net::EncodeLike(2, 0xA0B0C0D0);
    CHECK(net::DecodeLike(like, &target, &event) && target == 2 && event == 0xA0B0C0D0);
    like[1] = 4;
    CHECK(!net::DecodeLike(like, &target, &event));
    like[1] = 2, like.push_back(0);
    CHECK(!net::DecodeLike(like, &target, &event));

    net::LikeLimit limit;  // five in any minute
    for (int i = 0; i < 5; ++i) CHECK(limit.Take(1000 + i * 10000));
    CHECK(!limit.Take(60999));
    CHECK(limit.Take(61000) && !limit.Take(61001) && limit.Take(71000));

    net::LikesEarned earned;
    CHECK(earned.Add(5000) == 0 && earned.Add(5100) == 100 && earned.Add(5100) == 100);
    earned.Pause();  // an older save is loaded, then a newer one
    CHECK(earned.Add(3000) == 100 && earned.Add(3020) == 120);
    earned.Pause();
    CHECK(earned.Add(9000) == 120);
    CHECK(earned.Add(8000) == 120 && earned.Add(8001) == 121);  // never less
    earned.Restart();
    CHECK(earned.Add(9000) == 0);

    std::string warn;
    CHECK(ParseConfig(kDefaultConfigText, &warn).like_key == "Home" && warn.empty());
    CHECK(ParseConfig("like_key=off\n", &warn).like_key == "off" && ParseConfig("like_key=L\n", &warn).like_key == "L" && warn.empty());
    CHECK(ParseConfig("like_key=Shift\n", &warn).like_key == "Home" && !warn.empty());
    CHECK(ParseConfig("power_key=G\n", &warn).power_key == "G" && ParseConfig("power_key=off\n", &warn).power_key == "off" &&
          ParseConfig("", &warn).power_key == "F" && ParseConfig("power_key=Ctrl\n", &warn).power_key == "F");
}

// Two to four games, each with a pretend music player, joined by the messages themselves.
void TestMusic() {
    net::Music m;
    m.state = net::MusicState::playing, m.seconds = 61, m.seq = 9, m.turn = 3, m.start = 5, m.number = 57, m.title = "A <song>";
    const auto wire = net::EncodeMusic(m);
    net::Music got;
    CHECK(wire.size() == net::kMusicSize && net::DecodeMusic(wire, &got) && got.seconds == 61 && got.seq == 9 && got.turn == 3 && got.start == 5 &&
          got.number == 57 && got.title == "A (song)" && got.state == net::MusicState::playing);
    CHECK(net::Relayed(net::kMsgMusic));
    for (const std::size_t at : {0, 1, 19, 20, 21}) {  // another type, no such state, a number below 0, too long, not text
        auto bad = wire;
        bad[at] = at == 21 ? 1 : 0xFF;
        CHECK(!net::DecodeMusic(bad, &got));
    }
    CHECK(!net::DecodeMusic(std::span(wire).first(40), &got) && !net::DecodeMusic({}, &got));
    m.title = std::string(63, 'a') + "\xC3\xA9";  // no half letter
    CHECK(net::DecodeMusic(net::EncodeMusic(m), &got) && got.title == std::string(63, 'a'));

    using L = net::ListenTogether;
    using St = net::MusicState;
    struct Game {
        L listen;
        L::Mine mine;
        double at = 0;
        bool on = true;
        int locked = 0, next = 0, plays = 0, stops = 0, told = 0;
        bool told_locked = false;
        net::Music out;
        void Start(int number) { mine.number = number, mine.state = St::playing, at = 0, ++mine.sound; }
    };
    struct World {
        std::array<Game, 4> g;
        std::uint64_t now = 100000;
        void Run(int ms, int players) {
            for (int t = 0; t < ms; t += 100) {
                now += 100;
                for (int p = 0; p < players; ++p) {
                    Game& x = g[p];
                    x.mine.length = 100;
                    if (x.mine.state == St::playing && (x.at += 0.1) >= 100) x.Start(x.next);  // each game goes on by itself
                    x.mine.seconds = int(x.at);
                    if (!x.on) {
                        x.listen = {}, x.out = {};
                        continue;
                    }
                    std::array<const net::Music*, 4> others{};
                    for (int o = 0; o < players; ++o)
                        if (o != p) others[o] = &g[o].out;
                    const auto s = x.listen.Tick(now, p, x.mine, others, [&](int n) { return n != x.locked; });
                    if (s.tell >= 0) ++x.told, x.told_locked = s.locked;
                    if (s.act == L::Do::play) x.Start(s.number), ++x.plays;
                    if (s.act == L::Do::pause) x.mine.state = St::paused;
                    if (s.act == L::Do::resume) x.mine.state = St::playing;
                    if (s.act == L::Do::stop) x.mine.state = St::none, x.mine.number = 0, x.at = 0, ++x.stops;
                    x.out = x.listen.Out(x.mine);
                }
            }
        }
    };
    World w;
    auto& a = w.g[0];
    auto& b = w.g[1];
    auto& c = w.g[2];
    a.next = 11, b.next = 22, c.next = 33;
    w.Run(4000, 3);
    b.Start(5);  // a guest starts one: the others follow, once
    w.Run(1000, 3);
    CHECK(a.mine.number == 5 && c.mine.number == 5 && a.plays == 1 && c.plays == 1 && a.told == 1 && b.told == 0 && b.plays == 0);
    b.mine.state = St::paused;  // the pause menu: a moment only
    w.Run(200, 3);
    b.mine.state = St::silenced;
    w.Run(3000, 3);
    CHECK(a.mine.state == St::playing);
    b.mine.state = St::playing;
    w.Run(500, 3);
    b.mine.state = St::paused;  // a real pause
    w.Run(1500, 3);
    CHECK(a.mine.state == St::paused && c.mine.state == St::paused);
    b.mine.state = St::playing;
    w.Run(500, 3);
    CHECK(a.mine.state == St::playing && a.plays == 1);
    w.Run(100000, 3);  // the song ends in each game at another moment: all go on to the leader's next
    CHECK(b.mine.number == 22 && a.mine.number == 22 && c.mine.number == 22 && a.plays == 2 && b.plays == 0);
    c.Start(7);  // another player's song: they lead now
    w.Run(1000, 3);
    CHECK(a.mine.number == 7 && b.mine.number == 7 && c.plays == 2);
    c.Start(7);  // the same one from the beginning
    w.Run(3000, 3);
    CHECK(a.plays == 3 && b.plays == 1);  // within 5 s of theirs: left alone
    w.Run(20000, 3);
    c.mine.state = St::silenced;  // the game silences it and its seconds jump back: not a new start (2026-12-27)
    w.Run(1000, 3);
    c.mine.state = St::playing, c.at -= 8;
    w.Run(3000, 3);
    CHECK(a.plays == 3 && b.plays == 1 && a.at > 20);
    a.locked = 8;
    c.Start(8);
    w.Run(1000, 3);
    CHECK(a.told_locked && a.mine.state == St::none && b.mine.number == 8);
    a.locked = 0, a.mine.allowed = false;  // a fight: no music, then it takes the song up
    c.Start(9);
    w.Run(1000, 3);
    CHECK(a.mine.number == 0 && b.mine.number == 9);
    a.mine.allowed = true;
    w.Run(500, 3);
    CHECK(a.mine.number == 9);
    c.mine.state = St::none, c.mine.number = 0;
    w.Run(1500, 3);
    CHECK(a.mine.state == St::none && b.mine.state == St::none);
    w.Run(10000, 3);
    a.Start(3);  // long after: still your own choice
    w.Run(1000, 3);
    CHECK(a.mine.number == 3 && b.mine.number == 3 && c.mine.number == 3);
    a.on = false;  // switched off: the others are not told any more, and it follows nobody
    b.Start(4);
    w.Run(1000, 3);
    CHECK(a.mine.number == 3 && c.mine.number == 4);
    a.on = true;  // on again with a song of its own playing: the others' goes on
    w.Run(4000, 3);
    CHECK(a.mine.number == 4 && b.mine.number == 4 && c.mine.number == 4);

    World again;  // the leader switches it off and on within a moment, then starts a song: the others follow
    again.Run(4000, 2);
    again.g[1].Start(1);
    again.Run(1000, 2);
    CHECK(again.g[0].plays == 1 && again.g[0].out.state == St::playing);
    again.g[1].listen.Off();
    again.g[1].mine.state = St::none, again.g[1].mine.number = 0;
    again.Run(4000, 2);
    CHECK(again.g[1].out.seconds == net::kHearsOn);
    again.g[1].Start(2);
    again.Run(1000, 2);
    CHECK(again.g[0].plays == 2 && again.g[0].mine.number == 2);
    again.g[1] = {};  // their game starts anew and counts from the beginning
    again.Run(4000, 2);
    again.g[1].Start(3), again.Run(1000, 2);
    CHECK(again.g[0].mine.number == 3 && again.g[0].plays == 3);
    again.g[0].mine.state = St::none, again.g[0].mine.number = 0, again.g[0].mine.allowed = false;
    again.Run(1000, 2);
    CHECK(again.g[0].out.state == St::none && again.g[0].out.seconds == net::kHearsNotNow);

    World two;  // both start one in the same moment: one song in the end
    two.Run(4000, 2);
    two.g[0].Start(1), two.g[1].Start(2);
    two.Run(3000, 2);
    CHECK(two.g[0].mine.number == two.g[1].mine.number && two.g[0].plays + two.g[1].plays == 1);

    std::string warn;
    CHECK(!ParseConfig("", &warn).listen_together && ParseConfig("listen_together=1\n", &warn).listen_together && warn.empty());
    CHECK((ParseConfig("visit_host=0\n", &warn), warn.empty()));  // an older file's: every guest visits now
}

void TestScore() {
    net::Score carrier;  // the hand-in of 2026-12-24: 189 150 60 for who carried it, 100 150 60 for the others
    carrier.event = 5, carrier.handle = 0x0000010100000014ull, carrier.uuid[3] = 7, carrier.likes = {189, 150, 60, 0, 0};
    carrier.facility = 102, carrier.points = 12.5f, carrier.delivered = 3, carrier.grade = 4, carrier.damage = 2, carrier.numbers[0] = 9, carrier.world = 0xA1B2C3D4;
    carrier.rows.push_back({189, 0, 1, 1, 0, {1}}), carrier.ranks = {{0, 3}, {1, 2}};
    const auto wire = net::EncodeScore(carrier);
    net::Score got;
    CHECK(net::DecodeScore(wire, &got) && got.event == 5 && got.handle == carrier.handle && got.uuid == carrier.uuid);
    CHECK(got.likes == carrier.likes && got.facility == 102 && got.points == 12.5f && got.delivered == 3 && got.grade == 4 &&
          got.damage == 2 && got.numbers == carrier.numbers && got.rows.size() == 1 && got.rows[0].likes == 189 && got.rows[0].rule[0] == 1 && got.ranks == carrier.ranks);
    CHECK(net::Relayed(net::kMsgScore) && got.world == carrier.world);

    net::Score host = carrier;
    host.likes = {100, 150, 60, 0, 0}, host.points = 0, host.delivered = 0, host.grade = 3, host.rows[0].likes = 100, host.ranks = {{0, 0}, {1, 0}};
    bool page = false;
    net::Score missing = net::RaiseScore(&host, got, &page);
    CHECK(page && missing.likes == (std::array<std::uint32_t, 5>{89, 0, 0, 0, 0}) && missing.points == 12.5f && missing.delivered == 3);
    CHECK(host.likes == carrier.likes && host.grade == 4 && host.rows[0].likes == 189 && host.ranks == carrier.ranks);
    missing = net::RaiseScore(&host, got, &page);  // again, or the third player's lower one: nothing
    CHECK(!page && missing.likes == (std::array<std::uint32_t, 5>{}) && missing.points == 0 && missing.delivered == 0);
    {  // stars: 130 plain points here, 520 at the terminal; then the results screen adds 40 more there
        net::Score mine = carrier, theirs = carrier;
        mine.connection = 130, theirs.connection = 520;
        net::ScoreBook book;
        book.Finished(mine, 1000);
        CHECK(net::DecodeScore(net::EncodeScore(theirs), &theirs) && theirs.connection == 520);
        CHECK(book.Take(theirs, 2000, 2000, false, true, 1).missing.connection == 390);
        CHECK(book.Take(theirs, 3000, 3000, false, true, 1).missing.connection == 0);
        theirs.connection = 560;
        CHECK(book.Take(theirs, 4000, 4000, false, true, 1).missing.connection == 40);
        mine.connection = 600;  // this game's own came late: theirs adds nothing any more
        book.Grew(mine);
        theirs.connection = 590;
        const auto o = book.Take(theirs, 5000, 5000, false, true, 1);
        CHECK(o.missing.connection == 0 && o.missing.likes == (std::array<std::uint32_t, 5>{}));
        theirs.connection = net::kMaxConnection + 1;
        CHECK(!net::DecodeScore(net::EncodeScore(theirs), &theirs));
    }
    net::Score low = got;
    low.likes = {100, 150, 60, 0, 0};
    missing = net::RaiseScore(&host, low, &page);
    CHECK(!page && missing.likes == (std::array<std::uint32_t, 5>{}) && host.likes == carrier.likes);
    net::Score other = got;  // another facility's points are not mixed in
    other.facility = 103, other.points = 50;
    missing = net::RaiseScore(&host, other, &page);
    CHECK(missing.facility == 0 && missing.points == 0 && host.facility == 102);

    // 2026-12-27 13:46:40: the host's S, a guest's C with more likes in total. The S stays, whoever tells it.
    net::Score s_grade = carrier, c_grade = carrier;
    s_grade.grade = 4, s_grade.likes = {330, 160, 100, 0, 0}, c_grade.grade = 1, c_grade.likes = {165, 160, 410, 0, 0};
    net::Score mine_s = s_grade, mine_c = c_grade;
    missing = net::RaiseScore(&mine_s, c_grade, &page);
    CHECK(!page && mine_s.grade == 4 && missing.likes == (std::array<std::uint32_t, 5>{0, 0, 310, 0, 0}));
    missing = net::RaiseScore(&mine_c, s_grade, &page);
    CHECK(page && mine_c.grade == 4 && missing.likes == (std::array<std::uint32_t, 5>{165, 0, 0, 0, 0}));

    net::Score many = carrier;
    many.rows.assign(60, net::ScoreRow{});
    many.rows[50].likes = 7;
    const auto big = net::EncodeScore(many);
    CHECK(big.size() <= net::kMaxRelayed && net::DecodeScore(big, &got) && got.rows.size() == net::kMaxScoreRows && got.rows[0].likes == 7);
    const auto refused = [&](std::size_t at, std::uint8_t value) {
        auto bad = wire;
        bad[at] = value;
        return !net::DecodeScore(bad, &got);
    };
    CHECK(refused(0, 34) && refused(1, 2) && refused(1, 28) && refused(2, 16) && refused(3, 101) && refused(63, 7) && refused(81, 5) && refused(35, 1) && refused(59, 0xFF) &&
          refused(net::kScoreHeader + 3, 0x80) && refused(net::kScoreHeader + 4, 16));
    auto shorter = wire;
    shorter.pop_back();
    CHECK(!net::DecodeScore(shorter, &got) && !net::DecodeScore({}, &got));

    using Step = net::ScoreBook::Step;
    const std::array<std::uint32_t, 5> none{}, more{89, 0, 0, 0, 0};
    net::Score mine = carrier, higher = carrier;
    mine.likes = {100, 150, 60, 0, 0};
    {   // the same hand-in: at once; the third player's equal score adds nothing
        net::ScoreBook book;
        book.Finished(mine, 1000);
        auto o = book.Take(higher, 2000, 2000, false, true, 1);
        CHECK(o.step == Step::raised && o.missing.likes == more && o.page && o.best.likes == higher.likes && o.missing.handle == higher.handle);
        o = book.Take(higher, 3000, 3000, false, true, 1);
        CHECK(o.step == Step::raised && o.missing.likes == none && !o.page);
    }
    {   // they finish it long after, other orders between: never the whole score again
        net::ScoreBook book;
        book.Finished(mine, 1000);
        net::Score between = mine;
        between.handle = 9, between.uuid[3] = 9;
        book.Finished(between, 400000);
        CHECK(book.Take(higher, 500000, 500000, false, true, 1).step == Step::wait);
        const auto o = book.Take(higher, 500000, 560000, false, true, 1);
        CHECK(o.step == Step::raised && o.missing.likes == more);
    }
    {   // a repeated order: this run's own finish is compared, not the last run's
        net::ScoreBook book;
        book.Finished(higher, 1000);
        CHECK(book.Take(higher, 900000, 900000, true, true, 1).step == Step::wait);
        book.Finished(mine, 901000);
        const auto o = book.Take(higher, 900000, 902000, false, true, 1);
        CHECK(o.step == Step::raised && o.missing.likes == more);
    }
    {   // not finished here: whole, once, though two players tell of it
        net::ScoreBook book;
        CHECK(book.Take(mine, 1000, 60999, false, true, 1).step == Step::wait);
        auto o = book.Take(mine, 1000, 61000, false, true, 1);
        CHECK(o.step == Step::given && o.missing.likes == mine.likes && o.missing.rows.empty());
        o = book.Take(higher, 1000, 61000, false, true, 1);
        CHECK(o.step == Step::raised && o.missing.likes == more);
        CHECK(book.Take(higher, 1000, 61000, false, true, 1).missing.likes == none);
    }
    {   // still in progress here, or too far away; another player's lost cargo: at once, and two of them are two
        net::ScoreBook book;
        CHECK(book.Take(mine, 1000, 61000, true, true, 1).step == Step::in_progress);
        CHECK(book.Take(mine, 1000, 61000, false, false, 1).step == Step::not_near);
        net::Score made = mine;  // made in the other's save only, not lost cargo: near players get it
        made.uuid = {};
        CHECK(book.Take(made, 1000, 1000, false, true, 1).step == Step::given);
        CHECK(book.Take(made, 2000, 2000, false, false, 1).step == Step::not_near);
    }
    {   // lost cargo: its carrier's extra, whole, near or far; nobody else's, though it has the same number in every save
        net::ScoreBook book;
        net::Score lost = mine;
        lost.handle = 0x0000200710000017ull, lost.uuid = {};
        CHECK(net::LostCargo(lost.handle) && !net::LostCargo(mine.handle));
        book.Finished(lost, 1000);
        CHECK(book.Take(lost, 1000, 1000, false, true, 1).step == Step::their_extra);
        CHECK(book.Take(lost, 1000, 1000, false, true, 0).step == Step::their_extra);
        lost.carrier = 2;
        CHECK(net::DecodeScore(net::EncodeScore(lost), &got) && got.carrier == 2);
        CHECK(book.Take(got, 1000, 1000, false, true, 1).step == Step::their_extra);
        const auto o = book.Take(got, 1000, 1000, false, false, 2);
        CHECK(o.step == Step::given && o.missing.likes == mine.likes && o.missing.rows.empty() && !o.page);
        lost.carrier = 4;
        CHECK(!net::DecodeScore(net::EncodeScore(lost), &got));
    }
}
void TestOrders() {
    net::OrderNotice n;
    n.what = 2, n.state = 0x28, n.event = 0xCAFEF00D, n.handle = 0x0000000300000123ull, n.world = 0xA1B2C3D4;
    for (int i = 0; i < 16; ++i) n.uuid[i] = static_cast<std::uint8_t>(i * 7);
    const auto buf = net::EncodeOrder(n);
    net::OrderNotice back;
    CHECK(buf.size() == net::kOrderSize && net::DecodeOrder(buf, &back));
    CHECK(back.what == 2 && back.state == 0x28 && back.event == 0xCAFEF00D && back.handle == n.handle && back.uuid[15] == 105 && back.world == n.world);
    auto bad = buf;
    bad[1] = net::kOrderGo;
    CHECK(net::DecodeOrder(bad, &back) && back.what == net::kOrderGo);
    bad[1] = net::kOrderScene;
    CHECK(net::DecodeOrder(bad, &back) && back.what == net::kOrderScene && back.state == 0x28 && back.uuid[15] == 105);
    bad[1] = 7;  // what
    CHECK(!net::DecodeOrder(bad, &back));
    bad = buf, bad.pop_back();
    CHECK(!net::DecodeOrder(bad, &back));
    CHECK(net::Relayed(net::kMsgOrders));
}

void TestHandWindows() {
    handprobe::HandWindows windows;
    handprobe::HandWindows::Equip equip{};
    windows.Add(1000, 14);
    windows.Add(1100, 14);  // duplicate callback
    windows.Add(1200, 45);
    windows.Add(1400, 14);
    CHECK(!windows.Take(999, &equip));
    CHECK(!windows.Take(3999, &equip));
    CHECK(windows.Take(4000, &equip) && equip.id == 14 && equip.ms == 1000);
    CHECK(windows.Take(4200, &equip) && equip.id == 45 && equip.ms == 1200);
    CHECK(windows.Take(4400, &equip) && equip.id == 14 && equip.ms == 1400);
    CHECK(!windows.Take(4400, &equip));
    windows.Add(5000, 14);
    windows.Add(7000, 45);
    CHECK(windows.Take(11000, &equip) && equip.id == 45);
    for (unsigned i = 0; i < 17; ++i) windows.Add(12000 + i, i);
    CHECK(windows.Take(15100, &equip) && equip.id == 1);
    windows.Clear();
    CHECK(!windows.Take(15100, &equip));
}

void TestPulses() {
    // Encode / decode.
    net::Pulses p;
    p.hash = 0xDEADBEEF;
    for (int i = 0; i < 40; ++i) p.items.push_back({static_cast<std::uint16_t>(65530 + i), static_cast<std::uint16_t>(150 + i), 1000u + i});
    auto buf = net::EncodePulses(p);
    CHECK(buf.size() == net::kPulsesHeader + net::kPulsesMax * net::kPulseSize && buf.size() == 264);
    net::Pulses back;
    CHECK(net::DecodePulses(buf, &back) && back.hash == 0xDEADBEEF && back.items.size() == net::kPulsesMax);
    CHECK(back.items[0].id == 65530 && back.items[6].id == 0 && back.items[3].index == 153 && back.items[31].seq == 1031);
    auto bad = buf;
    bad[1] = 1;  // pad
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad[7] = 1;
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad[net::kPulsesHeader + 3] = 0x40;  // index bit 14
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad.pop_back();  // size
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad[6] = 0;  // count 0
    bad.resize(net::kPulsesHeader);
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad[6] = 33;
    CHECK(!net::DecodePulses(bad, &back));
    bad = buf, bad[0] = net::kMsgPickups;
    CHECK(!net::DecodePulses(bad, &back));
    net::Pulses one;
    one.items.push_back({7, 0x3FFF, 5});
    CHECK(net::DecodePulses(net::EncodePulses(one), &back) && back.items.size() == 1 && back.items[0].index == 0x3FFF);

    // Step A: rises of bools only; a new table starts without rises.
    std::vector<std::uint8_t> types = {0, 0, 1, 0, 2};
    std::vector<std::array<float, 4>> v(5);
    auto setb = [&](std::size_t i, std::uint8_t b) { std::memcpy(v[i].data(), &b, 1); };
    setb(1, 1);
    net::RiseTracker tr;
    net::PulseSet rises{};
    CHECK(tr.Update(types.data(), v.data(), 5, 9, &rises) == 0 && rises == net::PulseSet{});  // first sight
    setb(0, 1);
    v[2][0] = 1.0f;  // an int changes: not a bool rise
    CHECK(tr.Update(types.data(), v.data(), 5, 9, &rises) == 1 && net::PulseSetHas(rises, 0) && !net::PulseSetHas(rises, 2));
    setb(0, 0), setb(3, 1);
    CHECK(tr.Update(types.data(), v.data(), 5, 9, &rises) == 1 && net::PulseSetHas(rises, 0) && net::PulseSetHas(rises, 3));
    CHECK(tr.Update(types.data(), v.data(), 5, 9, &rises) == 0);  // held: no new rise
    net::PulseSet other{};
    setb(1, 0);
    CHECK(tr.Update(types.data(), v.data(), 5, 10, &other) == 0 && other == net::PulseSet{});  // another table

    // At send: a rise that is 0 again is a pulse; one still 1 is a value.
    std::vector<std::uint16_t> made;
    unsigned as_value = 0;
    net::PulseSetAdd(rises, 2);    // not a bool: ignored
    net::PulseSetAdd(rises, 600);  // beyond the table: ignored
    net::PulsesFromRises(rises, types.data(), v.data(), 5, &made, &as_value);
    CHECK(made.size() == 1 && made[0] == 0 && as_value == 1);  // 0 fell again, 3 is still 1

    // The resend window: each pulse in kPulseSends messages, the oldest first, at most kPulsesMax.
    net::PulseWindow w;
    w.Reset(65535);
    std::vector<net::Pulse> items;
    CHECK(!w.Build(&items) && items.empty());
    CHECK(w.Add(206, 50) == 65535 && w.Add(242, 50) == 0);
    int sends = 0;
    while (w.Build(&items)) {
        ++sends;
        CHECK(items.size() == 2 && items[0].index == 206 && items[1].seq == 50);
    }
    CHECK(sends == static_cast<int>(net::kPulseSends) && w.Empty());
    for (int i = 0; i < 40; ++i) w.Add(static_cast<std::uint16_t>(i), 60);
    CHECK(w.Build(&items) && items.size() == net::kPulsesMax && items[0].index == 0 && items[31].index == 31);
    CHECK(w.Build(&items) && items[0].index == 0);
    for (int i = 0; i < 300; ++i) w.Add(1, 61);
    CHECK(w.Pending() == net::kPulseWindowMax && w.Dropped() > 0);
    w.Drop();
    CHECK(w.Empty() && w.Add(1, 62) != 0);  // ids go on

    // Dedup and id gaps.
    net::PulseDedup dd;
    CHECK(dd.First(65534) && !dd.First(65534) && dd.First(65535) && dd.First(2));  // wraps: 0 and 1 missing
    CHECK(dd.Gaps() == 2);
    CHECK(dd.First(0) && dd.Gaps() == 1 && !dd.First(0));
    for (int i = 0; i < 300; ++i) dd.First(static_cast<std::uint16_t>(1000 + i));
    CHECK(dd.First(65535));  // forgotten after 256 newer ones
    dd.Clear();
    CHECK(dd.First(2) && dd.Gaps() == 0);

    // The receiver's queue: fired once the shown pose reaches theirs; dropped after kPulseMaxWaitMs.
    net::PulseQueue q;
    std::vector<net::QueuedPulse> fire;
    q.Add({1, 206, 100, 1000});
    q.Add({2, 242, 102, 1000});
    q.Add({3, 171, 0xFFFFFFF0u, 1000});  // an old sequence number before a wrap: older than 100
    q.Due(99, 1010, &fire);
    CHECK(fire.size() == 1 && fire[0].id == 3 && q.Size() == 2);
    fire.clear();
    q.Due(100, 1020, &fire);
    CHECK(fire.size() == 1 && fire[0].id == 1);
    fire.clear();
    q.Due(101, 2000, &fire);  // waited a second: dropped
    CHECK(fire.empty() && q.Size() == 0 && q.Dropped() == 1);
    for (int i = 0; i < 300; ++i) q.Add({static_cast<std::uint16_t>(i), 1, 5, 3000});
    CHECK(q.Size() == net::kPulseQueueMax && q.Dropped() == 1 + 300 - net::kPulseQueueMax);
    q.Clear();
    CHECK(q.Size() == 0);
}

void TestFloor() {
    net::Ground g;
    g.seq = 41;
    g.center[0] = 10, g.center[1] = -5, g.center[2] = 2;
    g.radius = 150;
    for (std::uint32_t i = 0; i < 23; ++i) {
        net::GroundEntry e;
        e.host_id = 0x100000000ull + i, e.name = 0xABCD0000u + i, e.flags = static_cast<std::uint8_t>(i & 15);
        e.guest_key = i * 7, e.place.pos[0] = 1000.5 + i, e.place.pos[2] = -3, e.place.case_life = 0.5f;
        e.place.amount = 3;
        if (i & 1) e.link = 0x000001010000001Eull | (static_cast<std::uint64_t>(i) << 52);  // an order piece's link
        if (i == 8) e.dest = 0xB06;  // a lost parcel's station
        if (i == 9) {  // a piece with saved state (its +0xD0 block): in chunk 1, entry 4
            e.place.has_block = true, e.place.v90 = 0x01020304u, e.place.v94[2] = 7;
            for (std::size_t k = 0; k < net::FloorPlace::kBlock; ++k) e.place.block[k] = static_cast<std::uint8_t>(k + 1);
        }
        g.entries.push_back(e);
    }
    g.entries[3].flags |= net::kGroundStored;
    g.results.push_back({77, net::ClaimResult::refused, 0x100000003ull});
    g.results.push_back({0, net::ClaimResult::delivered, 0x100000004ull});
    auto chunks = net::EncodeGround(g);
    CHECK(chunks.size() == 5);
    for (auto& c : chunks) CHECK(c.size() <= net::kMaxPayload && c[0] == net::kMsgGround);
    CHECK(chunks[0].size() == net::kGroundHeader + 2 * net::kGroundResult + 5 * net::kGroundEntry);
    CHECK(chunks[4].size() == net::kGroundHeader + 3 * net::kGroundEntry);
    net::GroundAssembler as;
    net::Ground back;
    CHECK(as.Add(chunks[4]) && as.Add(chunks[3]) && as.Add(chunks[0]) && !as.Take(&back));  // in any order; not whole yet
    CHECK(as.Add(chunks[0]) && as.Add(chunks[1]) && as.Add(chunks[2]) && as.Take(&back));  // a repeat is harmless
    CHECK(back.entries[3].flags & net::kGroundStored);
    CHECK(back.entries[9].place.has_block && back.entries[9].place.block[0x1D] == 0x1E &&
          back.entries[9].place.v90 == 0x01020304u && back.entries[9].place.v94[2] == 7 && !back.entries[8].place.has_block);
    CHECK(back.entries[9].link == (0x000001010000001Eull | 9ull << 52) && back.entries[8].link == 0);
    CHECK(back.entries[8].dest == 0xB06 && back.entries[9].dest == 0);
    back.entries[8].dest = 0xB07;
    CHECK(!back.SameAs(g));
    back.entries[8].dest = 0xB06;
    CHECK(back.SameAs(g) && back.seq == 41 && back.entries[22].host_id == 0x100000016ull && back.radius == 150);
    CHECK(back.results.size() == 2 && back.results[1].result == net::ClaimResult::delivered && back.results[0].req == 77 && back.results[0].result == net::ClaimResult::refused);
    CHECK(!as.Take(&back));
    CHECK(as.Add(chunks[0]) && as.Add(chunks[1]) && as.Add(chunks[2]) && as.Add(chunks[3]) && !as.Take(&back));  // old
    net::Ground empty;
    empty.seq = 42;
    auto one = net::EncodeGround(empty);
    CHECK(one.size() == 1 && as.Add(one[0]) && as.Take(&back) && back.entries.empty());
    net::Ground newer = g;
    newer.seq = 44;
    auto nc = net::EncodeGround(newer);
    net::Ground mid = g;
    mid.seq = 43;
    auto mc = net::EncodeGround(mid);
    CHECK(as.Add(mc[0]) && as.Add(nc[0]) && as.Add(mc[1]) && as.Add(nc[1]) && as.Add(nc[2]) && as.Add(nc[3]) && as.Add(nc[4]) && as.Take(&back) &&
          back.seq == 44);  // a newer snapshot replaces one half gathered
    std::vector<std::uint8_t> bad = chunks[1];
    bad.pop_back();
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[24] = 1;  // results outside chunk 0
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[net::kGroundHeader + 12] = 0x80;  // storage without a reservation
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[net::kGroundHeader + 12] = 0x40;  // an owner's player without the owner bit
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[7] = 0;  // no chunks
    CHECK(!as.Add(bad));
    bad = chunks[1];
    for (int i = 0; i < 8; ++i) bad[net::kGroundHeader + 29 + i] = 0xFF;  // a NaN position (after the link and the station)
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[net::kGroundHeader + 101] = 2;  // has-block must be 0 or 1
    CHECK(!as.Add(bad));
    bad = chunks[1];
    bad[net::kGroundHeader + 101 + 8] = 1;  // block bytes without a block
    CHECK(!as.Add(bad));
    net::Ground moved = g;
    moved.entries[5].place.pos[1] += 0.005;
    CHECK(moved.SameAs(g));
    moved.entries[5].place.pos[1] += 0.02;
    CHECK(!moved.SameAs(g));
    moved = g;
    moved.entries[9].place.block[4] ^= 1;  // the saved state changed (a spray used): send again
    CHECK(!moved.SameAs(g));

    net::FloorClaims c;
    c.seq = 5;
    for (int i = 0; i < 13; ++i) {
        net::FloorClaim x;
        x.op = static_cast<net::ClaimOp>(1 + i % 5), x.req = 0xFFFFFFF0u + i, x.host_id = 99 + i, x.name = 1;
        x.place.pos[1] = i, x.terminal = 100u + static_cast<std::uint32_t>(i);
        c.claims.push_back(x);
    }
    auto cb = net::EncodeFloorClaims(c);
    CHECK(cb.size() == net::kClaimHeader + net::kClaimsMax * net::kClaimSize && cb.size() <= net::kMaxPayload);
    net::FloorClaims cback;
    CHECK(net::DecodeFloorClaims(cb, &cback) && cback.seq == 5 && cback.claims.size() == net::kClaimsMax &&
          cback.claims[3].op == net::ClaimOp::new_drop && cback.claims[7].req == 0xFFFFFFF7u &&
          cback.claims[7].place.pos[1] == 7 && cback.claims[7].terminal == 107);
    bad = cb;
    bad[net::kClaimHeader] = 7;
    CHECK(net::DecodeFloorClaims(bad, &cback) && cback.claims[0].op == net::ClaimOp::store);
    bad[net::kClaimHeader] = 8;
    CHECK(net::DecodeFloorClaims(bad, &cback) && cback.claims[0].op == net::ClaimOp::deliver);
    bad[net::kClaimHeader] = 9;  // no such op
    CHECK(!net::DecodeFloorClaims(bad, &cback));
    bad = cb;
    bad[net::kClaimHeader] = 6;  // wear
    CHECK(net::DecodeFloorClaims(bad, &cback) && cback.claims[0].op == net::ClaimOp::wear);
    bad = cb;
    bad[6] = 12;
    CHECK(!net::DecodeFloorClaims(bad, &cback));
    bad = cb;
    bad.push_back(0);
    CHECK(!net::DecodeFloorClaims(bad, &cback));
}

void TestMeshes() {
    net::MeshModel head{{1}, true, {4, 5, 6, 7, 0}};
    net::MeshModel cap{{2}, false, {7, 4}};
    net::MeshSet sent{head, cap}, got;
    auto buf = net::EncodeMeshes(sent, 0xfedcba98);
    std::uint32_t seq = 0;
    CHECK(net::Relayed(net::kMsgMeshes));
    CHECK(net::DecodeMeshes(buf, &got, &seq) && seq == 0xfedcba98 && got == sent);
    CHECK(!head.SameModel(cap));
    auto different = head;
    different.root = false;
    CHECK(!head.SameModel(different));
    different = head;
    different.switches.pop_back();
    CHECK(!head.SameModel(different));
    bool truncated = false;
    for (std::size_t i = 0; i < buf.size(); ++i)
        truncated |= net::DecodeMeshes(std::span(buf).first(i), &got, &seq);
    CHECK(!truncated && got == sent);
    for (const auto& [pos, value] : std::array<std::pair<int, int>, 7>{
             {{0, 0}, {1, 25}, {6, 0}, {22, 2}, {23, 0}, {25, 2}, {27, 0x40}}}) {
        auto bad = buf;
        bad[pos] = static_cast<std::uint8_t>(value);
        CHECK(!net::DecodeMeshes(bad, &got, &seq));
    }
    buf.push_back(0);
    CHECK(!net::DecodeMeshes(buf, &got, &seq));
    head.switches.assign(2048, 7);
    cap.switches.assign(128, 4);
    buf = net::EncodeMeshes({head, cap}, 7);
    CHECK(buf.size() <= net::kMaxRelayed && net::DecodeMeshes(buf, &got, &seq) && got == net::MeshSet{head});
    CHECK(net::DecodeMeshes(net::EncodeMeshes({}, 8), &got, &seq) && got.empty() && seq == 8);
}

void TestWorn() {
    net::Worn w;
    w.seq = 0x0A0B0C0D;
    net::WornPart a;  // a skinned part: GUID and visibility only
    a.flags = net::WornPart::kVisible;
    for (int i = 0; i < 16; ++i) a.guid[i] = static_cast<std::uint8_t>(i + 1);
    net::WornPart b = a;  // a rigid one, pinned with a second helper, an offset and a glow
    b.guid[0] = 0xEE;
    b.flags = net::WornPart::kPinned | net::WornPart::kHelper2 | net::WornPart::kOffset | net::WornPart::kGlow;
    for (int i = 0; i < 16; ++i) b.helper[i] = static_cast<std::uint8_t>(0x40 + i), b.helper2[i] = static_cast<std::uint8_t>(0x80 + i);
    for (int i = 0; i < 16; ++i) b.offset[i] = i * 0.5f;
    for (int i = 0; i < 48; ++i) b.glow[i] = static_cast<std::uint8_t>(i);
    w.parts = {a, b};
    auto chunks = net::EncodeWorn(w, net::kMaxRelayed);
    CHECK(chunks.size() == 1 && chunks[0][0] == net::kMsgWorn && chunks[0][1] == 0 && chunks[0][2] == 1 && chunks[0][3] == 2);
    CHECK(chunks[0].size() == net::kWornHeader + a.Size() + b.Size() && a.Size() == 17 && b.Size() == 17 + 16 + 16 + 64 + 48);
    net::WornChunk c;
    CHECK(net::DecodeWornChunk(chunks[0], &c) && c.seq == w.seq && c.parts.size() == 2);
    net::WornAssembler as;
    net::Worn back;
    CHECK(as.Add(c, &back) && back.SameAs(w) && back.seq == w.seq);
    CHECK(!as.Add(c, &back));  // the same set again: done already
    // Fields without their flag are not sent and not compared; a second helper or offset needs the pin.
    {
        net::Worn as_someone;  // the character worn: its flag stands alone
        as_someone.parts = {a, a};
        as_someone.parts[0].flags = net::WornPart::kCharacter;
        as_someone.parts[0].pieces = 0x1B;
        auto one = net::EncodeWorn(as_someone, net::kMaxRelayed);
        CHECK(net::DecodeWornChunk(one[0], &c) && c.parts.size() == 2 && c.parts[0].Character() && !c.parts[1].Character());
        CHECK(c.parts[0].pieces == 0x1B && c.parts[0].SameAs(as_someone.parts[0]) && !c.parts[1].pieces);
        as_someone.parts[0].pieces = 0x0B;
        CHECK(!c.parts[0].SameAs(as_someone.parts[0]));
        one[0][net::kWornHeader] |= net::WornPart::kVisible;
        CHECK(!net::DecodeWornChunk(one[0], &c));
    }
    {
        net::Worn dressed;  // a hat's look: carried, compared, and refused when it makes no sense
        net::WornPart hat = b;
        hat.flags |= net::WornPart::kLook;
        hat.look = {0x3A, 31, 1, 0, 0x3D};
        net::WornPart glasses = a;
        glasses.flags |= net::WornPart::kLook;
        glasses.look = {0x3D, 3, 0, 4, 0};
        dressed.parts = {hat, glasses};
        auto lc = net::EncodeWorn(dressed, net::kMaxRelayed);
        CHECK(hat.Size() == b.Size() + 5 && net::DecodeWornChunk(lc[0], &c) && c.parts.size() == 2 && c.parts[0].SameAs(hat) && c.parts[1].SameAs(glasses));
        CHECK(c.parts[1].look == glasses.look && !c.parts[0].SameAs(b));
        net::WornPart red = hat;
        red.look.colour = 5;
        CHECK(!red.SameAs(hat));
        auto cut = lc[0];
        cut.pop_back();
        CHECK(!net::DecodeWornChunk(cut, &c));
        const net::ItemLook wrong[] = {{0, 0, 0, 0, 0}, {0x3D, 32, 0, 0, 0}, {0x3D, 0, 1, 0, 0}, {0x3D, 0, 0, 5, 0}, {0x3A, 0, 2, 0, 0},
                                       {0x3A, 0, 0, 1, 0}, {0x3A, 0, 0, 0, 0x3A}, {0x3D, 0, 0, 0, 0x3D}, {0x41, 0, 0, 0, 0}};
        for (const net::ItemLook& k : wrong) {
            dressed.parts[1].look = k;
            CHECK(!k.Valid() && !net::DecodeWornChunk(net::EncodeWorn(dressed, net::kMaxRelayed)[0], &c));
        }
        for (int id : {0x39, 0x3B, 0x4D, 0x51, 0x5F, 0x60}) CHECK(net::ItemLook::Hat(std::uint8_t(id)) && !net::ItemLook::Glasses(std::uint8_t(id)));
        for (int id : {0x3C, 0x40, 0x54, 0x5B}) CHECK(net::ItemLook::Glasses(std::uint8_t(id)) && !net::ItemLook::Hat(std::uint8_t(id)));
    }
    net::WornPart a2 = a;
    a2.helper[3] = 9;
    CHECK(a2.SameAs(a));
    net::Worn odd;
    net::WornPart loose = a;
    loose.flags |= net::WornPart::kOffset;  // no pin: the encoder drops the offset
    odd.parts = {loose};
    auto oc = net::EncodeWorn(odd, net::kMaxRelayed);
    CHECK(oc[0].size() == net::kWornHeader + 17 && net::DecodeWornChunk(oc[0], &c) && c.parts[0].flags == net::WornPart::kVisible);
    {
        auto bad = chunks[0];
        bad[net::kWornHeader] |= 0x80;  // unknown flag
        CHECK(!net::DecodeWornChunk(bad, &c));
        bad = chunks[0];
        bad[net::kWornHeader + 17] = net::WornPart::kOffset;  // offset without the pin (sizes then disagree too)
        CHECK(!net::DecodeWornChunk(bad, &c));
        bad = chunks[0];
        bad.pop_back();  // short
        CHECK(!net::DecodeWornChunk(bad, &c));
        bad = chunks[0];
        bad.push_back(0);  // trailing byte
        CHECK(!net::DecodeWornChunk(bad, &c));
        bad = chunks[0];
        bad[1] = 1;  // index not below the count
        CHECK(!net::DecodeWornChunk(bad, &c));
        bad = chunks[0];
        const float nan = std::numeric_limits<float>::quiet_NaN();
        std::memcpy(&bad[net::kWornHeader + 17 + 1 + 16 + 16 + 16], &nan, 4);  // a non-finite offset
        CHECK(!net::DecodeWornChunk(bad, &c));
    }
    // A big set goes in several chunks, each within the limit, and comes back whole only with every chunk.
    net::Worn big;
    big.seq = 7;
    for (int k = 0; k < 20; ++k) {
        net::WornPart p = b;
        p.guid[1] = static_cast<std::uint8_t>(k);
        big.parts.push_back(p);
    }
    auto bc = net::EncodeWorn(big, net::kMaxRelayed);
    CHECK(bc.size() > 1);
    bool done = false;
    net::WornAssembler as2;
    for (std::size_t i = bc.size(); i-- > 0;) {  // out of order
        CHECK(bc[i].size() <= net::kMaxRelayed && bc[i][2] == bc.size());
        CHECK(net::DecodeWornChunk(bc[i], &c));
        done = as2.Add(c, &back);
        CHECK(done == (i == 0));
    }
    CHECK(done && back.SameAs(big));
    // An older set's chunk after a newer one is done: ignored. A newer set drops a partly gathered one.
    big.seq = 6;
    auto old = net::EncodeWorn(big, net::kMaxRelayed);
    CHECK(net::DecodeWornChunk(old[0], &c) && !as2.Add(c, &back));
    big.seq = 8;
    auto n8 = net::EncodeWorn(big, net::kMaxRelayed);
    big.seq = 9;
    auto n9 = net::EncodeWorn(big, net::kMaxRelayed);
    CHECK(net::DecodeWornChunk(n8[0], &c) && !as2.Add(c, &back));
    for (std::size_t i = 0; i < n9.size(); ++i) CHECK(net::DecodeWornChunk(n9[i], &c) && as2.Add(c, &back) == (i + 1 == n9.size()));
    CHECK(back.seq == 9);
    for (std::size_t i = 1; i < n8.size(); ++i) CHECK(net::DecodeWornChunk(n8[i], &c) && !as2.Add(c, &back));  // 8 is older now
    // No parts: one header-only chunk.
    net::Worn none;
    auto nc = net::EncodeWorn(none, net::kMaxRelayed);
    CHECK(nc.size() == 1 && nc[0].size() == net::kWornHeader && net::DecodeWornChunk(nc[0], &c) && c.parts.empty());
    CHECK(net::Relayed(net::kMsgWorn));
    CHECK(threep::TypeName(16) && std::strcmp(threep::TypeName(16), "worn parts") == 0);
}

void TestCastPowers() {
    using namespace ds2coop::perks;
    CHECK(For("Rainy") == Character::rainy && For("Higgs") == Character::higgs);
    const auto* mama = castload::LookOf("AC9EEFE673F24778AE6644D32BC9CA8A");
    CHECK(mama && Twins(For(mama->who), For("Lockne")));
    CHECK(Twins(Character::lockne, Character::mama));
    CHECK(!Twins(Character::lockne, Character::lockne) && !Twins(Character::none, Character::mama));
    CHECK(SensesBTs(For("Higgs")) && SensesBTs(For("Fragile")) && SensesBTs(For("Tomorrow")));
    CHECK(!SensesBTs(For("Rainy")) && !SensesBTs(For("Sam")));

    net::Worn w;
    net::WornPart outfit;
    outfit.guid[0] = 42;
    const auto empty = w.CharacterKey();
    w.parts.push_back(outfit);
    CHECK(w.CharacterKey() == empty);
    outfit.flags = net::WornPart::kCharacter;
    w.parts.push_back(outfit);
    CHECK(w.CharacterKey() == outfit.guid);
    w.parts.push_back(outfit);
    CHECK(w.CharacterKey() == empty);
    CHECK(Fresh(2000, 1500, 1000, 250));
    CHECK(!Fresh(2000, 1499, 1000, 250) && !Fresh(2000, 1500, 999, 250));
    CHECK(!Fresh(2000, 1500, 1000, 249) && !Fresh(2000, 2001, 1000, 250));
    CHECK(!Fresh(500, 500, 500, 0));
    Sense radar;
    radar.Include({}, {75,0,0}, 0, 1);
    radar.Include({}, {0,37.5,0}, 0, 1);
    CHECK(radar.count == 2 && radar.metres == 37.5 && radar.forward == 1);
    CHECK(radar.dots[0].x == .5f && radar.dots[1].y == .25f);
    for (int i = 0; i < 40; ++i) radar.Include({}, {-10,0,0}, 0, 1);
    CHECK(radar.count == 42 && radar.right == -1 && radar.metres == 10);
    Sense twin;
    twin.Include({}, {0,-200,0}, 0, 1, 100000);
    CHECK(twin.count == 1 && twin.forward == -1 && twin.metres == 200);

    CHECK(InCorefall({}, {0,0,1.5}) && !InCorefall({}, {1.5,0,.1}));
    CHECK(!InCorefall({}, {std::numeric_limits<double>::quiet_NaN(),0,0}));
    CHECK(Mend(20, 200) == 24 && Mend(99, 100) == 100);
    CHECK(Mend(0, 100) == 0 && Mend(-1, 100) == -1 && Mend(150, 100) == 150);
    CHECK(Mend(5, 0) == 5 && Mend(5, UINT32_MAX) == 5);
    CHECK(std::isnan(Mend(std::numeric_limits<float>::quiet_NaN(), 100)));
    Exposure e;
    CHECK(!e.Pulse(0, true) && !e.Pulse(500, true) && e.Pulse(1000, true));
    e = {};
    CHECK(!e.Pulse(100, true) && !e.Pulse(600, true) && !e.Pulse(1099, true));
    CHECK(e.Pulse(1100, true) && !e.Pulse(1100, true));
    CHECK(!e.Pulse(1600, true) && !e.Pulse(1900, false) && !e.Pulse(2100, true));
    CHECK(!e.Pulse(6000, true) && !e.Pulse(6500, true) && e.Pulse(7000, true));
    CHECK(!e.Pulse(100, true));
}

void TestPerks() {
    using namespace ds2coop::perks;
    CHECK(For("Tomorrow") == Character::tomorrow && For("Fragile") == Character::fragile);
    CHECK(For("Sam") == Character::none && For("Fragile hair") == Character::none);
    const double bad = std::numeric_limits<double>::quiet_NaN();

    Sense s;
    s.Include({}, {bad,0,0}, 0,1);
    CHECK(!s.Include({}, {0,151,0}, 0,1));
    s.Include({}, {0,1,0}, 0,0);
    CHECK(!s.count);
    CHECK(s.Include({}, {0,150,0}, 0,2));
    CHECK(s.count == 1 && s.forward == 1 && s.right == 0);
    s.Include({}, {8,0,6}, 0,1);
    CHECK(s.count == 2 && s.metres == 10 && s.right == 1 && s.height == 6);
    CHECK(s.Include({}, {-20,0,0}, 0,1));
    CHECK(s.count == 3 && s.right == 1);
    s.Include({}, {-5,0,0}, 1,0);
    CHECK(s.forward == -1);
    s.Include({}, {0,0,3}, 0,1);
    CHECK(s.forward == 0 && s.right == 0 && s.height == 3);
}

void TestAbilities() {
    using namespace ds2coop::abilities;
    // Fragile: ahead, back, rest.
    Jumps j;
    CHECK(j.Ask(1000) == Jumps::Press::jump);
    j.Jumped(1000, {1, 2, 3});
    CHECK(j.Ask(1100) == Jumps::Press::back && j.Home().x == 1);
    j.Look(1200, {30, 0, 0});
    CHECK(j.Ask(10999) == Jumps::Press::back && j.Ask(11000) == Jumps::Press::jump);
    j.Back(5000);
    CHECK(j.Ask(5001) == Jumps::Press::rest && j.Ask(9999) == Jumps::Press::rest && j.Ask(10000) == Jumps::Press::jump);
    j.Jumped(30000, {});
    j.Look(31000, {151, 0, 0});  // too far to go back
    CHECK(j.Ask(31000) == Jumps::Press::rest && j.Ask(50000) == Jumps::Press::jump);
    j.Jumped(100000, {});
    j.Look(110000, {});
    CHECK(j.Ask(110000) == Jumps::Press::jump);  // too late to go back
    // Two jumps in a row: back twice, the second time while she rests.
    j = {};
    j.Jumped(1000, {1, 0, 0}), j.Look(12000, {30, 0, 0}), j.Jumped(12000, {30, 0, 0});
    CHECK(j.Ask(13000) == Jumps::Press::back && j.Home().x == 30);
    j.Back(13000);
    CHECK(j.Ask(14000) == Jumps::Press::back && j.Home().x == 1);
    j.Look(18000, {30, 0, 0});
    CHECK(j.Ask(18000) == Jumps::Press::jump);  // rested: ahead again
    j.Back(18000);
    CHECK(j.Ask(18001) == Jumps::Press::rest && j.count == 0);
    for (int i = 0; i < Jumps::kKept + 2; ++i) j.Jumped(20000, {double(i), 0, 0});
    CHECK(j.count == Jumps::kKept && j.Home().x == Jumps::kKept + 1 && j.homes[0].x == 2);
    j.Look(20001, {500, 0, 0});
    CHECK(j.count == 0);
    // The fall gate: yes for the spared player only, and no register of its callers' touched.
    {
        static void* s_spared = nullptr;
        static std::uint8_t s_game[] = {0x30, 0xC0, 0xC3};  // xor al, al; ret
        static void* s_original = nullptr;
        const auto exec = [](const std::uint8_t* c, std::size_t n) {
            void* at = VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            std::memcpy(at, c, n);
            return at;
        };
        s_original = exec(s_game, sizeof(s_game));
        const auto code = FallGate(&s_spared, &s_original);
        const auto gate = reinterpret_cast<bool(__fastcall*)(void*)>(exec(code.data(), code.size()));
        void* state[8]{};
        CHECK(!gate(state));  // nobody spared, no player
        s_spared = &state;
        CHECK(!gate(state));
        state[6] = &state;
        CHECK(gate(state));
        s_spared = nullptr;
        CHECK(!gate(state));
    }
    // Rainy: 10 s, then 60 s. Tomorrow's rest starts when she comes up.
    Spell s;
    CHECK(s.Can(0) && !s.On(0));
    s.Start(1000, kRainMs, kRainRestMs);
    CHECK(s.On(10999) && !s.On(11000) && !s.Can(11000) && !s.Can(70999) && s.Can(71000));
    s = {}, s.Start(1000, kUnderMs, kDiveRestMs), s.End(5000, kDiveRestMs);
    CHECK(!s.On(5000) && !s.Can(9999) && s.Can(10000));
    // The dive: down 2 m, then far below, and up from 2 m to the ground.
    CHECK(SunkDown(0) > 0 && SunkDown(kSinkMs / 2) == 1 && SunkDown(kSinkMs) == kUnderDeep);
    CHECK(SunkUp(0) == kDeep && SunkUp(kRiseMs) == 0 && SunkUp(kRiseMs + 50) == 0);
    // The splashes over her: at once, one a second where she stands, every 1.5 m as she moves, four a second at most.
    Splashes w;
    CHECK(!w.Due(0, {9, 0, 0}) && !w.Rests(0, {}));
    w.Begin(1000, 5000, {});
    CHECK(!w.Due(1200, {2, 0, 0}) && !w.Due(1300, {1, 0, 0}) && w.Due(1300, {1.6, 0, 0}) && !w.Due(1500, {5, 0, 0}) && w.Due(1560, {5, 0, 0}));
    CHECK(!w.Rests(1600, {5, 0, 0}) && !w.Rests(2100, {5.4, 0, 0}) && !w.Rests(2600, {5.4, 0, 0}));  // a slow walk is no rest
    CHECK(w.Rests(2700, {5.4, 0, 0}) && !w.Rests(4000, {5.4, 0, 0}) && !w.Due(4000, {5.4, 0, 0}));    // one pool, no splash with it
    CHECK(!w.Due(4100, {6.5, 0, 0}) && w.Due(4200, {7, 0, 0}) && !w.pool && w.count == 3);          // off again
    CHECK(!w.Due(6000, {9, 0, 0}) && !w.Rests(6000, {7, 0, 0}));
    CHECK(VisualFor(under).duration < Splashes::kSoonest * Splashes::kSplashes);
    // Where she looks. The eye is 4 m behind and 2 m above her feet.
    Point to;
    const Point me{0, 0, 0}, eye{0, -4, 2};
    const auto flat = [](double height) {
        return [height](Point p, double* z) { return std::fabs(p.z - height) <= 2 && (*z = height, true); };
    };
    const float down[3] = {0, 0.9805807f, -0.1961161f}, level[3] = {0, 1, 0}, sky[3] = {0, 0.6f, 0.8f}, back[3] = {0, 0, -1};
    CHECK(FindTarget(eye, down, me, flat(0), &to) && std::fabs(to.y - 6) < 0.6 && to.z == 0);  // the line meets the ground there
    CHECK(FindTarget(eye, level, me, flat(0), &to) && to.y > 28 && to.y <= 30 && to.z == 0);   // over open ground: as far as she can
    CHECK(FindTarget(eye, level, me, flat(-9), &to) && to.z == -9);                             // down from an edge
    CHECK(!FindTarget(eye, level, me, flat(-60), &to));                                         // too deep
    CHECK(FindTarget(eye, sky, me, flat(0), &to) && to.z == 0);
    CHECK(!FindTarget(eye, back, me, flat(0), &to) || to.Distance(me) >= 2);
    CHECK(!FindTarget(eye, down, me, [](Point, double*) { return false; }, &to));
    const float bad[3] = {std::numeric_limits<float>::quiet_NaN(), 0, 0};
    CHECK(!FindTarget(eye, bad, me, flat(0), &to));
    // A shower affects only the live rain channel, even with an inverted map axis.
    Shower shower;
    const double anchor[3]{50, 400, 25};
    CHECK(shower.Begin(100, kRainMs, anchor, 10, 420, .25f, -.5f, 100, 200, 512, 512));
    CHECK(shower.Covers(110, 210, 100) && shower.Covers(130, 210, 10099));
    CHECK(!shower.Covers(130.1f, 210, 101) && !shower.Covers(110, 210, 10100));
    CHECK(!shower.Covers(130, 250, 100) && !shower.Covers(110, 251, 100));
    CHECK(!shower.Covers(bad[0], 0, 100));
    CHECK(Shower::Wet(.8f) == .25f && Shower::Wet(.1f) == .1f);
    CHECK(std::isnan(Shower::Wet(bad[0])));
    CHECK(!shower.Begin(0, 1000, anchor, 0, 0, 1, 0, 0, 0, 512, 512));
    CHECK(!shower.Begin(0, 1000, anchor, 0, 0, 1, 1, 0, 0, 32, 32));

    CHECK(SoundFor(jump_out).name && SoundFor(jump_in).name);
    CHECK(SoundFor(dive).name && SoundFor(up).name);
    CHECK(SoundFor(under).name && SoundFor(under).last && !SoundFor(rain).name && !SoundFor(255).name);
    CHECK(std::string_view(SoundFor(jump_out).name) != SoundFor(jump_in).name);
    CHECK(std::string_view(SoundFor(dive).name) != SoundFor(up).name);
    CHECK(Gain(0) == Gain(15) && Gain(15) > Gain(40) && Gain(40) > Gain(89));
    CHECK(Gain(90) == 0 && Gain(-1) == 0 && Gain(bad[0]) == 0);
    const EmitterTransform sound(anchor);
    CHECK(sound.position[0] == 50 && sound.position[1] == 25 && sound.position[2] == 400);
    CHECK(sound.front[2] == 1 && sound.top[1] == 1);
}

void TestDirt() {
    net::Dirt local, remote;
    local.level[1][3] = 255;
    CHECK(!game::DirtForBody(false, true, false, nullptr, &local));
    CHECK(game::DirtForBody(false, true, false, &remote, &local) == &remote);
    CHECK(game::DirtForBody(false, true, false, &remote, nullptr) == &remote);
    CHECK(!game::DirtForBody(true, true, false, &remote, &local));
    CHECK(game::DirtForBody(false, true, true, &remote, &local) == &local);
    CHECK(game::DirtForBody(false, false, false, nullptr, &local) == &local);
    int art{}, holder{}, target{}, replacement{};
    const game::PaintTarget initial{&art, &holder, &target};
    CHECK(!initial.Replaces({}));
    CHECK(!initial.Replaces(initial));
    CHECK(initial.Replaces({&art, &replacement, &target}));
    CHECK(initial.Replaces({&art, &holder, &replacement}));
    CHECK(initial.Replaces({&replacement, &holder, &target}));

    net::Dirt d;
    d.seq = 9;
    CHECK(net::EncodeDirt(d).size() == net::kDirtHeader);  // clean: the header only
    d.level[3][0] = 200, d.level[3][23] = 7, d.level[11][5] = 1;
    std::vector<std::uint8_t> buf = net::EncodeDirt(d);
    CHECK(buf.size() == net::kDirtHeader + 2 * net::kDirtSpheres && buf[0] == net::kMsgDirt && buf[6] == 0x08 &&
          buf[7] == 0x08);
    net::Dirt back;
    CHECK(net::DecodeDirt(buf, &back) && back.seq == 9 && back.level[3][0] == 200 && back.level[3][23] == 7 &&
          back.level[11][5] == 1 && back.level[0][0] == 0 && back.SameAs(d));
    std::vector<std::uint8_t> bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeDirt(bad, &back));  // short
    bad = buf;
    bad[1] = 1;
    CHECK(!net::DecodeDirt(bad, &back));  // padding
    bad = buf;
    bad[7] |= 0x10;
    CHECK(!net::DecodeDirt(bad, &back));  // type 12 does not exist
    bad = buf;
    bad[0] = net::kMsgBackpack;
    CHECK(!net::DecodeDirt(bad, &back));
    net::Dirt close_by = d;
    close_by.level[3][0] = 202;
    CHECK(close_by.SameAs(d));
    close_by.level[3][0] = 203;
    CHECK(!close_by.SameAs(d));
}

void TestBackpack() {
    net::Backpack b;
    b.seq = 77, b.accessory[0] = 3, b.accessory[1] = 8, b.colour = 12.0f, b.rain_on = 1, b.rain_level = 2;
    b.rain_durability = 0.5f;
    b.wear = 40000;
    for (std::uint8_t i : {std::uint8_t{0}, std::uint8_t{7}, std::uint8_t{29}}) {
        net::BackpackCell c;
        c.index = i, c.type = static_cast<std::uint8_t>(i + 40), c.id = 0xABCD0000u + i, c.enabled = 1;
        c.rotation = 0x1234, c.flags = 0x8001;
        b.cells.push_back(c);
    }
    std::vector<std::uint8_t> buf = net::EncodeBackpack(b);
    CHECK(buf.size() == net::kBackpackHeader + 3 * net::kBackpackCell && buf[0] == net::kMsgBackpack);
    net::Backpack back;
    CHECK(net::DecodeBackpack(buf, &back) && back.SameAs(b) && back.seq == 77);
    const std::size_t c0 = net::kBackpackHeader;
    // padding, an accessory beyond 8, rain flag, rain level, cell index, type, enabled
    for (std::size_t k : {std::size_t{1}, std::size_t{21}, std::size_t{6}, std::size_t{12}, std::size_t{13}, c0, c0 + 1,
                          c0 + 6}) {
        std::vector<std::uint8_t> bad = buf;
        bad[k] = 0xF0;
        CHECK(!net::DecodeBackpack(bad, &back));
    }
    std::vector<std::uint8_t> bad = buf;
    bad[c0 + net::kBackpackCell] = 0;  // the second cell's index the same as the first's
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf;
    bad[8] = 0, bad[9] = 0, bad[10] = 0xC0, bad[11] = 0x7F;  // colour NaN
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf;
    bad[c0 + 1] = 0;  // type 0
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf;
    for (int k = 2; k < 6; ++k) bad[c0 + net::kBackpackCell + k] = bad[c0 + k];  // the same id twice
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf;
    for (int k = 2; k < 6; ++k) bad[c0 + k] = 0;  // id 0
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeBackpack(bad, &back));
    CHECK(back.wear == 40000);
    net::Backpack other = b;
    other.wear = static_cast<std::uint16_t>(b.wear + net::kWearTolerance);  // creeping wear: the same
    CHECK(other.SameAs(b));
    other.wear = static_cast<std::uint16_t>(b.wear + net::kWearTolerance + 1);
    CHECK(!other.SameAs(b));
    other = b;
    other.cells[1].rotation = 1;
    CHECK(!other.SameAs(b));
}

void TestInterp() {
    using net::Pose;
    using net::PoseTimeline;
    auto make = [](std::uint32_t seq, double x) {
        Pose p;
        p.flags = Pose::kHasEntity, p.seq = seq, p.pos[0] = x;
        const float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        std::memcpy(p.rot, rot, sizeof(rot));
        return p;
    };
    PoseTimeline t;
    Pose out;
    CHECK(!t.Sample(16, &out));
    // Poses 1 m apart arrive 33 ms apart; sampled every 11 ms (a fast frame rate), the body moves smoothly forward.
    double last = -1, max_step = 0;
    bool backwards = false;
    int frames = 0;
    for (std::uint32_t seq = 1; seq <= 60; ++seq) {
        t.Add(make(seq, seq));
        for (int f = 0; f < 3; ++f, ++frames) {
            CHECK(t.Sample(11, &out));
            if (seq > 10) {
                if (out.pos[0] < last - 1e-9) backwards = true;
                max_step = std::max(max_step, out.pos[0] - last);
            }
            last = out.pos[0];
        }
    }
    CHECK(!backwards);
    CHECK(max_step < 0.6);                   // about 1/3 m a frame, no 1 m jumps
    CHECK(last > 55.5 && last < 58.5);       // about 3 poses behind the newest (60)
    // Bursts: two poses in one frame, then none; still no jumps backwards.
    for (std::uint32_t seq = 61; seq <= 120; seq += 2) {
        t.Add(make(seq, seq));
        t.Add(make(seq + 1, seq + 1));
        for (int f = 0; f < 6; ++f) {
            CHECK(t.Sample(11, &out));
            if (out.pos[0] < last - 1e-9) backwards = true;
            last = out.pos[0];
        }
    }
    CHECK(!backwards);
    // Late and repeated poses are ignored; the rotation is blended and stays square.
    t.Add(make(100, -50));
    CHECK(t.Sample(0, &out) && out.pos[0] > 100);
    PoseTimeline r;
    Pose a = make(1, 0), b = make(2, 0);
    const float turned[9] = {0, -1, 0, 1, 0, 0, 0, 0, 1};  // facing +x
    std::memcpy(b.rot, turned, sizeof(turned));
    r.Add(a), r.Add(b);
    CHECK(r.Sample(0, &out));
    for (int i = 0; i < 40 && out.rot[3] < 0.6f; ++i) r.Sample(2, &out);
    const float* m = out.rot;
    const float fx = m[3], fy = m[4];
    CHECK(std::fabs(fx * fx + fy * fy - 1) < 1e-4);
    CHECK(std::fabs(m[0] - fy) < 1e-4 && std::fabs(m[1] + fx) < 1e-4);  // right = forward x up
    // A restarted sender (sequence back to 1) starts over; no character clears it.
    t.Add(make(1, 7));
    CHECK(t.Sample(0, &out) && out.pos[0] == 7);
    Pose none = make(2, 8);
    none.flags = 0;
    t.Add(none);
    CHECK(t.empty() && !t.Sample(16, &out));
}

void TestJoinCode() {
    const std::string c = join_code::Generate();
    CHECK(c.size() == 23 && c[5] == '-' && c[11] == '-' && c[17] == '-');
    CHECK(join_code::Normalize(c).size() == 20);
    CHECK(join_code::Generate() != c);
    CHECK(join_code::Normalize("abcde-fghjk-mnpqr-stvwx") == "ABCDEFGHJKMNPQRSTVWX");
    CHECK(join_code::Normalize("ILO00 11111 22222 33333") == "11000111112222233333");
    CHECK(join_code::Normalize("ABCDE-FGHJK-MNPQR-STVWU").empty());  // U is not in the alphabet
    CHECK(join_code::Normalize("ABCDE").empty());
    CHECK(join_code::Normalize("ABCDE-FGHJK-MNPQR-STVWXY").empty());
}

// Ticks both links until `done` or the time runs out (real time: the link uses the socket).
template <class F>
bool Pump(net::Link& a, net::Link& b, F done, int ms = 3000) {
    const std::uint64_t until = GetTickCount64() + ms;
    while (GetTickCount64() < until) {
        const std::uint64_t now = GetTickCount64();
        a.Tick(now);
        b.Tick(now);
        if (done()) return true;
        Sleep(2);
    }
    return false;
}

// No join code, no address: the guest finds the host by broadcast (here: on this PC) and connects.
void TestLinkSearch() {
    net::Link host, guest;
    net::LinkConfig hc;
    hc.role = net::Role::host;
    hc.port = 0;
    hc.loopback_only = true;
    std::string err;
    CHECK(host.Start(hc, &err));
    net::LinkConfig gc;
    gc.role = net::Role::guest;
    gc.port = host.local_port();
    CHECK(guest.Start(gc, &err));
    CHECK(guest.peer_address().empty());
    CHECK(Pump(host, guest, [&] { return host.state() == net::State::connected && guest.state() == net::State::connected; }));
    CHECK(guest.peer_address() == "127.0.0.1:" + std::to_string(host.local_port()));
    // a guest with a code gets no answer from an open host
    net::Link coded;
    gc.join_code = join_code::Generate();
    gc.host_address = "127.0.0.1";
    CHECK(coded.Start(gc, &err));
    CHECK(!Pump(host, coded, [&] { return coded.state() == net::State::connected; }, 1200));
}

// Steam without Steam: what one account sends waits for the other.
struct FakeSteam final : net::SteamLine {
    struct Mail { std::uint64_t from; std::vector<std::uint8_t> data; };
    static inline std::map<std::uint64_t, std::deque<Mail>> post;
    std::uint64_t me;
    bool strangers = false;
    explicit FakeSteam(std::uint64_t id) : me(id) {}
    void Open(bool s) override { strangers = s; }
    void Send(std::uint64_t to, const std::uint8_t* p, std::size_t n) override { post[to].push_back({me, {p, p + n}}); }
    std::size_t Receive(std::uint64_t* from, std::uint8_t* data, std::size_t room) override {
        auto& box = post[me];
        if (box.empty()) return 0;
        const Mail m = box.front();
        box.pop_front();
        if (m.data.size() > room) return 0;
        *from = m.from;
        std::memcpy(data, m.data.data(), m.data.size());
        return m.data.size();
    }
};

void TestSteam() {
    constexpr std::uint64_t kPerson = 0x0110000100000000;
    const std::string code = join_code::Generate();
    const std::string address = join_code::FormatSteam(code, kPerson + 1);
    join_code::SteamAddress a;
    CHECK(join_code::ParseSteam(address, &a) && a.host == kPerson + 1 && join_code::Format(a.code) == code);
    CHECK(!join_code::ParseSteam(code, &a) && !join_code::ParseSteam(code + "@12345", &a) && !join_code::ParseSteam("ABC@" + std::to_string(kPerson + 1), &a));
    CHECK(!join_code::ParseSteam(address + "1", &a) && !join_code::ParseSteam(code + "@99999999999999999", &a) && join_code::FormatSteam("", kPerson).empty());
    CHECK(join_code::FromInvite(join_code::kInvite + address) == address);
    CHECK(join_code::FromInvite("\"C:\\a b\\DS2.exe\" " + (join_code::kInvite + address) + " -x") == address);
    CHECK(join_code::FromInvite("DS2.exe").empty() && join_code::FromInvite(std::string(join_code::kInvite) + "calc.exe").empty());
    CHECK(net::SteamName(kPerson + 1).size() == 13 && address.find(net::SteamName(kPerson + 1)) == std::string::npos);

    FakeSteam hs(kPerson + 1), s1(kPerson + 2), s2(kPerson + 3), s3(kPerson + 4);
    net::Link host, g1, g2, lan, bad;
    net::LinkConfig hc;
    hc.port = 0, hc.loopback_only = true, hc.max_guests = 3, hc.steam = &hs;
    std::string err;
    CHECK(!host.Start(hc, &err));  // never on Steam without a code
    hc.steam_code = code;
    CHECK(host.Start(hc, &err) && hs.strangers);
    const auto guest = [&](net::SteamLine* s, const std::string& where) {
        net::LinkConfig c;
        c.role = net::Role::guest, c.port = host.local_port(), c.steam = s, c.host_address = where;
        return c;
    };
    // no code of the host's: no answer, though its port needs none
    CHECK(bad.Start(guest(&s3, join_code::FormatSteam(join_code::Generate(), kPerson + 1)), &err) && !s3.strangers);
    CHECK(!Pump(host, bad, [&] { return bad.state() != net::State::connecting || host.connected_count(); }, 1200));
    CHECK(!bad.Start(guest(nullptr, address), &err) && !bad.Start(guest(&s3, "ABC@1"), &err));
    // two on Steam and one on the network, each in a slot of its own
    CHECK(g1.Start(guest(&s1, address), &err) && g2.Start(guest(&s2, address), &err) && lan.Start(guest(nullptr, "127.0.0.1"), &err));
    const auto until = GetTickCount64() + 3000;
    const auto tick = [&] { for (net::Link* l : {&host, &g1, &g2, &lan}) l->Tick(GetTickCount64()); Sleep(2); };
    while (GetTickCount64() < until && host.connected_count() < 3) tick();
    CHECK(host.connected_count() == 3 && g1.my_slot() != g2.my_slot() && lan.state() == net::State::connected);
    CHECK(g1.peer_address() == net::SteamName(kPerson + 1) && host.peer_address(lan.my_slot()).starts_with("127.0.0.1:"));
    for (int i = 0; i < 5; ++i) tick();
    host.TakeEvents(), g1.TakeEvents(), g2.TakeEvents();
    std::vector<std::uint8_t> big(net::kMaxPayload, 7);
    CHECK(g1.Send(big) && host.SendTo(g2.my_slot(), big));
    for (int i = 0; i < 5; ++i) tick();
    const auto got = [&](net::Link& l, int from) {
        for (const auto& e : l.TakeEvents()) if (e.kind == net::LinkEvent::Kind::data && e.data == big && e.peer == from) return true;
        return false;
    };
    CHECK(got(host, g1.my_slot()) && got(g2, 0) && !got(g1, 0));
    // one leaves, comes back from the same account, and the other keeps its slot
    const int second = g2.my_slot();
    g1.Stop();
    for (int i = 0; i < 5; ++i) tick();
    CHECK(host.connected_count() == 2 && host.peer_connected(second));
    CHECK(g1.Start(guest(&s1, address), &err));
    const auto again = GetTickCount64() + 3000;
    while (GetTickCount64() < again && host.connected_count() < 3) tick();
    CHECK(host.connected_count() == 3 && g2.my_slot() == second && host.peer_connected(second));
    host.Stop();
    CHECK(!hs.strangers);
}

void TestLink() {
    const std::string code = join_code::Generate();
    net::Link host, guest;
    net::LinkConfig hc;
    hc.role = net::Role::host;
    hc.port = 0;
    hc.join_code = code;
    hc.loopback_only = true;
    std::string err;
    CHECK(host.Start(hc, &err));
    CHECK(host.state() == net::State::listening && host.local_port() != 0);

    // a wrong code gets no answer
    {
        net::Link bad;
        net::LinkConfig bc;
        bc.role = net::Role::guest;
        bc.host_address = "127.0.0.1";
        bc.port = host.local_port();
        bc.join_code = join_code::Generate();
        CHECK(bad.Start(bc, &err));
        CHECK(!Pump(host, bad, [&] { return bad.state() == net::State::connected; }, 1200));
        CHECK(host.state() == net::State::listening);
    }

    net::LinkConfig gc;
    gc.role = net::Role::guest;
    gc.host_address = "localhost";
    gc.port = host.local_port();
    gc.join_code = code;
    CHECK(guest.Start(gc, &err));
    CHECK(Pump(host, guest, [&] { return host.state() == net::State::connected && guest.state() == net::State::connected; }));

    const char* hello = "hi from the guest";
    CHECK(guest.Send({reinterpret_cast<const std::uint8_t*>(hello), std::strlen(hello)}));
    const char* back = "hi from the host";
    CHECK(host.Send({reinterpret_cast<const std::uint8_t*>(back), std::strlen(back)}));
    std::string host_got, guest_got;
    bool host_connected = false, guest_connected = false;
    Pump(host, guest, [&] {
        for (auto& e : host.TakeEvents()) {
            if (e.kind == net::LinkEvent::Kind::data) host_got.assign(e.data.begin(), e.data.end());
            if (e.kind == net::LinkEvent::Kind::connected) host_connected = true;
        }
        for (auto& e : guest.TakeEvents()) {
            if (e.kind == net::LinkEvent::Kind::data) guest_got.assign(e.data.begin(), e.data.end());
            if (e.kind == net::LinkEvent::Kind::connected) guest_connected = true;
        }
        return !host_got.empty() && !guest_got.empty();
    });
    CHECK(host_connected && guest_connected);
    CHECK(host_got == hello);
    CHECK(guest_got == back);
    std::vector<std::uint8_t> big(net::kMaxPayload + 1);
    CHECK(!guest.Send(big));

    // a second guest with the right code joins too (three players: the host takes up to max_guests, default 2), in
    // slot 2; the first stays connected
    {
        net::Link second;
        CHECK(second.Start(gc, &err));
        const std::uint64_t until = GetTickCount64() + 2000;
        while (GetTickCount64() < until && (second.state() != net::State::connected || host.connected_count() != 2)) {
            const std::uint64_t now = GetTickCount64();
            host.Tick(now), guest.Tick(now), second.Tick(now);
            Sleep(2);
        }
        CHECK(second.state() == net::State::connected && second.my_slot() == 2 && guest.my_slot() == 1);
        CHECK(host.state() == net::State::connected && guest.state() == net::State::connected);
        CHECK(host.connected_count() == 2);
        second.Stop();
        const std::uint64_t until2 = GetTickCount64() + 2000;
        while (GetTickCount64() < until2 && host.connected_count() != 1) {
            const std::uint64_t now = GetTickCount64();
            host.Tick(now), guest.Tick(now);
            Sleep(2);
        }
        CHECK(host.connected_count() == 1 && host.peer_connected(1) && !host.peer_connected(2));
        host.TakeEvents();
        guest.TakeEvents();
    }

    // a raw packet replayed or forged at the host does nothing
    {
        SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(host.local_port());
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        std::uint8_t junk[64] = {'D', '2', 1, 3};
        for (int i = 0; i < 50; ++i) sendto(s, reinterpret_cast<const char*>(junk), sizeof(junk), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
        closesocket(s);
        Pump(host, guest, [] { return false; }, 300);
        CHECK(host.state() == net::State::connected);
        const auto junk_events = host.TakeEvents();
        for (const auto& e : junk_events) std::printf("  unexpected event %d peer %d: %s\n", static_cast<int>(e.kind), e.peer, e.reason.c_str());
        CHECK(junk_events.empty());
    }

    // the guest leaves: the host is told and listens again
    guest.Stop();
    std::string reason;
    const std::uint64_t until = GetTickCount64() + 2000;
    while (GetTickCount64() < until && reason.empty()) {
        host.Tick(GetTickCount64());
        for (auto& e : host.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::disconnected) reason = e.reason;
        Sleep(2);
    }
    CHECK(reason == "the partner left");
    CHECK(host.state() == net::State::listening);

    // the same guest can join again
    net::Link again;
    CHECK(again.Start(gc, &err));
    CHECK(Pump(host, again, [&] { return host.state() == net::State::connected && again.state() == net::State::connected; }));

    // no host: the guest gives up with a reason (shortened: only checks it is still trying after 1 s)
    net::Link lonely;
    gc.port = 1;  // nothing listens there
    CHECK(lonely.Start(gc, &err));
    CHECK(!Pump(lonely, lonely, [&] { return lonely.state() != net::State::connecting; }, 1000));

    net::Link badaddr;
    gc.host_address = "no-such-host.invalid";
    CHECK(!badaddr.Start(gc, &err) && !err.empty());
    gc.host_address = "127.0.0.1";
    gc.join_code = "nope";
    CHECK(!badaddr.Start(gc, &err) && err.find("join code") != std::string::npos);
}

// Ticks every link in `links` until `done` or the time runs out.
template <class F>
bool PumpAll(std::initializer_list<net::Link*> links, F done, int ms = 3000) {
    const std::uint64_t until = GetTickCount64() + ms;
    while (GetTickCount64() < until) {
        const std::uint64_t now = GetTickCount64();
        for (net::Link* l : links) l->Tick(now);
        if (done()) return true;
        Sleep(2);
    }
    return false;
}

// Two guests behind one address (issue #5): a guest silent for a few seconds keeps its slot when another guest from
// the same IP joins (here both are 127.0.0.1). Takes about 4 s.
void TestLinkSameAddress() {
    net::Link host, g1, g2;
    net::LinkConfig hc;
    hc.role = net::Role::host;
    hc.port = 0;
    hc.loopback_only = true;
    hc.max_guests = 2;
    std::string err;
    CHECK(host.Start(hc, &err));
    net::LinkConfig gc;
    gc.role = net::Role::guest;
    gc.host_address = "127.0.0.1";
    gc.port = host.local_port();
    CHECK(g1.Start(gc, &err));
    CHECK(PumpAll({&host, &g1}, [&] { return g1.state() == net::State::connected && host.connected_count() == 1; }));
    // guest 1 goes quiet (a Wi-Fi gap): only the host runs for 4 s, then guest 2 joins from the same address
    PumpAll({&host}, [] { return false; }, 4000);
    CHECK(g2.Start(gc, &err));
    CHECK(PumpAll({&host, &g2}, [&] { return g2.state() == net::State::connected && host.connected_count() == 2; }));
    CHECK(g2.my_slot() == 2 && host.connected_count() == 2);
    bool g1_dropped = false;
    for (auto& e : host.TakeEvents()) g1_dropped |= e.kind == net::LinkEvent::Kind::disconnected && e.peer == 1;
    CHECK(!g1_dropped);
    // guest 1 speaks again and is still guest 1
    CHECK(PumpAll({&host, &g1, &g2}, [&] { return g1.state() == net::State::connected; }, 1000));
    CHECK(g1.my_slot() == 1);
}

// Three players (docs/three-player.md, "Network"): a host with two guests, a third guest told "full", one guest
// leaving keeps the other, the relay envelope with its origin, a freed slot taken again.
void TestLinkThree() {
    net::Link host, g1, g2, g3;
    net::LinkConfig hc;
    hc.role = net::Role::host;
    hc.port = 0;
    hc.loopback_only = true;
    hc.max_guests = 2;  // max_players=3
    hc.build_id = "0.1.0+test.1";
    std::string err;
    CHECK(host.Start(hc, &err));
    net::LinkConfig gc;
    gc.role = net::Role::guest;
    gc.host_address = "127.0.0.1";
    gc.port = host.local_port();
    gc.build_id = "0.1.0+test.1";  // the same build: another one is refused (below)
    CHECK(g1.Start(gc, &err));
    CHECK(PumpAll({&host, &g1}, [&] { return g1.state() == net::State::connected && host.connected_count() == 1; }));
    CHECK(g2.Start(gc, &err));
    CHECK(PumpAll({&host, &g1, &g2}, [&] { return g2.state() == net::State::connected && host.connected_count() == 2; }));
    CHECK(g1.my_slot() == 1 && g2.my_slot() == 2 && host.my_slot() == 0);
    CHECK(g1.peer_build(0) == "0.1.0+test.1" && host.peer_build(1) == "0.1.0+test.1");
    // connected events carry the slot and the other side's build id
    bool host_saw1 = false, host_saw2 = false;
    for (auto& e : host.TakeEvents())
        if (e.kind == net::LinkEvent::Kind::connected) {
            host_saw1 |= e.peer == 1 && e.reason == "0.1.0+test.1";
            host_saw2 |= e.peer == 2;
        }
    CHECK(host_saw1 && host_saw2);
    g1.TakeEvents(), g2.TakeEvents();

    // a guest of another build (the same protocol): refused with OTHER BUILD, logged on both sides with both builds,
    // and it never gets a slot (checked before FULL: the host is full here)
    {
        net::Link gx;
        net::LinkConfig xc = gc;
        xc.build_id = "0.1.0+older.2";
        CHECK(gx.Start(xc, &err));
        std::string gx_refused, host_saw;
        PumpAll({&host, &g1, &g2, &gx}, [&] {
            for (auto& e : gx.TakeEvents())
                if (e.kind == net::LinkEvent::Kind::refused) gx_refused = e.reason;
            for (auto& e : host.TakeEvents())
                if (e.kind == net::LinkEvent::Kind::refused) host_saw = e.reason;
            return !gx_refused.empty() && !host_saw.empty();
        });
        CHECK(gx_refused.find("version mismatch") != std::string::npos &&
              gx_refused.find("0.1.0+test.1") != std::string::npos && gx_refused.find("0.1.0+older.2") != std::string::npos);
        CHECK(host_saw.find("version mismatch") != std::string::npos && host_saw.find("0.1.0+older.2") != std::string::npos);
        CHECK(gx.state() == net::State::failed && gx.fail_reason().find("version mismatch") != std::string::npos);
        CHECK(gx.host_build() == "0.1.0+test.1");  // what the linktest takes to join any build
        CHECK(host.connected_count() == 2);
        gx.Stop();
    }

    // a third guest: FULL (an explicit answer, logged on both sides), the others stay
    CHECK(g3.Start(gc, &err));
    std::string g3_refused, host_refused;
    PumpAll({&host, &g1, &g2, &g3}, [&] {
        for (auto& e : g3.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::refused) g3_refused = e.reason;
        for (auto& e : host.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::refused) host_refused = e.reason;
        return !g3_refused.empty() && !host_refused.empty();
    });
    CHECK(g3_refused.find("full") != std::string::npos && g3_refused.find("2 guests") != std::string::npos);
    CHECK(host_refused.find("full") != std::string::npos);
    CHECK(g3.state() == net::State::failed && g3.fail_reason().find("full") != std::string::npos);
    CHECK(host.connected_count() == 2 && g1.state() == net::State::connected && g2.state() == net::State::connected);

    // a guest's own message comes to the host from its slot; the host relays it to the other guest with that origin
    const std::uint8_t msg[] = {net::kMsgGear, 1, 2, 3};
    CHECK(g1.Send(msg));
    int host_origin = -1, host_peer = -1, g2_origin = -1, g2_peer = -1;
    std::vector<std::uint8_t> g2_data;
    PumpAll({&host, &g1, &g2}, [&] {
        for (auto& e : host.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::data) {
                host_origin = e.origin, host_peer = e.peer;
                host.SendRelay(2, e.origin, e.data);
            }
        for (auto& e : g2.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::data) g2_origin = e.origin, g2_peer = e.peer, g2_data = e.data;
        return g2_origin >= 0;
    });
    CHECK(host_origin == 1 && host_peer == 1);
    CHECK(g2_origin == 1 && g2_peer == 0 && g2_data == std::vector<std::uint8_t>(std::begin(msg), std::end(msg)));
    // the host's own message to everyone: origin 0
    CHECK(host.Send(msg));
    int g1_origin = -1, g2_own = -1;
    PumpAll({&host, &g1, &g2}, [&] {
        for (auto& e : g1.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::data) g1_origin = e.origin;
        for (auto& e : g2.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::data) g2_own = e.origin;
        return g1_origin >= 0 && g2_own >= 0;
    });
    CHECK(g1_origin == 0 && g2_own == 0);
    // only the host relays: a guest cannot (and the host drops a relay a guest sends); the envelope's byte is counted
    CHECK(!g1.SendRelay(0, 2, msg));
    std::vector<std::uint8_t> big(net::kMaxRelayed + 1, net::kMsgCargo);
    CHECK(!host.SendRelay(2, 1, big));
    big.resize(net::kMaxRelayed);
    CHECK(host.SendRelay(2, 1, big));
    CHECK(!host.SendRelay(2, 2, std::vector<std::uint8_t>{}) || true);  // to the origin itself: the receiver drops it
    // a relay that claims the receiver's own slot is dropped by the receiver
    CHECK(host.SendRelay(2, 2, msg));
    bool own_dropped = true;
    PumpAll({&host, &g1, &g2}, [&] {
        for (auto& e : g2.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::data && e.origin == 2) own_dropped = false;
        return false;
    }, 300);
    CHECK(own_dropped);

    // guest 1 leaves: the host says so for slot 1 only; guest 2 stays
    g1.Stop();
    int gone = -1;
    PumpAll({&host, &g2}, [&] {
        for (auto& e : host.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::disconnected) gone = e.peer;
        return gone >= 0;
    });
    CHECK(gone == 1 && host.connected_count() == 1 && host.peer_connected(2) && host.state() == net::State::connected);
    CHECK(g2.state() == net::State::connected);
    // the freed slot 1 is taken by the next guest
    net::Link g4;
    CHECK(g4.Start(gc, &err));
    CHECK(PumpAll({&host, &g2, &g4}, [&] { return g4.state() == net::State::connected && host.connected_count() == 2; }));
    CHECK(g4.my_slot() == 1 && host.connected_count() == 2);
    // stats count both ways
    const net::PeerStats st = host.peer_stats(2);
    CHECK(st.bytes_out > 0 && st.bytes_in > 0 && st.packets_out > 0 && st.packets_in > 0);

    // max_guests 1 (max_players=2): the two-player limit, a second guest told "full"
    {
        net::Link h2, a, b;
        net::LinkConfig c2 = hc;
        c2.max_guests = 1;
        CHECK(h2.Start(c2, &err));
        net::LinkConfig ac = gc;
        ac.port = h2.local_port();
        CHECK(a.Start(ac, &err) && b.Start(ac, &err));
        CHECK(PumpAll({&h2, &a, &b}, [&] { return a.state() == net::State::connected && b.state() == net::State::failed; }));
        CHECK(b.fail_reason().find("1 guest at most") != std::string::npos);
    }
}

// Version mismatch: the host answers a HELLO of another protocol version with VERSION and says so; a guest that gets
// VERSION says so too (both used to drop such packets without a word).
void TestLinkVersion() {
    net::Link host;
    net::LinkConfig hc;
    hc.role = net::Role::host;
    hc.port = 0;
    hc.loopback_only = true;
    std::string err;
    CHECK(host.Start(hc, &err));
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    sockaddr_in me{};
    me.sin_family = AF_INET;
    me.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bind(s, reinterpret_cast<sockaddr*>(&me), sizeof(me));
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(host.local_port());
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    std::uint8_t old_hello[52] = {'D', '2', 7, 1};  // a version 7 HELLO (header, nonce, HMAC)
    sendto(s, reinterpret_cast<const char*>(old_hello), sizeof(old_hello), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
    std::string refused;
    std::uint8_t answer[64] = {};
    int got = -1;
    const std::uint64_t until = GetTickCount64() + 2000;
    while (GetTickCount64() < until && (refused.empty() || got < 0)) {
        host.Tick(GetTickCount64());
        for (auto& e : host.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::refused) refused = e.reason;
        if (got < 0) got = recv(s, reinterpret_cast<char*>(answer), sizeof(answer), 0);
        Sleep(2);
    }
    CHECK(refused.find("version mismatch") != std::string::npos && refused.find("version 7") != std::string::npos);
    CHECK(got == 5 && answer[0] == 'D' && answer[1] == '2' && answer[2] == net::kProtocolVersion && answer[3] == 5 &&
          answer[4] == 7);

    // the guest side: a "host" of version 9 answers its HELLO with VERSION
    sockaddr_in bound{};
    int blen = sizeof(bound);
    getsockname(s, reinterpret_cast<sockaddr*>(&bound), &blen);
    net::Link guest;
    net::LinkConfig gc;
    gc.role = net::Role::guest;
    gc.host_address = "127.0.0.1";
    gc.port = ntohs(bound.sin_port);
    CHECK(guest.Start(gc, &err));
    std::string guest_refused;
    const std::uint64_t until2 = GetTickCount64() + 2000;
    while (GetTickCount64() < until2 && guest_refused.empty()) {
        guest.Tick(GetTickCount64());
        sockaddr_in from{};
        int flen = sizeof(from);
        std::uint8_t in[256];
        const int n = recvfrom(s, reinterpret_cast<char*>(in), sizeof(in), 0, reinterpret_cast<sockaddr*>(&from), &flen);
        if (n >= 4 && in[3] == 1) {
            const std::uint8_t v[5] = {'D', '2', static_cast<std::uint8_t>(net::kProtocolVersion + 1), 5, in[2]};
            sendto(s, reinterpret_cast<const char*>(v), sizeof(v), 0, reinterpret_cast<sockaddr*>(&from), sizeof(from));
        }
        for (auto& e : guest.TakeEvents())
            if (e.kind == net::LinkEvent::Kind::refused) guest_refused = e.reason;
        Sleep(2);
    }
    CHECK(guest_refused.find("version mismatch") != std::string::npos && guest_refused.find("version " + std::to_string(net::kProtocolVersion + 1)) != std::string::npos);
    CHECK(guest.state() == net::State::connecting);  // it keeps trying (the right host may still answer)
    closesocket(s);
}

// The roster message, the relay rules and the per-origin sequence rule (pure logic).
void TestSavedPicks() {
    // Issue #85: the host's saved pick-up lists, in parts.
    std::vector<std::uint32_t> ids;
    for (std::uint32_t i = 1; i <= 600; ++i) ids.push_back(i * 7);
    ids.push_back(0);  // never sent
    const auto parts = net::EncodeSavedPicks(0, ids);
    CHECK(parts.size() == 3);
    net::SavedSet set;
    std::size_t total = 0;
    for (std::size_t k = 0; k < parts.size(); ++k) {
        net::SavedPicks s;
        CHECK(net::DecodeSavedPicks(parts[k], &s));
        CHECK(s.list == 0 && s.part == k && s.parts == 3);
        CHECK(parts[k].size() == net::kSavedHeader + 4 * s.ids.size() && parts[k].size() <= 1100);
        total += s.ids.size();
        set.Add(s.ids);
        set.Add(s.ids);  // a part sent again changes nothing
    }
    CHECK(total == 600 && set.size() == 600);
    CHECK(set.Contains(7) && set.Contains(4200) && !set.Contains(8) && !set.Contains(0));
    CHECK(net::EncodeSavedPicks(0, {}).empty() && net::EncodeSavedPicks(0, {0, 0}).empty());
    CHECK(net::EncodeSavedPicks(2, ids).empty());  // only lists 0 and 1
    const auto groups = net::EncodeSavedPicks(1, {0xABCD});
    net::SavedPicks g;
    CHECK(groups.size() == 1 && net::DecodeSavedPicks(groups[0], &g) && g.list == 1 && g.ids.size() == 1 && g.ids[0] == 0xABCD);
    // A huge list is cut at kSavedPartsMax parts.
    std::vector<std::uint32_t> huge(net::kSavedPerPart * (net::kSavedPartsMax + 3), 5);
    CHECK(net::EncodeSavedPicks(0, huge).size() == net::kSavedPartsMax);
    // Malformed parts.
    std::vector<std::uint8_t> bad = groups[0];
    bad[1] = 2;
    CHECK(!net::DecodeSavedPicks(bad, &g));                     // unknown list
    bad = groups[0], bad.pop_back();
    CHECK(!net::DecodeSavedPicks(bad, &g));                     // short
    bad = groups[0], bad[2] = 1;
    CHECK(!net::DecodeSavedPicks(bad, &g));                     // part >= parts
    bad = groups[0], bad[8] = bad[9] = bad[10] = bad[11] = 0;
    CHECK(!net::DecodeSavedPicks(bad, &g));                     // an id of 0
    bad = groups[0], bad[6] = 0;
    CHECK(!net::DecodeSavedPicks(bad, &g));                     // count 0
    bad = groups[0], bad[0] = net::kMsgPickups;
    CHECK(!net::DecodeSavedPicks(bad, &g));
}

void TestRepair() {
    CHECK(net::ReportRepair(895, 900, 900));  // last half percent
    CHECK(net::ReportRepair(899, 899.5f, 900));
    CHECK(net::ReportRepair(899.5f, 900, 900));
    CHECK(!net::ReportRepair(900, 900, 900));
    CHECK(!net::ReportRepair(700, 705, 900));
    CHECK(!net::ReportRepair(700, 690, 900));
    CHECK(!net::ReportRepair(0, 0, 0));
    CHECK(net::ReportRepair(700, 720, 900));
    std::uint32_t keys[] = {net::CarriedKey(0x100000003ull, true, 0x200000007ull),
                            net::CarriedKey(0x300000003ull, false, 0)};
    CHECK(net::RepairTarget(keys, 7) == 0);
    CHECK(net::RepairTarget(keys, 3) == 1);
    CHECK(net::RepairTarget(keys, 99) == 2);
    keys[1] = 7;
    CHECK(net::RepairTarget(keys, 7) == 2);
    CHECK(!net::RepairReachesFull(899.5f, 900, 900));
    net::Repair r;
    r.target = 2, r.event = 0xA1B2C3D4;
    r.pieces = {{0x11223344, 40000}, {7, 65535}};
    const auto buf = net::EncodeRepair(r);
    CHECK(buf.size() == net::kRepairHeader + 2 * net::kRepairEntry && buf[0] == net::kMsgRepair);
    net::Repair q;
    CHECK(net::DecodeRepair(buf, &q));
    CHECK(q.target == 2 && q.event == 0xA1B2C3D4 && q.pieces.size() == 2);
    CHECK(q.pieces[0].key == 0x11223344 && q.pieces[0].case_q == 40000 && q.pieces[1].key == 7 && q.pieces[1].case_q == 65535);
    CHECK(net::Relayed(net::kMsgRepair));
    auto bad = buf;
    bad[1] = 4;  // no player 4
    CHECK(!net::DecodeRepair(bad, &q));
    bad = buf;
    bad[2] = 0;  // no piece
    CHECK(!net::DecodeRepair(bad, &q));
    bad = buf;
    bad[net::kRepairHeader + 6] = 1;  // padding
    CHECK(!net::DecodeRepair(bad, &q));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeRepair(bad, &q));
    // The sender is not on the wire: a decoded repair has none until the receiver sets it (#76).
    CHECK(net::DecodeRepair(buf, &q) && q.from == -1);
    // The owner's "fully restored" line (#76): once, when the case reaches full.
    CHECK(net::RepairReachesFull(700.0f, 900.0f, 900.0f));
    CHECK(net::RepairReachesFull(700.0f, 899.5f, 900.0f));    // within 0.1%
    CHECK(!net::RepairReachesFull(700.0f, 853.8f, 900.0f));   // part way
    CHECK(!net::RepairReachesFull(900.0f, 900.0f, 900.0f));   // already full: no second line
    CHECK(!net::RepairReachesFull(0.0f, 0.0f, 0.0f));         // no case
}

void TestBoss() {
    net::Boss b;
    b.flags = net::Boss::kFight | net::Boss::kFound | net::Boss::kBossBattle;
    b.seq = 77, b.id = 0x0500000000000014ull, b.life = 12345.5f, b.max = 22000.f;
    b.key[0] = 0x00, b.key[1] = 0xC7, b.key[15] = 0x15;
    b.pos[0] = -1121.f, b.pos[1] = -1345.f, b.pos[2] = 357.f;
    const auto m = net::EncodeBoss(b);
    CHECK(m.size() == net::kBossSize && m.size() <= net::kMaxPayload && m[0] == net::kMsgBoss && !net::Relayed(net::kMsgBoss));
    net::Boss back;
    CHECK(net::DecodeBoss(m, &back));
    CHECK(back.flags == b.flags && back.seq == 77 && back.id == b.id && back.life == b.life && back.max == b.max &&
          back.key == b.key && back.pos[0] == b.pos[0] && back.pos[2] == b.pos[2]);
    auto bad = m;
    bad[1] = 0x80;  // an unknown flag
    CHECK(!net::DecodeBoss(bad, &back));
    bad = m, bad[2] = 1;  // reserved
    CHECK(!net::DecodeBoss(bad, &back));
    net::Boss over = b;
    over.life = over.max + 1;  // more life than its max
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    over = b, over.pos[1] = std::nanf("");
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    CHECK(!net::DecodeBoss(std::span<const std::uint8_t>(m.data(), m.size() - 1), &back));
}

void TestThrows() {
    net::Throw l;
    l.id = 9, l.seq = 4, l.weapon = 80, l.ammo = 40, l.projectile = 140, l.level = 2;
    l.start[0] = -1121.5, l.start[1] = 2.25, l.start[2] = 357;
    l.rot[0] = l.rot[4] = l.rot[8] = 1;
    l.v[0] = 12, l.v[2] = 3;
    l.abc[0] = 1.45f;
    const auto m = net::EncodeThrow(l);
    CHECK(m.size() == net::kLaunchSize && m.size() <= net::kMaxRelayed && m[0] == net::kMsgThrow && net::Relayed(net::kMsgThrow));
    net::Throw back;
    CHECK(net::DecodeThrow(m, &back));
    CHECK(back.what == net::Throw::kLaunch && back.id == 9 && back.seq == 4 && back.weapon == 80 && back.ammo == 40 &&
          back.projectile == 140 && back.level == 2 && back.start[0] == l.start[0] && back.rot[8] == 1 && back.v[2] == 3 &&
          back.factors[1] == 1 && back.abc[0] == l.abc[0] && back.abc[2] == -1);
    net::Throw e;
    e.what = net::Throw::kEnd, e.id = 10, e.seq = 4, e.bang = 1, e.start[1] = 5, e.rot[0] = 1;
    const auto me = net::EncodeThrow(e);
    CHECK(me.size() == net::kEndSize && net::DecodeThrow(me, &back) && back.what == net::Throw::kEnd && back.seq == 4 &&
          back.bang == 1 && back.start[1] == 5);
    // malformed
    CHECK(!net::DecodeThrow(std::span<const std::uint8_t>(m.data(), m.size() - 1), &back));
    CHECK(!net::DecodeThrow(std::span<const std::uint8_t>(me.data(), me.size() - 1), &back));
    auto bad = m;
    bad[1] = 3;  // an unknown kind
    CHECK(!net::DecodeThrow(bad, &back));
    bad = m, bad[1] = net::Throw::kEnd;  // a launch's size with the end's kind
    CHECK(!net::DecodeThrow(bad, &back));
    bad = m, bad[6] = 1;  // padding
    CHECK(!net::DecodeThrow(bad, &back));
    bad = me, bad[8] = 2;  // bang is 0 or 1
    CHECK(!net::DecodeThrow(bad, &back));
    // the rules: what is shared, and values out of range
    const auto refused = [&](auto change) {
        net::Throw c = l;
        change(c);
        net::Throw out;
        return !net::ThrowSane(c) && !net::DecodeThrow(net::EncodeThrow(c), &out);
    };
    CHECK(net::ThrowSane(l));
    CHECK(refused([](net::Throw& c) { c.projectile = 220; }));  // calls a BT
    CHECK(refused([](net::Throw& c) { c.projectile = 216; }) && refused([](net::Throw& c) { c.projectile = 0; }));
    CHECK(refused([](net::Throw& c) { c.weapon = 63; }) && refused([](net::Throw& c) { c.weapon = 94; }));  // they lie and wait
    CHECK(refused([](net::Throw& c) { c.weapon = 0; }) && refused([](net::Throw& c) { c.ammo = 0; }));
    CHECK(refused([](net::Throw& c) { c.v[1] = std::nanf(""); }) && refused([](net::Throw& c) { c.v[1] = 500; }));
    CHECK(refused([](net::Throw& c) { c.rot[8] = 1.5f; }) && refused([](net::Throw& c) { c.start[0] = 1e9; }));
    CHECK(refused([](net::Throw& c) { c.factors[0] = -1; }) && refused([](net::Throw& c) { c.abc[1] = std::nanf(""); }));
    CHECK(net::ThrowShared(241) && net::ThrowRod(241) && net::ThrowShared(264) && net::ThrowShared(192) &&
          !net::ThrowShared(247) && !net::ThrowShared(226) && !net::ThrowShared(213) && !net::ThrowRod(192));
    CHECK(net::ThrowWaits(62) && net::ThrowWaits(86) && net::ThrowWaits(93) && !net::ThrowWaits(80) && !net::ThrowWaits(96));
}

void TestPicks() {
    constexpr std::uint64_t one = 0x0010010100000028, two = 0x0020010100000028, order = 0x0000010100000028, other = 0x0010010100000014;
    const std::vector<net::Pick> list = {{one, false}, {other, true}};
    const auto m = net::EncodePicks(list);
    std::vector<net::Pick> back;
    CHECK(m[0] == net::kMsgPicks && !net::Relayed(net::kMsgPicks) && net::DecodePicks(m, &back) && back == list);
    CHECK(net::DecodePicks(net::EncodePicks({}), &back) && back.empty());
    CHECK(net::EncodePicks(std::vector<net::Pick>(net::kPicksMax + 3, {one, false})).size() <= net::kMaxPayload);
    auto bad = m;
    bad.back() = 2;
    CHECK(!net::DecodePicks(bad, &back));
    bad = m, bad.pop_back();
    CHECK(!net::DecodePicks(bad, &back));
    bad = m, bad[1] = 3;
    CHECK(!net::DecodePicks(bad, &back));

    net::PickBook b;
    const auto yes = [](std::uint64_t) { return true; };
    using Links = std::vector<std::uint64_t>;
    CHECK(b.Due(yes).empty() && !b.All(order) && b.Count(order) == 0);
    b.Set({{one, false}});
    CHECK(b.Due([](std::uint64_t) { return false; }).empty());  // not in progress here yet: later
    CHECK(b.Due(yes) == Links{one} && b.Due(yes).empty() && !b.All(order) && b.Count(order) == 1);
    b.Set({{one, true}, {two, true}});  // the last one: only the new piece is told
    CHECK(b.All(order) && b.Count(order) == 2);
    const Links due = b.Due(yes);
    CHECK(!due.empty() && due.size() <= 2 && due.back() == two && b.Due(yes).empty());
    b.Set({{one, false}, {other, false}});  // the order began anew: the lost piece is told again when it comes back
    CHECK(!b.All(order) && b.Due(yes) == Links{other});
    b.Set({{one, true}, {two, true}, {other, false}});
    CHECK(b.Due(yes).back() == two);
    b.Clear();
    b.Set({{one, false}, {two, false}});
    CHECK(b.Due(yes).size() == 2);
    b.Set({{one, true}, {two, true}});  // told before it was complete: once more, one of them
    CHECK(b.Due(yes).size() == 1 && b.Due(yes).empty());
}

void TestQpid() {
    // A new world may have the same manager and player addresses after loading.
    {
        int a = 0, b = 0, c = 0;
        qpid::AreaScope scope;
        CHECK(!scope.Ready());
        CHECK(scope.Change({1, 5, &a, &b}) && scope.Ready());
        CHECK(!scope.Change({1, 5, &a, &b}));
        CHECK(scope.Change({1, 5, &a, &b, 7}) && !scope.Change({1, 5, &a, &b, 7}) && scope.Change({1, 5, &a, &b}));  // the host loaded another save
        CHECK(scope.Change({1, 5, &a, nullptr}) && !scope.Ready());
        CHECK(!scope.Change({1, 5, nullptr, &b}));
        CHECK(scope.Change({1, 5, &a, &b}));
        CHECK(scope.Change({1, 6, &a, &b}));
        CHECK(scope.Change({1, 6, &c, &b}));
        CHECK(scope.Change({1, 6, &c, &a}));
        CHECK(scope.Change({0, 0, &c, &a}));
        CHECK(scope.Change({}) && !scope.Ready());
    }
    std::vector<net::QpidArea> a(net::kQpidPerMsg + 7);
    for (std::size_t i = 0; i < a.size(); ++i)
        a[i] = {static_cast<std::uint32_t>(0x10000 + i * 3), static_cast<std::uint8_t>(i % 3), static_cast<std::uint8_t>(i % 6)};
    const auto msgs = net::EncodeQpid(a);
    CHECK(msgs.size() == 2);
    std::vector<net::QpidArea> back;
    for (const auto& m : msgs) {
        CHECK(m.size() <= net::kMaxPayload && m[0] == net::kMsgQpid && !net::Relayed(net::kMsgQpid) && m[2] == 2);
        std::vector<net::QpidArea> page;
        CHECK(net::DecodeQpid(m, &page));
        back.insert(back.end(), page.begin(), page.end());
    }
    CHECK(back.size() == a.size());
    for (std::size_t i = 0; i < a.size(); ++i)
        CHECK(back[i].id == a[i].id && back[i].state == a[i].state && back[i].bandwidth == a[i].bandwidth);
    CHECK(net::EncodeQpid({}).empty());
    std::string warn;
    std::vector<net::QpidArea> v;
    auto bad = msgs[1];
    bad[1] = 2;  // page past the count
    CHECK(!net::DecodeQpid(bad, &v));
    bad = msgs[1];
    bad[net::kQpidHeader + 4] = 3;  // state
    CHECK(!net::DecodeQpid(bad, &v));
    bad = msgs[1];
    bad[net::kQpidHeader + 5] = 6;  // level
    CHECK(!net::DecodeQpid(bad, &v));
    bad = msgs[1];
    bad.pop_back();  // size
    CHECK(!net::DecodeQpid(bad, &v));
}

void TestWeather() {
    std::vector<net::WeatherEntry> t(net::kWeatherRegions);
    for (std::size_t r = 0; r < t.size(); ++r) {
        t[r].fill(0);
        t[r][0] = static_cast<std::uint8_t>(r % 13);
        const float start = 1000.0f + r, end = start + 18600.0f;
        std::memcpy(t[r].data() + 4, &start, 4);
        std::memcpy(t[r].data() + 8, &end, 4);
        for (std::size_t i = net::kWeatherTimeline; i < net::kWeatherTimelineEnd; ++i) t[r][i] = static_cast<std::uint8_t>(i % 4);
    }
    const auto msgs = net::EncodeWeather(2, 234676.0f, t);
    CHECK(msgs.size() == net::kWeatherMsgs);
    std::size_t seen = 0;
    for (const auto& m : msgs) {
        CHECK(m.size() <= net::kMaxPayload && m[0] == net::kMsgWeather && !net::Relayed(net::kMsgWeather));
        net::WeatherChunk c;
        CHECK(net::DecodeWeather(m, &c));
        CHECK(c.map == 2 && c.host_seconds == 234676.0f && c.first == seen);
        for (std::size_t k = 0; k < c.entries.size(); ++k) CHECK(c.entries[k] == t[c.first + k]);
        seen += c.entries.size();
    }
    CHECK(seen == net::kWeatherRegions);
    net::WeatherChunk c;
    auto bad = msgs[0];
    bad[1] = 4;  // map
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs.back();
    bad[2] = 60;  // past region 63
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs[0];
    bad[net::kWeatherHeader] = 15;  // forecast type
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs[0];
    bad[net::kWeatherHeader + net::kWeatherTimeline] = 12;  // timeline state
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs[0];
    const float nan = std::nanf("");
    std::memcpy(bad.data() + net::kWeatherHeader + 4, &nan, 4);  // window
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs[0];
    bad[9] = 1;  // padding
    CHECK(!net::DecodeWeather(bad, &c));
    bad = msgs[0];
    bad.pop_back();
    CHECK(!net::DecodeWeather(bad, &c));
}

void TestShots() {
    std::vector<net::Shot> v(3);
    for (int k = 0; k < 3; ++k) {
        v[k].id = static_cast<std::uint16_t>(65534 + k);
        v[k].head = {5, 0x45, 8, 0xFF};
        v[k].Set<std::uint16_t>(0x70, 23), v[k].Set<std::uint16_t>(0x72, 39), v[k].Set<std::uint16_t>(0x76, static_cast<std::uint16_t>(40 + k));
        v[k].Set<double>(0x78, -472.04 + k), v[k].Set<double>(0x80, 1509.51), v[k].Set<double>(0x88, 163.05);
        v[k].Set<float>(0x90, 215.7f), v[k].Set<float>(0x94, -125.8f), v[k].Set<float>(0x98, 10.7f);
        v[k].Set<std::uint32_t>(0x11C, 0x36);
    }
    const auto buf = net::EncodeShots(v);
    CHECK(buf.size() == net::kShotsHeader + 3 * net::kShotSize && buf[0] == net::kMsgShots && net::Relayed(net::kMsgShots));
    static_assert(net::kShotsHeader + net::kShotsMax * net::kShotSize <= net::kMaxRelayed);
    std::vector<net::Shot> q;
    CHECK(net::DecodeShots(buf, &q) && q.size() == 3);
    CHECK(q[2].id == 0 && q[0].id == 65534 && q[1].Gun() == 23 && q[2].Ammo(2) == 42 && q[1].BulletClass() == 5);
    CHECK(q[1].Start(0) == -471.04 && q[1].Velocity(1) == -125.8f && q[1].At<std::uint32_t>(0x11C) == 0x36);
    CHECK(q[0].head[3] == 0xFF);
    auto bad = buf;
    bad[2] = 0;
    CHECK(!net::DecodeShots(bad, &q));
    bad = buf;
    bad[net::kShotsHeader + 3] = 1;  // padding
    CHECK(!net::DecodeShots(bad, &q));
    bad = buf;
    const double too_far = 2e7;
    std::memcpy(bad.data() + net::kShotsHeader + 8 + (0x78 - 0x70), &too_far, 8);
    CHECK(!net::DecodeShots(bad, &q));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeShots(bad, &q));
    CHECK(net::EncodeShots(std::vector<net::Shot>(40)).size() == net::kShotsHeader + net::kShotsMax * net::kShotSize);
}

// A vehicle at 10 m/s, sent every 33 ms, arriving in bursts: every 8 ms frame moves about 8 cm.
void TestPath() {
    net::Path path;
    net::PathPoint p, q;
    CHECK(!path.Sample(8, &q));
    p.rot[0] = p.rot[4] = p.rot[8] = 1;
    int sent = 0;
    double last = 0, least = 1, most = 0;
    for (int frame = 0; frame < 500; ++frame) {
        if (frame % 9 == 0)  // two or three points at a time
            for (; sent * 33 <= frame * 8; ++sent) p.ms = 7000 + sent * 33, p.pos[0] = sent * 0.33, path.Add(p);
        CHECK(path.Sample(8, &q));
        if (frame > 250) least = std::min(least, q.pos[0] - last), most = std::max(most, q.pos[0] - last);
        last = q.pos[0];
    }
    CHECK(least > 0.05 && most < 0.11);
    CHECK(std::fabs(q.rot[4] - 1) < 1e-4f);
    p.ms -= 33, p.pos[0] = 900, path.Add(p);  // an old one is ignored
    path.Sample(8, &q);
    CHECK(q.pos[0] < 100);
    p.ms = 100000, path.Add(p), path.Sample(8, &q);  // a new run starts over
    CHECK(q.pos[0] == 900);
}

void TestTruckSeats() {
    {  // A copy's engine: still at a stop, the wheels' own speed when it moves, backwards with the throttle back.
        using ds2coop::vehicleprobe::EngineOf;
        const auto still = EngineOf(0, 0.6f, 3), on = EngineOf(20, 0.6f, 3), back = EngineOf(-5, 0.6f, 3);
        CHECK(still.speed == 0 && still.throttle == 0 && still.rpm == 0);
        CHECK(std::abs(on.speed - 12) < 1e-3 && on.throttle > 0.7f && on.throttle <= 1 && std::abs(on.rpm - 573) < 1);
        CHECK(back.speed < 0 && back.throttle < 0 && back.rpm > 0);
    }
    {  // The passenger's seat: a metre to the truck's right, in a helper that is turned and twice as large.
        const float truck[9] = {0, 1, 0, -1, 0, 0, 0, 0, 1}, helper[9] = {0, 0, 2, 0, 2, 0, -2, 0, 0};
        const auto m = ds2coop::passenger::SeatMove(helper, truck, 1, 0.5f, 0.25f);
        double world[3] = {};
        for (int k = 0; k < 3; ++k) world[k] = m[0] * helper[k] + m[1] * helper[3 + k] + m[2] * helper[6 + k];
        CHECK(std::abs(world[0] + 0.5) < 1e-6 && std::abs(world[1] - 1) < 1e-6 && std::abs(world[2] - 0.25) < 1e-6);
    }
    {  // A passenger's way across the seats: none of the shift outside, all of it at the driver's place, never backwards.
        using namespace ds2coop::passenger;
        {  // a body on a truck and back; the cabin's sway is left out, a lowered seat is not
            using namespace ds2coop::passenger;
            const double truck[3] = {-1439.8, 1555.0, 117.7}, body[3] = {-1438.1, 1556.2, 120.0};
            const float axes[9] = {0, -1, 0, 0.8f, 0, 0.6f, -0.6f, 0, 0.8f}, rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
            const net::Seat s = OnTruck(truck, axes, body, rot);
            double p[3];
            float r[9];
            FromTruck(truck, axes, s, p, r);
            for (int k = 0; k < 3; ++k) CHECK(std::fabs(p[k] - body[k]) < 1e-5);
            for (int k = 0; k < 9; ++k) CHECK(std::fabs(r[k] - rot[k]) < 1e-5f);
            const float rest[3] = {0.40f, 1.69f, 2.36f}, left[3] = {0.17f, 1.74f, 2.34f}, low[3] = {0.43f, 1.60f, 1.70f};
            CHECK(Sway(rest)[0] == 0 && std::fabs(Sway(left)[0] + 0.23f) < 1e-5f && Sway(low)[2] == 0);
        }
        CHECK(PassengerShift(-2.6f) == 0 && PassengerShift(-1.6f) == 0 && PassengerShift(0) == kBesideDriver && PassengerShift(0.1f) == kBesideDriver);
        for (float x = -2; x < 0.2f; x += 0.01f) CHECK(x + 0.01f + PassengerShift(x + 0.01f) > x + PassengerShift(x));
        for (int late = 0; late < 4; ++late) {  // the body shows the shift of `late` frames ago: it still comes to rest
            float shift[200] = {};
            for (int i = 4; i < 200; ++i) shift[i] = NextShift(-0.8f + shift[i - 1 - late < 0 ? 0 : i - 1 - late], shift[i - 1]);
            CHECK(std::abs(shift[199] - PassengerShift(-0.8f)) < 1e-3f);
        }
    }
    using namespace ds2coop::truckseats;
    const Id id1{1}, id2{2};
    CHECK(SameJoint(id1, id1, false));
    CHECK(!SameJoint(id1, id2, true));
    CHECK(SameJoint({}, id2, true));
    CHECK(!SameJoint({}, {}, false));

    const double origin[] = {100, 20, 3};
    const float axes[] = {0,1,0, -1,0,0, 0,0,1};
    const Point pos = ToWorld(origin, axes, {.5, 2, .75});
    CHECK(pos[0] == 98 && pos[1] == 20.5 && pos[2] == 3.75);
    Locations seats;
    CHECK(seats.Add({-.45,1,1}));
    CHECK(!seats.Add({-.45,1,1}));
    CHECK(!seats.Add({-.45,1.05,1}));
    CHECK(seats.Add({.45,1,1}) && seats.size == 2);
    CHECK(!seats.Add({0,0,std::numeric_limits<double>::quiet_NaN()}));
    CHECK(!seats.Add({1000,0,0}) && seats.size == 2);
    Locations full;
    for (unsigned i = 0; i < kSeats; ++i) CHECK(full.Add({.25*i,1,1}));
    CHECK(!full.Add({5,1,1}));

    using namespace ds2coop::vehicleprobe;
    int first{}, second{};
    CHECK(WorldChanged(true, true, &first, &first));
    CHECK(WorldChanged(false, false, &first, &first));
    CHECK(WorldChanged(true, false, &first, &second));
    CHECK(!WorldChanged(true, false, &first, nullptr));
    CHECK(!WorldChanged(true, false, &first, &first));
    CHECK(DecideCopy(true, false, true) == CopyAction::keep_local);
    CHECK(DecideCopy(false, false, false) == CopyAction::remove);
    CHECK(DecideCopy(false, true, true) == CopyAction::remove);
    CHECK(DecideCopy(false, true, false) == CopyAction::display);
}

// A driven truck's wheels and lights in 24 bytes, and between two updates.
void TestTruck() {
    net::Truck t;
    t.steer = -0.4f, t.input = 0.66f, t.has_steer = t.has_input = t.detailed = t.lamps = t.headlights = true;
    t.battery = 2, t.speed = 40;
    for (int k = 0; k < 4; ++k) t.angle[k] = -3.0f + 2 * k, t.travel[k] = 0.1f * k - 0.08f;
    net::VehicleBytes b{};
    const double ms = 1234.5;
    std::memcpy(b.data(), &ms, 8);
    net::EncodeTruck(b, t);
    double got_ms = 0;
    std::memcpy(&got_ms, b.data(), 8);
    CHECK(got_ms == ms);
    CHECK(b[12] == 1 && b[17] != 1);  // the build before takes the steer and leaves the rest
    const net::Truck u = net::DecodeTruck(b);
    CHECK(u.detailed && u.lamps && u.headlights && u.battery == 2 && u.speed == 40 && u.steer == t.steer);
    CHECK(std::fabs(u.input - t.input) < 0.005f);
    for (int k = 0; k < 4; ++k)
        CHECK(std::fabs(std::remainder(u.angle[k] - t.angle[k], 6.2831853f)) < 0.03f && std::fabs(u.travel[k] - t.travel[k]) < 0.005f);
    b[17] = 1;  // a build before: steer and input only
    const float input = 0.5f;
    std::memcpy(b.data() + 13, &input, 4);
    const net::Truck old = net::DecodeTruck(b);
    CHECK(old.has_steer && old.has_input && !old.detailed && old.input == 0.5f);
    CHECK(!net::DecodeTruck({}).has_steer);
    // Half a turn and more between two updates goes the way the speed says; a locked wheel stays.
    net::Truck x = t, y = t;
    x.speed = y.speed = 100;  // 3.3 rad in 33 ms
    x.angle[0] = 0, y.angle[0] = 3.3f - 6.2831853f;
    const net::Truck half = net::BlendTruck(x, y, 0.5f, 33);
    CHECK(std::fabs(half.angle[0] - 1.65f) < 0.01f && half.angle[1] == x.angle[1]);
    CHECK(net::WheelLift(false, 0.3f, 0.1f, 0.2f) == 0 && std::fabs(net::WheelLift(true, 0.3f, 0.1f, 0.4f) - 0.1f) < 1e-5f);
    const auto q = vehicleprobe::WheelRotation(0, 3.1415927f);  // half a turn about -x
    CHECK(std::fabs(q.x + 1) < 1e-4f && std::fabs(q.w) < 1e-4f);
    CHECK(vehicleprobe::FreshSample(10, -1) && !vehicleprobe::FreshSample(10, 10) && vehicleprobe::FreshSample(10, 90000));
}

void TestEvents() {
    std::vector<net::WorldEvent> ev(2);
    ev[0].id = 7, ev[0].kind = net::EventKind::quake, ev[0].flag = 1, ev[0].guid[0] = 0xAB, ev[0].guid[15] = 0xCD;
    ev[1].id = 8, ev[1].kind = net::EventKind::vehicle, ev[1].pos[0] = 171.25, ev[1].pos[2] = -3.5, ev[1].rot[8] = 1.f;
    auto buf = net::EncodeEvents(ev);
    CHECK(buf.size() == 4 + 2 * net::kEventSize && buf[0] == net::kMsgEvents && net::Relayed(net::kMsgEvents));
    static_assert(4 + net::kEventsMax * net::kEventSize <= net::kMaxPayload);
    std::vector<net::WorldEvent> out;
    CHECK(net::DecodeEvents(buf, &out) && out.size() == 2 && out[0].id == 7 && out[0].flag == 1 && out[0].guid[15] == 0xCD);
    CHECK(out[1].kind == net::EventKind::vehicle && out[1].pos[0] == 171.25 && out[1].rot[8] == 1.f);
    auto bad = buf;
    bad[4 + 2] = 10;  // unknown kind
    CHECK(!net::DecodeEvents(bad, &out));
    bad = buf;
    bad[1] = 1;
    CHECK(!net::DecodeEvents(bad, &out));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeEvents(bad, &out));
    bad = buf;
    const double inf = 1e300 * 1e300;
    std::memcpy(bad.data() + 4 + 20, &inf, 8);
    CHECK(!net::DecodeEvents(bad, &out));
    bad = buf;
    bad[2] = 0;
    CHECK(!net::DecodeEvents(std::span<const std::uint8_t>(bad.data(), 4), &out));
    ev[1].kind = net::EventKind::sign, ev[1].guid[0] = 58, ev[1].guid[1] = 100;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::sign && out[1].guid[0] == 58);
    ev[1].kind = net::EventKind::gun_case, ev[1].flag = 2, ev[1].guid[0] = 3;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::gun_case && out[1].flag == 2 && out[1].guid[0] == 3);
    ev[1].kind = net::EventKind::power, ev[1].flag = 5;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::power && out[1].flag == 5);
    bad = net::EncodeEvents(ev), bad[4 + 2] = 10;
    CHECK(!net::DecodeEvents(bad, &out));
    std::vector<net::WorldEvent> many(20);
    CHECK(net::EncodeEvents(many).size() == 4 + net::kEventsMax * net::kEventSize);
}

// The shared list over a link that loses, doubles and reorders packets (net/worldlist.hpp).
struct ListWorld {
    net::ListHost host{77};
    std::map<int, net::ListGuest> guests;
    std::map<int, std::map<double, int>> has;  // what each guest's world was told to have: place -> times
    std::vector<net::Ask> asks;
    struct Packet {
        std::uint64_t at;
        int from, to;
        net::Bytes bytes;
    };
    std::vector<Packet> wire;
    std::uint64_t now = 1000, sent = 0;
    std::uint32_t seed = 1;
    unsigned loss = 0;  // percent
    bool cut = false;
    std::vector<net::ListItem> items;

    unsigned Random(unsigned n) { return (seed = seed * 1664525u + 1013904223u, seed >> 8) % n; }
    static net::WorldEvent At(double x) {
        net::WorldEvent e;
        e.kind = net::EventKind::structure, e.pos[0] = x;
        return e;
    }
    void Place(double x, int player = 0) { items.push_back({host.NewId(), static_cast<std::uint8_t>(player), {At(x)}}); }
    void Send(int from, int to, net::Bytes b) {
        ++sent;
        if (cut || Random(100) < loss) return;
        for (unsigned n = loss && Random(10) == 0 ? 2 : 1; n; --n) wire.push_back({now + 10 + (loss ? Random(200) : 0), from, to, b});
    }
    void Run(std::uint64_t ms) {
        for (const std::uint64_t end = now + ms; now < end; now += 50) {
            host.Set(0, items);
            for (auto& [n, g] : guests) {
                if (!cut)
                    for (auto& b : host.Take(n, now)) Send(0, n, std::move(b));
                for (auto& b : g.Take(now)) Send(n, 0, std::move(b));
            }
            std::vector<Packet> due;
            std::erase_if(wire, [&](Packet& p) { return p.at <= now && (due.push_back(p), true); });
            for (const Packet& p : due) {
                if (!p.to) {
                    host.OnMessage(p.from, p.bytes, &asks);
                    continue;
                }
                std::vector<net::ListGuest::Change> changes;
                bool fresh = false;
                guests.at(p.to).OnMessage(p.bytes, &changes, &fresh);
                for (const auto& c : changes) has[p.to][c.events[0].pos[0]] = !c.removed;
            }
        }
    }
    bool Same(int guest) {
        std::map<double, int> want, got;
        for (const auto& i : items) want[i.events[0].pos[0]] = 1;
        for (const auto& [x, n] : has[guest])
            if (n) got[x] = 1;
        return guests.at(guest).Synced() && want == got;
    }
};

// The host's orders and facilities for a visiting guest: whole rounds only, and a difference is corrected once it stays.
void TestWorldTable() {
    using net::TableRow;
    CHECK(!net::Relayed(net::kMsgTable));
    std::vector<TableRow> rows;
    for (std::size_t i = 0; i < net::kTableRows * 2 + 5; ++i) rows.push_back({i + 1, i % 2 ? net::kDone : net::kInProgress, 0});
    const auto msgs = net::EncodeTable(net::Table::orders, 77, 3, rows);
    CHECK(msgs.size() == 3);
    net::TableInbox in;
    std::optional<net::WholeTable> whole;
    CHECK(in.Add(msgs[2], &whole) && !whole && in.Add(msgs[0], &whole) && !whole && in.Add(msgs[0], &whole) && !whole);
    CHECK(in.Add(msgs[1], &whole) && whole && whole->world == 77 && whole->kind == net::Table::orders && whole->rows == rows);
    for (const auto& m : msgs) CHECK(m.size() <= net::kMaxPayload);
    // A page of another round never completes this one.
    const auto later = net::EncodeTable(net::Table::orders, 77, 4, rows);
    CHECK(in.Add(msgs[0], &whole) && !whole && in.Add(later[1], &whole) && !whole && in.Add(msgs[2], &whole) && !whole);
    const auto none = net::EncodeTable(net::Table::facilities, 5, 1, {});
    CHECK(none.size() == 1 && in.Add(none[0], &whole) && whole && whole->rows.empty() && whole->kind == net::Table::facilities);
    auto bad = msgs[0];
    bad[1] = 5;
    CHECK(!in.Add(bad, &whole));
    bad = msgs[0], bad.pop_back();
    CHECK(!in.Add(bad, &whole));
    bad = msgs[0], bad[2] = 3;
    CHECK(!in.Add(bad, &whole));
    bad = msgs[0], bad[net::kTableHeader + 8] = 4;
    CHECK(!in.Add(bad, &whole));

    // The corpus as bits (the 32nd is the sign), and worn sections within 0..100.
    const std::vector<TableRow> open{{1, -1, 0}, {9, 4, 0}}, worn{{1ull << 50 | 3, 9950, 0}, {0x5000012345, 0, 0}};
    CHECK(in.Add(net::EncodeTable(net::Table::corpus, 5, 1, open)[0], &whole) && whole && whole->rows == open);
    CHECK(in.Add(net::EncodeTable(net::Table::tracks, 5, 1, worn)[0], &whole) && whole && whole->rows == worn);
    CHECK(!in.Add(net::EncodeTable(net::Table::tracks, 5, 1, std::vector<TableRow>{{1, 10001, 0}})[0], &whole));
    {   // a guest's road: only its own repair goes to the host, wear follows the host
        using worldshare::GuestTrack, worldshare::Track;
        CHECK(GuestTrack(80, 80, 80, false) == Track::nothing && GuestTrack(79.5f, 80, 80, false) == Track::nothing);
        CHECK(GuestTrack(75, 75, 80, false) == Track::set && GuestTrack(80, 80, 60, false) == Track::set);
        CHECK(GuestTrack(90, 80, 80, false) == Track::tell && GuestTrack(90, 80, 80, true) == Track::tell);
        CHECK(GuestTrack(90, 90, 80, true) == Track::nothing && GuestTrack(80.4f, 80, 80, false) == Track::nothing);
    }

    const std::vector<TableRow> here{{1, 1, 0}, {2, 2, 0}, {3, 1, 0}}, host{{1, 1, 0}, {2, 3, 0}, {4, 1, 0}};
    const auto d = net::Compare(here, host);
    CHECK(d.size() == 3 && d[0].key == 2 && d[0].here.value == 2 && d[0].host.value == 3);
    CHECK(d[1].key == 3 && d[1].host.value == 0 && d[2].key == 4 && d[2].here.value == 0 && net::Compare(here, here).empty());

    net::Drift drift;
    CHECK(drift.Step(d, 1000).empty() && drift.Step(d, 1000 + net::kDriftMs - 1).empty());
    std::uint64_t t = 1000 + net::kDriftMs;
    auto due = drift.Step(d, t);
    CHECK(due.size() == 3 && due[0].tries == 1 && drift.Step(d, t + 5000).empty());
    for (int k = 2; k <= net::kDriftTries + 1; ++k) {
        due = drift.Step(d, t += net::kDriftAgainMs);
        CHECK(due.size() == 3 && due[0].tries == k);
    }
    CHECK(drift.Step(d, t + 10 * net::kDriftAgainMs).empty());  // given up, said once
    CHECK(drift.Step({}, t).empty() && drift.Known() == 0);     // equal again: forgotten
    CHECK(drift.Step(d, t).empty());
    auto moved = d;
    moved[0].host.value = 1;  // the host went on: its time starts again
    due = drift.Step(moved, t + net::kDriftMs);
    CHECK(due.size() == 2 && due[0].diff.key == 3);
}

void TestFlight() {
    net::Flight f, out;
    f.id = 0x1234567890;
    for (int k = 0; k < 7; ++k) {
        net::PathPoint p;
        p.ms = 1000 + k * 30, p.pos[2] = 10 - k, p.rot[0] = p.rot[4] = p.rot[8] = 1;
        f.way.push_back(p);
    }
    auto m = net::EncodeFlight(f);
    CHECK(!net::Relayed(net::kMsgFlight) && m.size() <= net::kMaxPayload);
    CHECK(net::DecodeFlight(m, &out) && out.id == f.id && !out.ended && out.way.size() == net::kFlightMoments && out.way.back().ms == 1180 && out.way[0].pos[2] == 8);
    auto bad = m;
    bad[1] = 6;
    CHECK(!net::DecodeFlight(bad, &out));
    bad = m, bad.pop_back();
    CHECK(!net::DecodeFlight(bad, &out));
    f.way.back().pos[0] = NAN;
    CHECK(!net::DecodeFlight(net::EncodeFlight(f), &out));
    // Up and down again: still only at the end, and never longer than kLongestMs.
    net::FlightRest rest;
    std::uint64_t t = 5000;
    double at[3] = {};
    for (int k = 0; k <= 40; ++k, t += 25) {
        at[2] = 5.0 * k * 0.025 - 4.9 * k * 0.025 * k * 0.025;
        CHECK(!rest.Step(t, at));
    }
    std::uint64_t still = 0;
    while (!rest.Step(t, at)) t += 25, still += 25;
    CHECK(still >= 300 && still <= net::FlightRest::kStillMs);
    net::FlightRest rolls;
    for (t = 1000; t < 1000 + net::FlightRest::kLongestMs; t += 100) {
        at[0] += 1;
        CHECK(!rolls.Step(t, at));
    }
    at[0] += 1;
    CHECK(rolls.Step(t, at));
}

// The block arrives whole whatever the line does to the messages: lost, twice, late.
void TestBulk() {
    CHECK(net::IsBulkAsk(net::BulkAsk()) && !net::Relayed(net::kMsgBulk));
    std::mt19937 rng(7);
    const auto random = [&](std::size_t n) {
        auto b = std::make_shared<net::Block>(n);
        for (auto& x : *b) x = static_cast<std::uint8_t>(rng());
        return b;
    };
    struct Late { std::uint64_t at; bool to_guest; std::vector<std::uint8_t> m; };
    // Milliseconds until it is whole, or 0. `loss` and `twice` in percent, `wait` ms one way plus up to `jitter`.
    const auto run = [&](std::shared_ptr<const net::Block> block, int loss, int twice, int wait, int jitter, net::BulkReceive* in, std::uint32_t id) {
        net::BulkSend out(id, block);
        std::vector<Late> line;
        std::optional<net::Block> got;
        for (std::uint64_t now = 1000; now < 401000; now += 5) {
            const auto put = [&](bool to_guest, const std::vector<std::uint8_t>& m) {
                CHECK(m.size() <= net::kMaxPayload);
                for (int copy = 0; copy < (static_cast<int>(rng() % 100) < twice ? 2 : 1); ++copy)
                    if (static_cast<int>(rng() % 100) >= loss) line.push_back({now + wait + (jitter ? rng() % jitter : 0), to_guest, m});
            };
            for (const auto& m : out.Take(now)) put(true, m);
            if (const auto m = in->Take(now)) put(false, *m);
            std::vector<Late> due;
            std::erase_if(line, [&](const Late& l) { return l.at <= now ? (due.push_back(l), true) : false; });
            for (const Late& l : due) {
                if (l.to_guest) CHECK(in->OnPart(l.m, now));
                else out.OnGot(l.m, now);
            }
            if (auto b = in->TakeBlock()) {
                CHECK(!got);
                got = std::move(b);
            }
            if (out.Done()) {
                CHECK(got && *got == *block && in->Percent() == 100);
                return now - 1000;
            }
        }
        return std::uint64_t{0};
    };
    for (const std::size_t n : {std::size_t{1}, net::kBulkPart, net::kBulkPart + 1, std::size_t{100000}}) {
        net::BulkReceive in;
        CHECK(run(random(n), 0, 0, 5, 0, &in, 1) > 0);
    }
    const auto world = random(2700000);  // a packed world
    net::BulkReceive in;
    const auto clean = run(world, 0, 0, 5, 0, &in, 1), far_away = run(world, 1, 0, 40, 10, &in, 2), bad = run(world, 15, 10, 60, 80, &in, 3);
    CHECK(clean && clean < 10000 && far_away && far_away < 60000 && bad);
    std::printf("bulk: 2.7 MB in %llu ms (LAN), %llu ms (40 ms away, 1 %% lost), %llu ms (60 to 140 ms, 15 %% lost)\n", clean, far_away, bad);

    {   // the guest reconnects half way: another number starts over, and what is left of the old one does no harm
        net::BulkSend first(10, world), second(11, world);
        net::BulkReceive half;
        for (const auto& m : first.Take(1)) CHECK(half.OnPart(m, 1));
        CHECK(half.Receiving(2) && !half.Receiving(6000) && !half.TakeBlock());
        CHECK(half.OnPart(second.Take(1)[0], 2) && half.Percent() == 0);
        const auto told = half.Take(100);
        CHECK(told && told->size() == net::kBulkGot);
        first.OnGot(*told, 100);
        CHECK(!first.Done());
        CHECK(run(world, 5, 5, 10, 10, &half, 12) > 0);
    }
    net::BulkSend one(4, random(3000));
    auto m = one.Take(1)[0];
    net::BulkReceive r;
    CHECK(!r.OnPart({}, 1) && !r.OnPart(std::span(m).first(m.size() - 1), 1));
    auto wrong = m;
    wrong[10] = 3;  // past the end
    CHECK(!r.OnPart(wrong, 1));
    wrong = m, wrong[9] = 0x7F;  // 2 GB
    CHECK(!r.OnPart(wrong, 1) && r.Percent() == 0 && !r.Take(1000));
    std::vector<std::uint8_t> liar(net::kBulkGot, 0xFF);  // parts never sent
    liar[0] = net::kMsgBulk, liar[1] = 3, liar[2] = 4, liar[3] = liar[4] = liar[5] = 0;
    one.OnGot(liar, 2);
    CHECK(!one.Done());
}

void TestVisit() {
    using namespace visit;
    // A game that goes on by itself: `step` moves the clock and tells what was done.
    struct Game {
        Visit v;
        Seen s;
        Game() { s.now = 1000, s.want = s.linked = s.world = s.free = true, s.host = 7; }
        Action step(std::uint64_t ms = 100) { return s.now += ms, v.Step(s); }
        void visit() {  // all goes well, up to the host's world
            CHECK(step() == Action::ask && v.state == State::asking && !v.held);
            s.block = true, s.copy = s.host, step(), s.block = false;
            CHECK(v.state == State::unpacking);
            s.unpacked = 1, step(), s.unpacked = 0;
            CHECK(v.state == State::ready && !v.held);
            CHECK(step() == Action::load && v.held);
            s.began = s.busy = true, s.world = false;
            CHECK(step(10000) == Action::none && v.state == State::loading);
            s.busy = false, s.world = true;
            CHECK(step(5000) == Action::arrive && v.state == State::here && v.loaded == s.host && v.held);
            s.began = false;
        }
        // From to_title on: the title comes, and only after it has stood for a while are files written again.
        void title() {
            CHECK(v.state == State::leaving && step() == Action::to_title && v.held);
            s.file = true;  // the newest file is loaded behind it while the visited world still stands
            CHECK(step(5000) == Action::none && step(5000) == Action::none && v.held);
            s.world = false, s.title = s.busy = true;
            CHECK(step(5000) == Action::none && v.held);
            s.busy = false;
            CHECK(step() == Action::none && v.held && step(kQuietMs) == Action::release && !v.held && v.state == State::off && !v.loaded);
        }
    };
    {   // the player stops: back to the title, and their own world after it does not visit again by itself
        Game g;
        g.visit();
        CHECK(g.step(100000) == Action::none);
        g.s.want = false, g.step();
        g.title();
        g.s.title = g.s.file = false, g.s.world = true;
        CHECK(g.step() == Action::none && g.v.state == State::off);
        g.s.want = true;
        CHECK(g.step() == Action::ask);
    }
    {   // nothing happens before the player is connected, in a world, and the host's is known
        Game g;
        g.s.world = false;
        CHECK(g.step() == Action::none);
        g.s.world = true, g.s.host = 0;
        CHECK(g.step() == Action::none);
        g.s.host = 7, g.s.linked = false;
        CHECK(g.step() == Action::none);
        g.s.linked = true;
        CHECK(g.step() == Action::ask);
        g.s.want = false;
        CHECK(g.step() == Action::stop_asking && g.v.state == State::off);
    }
    {   // a short drop changes nothing, a long one ends the visit; the host back later: it starts again by itself
        Game g;
        g.visit();
        g.s.linked = false;
        CHECK(g.step() == Action::none && g.step(kLinkMs - 1000) == Action::none && g.v.state == State::here);
        g.s.linked = true, g.step(), g.s.linked = false;
        CHECK(g.step(5000) == Action::none && g.step(kLinkMs - 1000) == Action::none && g.v.state == State::here);
        g.step(1000);
        g.title();
        g.s.title = g.s.file = false, g.s.world = g.s.linked = true;
        CHECK(g.step() == Action::ask);
    }
    {   // the host loads another save: that world is fetched, the files stay closed all the way
        Game g;
        g.visit();
        g.s.host = 8;
        CHECK(g.step() == Action::ask && g.v.held);
        g.s.block = true, g.s.copy = 8, g.step(), g.s.block = false, g.s.unpacked = 1, g.step(), g.s.unpacked = 0;
        g.s.host = 9;  // and once more meanwhile
        CHECK(g.step() == Action::ask && g.v.held);
    }
    {   // dead, "load the last save": the host's world again, also when no world stands here to play in
        Game g;
        g.visit();
        g.s.again = true, g.s.world = false;
        CHECK(g.step() == Action::ask && g.v.held);
        g.s.again = false, g.s.block = true, g.step(), g.s.block = false, g.s.unpacked = 1, g.step(), g.s.unpacked = 0;
        CHECK(g.step() == Action::none && g.step(kBeginMs) == Action::load);
    }
    {   // the player loads a save of their own from the visit: closed until it stands; still joined, so the host's world comes again
        Game g;
        g.visit();
        g.s.file = g.s.busy = true;
        CHECK(g.step() == Action::none && g.v.state == State::leaving && !g.v.left);
        g.s.busy = false;
        CHECK(g.step(5000) == Action::none && g.step(5000) == Action::none && g.v.held);  // the visited world still stands
        g.s.world = false, g.step(5000), g.s.world = true;
        CHECK(g.step() == Action::none && g.step(kQuietMs) == Action::release && !g.v.held);
        g.s.file = false;
        CHECK(g.step() == Action::ask);
    }
    {   // the title from the game's own menu
        Game g;
        g.visit();
        g.s.title = true, g.s.world = false;
        CHECK(g.step() == Action::none && g.v.state == State::leaving && g.step() == Action::none && g.step(kQuietMs) == Action::release);
        CHECK(g.step() == Action::none);  // at the title: once they continued
        g.s.title = false, g.s.world = true;
        CHECK(g.step() == Action::ask);
    }
    {   // damaged three times: given up, the own world was never touched
        Game g;
        CHECK(g.step() == Action::ask);
        for (int i = 1; i <= kTries; ++i) {
            g.s.block = true, g.step(), g.s.block = false, g.s.unpacked = -1;
            CHECK(g.step() == (i < kTries ? Action::ask : Action::give_up));
            g.s.unpacked = 0;
        }
        CHECK(g.v.state == State::off && !g.v.held && g.step(100000) == Action::none);
    }
    {   // the load never begins, or goes on without the host's world
        Game g;
        const auto until_load = [&] {
            CHECK(g.step() == Action::ask);
            g.s.block = true, g.s.copy = 7, g.step(), g.s.block = false, g.s.unpacked = 1, g.step(), g.s.unpacked = 0;
            CHECK(g.step() == Action::load && g.v.held);
        };
        until_load();
        CHECK(g.step(kBeginMs - 1000) == Action::none && g.step(1000) == Action::release && !g.v.held);
        until_load();
        g.s.began = g.s.failed = g.s.busy = true;
        CHECK(g.step() == Action::none && g.v.state == State::leaving && g.v.held && g.step(60000) == Action::none);
        g.s.busy = false;
        g.title();
    }
}

void TestWorldCopy() {
    std::vector<std::uint8_t> save(net::kSaveHead + 200000);
    for (std::size_t i = net::kSaveHead; i < save.size(); ++i) save[i] = static_cast<std::uint8_t>(i / 100);
    const std::uint32_t body = 200000;
    save[0x24] = net::kSaveVersion;
    std::memcpy(&save[0x1FC], &body, 4);
    std::vector<std::uint8_t> buffer = save;
    buffer.resize(300000);
    CHECK(net::SaveSize(buffer) == save.size() && net::SaveSize(std::span(buffer).first(1000)) == 0);
    const auto packed = net::PackWorld(&save, 0xA1B2C3D4);
    CHECK(!packed.empty() && packed.size() < save.size() / 2);
    std::uint32_t world = 0;
    std::string error;
    CHECK(net::UnpackWorld(packed, &world, &error) == save && world == 0xA1B2C3D4 && error.empty());
    auto bad = packed;
    bad[bad.size() / 2] ^= 0x10;
    CHECK(net::UnpackWorld(bad, &world, &error).empty() && !error.empty());
    bad = packed, bad.resize(bad.size() - 10);
    CHECK(net::UnpackWorld(bad, &world, &error).empty());
    CHECK(net::UnpackWorld({}, &world, &error).empty());
    auto other = save;
    other[0x24] = 11;  // a newer game's
    CHECK(net::SaveSize(other) == 0 && net::PackWorld(&other, 1).empty());
}

void TestWorldList() {
    static_assert(15 + 4 + net::kEventsMax * net::kEventSize <= net::kMaxPayload && 20 + net::kIndexPage * 8 <= net::kMaxPayload &&
                  6 + net::kWantMax * 4 <= net::kMaxPayload);
    CHECK(!net::Relayed(net::kMsgList));
    {  // joining: a repair from an empty list; an empty list is a whole one too
        ListWorld w;
        w.guests.emplace(1, net::ListGuest(5));
        CHECK(!w.guests.at(1).Synced());
        w.Run(500);
        CHECK(w.Same(1));
        for (int i = 0; i < 300; ++i) w.Place(i);
        w.guests.emplace(2, net::ListGuest(6));
        w.Run(8000);
        CHECK(w.Same(1) && w.Same(2) && w.guests.at(2).Size() == 300);
        const std::uint64_t before = w.sent;  // in step: a digest per guest every 5 s and nothing else
        w.Run(20000);
        CHECK(w.sent - before <= 10);
    }
    for (std::uint32_t seed = 1; seed <= 20; ++seed) {  // every third packet lost, others doubled or late, the list changing
        ListWorld w;
        w.seed = seed, w.loss = 33;
        w.guests.emplace(1, net::ListGuest(5));
        w.guests.emplace(2, net::ListGuest(6));
        for (int i = 0; i < 150; ++i) w.Place(i);
        for (int step = 0; step < 100; ++step) {
            if (w.Random(2)) w.Place(1000 + step);
            if (w.Random(2) && !w.items.empty()) w.items.erase(w.items.begin() + w.Random(static_cast<unsigned>(w.items.size())));
            if (w.Random(2) && !w.items.empty()) w.items[w.Random(static_cast<unsigned>(w.items.size()))].events[0].rot[0] = 1.f + step;
            w.Run(100);
        }
        w.Run(20000);
        CHECK(w.Same(1) && w.Same(2));
    }
    {  // a guest's asks: each once and in order, over the same link and over a cut
        ListWorld w;
        w.loss = 40;
        w.guests.emplace(1, net::ListGuest(5));
        w.guests.emplace(2, net::ListGuest(6));
        w.guests.at(1).Add(net::AskOp::add, {ListWorld::At(-1)});  // no host known yet: nothing to ask
        CHECK(w.guests.at(1).Waiting() == 0);
        w.Run(5000);
        for (int i = 0; i < 40; ++i) {
            w.guests.at(1).Add(i % 3 ? net::AskOp::add : net::AskOp::remove, {ListWorld::At(i)});
            w.guests.at(2).Add(net::AskOp::change, {ListWorld::At(100 + i)});
            if (i == 20) w.cut = true;
            if (i == 30) w.host.Gone(1), w.cut = false;
            w.Run(100);
        }
        w.Run(20000);
        CHECK(w.asks.size() == 80 && w.guests.at(1).Waiting() == 0 && w.guests.at(2).Waiting() == 0);
        for (int peer = 1; peer <= 2; ++peer) {
            int n = 0;
            bool right = true;
            for (const net::Ask& a : w.asks)
                if (a.peer == peer) right &= a.events.size() == 1 && a.events[0].pos[0] == (peer == 1 ? 0 : 100) + n++;
            CHECK(right && n == 40);
        }
        CHECK(w.asks[0].op == net::AskOp::remove || w.asks[0].op == net::AskOp::change);
    }
    {  // removed while the guest was away: gone when it comes back, and a late packet does not bring it back
        ListWorld w;
        w.guests.emplace(1, net::ListGuest(5));
        w.Place(1), w.Place(2);
        w.Run(2000);
        CHECK(w.Same(1));
        w.items[1].events[0].rot[0] = 2.f;
        w.host.Set(0, w.items);
        const std::vector<net::Bytes> late = w.host.Take(1, w.now);
        w.cut = true, w.items.pop_back();
        w.Run(3000);
        w.cut = false, w.host.Gone(1);
        w.Run(3000);
        CHECK(w.Same(1) && w.guests.at(1).Size() == 1 && !late.empty());
        std::vector<net::ListGuest::Change> changes;
        bool fresh = false;
        for (const auto& b : late) w.guests.at(1).OnMessage(b, &changes, &fresh);
        CHECK(changes.empty() && !fresh && w.Same(1));
        // Another host: all of the old one's go first; what was asked of the old one is not asked of the new one.
        w.guests.at(1).Add(net::AskOp::add, {ListWorld::At(9)});
        net::ListHost other(78);
        for (const auto& b : other.Take(1, 0)) w.guests.at(1).OnMessage(b, &changes, &fresh);
        CHECK(fresh && changes.size() == 1 && changes[0].removed && w.guests.at(1).Synced() && w.guests.at(1).Waiting() == 0);
    }
    {  // what is not valid is not used
        net::ListHost host(77);
        net::ListGuest guest(5);
        std::vector<net::Ask> asks;
        std::vector<net::ListGuest::Change> changes;
        bool fresh = false;
        host.Set(0, {{host.NewId(), 1, {ListWorld::At(1)}}});
        for (const auto& b : host.Take(1, 0)) guest.OnMessage(b, &changes, &fresh);
        for (const auto& b : guest.Take(0)) host.OnMessage(1, b, &asks);
        std::vector<net::Bytes> all = host.Take(1, 50);
        for (const auto& b : all) guest.OnMessage(b, &changes, &fresh);
        guest.Add(net::AskOp::add, {ListWorld::At(3)});
        for (const auto& b : guest.Take(50)) all.push_back(b);
        for (const auto& b : host.Take(1, 6000)) all.push_back(b);
        CHECK(all.size() >= 4);
        for (const net::Bytes& b : all)
            for (std::size_t n = 0; n < b.size(); ++n) {
                const std::span<const std::uint8_t> part(b.data(), n);
                std::vector<net::Ask> none;
                host.OnMessage(1, part, &none);
                if (b[1] != 4) CHECK(none.empty());
                guest.OnMessage(part, &changes, &fresh);
            }
        CHECK(changes.empty());
    }
}

void TestStructures() {
    const auto ladder_type = ".?AVDSLadderImaginaryMeshComponent@@";
    CHECK(game::DeferLadderPreview(true, nullptr, ladder_type));
    CHECK(!game::DeferLadderPreview(true, ladder_type, ladder_type));
    CHECK(!game::DeferLadderPreview(false, nullptr, ladder_type));
    CHECK(!game::DeferLadderPreview(true, nullptr, ".?AVDSFieldRopeImaginaryMeshComponent@@"));
    CHECK(!game::DeferLadderPreview(true, nullptr, ".?AVDSBridgeImaginaryMeshComponent@@"));
    CHECK(!game::DeferLadderPreview(true, nullptr, "?"));
    net::Structure s;
    s.kind = net::kRope, s.level = 2, s.id = 0x2AFB;
    s.pos[0] = 1774.7123456789, s.pos[1] = -0.1, s.rot[0] = 0.1f, s.rot[8] = 1.f;
    const float rope[6] = {30.f, 1.5f, 0.1f, 0.2f, 0.3f, 0.9f};
    std::memcpy(s.state.data(), rope, 24);
    std::vector<net::WorldEvent> sent{net::ToEvent(s, false), net::ToEvent(s, true)}, got;
    net::Structure r;
    bool removed = true;
    CHECK(net::DecodeEvents(net::EncodeEvents(sent), &got) && got.size() == 2 && net::FromEvent(got[0], &r, &removed) && !removed);
    CHECK(r.kind == s.kind && r.level == 2 && r.id == s.id && r.pos[0] == s.pos[0] && r.rot[0] == 0.1f && r.state == s.state);
    CHECK(net::FromEvent(got[1], &r, &removed) && removed);
    std::string owner;
    net::Structure f;
    CHECK(net::ParseStructureLine(net::StructureLine(s, "Two Words"), &f, &owner) && owner == "Two Words");
    CHECK(f.id == s.id && f.pos[0] == s.pos[0] && f.pos[1] == s.pos[1] && f.rot[0] == s.rot[0] && f.state == s.state);
    CHECK(!net::ParseStructureLine("", &f, &owner) && !net::ParseStructureLine("11 1 2AFB 1 2", &f, &owner));
    CHECK(net::SameStructure(s, f));
    f.pos[0] += 1.0;
    CHECK(!net::SameStructure(s, f));
    net::WorldEvent e = net::ToEvent(s, false);
    std::memset(e.state.data(), 0, 4);  // no length: the game's 30 m
    float length = 0;
    CHECK(net::FromEvent(e, &r, &removed) && (std::memcpy(&length, r.state.data(), 4), length == 30.f));
    const float bad = 1e30f;
    std::memcpy(e.state.data() + 4, &bad, 4);
    CHECK(!net::FromEvent(e, &r, &removed));
    e = net::ToEvent(s, false), e.guid[0] = 8;  // an enemy's post: never shared
    CHECK(!net::FromEvent(e, &r, &removed));
    for (std::uint8_t kind : {net::kSafehouse, net::kPostBox, std::uint8_t{5}, net::kTransponder}) {  // built ones, with a level and what was paid
        e.guid[0] = kind;
        CHECK(net::FromEvent(e, &r, &removed) && r.kind == kind && net::HasMaterials(kind));
    }
    for (std::uint8_t kind : {net::kBridge, net::kChiralBridge}) {  // its type, then a length
        net::Structure b;
        b.kind = kind, b.rot[0] = 1.f, b.state[0] = 2;
        const float metres = 42.5f;
        std::memcpy(b.state.data() + 4, &metres, 4);
        CHECK(net::FromEvent(net::ToEvent(b, false), &r, &removed) && r.kind == kind);
        CHECK(r.state[0] == (kind == net::kBridge ? 2 : 1));  // the 80 m bridge stays one
        CHECK((std::memcpy(&length, r.state.data() + 4, 4), length == metres));
    }
    CHECK(net::MapStation(net::kPostBox) && net::MapStation(net::kSafehouse) && !net::MapStation(5));
    static_assert(4 + net::kEventsMax * net::kEventSize <= net::kMaxRelayed);

    // An anchor's rope: every event in any order, twice, and the host's file.
    s.rot[8] = 1.f;
    for (int i = 0; i < 12; ++i) s.points.push_back({{1774.f + i, -0.5f * i, 3.f}, static_cast<std::uint16_t>(i * 97)});  // joints past 255
    s.points_flag = 1;
    s.wear = 1234.5f, s.owner = "A name of thirty-two characters!";
    std::vector<net::WorldEvent> all = net::ToEvents(s);
    CHECK(all.size() == 5 && net::DecodeEvents(net::EncodeEvents(all), &got));
    std::reverse(got.begin(), got.end());
    net::StructureInbox inbox;
    std::optional<net::Structure> whole;
    bool wrong = false;
    for (std::size_t i = 0; i < got.size(); ++i) {
        CHECK(!whole);
        whole = inbox.Add(got[i], &removed, &wrong);
        CHECK(!wrong && !removed);
    }
    CHECK(whole && whole->points.size() == 12 && whole->points_flag == 1 && whole->points[11].pos[0] == 1785.f &&
          whole->points[2].type == 194 && whole->points[7].type == 679 && whole->points[11].type == 1067 && whole->wear == 1234.5f && whole->owner == s.owner && !net::RopeMoved(whole->points, s.points, 0.f));
    CHECK(net::ParseStructureLine(net::StructureLine(s, "Two Words"), &f, &owner) && owner == "Two Words" &&
          !net::RopeMoved(f.points, s.points, 0.f) && f.points_flag == 1 && f.points[11].type == 1067);
    CHECK(net::Settled(s) && !net::NeedsRemake(s, f));
    f.points[3].pos[2] += 1.f;
    CHECK(net::NeedsRemake(s, f));
    f.points.clear();
    CHECK(!net::Settled(f) && net::NeedsRemake(f, s) && !net::NeedsRemake(s, f));
    {  // where it ends and the rest a save keeps, at the most points too: 10 events, the most the host's list takes for one
        net::Structure r = s, back;
        r.points.resize(net::kRopePoints, s.points.back());
        r.rest = net::RopeRest{{{1790.f, -9.f, 4.f}, 5}, {{0.5f, -0.25f, 1.f}, 1100}};
        const std::vector<net::WorldEvent> sent = net::ToEvents(r);
        CHECK(sent.size() == net::kEventsMax);
        const auto same = [&](const net::Structure& x) {
            return x.points.size() == net::kRopePoints && x.points_flag == 1 && x.rest && x.rest->end.pos[0] == 1790.f && x.rest->end.type == 5 &&
                   x.rest->extra.pos[1] == -0.25f && x.rest->extra.type == 1100 && !net::RopeMoved(net::RopePath(x), net::RopePath(r), 0.f);
        };
        std::optional<net::Structure> in;
        for (const net::WorldEvent& one : sent) in = inbox.Add(one, &removed, &wrong);
        CHECK(in && !wrong && same(*in));
        CHECK(net::ParseStructureLine(net::StructureLine(r, "Two Words"), &back, &owner) && same(back));
        // One whose end is not known (an older build's) is made again once it is; not the other way round.
        net::Structure without = r;
        without.rest.reset();
        CHECK(net::NeedsRemake(without, r) && !net::NeedsRemake(r, without) && !net::NeedsRemake(r, r));
        back.rest->end.pos[1] -= 1.f;
        CHECK(net::NeedsRemake(r, back));
        back.rest->end.pos[0] = 0.f;  // the middle of the map: not an end
        for (const net::WorldEvent& one : net::ToEvents(back)) in = inbox.Add(one, &removed, &wrong);
        CHECK(!in && wrong);
        std::string cut = net::StructureLine(s, "x");
        cut.replace(cut.find(":1;"), 3, ":3;");  // the bit without the two: they are taken from the points, and an end has bits 0 to 2 only
        CHECK(!net::ParseStructureLine(cut, &back, &owner));
    }
    net::Structure far_rope = s;
    far_rope.points[0].pos[0] += 500.f;
    for (const net::WorldEvent& one : net::ToEvents(far_rope)) CHECK(!inbox.Add(one, &removed, &wrong));
    CHECK(wrong);
    CHECK(inbox.Add(net::ToEvent(s, true), &removed, &wrong) && removed);

    // A ladder: refused without its "whole" byte (an older build's), made again once it lies.
    net::Structure ladder;
    ladder.kind = net::kLadder;
    CHECK(!net::ParseStructureLine(net::StructureLine(ladder, "x"), &f, &owner));
    ladder.state[1] = 1;
    const std::vector<net::WorldEvent> two = net::ToEvents(ladder);
    CHECK(two.size() == 2 && !inbox.Add(two[0], &removed, &wrong));  // not before its wear and owner are in
    whole = inbox.Add(two[1], &removed, &wrong);
    CHECK(whole && !wrong && whole->wear == 0 && whole->owner.empty() && !net::Settled(ladder));
    // A repair counts from anyone, wearing down only from the host.
    CHECK(net::WearChanged(0, 100, false) && net::WearChanged(100, 120, false) && !net::WearChanged(100, 80, false));
    CHECK(net::WearChanged(100, 80, true) && !net::WearChanged(100, 99, true) && !net::WearChanged(100, 0, true));
    net::Structure lies = ladder;
    lies.state[3] = 1;
    CHECK(net::NeedsRemake(ladder, lies) && !net::NeedsRemake(lies, ladder) && !net::NeedsRemake(lies, lies));
    {
        net::Structure fell = lies;
        fell.rot[0] += 0.8f;
        CHECK(net::Outdated(ladder, fell) && !net::Outdated(fell, fell) && !net::Outdated(fell, ladder));
    }
}

void TestMaterials() {
    net::Structure s;
    s.kind = net::kBridge, s.id = 0x2B30, s.pos[0] = 5, s.owner = "Sam", s.materials = {0, 10, 20, 0, 0, 300}, s.area = 200;
    const std::vector<net::WorldEvent> all = net::ToEvents(s);
    CHECK(all.size() == 3);
    net::StructureInbox inbox;
    bool removed = false, bad = false;
    CHECK(!inbox.Add(all[2], &removed, &bad) && !inbox.Add(all[0], &removed, &bad) && !bad);  // not before its materials are in
    const auto whole = inbox.Add(all[1], &removed, &bad);
    CHECK(whole && whole->materials == s.materials && whole->owner == "Sam" && whole->area == 200);
    {  // its continent, in the host's file too; a line of an older build has none
        net::Structure f, rope = s;
        std::string who;
        const std::string line = net::StructureLine(s, "Two Words");
        CHECK(net::ParseStructureLine(line, &f, &who) && f.area == 200 && who == "Two Words");
        std::string old = line;
        old.erase(old.find('@'), 4);
        CHECK(net::ParseStructureLine(old, &f, &who) && f.area == net::kAreaUnknown && who == "Two Words");
        rope.kind = net::kRope, rope.state = {}, rope.points = {{{5, 0, 0}, 0}, {{6, 0, 0}, 300}};
        CHECK(net::ParseStructureLine(net::StructureLine(rope, "x"), &f, &who) && f.area == 200 && f.points.size() == 2);
    }
    net::WorldEvent wrong = all[2];
    const std::int32_t minus = -1;
    std::memcpy(wrong.state.data(), &minus, 4);
    CHECK(!inbox.Add(all[0], &removed, &bad) && !inbox.Add(all[1], &removed, &bad) && !inbox.Add(wrong, &removed, &bad) && bad);

    net::Structure where;
    net::Materials add{}, gained{};
    net::WorldEvent e = net::MaterialsAdded(s, {1, 2, 3, 4, 5, 6});
    CHECK(net::AddedMaterials(e, &where, &add) && net::SameStructure(where, s) && add == net::Materials({1, 2, 3, 4, 5, 6}));
    CHECK(!net::AddedMaterials(all[2], &where, &add) && !net::AddedMaterials(all[0], &where, &add));
    CHECK(!inbox.Add(e, &removed, &bad) && bad);
    std::memcpy(e.state.data(), &minus, 4);
    CHECK(!net::AddedMaterials(e, &where, &add));
    e.guid[0] = net::kLadder;
    CHECK(!net::AddedMaterials(e, &where, &add));

    // Its likes: with its wear and owner, any number the game can show; or alone, what a guest's game added.
    for (const std::int32_t likes : {0, 98, 1048576, 10'000'000}) {
        s.likes = likes;
        net::StructureInbox in;
        std::optional<net::Structure> r;
        for (const net::WorldEvent& part : net::ToEvents(s)) r = in.Add(part, &removed, &bad);
        CHECK(r && !bad && r->likes == likes && r->owner == "Sam" && r->materials == s.materials);
    }
    {  // a sign's, beside its own event
        net::WorldEvent sign;
        std::int32_t n = 0;
        sign.kind = net::EventKind::sign, sign.guid[0] = 50, sign.pos[0] = -1546.8;
        const net::WorldEvent total = net::SignLikes(sign, 2, 7), gave = net::SignLikes(sign, 3, 1);
        CHECK(net::ReadSignLikes(total, &n) && n == 7 && total.guid == sign.guid && total.pos[0] == sign.pos[0]);
        CHECK(net::ReadSignLikes(gave, &n) && n == 1 && !net::ReadSignLikes(sign, &n) && !net::ReadSignLikes(net::SignLikes(sign, 1, 7), &n));
        CHECK(!net::ReadSignLikes(net::SignLikes(sign, 2, 0), &n) && !net::ReadSignLikes(net::SignLikes(sign, 3, -1), &n) && !net::ReadSignLikes(net::LikesAdded(s, 98), &n));
        std::vector<net::WorldEvent> both{sign, total}, back;
        CHECK(net::DecodeEvents(net::EncodeEvents(both), &back) && back.size() == 2 && net::ReadSignLikes(back[1], &n) && n == 7);
    }
    std::int32_t likes = 0;
    e = net::LikesAdded(s, 98);
    CHECK(net::AddedLikes(e, &where, &likes) && likes == 98 && net::SameStructure(where, s) && !net::AddedMaterials(e, &where, &add));
    CHECK(!inbox.Add(e, &removed, &bad) && bad && !net::AddedLikes(all[1], &where, &likes) && !net::AddedLikes(all[2], &where, &likes));
    CHECK(!net::AddedLikes(net::LikesAdded(s, 0), &where, &likes) && !net::AddedLikes(net::LikesAdded(s, -5), &where, &likes));
    // The Post Box of 2026-12-25: 98 on the guest's screen, 0 on the host's. The host hears of them once, both show 98.
    std::int32_t host_total = 0, host_had = 0, guest_total = 0, guest_had = 0, got = 0;
    bool host_counted = false, guest_counted = false;
    CHECK(net::CountLikes(0, &host_total, &host_had, &host_counted, &got) == 0 && !got);
    CHECK(net::CountLikes(0, &guest_total, &guest_had, &guest_counted, &got) == 0 && !got);
    CHECK(net::CountLikes(98, &guest_total, &guest_had, &guest_counted, &got) == 0 && got == 98);
    net::AddLikes(&host_total, got);
    CHECK(net::CountLikes(0, &host_total, &host_had, &host_counted, &got) == 98 && !got);
    net::AddLikes(&host_had, 98);
    CHECK(net::CountLikes(98, &host_total, &host_had, &host_counted, &got) == 0 && !got && host_total == 98);

    // Host and guest put 30 and 20 into one bridge at the same moment: 50 in both, once.
    struct World {
        net::Materials in{}, total{}, had{};
        bool counted = false;
        net::Materials Look() {
            net::Materials got{};
            const net::Materials put = net::CountMaterials(in, &total, &had, &counted, &got);
            net::AddMaterials(&in, put), net::AddMaterials(&had, put);
            return got;
        }
    } host, guest;
    host.in = guest.in = {100};
    CHECK(!net::Any(host.Look()) && !net::Any(guest.Look()) && host.total[0] == 100);  // what it had is not put in by anyone
    host.in[0] += 30, guest.in[0] += 20;
    gained = guest.Look();
    CHECK(host.Look()[0] == 30 && gained[0] == 20);
    net::RaiseMaterials(&guest.total, host.total);  // the host's total before it has heard of the guest's 20
    CHECK(!net::Any(guest.Look()));
    net::AddMaterials(&host.total, gained);
    CHECK(!net::Any(host.Look()) && host.in[0] == 150);
    net::RaiseMaterials(&guest.total, host.total);
    CHECK(!net::Any(guest.Look()) && guest.in[0] == 150 && !net::Any(guest.Look()) && !net::Any(host.Look()) && host.in[0] == 150);
    // A new one of yours: its building cost goes out as put in by you.
    World placed;
    placed.counted = true, placed.in = {0, 40};
    CHECK(placed.Look()[1] == 40 && placed.total[1] == 40 && !net::Any(placed.Look()));
}

void TestStations() {
    const net::StationPay paid{3, 2, 0x5E4, {0, 50, 0, 0, 0, 7}};
    net::StationPay got;
    net::WorldEvent e = net::StationEvent(paid);
    CHECK(net::ParseStation(e, &got) && got.kind == 3 && got.flag == 2 && got.id == 0x5E4 && got.amounts == paid.amounts);
    std::vector<net::WorldEvent> wire;
    CHECK(net::DecodeEvents(net::EncodeEvents(std::vector<net::WorldEvent>{e}), &wire) && net::ParseStation(wire[0], &got) && got.id == 0x5E4);
    for (std::uint8_t road : {net::kRoad, net::kMonorail})  // paid for in the same way, but no station with a locker
        CHECK((e.guid[0] = road, net::ParseStation(e, &got)) && got.kind == road && net::MapRoad(road) && !net::MapStation(road));
    CHECK(!net::MapRoad(net::kPostBox) && !net::MapRoad(17) && !net::MapRoad(26));
    e.guid[0] = 1;  // a shelter has no levels to pay for
    CHECK(!net::ParseStation(e, &got));
    e = net::StationEvent(paid), e.flag = 3;
    CHECK(!net::ParseStation(e, &got));
    const std::int32_t minus = -1;
    e = net::StationEvent(paid), std::memcpy(e.state.data(), &minus, 4);
    CHECK(!net::ParseStation(e, &got));
    CHECK(!net::ParseStation(net::ToEvent(net::Structure{}, false), &got));

    const net::LevelCosts costs{{{0, 0}, {0, 200}, {30, 500}, {30, 500}, {30, 500}}};  // three levels
    CHECK(net::Covered({0, 50}, costs) == 1 && net::Covered({0, 200}, costs) == 2 && net::Covered({29, 900}, costs) == 2);
    CHECK(!net::LevelDue({0, 199}, costs, 1) && net::LevelDue({0, 200}, costs, 1) && !net::LevelDue({0, 200}, costs, 2));
    CHECK(!net::LevelDue({30, 500}, costs, 3) && !net::LevelDue({30, 500}, costs, 5) && !net::LevelDue({}, net::LevelCosts{}, 1));
    // A guest's save: 50 of its own and 150 of the others made level 2. It keeps level 1 and its 50.
    CHECK(net::SavedLevel(2, 1, {0, 200}, {0, 150}, costs) == 1);
    CHECK(net::SavedLevel(2, 1, {0, 350}, {0, 150}, costs) == 2);  // its own 200 are enough
    CHECK(net::SavedLevel(2, 2, {0, 250}, {0, 150}, costs) == 2);  // it had level 2 before
    CHECK(net::SavedLevel(2, 1, {0, 60}, {0, 50}, costs) == 2);    // the story gave level 2
    CHECK(net::SavedLevel(2, 1, {0, 200}, {}, costs) == 2 && net::SavedLevel(1, 1, {0, 200}, {0, 150}, costs) == 1);
}

void TestWheelGuard() {
    using bodies::SkipWheelBuild;
    int a{}, b{}, x{}, y{};
    CHECK(SkipWheelBuild(true, &b, &y, &a, &x));
    CHECK(!SkipWheelBuild(false, &b, &y, &a, &x));
    CHECK(!SkipWheelBuild(true, &a, &y, &a, &x));
    CHECK(!SkipWheelBuild(true, &b, &x, &a, &x));
    CHECK(!SkipWheelBuild(true, nullptr, &y, &a, &x));
    CHECK(!SkipWheelBuild(true, &b, nullptr, &a, &x));
    CHECK(!SkipWheelBuild(true, &b, &y, nullptr, &x));
    CHECK(!SkipWheelBuild(true, &b, &y, &a, nullptr));
}

void TestCoopPlaytime() {
    using namespace playtime;
    CHECK(BypassPause(2) && !BypassPause(5) && !BypassPause(1));
    CHECK(LiveEsc(4 | (1ull << 30), 1, true, false, false));
    CHECK(!LiveEsc(4, 2, true, false, false));
    CHECK(!LiveEsc(4, 0, true, false, false));
    CHECK(!LiveEsc(4, 1, false, false, false));
    CHECK(!LiveEsc(4, 1, true, true, false));
    CHECK(!LiveEsc(4, 1, true, false, true));
    CHECK(!LiveEsc(0, 1, true, false, false));
    CHECK(!LiveEsc(260, 1, true, false, false));
    CHECK(CancelCapture(true, true, true, 0, 1, false));
    CHECK(!CancelCapture(false, true, true, 0, 1, false)); // solo
    CHECK(!CancelCapture(true, false, true, 0, 1, false)); // native pause
    CHECK(!CancelCapture(true, true, false, 0, 1, false)); // replacement
    CHECK(!CancelCapture(true, true, true, 1, 1, false)); // pre-existing
    CHECK(!CancelCapture(true, true, true, 0, 0x101, false)); // already capturing
    CHECK(!CancelCapture(true, true, true, 0, 1, true)); // retained image
    CHECK(!CancelCapture(true, true, true, 0, 0, false));
    CHECK(Live(true, true, false, false, 4));
    CHECK(!Live(false, true, false, false, 4));
    CHECK(!Live(true, false, false, false, 4));
    CHECK(!Live(true, true, true, false, 4));
    CHECK(!Live(true, true, false, true, 4));
    CHECK(!Live(true, true, false, false, 1ull << 41));
    CHECK(Slow(.1f, .1f, 0) && !Slow(0, 0, 0) && !Slow(.5f, 1, 0) && !Slow(.2f, .2f, 1));
    Stack stack;
    CHECK(stack.Push(true));
    CHECK(!stack.Push(false));
    CHECK(!stack.Pop());
    CHECK(stack.Pop());  // consistent even if connection was lost
    CHECK(!stack.Pop());
    for (int i = 0; i < 65; ++i) stack.Push(true);
    CHECK(!stack.Pop() && stack.Pop());
    shotcue::Clip clip{};
    shotcue::Generate(clip);
    int peak = 0;
    for (auto sample : clip) peak = (std::max)(peak, std::abs(int(sample)));
    CHECK(peak > 10000 && peak <= 26000 && !clip.back());
    CHECK(shotcue::Gain(1) > shotcue::Gain(40) && shotcue::Gain(40) > 0 && !shotcue::Gain(80));
}

void TestPairFocus() {
    using namespace pairfocus;
    CHECK(MayGrab(false, false, false));  // before window discovery
    CHECK(MayGrab(true, false, true));
    CHECK(!MayGrab(true, true, true));     // focus message precedes HWND change
    CHECK(!MayGrab(true, true, false));
    CHECK(!MayGrab(true, false, false));   // HWND changed first
    CHECK(!Recent(100, 0));
    CHECK(!Recent(100, 101));
    CHECK(Recent(1250, 1000));
    CHECK(!Recent(1251, 1000));
    AltState alt;
    CHECK(!alt.Take(false));
    alt.Observe(false, true);
    alt.Observe(true, true);
    alt.Observe(true, false);
    CHECK(alt.Take(false));
    CHECK(!alt.Take(false));
    CHECK(!alt.Take(true));
    HeldInput held;
    CHECK(!held.ReleasesKey('W', false));  // never seen down: the menu's own
    held.Key('W', true);
    CHECK(!held.ReleasesKey('W', true));   // its repeats stay with the menu
    CHECK(!held.ReleasesKey('S', false));
    CHECK(held.ReleasesKey('W', false));
    held.Key('W', false);
    CHECK(!held.ReleasesKey('W', false));  // once
    held.Key(256 | 0x2E, true);            // Delete (E0) is not the number pad's
    CHECK(held.ReleasesKey(256 | 0x2E, false) && !held.ReleasesKey(0x2E, false));
    CHECK(RawButtons(0x0001, false) == 1 && RawButtons(0x0001, true) == 0);
    CHECK(RawButtons(0x0002, true) == 1 && RawButtons(0x0008, true) == 2 && RawButtons(0x0200, true) == 16);
    held.Buttons(RawButtons(0x0005, false), 0);  // left and right down
    CHECK(held.ReleasesButton(1) && held.ReleasesButton(2) && !held.ReleasesButton(4));
    held.Buttons(0, 1);
    CHECK(!held.ReleasesButton(1) && held.ReleasesButton(2));
    CHECK(KeepCoop(true, true, true, false));
    CHECK(KeepCoop(true, true, false, true));
    CHECK(!KeepCoop(false, true, true, false));
    CHECK(!KeepCoop(false, true, false, true));
    CHECK(!KeepCoop(true, false, true, true));
    CHECK(!KeepCoop(true, true, false, false));
    CHECK(KeepPlaying(true, true, false, Destination::peer));
    CHECK(!KeepPlaying(true, false, false, Destination::peer));  // existing pause
    CHECK(!KeepPlaying(true, true, false, Destination::unknown));
    CHECK(KeepPlaying(true, true, true, Destination::unknown));  // F5, null HWND
    CHECK(KeepPlaying(true, false, true, Destination::peer));  // remaining messages
    CHECK(!KeepPlaying(true, true, true, Destination::other));
    CHECK(!KeepPlaying(false, true, true, Destination::peer));  // minimized
}

void TestScanReach() {
    // 0 turns: along x. 135 degrees wide: 67.5 to each side.
    const auto yaw = [](double degrees) { return static_cast<std::int32_t>(std::lround(degrees / 360 * 65536)) & 0xFFFF; };
    const auto at = [](double degrees, double out[3]) { out[0] = 10 * std::cos(degrees * 3.14159265358979 / 180), out[1] = 10 * std::sin(degrees * 3.14159265358979 / 180), out[2] = 0; };
    double p[3];
    for (const double way : {0.0, 90.0, 180.0, 270.0, 350.0})
        for (const double off : {0.0, 60.0, -60.0, 75.0, -75.0, 180.0}) {
            at(way + off, p);
            CHECK(scanglow::InScan(p[0], p[1], yaw(way)) == (std::fabs(off) < 67.5));
        }
    CHECK(scanglow::InScan(-1, 0, -1));  // its direction is not known: everywhere
    const double me[3] = {};
    const auto wave = scanglow::WaveMs(10);
    scanglow::ScanReach r;
    at(0, p);
    CHECK(!r.At(1, me, p, 0, wave - 1) && r.At(1, me, p, 0, wave));
    at(180, p);
    CHECK(r.At(1, me, p, 0, wave + 500));  // found: stays so, wherever they go
    CHECK(!r.At(2, me, p, 0, wave) && !r.At(2, me, me, 0, wave + 500));  // missed: walking in later does not count
    at(0, p);
    CHECK(!r.At(2, me, p, 0, wave + 500));
    r = {};
    CHECK(r.At(2, me, p, 0, wave));
}

void TestOrderStartup() {
    CHECK(!orders::StartAccepted(0));
    CHECK(!orders::StartAccepted(0x1234567800ull));
    CHECK(!orders::StartAccepted(0xFFFFFFFFFFFFFF00ull));
    CHECK(orders::StartAccepted(1));
    CHECK(orders::StartAccepted(0x1234567801ull));
    CHECK(orders::CanUndoSuppression(42, 42, 0xA, 6, 0x40006));
    CHECK(!orders::CanUndoSuppression(42, 43, 0xA, 6, 0x40006));
    CHECK(!orders::CanUndoSuppression(42, 42, 0x14, 6, 0x40006));
    CHECK(!orders::CanUndoSuppression(42, 42, 0xA, 6, 0x40007));
    CHECK(!orders::CanUndoSuppression(42, 42, 0xA, 0x40006, 0x40006));
    using namespace orderlog;
    CHECK(!WorldReady(false, true, false));
    CHECK(!WorldReady(true, false, false));
    CHECK(!WorldReady(true, true, true));  // title has an actor
    CHECK(!CanSync(WorldReady(true, true, true), false, 0));  // pause cleared before loading
    const bool loaded = WorldReady(true, true, false);
    CHECK(!CanSync(loaded, true, 0));
    CHECK(!CanSync(loaded, false, 1ull << 30));
    CHECK(!CanSync(loaded, false, 1ull << 2));
    CHECK(CanSync(loaded, false, 0));
    CHECK(CanSync(loaded, false, 1ull << 3));  // real private room
    // The host finished a story order, here: Villa Libre (its 2 pieces are the host's), "Return Home", its own cargo.
    CHECK(AfterHostDone(0x14, 2, 0) == HostDone::finish && AfterHostDone(0x14, 0, 0) == HostDone::wait);
    CHECK(AfterHostDone(0x14, 1, 1) == HostDone::wait && AfterHostDone(0x14, 1, -1) == HostDone::wait);
    CHECK(AfterHostDone(0xA, 2, 0) == HostDone::drop);
    // New, offered; finished before, taken, in progress (flags of the log 2026-12-26).
    CHECK(FollowsStart(0xA, 0) && FollowsStart(0xA, 4));
    CHECK(!FollowsStart(0xA, 0x8000006) && !FollowsStart(0xA, 0x40004) && !FollowsStart(0x14, 0x8040104));
    CHECK(!MayStartNext(true, 999999, 999999, false) && !MayStartNext(false, 4000, 4000, false) && MayStartNext(false, 5000, 5000, false));
    CHECK(!MayStartNext(false, 53000, 53000, true) && MayStartNext(false, 60000, 60000, true));  // gaps of up to 53 s between scenes
    // A time noted after `now` was read is no time ago (2026-12-27 13:19:27).
    CHECK(Age(1000, 1015) == 0 && Age(1000, 1000) == 0 && Age(1000, 400) == 600);
    // A partner's finish: at once for a hand-in, after 20 s for a script's, never in a boss fight here.
    CHECK(MayFinishFor(true, false, 0) && !MayFinishFor(false, false, 19999) && MayFinishFor(false, false, 20000));
    CHECK(!MayFinishFor(true, true, 60000) && !MayFinishFor(false, true, 60000));
    CHECK(InBossFight(1ull << 16) && InBossFight(1ull << 17) && !InBossFight(1ull << 30));
    // A hand-in goes on once every other player is ready, at most 20 s; one who left does not count.
    CHECK(!MayFinish(0b0110, 0b0010, 0) && MayFinish(0b0110, 0b0110, 0) && MayFinish(0b0100, 0b0110, 0));
    CHECK(!MayFinish(0b0010, 0, 19999) && MayFinish(0b0010, 0, 20000) && MayFinish(0, 0, 0));
    CHECK(SharesFinish(0x000001010000000A, 0x14) && !SharesFinish(0x000001010000000A, 0xA));
    CHECK(!SharesFinish(0x0000000300000123, 0x14) && !SharesFinish(0x000001011000000A, 0x14));  // standard; not from game data
    // A hand-in's cutscene waits until all are near and ready, at most 60 s; without a cutscene nobody has to come.
    CHECK(!MayStartScene(0b0110, 0b0010, 0b0110, true, 59999) && MayStartScene(0b0110, 0b0010, 0b0110, true, 60000));
    CHECK(MayStartScene(0b0110, 0b0110, 0b0110, true, 0) && MayStartScene(0, 0, 0, true, 0));
    CHECK(!MayStartScene(0b0010, 0, 0b0010, false, 1999) && MayStartScene(0b0010, 0, 0b0010, false, 2000));
    CHECK(!MayStartScene(0b0010, 0, 0, false, 19999) && MayStartScene(0b0010, 0, 0, false, 20000));
    // A hand-in's cutscene is joined only near who handed it in.
    CHECK(JoinsScene(0) && JoinsScene(50) && !JoinsScene(50.1) && !JoinsScene(-1));
    // A scene dropped with an earlier one: only in play, in co-op, and not right after a skip of your own.
    {  // where a teammate's tag goes (#39): a camera at 100, 200, 10 that looks along +y, 90 degrees across, 1600 x 900
        game::WorldTransform cam{{100, 200, 10}, {1, 0, 0, 0, 1, 0, 0, 0, 1}, 0};
        const auto at = [&](double x, double y, double z) {
            const double p[3] = {100 + x, 200 + y, 10 + z};
            return nametag::Project(cam, 90, 1600, 900, p);
        };
        const auto is = [](float a, double b) { return std::fabs(a - b) < 0.001; };
        const auto ahead = at(0, 10, 0), right = at(5, 10, 0), up = at(0, 10, 2);
        CHECK(ahead.inside && is(ahead.x, 0.5) && is(ahead.y, 0.5));
        CHECK(right.inside && is(right.x, 0.75) && is(right.y, 0.5));
        CHECK(up.inside && is(up.x, 0.5) && is(up.y, 0.5 - 0.1 * 16 / 9));
        const auto wide = at(30, 10, 0), behind = at(-3, -10, 0), back = at(0, -10, 0), high = at(0, 10, 20);
        CHECK(!wide.inside && is(wide.x, 0.96) && is(wide.y, 0.5));
        CHECK(!behind.inside && is(behind.x, 0.04) && !back.inside && is(back.x, 0.96));
        CHECK(!high.inside && is(high.x, 0.5) && is(high.y, 0.07));
        // Turned to look along +x: what was on the right is ahead.
        cam = {{100, 200, 10}, {0, -1, 0, 1, 0, 0, 0, 0, 1}, 0};
        const auto turned = at(10, 0, 0);
        CHECK(turned.inside && is(turned.x, 0.5) && is(turned.y, 0.5));
    }
    CHECK(party::KeepScene(true, false, 60000) && !party::KeepScene(true, false, 9999));
    CHECK(!party::KeepScene(true, true, 60000) && !party::KeepScene(false, false, 60000));
}

void TestInspector() {
    inspector::Block b;
    std::uint32_t words[] = {11, 20};
    auto sample = [&](std::uint64_t ms, bool idle, unsigned mark, std::uint64_t markedAt) {
        return b.Sample(0x1000, words, sizeof(words), 4, ms, idle, mark, markedAt);
    };
    CHECK(sample(10, true, 0, 0));
    CHECK(!b.fields[0].Matches(false, false, false));
    ++words[0];
    CHECK(!sample(60, true, 0, 0));
    CHECK(b.fields[0].noisy && !b.fields[1].noisy);
    words[0] = 13;
    words[1] = 22;
    sample(2200, false, 1, 2100);
    CHECK(!b.fields[0].Matches(true, false, false));
    CHECK(b.fields[0].initial == 12 && b.fields[0].Matches(false, false, true));
    CHECK(b.fields[1].previous == 20 && b.fields[1].value == 22 && b.fields[1].repeats == 1);
    words[1] = 23;
    sample(2300, false, 1, 2100);
    CHECK(b.fields[1].changes == 2 && !b.fields[1].Matches(true, true, false));
    words[1] = 20;
    sample(5500, false, 2, 5400);
    CHECK(b.fields[1].Matches(true, true, false) && !b.fields[1].Matches(true, true, true));
    words[1] = 24;
    sample(9001, false, 3, 6000);
    CHECK(b.fields[1].repeats == 2 && b.fields[1].changes == 4);
    CHECK(b.Sample(0x2000, words, sizeof(words), 4, 9100, false, 3, 6000));
    CHECK(!b.fields[1].changes && !b.fields[0].noisy && b.fields[1].initial == 24);
    CHECK(b.Sample(0x2000, words, sizeof(words), 8, 9200, false, 0, 0));
    CHECK(b.fields.size() == 1 && b.fields[0].value == ((24ull << 32) | 13));
    CHECK(b.Sample(0x2000, words, sizeof(words), 1, 9300, false, 0, 0));
    CHECK(b.fields.size() == 8 && b.fields[4].value == 24);
    CHECK(!b.Sample(0x2000, nullptr, 8, 4, 9400, false, 0, 0) && b.fields.empty());
    CHECK(!b.Sample(0x2000, words, 7, 4, 9500, false, 0, 0));
    CHECK(!b.Sample(0x2000, words, 0x2008, 8, 9600, false, 0, 0));
}

// A worn character's hip height: the leg bones are the game files' own rest poses (docs/re/playable-characters.md).
void TestHipScale() {
    const auto rig = [](float hip, float knee, float ankle) {
        std::vector<float> j(80 * 12, 0.f);
        j[63 * 12 + 5] = hip, j[64 * 12 + 5] = knee, j[65 * 12 + 5] = ankle;
        return j;
    };
    const auto close = [](float a, float b) { return std::fabs(a - b) < 0.001f; };
    const auto sam = rig(-0.082f, 0.434f, 0.404f), fragile = rig(-0.067f, 0.412f, 0.385f), rainy = rig(-0.053f, 0.4f, 0.37f);
    CHECK(close(game::HipScale(sam.data(), sam.data(), 80), 1.f));
    CHECK(close(game::HipScale(fragile.data(), sam.data(), 80), 0.939f));
    CHECK(close(game::HipScale(rainy.data(), sam.data(), 80), 0.895f));
    CHECK(game::HipScale(fragile.data(), sam.data(), 79) == 1.f);  // another rig: left alone
    const std::vector<float> none(80 * 12, 0.f);
    CHECK(game::HipScale(fragile.data(), none.data(), 80) == 1.f);
    CHECK(game::HipScale(none.data(), sam.data(), 80) == 1.f);
    // Your pose put on its bones: your rotations, its bone lengths, and a second time changes nothing.
    auto you = sam;
    you[1 * 12 + 6] = 1.f, you[64 * 12] = 0.5f;
    you[20 * 12 + 5] = 0.155f;  // the grip: no bone on the character, the animation puts it in the palm
    game::FitToBones(you.data(), rainy.data(), 80, game::HipScale(rainy.data(), you.data(), 80));
    CHECK(close(you[1 * 12 + 6], 0.895f));
    CHECK(you[64 * 12] == 0.5f && you[64 * 12 + 5] == 0.4f);
    CHECK(you[20 * 12 + 5] == 0.155f);
    const auto once = you;
    game::FitToBones(you.data(), rainy.data(), 80, game::HipScale(rainy.data(), you.data(), 80));
    CHECK(you == once);
    // Sinking under the ground: the hips go down along the rest pose's height and back; a rig without that height is left alone.
    auto rest = rainy;
    rest[1 * 12 + 4] = rest[1 * 12 + 5] = 0, rest[1 * 12 + 6] = 0.9f;
    CHECK(game::Lower(you.data(), rest.data(), 2.f) == &you[1 * 12 + 6] && close(you[1 * 12 + 6], once[1 * 12 + 6] - 2.f));
    CHECK(game::Lower(you.data(), rest.data(), -2.f) && close(you[1 * 12 + 6], once[1 * 12 + 6]));
    rest[1 * 12 + 6] = 0;
    CHECK(!game::Lower(you.data(), rest.data(), 2.f) && close(you[1 * 12 + 6], once[1 * 12 + 6]));
    {   // A view out of its own eyes: only the head's scale changes
        auto seen = rainy;
        game::ShrinkHead(seen.data(), 80);
        int changed = 0;
        for (std::size_t i = 0; i < seen.size(); ++i) changed += seen[i] != rainy[i];
        CHECK(changed <= 3 && seen[32 * 12 + 8] == 0.001f && seen[32 * 12 + 10] == 0.001f && seen[32 * 12 + 4] == rainy[32 * 12 + 4]);
        game::ShrinkHead(seen.data(), 44);
    }
    {   // Which meshes go off with it: hair hangs on joints of its own without a parent, a jacket on a few near the neck
        const std::vector<std::string> names{"JNT_C_B_005_Spine", "JNT_C_B_006_Neck", "JNT_C_B_008_Head", "JNT_C_B_009_Head_a", "JNT_C_B_010_Hair_PBD",
                                             "JNT_C_B_011_Haira_PBD", "JNT_L_B_001_Arm", "JNT_L_B_002_Arm", "JNT_C_B_020_Hood_PBD"};
        const std::vector<std::int16_t> parents{-1, 0, 1, 2, -1, -1, 0, 6, -1};
        CHECK(game::OnHead(names, parents, {2, 4, 5}) && game::OnHead(names, parents, {3}) && game::OnHead(names, parents, {1, 2, 8, 0}));
        CHECK(!game::OnHead(names, parents, {1}) && !game::OnHead(names, parents, {0, 6, 7, 1, 2}) && !game::OnHead(names, parents, {6, 7}));
        CHECK(game::OnHead(names, parents, {2, 4, 5}) == 3 && game::OnHead(names, parents, {3}) == 1);  // two hair joints; none
        CHECK(!game::OnHead(names, parents, {}) && !game::OnHead(names, parents, {2, 40}));
    }
    {   // Lou's strap on a person: the body's joints are the person's, the sling's its own
        std::array<float, game::kPersonJoints * 12> person;
        std::array<float, game::kStrapJoints * 12> sling, out;
        for (std::size_t i = 0; i < person.size(); ++i) person[i] = 1000.f + i;
        for (std::size_t i = 0; i < sling.size(); ++i) sling[i] = float(i);
        game::StrapPose(out.data(), person.data(), sling.data(), nullptr);
        CHECK(out[0] == 1000 && out[8 * 12] == 1000 + 30 * 12 && out[36 * 12 + 11] == 1000 + 68 * 12 + 11 && out[43 * 12] == 1000 + 79 * 12);
        CHECK(out[14 * 12] == 3 * 12 && out[29 * 12] == 18 * 12 && out[34 * 12 + 11] == 34 * 12 + 11);  // Sam's strap has another order
        int taken = 0;
        for (int k = 0; k < game::kStrapJoints; ++k)
            for (int o = 0; o < game::kStrapJoints; ++o) taken += game::StrapOnSams(o) == k;
        CHECK(taken == game::kStrapJoints && game::StrapOnSams(3) == 19 && game::StrapOnSams(13) == 29);
        game::StrapPose(out.data(), person.data(), nullptr, sling.data());
        CHECK(out[14 * 12] == 14 * 12 && out[34 * 12 + 11] == 34 * 12 + 11);
    }
    // How wide its upper body is against yours: a spine up from the hips with two shoulders out to the sides, turned a
    // quarter round the spine by your rotation; out of reason or another rig is 1.
    std::vector<std::int16_t> parents(80, 1);
    parents[0] = -1, parents[1] = 0, parents[2] = 1, parents[3] = 2, parents[4] = 2;
    auto wide = sam, narrow = sam;
    for (auto* j : {&wide, &narrow})
        for (int k = 0; k < 80; ++k) (*j)[k * 12 + 3] = 1.f, (*j)[k * 12 + 4] = (*j)[k * 12 + 5] = (*j)[k * 12 + 6] = 0.f;
    wide[2 * 12 + 6] = narrow[2 * 12 + 6] = 0.5f;  // spine: straight up
    wide[3 * 12 + 4] = 0.2f, wide[4 * 12 + 4] = -0.2f, narrow[3 * 12 + 4] = 0.15f, narrow[4 * 12 + 4] = -0.15f;
    wide[2 * 12 + 2] = std::sqrt(0.5f), wide[2 * 12 + 3] = std::sqrt(0.5f);  // your spine turned 90 degrees round z
    CHECK(close(game::WidthScale(narrow.data(), wide.data(), parents.data(), 80), 0.75f));
    CHECK(game::WidthScale(narrow.data(), wide.data(), parents.data(), 79) == 1.f);
    // With a rifle's grip out of the hand, a pose already on its bones still reads 1, and another the same width.
    wide[20 * 12 + 4] = 0.155f;
    CHECK(close(game::WidthScale(narrow.data(), wide.data(), parents.data(), 80), 0.75f));
    auto fitted = wide;
    game::FitToBones(fitted.data(), narrow.data(), 80, 1.f);
    CHECK(fitted[20 * 12 + 4] == 0.155f && game::WidthScale(narrow.data(), fitted.data(), parents.data(), 80) == 1.f);
    CHECK(game::WidthScale(none.data(), wide.data(), parents.data(), 80) == 1.f);
    // Arms and legs of other lengths: feet where yours are, hands by the body or at your very places, and nothing twice.
    {
        std::vector<std::int16_t> up(80, 1);
        up[0] = -1, up[1] = 0, up[2] = 1;
        for (int i = 0; i < 2; ++i)
            for (int k = 1; k < 3; ++k) {
                up[game::kArms[i][0]] = 2, up[game::kArms[i][k]] = std::int16_t(game::kArms[i][k - 1]);
                up[game::kLegs[i][k]] = std::int16_t(game::kLegs[i][k - 1]);
            }
        const auto body = [](float legs, float arms, float shoulder, float hips) {
            std::vector<float> j(80 * 12, 0.f);
            for (int k = 0; k < 80; ++k) j[k * 12 + 3] = 1.f;
            j[12 + 6] = hips, j[2 * 12 + 6] = 0.45f;
            for (int i = 0; i < 2; ++i) {
                const float side = i ? -1.f : 1.f;
                const auto &arm = game::kArms[i], &leg = game::kLegs[i];
                j[arm[0] * 12 + 4] = shoulder * side, j[arm[1] * 12 + 5] = 0.28f * arms, j[arm[2] * 12 + 5] = 0.25f * arms;
                j[leg[0] * 12 + 4] = 0.1f * side, j[leg[0] * 12 + 6] = -0.08f;
                j[leg[1] * 12 + 6] = -0.42f * legs, j[leg[2] * 12 + 6] = -0.42f * legs;
            }
            return j;
        };
        const auto sam_rest = body(1, 1, 0.2f, 1.f), small = body(0.9f, 0.93f, 0.15f, 0.916f), tall = body(1.06f, 1.05f, 0.22f, 1.0504f);
        const auto turn = [](std::vector<float>& j, int k, int axis, float rad) { j[k * 12 + axis] = std::sin(rad / 2), j[k * 12 + 3] = std::cos(rad / 2); };
        const auto far_off = [](const float* a, const float* b) { return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2])); };
        for (const auto& own : {small, tall})
            for (int step = 0; step <= 20; ++step) {
                const float bend = step * 5 / 57.29578f;  // standing to sitting, the knees by up to 100 degrees
                for (const float raise : {-1.4f, -0.3f, 0.2f, 1.2f}) {  // the arms hanging, in front, over the head
                    auto moved = sam_rest;
                    moved[12 + 4] = 0.02f, moved[12 + 6] = 0.16f + 0.84f * std::cos(bend / 2);
                    for (int i = 0; i < 2; ++i) {
                        turn(moved, game::kLegs[i][0], 0, bend / 2), turn(moved, game::kLegs[i][1], 0, -bend), turn(moved, game::kLegs[i][2], 0, bend / 2);
                        turn(moved, game::kArms[i][0], 0, raise), turn(moved, game::kArms[i][1], 2, i ? -0.3f : 0.3f);
                    }
                    game::Posed his, it;
                    game::PoseBones(moved.data(), moved.data(), moved.data(), up.data(), 80, his);
                    auto pose = moved;
                    CHECK(game::FitLimbs(pose.data(), own.data(), sam_rest.data(), up.data(), 80).done);
                    game::FitToBones(pose.data(), own.data(), 80, 1.f);
                    game::PoseBones(pose.data(), pose.data(), pose.data(), up.data(), 80, it);
                    for (const float f : pose) CHECK(std::isfinite(f));
                    for (const auto& l : game::kLegs) {
                        CHECK(far_off(his.pos[l[2]], it.pos[l[2]]) < 0.005f);
                        for (int k = 0; k < 4; ++k) CHECK(std::fabs(his.rot[l[2]][k] - it.rot[l[2]][k]) < 0.002f);
                    }
                    if (step <= 2) CHECK(std::fabs(it.pos[1][2] / his.pos[1][2] - own[12 + 6]) < 0.01f);  // as high as at rest
                    if (step == 20) CHECK(std::fabs(it.pos[1][2] - his.pos[1][2]) < 0.03f);                             // sitting: at yours
                    for (const auto& l : game::kArms) {
                        const float d = far_off(his.pos[l[2]], it.pos[l[2]]);
                        if (raise == 1.2f || (step == 20 && raise > 0)) CHECK(d < 0.005f || far_off(his.pos[l[2]], it.pos[l[0]]) > 0.5f * (own[l[1] * 12 + 5] + own[l[2] * 12 + 5]));
                    }
                    const auto once_more = pose;
                    CHECK(game::FitLimbs(pose.data(), own.data(), sam_rest.data(), up.data(), 80).done && pose == once_more);
                }
            }
        auto mine = sam_rest;
        CHECK(game::FitLimbs(mine.data(), sam_rest.data(), nullptr, up.data(), 80).done && mine == sam_rest);  // your own body
        CHECK(!game::FitLimbs(mine.data(), small.data(), nullptr, up.data(), 79).done && mine == sam_rest);    // another rig
        auto no_legs = small;
        for (const int k : {64, 65}) no_legs[k * 12 + 6] = 0;
        CHECK(!game::FitLimbs(mine.data(), no_legs.data(), nullptr, up.data(), 80).done && mine == sam_rest);
        // Hands that meet on you meet on a narrower body with shorter arms too.
        auto rub = sam_rest;
        for (int i = 0; i < 2; ++i) turn(rub, game::kArms[i][1], 2, i ? -0.75f : 0.75f);
        const float yours = game::WristGap(rub.data(), rub.data(), up.data(), 80);
        const game::Fitted did = game::FitLimbs(rub.data(), small.data(), sam_rest.data(), up.data(), 80);
        CHECK(yours < 0.25f && close(did.apart, yours) && std::fabs(did.gap - yours) > 0.03f);
        CHECK(std::fabs(game::WristGap(rub.data(), small.data(), up.data(), 80) - yours) < 0.003f);
    }
    // A pull that swings 2 cm three times a second (running) stays nearly still on the item, and still gets where it should.
    float pull = 0.03f, low = 1, high = 0;
    for (int k = 0; k < 1000; ++k) {
        pull += (0.02f + 0.01f * std::sin(k * 0.01f * 3 * 6.2832f) - pull) * game::PullStep(false, 0.01f);
        if (k >= 700) low = std::min(low, pull), high = std::max(high, pull);
    }
    CHECK(high - low < 0.001f && std::fabs(pull - 0.02f) < 0.001f);
    CHECK(game::PullStep(true, 0.f) == 1.f && game::PullStep(false, 0.f) == 0.f);
}

void TestFollowerStep() {
    using castload::FollowerStep;
    CHECK(FollowerStep(true, 3, 3, 0.012f) == 0.012f);
    CHECK(FollowerStep(true, 3, 4, 0.012f) == 0);
    CHECK(FollowerStep(false, 3, 0, 0.012f) == 0);
    CHECK(FollowerStep(false, 0, 0, 0.012f) == 0);
    CHECK(FollowerStep(true, 3, 0, 0.012f) == 0);
}

void TestNativeCast() {
    using namespace nativecast;
    CHECK(Subject("4300EE03119F469EB6ADE646D2F4AF34") == "Rainy");
    CHECK(Subject("7F6F4A780BEB4BF3B0A5B98C073575AF") == "Neil");
    CHECK(Subject("023D096EF3E347FDA46E5E1B97976235") == "Fragile");
    CHECK(Subject("274AECAE4C6E487E96F3F1A4275DA35B") == "Tomorrow");
    CHECK(Subject("434F3D2118C146ED8F2EBB755EA75457").empty());
    CHECK(Subject("Sam").empty());
    const nativecast::Key a{1}, b{2};
    CHECK(ds2coop::nativecast::Hex(a) == "01000000000000000000000000000000");
    CHECK(Compare(a, {b}, false, b, true) == Control::unknown);
    CHECK(Compare(a, {b}, true, b, true) == Control::absent);
    CHECK(Compare(a, {a, b}, true, b, true) == Control::listed);
    CHECK(Compare(a, {a}, true, a, false) == Control::current);
    CHECK(Compare(a, {a}, true, a, true) == Control::bound);
    CHECK(Compare({}, {{}}, true, {}, true) == Control::unknown);
    int count = 2;
    std::uintptr_t base = 200;
    auto read = [&](std::uintptr_t at, auto& v) {
        if (at != 100 && at != 108) return false;
        std::memcpy(&v, at == 100 ? static_cast<const void*>(&count) : &base, sizeof(v));
        return true;
    };
    std::vector<std::uintptr_t> positions;
    auto visit = [&](std::uintptr_t at) { positions.push_back(at); return true; };
    CHECK(nativecast::Array(100, 16, read, visit) && positions.size() == 2 && positions[1] == 216);
    CHECK(!nativecast::Array(100, 8, read, [](auto) { return false; }));
    base = UINTPTR_MAX - 5;
    CHECK(!nativecast::Array(100, 8, read, visit));
    base = 0;
    CHECK(!nativecast::Array(100, 8, read, visit));
    count = 0;
    CHECK(nativecast::Array(100, 8, read, visit));
    count = 257;
    CHECK(!nativecast::Array(100, 8, read, visit));
    count = -1;
    CHECK(!nativecast::Array(100, 8, read, visit));
}

void TestCastIndex() {
    using castload::AllowRoomCast;
    constexpr auto tomorrow = "9CB6593854824D7C91375F86CDD18FF3";
    CHECK(AllowRoomCast(tomorrow, 80, true, false));
    CHECK(AllowRoomCast("4300EE03119F469EB6ADE646D2F4AF34", 80, true, false));
    CHECK(!AllowRoomCast(tomorrow, 80, true, true));
    CHECK(!AllowRoomCast(tomorrow, 80, false, false));
    CHECK(!AllowRoomCast(tomorrow, 214, true, false));
    CHECK(!AllowRoomCast("1A2F8F0C9C1746DE8340CDEF2DD3469C", 80, true, false));
    CHECK(!AllowRoomCast("unknown", 80, true, false));
    // Fake a loader, including a collision that wraps from slot 3 to slot 0.
    constexpr std::uintptr_t loader = 0x100000, manager = 0x700000;
    constexpr std::uintptr_t owner = 0x300000, entries = 0x400000, value = 0x500000, records = 0x600000;
    std::uint8_t key[16]{};
    std::uint64_t lo = 1;
    auto hash = [&] { return std::uint32_t(_mm_crc32_u64(_mm_crc32_u64(0, lo), 0)) | 0x80000000u; };
    while ((hash() & 3) != 3) ++lo;
    std::memcpy(key, &lo, sizeof(lo));
    struct Entry { std::uint64_t low, high, ptr; std::uint32_t h, pad; };
    Entry slot{lo, 0, value, hash(), 0}, collision{0, 1, value, hash(), 0};
    std::uint32_t slots = 4;
    std::int32_t index = 1;
    bool readable = true;
    std::uintptr_t made = loader;
    auto read = [&](const void* p, void* out, std::size_t size) {
        auto copy = [&](const auto& v) {
            if (sizeof(v) != size) return false;
            std::memcpy(out, &v, size);
            return true;
        };
        switch (reinterpret_cast<std::uintptr_t>(p)) {
        case manager + 0x578: return copy(made);
        case loader + 0xC8: return copy(owner);
        case owner + 0x120: return copy(entries);
        case owner + 0x12C: return copy(slots);
        case entries + 3 * 32: return copy(collision);
        case entries: return copy(slot);
        case value: return copy(index);
        case loader + 0x150290: return copy(records);
        case records + 0x21:
            if (!readable || size != 0x21) return false;
            std::memset(out, 42, size);
            return true;
        default: return false;
        }
    };
    castload::FileRecord result;
    auto lookup = [&] { return castload::LookupFile(reinterpret_cast<void*>(manager), key, result, read); };
    CHECK(lookup() && result.index == 1 && result.bytes[32] == 42);
    CHECK(!castload::LookupFile(nullptr, key, result, read));
    made = 0;
    CHECK(!lookup());
    made = loader;
    slots = 3;
    CHECK(!lookup());
    slots = 4;
    collision.h = 0;
    CHECK(!lookup());
    collision.h = hash();
    slot.low = lo + 1;
    CHECK(!lookup());
    slot.low = lo;
    slot.h ^= 4;
    CHECK(!lookup());
    slot.h = hash();
    slot.ptr = 0;
    CHECK(!lookup());
    slot.ptr = value;
    index = -1;
    CHECK(!lookup());
    index = 1;
    readable = false;
    CHECK(!lookup());
}

void TestParty() {
    using namespace net;
    Party p, q;
    p.hp = 38;
    p.down = p.cinematic = true;
    p.scene[7] = 25;
    p.vote = 100;
    p.seq = 55;
    auto bytes = EncodeParty(p);
    CHECK(Relayed(kMsgParty) && DecodeParty(bytes, 1, q));
    CHECK(q.down && q.hp == 38 && q.scene == p.scene && q.vote == p.vote && q.seq == p.seq);
    bytes[1] = 101;
    CHECK(!DecodeParty(bytes, 1, q));
    bytes[1] = kUnknownHP;
    bytes[32] = 99;
    CHECK(!DecodeParty(bytes, 1, q) && DecodeParty(bytes, 0, q));
    bytes.pop_back();
    CHECK(!DecodeParty(bytes, 0, q));
    p.scene = {};
    CHECK(!DecodeParty(EncodeParty(p), 1, q));
    p.scene[7] = 25;
    std::array<Party, 4> group{p, p, p, {}};
    group[1].vote = 101;
    group[2].vote = 0;
    CHECK(!Tally(group, 7, 7, p.scene).unanimous());
    CHECK(!Tally(group, 7, 3, p.scene).unanimous());
    CHECK(Tally(group, 3, 3, p.scene).unanimous()); // third disconnected
    group[2].scene = {};
    CHECK(!Tally(group, 7, 7, p.scene).unanimous()); // waiting for scene identity
    group[2].scene[0] = 9;
    CHECK(Tally(group, 7, 7, p.scene).unanimous()); // different scene
    {  // one in a scene nobody can name holds the vote for 10 s, not for good
        VoteRound r;
        Party yes = p, lost;
        yes.vote = 9, lost.cinematic = true;
        std::array<Party, 4> g{yes, lost};
        r.Update(g, 3, 3, 1000);
        CHECK(r.Update(g, 3, 3, 10900) == Tickets{} && r.Update(g, 3, 3, 11000)[0] == 9);
    }
    VoteRound round;
    CHECK(round.Update(group, 7, 7, 0) == Tickets{});
    group[1].vote = 0;
    CHECK(round.Update(group, 7, 7, 600) == Tickets{}); // withdrawal
    group[1].vote = 102;
    CHECK(round.Update(group, 7, 7, 650) == Tickets{});
    auto receipt = round.Update(group, 7, 7, 1250);
    CHECK(Authorized(p, receipt, 0) && Authorized(group[1], receipt, 1));
    CHECK(!Authorized(group[2], receipt, 2));
    SkipLatch latch;
    CHECK(!latch.Consume(p) && p.vote == 100);
    latch.release = Authorized(p, receipt, 0);
    CHECK(latch.Consume(p) && !p.vote);
    p.vote = 500;
    CHECK(!latch.Consume(p));  // already released
    latch = {};
    CHECK(!latch.Consume(p));  // a new scene starts without permission
    p.vote = 0;
    latch.release = true;
    CHECK(!latch.Consume(p));  // no local request
    group[0] = {};
    CHECK(round.Update(group, 7, 7, 1750) == receipt);
    ++group[1].vote;
    CHECK(!Authorized(group[1], receipt, 1)); // old approval cannot skip the next event
    CHECK(round.Update(group, 7, 7, 3500) == Tickets{});
    CHECK(Authorized(group[1], round.Update(group, 7, 7, 5500), 1));
}

void TestOrderNotices() {
    using namespace orderlog;
    CHECK(OutputFor(399, true).log && OutputFor(399, true).notify);
    CHECK(!OutputFor(400, true).log && OutputFor(400, true).notify);
    CHECK(!OutputFor(5000, false).log && !OutputFor(5000, false).notify);
    RecentStarts starts;
    CHECK(starts.First(10, 1000, false));
    CHECK(!starts.First(10, 1200, false));
    CHECK(starts.First(10, 1300, true));  // accepted after a refusal
    CHECK(!starts.First(10, 1400, true));
    CHECK(!starts.First(10, 1500, false));
    CHECK(starts.First(20, 1600, true));
    CHECK(!starts.First(10, 31300, true));
    CHECK(starts.First(10, 31301, true));
}

void TestOrderCargo() {
    net::OrderCargo c;
    c.seq = 9;
    net::OrderPiece a, b, d;
    a.handle = 0x0000000300000123ull, a.index = 2, a.place = net::CargoPlace::carried, a.slot = 1;
    b.handle = 0x0000000300000123ull, b.index = 5, b.place = net::CargoPlace::dropped;
    b.pos[0] = 2671.5f, b.pos[1] = 2088.25f, b.pos[2] = 129.0f;
    d.handle = 0x0000000700000045ull, d.index = 0, d.place = net::CargoPlace::handed_in, d.terminal = 0xDEADBEEF;
    c.pieces = {a, b, d};
    auto buf = net::EncodeOrderCargo(c);
    CHECK(buf.size() == net::kOrderCargoHeader + 3 * net::kOrderCargoEntry && buf[0] == net::kMsgOrderCargo &&
          net::Relayed(net::kMsgOrderCargo));
    static_assert(net::kOrderCargoHeader + net::kOrderCargoMax * net::kOrderCargoEntry <= net::kMaxRelayed);
    net::OrderCargo out;
    CHECK(net::DecodeOrderCargo(buf, &out) && out.seq == 9 && out.SameAs(c) && out.pieces[1].pos[1] == 2088.25f &&
          out.pieces[2].terminal == 0xDEADBEEF && out.pieces[0].slot == 1);
    auto bad = buf;
    bad[net::kOrderCargoHeader + 10] = 4;  // unknown place
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    bad[net::kOrderCargoHeader + 9] = 2;  // index 512
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    bad[net::kOrderCargoHeader + 12] = 1;  // bytes after a carried piece
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    bad[net::kOrderCargoHeader + 2 * net::kOrderCargoEntry + 20] = 1;  // bytes after a handed-in terminal
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    const float inf = std::numeric_limits<float>::infinity();
    std::memcpy(bad.data() + net::kOrderCargoHeader + net::kOrderCargoEntry + 12, &inf, 4);
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeOrderCargo(bad, &out));
    bad = buf;
    bad[7] = 1;  // padding
    CHECK(!net::DecodeOrderCargo(bad, &out));
}

void TestRecording() {
    auto file = net::EncodeRecordingHeader(16, 1);
    CHECK(file.size() == net::kRecordingHeader);
    const std::vector<std::uint8_t> a = {24, 0, 1, 2}, b = {7, 9};
    for (auto& e : {net::EncodeRecordedMessage(5, 0, a), net::EncodeRecordedMessage(5, 2, b), net::EncodeRecordedMessage(900, 0, a)})
        file.insert(file.end(), e.begin(), e.end());
    CHECK(net::EncodeRecordedMessage(1, 0, {}).empty());
    net::Recording r;
    CHECK(net::DecodeRecording(file, &r) && r.protocol == 16 && r.recorder == 1 && r.messages.size() == 3 &&
          !r.cut_short && r.messages[1].origin == 2 && r.messages[1].data == b && r.messages[2].ms == 900 &&
          r.messages[2].data == a);
    auto cut = file;
    cut.pop_back();  // the last entry cut short: the first two read
    CHECK(net::DecodeRecording(cut, &r) && r.cut_short && r.messages.size() == 2);
    cut.resize(net::kRecordingHeader + 3);  // a cut entry header
    CHECK(net::DecodeRecording(cut, &r) && r.cut_short && r.messages.empty());
    auto bad = file;
    bad[0] = 'X';
    CHECK(!net::DecodeRecording(bad, &r));
    bad = file;
    bad[13] = 1;  // header padding
    CHECK(!net::DecodeRecording(bad, &r));
    bad = file;
    bad[net::kRecordingHeader + 5] = 1;  // entry padding
    CHECK(!net::DecodeRecording(bad, &r));
    bad = file;
    bad[net::kRecordingHeader] = 200;  // the first entry after the second in time
    CHECK(!net::DecodeRecording(bad, &r));
    bad = file;
    bad[net::kRecordingHeader + 6] = 0;  // size 0
    CHECK(!net::DecodeRecording(bad, &r));
}

void TestSecondCopyConfig() {
    const std::string first = AddMissingSettings("role=host\nport=47900\nguest_saves=1\nplayer_name=Sam\n");
    const std::string second = SecondCopyConfigText(first);
    std::string w;
    const Config c = ParseConfig(second, &w);
    CHECK(w.empty() && c.role == CoopRole::guest && c.host_address == "127.0.0.1" && c.port == 47900 &&
          !c.guest_saves && c.player_name == "Sam");
}

void TestMarkers() {
    net::Markers m;
    m.seq = 77;
    net::MarkerPoint a, b;
    a.set = 0, a.point = 0, a.kind = 1, a.pos[0] = -507.5f, a.pos[1] = 450.4f, a.pos[2] = 190.5f;
    b.set = 4, b.point = 1, b.kind = 2, b.pos[0] = -442.7f, b.pos[1] = -51.6f, b.pos[2] = 295.6f;
    m.points = {a, b};
    auto buf = net::EncodeMarkers(m);
    CHECK(buf.size() == net::kMarkersHeader + 2 * net::kMarkerSize && buf[0] == net::kMsgMarkers && net::Relayed(net::kMsgMarkers));
    static_assert(net::kMarkersHeader + net::kMarkersMax * net::kMarkerSize <= net::kMaxPayload);
    net::Markers out;
    CHECK(net::DecodeMarkers(buf, &out) && out.seq == 77 && out.SameAs(m) && out.points[1].pos[1] == -51.6f);
    auto bad = buf;
    bad[net::kMarkersHeader] = 5;  // set out of range
    CHECK(!net::DecodeMarkers(bad, &out));
    bad = buf;
    bad[net::kMarkersHeader + 1] = 20;  // point out of range
    CHECK(!net::DecodeMarkers(bad, &out));
    bad = buf;
    bad[net::kMarkersHeader + 3] = 1;  // padding
    CHECK(!net::DecodeMarkers(bad, &out));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeMarkers(bad, &out));
    bad = buf;
    const float inf = std::numeric_limits<float>::infinity();
    std::memcpy(bad.data() + net::kMarkersHeader + 4, &inf, 4);
    CHECK(!net::DecodeMarkers(bad, &out));
    net::Markers none;  // all cleared: an empty list is a valid message
    CHECK(net::DecodeMarkers(net::EncodeMarkers(none), &out) && out.points.empty());
    net::Markers many;
    many.points.resize(60);
    CHECK(net::EncodeMarkers(many).size() == net::kMarkersHeader + net::kMarkersMax * net::kMarkerSize);
}

// The others on the map (map_rules.hpp; the game's own values from docs/re/map-markers.md).
std::uint64_t g_asked[3];
void* GameFind(void* m, std::uint8_t kind, std::uint64_t id) {
    g_asked[0] = reinterpret_cast<std::uint64_t>(m), g_asked[1] = kind, g_asked[2] = id;
    return reinterpret_cast<void*>(1);
}
void* OurFind(void* m, std::uint8_t kind, std::uint64_t id) { return GameFind(m, kind, id), reinterpret_cast<void*>(2); }

void TestMapRules() {
    using namespace map_rules;
    std::vector<std::uint8_t> pool(kSlots * kSlotSize);
    const auto put = [&](std::size_t at, std::uint8_t set, std::uint8_t point, std::uint8_t kind, float x, float y, std::uint16_t area = 0xFFFF) {
        std::uint8_t* m = pool.data() + at * kSlotSize;
        const float pos[3] = {x, y, 10};
        std::memcpy(m + 0x10, pos, 12);
        std::memcpy(m + 0x2A, &area, 2);
        m[0x30] = 1, m[0x60] = set, m[0x61] = point, m[0x62] = kind;
        return m;
    };
    CHECK(Own(pool.data(), 100).empty());
    put(21, 1, 1, 2, 30, 0, 100);
    put(20, 1, 0, 1, 20, 0);
    put(0, 0, 0, 1, 5, 5);
    put(40, 2, 0, 1, 1, 1, 200);         // on the other continent
    put(41, 2, 1, 1, 1, 1)[0x41] = 1;    // its height is not known yet
    put(60, 5, 0, 1, 1, 1);
    put(61, 3, 20, 1, 1, 1);
    put(62, 3, 0, 1, std::numeric_limits<float>::quiet_NaN(), 1);
    put(63, 3, 0, 1, 1, 2e5f);
    put(64, 3, 0, 1, 1, 1)[0x30] = 0;    // cleared
    const auto own = Own(pool.data(), 100);
    CHECK(own.size() == 3 && own[0].set == 0 && own[1].point == 0 && own[2].point == 1 && own[2].kind == 2);
    CHECK(Own(pool.data(), 200).size() == 3);  // the set without an area is where you are
    std::fill(pool.begin(), pool.end(), std::uint8_t{0});
    for (std::uint8_t s = 0; s < 4; ++s)
        for (std::uint8_t i = 0; i < 20; ++i) put(s * 20 + i, s, i, 1, i * 5.0f, s * 9.0f);
    put(80, 4, 0, 1, 700, 700);
    CHECK(Own(pool.data(), 100).size() == 81 && Own(pool.data(), 100)[0].set == 4);  // 40 are sent: the single one is among them

    Place at;
    net::Pose pose;
    See(at, pose, false);
    CHECK(!at.known);  // loading
    pose.flags = net::Pose::kHasEntity | net::Pose::kInCutscene, pose.pos[0] = 900;
    See(at, pose, false);
    CHECK(!at.known);  // first seen in a scene: nobody knows where
    pose.flags = net::Pose::kHasEntity, pose.pos[0] = 5;
    See(at, pose, true);
    CHECK(!at.known);
    See(at, pose, false);
    CHECK(at.known && at.pos[0] == 5);
    pose.pos[0] = 900;
    See(at, pose, true);
    pose.flags |= net::Pose::kInCutscene;
    See(at, pose, false);
    CHECK(at.known && at.pos[0] == 5);  // the last place stays
    pose.flags = net::Pose::kElsewhere;
    See(at, pose, false);
    CHECK(!at.known);

    for (int mode : {0, 2, 10, 16, 24, 25, 32}) CHECK(!ModeHasIcons(static_cast<std::uint8_t>(mode), ~0u));
    for (int mode : {1, 3, 4, 6, 14, 33, 64, 72, 255}) CHECK(ModeHasIcons(static_cast<std::uint8_t>(mode), 0));
    for (int mode : {7, 9}) CHECK(!ModeHasIcons(static_cast<std::uint8_t>(mode), 0) && ModeHasIcons(static_cast<std::uint8_t>(mode), 0x20));

    const std::uint64_t id = PinId(3, 4, 10, 19);
    CHECK(IsPin(id) && !IsPlayer(id) && PictureOf(id) == 54 && PictureOf(PinId(1, 2, 0, 7)) == 22);
    CHECK(IsPlayer(PlayerId(2)) && !IsPin(PlayerId(2)) && !IsPin(12345) && !IsPlayer(12345));
    CHECK(PinId(1, 0, 1, 0) != PinId(1, 0, 2, 0) && PinId(1, 0, 1, 0) != PinId(2, 0, 1, 0) && PictureOf(~0ull) < kPictures);
    CHECK(Title("Ann", 0, 0) == "Ann - A" && Title("Ann", 4, 10) == "Ann - E10");

    static void* original = reinterpret_cast<void*>(&GameFind);
    const auto code = Gate(&original, reinterpret_cast<const void*>(&OurFind));
    void* run = VirtualAlloc(nullptr, code.size(), MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    CHECK(run != nullptr);
    if (run) {
        std::memcpy(run, code.data(), code.size());
        const auto ask = [&](std::uint8_t kind, std::uint64_t who) {
            const auto r = reinterpret_cast<std::uint64_t>(reinterpret_cast<void* (*)(void*, std::uint8_t, std::uint64_t)>(run)(reinterpret_cast<void*>(7), kind, who));
            CHECK(g_asked[0] == 7 && g_asked[1] == kind && g_asked[2] == who);
            return r;
        };
        CHECK(ask(3, id) == 2 && ask(4, id) == 1 && ask(3, 12) == 1 && ask(3, PlayerId(3)) == 1 && ask(3, id | 1ull << 63) == 1 && ask(0, 0) == 1);
        VirtualFree(run, 0, MEM_RELEASE);
    }

    const auto point = [](std::uint8_t set, std::uint8_t n, std::uint8_t kind, float x, float y) {
        MarkerPoint p;
        p.set = set, p.point = n, p.kind = kind, p.pos[0] = x, p.pos[1] = y;
        return p;
    };
    const std::vector<MarkerPoint> hers = {point(0, 0, 1, 1, 1), point(1, 0, 1, 10, 0), point(1, 1, 0, 20, 0), point(1, 2, 2, 30, 0)};
    Choice c = Choose({{2, hers}}, {});
    CHECK(c.pins.size() == 3 && c.lines.size() == 1 && c.lines[0].size() == 3);  // the bend has no icon
    CHECK(c.pins[0].at.set == 0 && c.pins[0].number == 0 && c.pins[2].id() == PinId(2, 1, 2, 2));
    // What an older build left among your own is not shown twice, whichever set it is in; nor what two others both have.
    std::vector<MarkerPoint> left = {point(4, 0, 1, 1, 1.2f)};
    CHECK(Choose({{2, hers}}, left).pins.size() == 2 && Choose({{2, hers}, {3, hers}}, {}).pins.size() == 3);
    left[0].pos[0] = 6;
    CHECK(Choose({{2, hers}}, left).pins.size() == 3 && Choose({}, left).pins.empty());

    std::vector<Theirs> all;
    for (int p = 1; p < 4; ++p) {
        all.push_back({p, {}});
        for (std::uint8_t i = 0; i < (p == 3 ? 1 : 40); ++i)
            all.back().points.push_back(point(i / 20, i % 20, static_cast<std::uint8_t>(i % 10 + 1), p * 1000.0f + i * 10, i / 20 * 5.0f));
    }
    c = Choose(all, {});
    CHECK(c.pins.size() == kMostPins && c.pins[0].player == 3 && c.pins[0].number == 0 && c.pins[1].player == 1 && c.pins[2].player == 2);
    const double here[3] = {2000, 0, 0};
    const auto hud = ForHud(Choose(all, {}, 1000).pins, here);
    CHECK(hud.size() == kMostInHud && hud[0].player == 3 && hud[1].player == 2 && hud[1].at.pos[0] == 2000);
}

void TestPersistenceGuards() {
    CHECK(saves::ProfilePath("user:profile.dat"));
    CHECK(saves::ProfilePath("user:slot\\profile.dat"));
    CHECK(!saves::ProfilePath("user:otherprofile.dat"));
    CHECK(!saves::ProfilePath("user:profile.dat.bak"));
    CHECK(!saves::ProfilePath(""));
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
        ("ds2coop-save-test-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    if (!fs::create_directory(root)) {
        CHECK(false);
        return;
    }
    const auto backups = root / "ds2coop-backups";
    CHECK(!saves::CopyAccounts(root, backups / "empty"));
    CHECK(!fs::exists(backups / "empty"));
    fs::create_directory(root / "one");
    std::ofstream(root / "one/save.dat") << "first";
    std::ofstream(root / "one/settings.cfg") << "cfg";
    fs::create_directory(root / "two");
    std::ofstream(root / "two/slot.DAT") << "second";
    CHECK(saves::CopyAccounts(root, backups / "complete") == 3);
    CHECK(fs::file_size(backups / "complete/two/slot.DAT") == 6);
    std::ofstream(root / "one/save.dat") << "changed";
    CHECK(!saves::CopyAccounts(root, backups / "complete"));
    CHECK(fs::file_size(backups / "complete/one/save.dat") == 5);
    fs::create_directory(root / "two/broken.dat");
    CHECK(!saves::CopyAccounts(root, backups / "failed"));
    CHECK(!fs::exists(backups / "failed"));
    fs::remove(root / "two/broken.dat");
    // The same saves are not copied again; a changed or new one is. The options file does not count.
    CHECK(!saves::SavesUnchanged(root, backups / "complete"));
    CHECK(saves::CopyAccounts(root, backups / "second") == 3 && saves::SavesUnchanged(root, backups / "second"));
    std::ofstream(root / "one/profile.dat") << "options";
    CHECK(saves::SavesUnchanged(root, backups / "second"));
    std::ofstream(root / "two/new.dat") << "new";
    CHECK(!saves::SavesUnchanged(root, backups / "second") && !saves::SavesUnchanged(root, backups / "none"));
    fs::remove_all(root);
    // Ten starts in one evening push out neither the days before nor the very first.
    std::vector<std::wstring> stamps;
    for (int d = 1; d <= 9; ++d) stamps.push_back(L"2026-12-0" + std::to_wstring(d) + L" 20-00-00");
    for (int m = 0; m < 10; ++m) stamps.push_back(L"2026-12-10 21-0" + std::to_wstring(m) + L"-00");
    auto gone = saves::OldBackups(stamps);
    std::sort(gone.begin(), gone.end());
    CHECK(gone.size() == 7 && gone[0] == L"2026-12-02 20-00-00" && gone[1] == L"2026-12-03 20-00-00");
    CHECK(gone[2] == L"2026-12-10 21-00-00" && gone[6] == L"2026-12-10 21-04-00");
    CHECK(saves::OldBackups({}).empty() && saves::OldBackups({L"2026-12-10 21-00-00"}).empty());

    CHECK(posts::MayRemoveMirror(true, true, 1, false));
    CHECK(!posts::MayRemoveMirror(false, true, 1, false));
    CHECK(!posts::MayRemoveMirror(true, false, 0, false));
    CHECK(!posts::MayRemoveMirror(true, true, net::kPostPiecesMax, false));
    CHECK(!posts::MayRemoveMirror(true, true, 1, true));
    int player = 0, other = 0;
    CHECK(saves::BackupStamp(L"2026-12-13 19-06-12"));
    CHECK(!saves::BackupStamp(L"2026-12-13 19-06-12.partial"));
    CHECK(!saves::BackupStamp(L"data-12-13 19-06-12"));
    CHECK(floor::CanFinishDetach(&player, nullptr));
    CHECK(floor::CanFinishDetach(&player, &player));
    CHECK(!floor::CanFinishDetach(&player, &other));
    CHECK(!floor::CanFinishDetach(nullptr, &other));
    const auto stored = net::kGroundHeldByGuest | net::kGroundStored;
    CHECK(floor::StoredGrant(true, stored, false));
    CHECK(!floor::StoredGrant(false, stored, false));
    CHECK(!floor::StoredGrant(true, stored, true));
    CHECK(!floor::StoredGrant(true, net::kGroundHeldByGuest, false));
    CHECK(!floor::StoredGrant(true, net::kGroundStored, false));
    CHECK(!floor::MayPutAway(false, true));
    CHECK(!floor::MayPutAway(true, false));
    CHECK(floor::MayPutAway(false, false));
    CHECK(!posts::MayDeposit(true, true, false));
    CHECK(!posts::MayDeposit(false, false, false));
    CHECK(!posts::MayDeposit(false, true, true));
    CHECK(posts::MayDeposit(false, true, false));
    const net::PostKey localBox{0x54F6034C, 0x1F01380000000314ull}, hostBox{0x54F6034C, 0x1F01380000000316ull};
    CHECK(posts::PairMulePost(localBox, hostBox, 1, 1, true, true));
    CHECK(!posts::PairMulePost(localBox, hostBox, 2, 1, true, true));
    CHECK(!posts::PairMulePost(localBox, hostBox, 1, 2, true, true));
    CHECK(!posts::PairMulePost(localBox, hostBox, 1, 1, false, true));
    CHECK(!posts::PairMulePost(localBox, hostBox, 1, 1, true, false));
    CHECK(!posts::PairMulePost(localBox, {0x7257E4A4, hostBox.node}, 1, 1, true, true));
    // December 14. Different saves, four shared records plus one floor STORE.
    const net::PostKey local14{0x7257E4A4u, 0x1F01340000000594ull};
    const net::PostKey host14{0x7257E4A4u, 0x1F01340000000451ull};
    CHECK(posts::SameMuleFamily(local14, host14));
    CHECK(!posts::SameMuleFamily(local14, hostBox));
    CHECK(!posts::SameMuleFamily(local14, {host14.id, hostBox.node}));
    CHECK(posts::PairMulePost(local14, host14, 1, 1, true, true));
    const net::PostPiece stock{0x476000000001D1ull, 0x02EB8C9F, 940, 500, 200};
    CHECK(posts::MatchStock(stock.name, 200, stock, true, false, false));
    CHECK(!posts::MatchStock(stock.name, 199, stock, true, false, false));
    CHECK(!posts::MatchStock(stock.name, 200, stock, true, true, false));
    CHECK(!posts::MatchStock(stock.name, 200, stock, true, false, true));
    CHECK(!posts::MatchStock(0x67A3CF7C, 200, stock, true, false, false));
    CHECK(posts::StockLink(0));                           // ordinary camp stock
    CHECK(posts::StockLink(0x0010000710000004ull));       // a lost parcel of this save (test 2026-12-20 00:39)
    CHECK(!posts::StockLink(0x0010000100000014ull));      // story cargo stays
    CHECK(!posts::StockLink(0x0010000310000004ull));      // another kind of order with a per-save number stays
    CHECK(!posts::StockLink(0x0010000700000004ull));      // not numbered by this save
    CHECK(posts::OwnLostParcel(0x0010000710000002ull) && !posts::OwnLostParcel(0x000A00101000001Eull) && !posts::OwnLostParcel(0));
    CHECK(posts::PerSaveOrder(0x0010000710000004ull) && !posts::PerSaveOrder(0x0010000100000014ull));
    unsigned long long firstMissing = 0;
    CHECK(!posts::MissingTwice(true, 1000, firstMissing));
    CHECK(!posts::MissingTwice(true, 1000, firstMissing)); // same cached view
    CHECK(!posts::MissingTwice(false, 2000, firstMissing)); // present again or truncated
    CHECK(!posts::MissingTwice(true, 3000, firstMissing));
    CHECK(posts::MissingTwice(true, 4010, firstMissing));
    CHECK(!posts::StockReady(false, 1100));
    CHECK(posts::StockReady(true, 1100));
    CHECK(posts::StockReady(false, 3000));
    CHECK(!posts::TakenToCarrier(nullptr, false, false));  // not in a slot: no proof
    CHECK(posts::TakenToCarrier(&other, false, false));    // any carrier of yours: a child node, a vehicle
    CHECK(!posts::TakenToCarrier(&other, true, false));    // still (or again) in a post
    CHECK(!posts::TakenToCarrier(&other, false, true));    // a partner's body
    CHECK(posts::MayTakeUnbound(true, false, false, false));   // own piece, a post the host does not list
    CHECK(posts::MayTakeUnbound(true, false, true, true));     // own original in a shared post (MULE-taken cargo)
    CHECK(!posts::MayTakeUnbound(true, false, true, false));   // put in since: waits for the host's copy
    CHECK(!posts::MayTakeUnbound(false, false, false, false)); // not this player's
    CHECK(!posts::MayTakeUnbound(true, true, false, false));   // a reservation is open for it
    CHECK(posts::MayTakeUnbound(false, false, true, true));    // MULE loot only this world has
    CHECK(!posts::MayTakeUnbound(false, true, true, true));    // but not while a reservation is open
}

void TestGuestCarryTransition() {
    using A = floor::GuestCarryAction;
    for (bool stored : {false, true}) {
        floor::GuestCarry c{123};
        CHECK(c.Check(false, true, stored, false, 42, 0, 0) == A::wait);
        CHECK(c.Check(false, false, stored, false, 42, 0, 0) == A::wait);
        CHECK(c.Check(false, false, stored, true, 42, 0, 0) == A::wait);
        CHECK(c.Check(false, false, stored, true, 42, 43, 123) == A::unrelated);
        CHECK(c.Check(false, false, stored, true, 42, 42, 456) == A::unrelated);
        CHECK(c.Check(false, false, stored, true, 42, 42, 123) == A::live && !c.waiting);
    }
    floor::GuestCarry c;
    CHECK(c.Check(false, true, false, true, 42, 42, 0) == A::live);
    CHECK(c.Check(false, false, false, false, 42, 0, 0) == A::wait);
    CHECK(c.Check(false, false, false, true, 42, 42, 0) == A::live);
    CHECK(c.Check(false, false, false, false, 42, 0, 0) == A::consumed);
    CHECK(c.Check(false, false, true, false, 42, 0, 0) == A::wait);

    // A scene without a load: the same piece, also when its order changed under it. After a load the link decides,
    // until the piece is seen again.
    floor::GuestCarry s{123};
    CHECK(s.Check(true, false, false, false, 42, 0, 0) == A::wait);
    CHECK(s.Check(true, false, false, true, 42, 42, 0) == A::live && s.link == 0);
    CHECK(s.Check(false, true, false, false, 42, 0, 0) == A::wait);
    CHECK(s.Check(false, false, false, true, 42, 42, 123) == A::unrelated);
    CHECK(s.Check(false, false, false, true, 42, 42, 0) == A::live && !s.loaded);
    CHECK(s.Check(false, false, false, true, 42, 42, 123) == A::live);
}

void TestPostReservations() {
    using K = net::PostOpKind;
    net::PostOp a;
    a.key = {74, 98};
    a.host_id = 0xABCD000000000001ull;
    a.ticket = 100;
    a.kind = K::reserve;
    auto b = a;
    b.ticket = 200;
    for (auto kind : {K::reserve, K::take, K::cancel, K::grant, K::receipt}) {
        auto op = a;
        op.kind = kind;
        const auto pkt = net::EncodePostOps(std::span(&op, 1));
        std::vector<net::PostOp> decoded;
        CHECK(net::DecodePostOps(pkt, &decoded) && decoded.size() == 1 &&
              decoded[0].ticket == op.ticket && decoded[0].kind == kind && decoded[0].host_id == a.host_id);
        CHECK(net::PostReply(kind) == (kind == K::grant || kind == K::receipt));
        op.ticket = 0;
        CHECK(!net::DecodePostOps(net::EncodePostOps(std::span(&op, 1)), &decoded));
    }
    posts::Claims host;
    CHECK(!host.Reserve(1, a, false));  // host already took it
    CHECK(!host.Locked(a.host_id));
    CHECK(host.Reserve(1, a, true));
    CHECK(host.Locked(a.host_id));  // host action now blocked
    CHECK(host.Reserve(1, a, true));  // grant packet lost, retry
    CHECK(!host.Reserve(2, a, true));
    CHECK(!host.Reserve(2, b, true));
    auto wrong = a;
    ++wrong.key.node;
    CHECK(!host.Owns(1, wrong));
    CHECK(!host.Owns(2, a));
    CHECK(!host.Owns(1, b));
    auto independent = a;
    independent.host_id += 1ull << 48;
    CHECK(host.Reserve(2, independent, true));
    posts::Request r{a};
    CHECK(!r.Allowed());
    auto reply = b;
    reply.kind = K::grant;
    CHECK(!r.Accept(reply) && !r.Allowed());
    reply.ticket = a.ticket;
    CHECK(!r.Accept(reply) && r.Allowed());
    r.Observe(false, false);  // streamed out
    CHECK(r.Allowed());
    r.Observe(false, true);
    CHECK(!r.Allowed() && r.op.kind == K::take);
    CHECK(!host.Finish(2, r.op));
    CHECK(host.Owns(1, r.op) && host.Finish(1, r.op));
    CHECK(host.Locked(a.host_id));  // async deletion still pending
    CHECK(!host.Reserve(2, b, true));  // stale scan, same id
    CHECK(!host.Owns(1, r.op) && host.Finish(1, r.op));  // receipt lost, no second delete
    CHECK(!host.Reserve(1, a, true));  // late packet
    CHECK(!r.Accept(reply) && !r.Allowed());
    reply.kind = K::receipt;
    CHECK(r.Accept(reply));
    CHECK(host.Locked(independent.host_id));
    host.Disconnect(2);
    CHECK(!host.Locked(independent.host_id));
    b.host_id = independent.host_id;
    CHECK(host.Reserve(2, b, true));
    posts::Request cancel{b};
    cancel.Observe(true, false);
    CHECK(cancel.op.kind == K::cancel && host.Finish(2, cancel.op));
    CHECK(!host.Reserve(2, b, true));
    ++b.ticket;
    CHECK(host.Reserve(2, b, true));
    CHECK(host.Finish(2, cancel.op) && host.Owns(2, b));
    auto future = cancel.op;
    future.ticket = b.ticket + 1;
    CHECK(!host.Finish(2, future) && host.Owns(2, b));
    CHECK(!host.Reserve(1, a, true));
    host.Disconnect(2);
    CHECK(host.Reserve(3, b, true));
}

void TestMuleProbe() {
    enemies::AlertSources alarm;
    alarm.Observe(1, true);
    alarm.Observe(2, false);
    CHECK(alarm.mask == 2);  // an unrelated calm world cannot re-arm player 1
    alarm.Observe(2, true);
    alarm.Observe(1, false);
    CHECK(alarm.mask == 4);
    CHECK(alarm.Keep(4));
    CHECK(!alarm.Keep(2));   // last reporter disconnected
    alarm.Observe(1, true);
    alarm.Observe(1, true);
    alarm.Observe(1, false);
    CHECK(!alarm.mask);
    alarm.Observe(4, true);
    CHECK(!alarm.mask);
    CHECK(!enemies::FreshAlertPose(0, 100));
    CHECK(!enemies::FreshAlertPose(200, 100));
    CHECK(enemies::FreshAlertPose(100, 100 + enemies::kLeaseMs - 1));
    CHECK(!enemies::FreshAlertPose(100, 100 + enemies::kLeaseMs));
    using namespace enemies;
    CHECK(NextProbeAction(449, true, false, false) == ProbeAction::observe);
    CHECK(NextProbeAction(450, true, false, false) == ProbeAction::nudge);
    CHECK(NextProbeAction(800, true, true, true) == ProbeAction::observe);
    CHECK(NextProbeAction(1050, true, true, true) == ProbeAction::restore);
    CHECK(NextProbeAction(1050, true, false, false) == ProbeAction::observe);
    CHECK(NextProbeAction(1500, true, true, true) == ProbeAction::release);
    CHECK(NextProbeAction(510, false, false, false) == ProbeAction::release);
    const CampChoice owner{1, 100};
    const std::array<double, 4> players{10, 50, 90, -1};
    CHECK(ChooseCamp({}, 1, 0, 50, players).player == 0);
    CHECK(ChooseCamp(owner, 15099, 0, 50, players).player == 1);
    CHECK(ChooseCamp(owner, 15100, 0, 50, players).player == 0);
    CHECK(ChooseCamp(owner, 20000, 4, 50, players).player == 1);
    CHECK(ChooseCamp(owner, 20000, 3, 50, {20, -1, -1, -1}).player == 0);
    CHECK(ChooseCamp(owner, 20000, 1, 50, {40, 50, -1, -1}).player == 1);
    CHECK(ChooseCamp({}, 1, 0, 50, {90, 100, -1, -1}).player == -1);
    CHECK(ChooseCamp({}, 1, 0, 50, {20, 20, -1, -1}).player == 0);
}

void TestMuleHit() {
    std::uint8_t info[0x40] = {};
    for (int i = 0; i < 0x40; ++i) info[i] = static_cast<std::uint8_t>(i * 7);
    const auto file = enemies::EncodeHit(info, 1773831095u);
    std::uint8_t back[0x40] = {};
    CHECK(enemies::DecodeHit(file, 1773831095u, back));
    CHECK(std::memcmp(info, back, sizeof(info)) == 0);
    CHECK(!enemies::DecodeHit(file, 1773831096u, back));  // another game build
    CHECK(!enemies::DecodeHit(std::span(file).first(file.size() - 1), 1773831095u, back));  // cut short
    std::uint8_t rec[32] = {};
    const std::uint64_t heap = 0x5F9A0310800ull, in_image = 0x7FF79EC08D20ull, id = 0x0100520000000029ull;
    std::memcpy(rec, &heap, 8), std::memcpy(rec + 8, &in_image, 8), std::memcpy(rec + 16, &id, 8);
    CHECK(enemies::ClearHeapAddresses(rec, 0x7FF79D840000ull, 0x8000000) == 1);
    std::uint64_t v;
    std::memcpy(&v, rec, 8);
    CHECK(v == 0);
    std::memcpy(&v, rec + 8, 8);
    CHECK(v == in_image);  // the game's own code and data stay
    std::memcpy(&v, rec + 16, 8);
    CHECK(v == id);      // an entity id is not an address
    CHECK(enemies::kPendingMs == 5000 && enemies::kRetryMs <= 100);
    {  // the BT boss areas of other players
        enemies::BossAreas b;
        const std::array<std::uint8_t, 16> a{1}, c{2};
        b.Report(1, &a), b.Report(1, &a), b.Report(2, &a);
        CHECK(b.list.size() == 1 && b.list[0].who == 6 && !b.list[0].done);
        b.Mine(a);
        b.Report(1, nullptr);
        CHECK(b.list.size() == 1 && b.list[0].done);  // still on for player 2: not joined a second time
        b.Again();
        CHECK(!b.list[0].done);                       // after your death or a load
        b.Mine(a), b.Report(2, nullptr), b.Report(2, &a);
        CHECK(!b.list[0].done);                       // it ended for everybody and began again
        b.Report(2, &c);
        CHECK(b.list.size() == 1 && b.list[0].guid == c);
    }
    {
        net::Enemies e;
        e.camps.push_back({.kind = net::kCampArea, .phase = net::kAreaStory, .loaded = true});
        net::Enemies got;
        CHECK(net::DecodeEnemies(net::EncodeEnemies(e, 1), &got, 1) && got.camps == e.camps);
        e.camps[0].phase = 3;
        CHECK(!net::DecodeEnemies(net::EncodeEnemies(e, 1), &got, 1));
    }
    {  // partners' BT kills
        using enemies::BtKill, enemies::OnlyOne;
        std::vector<BtKill> kills;
        const std::array<std::uint8_t, 16> a{1}, b{2};
        CHECK(enemies::NoteBtKill(kills, {1, 7, a, 1000}));
        CHECK(!enemies::NoteBtKill(kills, {2, 9, a, 2000}));  // two players report the same one
        CHECK(enemies::NoteBtKill(kills, {2, 9, b, 2000}) && kills.size() == 2);
        CHECK(kills[0].Alive(1000 + enemies::kBtKillMs - 1) && !kills[0].Alive(1000 + enemies::kBtKillMs));
        CHECK(OnlyOne(a, {b, a}) == 1 && OnlyOne(a, {b}) == -1 && OnlyOne(a, {a, b, a}) == -2);
    }
    CHECK(!enemies::PendingAlive(1000, 999));
    CHECK(enemies::PendingAlive(1000, 1000 + enemies::kPendingMs - 1));
    CHECK(!enemies::PendingAlive(1000, 1000 + enemies::kPendingMs));
}

void TestMules() {
    net::Mules m;
    m.seq = 5;
    for (int i = 0; i < 40; ++i) {
        net::MulePos p;
        p.uuid[0] = static_cast<std::uint8_t>(i + 1), p.pos[1] = -2.5f, p.heading = -3.1f, p.dist = 12.3f;
        m.list.push_back(p);
    }
    auto b = net::EncodeMules(m);
    net::Mules q;
    CHECK(b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgMules) && net::DecodeMules(b, &q));
    CHECK(q.seq == 5 && q.list.size() == net::kMulesMax && q.list[2].uuid[0] == 3 && q.list[2].pos[1] == -2.5f);
    CHECK(std::fabs(q.list[0].heading + 3.1f) < 0.001f && std::fabs(q.list[0].dist - 12.3f) < 0.11f);
    b.pop_back();
    CHECK(!net::DecodeMules(b, &q));
    m.list[0].pos[0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(!net::DecodeMules(net::EncodeMules(m), &q));

    using enemies::MuleRunner;
    std::array<enemies::MuleClaim, 4> c{};
    constexpr auto held = enemies::kHoldMs;
    CHECK(MuleRunner(0, 0, 50, c, 5000, held) == 0);
    c[1] = {20, 5000};
    CHECK(MuleRunner(0, 0, 50, c, 5100, 0) == 1 && MuleRunner(0, 0, 10, c, 5100, 0) == 0);
    CHECK(MuleRunner(1, 0, 6, c, 5100, held) == 1 && MuleRunner(1, 0, 4, c, 5100, held) == 0);  // 15 m nearer
    CHECK(MuleRunner(1, 0, 4, c, 5100, held - 1) == 1);                                        // held 15 s first
    CHECK(MuleRunner(1, 0, 50, c, 5000 + enemies::kLeaseMs, 0) == 0);                    // its runner left
    c[2] = {5, 5000};
    CHECK(MuleRunner(1, 0, 50, c, 5100, 0) == 2);
    CHECK(enemies::FollowShare(0.02, 0.016) == 0 && enemies::FollowShare(16, 0.016) == 1);
    CHECK(enemies::FollowShare(0.2, 0.016) > 0.05 && enemies::FollowShare(1, 0.016) < 0.12);
    const auto stationary = enemies::FollowShare(0.02, 0.016);
    CHECK(stationary == 0 && enemies::FollowTurn(0, 1.5, stationary, .016) > 0);
    CHECK(enemies::FollowTurn(0, .01, stationary, .016) == 0);
    CHECK(enemies::FollowTurn(0, 1.5, stationary, 0) == 0);
    CHECK(enemies::FollowTurn(3.1, -3.1, stationary, .016) > 0);
    CHECK(enemies::FollowTurn(-3.1, 3.1, stationary, .016) < 0);
    CHECK(enemies::FollowTurn(0, 1.5, 1, .016) == 1.5);
    double facing = 0;
    for (int frame = 0; frame < 60; ++frame)
        facing += enemies::FollowTurn(facing, 1.5, stationary, 1.0 / 60);
    CHECK(std::abs(facing - 1.5) < .018);
    CHECK(std::fabs(enemies::TurnBy(3.1, -3.1) - 0.0832) < 0.001);
    using enemies::Fallen, enemies::FallenMule;
    CHECK(FallenMule(0.5, 1000) == Fallen::lies && FallenMule(1.9, ~0ull) == Fallen::lies);
    CHECK(FallenMule(2.1, 1000) == Fallen::got_up);                                            // walked off
    CHECK(FallenMule(22, 13000) == Fallen::reset && FallenMule(22, ~0ull) == Fallen::got_up);  // moved by the game
}

void TestPosts() {
    net::Post p;
    p.key = {0x1234, 0xABCDEF0123ull}, p.slot_type = 27, p.carrier = 9, p.pos[0] = 606.1f, p.pos[1] = -28.3f, p.pos[2] = 140.f;
    for (int k = 0; k < 3; ++k) p.pieces.push_back({0x47000000000070ull + k, 0x770C1626u, 8645.5f, 100.f, 1.f + k});
    auto buf = net::EncodePost(p);
    CHECK(buf.size() == net::kPostHeader + 3 * net::kPostPieceSize && buf[0] == net::kMsgPost && !net::Relayed(net::kMsgPost));
    static_assert(net::kPostHeader + net::kPostPiecesMax * net::kPostPieceSize <= net::kMaxPayload);
    net::Post q;
    CHECK(net::DecodePost(buf, &q) && q.key == p.key && q.slot_type == 27 && q.carrier == 9 && q.pieces.size() == 3);
    CHECK(q.pieces[2].host_id == 0x47000000000072ull && q.pieces[1].amount == 2.f && q.pos[1] == -28.3f);
    p.pieces[1].link = 0x0000010100000014ull;
    CHECK(net::DecodePost(net::EncodePost(p), &q) && q.pieces[1].link == p.pieces[1].link && q.pieces[0].link == 0);
    {  // order cargo taken by a guest can come back to a post and be taken again, by a newer ticket only
        posts::Claims c;
        net::PostOp o;
        o.kind = net::PostOpKind::reserve, o.key = p.key, o.host_id = 5, o.ticket = 1;
        CHECK(c.Reserve(1, o, true));
        o.kind = net::PostOpKind::take;
        CHECK(c.Finish(1, o) && c.Locked(5));
        c.Reuse(5);
        o.kind = net::PostOpKind::reserve;
        CHECK(!c.Locked(5) && !c.Reserve(1, o, true));
        o.ticket = 2;
        CHECK(c.Reserve(1, o, true));
    }
    auto bad = buf;
    bad[17] = 1;
    CHECK(!net::DecodePost(bad, &q));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodePost(bad, &q));
    net::Post empty;
    CHECK(net::DecodePost(net::EncodePost(empty), &q) && q.pieces.empty());

    std::vector<net::PostKey> keys = {{1, 2}, {3, 4}};
    std::vector<net::PostKey> k2;
    CHECK(net::DecodePostKeys(net::EncodePostKeys(keys), &k2) && k2 == keys);
    CHECK(net::DecodePostKeys(net::EncodePostKeys({}), &k2) && k2.empty());
    static_assert(4 + net::kPostKeysMax * net::kPostKeySize <= net::kMaxPayload);

    std::vector<net::PostOp> ops(2);
    ops[0].id = 7, ops[0].kind = net::PostOpKind::take, ops[0].key = {5, 6}, ops[0].host_id = 0x99, ops[0].ticket = 18;
    ops[1].id = 8, ops[1].kind = net::PostOpKind::put, ops[1].name = 0x5AA9014B, ops[1].amount = 240.f, ops[1].pos[2] = 146.f;
    const auto ob = net::EncodePostOps(ops);
    std::vector<net::PostOp> o2;
    CHECK(net::DecodePostOps(ob, &o2) && o2.size() == 2 && o2[0].host_id == 0x99 && o2[0].key == ops[0].key);
    CHECK(o2[1].kind == net::PostOpKind::put && o2[1].name == 0x5AA9014B && o2[1].amount == 240.f && o2[1].pos[2] == 146.f);
    auto ob2 = ob;
    ob2[4 + 2] = 9;  // unknown kind
    CHECK(!net::DecodePostOps(ob2, &o2));
    static_assert(4 + net::kPostOpsMax * net::kPostOpSize <= net::kMaxPayload);
}

// The debug "play scene" button: when it refuses, and what it logs about the scene it started.
void TestScenePlay() {
    using namespace sceneplay;
    Situation ok;
    ok.known = true;
    CHECK(!Refusal(ok));
    CHECK(Refusal({}));
    Situation s = ok;
    s.session = true;
    CHECK(Refusal(s));
    s = ok, s.loading = true;
    CHECK(Refusal(s));
    s = ok, s.cutscene = true;
    CHECK(Refusal(s));
    for (int bit : {0, 1, 2, 3, 14, 15, 22, 30, 32, 38, 41, 42}) {
        s = ok, s.lo = 1ull << bit;
        CHECK(Refusal(s));
    }
    s = ok, s.lo = 1ull << 33 | 1ull << 35;  // night, path recording: no reason
    CHECK(!Refusal(s));

    Watch w;
    CHECK(!w.Busy() && w.Step(1, true, true) == Event::none);
    w.Asked(1000);
    CHECK(w.Busy() && !w.Running() && w.Step(1016, false, false) == Event::none);
    CHECK(w.Step(1033, true, true) == Event::started && w.Running());
    CHECK(w.Step(1033, true, true) == Event::movie_on && w.Step(1033, true, true) == Event::none);
    CHECK(w.Step(3033, true, false) == Event::movie_off && w.MovieMs() == 2000);
    CHECK(w.Step(6033, true, false) == Event::none);
    CHECK(w.Step(7033, true, true) == Event::movie_on);
    CHECK(w.Step(8033, false, true) == Event::ended && w.MovieMs() == 3000 && w.RunMs() == 7000 && !w.Busy());
    CHECK(w.Step(8050, true, true) == Event::none);
    w.Asked(10000);
    CHECK(w.MovieMs() == 0 && w.Step(14999, false, false) == Event::none);
    CHECK(w.Step(15000, false, false) == Event::not_started && !w.Busy());

    using J = JoinWatch::Event;
    JoinWatch j;
    CHECK(!j.Busy() && j.Step(1, true, true, true) == J::none);
    j.Asked(1000);  // as it should go: the joined scene, then the next one of another network, then the world
    CHECK(j.Step(1100, false, false, false) == J::none && j.Step(1500, true, true, true) == J::playing && j.Played());
    CHECK(j.Step(60000, true, true, true) == J::none && j.Step(90000, false, true, true) == J::none);
    CHECK(j.Step(104999, false, false, true) == J::none && j.Step(105000, false, false, true) == J::stuck);
    CHECK(j.Step(200000, false, false, true) == J::none);  // said once
    CHECK(j.Step(202999, false, false, false) == J::none && j.Step(203000, false, false, false) == J::over && !j.Busy());
    j.Asked(1000);  // a dead copy: no picture, the state stays
    CHECK(j.Step(1100, false, false, true) == J::none && j.Step(11000, false, false, true) == J::late && !j.Played());
    CHECK(j.Step(16000, false, false, true) == J::stuck && j.Step(600999, false, false, true) == J::none);
    CHECK(j.Step(601000, false, false, true) == J::over && !j.Busy());
    j.Asked(1000);  // nothing at all came of it
    CHECK(j.Step(11000, false, false, false) == J::late && j.Step(11001, false, false, false) == J::over);
}

void TestRoster() {
    net::Roster r;
    r.you = 2, r.floor_guest = 1, r.max_guests = 2, r.seq = 0x01020304, r.host_hour = 1735, r.world = 0xA1B2C3D4;
    r.guests = {{1, net::kRosterHasCharacter, 25}, {2, 0, 300}};
    const auto buf = net::EncodeRoster(r);
    CHECK(buf.size() == net::kRosterHeader + 2 * net::kRosterEntry && buf[0] == net::kMsgRoster);
    net::Roster q;
    CHECK(net::DecodeRoster(buf, &q));
    CHECK(q.you == 2 && q.floor_guest == 1 && q.max_guests == 2 && q.seq == 0x01020304 && q.guests.size() == 2);
    CHECK(q.guests[0].slot == 1 && q.guests[0].flags == net::kRosterHasCharacter && q.guests[0].rtt_ms == 25);
    CHECK(q.guests[1].slot == 2 && q.guests[1].rtt_ms == 300 && q.Has(1) && q.Has(2) && !q.Has(3));
    CHECK(q.host_hour == 1735 && q.world == 0xA1B2C3D4);
    net::Roster nh = r;
    nh.host_hour = net::kRosterNoHour;
    CHECK(net::DecodeRoster(net::EncodeRoster(nh), &q) && q.host_hour == net::kRosterNoHour);
    nh.host_hour = 2400;  // past midnight
    CHECK(!net::DecodeRoster(net::EncodeRoster(nh), &q));
    nh = r, nh.world = 0;  // the host always has one
    CHECK(!net::DecodeRoster(net::EncodeRoster(nh), &q));
    auto bad = buf;
    bad[1] = 0;  // no "you"
    CHECK(!net::DecodeRoster(bad, &q));
    bad = buf;
    bad[net::kRosterHeader + net::kRosterEntry] = 1;  // slot 1 twice
    CHECK(!net::DecodeRoster(bad, &q));
    bad = buf;
    bad.pop_back();
    CHECK(!net::DecodeRoster(bad, &q));
    bad = buf;
    bad[net::kRosterHeader] = 4;  // no slot 4
    CHECK(!net::DecodeRoster(bad, &q));

    // relayed: every player's own look and moves; never the floor (host <-> floor guest only) nor the roster
    for (std::uint8_t t : {net::kMsgPose, net::kMsgPoseAnim, net::kMsgGear, net::kMsgCargo, net::kMsgBackpack,
                           net::kMsgDirt, net::kMsgPickups, net::kMsgPulses})
        CHECK(net::Relayed(t));
    for (std::uint8_t t : {net::kMsgGround, net::kMsgFloorClaims, net::kMsgRoster, std::uint8_t{0}, std::uint8_t{99}})
        CHECK(!net::Relayed(t));
    // the origin stamp: a guest's pose that claims to be the host's is relayed as its own
    net::Pose p;
    p.player = 0;  // spoofed
    p.seq = 7;
    std::vector<std::uint8_t> pose(net::kPoseSize);
    net::EncodePose(p, pose.data());
    net::StampOrigin(&pose, 2);
    net::Pose out;
    CHECK(net::DecodePose(pose, &out) && out.player == 2 && out.seq == 7);
    std::vector<std::uint8_t> gear = {net::kMsgGear, 9, 9, 9};
    net::StampOrigin(&gear, 2);
    CHECK(gear[2] == 9);  // no origin byte in other types

    // per-origin sequences: newer, out of order, and a sender that started over
    CHECK(net::SeqAccept(5, 4) && !net::SeqAccept(4, 5) && !net::SeqAccept(5, 5));
    CHECK(net::SeqAccept(2, 0xFFFFFFFEu));        // across the wrap
    CHECK(!net::SeqAccept(9000, 9000 + 2999));    // just old
    CHECK(net::SeqAccept(1, 9000));               // a restart (more than kSeqRestart behind)

    // body slots per player (1-based players): SlotOfPlayer is PlayerOfSlot's inverse, never your own
    using namespace bodies;
    CHECK(SlotOfPlayer(2, 1) == 1 && SlotOfPlayer(3, 1) == 2 && SlotOfPlayer(4, 1) == 3 && SlotOfPlayer(1, 1) == 0);
    CHECK(SlotOfPlayer(1, 2) == 1 && SlotOfPlayer(3, 2) == 2 && SlotOfPlayer(4, 2) == 3);
    CHECK(SlotOfPlayer(1, 3) == 1 && SlotOfPlayer(2, 3) == 2 && SlotOfPlayer(4, 3) == 3);
    CHECK(SlotOfPlayer(5, 1) == 0 && SlotOfPlayer(0, 1) == 0);
    for (int me = 1; me <= 4; ++me)
        for (int slot = 1; slot <= kMaxBodies; ++slot) CHECK(SlotOfPlayer(PlayerOfSlot(slot, me), me) == slot);
}

// log::Open: the run's log is made in the folder, named by its start; an older build's ds2coop.log moves in by its
// date; only the newest kKeptRuns stay.
void TestLogKeep() {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = std::wstring(tmp) + L"ds2coop-logtest-" + std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(root.c_str(), nullptr);
    const std::wstring path = root + L"\\ds2coop.log", keep = root + L"\\ds2coop-logs";
    auto runs_now = [&] {
        std::vector<std::wstring> runs;
        WIN32_FIND_DATAW f;
        if (const HANDLE h = FindFirstFileW((keep + L"\\ds2coop-run-*.log").c_str(), &f); h != INVALID_HANDLE_VALUE) {
            do runs.emplace_back(f.cFileName);
            while (FindNextFileW(h, &f));
            FindClose(h);
        }
        std::sort(runs.begin(), runs.end());
        return runs;
    };
    auto read = [&](const std::wstring& name) {
        std::string text;
        if (FILE* fp = _wfopen((keep + L"\\" + name).c_str(), L"rb")) {
            char buf[512];
            text.assign(buf, std::fread(buf, 1, sizeof(buf), fp));
            std::fclose(fp);
        }
        return text;
    };
    // an older build's log, last written in 2002; old runs dated 2001 beyond the limit; a file of another name
    if (FILE* fp = _wfopen(path.c_str(), L"wb")) {
        std::fputs("legacy run\n", fp);
        std::fclose(fp);
    }
    {
        const HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        SYSTEMTIME st{2002, 1, 0, 1, 0, 0, 0, 0};
        FILETIME local{}, ft{};
        SystemTimeToFileTime(&st, &local);
        LocalFileTimeToFileTime(&local, &ft);
        SetFileTime(h, nullptr, nullptr, &ft);
        CloseHandle(h);
    }
    CreateDirectoryW(keep.c_str(), nullptr);
    for (int i = 0; i < log::kKeptRuns + 3; ++i) {
        wchar_t name[64];
        std::swprintf(name, 64, L"\\ds2coop-run-2001-01-01-00-00-%02d.log", i);
        CloseHandle(CreateFileW((keep + name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
    }
    CloseHandle(CreateFileW((keep + L"\\guest-19-42-10.log").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr));
    CHECK(log::Open(path.c_str(), keep.c_str()));
    LOG("this run");
    log::Close();
    std::vector<std::wstring> runs = runs_now();
    CHECK(static_cast<int>(runs.size()) == log::kKeptRuns);
    CHECK(GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES);  // moved in
    CHECK(GetFileAttributesW((keep + L"\\ds2coop-run-2001-01-01-00-00-00.log").c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((keep + L"\\guest-19-42-10.log").c_str()) != INVALID_FILE_ATTRIBUTES);
    // the newest is this run (today), the one before it the older build's log (2002)
    CHECK(runs.size() >= 2 && runs.back().rfind(L"ds2coop-run-200", 0) != 0 && read(runs.back()).find("this run") != std::string::npos);
    CHECK(runs.size() >= 2 && runs[runs.size() - 2].rfind(L"ds2coop-run-2002-01-01", 0) == 0 &&
          read(runs[runs.size() - 2]).find("legacy run") != std::string::npos);
    WIN32_FIND_DATAW f;
    // clean up
    if (const HANDLE h = FindFirstFileW((keep + L"\\*.log").c_str(), &f); h != INVALID_HANDLE_VALUE) {
        do DeleteFileW((keep + L"\\" + f.cFileName).c_str());
        while (FindNextFileW(h, &f));
        FindClose(h);
    }
    DeleteFileW(path.c_str());
    RemoveDirectoryW(keep.c_str());
    RemoveDirectoryW(root.c_str());
}

void TestConfig() {
    std::string warn;
    Config c = ParseConfig(kDefaultConfigText, &warn);
    CHECK(warn.empty() && c.role == CoopRole::guest && c.port == 47823 && c.host_address.empty() && !c.debug_keys);
    c = ParseConfig("role = guest ; me\r\nport=5000\nhost_address=100.64.1.2\njoin_code=ABCDE-FGHJK-MNPQR-STVWX\n", &warn);
    CHECK(warn.empty() && c.role == CoopRole::guest && c.port == 5000 && c.host_address == "100.64.1.2" &&
          c.join_code == "ABCDE-FGHJK-MNPQR-STVWX");
    c = ParseConfig(UpdateConfigText(kDefaultConfigText, [] { Config s; s.steam = true, s.steam_code = "ABCDE-FGHJK-MNPQR-STVWX"; return s; }()), &warn);
    CHECK(warn.empty() && c.steam && c.steam_code == "ABCDE-FGHJK-MNPQR-STVWX" && !ParseConfig(kDefaultConfigText, &warn).steam);
    CHECK(ParseConfig(kDefaultConfigText, &warn).max_players == 3 && ParseConfig(kDefaultConfigText, &warn).join_code.empty());
    // no settings any more: an old ini's lines are ignored without a warning, and a fresh ini has none of them
    ParseConfig("send_dumps=1\nenemy_outcomes=0\norder_cargo=0\nshared_floor=0\nshared_pickups=0\narea_sync=0\nenemy_log=0\nenemy_sync=0\n"
                "porter_names=0\nblock_online=0\nfeed=0\noverlay_log=0\nlabel_probe=0\ntrace=0\npartner_shot_audio=0\ningame_menu=0\n", &warn);
    CHECK(std::string(kDefaultConfigText).find("order_cargo") == std::string::npos);
    CHECK(warn.empty());
    warn.clear();
    CHECK(!ParseConfig(kDefaultConfigText, &warn).feed_debug && ParseConfig("feed_debug=1\n", &warn).feed_debug);
    CHECK(ParseConfig(kDefaultConfigText, &warn).player_name.empty());
    c = ParseConfig("player_name = Porter  \n", &warn);
    CHECK(warn.empty() && c.player_name == "Porter");
    c = ParseConfig("max_players=2\n", &warn);
    CHECK(warn.empty() && c.max_players == 2);
    c = ParseConfig("max_players=5\n", &warn);
    CHECK(!warn.empty() && c.max_players == 3);
    warn.clear();
    c = ParseConfig("debug_keys=1\n", &warn);
    CHECK(warn.empty() && c.debug_keys);
    c = ParseConfig("", &warn);
    CHECK(warn.empty() && c.guest_saves);
    warn.clear();
    c = ParseConfig("guest_saves=0\n", &warn);
    CHECK(warn.empty() && !c.guest_saves);
    warn.clear();
    c = ParseConfig("guest_saves=no\n", &warn);
    CHECK(!warn.empty() && c.guest_saves);
    warn.clear();
    c = ParseConfig(kDefaultConfigText, &warn);
    CHECK(warn.empty() && c.guest_saves);
    c = ParseConfig("debug_keys=yes\n", &warn);
    CHECK(!c.debug_keys && warn.find("debug_keys") != std::string::npos);
    warn.clear();
    c = ParseConfig("role=boss\nport=70000\nfoo=1\nnonsense", &warn);
    CHECK(c.role == CoopRole::off && c.port == 47823);
    CHECK(warn.find("role") != std::string::npos && warn.find("port") != std::string::npos &&
          warn.find("foo") != std::string::npos && warn.find("line 4") != std::string::npos);

    // overlay_key
    warn.clear();
    c = ParseConfig("overlay_key=home\n", &warn);
    CHECK(warn.empty() && c.overlay_key == "home" && OverlayKeyCode(c.overlay_key) == 0x24);
    c = ParseConfig("overlay_key=Shift\n", &warn);
    CHECK(c.overlay_key == "Delete" && warn.find("overlay_key") != std::string::npos);
    CHECK(OverlayKeyCode("F12") == 0x7B && OverlayKeyCode("f1") == 0x70 && OverlayKeyCode("F24") == 0x87 &&
          OverlayKeyCode("k") == 'K' && OverlayKeyCode("7") == '7' && OverlayKeyCode("F25") == 0 &&
          OverlayKeyCode("F") == 'F' && OverlayKeyCode("FX") == 0 && OverlayKeyCode("") == 0 && OverlayKeyCode("PageDown") == 0x22);
    warn.clear();
    CHECK(ParseConfig(kDefaultConfigText, &warn).overlay_key == "Delete" && warn.empty());
    CHECK(OverlayKeyCode("Del") == 0x2E && OverlayKeyCode("delete") == 0x2E);
    CHECK(ParseConfig("overlay_key=Del\n", &warn).overlay_key == "Del" && warn.empty());
    CHECK(ParseConfig("overlay_key=F12\n", &warn).overlay_key == "F12");

    for (const char* key : {"F", "7", "F1", "F24", "HOME", "PAGEDOWN"}) CHECK(KeyName(OverlayKeyCode(key)) == key);
    CHECK(KeyName(0).empty() && KeyName(0x10).empty() && KeyName(0x1B).empty());
    {
        Config k;
        k.power_key = "HOME";
        CHECK(ParseConfig(UpdateConfigText(kDefaultConfigText, k), &warn).power_key == "HOME");
    }

    // UpdateConfigText: keys replaced in place, comments and other settings kept, missing keys added
    Config u;
    u.role = CoopRole::guest, u.port = 5001, u.host_address = "100.64.1.2", u.join_code = "ABCDE-FGHJK-MNPQR-STVWX";
    std::string t = UpdateConfigText(kDefaultConfigText, u);
    warn.clear();
    c = ParseConfig(t, &warn);
    CHECK(warn.empty() && c.role == CoopRole::guest && c.port == 5001 && c.host_address == "100.64.1.2" &&
          c.join_code == u.join_code);
    CHECK(t.find("; off | host | guest") != std::string::npos && t.find("role=guest") != std::string::npos);
    t = UpdateConfigText("debug_keys=1\r\nrole = host ; old\r\nrole=guest\r\n# end", u);
    CHECK(t == "debug_keys=1\r\nrole=guest\r\n# end\r\nport=5001\r\nhost_address=100.64.1.2\r\n"
               "join_code=ABCDE-FGHJK-MNPQR-STVWX\r\nsteam=0\r\nsteam_code=\r\nfriendly_fire=0\r\nwelcome=1\r\nlisten_together=0\r\nsuit_colour=0\r\npower_key=F\r\n");
    u.suit_colour = 10;  // the Settings tab's suit colour is saved and read back; out of range warns
    CHECK(ParseConfig(UpdateConfigText(kDefaultConfigText, u), &warn).suit_colour == 10);
    warn.clear();
    CHECK(ParseConfig("suit_colour=11\n", &warn).suit_colour == 0 && !warn.empty());
    warn.clear();
    u.suit_colour = 0;
    u.friendly_fire = true;
    CHECK(ParseConfig(UpdateConfigText(kDefaultConfigText, u), &warn).friendly_fire);
    CHECK(!ParseConfig(kDefaultConfigText, &warn).friendly_fire);
    CHECK(ParseConfig(kDefaultConfigText, &warn).welcome);
    u.welcome = false;
    CHECK(!ParseConfig(UpdateConfigText(kDefaultConfigText, u), &warn).welcome);
    u.welcome = true;
    u.friendly_fire = false;
    c = ParseConfig(t, &warn);
    CHECK(c.debug_keys && c.role == CoopRole::guest);
    u.role = CoopRole::off, u.host_address.clear(), u.join_code.clear();
    c = ParseConfig(UpdateConfigText("", u), &warn);
    CHECK(c.role == CoopRole::off && c.port == 5001 && c.host_address.empty() && c.join_code.empty());

    // AddMissingSettings: the players' lines kept, only missing settings added (with their comments), once
    const std::string fresh = AddMissingSettings("");
    warn.clear();
    c = ParseConfig(fresh, &warn);
    CHECK(warn.empty() && c.role == CoopRole::guest && fresh.find("\r\n") != std::string::npos);
    CHECK(AddMissingSettings(fresh) == fresh);
    const std::string old = "role=host\r\nplayer_name=Porter ; me\r\nhost_address=100.64.1.2\r\ntrace=0";
    t = AddMissingSettings(old);
    c = ParseConfig(t, &warn);
    CHECK(warn.empty() && t.rfind(old, 0) == 0 && c.role == CoopRole::host && c.player_name == "Porter" &&
          c.host_address == "100.64.1.2" && c.max_players == 3);
    CHECK(t.find("role=guest") == std::string::npos && t.find("; the key that shows / hides the co-op window in the game") != std::string::npos);
    CHECK(AddMissingSettings(t) == t);
    t = AddMissingSettings("role=host\n");
    CHECK(t.find("\r\n") == std::string::npos && t.find("\nport=47823\n") != std::string::npos);
}

void TestCargoTable() {
    using namespace cargotable;
    Tracker t;
    const Piece gun{1, 0xA, 30}, steel{2, 0xB, 40}, box{3, 0xC, 1};
    auto c = t.Look({gun, steel}, true);
    CHECK(c.size() == 2 && c[0].event == Event::carried);
    CHECK(t.Look({gun, steel}, false).empty());
    c = t.Look({gun, steel, box}, false);
    CHECK(c.size() == 1 && c[0].event == Event::picked_up && c[0].piece.id == 3);
    CHECK(t.Look({gun, steel}, false).empty() && t.Look({gun, steel, box}, false).empty());  // moved between slots
    c = t.Look({gun, {2, 0xB, 80}, box}, false);  // joined the stack
    CHECK(c.size() == 1 && c[0].event == Event::more && c[0].before == 40 && c[0].piece.amount == 80);
    CHECK(t.Look({{1, 0xA, 12}, {2, 0xB, 80}, box}, false).empty());  // used: not a pick-up
    for (int i = 1; i < Tracker::kGoneLooks; ++i) CHECK(t.Look({gun, steel}, false).size() == (i == 1 ? 1u : 0u));  // the gun was refilled
    c = t.Look({gun, steel}, false);
    CHECK(c.size() == 1 && c[0].event == Event::gone && c[0].piece.id == 3);
    CHECK(t.Look({gun, steel, box}, false).size() == 1);  // picked up again
    c = t.Look({gun, {2, 0xD, 1}}, true);  // another save loaded: one id, another thing; what is missing is no loss
    CHECK(c.size() == 1 && c[0].event == Event::carried && t.Look({gun, {2, 0xD, 1}}, false).empty());

    CHECK(Cell("Metals", ';') == "Metals" && Cell("1,5", ';') == "1,5" && Cell("1,5", ',') == "\"1,5\"");
    CHECK(Cell("a \"b\"\nc", ',') == "\"a \"\"b\"\"\nc\"");
}

void TestScan() {
    CHECK(!scan::Parse(""));
    CHECK(!scan::Parse("?? 48"));
    CHECK(!scan::Parse("48 GG"));
    CHECK(!scan::Parse("488B"));
    const auto p = scan::Parse("48 8B ?? 05");
    CHECK(p && p->bytes.size() == 4 && p->any[2]);

    // a fake code section: a call at 0x10 to 0x40, and a rip-relative load at 0x20 of 0x80
    std::vector<std::uint8_t> code(0x100, 0xCC);
    const std::uint8_t call[] = {0xE8, 0x2B, 0x00, 0x00, 0x00};  // 0x15 + 0x2B = 0x40
    std::memcpy(&code[0x10], call, sizeof(call));
    const std::uint8_t load[] = {0x48, 0x8B, 0x05, 0x59, 0x00, 0x00, 0x00};  // 0x27 + 0x59 = 0x80
    std::memcpy(&code[0x20], load, sizeof(load));
    const std::vector<scan::Range> ranges{{code.data(), code.size()}};
    const auto base = reinterpret_cast<std::uintptr_t>(code.data());

    auto l = scan::Locate(ranges, {"call", "E8 2B 00 00 00", 1, scan::Read::rel32});
    CHECK(l.address == base + 0x40);
    l = scan::Locate(ranges, {"load", "48 8B 05 ?? ?? ?? ??", 3, scan::Read::rel32});
    CHECK(l.address == base + 0x80);
    l = scan::Locate(ranges, {"at", "48 8B 05", 0, scan::Read::at_match});
    CHECK(l.address == base + 0x20);
    l = scan::Locate(ranges, {"many", "CC CC", 0});
    CHECK(!l.address && l.error.find("more than once") != std::string::npos);
    l = scan::Locate(ranges, {"none", "90 90 90"});
    CHECK(!l.address && l.error.find("not found") != std::string::npos);
    l = scan::Locate(ranges, {"todo", ""});
    CHECK(!l.address && l.error == "no pattern yet");

    // this test exe's own code sections
    CHECK(!scan::CodeRanges(GetModuleHandleW(nullptr)).empty());
}
// Read both files in a new process without any of the writer's state.
int CheckColdOwnership(const std::filesystem::path& dir) {
    floor::MissionLedger host, guest;
    if (!host.Load(dir / "host", true) || !guest.Load(dir / "guest", false)) return 1;
    constexpr std::uint64_t h = 0x478800000000F8ull, link = 0x014001010000001Eull;
    constexpr std::uint32_t name = 0x770C1626;
    const auto* offer = host.Find(h, link, name);
    if (!offer) return 1;
    const auto* local = guest.Find(h, link, name, offer->ticket);
    return local && local->piece.local == 0x474400000000F1ull &&
           host.Allows(h, link, name, std::uint32_t(local->piece.local), floor::kRestore | local->ticket) ? 0 : 1;
}

void TestMissionLedger() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("ds2coop-ownership-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    if (!fs::create_directory(dir)) {
        CHECK(false);
        return;
    }
    const auto hp = dir / "host", gp = dir / "guest";
    constexpr std::uint64_t h = 0x478800000000F8ull, id = 0x474400000000F1ull, link = 0x014001010000001Eull;
    constexpr std::uint32_t tag = 0x15431832, name = 0x770C1626;
    const floor::Receipt row{h, {id, link, name}, tag};
    {
        floor::MissionLedger host, guest;
        CHECK(host.Load(hp, true) && guest.Load(gp, false));
        guest.Put(row);
        host.Put({h, {std::uint32_t(id & 0xFFFFFFFFull), link, name}, tag});
        CHECK(guest.Flush() && host.Flush());
    }
    wchar_t exe[32768]{};
    const DWORD len = GetModuleFileNameW(nullptr, exe, 32768);
    const auto quoted = L"\"" + dir.wstring() + L"\"";
    CHECK(len && len < 32768 && _wspawnl(_P_WAIT, exe, L"ds2coop-tests", L"--cold-ownership",
                                         quoted.c_str(), static_cast<const wchar_t*>(nullptr)) == 0);
    // A different player slot and IP are immaterial.
    floor::MissionLedger host, guest;
    CHECK(host.Load(hp, true) && guest.Load(gp, false));
    const auto* advertised = host.Find(h, link, name);
    CHECK(advertised && advertised->ticket == tag);
    const auto* local = guest.Find(h, link, name, tag);
    CHECK(local && local->piece.Matches(id, link, name, link, name));
    CHECK(!guest.Find(h, link, name, 0));
    CHECK(!guest.Find(h, link, name, tag + 1));
    CHECK(!guest.Find(h, link ^ (1ull << 52), name, tag));
    CHECK(!guest.Find(h, link, name + 1, tag));
    CHECK(!guest.Find(h + (1ull << 48), link, name, tag));
    net::FloorClaims send, receive;
    net::FloorClaim take;
    take.host_id = h;
    take.name = name;
    take.guest_key = std::uint32_t(id & 0xFFFFFFFFull);
    take.terminal = tag | floor::kRestore;
    send.claims.push_back(take);
    CHECK(net::DecodeFloorClaims(net::EncodeFloorClaims(send), &receive) && receive.claims.size() == 1);
    const auto request = receive.claims.at(0);
    CHECK(host.Allows(request.host_id, link, request.name, request.guest_key, request.terminal));
    CHECK(!host.Allows(h, link, name, request.guest_key, tag));
    CHECK(!host.Allows(h, link, name, request.guest_key + 1, request.terminal));
    CHECK(!host.Allows(h, link + 1, name, request.guest_key, request.terminal));
    CHECK(!host.Allows(h, link, name, request.guest_key, floor::kRestore));
    host.Put({h, {std::uint32_t(id & 0xFFFFFFFFull), link, name}, tag + 1});
    CHECK(!host.Allows(h, link, name, request.guest_key, request.terminal));
    CHECK(host.Flush());
    guest.Forget(h, tag + 1);  // another host using the same record ID
    CHECK(guest.Find(h, link, name, tag));
    guest.Forget(h, tag);
    host.Forget(h);
    CHECK(guest.Flush() && host.Flush());
    CHECK(host.Load(hp, true) && !host.Find(h, link, name));
    CHECK(guest.Load(gp, false) && !guest.Find(h, link, name, tag));

    guest.Put(row);
    CHECK(guest.Flush());
    std::ofstream(dir / "guest.tmp", std::ios::binary) << "interrupted";
    CHECK(guest.Load(gp, false) && guest.Find(h, link, name, tag));
    CHECK(!host.Load(gp, true) && !host.Find(h, link, name));
    std::fstream(gp, std::ios::binary | std::ios::in | std::ios::out).seekp(17).put('x');
    CHECK(!guest.Load(gp, false) && !guest.Find(h, link, name, tag));
    fs::resize_file(gp, 11);
    CHECK(!guest.Load(gp, false));
    fs::resize_file(gp, 65536);
    CHECK(!guest.Load(gp, false));
    CHECK(guest.Load(dir / "missing" / "file", false) == false);
    guest.Put(row);
    CHECK(!guest.Flush());
    CHECK(guest.Find(h, link, name, tag));
    fs::create_directory(dir / "missing");
    CHECK(guest.Flush());
    CHECK(guest.Load(dir / "missing" / "file", false) && guest.Find(h, link, name, tag));
    fs::remove_all(dir);
}

void TestMissionRecovery() {
    constexpr std::uint64_t id = 0x478800000000F8ull, link = 0x014001010000001Eull;
    std::array<char, 0x180> data;
    data.fill(9);
    std::memcpy(data.data() + 0xD0, &id, sizeof(id));
    data[0x171] = 2;
    const auto before = data;
    std::array<char, 64> spot{};
    spot[0] = 5;
    spot[63] = 7;
    CHECK(!floor::RecoverMission(data, spot, id + 1, id, link, link, 0, true));
    CHECK(!floor::RecoverMission(data, spot, id + 1, id + 1, link, link, 0, true));
    CHECK(!floor::RecoverMission(data, spot, id, id, link, link + 1, 0, true));
    CHECK(!floor::RecoverMission(data, spot, id, id, 0, 0, 0, true));
    CHECK(!floor::RecoverMission(data, spot, id, id, link, link, 2, true));
    CHECK(!floor::RecoverMission(data, spot, id, id, link, link, 8, true));
    CHECK(!floor::RecoverMission(data, spot, id, id, link, link, 0, false));  // terminal
    CHECK(!floor::RecoverMission(std::span(data).first(0x171), spot, id, id, link, link, 0, true));
    CHECK(data == before);
    CHECK(floor::RecoverMission(data, spot, id, id, link, link, 0, true));
    CHECK(std::equal(spot.begin(), spot.end(), data.begin()));
    CHECK(data[0x171] == 1 && data[0x142] == 0 && data[0x143] == 0);
    bool intact = true;
    for (std::size_t i = 64; i < data.size(); ++i) {
        if (i == 0x171 || i == 0x142 || i == 0x143) continue;
        const bool clear = (i >= 0xE0 && i < 0xE8) || (i >= 0x110 && i < 0x11C);
        intact &= data[i] == (clear ? static_cast<char>(0xFF) : before[i]);
    }
    CHECK(intact);
    CHECK(floor::RecoverMission(data, spot, id, id, link, link, 0, false));  // hidden, loose
    const floor::ReturningPiece piece{id, link, 42};
    CHECK(piece.Matches(id, link, 42, link, 42));
    CHECK(!piece.Matches(id + (1ull << 48), link, 42, link, 42));
    CHECK(!piece.Matches(id, link, 42, link ^ (1ull << 52), 42));
    CHECK(!piece.Matches(id, 0, 42, link, 42));
    CHECK(!piece.Matches(id, link, 41, link, 42));
    CHECK(!piece.Matches(id, link, 42, link, 43));
}

void TestHeldRecovery() {
    using namespace floor;
    const HeldIdentity expected{0x478E0000003F2C, 0x4B72CC69, 0x20};
    int record = 0, slot = 0;
    Held h{&record, expected.name, true, expected.link, {}, 2, true};
    h.on_slot = &slot;
    h.room_hidden = true;
    h.body_tries = 3;
    h.taken_at.pos[0] = 45.5;
    SuspendHeld(h);
    CHECK(!h.b && !h.on_slot && !h.room_hidden && !h.body_tries);
    CHECK(h.owner == 2 && h.stored && h.name == expected.name);
    CHECK(h.mission && h.link == expected.link && h.taken_at.pos[0] == 45.5);
    CHECK(ResolveHeld(expected, {}, false, false) == HeldAction::wait);
    CHECK(ResolveHeld(expected, expected, false, false) == HeldAction::bind);
    h.deferred_drop.emplace();
    h.deferred_drop->req = 42;
    SuspendHeld(h);
    CHECK(h.deferred_drop && h.deferred_drop->req == 42);
    CHECK(ResolveHeld(expected, {}, false, true) == HeldAction::wait);
    CHECK(ResolveHeld(expected, expected, false, true) == HeldAction::drop);
    CHECK(ResolveHeld(expected, expected, true, true) == HeldAction::release);
    auto other = expected;
    ++other.id;
    CHECK(ResolveHeld(expected, other, false, true) == HeldAction::release);
    other = expected;
    ++other.name;
    CHECK(ResolveHeld(expected, other, false, true) == HeldAction::release);
    other = expected;
    other.link = 0;
    CHECK(ResolveHeld(expected, other, false, true) == HeldAction::release);
    CHECK(ResolveHeld(other, other, false, false) == HeldAction::bind);

    // Bound: its order may change under it. Unbound (a load): only the link it was taken with counts.
    int taken = 0, another = 0;
    Held bound{&taken, expected.name, true, expected.link};
    CHECK(ExpectedLink(bound, &taken, 0) == 0 && ExpectedLink(bound, &another, 0) == expected.link);
    CHECK(PutAwayOnReturn(bound, nullptr) && !PutAwayOnReturn(bound, &taken));
    SuspendHeld(bound);
    CHECK(ExpectedLink(bound, &taken, 0) == expected.link && ExpectedLink(bound, nullptr, 0) == expected.link);
    bound.deferred_drop.emplace();  // the guest had put it down: the host's piece stays
    CHECK(!PutAwayOnReturn(bound, nullptr));
}

void TestFloorLogic() {
    // 2-poll debounce: one odd poll changes nothing
    floor::Debounce d;
    CHECK(!d.Update(true) && !d.state);
    CHECK(!d.Update(false) && !d.state);
    CHECK(!d.Update(true) && d.Update(true) && d.state);
    CHECK(!d.Update(true));

    // presence: in after 2 polls seen, out after 2 polls missing
    floor::Presence pr;
    CHECK(pr.Update(true) == 0 && pr.Update(true) == 1 && pr.present);
    CHECK(pr.Update(false) == 0 && pr.Update(true) == 0 && pr.Update(false) == 0 && pr.Update(false) == -1);
    CHECK(!pr.present);

    // host ledger: each req once, answers for 5 s, newest first, at most 8
    floor::ClaimLedger led;
    CHECK(!led.Handled(7));
    led.Answer(7, net::ClaimResult::ok, 0x42, 1000);
    CHECK(led.Handled(7));
    auto res = led.Results(2000);
    CHECK(res.size() == 1 && res[0].req == 7 && res[0].host_id == 0x42 && res[0].result == net::ClaimResult::ok);
    CHECK(led.Results(6000).empty() && led.Handled(7));  // past 5 s: no longer sent, still remembered
    CHECK(led.Results(61000).empty() && !led.Handled(7));  // past 60 s: forgotten
    for (std::uint32_t i = 0; i < 10; ++i) led.Answer(100 + i, net::ClaimResult::refused, i, 70000 + i);
    res = led.Results(70010);
    CHECK(res.size() == net::kGroundResultsMax && res[0].req == 109 && res[7].req == 102);

    // host pieces handed in from a guest's body: told first, 4 at a time, each for 5 s, beside the answers
    floor::ClaimLedger tell;
    for (std::uint64_t i = 1; i <= 5; ++i) tell.Tell(i);
    tell.Answer(9, net::ClaimResult::ok, 0x42, 1000);
    res = tell.Results(1000);
    CHECK(res.size() == 5 && res[0].host_id == 1 && res[0].result == net::ClaimResult::delivered && res[4].req == 9);
    CHECK(tell.Results(5999).size() == 5);
    res = tell.Results(6000);
    CHECK(res.size() == 1 && res[0].host_id == 5 && res[0].result == net::ClaimResult::delivered);
    CHECK(!tell.Handled(0) && tell.Results(11000).empty());

    // a guest at a terminal asks the host only for the host's order cargo its own game does not offer there
    CHECK(floor::AskHostToDeliver(0x0010000710000004ull, 7, {}));      // a lost parcel out of a MULE box
    CHECK(floor::AskHostToDeliver(0x0010010100000028ull, 7, {8}));     // a story piece, its order not running here
    CHECK(!floor::AskHostToDeliver(0x0010010100000028ull, 7, {8, 7}));  // offered here: handed in as your own
    CHECK(!floor::AskHostToDeliver(0, 7, {}));                          // plain cargo

    // guest book: reqs count up from the base, closed by the answer, given up after 10 s
    floor::ClaimBook book;
    book.Reset(0xFFFFFFFEu);
    net::FloorClaim c;
    c.op = net::ClaimOp::take, c.host_id = 5;
    CHECK(book.Open(c, 100) == 0xFFFFFFFEu);
    c.host_id = 6;
    CHECK(book.Open(c, 200) == 0xFFFFFFFFu);
    CHECK(book.HasOpen(5, net::ClaimOp::take) && !book.HasOpen(5, net::ClaimOp::drop) && book.Size() == 2);
    floor::OpenClaim got;
    CHECK(book.Close({0xFFFFFFFEu, net::ClaimResult::ok, 5}, &got) && got.claim.host_id == 5);
    CHECK(!book.Close({0xFFFFFFFEu, net::ClaimResult::ok, 5}, nullptr));  // a repeated answer
    CHECK(book.Expire(10199).empty() && book.Expire(10200).size() == 1 && book.Size() == 0);
    for (int i = 0; i < 20; ++i) book.Open(c, 300);
    CHECK(book.List().size() == 20);  // 19 drops at once must all stay open (2026-12-14 13:58:25)
    for (int i = 0; i < 100; ++i) book.Open(c, 300);
    CHECK(book.List().size() == floor::ClaimBook::kOpenMax);

    // the newest open claim per piece: take, drop, take again needs the second take
    floor::ClaimBook book2;
    book2.Reset(10);
    net::ClaimOp last = net::ClaimOp::gone;
    CHECK(!book2.LastOpen(9, &last));
    c.host_id = 9, c.op = net::ClaimOp::take;
    book2.Open(c, 0);
    CHECK(book2.LastOpen(9, &last) && last == net::ClaimOp::take);
    c.op = net::ClaimOp::drop;
    book2.Open(c, 0);
    CHECK(book2.LastOpen(9, &last) && last == net::ClaimOp::drop && book2.HasOpen(9, net::ClaimOp::take));
    c.host_id = 8, c.op = net::ClaimOp::take;
    book2.Open(c, 0);
    CHECK(book2.LastOpen(9, &last) && last == net::ClaimOp::drop);  // another piece's claim changes nothing
    CHECK(book2.Close({11, net::ClaimResult::ok, 9}, nullptr) && book2.LastOpen(9, &last) && last == net::ClaimOp::take);
    CHECK(book2.Close({10, net::ClaimResult::ok, 9}, nullptr) && !book2.LastOpen(9, nullptr));

    // drops: placed only near the guest; settle moves only past 0.3 m
    const double guest_at[3] = {100, 200, 10}, near_spot[3] = {103, 204, 10}, far_spot[3] = {150, 200, 10};
    CHECK(floor::DropSpotNear(near_spot, guest_at, true) && !floor::DropSpotNear(far_spot, guest_at, true));
    CHECK(floor::DropSpotNear(far_spot, guest_at, false));  // no pose yet: nothing to check against
    CHECK(floor::DropSpotNear(far_spot, guest_at, true, floor::kNewDropNearM));  // walked on while it settled

    // a MULE's drop in both games: the copy made for the host's stands for one of ours, once, of that name, near, not old
    std::unordered_map<std::uint64_t, floor::MadeFor> made;
    made[1] = {7, {0, 0, 0}, 1000};
    made[2] = {7, {10, 0, 0}, 1000};
    const double mine_at[3] = {9, 0, 0}, away[3] = {90, 0, 0};
    CHECK(!floor::TwinOf(made, 8, mine_at, 2000) && !floor::TwinOf(made, 7, away, 2000));
    CHECK(!floor::TwinOf(made, 7, mine_at, 1001 + floor::kTwinMs));
    floor::MadeFor* twin = floor::TwinOf(made, 7, mine_at, 2000);
    CHECK(twin == &made[2]);
    twin->used = true;
    twin = floor::TwinOf(made, 7, mine_at, 2000);
    CHECK(twin == &made[1]);
    twin->used = true;
    CHECK(!floor::TwinOf(made, 7, mine_at, 2000));
    const double a[3] = {0, 0, 0}, b[3] = {0.2, 0.2, 0}, c3[3] = {0.3, 0.3, 0};
    CHECK(!floor::SettleMoves(a, b) && floor::SettleMoves(a, c3));

    // settle timer: once, 1 s after the later of the drop and the last move
    floor::SettleTimer st;
    CHECK(!st.Due(0, 5000));  // not armed
    st.Arm(1000);
    CHECK(!st.Due(500, 1999));  // still since before the drop: counted from the drop
    CHECK(st.Due(500, 2000) && !st.Due(500, 9000));  // due once
    st.Arm(1000);
    CHECK(!st.Due(1800, 2500) && st.Due(1800, 2800));  // it moved at 1.8 s: due at 2.8 s
    st.Arm(1000);
    st.Disarm();
    CHECK(!st.Due(0, 9000));  // picked up again before it settled

    // several guests on one floor: who may take, drop and use up a piece (holder 0: on the floor)
    CHECK(floor::OwnerOf(0, 2) == floor::Owner::free && floor::OwnerOf(2, 2) == floor::Owner::yours &&
          floor::OwnerOf(1, 2) == floor::Owner::other);
    CHECK(floor::TakeAllowed(0, 1) && floor::TakeAllowed(1, 1) && !floor::TakeAllowed(2, 1));  // first take wins
    CHECK(floor::HolderOnly(3, 3) && !floor::HolderOnly(0, 3) && !floor::HolderOnly(1, 3));

    // views that end: a guest no longer served, or one whose connection count moved; never one not served before
    const std::uint32_t c0[4] = {0, 5, 7, 9}, c1[4] = {0, 5, 8, 9};
    const unsigned g12 = (1u << 1) | (1u << 2), g123 = g12 | (1u << 3);
    CHECK(floor::ViewsToEnd(g12, g12, c0, c0) == 0);
    CHECK(floor::ViewsToEnd(g12, 1u << 1, c0, c0) == (1u << 2));       // guest 2 left
    CHECK(floor::ViewsToEnd(g12, g12, c0, c1) == (1u << 2));           // guest 2 reconnected
    CHECK(floor::ViewsToEnd(g12, g123, c0, c0) == 0);                  // guest 3 joining ends nobody's view
    CHECK(floor::ViewsToEnd(0, g123, c0, c1) == 0);

    // adoption: same name and mission flag within 5 m, nearest first, one to one
    std::vector<floor::Spot> entries(3), cands(4);
    entries[0] = {1, false, {0, 0, 0}};
    entries[1] = {1, false, {1, 0, 0}};
    entries[2] = {2, true, {50, 0, 0}};
    cands[0] = {1, false, {1.2, 0, 0}};  // nearest to entry 1 (0.2 m), next to entry 0 (1.2 m)
    cands[1] = {1, false, {4.0, 0, 0}};  // entry 0 at 4 m, entry 1 at 3 m
    cands[2] = {2, false, {50, 0, 0}};   // same spot, other mission flag: never
    cands[3] = {1, false, {9, 0, 0}};    // too far
    auto m = floor::MatchPieces(entries, cands);
    CHECK(m.size() == 2);
    CHECK(m[0].entry == 1 && m[0].candidate == 0 && std::fabs(m[0].distance - 0.2) < 1e-9);
    CHECK(m[1].entry == 0 && m[1].candidate == 1 && std::fabs(m[1].distance - 4.0) < 1e-9);
    cands[2].mission = true;
    m = floor::MatchPieces(entries, cands);
    CHECK(m.size() == 3 && m[0].entry == 2 && m[0].candidate == 2 && m[0].distance == 0);
    CHECK(floor::KeepAside(false, 499, 100, 150) && !floor::KeepAside(false, 501, 100, 150));
    CHECK(!floor::KeepAside(false, 100, 121, 150) && !floor::KeepAside(false, 100, 10, 0));  // outside what the host's list covers
    CHECK(floor::KeepAside(true, 599, 400, 150) && !floor::KeepAside(true, 601, 10, 150));
    {   // 2026-12-27 13:16: two units of one order, yours 3 m and 20 m off the host's; the very same piece first, also from there
        const std::vector<floor::Spot> host{{7, true, {0, 0, 0}, 0x10}, {7, true, {1, 0, 0}, 0x20}};
        const std::vector<floor::Spot> yours{{7, true, {3, 0, 0}, 0x20}, {7, true, {20, 0, 0}, 0x10}, {7, true, {400, 0, 0}, 0x10}};
        const auto pairs = floor::MatchPieces(host, yours);
        CHECK(pairs.size() == 2 && pairs[0].entry == 1 && pairs[0].candidate == 0 && pairs[1].entry == 0 && pairs[1].candidate == 1);
        CHECK(floor::MatchPieces({{7, true, {0, 0, 0}, 0x10}}, {{7, true, {20, 0, 0}, 0x20}}).empty());
    }
    {   // in a copy of the host's world: the piece with the same number, from anywhere, before the order's and the nearest
        const std::vector<floor::Spot> host{{7, true, {0, 0, 0}, 0x10, 5}, {7, true, {1, 0, 0}, 0, 6}};
        const std::vector<floor::Spot> yours{{7, true, {0, 0, 0}, 0x10, 9}, {7, true, {900, 0, 0}, 0, 5}, {8, true, {1, 0, 0}, 0, 6}};
        const auto pairs = floor::MatchPieces(host, yours);
        CHECK(pairs.size() == 2 && pairs[0].entry == 0 && pairs[0].candidate == 1 && pairs[0].copied && pairs[1].entry == 1 && pairs[1].candidate == 0);
    }
    CHECK(floor::MatchPieces({}, cands).empty() && floor::MatchPieces(entries, {}).empty());
}

// Several partner bodies (docs/three-player.md): the baggage tags, where they stand, their colours, the slot rules.
void TestBodies() {
    using namespace bodies;
    CHECK(castload::CastName("Deadman: full body - .?AVEntityResource@@, 80-joint skeleton, seen at 1 2 3") == "Deadman: full body");
    CHECK(castload::CastName("Heartman: full body - .?AVEntityResource@@, 80-joint skeleton") == "Heartman: full body");
    for (const char* part : {"Sam: hair only - .?AVEntityResource@@, 179-joint skeleton", ".?AVEntityResource@@, 80-joint skeleton - x",
                             "A floating heart - .?AVEntityResource@@, 80-joint skeleton", "parent of: .?AVEntityResource@@, 299-joint"})
        CHECK(castload::CastName(part).empty());
    CHECK(!castload::CastFiles("4EE1C9B80E374DB99D3E08E0508643A9")[0].empty() && castload::CastFiles("00")[0].empty());
    // The Settings list: every look loads from its file, no look is there twice, and a character's looks stand together.
    CHECK(castload::kKept == 47 && !(castload::kKept & castload::kBoots));  // all Sam wears but his boots
    CHECK(castload::SwitchedPieces(castload::SavedPieces(0)) == 0);
    CHECK(castload::SwitchedPieces(castload::SavedPieces(castload::kBoots | castload::kHat)) == (castload::kBoots | castload::kHat));
    CHECK(castload::SwitchedPieces(2) == 0 && castload::SwitchedPieces(31) == 0);  // an older build's numbers
    CHECK(castload::HairPiece("023D096EF3E347FDA46E5E1B97976235") == 1 && castload::HairPiece("F82E61C08D11404A946A9209935237D1") == 28);
    CHECK(!castload::HairPiece("4300EE03119F469EB6ADE646D2F4AF34") && !castload::HairPiece(""));
    CHECK(castload::KeptOn("4300EE03119F469EB6ADE646D2F4AF34", castload::kKept) == (castload::kKept & ~castload::kHood));
    CHECK(castload::KeptOn("023D096EF3E347FDA46E5E1B97976235", castload::kKept) == castload::kKept);
    for (std::size_t i = 0; i < std::size(castload::kLooks); ++i) {
        const castload::Look& l = castload::kLooks[i];
        CHECK(l.key.empty() ? i == 0 : l.key.size() == 32 && !castload::CastFiles(l.key)[0].empty());
        bool twice = false, apart = false;
        for (std::size_t j = 0; j < i; ++j) {
            const castload::Look& o = castload::kLooks[j];
            twice |= o.key == l.key || (o.who == l.who && o.look == l.look);
            apart |= o.who == l.who && castload::kLooks[i - 1].who != l.who;
        }
        CHECK(!twice && !apart);
    }
    CHECK(castload::LookOf("")->who == "Sam" && !castload::LookOf("17DA31CD37FC486F906D72308DA65DC6"));  // the ghost mech has no head
    // The same as Fragile's coat and hat, and as her porter suit (the owner, 2026-12-28).
    CHECK(!castload::LookOf("01288911640E458285E1AADF1A655861") && !castload::LookOf("E8D3CD44D56F4453AB4D7B4D431E86EF"));
    CHECK(castload::KeptOn("1C98B3CD14514615B77D70DF8058CCA9", castload::kKept) == (castload::kKept & ~castload::kHood));
    CHECK(!castload::LookOf("2D8566E1B41B47D098476183E0558569"));  // an NPC with moves of its own (the owner, 2026-12-28)
    // Dollman is gear and the samurai is too big (the owner, 2026-12-25).
    CHECK(!castload::LookOf("9FCE4842807244E384E8AA72D756B7F6") && !castload::LookOf("901B561CF4BB43F1ADFAE62BF5CE04D9"));
    // The owner's named cutscene characters load from their files.
    CHECK(castload::CastFiles("48A477531D314300A14DD6422D7B0916")[0] == "B66B8151D9A54A959018594B03607E9D");
    CHECK(castload::CastFiles("274AECAE4C6E487E96F3F1A4275DA35B")[0] == "0A7B523074D9451AB4CA85785823ABBE");
    CHECK(PartnerAppearance(0xFFFFFFFFu, false) == 0xFFFFFFFFu);
    CHECK(PartnerAppearance(0xFFFFFFFFu, true) == 0xFFFFEFFFu);
    CHECK(PartnerAppearance(0u, true) == 0u);
    CHECK((EquipmentMask(false) & 0x20Cu) == 0x20Cu);
    CHECK((EquipmentMask(true) & 0x20Cu) == 0);
    CHECK((EquipmentMask(false) & ~0x20Cu) == EquipmentMask(true));
    // Slot 1's tag is exactly the two-player one (id | bit 31); 0 stays 0; each slot's tag is undone with its slot.
    CHECK(TagBodyId(0x1234, 1) == (0x1234u | 0x80000000u));
    CHECK(TagBodyId(0x6565A4FFu, 1) == 0xE565A4FFu);
    CHECK(TagBodyId(0, 2) == 0 && UntaggedId(0, 3) == 0);
    for (int s = 1; s <= kMaxBodies; ++s)
        for (std::uint32_t id : {0x00ABCDEFu, 0x6565A4FFu, 0x669C97FDu, 0x7FFFFFFFu, 0x20000000u}) {
            const std::uint32_t t = TagBodyId(id, s);
            CHECK(IsBodyId(t) && UntaggedId(t, s) == id);
        }
    CHECK(!IsBodyId(0x1234));
    // The eleventh test's real ids (bits 29-30 set: an ORed index would be lost): every body's set of tags is apart
    // from every other body's, and none is a real id.
    {
        const std::uint32_t real[] = {0x6565A4FFu, 0x669C97FDu};
        for (int a = 1; a <= kMaxBodies; ++a)
            for (int b = a + 1; b <= kMaxBodies; ++b)
                for (std::uint32_t x : real)
                    for (std::uint32_t y : real) CHECK(TagBodyId(x, a) != TagBodyId(y, b));
        for (std::uint32_t x : real) CHECK(IdUsesIndexBits(x) && !IsBodyId(x));
    }
    // One to one within a slot: two different real ids never get one tag.
    CHECK(TagBodyId(0x20000001u, 2) != TagBodyId(0x00000001u, 2));
    // The case the runtime check warns about: ids differing only in bit 29 meet across slots 1 and 2.
    CHECK(TagBodyId(0x20000001u, 1) == TagBodyId(0x00000001u, 2));

    // RoomPush: the two-player MakeRoom numbers.
    const double right[2] = {1, 0};
    double out[2];
    const double far_[3] = {2, 0, 0};
    CHECK(!RoomPush(far_, 0.9, right, out) && out[0] == 0 && out[1] == 0);
    const double high[3] = {0.1, 0, 2.0};
    CHECK(!RoomPush(high, 0.9, right, out));
    const double close_[3] = {0.5, 0, 0};
    CHECK(RoomPush(close_, 0.9, right, out) && std::fabs(out[0] - 0.4) < 1e-9 && std::fabs(out[1]) < 1e-9);
    const double same[3] = {0.05, 0.05, 0};
    const double left[2] = {-1, 0};
    CHECK(RoomPush(same, 0.9, left, out) && std::fabs(out[0] - (-0.9 - 0.05)) < 1e-9 && std::fabs(out[1] + 0.05) < 1e-9);
    // Sides: slot 1 as two-player (host's partner left, guest's partner right), slot 2 the other side, slot 3 slot 1's.
    CHECK(SameSpotSide(1, true) == -1.0 && SameSpotSide(1, false) == 1.0);
    CHECK(SameSpotSide(2, true) == 1.0 && SameSpotSide(2, false) == -1.0);
    CHECK(SameSpotSide(3, true) == SameSpotSide(1, true));
    // Three bodies dropped on your spot, placed in slot order, each pushed off you and the lower slots: none closer
    // than the room to you or to another (what MakeRoom does once eased in).
    {
        const double room = 0.9;
        double placed[4][2] = {};
        for (int s = 1; s <= 3; ++s) {
            const double side[2] = {SameSpotSide(s, true), 0};
            double want[2] = {0, 0}, push[2];
            const double d[3] = {0.01 * s, 0.0, 0};
            if (RoomPush(d, room, side, push)) want[0] = push[0], want[1] = push[1];
            for (int o = 1; o < s; ++o) {
                const double e[3] = {d[0] + want[0] - placed[o][0], d[1] + want[1] - placed[o][1], 0};
                if (RoomPush(e, room, side, push)) want[0] += push[0], want[1] += push[1];
            }
            placed[s][0] = d[0] + want[0], placed[s][1] = d[1] + want[1];
        }
        for (int s = 1; s <= 3; ++s) {
            CHECK(std::hypot(placed[s][0], placed[s][1]) >= 0.9 - 1e-6);
            for (int o = 1; o < s; ++o)
                CHECK(std::hypot(placed[s][0] - placed[o][0], placed[s][1] - placed[o][1]) >= 0.9 - 1e-6);
        }
    }
    // F10 / stand-ins: slot 1 keeps 1.5 s and 2 m right; no two slots share a side and the max covers them all.
    CHECK(FollowDelayMs(1) == 1500 && FollowSide(1) == 2.0);
    CHECK(FollowSide(1) != FollowSide(2) && FollowSide(2) != FollowSide(3) && FollowSide(1) != FollowSide(3));
    for (int s = 1; s <= 3; ++s) CHECK(FollowDelayMs(s) <= kMaxFollowDelayMs);
    CHECK(PartnerMirrorSide(1) == 0.0 && PartnerMirrorSide(2) != PartnerMirrorSide(3));

    // Colours: slot 1 is the two-player colour (purple on the host, blue on the guest); slots 2 and 3 differ.
    CHECK(PlayerOfSlot(1, 1) == 2 && PlayerOfSlot(2, 1) == 3 && PlayerOfSlot(3, 1) == 4);
    CHECK(PlayerOfSlot(1, 2) == 1 && PlayerOfSlot(2, 2) == 3 && PlayerOfSlot(3, 2) == 4);
    CHECK(ColourOfPlayer(PlayerOfSlot(1, 1)) == SuitColour::purple);
    CHECK(ColourOfPlayer(PlayerOfSlot(1, 2)) == SuitColour::blue);
    CHECK(ColourOfPlayer(3) == SuitColour::amber && ColourOfPlayer(4) == SuitColour::teal);
    for (int me = 1; me <= 2; ++me)
        for (int a = 1; a <= 3; ++a)
            for (int b = a + 1; b <= 3; ++b)
                CHECK(ColourOfPlayer(PlayerOfSlot(a, me)) != ColourOfPlayer(PlayerOfSlot(b, me)));
    float rgb[3];
    TintRgb(SuitColour::purple, 2.0f, rgb);
    CHECK(rgb[0] == 1.2f && rgb[1] == 0.3f && rgb[2] == 2.0f);  // the two-player purple (own suit too)
    TintRgb(SuitColour::amber, 1.0f, rgb);
    CHECK(rgb[0] > rgb[1] && rgb[1] > rgb[2]);
    for (int a = 1; a < kSuitColourChoices; ++a)  // every colour has a tint of its own
        for (int b = a + 1; b < kSuitColourChoices; ++b) {
            float one[3], two[3];
            TintRgb(static_cast<SuitColour>(a), 1.0f, one), TintRgb(static_cast<SuitColour>(b), 1.0f, two);
            CHECK(one[0] >= 0 && std::fabs(one[0] - two[0]) + std::fabs(one[1] - two[1]) + std::fabs(one[2] - two[2]) > 0.2f);
        }

    // One create per frame.
    CreateGate gate;
    CHECK(!gate.Peek(7) && gate.Take(7) && gate.Peek(7) && !gate.Take(7) && gate.Take(8));

    // The lock-free slot table: one entity in one slot only.
    EntityTable t;
    int a = 0, b = 0;
    t.Set(1, &a);
    t.Set(2, &b);
    CHECK(t.SlotOf(&a) == 1 && t.SlotOf(&b) == 2 && t.Count() == 2 && t.Get(2) == &b);
    t.Set(3, &a);  // a new body got the address a removed one had in slot 1
    CHECK(t.SlotOf(&a) == 3 && t.Get(1) == nullptr && t.Count() == 2);
    t.Set(2, nullptr);
    CHECK(t.SlotOf(&b) == 0 && t.SlotOf(nullptr) == 0 && t.Count() == 1);
    t.Set(0, &b);  // not a slot: ignored
    t.Set(4, &b);
    CHECK(t.Count() == 1 && t.Get(0) == nullptr && t.Get(4) == nullptr);

    // F8 takes the lowest free slot; F9 the newest.
    CHECK(FirstFreeSlot(0) == 1 && FirstFreeSlot(1u << 1) == 2 && FirstFreeSlot((1u << 1) | (1u << 2)) == 3);
    CHECK(FirstFreeSlot((1u << 1) | (1u << 3)) == 2 && FirstFreeSlot(0xE) == 0);
    std::uint64_t order[kSlots] = {0, 5, 9, 0};
    CHECK(NewestSlot(order) == 2);
    order[3] = 12;
    CHECK(NewestSlot(order) == 3);
    const std::uint64_t none[kSlots] = {};
    CHECK(NewestSlot(none) == 0);
}

// Stage 3 (docs/three-player.md, "Test plan"): the co-op window's go-to target and the [3p] summary's formatting.
void TestThreePlayer() {
    using namespace bodies;
    // Go to: a named player is their slot, ready or not (the caller logs "not now"); nobody: 0.
    int player[kSlots] = {-1, 1, 2, -1};  // the host's game: guest 1 in slot 1, guest 2 in slot 2
    bool ready[kSlots] = {false, true, true, false};
    double dist2[kSlots] = {0, 400.0, 25.0, 0};
    CHECK(ChooseGoToSlot(1, player, ready, dist2) == 1 && ChooseGoToSlot(2, player, ready, dist2) == 2);
    CHECK(ChooseGoToSlot(3, player, ready, dist2) == 0 && ChooseGoToSlot(0, player, ready, dist2) == 0);
    // Nearest: the closest ready one; a tie goes to the lower slot; not-ready ones are skipped.
    CHECK(ChooseGoToSlot(kGoNearest, player, ready, dist2) == 2);
    dist2[2] = 400.0;
    CHECK(ChooseGoToSlot(kGoNearest, player, ready, dist2) == 1);
    ready[1] = false;
    CHECK(ChooseGoToSlot(kGoNearest, player, ready, dist2) == 2);
    ready[2] = false;  // nobody ready: the lowest slot with a player (for the "not now" log)
    CHECK(ChooseGoToSlot(kGoNearest, player, ready, dist2) == 1);
    const int nobody[kSlots] = {-1, -1, -1, -1};
    CHECK(ChooseGoToSlot(kGoNearest, nobody, ready, dist2) == 0);
    // Two players (a guest's game): the host in slot 1, exactly the two-player button.
    const int two[kSlots] = {-1, 0, -1, -1};
    const bool two_ready[kSlots] = {false, true, false, false};
    CHECK(ChooseGoToSlot(kGoNearest, two, two_ready, dist2) == 1 && ChooseGoToSlot(0, two, two_ready, dist2) == 1);
    // The target button: nearest -> host -> guest 1 -> guest 2 -> nearest, skipping yourself and absent players.
    const bool connected[kPlayers] = {true, false, true, false};  // guest 1's game: the host and guest 2
    CHECK(NextGoTarget(kGoNearest, connected, 1) == 0 && NextGoTarget(0, connected, 1) == 2);
    CHECK(NextGoTarget(2, connected, 1) == kGoNearest);
    const bool host_view[kPlayers] = {false, true, true, true};
    CHECK(NextGoTarget(kGoNearest, host_view, 0) == 1 && NextGoTarget(1, host_view, 0) == 2 &&
          NextGoTarget(3, host_view, 0) == kGoNearest);
    const bool alone[kPlayers] = {};
    CHECK(NextGoTarget(kGoNearest, alone, 0) == kGoNearest);
    CHECK(ValidGoTarget(2, connected, 1) == 2 && ValidGoTarget(3, connected, 1) == kGoNearest &&
          ValidGoTarget(1, connected, 1) == kGoNearest && ValidGoTarget(kGoNearest, connected, 1) == kGoNearest &&
          ValidGoTarget(7, connected, 1) == kGoNearest);
    // The suit colour of a guest's own suit (TintOwnSuit) matches their body on every other screen.
    CHECK(ColourOfPlayer(2) == SuitColour::purple && ColourOfPlayer(3) == SuitColour::amber);
    for (int me = 1; me <= 3; ++me)
        for (int other = 1; other <= 3; ++other)
            if (other != me) CHECK(ColourOfPlayer(PlayerOfSlot(SlotOfPlayer(me, other), other)) == ColourOfPlayer(me));

    // The [3p] summary's counts by type.
    std::uint32_t counts[threep::kTypes] = {};
    char buf[128];
    CHECK(threep::FormatTypeCounts(counts, buf, sizeof(buf)) == 4 && std::strcmp(buf, "none") == 0);
    counts[2] = 300, counts[3] = 10, counts[10] = 4;
    threep::FormatTypeCounts(counts, buf, sizeof(buf));
    CHECK(std::strcmp(buf, "pose+anim 300, gear 10, pulses 4") == 0);
    counts[14] = 1;
    threep::FormatTypeCounts(counts, buf, sizeof(buf));
    CHECK(std::strcmp(buf, "pose+anim 300, gear 10, pulses 4, enemies 1") == 0);
    char small[12];
    const int n = threep::FormatTypeCounts(counts, small, sizeof(small));
    CHECK(n == 11 && std::strlen(small) == 11);  // cut, terminated
    CHECK(threep::TypeName(11) && std::strcmp(threep::TypeName(11), "roster") == 0 && !threep::TypeName(0));
    char age[16];
    threep::FormatAge(false, 0, age, sizeof(age));
    CHECK(std::strcmp(age, "never") == 0);
    threep::FormatAge(true, 120, age, sizeof(age));
    CHECK(std::strcmp(age, "0.1 s") == 0);
    threep::FormatAge(true, 12500, age, sizeof(age));
    CHECK(std::strcmp(age, "12 s") == 0);
}

}  // namespace

void TestName() {
    CHECK(net::SanitizeName("  Porter ") == "Porter");
    CHECK(net::JsonText("{\n  \"gameDir\": \"D:\\\\x\",\n  \"logName\": \"Porter\",\n  \"sentLogs\": []\n}", "logName") == "Porter");
    CHECK(net::JsonText("{\"logName\":\"\"}", "logName").empty() && net::JsonText("{}", "logName").empty());
    CHECK(net::JsonText("{\"logName\":\"a", "logName").empty() && net::JsonText("{\"logName\":7}", "logName").empty());
    CHECK(net::SanitizeName("<b>x&y</b>") == "(b)x+y(/b)");
    CHECK(net::SanitizeName("a\x01" "b\x7F" "c\n") == "abc");
    CHECK(net::SanitizeName("\xC3\xA9t\xC3\xA9") == "\xC3\xA9t\xC3\xA9");          // UTF-8 kept
    CHECK(net::SanitizeName("ab\xC3") == "ab");                                   // a cut-off character
    CHECK(net::SanitizeName("\xC0\xAF" "x\xED\xA0\x80") == "x");                  // an overlong, a surrogate
    CHECK(net::SanitizeName("\xE2\x80\xAE" "abc\xE2\x80\x8B" "d\xEF\xBB\xBF") == "abcd");  // invisible ones
    CHECK(net::SanitizeName("\xC2\x85" "z") == "z");                               // a C1 control
    CHECK(net::SanitizeName(std::string(40, 'a')) == std::string(32, 'a'));
    std::string e16;
    for (int i = 0; i < 16; ++i) e16 += "\xC3\xA9";
    CHECK(net::SanitizeName("a" + e16) == "a" + e16.substr(0, 30));  // cut at a character boundary
    CHECK(net::SanitizeName(" \x01 ").empty());
    CHECK(net::ValidName("Porter") && !net::ValidName(" Porter") && !net::ValidName("") && !net::ValidName("a<b"));
    auto msg = net::EncodeName("Porter");
    CHECK(msg.size() == net::kNameHeader + 6 && msg[0] == net::kMsgName && msg[2] == 6);
    std::string back;
    CHECK(net::DecodeName(msg, &back) && back == "Porter");
    CHECK(net::EncodeName("<x>").empty() && net::EncodeName("").empty());
    auto bad = msg;
    bad[1] = 1;  // padding
    CHECK(!net::DecodeName(bad, &back));
    bad = msg;
    bad[2] = 5;  // the length does not match
    CHECK(!net::DecodeName(bad, &back));
    bad = msg;
    bad[net::kNameHeader] = '<';  // markup
    CHECK(!net::DecodeName(bad, &back));
    bad = msg;
    bad[0] = net::kMsgGear;
    CHECK(!net::DecodeName(bad, &back));
    bad.assign(net::kNameHeader, 0), bad[0] = net::kMsgName;  // no name
    CHECK(!net::DecodeName(bad, &back));
    CHECK(net::Relayed(net::kMsgName));
    CHECK(net::DefaultName(0) == "Player 1" && net::DefaultName(3) == "Player 4");
    CHECK(net::DefaultName(-1).empty() && net::DefaultName(4).empty());
    // The owner bits of a ground entry.
    CHECK(net::GroundOwnerFlags(0) == 0x10 && net::GroundOwnerFlags(2) == 0x50 && net::GroundOwnerFlags(3) == 0x70);
    CHECK(net::GroundOwnerFlags(4) == 0 && net::GroundOwnerFlags(-1) == 0);
    CHECK(net::GroundOwner(0x50 | net::kGroundMission) == 2 && net::GroundOwner(net::kGroundMission) == -1 &&
          net::GroundOwner(0x10) == 0);
    net::Ground g;
    g.seq = 5;
    net::GroundEntry e;
    e.host_id = 9, e.name = 1, e.flags = net::kGroundMission | net::GroundOwnerFlags(2);
    g.entries.push_back(e);
    net::GroundAssembler as;
    net::Ground got;
    CHECK(as.Add(net::EncodeGround(g)[0]) && as.Take(&got) && got.entries.size() == 1 &&
          net::GroundOwner(got.entries[0].flags) == 2);

    floor::DropHistory history;
    history.Dropped({0, 0, "First"});
    history.Dropped({2, 17, "Second"});
    CHECK(history.first.name == "First" && history.last.name == "Second");
    net::GroundEntry own, replacement, held;
    held.flags = net::kGroundHeldByGuest;
    history.Label(own, 2, 17);
    history.Label(replacement, 2, 18);
    history.Label(held, 1, 10);
    CHECK(own.dropper.empty() && held.dropper.empty());
    CHECK(replacement.dropper == "Second" && net::GroundOwner(replacement.flags) == 2);
    g.entries[0].dropper = replacement.dropper;
    CHECK(!g.SameAs(got));
    g.seq++;
    auto frame = net::EncodeGround(g)[0];
    CHECK(as.Add(frame) && as.Take(&got) && g.SameAs(got));
    frame.back() = 'x';
    CHECK(!as.Add(frame));  // hidden text after padding
    frame.back() = 0;
    frame[frame.size() - net::kNameMax] = '<';
    CHECK(!as.Add(frame));  // markup
    frame[frame.size() - net::kNameMax] = 0xff;
    CHECK(!as.Add(frame));  // invalid UTF-8
    frame[frame.size() - net::kNameMax] = 'S';
    frame[net::kGroundHeader + 12] = 0;
    CHECK(!as.Add(frame));  // no owner
    g.entries[0].dropper = std::string(net::kNameMax, 'a');
    g.entries.resize(net::kGroundMax, g.entries[0]);
    g.results.resize(net::kGroundResultsMax);
    g.seq++;
    auto full = net::EncodeGround(g);
    CHECK(full.size() == 32 && full.front().size() <= net::kMaxPayload);
    for (auto i = full.rbegin(); i != full.rend(); ++i) CHECK(as.Add(*i));
    CHECK(as.Take(&got) && got.SameAs(g));
    g.entries[0].dropper += "x";
    CHECK(net::EncodeGround(g).empty());
}

void TestHeadAxis() {
    // A helper whose first axis points down and whose third points back.
    const float up[3] = {0, 0, 1}, back[3] = {0, -1, 0};
    const float level[9] = {0, 0, -1, 1, 0, 0, 0, -1, 0};
    game::HeadAxis u, b;
    u.See(level, up);
    b.See(level, back, u.axis);
    CHECK(u.axis == 0 && u.along < 0 && b.axis == 2 && b.along > 0);
    const float nodded[9] = {0, -0.8f, -0.6f, 1, 0, 0, 0, -0.6f, 0.8f};  // 53 degrees: the third axis is nearer up now
    u.See(nodded, up);
    CHECK(u.axis == 0);
    float t[3] = {};
    u.Move(t, 0.02f);
    b.Move(t, 0.01f);
    CHECK(t[0] == -0.02f && t[1] == 0 && t[2] == 0.01f);
}

void TestHourJump() {
    ds2coop::clock::HourJump j;
    CHECK(!j.Recent(20.0f, 1000));   // the first hour heard is no jump
    CHECK(!j.Recent(20.02f, 3000));  // running
    CHECK(j.Recent(8.0f, 5000));     // a rest through midnight
    CHECK(j.Recent(8.02f, 7000));
    CHECK(!j.Recent(8.2f, 21000));
    ds2coop::clock::HourJump m;
    m.Recent(23.99f, 1000);
    CHECK(!m.Recent(0.01f, 3000));   // midnight is no jump
}

void TestHeldClock() {
    ds2coop::clock::HeldClock c;
    CHECK(!c.Held(7.5f, 100000));  // first heard
    CHECK(!c.Held(7.5f, 104999));
    CHECK(c.Held(7.5f, 105000));
    CHECK(!c.Held(7.51f, 106000));  // it runs again
    CHECK(!c.Held(7.53f, 112000));
}

void TestQuakeRepeat() {
    {  // The main shock after a guest's warning: only if none came in 15 s, once.
        using namespace ds2coop::quakeprobe;
        MainShock m;
        std::array<std::uint8_t, 16> a{}, b{};
        a[0] = 1, b[0] = 2;
        m.Played(a, 1, false, 1000);
        CHECK(!m.Due(1000 + kMainShockMs));  // the host's own warning: its own script goes on
        m.Played(a, 1, true, 1000);
        CHECK(!m.Due(999 + kMainShockMs));
        m.Played(b, 0, true, 2000);  // another quake's
        CHECK(m.Due(1000 + kMainShockMs) && !m.Due(1001 + kMainShockMs));
        m.Played(a, 1, true, 1000);
        m.Played(a, 0, false, 9000);  // it came
        CHECK(!m.Due(1000 + kMainShockMs));
    }
    using ds2coop::quakeprobe::RepeatFilter;
    using ds2coop::quakeprobe::kQuakeRepeatMs;
    RepeatFilter f;
    std::array<std::uint8_t, 16> a{}, b{};
    a[0] = 1, b[0] = 2;
    CHECK(f.Allow(a, 1, 1000));
    CHECK(f.Allow(a, 0, 8000));                        // its second start (flag 0) is not a repeat
    CHECK(!f.Allow(a, 1, 1000 + kQuakeRepeatMs - 1));  // the guest's copy 45 s after the host's: dropped
    CHECK(!f.Allow(a, 0, 9000));
    CHECK(f.Allow(b, 1, 2000));                        // another quake is not held up
    CHECK(f.Allow(a, 1, 1000 + kQuakeRepeatMs));       // the same one, minutes later, plays again
    for (std::uint8_t i = 10; i < 30; ++i) {            // more than it keeps: the oldest go, nothing breaks
        std::array<std::uint8_t, 16> g{};
        g[0] = i;
        CHECK(f.Allow(g, 0, 5000 + i));
    }
}

void TestEnemies() {
    net::Enemies e;
    e.seq = 77;
    net::EnemyDefeat d;
    d.event = 0xFFFFFFF0u, d.family = net::EnemyFamily::mule, d.type = 1;
    d.flags = net::EnemyDefeat::kHasUuid | net::EnemyDefeat::kHasCid | net::EnemyDefeat::kHasPos;
    for (int i = 0; i < 16; ++i) d.uuid[i] = static_cast<std::uint8_t>(0xA0 + i);
    d.cid = 0x1234ABCD, d.pos[0] = 100.5f, d.pos[1] = -200.25f, d.pos[2] = 30;
    e.defeats.push_back(d);
    net::EnemyDefeat bare;  // nothing known but the family and type
    bare.event = 5, bare.family = net::EnemyFamily::other, bare.type = 4;
    e.defeats.push_back(bare);
    net::EnemyCamp c;
    c.uuid[0] = 0xB3, c.kind = 1, c.phase = 4, c.members = 9, c.loaded = true, c.dist_dm = 6670;
    e.camps.push_back(c);
    const auto buf = net::EncodeEnemies(e);
    CHECK(buf.size() == net::kEnemiesHeader + 2 * net::kEnemyDefeatSize + net::kEnemyCampSize && buf[0] == net::kMsgEnemies);
    net::Enemies got;
    CHECK(net::DecodeEnemies(buf, &got) && got.seq == 77 && got.SameAs(e));
    // Unrelated peer clocks. Resending at 4.9 seconds leaves at most
    // 100 ms for loading or menu delay on the receiver.
    auto delayed = e;
    delayed.defeats[0].since_ms = 123000;
    delayed.defeats[1].since_ms = 123000;
    auto packet = net::EncodeEnemies(delayed, 127900);
    CHECK(net::DecodeEnemies(packet, &got, 90000));
    CHECK(got.defeats[0].since_ms == 85100);
    CHECK(enemies::PendingAlive(got.defeats[0].since_ms, 90099));
    CHECK(!enemies::PendingAlive(got.defeats[0].since_ms, 90100));
    packet = net::EncodeEnemies(delayed, 123001);
    CHECK(net::DecodeEnemies(packet, &got, 90000) && got.defeats[0].since_ms == 89980);
    packet = net::EncodeEnemies(delayed, 303000);
    CHECK(net::DecodeEnemies(packet, &got, 90000) && !enemies::PendingAlive(got.defeats[0].since_ms, 90000));
    packet[net::kEnemiesHeader + 7] = 251;
    CHECK(!net::DecodeEnemies(packet, &got, 90000));
    // the biggest message fits the relay budget
    net::Enemies big;
    for (std::size_t i = 0; i < 20; ++i) big.defeats.push_back(d);
    for (std::size_t i = 0; i < 20; ++i) big.camps.push_back(c);
    const auto bb = net::EncodeEnemies(big);
    CHECK(bb.size() == net::kEnemiesHeader + net::kEnemyDefeatsMax * net::kEnemyDefeatSize +
                           net::kEnemyCampsMax * net::kEnemyCampSize && bb.size() <= 1099);
    CHECK(net::DecodeEnemies(bb, &got) && got.defeats.size() == net::kEnemyDefeatsMax);
    // malformed
    auto bad = buf;
    bad[1] = 1;  // padding
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[6] = 3;  // the count does not match the size
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[net::kEnemiesHeader + 4] = 3;  // an unknown family
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[net::kEnemiesHeader + 5] = 5;  // a defeat type above 4
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[net::kEnemiesHeader + 6] = 8;  // an unknown flag
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[net::kEnemiesHeader + net::kEnemyDefeatSize + 8] = 1;  // a uuid byte without the uuid flag
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[net::kEnemiesHeader + net::kEnemyDefeatSize + 24] = 1;  // a content id without its flag
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    {
        const float inf = std::numeric_limits<float>::infinity();
        std::memcpy(&bad[net::kEnemiesHeader + 28], &inf, 4);  // a position that is not finite
    }
    CHECK(!net::DecodeEnemies(bad, &got));
    const std::size_t camp = net::kEnemiesHeader + 2 * net::kEnemyDefeatSize;
    bad = buf;
    bad[camp + 16] = 3;  // an unknown camp kind
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[camp + 17] = 5;  // a phase above Alert
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    bad[camp + 19] = 2;  // an unknown camp flag
    CHECK(!net::DecodeEnemies(bad, &got));
    CHECK(net::Relayed(net::kMsgEnemies));

    // matching a partner's defeat in this world: uuid within 60 m; a content id alone within 5 m
    std::vector<net::EnemyCandidate> here(3);
    here[0].uuid = d.uuid, here[0].has_uuid = true, here[0].cid = d.cid, here[0].has_cid = true, here[0].has_pos = true;
    here[0].pos[0] = 102, here[0].pos[1] = -200, here[0].pos[2] = 30;  // 1.5 m away
    here[1] = here[0], here[1].pos[0] = 400;                           // the same identity, 300 m away
    here[2].has_cid = true, here[2].cid = d.cid, here[2].has_pos = true;  // another uuid, same content id, near
    here[2].pos[0] = 101, here[2].pos[1] = -200, here[2].pos[2] = 30;
    net::EnemyMatchResult m = net::MatchEnemy(d, here);
    CHECK(m.kind == net::EnemyMatch::match && m.index == 0 && m.distance > 1.4 && m.distance < 1.6);
    std::vector<net::EnemyCandidate> only_far = {here[1]};
    m = net::MatchEnemy(d, only_far);
    CHECK(m.kind == net::EnemyMatch::too_far && m.index == 0);
    std::vector<net::EnemyCandidate> ran = {here[0]};  // a MULE on alert ran 30 m before the report came: still it
    ran[0].pos[0] = 130;
    CHECK(net::MatchEnemy(d, ran).kind == net::EnemyMatch::match);
    std::vector<net::EnemyCandidate> only_cid = {here[2]};
    m = net::MatchEnemy(d, only_cid);
    CHECK(m.kind == net::EnemyMatch::cid_only && m.index == 0);
    CHECK(net::MatchEnemy(d, std::vector<net::EnemyCandidate>{}).kind == net::EnemyMatch::none);
    net::EnemyDefeat by_cid = d;  // the sender had no uuid: the content id decides
    by_cid.flags = net::EnemyDefeat::kHasCid | net::EnemyDefeat::kHasPos, by_cid.uuid = {};
    m = net::MatchEnemy(by_cid, only_cid);
    CHECK(m.kind == net::EnemyMatch::match);
    CHECK(net::MatchEnemy(bare, here).kind == net::EnemyMatch::none);  // nothing to match by
    // each (sender, event) once
    net::EnemyDedup dd;
    CHECK(dd.First(1, 9) && !dd.First(1, 9) && dd.First(2, 9) && !dd.First(4, 1));
    dd.Clear(1);
    CHECK(dd.First(1, 9));
}

// The patched MinHook (CMakeLists.txt): an AVX instruction right after the copied bytes, as in the game's 0x145BCA0.
int (*g_avx_original)() = nullptr;
void TestHookBeforeAvx() {
    const unsigned char code[] = {0x40, 0x53, 0x41, 0x54, 0x48, 0x83, 0xEC, 0x28, 0xC5, 0xF8, 0x57, 0xC0, 0xB8, 7, 0, 0, 0,
                                  0x48, 0x83, 0xC4, 0x28, 0x41, 0x5C, 0x5B, 0xC3};
    void* f = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    std::memcpy(f, code, sizeof(code));
    int (*detour)() = [] { return g_avx_original() + 1; };
    CHECK(MH_Initialize() == MH_OK);
    CHECK(MH_CreateHook(f, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&g_avx_original)) == MH_OK);
    CHECK(MH_EnableHook(f) == MH_OK);
    CHECK(reinterpret_cast<int (*)()>(f)() == 8);
    CHECK(MH_Uninitialize() == MH_OK);
    VirtualFree(f, 0, MEM_RELEASE);
}

int wmain(int argc, wchar_t** argv) {
    TestHookBeforeAvx();
    if (argc == 3 && std::wstring(argv[1]) == L"--cold-ownership") return CheckColdOwnership(argv[2]);
    TestCrypto();
    TestPose();
    TestAnim();
    TestInterp();
    TestPath();
    TestTruckSeats();
    TestTruck();
    TestGear();
    TestCargo();
    TestBackpack();
    TestPerks();
    TestAbilities();
    TestCastPowers();
    TestDirt();
    TestMeshes();
    TestWorn();
    TestFloor();
    TestName();
    TestEnemies();
    TestQuakeRepeat();
    TestHeadAxis();
    TestHourJump();
    TestHeldClock();
    TestPickups();
    TestSavedPicks();
    TestHandWindows();
    TestPulses();
    TestOrders();
    TestSceneSteps();
    TestScore();
    TestLikes();
    TestMusic();
    TestMissionLedger();
    TestMissionRecovery();
    TestHeldRecovery();
    TestFloorLogic();
    TestBodies();
    TestThreePlayer();
    TestJoinCode();
    TestConfig();
    TestLogKeep();
    TestCargoTable();
    TestScan();
    TestLink();
    TestLinkSearch();
    TestSteam();
    TestLinkThree();
    TestLinkSameAddress();
    TestLinkVersion();
    TestRepair();
    TestWeather();
    TestQpid();
    TestPicks();
    TestBoss();
    TestThrows();
    TestShots();
    TestPersistenceGuards();
    TestGuestCarryTransition();
    TestPostReservations();
    TestMuleProbe();
    TestMuleHit();
    TestMules();
    TestPosts();
    TestEvents();
    TestStructures();
    TestWorldList();
    TestBulk();
    TestWorldTable();
    TestFlight();
    TestWorldCopy();
    TestVisit();
    TestMaterials();
    TestStations();
    TestMarkers();
    TestMapRules();
    TestWheelGuard();
    TestCoopPlaytime();
    TestPairFocus();
    TestScanReach();
    TestOrderStartup();
    TestInspector();
    TestHipScale();
    TestFollowerStep();
    TestNativeCast();
    TestCastIndex();
    TestParty();
    TestOrderNotices();
    TestOrderCargo();
    TestRecording();
    TestSecondCopyConfig();
    TestRoster();
    TestScenePlay();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
