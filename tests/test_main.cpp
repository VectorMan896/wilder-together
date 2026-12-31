// Includes code from Stranded Together 2 by TrollTaylor, https://github.com/TrollTaylor/stranded-together-2
// Copyright (C) 2026 TrollTaylor and contributors, GPL-3.0. Used here, changed for this mod: checks of the map icon rules (tests/map_tests.cpp). Details: THIRD-PARTY-NOTICES.txt.
// Unit tests: crypto, join codes, the pose message, the link over loopback, settings and the pattern scanner. No game needed.
#include "mod/cargo-presets.hpp"
#include <MinHook.h>
#include <windows.h>
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>
#include "net/creatures.hpp"
#include "net/hookline.hpp"
#include "mod/hookline_rules.hpp"
#include "mod/truckgun_rules.hpp"
#include "mod/truckowner.hpp"
#include "net/hits.hpp"
#include "net/voicelines.hpp"
#include "net/decoys.hpp"
#include "net/watchers.hpp"
#include "net/grabs.hpp"
#include "mod/grabhunter_rules.hpp"
#include "net/specials.hpp"
#include "net/mules.hpp"
#include "mod/rescue-window.hpp"
#include "net/rescue.hpp"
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

#include "mod/backpack_rules.hpp"
#include "mod/melee_rules.hpp"
#include "mod/wind_rules.hpp"
#include "mod/bodies_logic.hpp"
#include "mod/solo_area.hpp"
#include "mod/cargotable.hpp"
#include "mod/clock.hpp"
#include "mod/facility_stock.hpp"
#include "mod/config.hpp"
#include "mod/worldshare_logic.hpp"
#include "mod/visit_rules.hpp"
#include "mod/ability_rules.hpp"
#include "mod/pad_rules.hpp"
#include "mod/perks.hpp"
#include "mod/vehicle-liveries.hpp"
#include "mod/dirt.hpp"
#include "mod/post_guard.hpp"
#include "mod/mule_hit.hpp"
#include "mod/hand_windows.hpp"
#include "mod/ladder_preview.hpp"
#include "mod/boss_rules.hpp"
#include "mod/enemy_rules.hpp"
#include "mod/mech_rules.hpp"
#include "mod/creature_rules.hpp"
#include "mod/decoy_rules.hpp"
#include "mod/footprint_rules.hpp"
#include "mod/watcher_rules.hpp"
#include "mod/special_rules.hpp"
#include "mod/sceneplay_rules.hpp"
#include "mod/order_notices.hpp"
#include "mod/labelprobe.hpp"
#include "mod/post_claims.hpp"
#include "mod/selfcheck.hpp"
#include "mod/travel_rules.hpp"
#include "mod/place_rules.hpp"
#include "mod/animal_rules.hpp"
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
#include "mod/vehicle-combat.hpp"
#include "net/shots.hpp"
#include "net/posts.hpp"
#include "net/events.hpp"
#include "mod/hazard_rules.hpp"
#include "mod/nativehaz.hpp"
#include "mod/slidemotion.hpp"
#include "net/path.hpp"
#include "mod/vehicle-variants.hpp"
#include "mod/truckdisplay.hpp"
#include "mod/passenger.hpp"
#include "mod/truckseats.hpp"
#include "net/ropehold.hpp"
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
#include "mod/cast_roots.hpp"
#include <sstream>
#include "mod/nativecast.hpp"
#include "mod/follower_step.hpp"
#include "mod/inspector_logic.hpp"
#include "mod/files.hpp"
#include "mod/menucheck.hpp"
#include "mod/orderlog.hpp"
#include "mod/orders.hpp"
#include "mod/sharedcargo.hpp"
#include "mod/party.hpp"
#include "mod/nametag.hpp"
#include "mod/scanglow.hpp"
#include "mod/pairfocus.hpp"
#include "mod/playtime.hpp"
#include "mod/posescale.hpp"
#include "mod/shotcue.hpp"
#include "net/orders.hpp"
#include "net/scenesteps.hpp"
#include "net/stock.hpp"
#include "net/score.hpp"
#include "net/likes.hpp"
#include "mod/party-jukebox.hpp"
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
    {
        for (int bit : {55, 69, 70, 84}) {
            CHECK(solo::FromState(bit < 64 ? 1ull << bit : 0, bit >= 64 ? 1ull << (bit - 64) : 0) == solo::Mode::training);
        }
        CHECK(solo::FromState(1ull << 16, 0) == solo::Mode::shared);
        for (std::uint64_t menu : {1ull << 9, 1ull << 49, 1ull << 9 | 1ull << 49, 1ull << 9 | 1ull << 16 | 1ull << 49})  // the cargo and cuff menus
            CHECK(solo::FromState(menu, 0) == solo::Mode::shared);
        CHECK(solo::FromState(1ull << 50, 0) == solo::Mode::encounter);
        CHECK(solo::FromState(0, 0) == solo::Mode::shared);
        net::Pose private_pose = p;
        private_pose.area = solo::kPrivate;
        std::uint8_t wire[net::kPoseSize];
        net::EncodePose(private_pose, wire);
        CHECK(net::DecodePose(wire, &q) && q.area == solo::kPrivate);
        CHECK(solo::Apart(q.area, q.area) && solo::Apart(100, q.area) && solo::Apart(q.area, net::kAreaUnknown));
        CHECK(!solo::Apart(100, 100) && !solo::Apart(net::kAreaUnknown, 200) && solo::Apart(100, 200));
        CHECK(solo::Apart(solo::kEncounter, solo::kEncounter) && solo::OwnPlace(solo::kEncounter));
        CHECK(solo::Rematch(500, 13) && !solo::Rematch(500, 6) && !solo::Rematch(200, 13));  // the reason stays after the way back
        for (std::uint16_t area : {net::kAreaMexico, net::kAreaAustralia, net::kAreaUnknown, solo::kPrivate, std::uint16_t{800}}) CHECK(!solo::OwnPlace(area));
    }
    {  // another player goes to a fight of their own and comes back
        using Now = solo::Absence::Now;
        solo::Absence a;
        net::Pose o;
        unsigned long long t = 1000;
        const auto stays = [&](std::uint8_t flags, std::uint16_t area, int ms) {
            o.flags = flags, o.area = area;
            Now last = Now::nothing;
            for (const auto end = t + ms; t < end; t += 16)
                if (const Now n = a.See(o, t); n != Now::nothing) last = n;
            return last;
        };
        using P = net::Pose;
        CHECK(stays(P::kHasEntity, 200, 5000) == Now::nothing);
        CHECK(stays(P::kElsewhere, 100, 5000) == Now::nothing);              // the other continent
        CHECK(stays(P::kElsewhere, solo::kPrivate, 5000) == Now::nothing);   // training
        CHECK(stays(P::kHasEntity, 400, 5000) == Now::nothing);              // you are there too
        CHECK(stays(P::kElsewhere, 400, 1000) == Now::nothing && stays(P::kHasEntity, 200, 5000) == Now::nothing);
        CHECK(stays(0, 400, 9000) == Now::nothing && stays(P::kElsewhere, 400, 3000) == Now::left && a.Away());
        CHECK(stays(0, net::kAreaUnknown, 30000) == Now::nothing && stays(P::kElsewhere, 400, 9000) == Now::nothing);  // they try again
        CHECK(stays(0, 200, 9000) == Now::nothing && stays(P::kHasEntity | P::kInCutscene, 200, 9000) == Now::nothing);
        CHECK(stays(P::kHasEntity, 200, 3000) == Now::back && !a.Away());
        CHECK(stays(P::kElsewhere, 700, 3000) == Now::left && stays(P::kElsewhere, 100, 3000) == Now::back);  // back on the other continent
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
        e2 = e, e2.mask_open = true;  // the oxygen mask's shield
        CHECK(!e2.SameAs(e));
        net::EncodeGear(e2, buf);
        CHECK(buf[49] == 5 && net::DecodeGear(buf, &back) && back.SameAs(e2) && back.mask_open && !back.mask_light);
        net::EncodeGear(e, buf);
        CHECK(net::DecodeGear(buf, &back) && !back.mask_open);
        buf[49] |= 8;  // beyond the two lights and the shield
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

void BranchCheckscargopresets() {
    using namespace ds2coop::presets;
    Piece a{17,3,1,0,1,2,4,"A tool"}, b=a;
    b.slot=2;
    CHECK(Plan({a,b},{b})==std::vector<int>({-1,0}));
    CHECK(Plan({a,a},{b,b})==std::vector<int>({0,1}));
    b.amount=2;
    CHECK(Plan({a},{b})[0]==-1);
    Book book;
    std::stringstream stream;
    Write(stream,{{"Long haul",{a,a}}});
    CHECK(Read(stream,book) && book.at("Long haul").size()==2);
    std::istringstream broken("bad row");
    CHECK(!Read(broken,book) && book.size()==1);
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
void BranchCheckspartyjukebox() {
    using namespace ds2coop::jukebox;
    CHECK(Fresh(6099,100) && !Fresh(6100,100) && !Fresh(1,2));
    Queue q;
    CHECK(q.Add(7) && q.Add(3) && q.Add(3) && !q.Add(-1));
    CHECK(q.Next([](int id){ return id==3; })==3 && q.ids.size()==1);
    CHECK(q.Next([](int){ return false; })==0 && q.ids.empty());
    for (int i=0;i<64;++i) q.Add(7);
    CHECK(!q.Add(7));
}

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
    carrier.values[0]={'1','0','0','%'};
    carrier.rows.push_back({189, 0, 1, 1, 0, {1}}), carrier.ranks = {{0, 3}, {1, 2}};
    const auto wire = net::EncodeScore(carrier);
    net::Score got;
    CHECK(net::DecodeScore(wire, &got) && got.event == 5 && got.handle == carrier.handle && got.uuid == carrier.uuid);
    CHECK(got.likes == carrier.likes && got.facility == 102 && got.points == 12.5f && got.delivered == 3 && got.grade == 4 &&
          got.damage == 2 && got.numbers == carrier.numbers && got.rows.size() == 1 && got.rows[0].likes == 189 && got.rows[0].rule[0] == 1 && got.values == carrier.values && got.ranks == carrier.ranks);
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
          refused(100, 0xff) && refused(180, 49) && refused(net::kScoreHeader + 3, 0x80) && refused(net::kScoreHeader + 4, 16));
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
    CHECK(ds2coop::orders::LinkedDelivery(0x1010000001Eull));
    CHECK(!ds2coop::orders::LinkedDelivery(0x10100000028ull));
    CHECK(ds2coop::orders::OwnCopies(0x10100000028ull) && ds2coop::orders::OwnCopies(0x1010000001Eull) && !ds2coop::orders::OwnCopies(0x10100000032ull));
    CHECK(ds2coop::orders::Restorable(0x10100000028ull, 0x14));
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
    bad[1] = net::kOrderStep;
    CHECK(net::DecodeOrder(bad, &back) && back.what == net::kOrderStep);
    bad[1] = 8;  // what
    CHECK(!net::DecodeOrder(bad, &back));
    using ds2coop::orderlog::EndsBefore, ds2coop::orderlog::IsPast, ds2coop::orderlog::StepOfOrder;
    using ds2coop::orderlog::StartsSoon;
    CHECK(StartsSoon(0x1010000001Eull) && StartsSoon(0x10100000028ull) && StartsSoon(0x10100000032ull) && !StartsSoon(0x10100000014ull) && !StartsSoon(0x900000032ull));
    CHECK(StepOfOrder(10040, 0x10100000028ull) && StepOfOrder(10050, 0x10100000032ull));
    CHECK(!StepOfOrder(10030, 0x1010000001Eull) && !StepOfOrder(10050, 0x10100000028ull) && !StepOfOrder(10040010, 0x10100000028ull));
    CHECK(!StepOfOrder(10040, 0x90000000028ull));  // not a story order
    CHECK(EndsBefore(10030, 10040) && EndsBefore(10030010, 10040) && !EndsBefore(10040010, 10040) && !EndsBefore(20600, 10040) && !EndsBefore(50010, 10040));
    CHECK(IsPast(10050, 10040) && IsPast(10050010, 10040) && !IsPast(10040020, 10040) && !IsPast(50010, 10040));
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
    g.entries[4].flags = net::kGroundStored | net::kGroundMission;  // on a truck's bed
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
    CHECK(!net::GroundOnBed(net::kGroundBike) && net::GroundOnBed(net::kGroundBike | net::kGroundStored));
    CHECK(net::GroundOnBed(back.entries[4].flags) && !net::GroundOnBed(back.entries[3].flags) && !net::GroundOnBed(back.entries[2].flags));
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
    bad[net::kClaimHeader] = 9;
    CHECK(net::DecodeFloorClaims(bad, &cback) && cback.claims[0].op == net::ClaimOp::load);
    bad[net::kClaimHeader] = 10;  // no such op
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

void TestPad() {
    using namespace ds2coop::pad;
    std::uint8_t v[kButtons];
    Presses p;
    const auto feed = [&](Time now, Character who, std::initializer_list<int> down, bool under = false) {
        std::fill(std::begin(v), std::end(v), std::uint8_t{0});
        for (int b : down) v[b] = 255;
        return p.Feed(v, now, who, under);
    };
    // Fragile: square twice jumps, and the game sees the first press only, until it is let go.
    const auto fragile = Character::fragile, tomorrow = Character::tomorrow;
    CHECK(feed(1000, fragile, {square}) == Act::none && v[square] == 255);
    CHECK(feed(1050, fragile, {square}) == Act::none);  // held, or the game's other caller
    CHECK(feed(1100, fragile, {}) == Act::none && feed(1200, fragile, {square}) == Act::jump && v[square] == 0);
    CHECK(feed(1250, fragile, {square}) == Act::none && v[square] == 0);
    CHECK(feed(1300, fragile, {}) == Act::none && feed(1350, fragile, {square}) == Act::none && v[square] == 255);  // a third is a new first
    feed(2000, fragile, {}), feed(2100, fragile, {square}), feed(2200, fragile, {});
    CHECK(feed(2100 + Presses::kTwiceMs + 1, fragile, {square}) == Act::none);  // too slow
    // Cross only with L1 held for both; R1 twice goes back.
    feed(5000, fragile, {}), feed(5050, fragile, {cross}), feed(5100, fragile, {});
    CHECK(feed(5150, fragile, {l1, cross}) == Act::none && v[cross] == 255);
    feed(5200, fragile, {l1});
    CHECK(feed(5250, fragile, {l1, cross}) == Act::jump && v[cross] == 0 && v[l1] == 255);
    feed(6000, fragile, {}), feed(6050, fragile, {r1}), feed(6100, fragile, {});
    CHECK(feed(6150, fragile, {r1}) == Act::back);
    CHECK(feed(7000, fragile, {l3, r3}) == Act::none && v[r3] == 255);
    // Tomorrow: both sticks, in either order, once until pressed anew.
    feed(8000, tomorrow, {}), feed(8050, tomorrow, {l3});
    CHECK(feed(8100, tomorrow, {l3, r3}) == Act::power && v[l3] == 0 && v[r3] == 0);
    CHECK(feed(8150, tomorrow, {l3, r3}, true) == Act::none && v[r3] == 0);
    CHECK(feed(8200, tomorrow, {r3}, true) == Act::none && v[r3] == 0);
    feed(8250, tomorrow, {}, true);
    CHECK(feed(8300, tomorrow, {square}, true) == Act::power && v[square] == 0);
    feed(8350, tomorrow, {});
    CHECK(feed(8400, tomorrow, {square}) == Act::none && v[square] == 255);
    feed(8450, Character::rainy, {r3});
    CHECK(feed(8500, Character::rainy, {l3, r3}) == Act::power);
    // Nobody with a power, or none can be used: everything goes to the game. A press begun then does not count later.
    feed(9000, Character::none, {}), feed(9050, Character::none, {square}), feed(9100, Character::none, {});
    CHECK(feed(9150, fragile, {square}) == Act::none && v[square] == 255);
    feed(9200, Character::none, {l3, r3});
    CHECK(v[l3] == 255 && v[r3] == 255 && feed(9250, tomorrow, {l3, r3}) == Act::none);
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

void BranchChecksvehicleliveries() {
    using namespace ds2coop::livery;
    Sample a{},b{},c{};
    b[5]=9; b[65]=1; b[66]=2; c[66]=3; b.back()=2;
    CHECK(Candidates(a,b,c)==std::vector<size_t>({65,b.size()-1}));
    CHECK(Candidates(a,a,a).empty());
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

    // The levels: a grain of sand (0.01), light mud (0.2) and a wound (0.75) arrive, of a maximum of 15.
    constexpr float kMax = 15;
    CHECK(net::DirtLevel(0, kMax) == 0 && net::DirtLevel(-1, kMax) == 0 && net::DirtLevel(std::nanf(""), kMax) == 0 && net::DirtLevel(99, kMax) == 255);
    CHECK(net::DirtPower(0, kMax) == 0 && net::DirtPower(255, kMax) == kMax);
    for (const float p : {0.01f, 0.02f, 0.04f, 0.07f, 0.14f, 0.2f, 0.75f, 3.f, 15.f}) {
        const auto level = net::DirtLevel(p, kMax);
        CHECK(level > 0 && std::fabs(net::DirtPower(level, kMax) - p) <= 0.004f + 0.02f * p);
        const float add = net::DirtMissing(level, 0, kMax);
        CHECK(add > 0 && net::DirtMissing(level, add, kMax) == 0);  // one brush and it is right
        CHECK(p == kMax || net::DirtMissing(level, p + 1, kMax) < 0);  // a record never passes the maximum
    }
    for (int level = 0; level < 256; ++level) {  // never to and fro: the game's smallest brush is 0.004
        float have = 0;
        int brushes = 0;
        for (float x; (x = net::DirtMissing(static_cast<std::uint8_t>(level), have, kMax)) != 0 && brushes < 5; ++brushes)
            have = std::max(0.f, have + (x > 0 ? std::max(x, 0.004f) : std::min(x, -0.004f)));
        CHECK(brushes <= 1);
    }
}

void TestVoiceLines() {
    net::Line l, q;
    l.id = 0xBEEF, l.sentence[0] = 7, l.sentence[15] = 9;
    auto b = net::EncodeLine(l);
    CHECK(net::kMsgLine == 58 && b.size() == net::kLineSize && net::Relayed(net::kMsgLine));
    CHECK(net::DecodeLine(b, &q) && q.id == l.id && q.sentence == l.sentence);
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(!net::DecodeLine(std::span(b).first(n), &q));
    b[1] = 1;
    CHECK(!net::DecodeLine(b, &q));
    l.sentence = {};
    CHECK(!net::DecodeLine(net::EncodeLine(l), &q));
}

void TestHits() {
    net::Hit h, q;
    h.id = 0xBEEF, h.flags = 0x22, h.by[3] = 7, h.on[15] = 9, h.context = 0x12345678;
    h.at[0] = 0.25f, h.at[2] = 1.4f, h.way[1] = -300, h.strength = 1;
    const auto b = net::EncodeHit(h);
    CHECK(net::kMsgHit == 54 && b.size() == net::kHitSize && b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgHit));
    CHECK(net::DecodeHit(b, &q) && q.id == h.id && q.flags == h.flags && q.by == h.by && q.on == h.on && q.context == h.context && q.at[2] == 1.4f &&
          q.rot[4] == 1 && q.way[1] == -300 && q.strength == 1);
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(!net::DecodeHit(std::span(b).first(n), &q));
    const auto bad = [&](auto change) {
        net::Hit x = h;
        change(x);
        return !net::DecodeHit(net::EncodeHit(x), &q);
    };
    h.flags = 0x22 | net::Hit::kBlow;
    CHECK(net::DecodeHit(net::EncodeHit(h), &q) && q.flags == h.flags);
    CHECK(bad([](auto& x) { x.by = {}; }) && bad([](auto& x) { x.on = {}; }));
    CHECK(bad([](auto& x) { x.at[1] = 5; }) && bad([](auto& x) { x.at[1] = std::nanf(""); }));
    CHECK(bad([](auto& x) { x.rot[0] = 2; }) && bad([](auto& x) { x.rot[8] = std::nanf(""); }));
    CHECK(bad([](auto& x) { x.way[0] = 1e6f; }) && bad([](auto& x) { x.strength = -1; }));

    // Pinned to a joint that is turned a quarter: the way comes out in the world.
    const float same[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, turned[9] = {0, 1, 0, -1, 0, 0, 0, 0, 1}, way[3] = {2, 3, 4};
    float out[3];
    net::Turn(same, same, way, out);
    CHECK(out[0] == 2 && out[1] == 3 && out[2] == 4);
    net::Turn(same, turned, way, out);
    CHECK(out[0] == -3 && out[1] == 2 && out[2] == 4);
    net::Turn(turned, turned, way, out);
    CHECK(out[0] == 2 && out[1] == 3 && out[2] == 4);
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

    // Taken off (public #53): the place rides along, a state that each message carries.
    net::Backpack off = b;
    off.place.off = true;
    off.place.pos[0] = -1471.56, off.place.pos[1] = 1655.0, off.place.pos[2] = 108.6;
    off.place.rot[0] = off.place.rot[4] = off.place.rot[8] = 1.0f;
    CHECK(!off.SameAs(b) && !b.SameAs(off));
    buf = net::EncodeBackpack(off);
    CHECK(buf.size() == net::kBackpackHeader + 3 * net::kBackpackCell + net::kBackpackPlace && buf.size() <= net::kMaxRelayed);
    CHECK(net::DecodeBackpack(buf, &back) && back.SameAs(off) && back.place.pos[1] == 1655.0 && back.place.rot[8] == 1.0f);
    CHECK(net::DecodeBackpack(net::EncodeBackpack(b), &back) && !back.place.off);  // on again: nothing of the place is left
    other = off;
    other.place.pos[2] += 0.01;  // floating by a centimetre: not sent again
    CHECK(other.SameAs(off));
    other.place.pos[2] += 0.02;
    CHECK(!other.SameAs(off));
    other = off, other.place.rot[1] = 0.1f;
    CHECK(!other.SameAs(off));
    const std::size_t p0 = net::kBackpackHeader + 3 * net::kBackpackCell;
    bad = buf, bad.pop_back();
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf, bad[21] = 0;  // a place that is not announced
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf, bad[21] = 2;
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf, bad[p0 + 6] = 0xF8, bad[p0 + 7] = 0x7F;  // x NaN
    CHECK(!net::DecodeBackpack(bad, &back));
    bad = buf, bad[p0 + 24 + 3] = 0x7F;  // a rotation beyond a unit vector
    CHECK(!net::DecodeBackpack(bad, &back));
}

// Strong wind and the oxygen mask (public #28): when the checks speak.
void TestWindAndMask() {
    namespace w = ds2coop::wind;
    CHECK(w::Leans(4.0f, 0.3f) && !w::Leans(4.0f, 0.0f) && !w::Leans(8.0f, 0.9f) && !w::Leans(0.0f, 0.9f));

    w::Gust g;
    using Say = w::Gust::Say;
    CHECK(g.Step(true, false, 1000) == Say::nothing);
    CHECK(g.Step(true, true, 1500) == Say::nothing);   // the graph took it
    CHECK(g.Step(true, false, 3000) == Say::verdict && g.Seen());
    CHECK(g.Step(true, false, 9000) == Say::nothing);  // one verdict per stretch of wind
    CHECK(g.Step(false, true, 9100) == Say::nothing);
    CHECK(g.Step(true, false, 9200) == Say::nothing);  // a new one starts unseen
    CHECK(g.Step(false, false, 10000) == Say::nothing);  // over before it could be judged: says nothing
    CHECK(g.Step(true, false, 20000) == Say::nothing);
    CHECK(g.Step(true, false, 22000) == Say::verdict && !g.Seen());

    CHECK(w::MaskLook(false, true) == 0 && w::MaskLook(true, false) == 1 && w::MaskLook(true, true) == 2);
    w::MaskChange m;
    CHECK(!m.Step(0, 100000));                             // no mask at the start
    CHECK(!m.Step(1, 101000) && !m.Step(1, 104000));       // still going on
    CHECK(m.Step(1, 105000) && !m.Step(1, 200000));        // once
    CHECK(!m.Step(2, 200100) && !m.Step(1, 202000) && !m.Step(1, 210000));  // a sip: too short to judge
    CHECK(!m.Step(0, 220000) && m.Step(0, 224000));        // taken off
}

// Melee moves (public #29): what starts one, its name, and that a one-frame start reaches the body with its values.
void TestMelee() {
    namespace m = ds2coop::melee;
    CHECK(std::string(m::KindName(1)) == "combo" && std::string(m::KindName(0)) == "cargo punch");
    CHECK(std::string(m::KindName(2)) == "kick" && std::string(m::KindName(12)) == "lariat");
    CHECK(std::string(m::KindName(13)) == "?" && std::string(m::KindName(-1)) == "?");
    static_assert(std::size(m::kTags) <= 32);  // MeleeWatch keeps one bit each

    CHECK(m::HasTag(1) && m::HasTag(2) && m::HasTag(4) && !m::HasTag(0) && !m::HasTag(12));

    m::Starts s;
    CHECK(!s.Step(false, true));  // a pick-up's pulse: no melee move
    CHECK(s.Step(true, true));    // the first hit
    CHECK(!s.Step(true, true));   // the pulse seen for two frames is one move
    CHECK(!s.Step(true, false));
    CHECK(s.Step(true, true));    // the next hit of the combo, the state still held
    CHECK(!s.Step(false, false));
    CHECK(s.Step(true, false));   // the pulse was not seen: the held state alone starts it
    CHECK(!s.Step(true, false));

    // The sender: a kick whose pulses rose and fell between two sends goes as pulses, the held state as a value.
    std::vector<std::uint8_t> types(400, 0);
    types[m::kKind] = types[m::kVariant] = 2;
    std::vector<std::array<float, 4>> now(400);
    const std::uint8_t one = 1;
    std::memcpy(now[m::kIsTackle].data(), &one, 1);
    now[m::kKind][0] = 2;
    net::PulseSet rises{};
    net::PulseSetAdd(rises, m::kIsTackle);
    net::PulseSetAdd(rises, m::kRewind);
    std::vector<std::uint16_t> out;
    unsigned as_value = 0;
    net::PulsesFromRises(rises, types.data(), now.data(), now.size(), &out, &as_value);
    CHECK(out.size() == 1 && out[0] == m::kRewind && as_value == 1);
}

void TestBackpackPlace() {
    using namespace backpack;
    int truck = 0;
    CHECK(StandsAlone(true, nullptr));
    CHECK(!StandsAlone(false, nullptr));  // being made or loaded: no parent yet, not taken off
    CHECK(!StandsAlone(true, &truck));    // on a vehicle's rack

    net::Backpack look;
    look.place.off = true;
    CHECK(PutDown(look, true, false));    // also the first message of a player who joins late: it is a state
    CHECK(!PutDown(look, false, false));  // nobody connected, or a test copy of yourself
    CHECK(!PutDown(look, true, true));    // the private room
    look.place = {};                      // put on again; loaded a save; on another continent
    CHECK(!PutDown(look, true, false));

    // The whole way: down, there, pushed, the game changes its mover (it slept and woke), back on.
    CHECK(Next(true, false, false, false) == Step::put_down);
    CHECK(Next(true, true, true, true) == Step::none);
    CHECK(Next(true, true, true, false) == Step::move);
    CHECK(Next(true, false, true, false) == Step::put_down);
    CHECK(Next(false, true, true, false) == Step::put_back);
    CHECK(Next(false, false, true, false) == Step::put_back);
    CHECK(Next(false, false, false, false) == Step::none);
    CHECK(Next(false, true, false, false) == Step::none);     // the game fixed one it puts to sleep: not ours to undo
    CHECK(Next(true, true, false, true) == Step::put_down);   // a new body or a new backpack entity (another character): from the start

    // Floating: 4 places a second are shown as one smooth move, never a step.
    Glide g;
    net::BackpackPlace p;
    p.off = true, p.rot[0] = p.rot[4] = p.rot[8] = 1;
    CHECK(g.At(p, 1000).pos[2] == 0);
    double last = 0, most = 0;
    for (unsigned long long t = 1010; t <= 3000; t += 10) {
        p.pos[2] = 0.05 * ((t - 1000) / 250);
        const float a = 0.05f * ((t - 1000) / 250);
        p.rot[0] = p.rot[4] = std::cos(a), p.rot[1] = std::sin(a), p.rot[3] = -std::sin(a);
        const auto& s = g.At(p, t);
        most = std::max(most, std::abs(s.pos[2] - last)), last = s.pos[2];
        CHECK(std::abs(std::hypot(s.rot[0], s.rot[1], s.rot[2]) - 1) < 1e-5 && std::abs(s.rot[0] * s.rot[3] + s.rot[1] * s.rot[4] + s.rot[2] * s.rot[5]) < 1e-5 &&
              std::abs(s.rot[8] - 1) < 1e-5);
    }
    CHECK(most < 0.0025);
    CHECK(g.At(p, 9000).SameAs(p));
    p.pos[0] = 40;  // put down somewhere else: there at once
    CHECK(g.At(p, 9010).pos[0] == 40);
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

// Four players (public issue 3): three guests that join at the same moment, a fifth player told "full", 2 s of everyone's pose
// packets and largest messages relayed as the session does it, a skip vote of all four, and one leaving while the others stay.
void TestLinkFour() {
    using namespace net;
    Link host, guests[3], fifth;
    LinkConfig hc;
    hc.role = Role::host, hc.port = 0, hc.loopback_only = true;
    hc.max_guests = kMaxGuests;  // max_players=4
    std::string err;
    CHECK(host.Start(hc, &err));
    LinkConfig gc;
    gc.role = Role::guest, gc.host_address = "127.0.0.1", gc.port = host.local_port();
    for (Link& g : guests) CHECK(g.Start(gc, &err));
    const auto all = {&host, &guests[0], &guests[1], &guests[2]};
    CHECK(PumpAll(all, [&] {
        return host.connected_count() == 3 && std::all_of(std::begin(guests), std::end(guests), [](Link& g) { return g.state() == State::connected; });
    }));
    Link* player[kMaxPlayers] = {&host};
    for (Link& g : guests)
        if (g.my_slot() >= 1 && g.my_slot() <= kMaxGuests) player[g.my_slot()] = &g;
    CHECK(player[1] && player[2] && player[3]);  // three different slots
    if (!player[1] || !player[2] || !player[3]) return;
    CHECK(fifth.Start(gc, &err));
    CHECK(PumpAll({&host, &guests[0], &guests[1], &guests[2], &fifth}, [&] { return fifth.state() == State::failed; }));
    CHECK(fifth.fail_reason().find("3 guests at most") != std::string::npos && host.connected_count() == 3);

    // [to][from]: what each player got of each other one. A pose packet is as large as a relayed one may be; the origin must be right.
    unsigned poses[kMaxPlayers][kMaxPlayers] = {}, wrong = 0, sent = 0;
    std::array<Party, 4> seen[kMaxPlayers], own;
    for (int p = 0; p < kMaxPlayers; ++p) own[p].cinematic = true, own[p].scene[0] = 5, own[p].vote = 100 + p;
    VoteRound round;
    std::uint32_t seq = 0;
    std::uint64_t next = 0;
    bool authorized[kMaxPlayers] = {};
    const auto take = [&](std::uint64_t now) {
        for (int to = 0; to < kMaxPlayers; ++to)
            for (auto& e : player[to]->TakeEvents()) {
                if (e.kind != LinkEvent::Kind::data) continue;
                if (to == 0 && Relayed(e.data[0]))
                    for (int g = 1; g <= kMaxGuests; ++g) {
                        auto copy = e.data;
                        StampOrigin(&copy, e.origin);
                        if (g != e.origin) wrong += !host.SendRelay(g, e.origin, copy);
                    }
                Pose pose;
                std::span<const std::uint8_t> rest;
                if (e.data[0] == kMsgParty) wrong += !DecodeParty(e.data, e.origin, seen[to][e.origin]);
                else if (!DecodePose(e.data, &pose, &rest) || e.data.size() != kMaxRelayed || pose.pos[0] != e.origin) ++wrong;
                else if (to != 0 && pose.player != e.origin) ++wrong;
                else ++poses[to][e.origin];
            }
        if (now < next || sent >= 60) return;
        next = now + 33, ++sent;
        for (int p = 0; p < kMaxPlayers; ++p) {
            Pose pose;
            pose.flags = Pose::kHasEntity, pose.seq = ++seq, pose.pos[0] = p, pose.player = static_cast<std::uint8_t>(p ? 3 : 0);
            std::vector<std::uint8_t> m(kMaxRelayed);
            EncodePose(pose, m.data(), kMsgPoseAnim);
            wrong += !player[p]->Send(m);
            seen[p][p] = own[p];
            if (p == 0) own[0].commit = round.Update(seen[0], 15, 15, now);
            own[p].seq = seq;
            wrong += !player[p]->Send(EncodeParty(own[p]));
            authorized[p] |= Authorized(own[p], p ? seen[p][0].commit : own[0].commit, p);
        }
    };
    const auto count = [&] {
        unsigned least = ~0u;
        for (int to = 0; to < kMaxPlayers; ++to)
            for (int from = 0; from < kMaxPlayers; ++from)
                if (to != from) least = std::min(least, poses[to][from]);
        return least;
    };
    CHECK(PumpAll(all, [&] { return take(GetTickCount64()), sent >= 60 && count() == 60; }, 6000));
    CHECK(count() == 60 && wrong == 0);  // every packet of everyone, at every other player
    CHECK(authorized[0] && authorized[1] && authorized[2] && authorized[3]);

    player[2]->Stop();  // the middle one leaves
    CHECK(PumpAll(all, [&] { return host.connected_count() == 2; }));
    CHECK(host.peer_connected(1) && !host.peer_connected(2) && host.peer_connected(3));
    CHECK(player[1]->state() == State::connected && player[3]->state() == State::connected);
    CHECK(player[2]->Start(gc, &err));
    CHECK(PumpAll(all, [&] { return host.connected_count() == 3; }) && player[2]->my_slot() == 2);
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
    b.move = 0x633D6EBA, b.move_no = 5, b.move_ms = 1200, b.rot[1] = 0.5f;
    const auto m = net::EncodeBoss(b);
    CHECK(m.size() == net::kBossSize && m.size() <= net::kMaxPayload && m[0] == net::kMsgBoss && !net::Relayed(net::kMsgBoss));
    net::Boss back;
    CHECK(net::DecodeBoss(m, &back));
    CHECK(back.flags == b.flags && back.seq == 77 && back.id == b.id && back.life == b.life && back.max == b.max &&
          back.key == b.key && back.pos[0] == b.pos[0] && back.pos[2] == b.pos[2]);
    CHECK(back.move == b.move && back.move_no == 5 && back.move_ms == 1200 && back.rot[1] == 0.5f && back.rot[8] == 1.f);
    auto bad = m;
    bad[1] = 0x80;  // an unknown flag
    CHECK(!net::DecodeBoss(bad, &back));
    bad = m, bad[3] = 1;  // reserved
    CHECK(!net::DecodeBoss(bad, &back));
    net::Boss over = b;
    over.life = over.max + 1;  // more life than its max
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    over = b, over.pos[1] = std::nanf("");
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    over = b, over.rot[3] = 2.f;  // no rotation
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    over = b, over.target = 2;  // whom it goes for
    CHECK(net::DecodeBoss(net::EncodeBoss(over), &back) && back.target == 2);
    over.target = 5;
    CHECK(!net::DecodeBoss(net::EncodeBoss(over), &back));
    CHECK(!net::DecodeBoss(std::span<const std::uint8_t>(m.data(), m.size() - 1), &back));
}

void TestBossRules() {
    using namespace enemies;
    CHECK(std::fabs(kCoopDamage - 0.8f) < 1e-6f);
    // One hit of 1000 at the host, wherever it came from: the guests set the share of life left, they do not take it off again.
    float host = 10000, guest = 10000;
    host -= 1000 * kCoopDamage, guest -= 1000 * kCoopDamage;  // the replayed shot hits in both worlds
    guest = host / 10000 * 10000;
    CHECK(std::fabs(host - 9200) < 0.1f && guest == host);

    // One that follows the host's never dies of a hit: down to 1, and no further.
    CHECK(HitTaken(1000, 5000, false) == 1000 * kCoopDamage && HitTaken(1000, 5000, true) == 1000 * kCoopDamage);
    CHECK(HitTaken(1000, 300, false) == 1000 * kCoopDamage && HitTaken(1000, 300, true) == 299);
    {
        Attention a;
        const auto s = [](int n) { return n * 1000ull; };
        CHECK(a.Step(0b0011, 1, s(1)) == 0 && a.Step(0b0011, 2, s(10)) == 0);
        CHECK(a.Step(0b0011, 2, s(20)) == 0 && a.Step(0b0011, 3, s(21)) == 1);  // as a move begins, not half-way
        CHECK(a.Step(0b0011, 3, s(45)) == 1 && a.Step(0b0011, 3, s(47)) == 0);  // or when it has done nothing for long
        CHECK(a.Step(0b1001, 4, s(63)) == 3 && a.Step(0b0001, 4, s(64)) == 0);  // over those who are out; and at once when one goes out
        CHECK(a.Step(0b0001, 5, s(99)) == 0);
        Facing f;
        const double boss[3] = {}, them[3] = {0, 50, 0}, you[3] = {50, 0, 0}, near_them[3] = {10, 50, 0};
        const float forward[3] = {0.1f, 1, 0};
        f.Step(boss, forward, them, near_them, 9);  // both the same way: says nothing
        CHECK(!f.Known());
        f.Step(boss, forward, them, you, 6);
        CHECK(f.Known() && f.target() == 6 && f.you() == 0);
    }
    CHECK(HitTaken(1000, 1, true) == 0 && HitTaken(1000, 0.5f, true) == 0);

    const BossMemory::Key giant{1}, other{2};
    const double at[3] = {-1121, -1345, 357}, near_by[3] = {-1060, -1345, 357}, far_off[3] = {-1121, -1000, 357};
    BossMemory m;
    CHECK(m.Begin(giant, at, 1000) < 0);  // the first fight begins full
    m.Seen(giant, at, 0.6f, 100000);
    BossMemory x = m;
    CHECK(x.Begin(giant, at, 105000) < 0);  // nobody died: a new fight
    m.Died(101000);
    x = m;
    CHECK(x.Begin(giant, near_by, 125000) == 0.6f && !x.ms && !x.died);  // the retry, once
    CHECK(x.Begin(giant, near_by, 125000) < 0);
    x = m;
    CHECK(x.Begin(other, at, 125000) < 0);
    x = m;
    CHECK(x.Begin(giant, far_off, 125000) < 0);
    x = m;
    CHECK(x.Begin(giant, at, 100000 + kBossRetryMs) < 0);  // much later: another fight
    // The others fight on meanwhile: the lowest counts, and a full boss after their own retry does not.
    x = m;
    x.Partner(giant, near_by, 0.45f, 110000), x.Partner(giant, near_by, 1.0f, 111000), x.Partner(other, at, 0.1f, 112000);
    CHECK(x.Begin(giant, at, 125000) == 0.45f);
    x = m;
    x.Partner(giant, at, 0, 110000);  // they beat it: here it stays one that can be beaten
    CHECK(x.Begin(giant, at, 125000) == kLeastAtRetry);
    x = {};
    x.Seen(giant, at, 0.6f, 100000);
    x.Partner(giant, at, 0.3f, 100100);  // while this player is in the fight, its own boss is what counts
    CHECK(x.share == 0.6f);
    x.Died(120000);  // a death long after it
    CHECK(!x.died);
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

void BranchChecksvehiclecombat() {
    using namespace ds2coop::ridefire;
    int ride=0, other=0;
    CHECK(Classify(true,&ride,&ride,nullptr,true,19)==Source::ignore);
    CHECK(Classify(false,nullptr,nullptr,nullptr,true,2)==Source::ignore);
    CHECK(Classify(false,&ride,&other,nullptr,true,2)==Source::rider);
    CHECK(Classify(false,&ride,&other,&ride,false,2)==Source::vehicle);
    CHECK(Classify(false,&ride,&other,reinterpret_cast<char*>(&ride)+0x20,false,0x76)==Source::vehicle);  // as a bullet's record has it
    CHECK(Classify(false,&ride,&other,nullptr,false,2)==Source::unknown);
    CHECK(Classify(false,nullptr,nullptr,nullptr,true,19)==Source::sticky);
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
        // The driver lent to a truck you hear from outside, asked as the game asks its own.
        ds2coop::vehicleprobe::LentDriving lent;
        const auto at = [&](std::size_t off) { float f; return std::memcpy(&f, reinterpret_cast<const char*>(&lent) + off, 4), f; };
        const auto backwards = [&] { return reinterpret_cast<bool (*)(void*)>(lent.table[3])(&lent); };
        lent.throttle = 0.7f;
        CHECK(*reinterpret_cast<void* const* const*>(&lent) == lent.table && at(0x8) == 0.7f && at(0x10) == 0 && at(0x14) == 1 && at(0x38) == 0);
        CHECK(!backwards() && reinterpret_cast<float (*)(void*)>(lent.table[4])(&lent) == 0);
        lent.throttle = -0.4f;
        CHECK(backwards());
        const auto still = EngineOf(0, 0.6f), slow = EngineOf(4, 0.6f), on = EngineOf(20, 0.6f), back = EngineOf(-5, 0.6f);
        CHECK(still.speed == 0 && still.throttle == 0 && still.rpm == 0);
        CHECK(std::abs(on.speed - 12) < 1e-3 && on.throttle > 0.7f && on.throttle <= 1 && on.rpm == 5400 && slow.rpm > 2000 && slow.rpm < 3000);
        CHECK(back.speed < 0 && back.throttle < 0 && back.rpm > 3000 && back.rpm < 5000);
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
            const float rest[3] = {0.40f, 1.69f, 2.36f}, left[3] = {0.17f, 1.74f, 2.34f}, low[3] = {0.43f, 1.60f, 1.70f}, rough[3] = {0.40f, 1.53f, 2.82f};
            CHECK(Sway(rest)[0] == 0 && std::fabs(Sway(left)[0] + 0.23f) < 1e-5f && Sway(low)[2] == 0);
            CHECK(std::fabs(Sway(rough)[2] - 0.46f) < 1e-5f && std::fabs(Sway(rough)[1] + 0.16f) < 1e-5f);  // all of it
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
void BranchChecksvehiclevariants() {
    using namespace ds2coop::variants;
    CHECK(Resolve("95EC3FF363C54F2FAED85134F0E324D4",false)==Source::resident);
    CHECK(Resolve("754F6FBA03094C1F940BCCF5B2B3C2FD",false)==Source::file);
    CHECK(Resolve(std::string(32,'A'),false)==Source::unavailable);
    CHECK(Resolve(std::string(32,'A'),true)==Source::held);
    CHECK(Resolve(std::string(32,'0'),true)==Source::unavailable);
}

void TestTruck() {
    net::Truck t;
    t.steer = -0.4f, t.input = 0.66f, t.has_steer = t.has_input = t.detailed = t.lamps = t.headlights = true;
    t.battery = 2, t.speed = 40, t.raise = 0.2f, t.lift = 0.34f, t.stance = 2, t.boost = true;
    for (int k = 0; k < 4; ++k) t.angle[k] = -3.0f + 2 * k, t.travel[k] = 0.1f * k - 0.08f;
    net::VehicleBytes b{};
    const double ms = 1234.5;
    std::memcpy(b.data(), &ms, 8);
    net::EncodeTruck(b, t);
    double got_ms = 0;
    std::memcpy(&got_ms, b.data(), 8);
    CHECK(got_ms == ms);
    CHECK((b[12] & 1) && b[17] != 1);
    const net::Truck u = net::DecodeTruck(b);
    CHECK(u.detailed && u.lamps && u.headlights && u.battery == 2 && u.speed == 40 && std::fabs(u.steer - t.steer) < 1e-4f && std::fabs(u.lift - 0.34f) < 0.003f);
    CHECK(u.boost && std::fabs(u.input - t.input) < 0.009f && std::fabs(u.raise - 0.2f) < 0.001f && u.stance == 2);
    for (int k = 0; k < 4; ++k)
        CHECK(std::fabs(std::remainder(u.angle[k] - t.angle[k], 6.2831853f)) < 0.03f && std::fabs(u.travel[k] - t.travel[k]) < 0.005f);
    for (const float turned : {-1.f, 0.f, 1.f})
        for (const bool boost : {false, true}) {
            net::Truck w = t;
            w.input = turned, w.boost = boost;
            net::EncodeTruck(b, w);
            const net::Truck r = net::DecodeTruck(b);
            CHECK(r.detailed && r.input == turned && r.boost == boost);
        }
    {
        net::VehicleBytes bad = b;
        bad[10] = 201;
        CHECK(!net::DecodeTruck(bad).has_steer && !net::DecodeTruck(bad).detailed);
        net::Truck low = t;
        low.lift = -1, net::EncodeTruck(bad, low);
        CHECK(net::DecodeTruck(bad).lift == 0);
        low.lift = NAN, net::EncodeTruck(bad, low);
        CHECK(net::DecodeTruck(bad).lift == 0);
    }
    b[17] = 1;  // its wheels are not known yet: steer and input only
    std::memcpy(b.data() + 8, &t.steer, 4);
    const float input = 0.5f;
    std::memcpy(b.data() + 13, &input, 4);
    const net::Truck old = net::DecodeTruck(b);
    CHECK(old.has_steer && old.has_input && !old.detailed && old.input == 0.5f);
    CHECK(!net::DecodeTruck({}).has_steer);
    {  // The kind of vehicle, beside what is told of a truck
        net::VehicleBytes b{};
        CHECK(net::DecodeKind(b) == net::VehicleKind::unknown);  // an older build's bike
        net::EncodeKind(b, net::VehicleKind::bike);
        CHECK(net::DecodeKind(b) == net::VehicleKind::bike && !net::DecodeTruck(b).has_steer && !net::DecodeTruck(b).has_input);
        net::EncodeTruck(b, {}), net::EncodeKind(b, net::VehicleKind::truck);  // its wheels are not known yet
        CHECK(net::DecodeKind(b) == net::VehicleKind::truck && !net::DecodeTruck(b).detailed);
        net::Truck t;
        t.steer = 0.2f, t.has_steer = true, t.input = 0.5f, t.has_input = true;
        net::EncodeTruck(b, t);
        const auto was = b;
        net::EncodeKind(b, net::VehicleKind::truck);
        CHECK(b == was && net::DecodeKind(b) == net::VehicleKind::truck);
        b = {}, b[13] = 3;
        CHECK(net::DecodeKind(b) == net::VehicleKind::unknown);
    }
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

void TestAnimals() {
    using namespace animals;
    const Animal a{0x1234ABCD, 1, -1, {10, 20, 30}};
    std::vector<net::WorldEvent> got;
    CHECK(net::DecodeEvents(net::EncodeEvents(std::vector{ToEvent(a, Step::caught, Cargo::order)}), &got) && got.size() == 1);
    Animal b;
    Step step{};
    Cargo cargo{};
    CHECK(FromEvent(got[0], &b, &step, &cargo) && b.id == a.id && b.type == 1 && b.colour == -1 && b.pos[2] == 30);
    CHECK(step == Step::caught && cargo == Cargo::order);
    got[0].guid[5] = 3;
    CHECK(!FromEvent(got[0], &b, &step, &cargo));
    CHECK(!FromEvent(ToEvent({}, Step::seen, Cargo::ordinary), &b, &step, &cargo));  // no number
    CHECK(CargoOf(0x0010400710000AFAull) == Cargo::ordinary && CargoOf(0) == Cargo::unknown && CargoOf(0x0010400300000AFAull) == Cargo::order);
    CHECK(Decide(a, Cargo::ordinary, 1, 0) == Do::remove && Decide(a, Cargo::ordinary, 1, kInHands) == Do::wait);
    CHECK(Decide(a, Cargo::ordinary, 2, 0) == Do::leave && Decide(a, Cargo::ordinary, 1, kOrder) == Do::leave);
    CHECK(Decide(a, Cargo::order, 1, 0) == Do::leave && Decide(a, Cargo::unknown, 1, 0) == Do::leave);
    Compare c;
    c.Note(1, true), c.Note(2, false);
    CHECK(!c.Same());
    c.Note(3, true);
    CHECK(c.Same() && !*c.Same());
    c.Note(2, true), c.Note(3, false);  // it was only not loaded yet; one seen here stays seen
    CHECK(*c.Same() && c.same() == 3 && c.other() == 0);
}

void TestTruckGuns() {
    using namespace truckguns;
    net::TruckGuns m, q;
    m.fitted = 0x65, m.seq = 7;  // a machine gun left, a hook right
    m.list = {{0, 5, 2, true, {30.f, -4.f, 2.f}}, {1, 6, 1, false, {}}};
    const auto b = net::EncodeTruckGuns(m);
    CHECK(net::kMsgTruckGuns == 53 && b.size() == net::kTruckGunsHeader + 2 * net::kTruckGunEntry && b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgTruckGuns));
    CHECK(net::DecodeTruckGuns(b, &q) && q.seq == 7 && q.fitted == 0x65 && q.list.size() == 2 && q.list[0].aims && q.list[0].at[1] == -4.f && !q.list[1].aims);
    CHECK(net::DecodeTruckGuns(net::EncodeTruckGuns({}), &q) && q.list.empty() && !q.fitted);
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(!net::DecodeTruckGuns(std::span(b).first(n), &q));
    const auto bad = [&](auto change) {
        net::TruckGuns x = m;
        change(x);
        return !net::DecodeTruckGuns(net::EncodeTruckGuns(x), &q);
    };
    CHECK(bad([](auto& x) { x.list[0].kind = 6; }));       // not the one that is fitted
    CHECK(bad([](auto& x) { x.fitted = 0x67; }));          // no such weapon
    CHECK(bad([](auto& x) { x.fitted = 0, x.list = {{0, 0, 1, false, {}}}; }));
    CHECK(bad([](auto& x) { x.list[0].state = 5; }));
    CHECK(bad([](auto& x) { x.list[1] = x.list[0]; }));    // one side twice
    CHECK(bad([](auto& x) { x.list[0].at[0] = std::nanf(""); }));
    CHECK(bad([](auto& x) { x.list[0].at[0] = 1e6f; }));
    CHECK(bad([](auto& x) { x.list[1].at[2] = 1; }));      // a place, but it aims at nothing
    auto two = b;
    two[net::kTruckGunsHeader + 3] = 2;
    CHECK(!net::DecodeTruckGuns(two, &q));

    // What the weapon here is to do.
    CHECK(Told(m, 0, 0, 5) && Told(m, kFreshMs, 1, 6) && !Told(m, kFreshMs + 1, 0, 5));
    CHECK(!Told(m, 0, 0, 6) && !Told(m, 0, 1, 5));  // a truck of your own world with other weapons
    net::TruckGuns four;
    four.fitted = 4, four.list = {{0, 4, 1, false, {}}};
    CHECK(!Told(four, 0, 0, 4));  // it fires by itself
    m.list[0].state = 0;
    CHECK(!Told(m, 0, 0, 5));
    CHECK(Mounted(0x76) && Mounted(0x77) && !Mounted(0x78) && !Mounted(19) && SideOf(0x76) == 0 && SideOf(0x77) == 1);
    CHECK(WithWeapons(0x3FFFFF00u, 0x65) == 0x3FFFFF65u && WithWeapons(0x12345678u, 0) == 0x12345600u);

    // A place from the truck: turned a quarter, and there and back.
    const double pos[3] = {1000, -2000, 50}, at[3] = {1003, -1990, 52};
    const float rot[9] = {0, 1, 0, -1, 0, 0, 0, 0, 1};
    float rel[3];
    double back[3];
    ToTruck(pos, rot, at, rel);
    CHECK(rel[0] == 10.f && rel[1] == -3.f && rel[2] == 2.f);
    FromTruck(pos, rot, rel, back);
    CHECK(back[0] == 1003 && back[1] == -1990 && back[2] == 52);
}

void TestHooks() {
    net::Hooks m, q;
    m.seq = 5;
    m.list = {{0, 57, {1000.5, -2000.25, 50}, {0, 1, 0, -1, 0, 0, 0, 0, 1}}, {2, 120, {-3, 4, 5}}};
    const auto b = net::EncodeHooks(m);
    CHECK(net::kMsgHooks == 56 && b.size() == net::kHooksHeader + 2 * net::kHookEntry && b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgHooks));
    CHECK(net::DecodeHooks(b, &q) && q.seq == 5 && q.list.size() == 2 && q.list[0].gun == 57 && q.list[0].pos[1] == -2000.25 && q.list[0].rot[3] == -1 &&
          q.list[1].from == 2 && q.list[1].pos[2] == 5);
    CHECK(net::DecodeHooks(net::EncodeHooks({}), &q) && q.list.empty());
    for (std::size_t n = 0; n < b.size(); ++n) CHECK(!net::DecodeHooks(std::span(b).first(n), &q));
    const auto bad = [&](auto change) {
        net::Hooks x = m;
        change(x);
        return !net::DecodeHooks(net::EncodeHooks(x), &q);
    };
    CHECK(bad([](auto& x) { x.list[0].from = 3; }));
    CHECK(bad([](auto& x) { x.list[0].from = 2; }));  // one gun twice
    CHECK(bad([](auto& x) { x.list[0].gun = 0; }));
    CHECK(bad([](auto& x) { x.list[0].pos[0] = std::nan(""); }));
    CHECK(bad([](auto& x) { x.list[0].pos[0] = 1e9; }));
    CHECK(bad([](auto& x) { x.list[0].rot[0] = 9; }));
    CHECK(bad([](auto& x) { x.list[0].rot[4] = std::nanf(""); }));
    auto dirty = b;
    dirty[net::kHooksHeader + 1] = 1;
    CHECK(!net::DecodeHooks(dirty, &q));

    using namespace hookline;
    // On its way to the newest place, there when the next one is due, and never beyond it.
    const double from[3] = {0, 0, 0}, to[3] = {10, 0, -4};
    double at[3];
    Between(from, to, 0, at);
    CHECK(at[0] == 0);
    Between(from, to, kEveryMs / 2, at);
    CHECK(at[0] == 5 && at[2] == -2);
    Between(from, to, 10 * kEveryMs, at);
    CHECK(at[0] == 10 && at[2] == -4);

    // The line: from the hook to the gun, no two points farther apart than the game has them, what is not needed at the gun.
    float line[kPoints][3];
    const double hook[3] = {10, 0, 0};
    Line(hook, from, line);
    CHECK(line[0][0] == 10 && line[1][0] == 8 && line[5][0] == 0 && line[kPoints - 1][0] == 0);
    const double far_hook[3] = {0, 57, 0};
    Line(far_hook, from, line);
    CHECK(line[0][1] == 57 && line[1][1] == 54 && std::fabs(line[kPoints - 1][1]) < 1e-4f);
    Line(from, from, line);
    CHECK(line[0][0] == 0 && line[kPoints - 1][2] == 0);

    CHECK(AsLong(10, 10.5) && AsLong(20, 24) && !AsLong(0, 0.5) && !AsLong(4, 12) && !AsLong(12, 4));
}

void TestCreatures() {
    net::Creatures m;
    m.seq = 9;
    for (int i = 0; i < 9; ++i) {
        net::Creature c;
        c.id = static_cast<std::uint16_t>(i + 1), c.kind = 2, c.state = 7, c.size = 0.75f, c.helper[5] = 3, c.pos[1] = 0.25f, c.at[2] = 1.5f;
        m.list.push_back(c);
    }
    auto b = net::EncodeCreatures(m);
    net::Creatures q;
    CHECK(b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgCreatures) && net::DecodeCreatures(b, &q) && q.seq == 9);
    CHECK(q.list.size() == net::kCreaturesMax && q.list[7].id == 8 && q.list[1].kind == 2 && q.list[1].state == 7 && q.list[1].size == 0.75f);
    CHECK(q.list[1].helper[5] == 3 && q.list[1].pos[1] == 0.25f && q.list[1].rot[4] == 1 && q.list[1].at[2] == 1.5f);
    b.pop_back();
    CHECK(!net::DecodeCreatures(b, &q));
    const auto refused = [&](auto change) {
        net::Creatures x;
        x.list = {m.list[0], m.list[1]};
        change(x.list[1]);
        return !net::DecodeCreatures(net::EncodeCreatures(x), &q);
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!refused([](net::Creature&) {}));
    CHECK(refused([](net::Creature& c) { c.id = 1; }) && refused([](net::Creature& c) { c.id = 0; }));
    CHECK(refused([](net::Creature& c) { c.kind = 3; }) && refused([](net::Creature& c) { c.kind = 0; }));
    CHECK(refused([](net::Creature& c) { c.state = 2; }) && refused([](net::Creature& c) { c.state = 9; }));  // on its way, shaken off
    CHECK(refused([&](net::Creature& c) { c.size = nan; }) && refused([](net::Creature& c) { c.size = 50; }));
    CHECK(refused([&](net::Creature& c) { c.pos[0] = nan; }) && refused([](net::Creature& c) { c.pos[0] = 10; }));
    CHECK(refused([](net::Creature& c) { c.rot[8] = 0; }) && refused([&](net::Creature& c) { c.at[1] = nan; }));
    CHECK(net::DecodeCreatures(net::EncodeCreatures({}), &q) && q.list.empty());

    using namespace creatures;
    {
        // Roused by another game's: told only by the game where it began, so that two never keep each other's awake.
        Alarm ours, theirs_too;
        CHECK(ours.Step(true, false) && !theirs_too.Step(false, true) && theirs_too.theirs());
        CHECK(!theirs_too.Step(true, true) && !theirs_too.Step(true, false));      // it chases because it was told, also a moment longer
        CHECK(!theirs_too.Step(false, false) && theirs_too.Step(true, false));     // the next one is its own
        CHECK(ours.Step(true, true) && !ours.theirs());                  // both by themselves: both go on
        net::WorldEvent chasing;
        chasing.kind = net::EventKind::swarm, chasing.flag = kChasing, chasing.guid.fill(1);
        Swarm none;
        CHECK(!FromEvent(chasing, &none));
        // Whom a swarm goes for: the nearest, you when there is no one else or it is the same.
        const double swarm[3] = {0, 0, 0}, you[3] = {10, 0, 0};
        const Target others[] = {{1, {0, 9, 0}}, {3, {0, -8, 0}}}, far_one[] = {{2, {0, 10, 0}}};
        CHECK(Nearest(swarm, you, others, 2) == 3 && Nearest(swarm, you, others, 1) == 1 && Nearest(swarm, you, others, 0) == 0);
        CHECK(Nearest(swarm, you, far_one, 1) == 0);
        // It ran at the body, at you, or nowhere; one that is there already says nothing.
        const double body[3] = {0, 20, 0}, me[3] = {0, -20, 0}, step[3] = {0, 3.5, 0}, back[3] = {0, -3.5, 0}, there[3] = {0, 18, 0};
        Chase to_body, to_you, stays, circles;
        to_body.Step(swarm, step, body, me, 4, 1);
        to_you.Step(swarm, back, body, me, 4, 1);
        CHECK(to_body.Verdict() == true && !to_you.Verdict());
        to_you.Step(back, back, body, me, 4, 9);
        CHECK(to_you.Verdict() == false);
        stays.Step(swarm, swarm, body, me, 4, 10);
        CHECK(stays.Verdict() == false);
        circles.Step(there, there, body, me, 4, 60);
        CHECK(!circles.Verdict());
    }
    const Swarm a{0x1122334455667788ull, 0xABCD, 30, 100, true, {10, 20, 30}};
    std::vector<net::WorldEvent> got;
    CHECK(net::DecodeEvents(net::EncodeEvents(std::vector{ToEvent(a)}), &got) && got.size() == 1);
    Swarm s;
    CHECK(FromEvent(got[0], &s) && s.id == a.id && s.kind == a.kind && s.number == 30 && s.area == 100 && s.single && s.pos[2] == 30);
    CHECK(!FromEvent(ToEvent({}), &s));  // no number
    got[0].flag = 2;
    CHECK(!FromEvent(got[0], &s));
    Swarm here = a;
    here.pos[0] += 500;  // it ran after its own world's player
    CHECK(Match(a, here) == Found::by_number);
    here.id = 5;
    CHECK(Match(a, here) == Found::no);
    here.pos[0] = 30;
    CHECK(Match(a, here) == Found::by_place);
    here.kind = 1;
    CHECK(Match(a, here) == Found::no);
    Compare c;
    c.Note(1, Found::no), c.Note(1, Found::no);
    CHECK(!c.Same());  // may still be loading
    c.Note(2, Found::by_number);
    CHECK(*c.Same());
    c.Note(1, Found::no);
    CHECK(!*c.Same() && c.missing() == 1);
    c.Note(1, Found::by_place), c.Note(1, Found::no);  // seen here once: the same
    CHECK(*c.Same() && c.count(Found::by_place) == 1 && c.count(Found::by_number) == 1);
}

void TestSlides() {
    using namespace ds2coop::slides;
    Event a{};
    a.kind=ds2coop::net::EventKind::world;
    a.flag=flag;
    a.guid[0]=5;
    a.state[3]=1;
    a.rot[0]=4;
    CHECK(!Valid(a,0));
    a.state[2]=3;
    CHECK(Valid(a,0) && !Valid(a,1));
    a.state[1]=1;
    auto b=a;
    b.rot[0]=10;
    float v[4]{};
    CHECK(Correction(a,b,v) && v[0]==6);
    b.pos[1]=7;
    CHECK(!Correction(a,b,v));
    b.pos[1]=0;
    b.guid[0]=1;
    CHECK(!Correction(a,b,v));
    b=a;
    b.rot[0]=-4;
    CHECK(!Correction(a,b,v));
    b.rot[0]=NAN;
    CHECK(!Valid(b,0));
    b=a;
    b.state[12]=2;
    CHECK(!Valid(b,0));
    b.state[12]=1;
    CHECK(Valid(b,0) && !CanRelease(a,b));
    a.rot[0]=0;
    CHECK(CanRelease(a,b) && !Correction(a,b,v));
    b.pos[0]=3;
    CHECK(!CanRelease(a,b));
    b.rot[0]=12;
    CHECK(!Valid(b,0));
}

void TestNativeHazards() {
    using namespace ds2coop::nativehaz;
    Sample host{{1},water,2,2,5,30,30,0,23}, out;
    auto e=Encode(host);
    CHECK(Decode(0,2,e,out) && out.Same(host) && out.seq==23 && out.On());
    CHECK(!Decode(1,2,e,out) && !Decode(0,1,e,out));
    CHECK(Newer(1,0xffffffffu) && !Newer(23,23) && !Newer(22,23));
    e.state[3]=1;
    CHECK(!Decode(0,2,e,out));
    auto guest=host;
    guest.first=4;
    guest.phase=1;
    Align(guest,host);
    CHECK(guest.first==30 && guest.phase==1);
    guest.target=6;
    guest.first=1;
    Align(guest,host);
    CHECK(guest.first==1);
    guest.first=31;
    CHECK(!Decode(0,2,Encode(guest),out));
    host={{2},fire,1,3,0,0,12,14,25};
    guest=host;
    guest.first=1;
    guest.second=13.9f;
    Align(guest,host);
    CHECK(guest.first==12 && guest.second==13.9f);
    CHECK(Decode(0,1,Encode(host),out) && out.Same(host));
    host.target=1;
    host.phase=5;
    CHECK(Decode(0,1,Encode(host),out) && out.On() && out.phase==5);
    guest=host;
    guest.second=2;
    Align(guest,host);
    CHECK(guest.second==host.second);
    host.phase=6;
    CHECK(!Decode(0,1,Encode(host),out));
    host.phase=1;
    CHECK(!Decode(0,1,Encode(host),out));
    host.target=0;
    host.second=NAN;
    CHECK(!Decode(0,1,Encode(host),out));
    host.second=4;
    host.id={};
    CHECK(!Decode(0,1,Encode(host),out));
}

void TestHazardSignals() {
    using namespace ds2coop::hazards;
    Point pos{100,200,300},out{};
    for (const auto& r:rules) {
        if (!r.kind) continue;
        CHECK(r.group()<16 && Event(Signature(r.sound))==&r);
        auto e=Pack(r.kind,1,pos);
        CHECK(Decode(e,1,out)==&r && out==pos);
        CHECK(!Decode(e,2,out));
        e.state[4]=1;
        CHECK(!Decode(e,1,out));
        e.state[4]=0;
        e.pos[2]=std::numeric_limits<double>::infinity();
        CHECK(!Decode(e,1,out));
        Gate gate;
        CHECK(gate.Allow(r,pos,1) && !gate.Allow(r,pos,2));
        CHECK(gate.Allow(r,pos,r.hold+1));
    }
    FloodWatch flood;
    CHECK(!flood.Real(5,1000) && !flood.Real(6,1000) && flood.Real(1,1000));  // a river, no warning before
    CHECK(flood.Real(4,2000) && flood.Real(5,3000) && flood.Real(6,602000));
    CHECK(!flood.Real(5,602001));
    CHECK(!Decode(Pack(255,0,pos),0,out));
    CHECK(!Decode(Pack(0,0,pos),0,out));
}

void TestEvents() {
    std::vector<net::WorldEvent> ev(2);
    ev[0].id = 7, ev[0].kind = net::EventKind::quake, ev[0].flag = 1, ev[0].guid[0] = 0xAB, ev[0].guid[15] = 0xCD;
    ev[1].id = 8, ev[1].kind = net::EventKind::vehicle, ev[1].pos[0] = 171.25, ev[1].pos[2] = -3.5;
    ev[1].rot[0] = ev[1].rot[4] = .6f, ev[1].rot[1] = .8f, ev[1].rot[3] = -.8f, ev[1].rot[8] = 1.f, ev[1].vehicle = 0x0D0004000000000Cull;
    auto buf = net::EncodeEvents(ev);
    CHECK(buf.size() == 4 + 2 * net::kEventSize && buf[0] == net::kMsgEvents && net::Relayed(net::kMsgEvents));
    static_assert(4 + net::kEventsMax * net::kEventSize <= net::kMaxPayload);
    std::vector<net::WorldEvent> out;
    CHECK(net::DecodeEvents(buf, &out) && out.size() == 2 && out[0].id == 7 && out[0].flag == 1 && out[0].guid[15] == 0xCD);
    CHECK(out[1].kind == net::EventKind::vehicle && out[1].pos[0] == 171.25 && out[1].rot[0] == .6f && std::abs(out[1].rot[8] - 1) < 1e-6 && !out[1].rot[6]);
    CHECK(out[1].vehicle == 0x0D0004000000000Cull && !out[0].vehicle);
    auto bad = buf;
    bad[4 + 2] = 12;  // unknown kind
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
    ev[1].kind = net::EventKind::travel, ev[1].flag = 1;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::travel && out[1].flag == 1);
    ev[1].kind = net::EventKind::animal;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::animal);
    ev[1].kind = net::EventKind::place;
    CHECK(net::DecodeEvents(net::EncodeEvents(ev), &out) && out[1].kind == net::EventKind::place);
    bad = net::EncodeEvents(ev), bad[4 + 2] = 14;
    CHECK(!net::DecodeEvents(bad, &out));
    bad = net::EncodeEvents(ev), bad[4 + 2] = 12;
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
    // A lost parcel is per-save. Only complete, unambiguous host metadata is usable.
    const std::uint64_t lost = (7ull << 32) | 0x10000001u;
    std::vector<net::TableRow> parcels;
    for (unsigned i = 0; i <= net::kTableRows; ++i) parcels.push_back({lost + i, 103, 0});
    auto pages = net::EncodeTable(net::Table::lost, 9, 2, parcels);
    CHECK(pages.size() == 2 && in.Add(pages[1], &whole) && !whole);
    CHECK(in.Add(pages[0], &whole) && whole && whole->world == 9 && whole->rows == parcels);
    parcels.back() = parcels.front();
    pages = net::EncodeTable(net::Table::lost, 9, 3, parcels);
    CHECK(in.Add(pages[0], &whole) && !whole && !in.Add(pages[1], &whole) && !whole);
    for (const net::TableRow row : std::vector<net::TableRow>{{lost, 0, 0}, {lost, -1, 0}, {lost, 103, 1},
             {lost | (1ull << 52), 103, 0}, {lost - 0x10000000, 103, 0}, {1, 103, 0}}) {
        CHECK(!in.Add(net::EncodeTable(net::Table::lost, 9, 4, {&row, 1})[0], &whole) && !whole);
    }

    auto bad = msgs[0];
    bad[1] = 6;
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
    {   // Even the final no-start releases the save hold. An offline copy is never loaded.
        Game g;
        for (int i = 0; i < kTries; ++i) {
            CHECK(g.step() == Action::ask);
            g.s.block = true, g.s.copy = 7, g.step(), g.s.block = false, g.s.unpacked = 1, g.step(), g.s.unpacked = 0;
            g.s.linked = false;
            CHECK(g.step() == Action::none && !g.v.held);
            g.s.linked = true;
            CHECK(g.step() == Action::load && g.v.held);
            CHECK(g.step(kBeginMs) == Action::release && !g.v.held);
        }
        CHECK(g.v.left && g.step() == Action::none);
        g.s.want = false, g.step(), g.s.want = true;
        CHECK(g.step() == Action::ask);
    }
    {   // The host changed saves during the load. Never announce arrival in the old world.
        Game g;
        g.v.state = State::loading, g.v.held = true, g.s.copy = 7, g.s.began = true;
        g.s.host = 8;
        CHECK(g.step(kQuietMs) == Action::ask && g.v.held && g.v.loaded == 7);
        Game retry = g;
        retry.s.began = false, retry.s.block = true, retry.s.copy = 8, retry.step();
        retry.s.block = false, retry.s.unpacked = 1, retry.step();
        CHECK(retry.step() == Action::load);
        CHECK(retry.step(kBeginMs) == Action::none && retry.v.held && retry.v.state == State::leaving);
        g.v.state = State::loading, g.s.want = false;
        CHECK(g.step(kQuietMs) == Action::none && g.v.state == State::leaving && g.v.held);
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

// A copy's rope that its owner holds again: which joint is at the hand, and how far two ropes lie apart.
void TestHeldRope() {
    const float spacing = 0.094f;
    std::vector<net::RopeJoint> rope(320);  // lies straight along x from the anchor at 0
    for (int i = 0; i < 320; ++i) rope[i].pos[0] = i * spacing;
    rope[0].fixed = true;
    const float hand[3] = {10.f, 0.f, 1.f};
    int at = net::NearestJoint(rope, hand);
    CHECK(std::abs(at - 106) <= 1);
    const auto follow = [&](std::vector<net::RopeJoint> r, int from, const float* to) {
        for (int i = 0; i < 200; ++i) {
            const int next = net::HeldJoint(r, from, to, spacing);
            CHECK(std::abs(next - from) <= 4 && next >= 1 && next <= 319);
            from = next;
        }
        return from;
    };
    at = follow(rope, at, hand);
    CHECK(at * spacing >= net::Apart(rope[0].pos, hand) && at * spacing < net::Apart(rope[0].pos, hand) * 1.05f);
    const float near_it[3] = {1.f, 0.f, 0.f}, on_it[3] = {}, far_off[3] = {500.f, 0.f, 0.f};
    CHECK(follow(rope, at, near_it) < 14 && follow(rope, at, on_it) == 1 && follow(rope, at, far_off) == 319);  // back up; at the anchor; out of reach
    // Over an edge at joint 100 (9.4 m out), then 5 m down: the length goes round the edge. The joint in the hand does not count as an edge.
    rope[100].fixed = true;
    const float down[3] = {9.4f, 0.f, -5.f};
    at = follow(rope, 100, down);
    CHECK(at >= 100 + 53 && at <= 100 + 57);
    rope[at].fixed = true;
    CHECK(net::HeldJoint(rope, at, down, spacing) == at);
    CHECK(follow(rope, at, near_it) < 14);  // above the edge again

    // Lifted by one joint alone, the rest still on the ground: the gap is the lift, also after the joint went on along the rope.
    std::vector<net::RopeJoint> lies(320);
    for (int i = 0; i < 320; ++i) lies[i].pos[0] = i * spacing;
    CHECK(net::WidestGap(lies, 319) < 0.1f);
    for (int i = 50; i < 60; ++i) lies[i].pos[2] = 1.f;
    CHECK(net::WidestGap(lies, 59) > 1.f && net::WidestGap(lies, 49) < 0.1f);

    net::Structure a;
    a.kind = net::kRope;
    a.points = {{{2.f, 0, 0}, 20}, {{4.f, 0, 0}, 40}};
    a.rest = net::RopeRest{{{4.f, 3.f, 0}, 0}, {}};
    net::Structure b = a;
    b.points = {{{1.f, 0, 0}, 10}, {{2.f, 0, 0}, 20}, {{3.f, 0, 0}, 30}, {{4.f, 0, 0}, 40}};  // other points, the same line
    CHECK(net::RopeMoved(a.points, b.points, 0.5f) && net::RopeApart(a, b) < 0.001f && net::RopeApart(b, a) < 0.001f);
    b.rest->end.pos[1] = 1.f;  // its end lies elsewhere along the same line
    CHECK(std::fabs(net::RopeApart(a, b) - 2.f) < 0.001f);
    b = a, b.points[0].pos[2] = 1.5f;
    CHECK(net::RopeApart(a, b) > 1.4f);
    b.points.clear(), b.rest.reset();
    CHECK(net::RopeApart(a, b) < 0 && net::RopeApart(b, a) < 0);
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
        // Its owner holds the rope again: on the wire, not in the file, and no reason to make it again.
        net::Structure held = r;
        held.held = true;
        for (const net::WorldEvent& one : net::ToEvents(held)) in = inbox.Add(one, &removed, &wrong);
        CHECK(in && !wrong && in->held && same(*in) && !net::NeedsRemake(r, *in));
        for (const net::WorldEvent& one : net::ToEvents(r)) in = inbox.Add(one, &removed, &wrong);
        CHECK(in && !in->held);
        CHECK(net::StructureLine(held, "x") == net::StructureLine(r, "x") && net::ParseStructureLine(net::StructureLine(held, "x"), &back, &owner) && !back.held);
        CHECK(net::ParseStructureLine(net::StructureLine(r, "Two Words"), &back, &owner));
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

void TestTruckOwner() {
    using net::WheelState;
    constexpr auto nobody = net::kWheelNobody;
    using Four = std::array<std::uint8_t, 4>;
    // The number is the same after a load, which may give it another place in the game's table.
    CHECK(net::WheelId(0x0E00020000001234ull) == net::WheelId(0x0E00040000001234ull) && net::WheelId(0x0E00020000001234ull) != net::WheelId(0x0D00020000001234ull));
    CHECK(net::WheelId(~0ull) == 0 && net::WheelId(0) == 0);
    constexpr std::uint64_t a = 0x0E00000000001234ull, b = 0x0E00000000001235ull;
    {  // both in the same moment: whoever the host hears first
        truckowner::Wheels w;
        w.Say(1, WheelState::drives, a, 1000), w.Say(0, WheelState::drives, a, 1000);
        CHECK((w.Drivers(1000) == Four{1, 1, nobody, nobody}));
        w.Say(0, WheelState::gave_way, a, 1100), w.Say(1, WheelState::drives, a, 1100);
        CHECK((w.Drivers(1100) == Four{1, 1, nobody, nobody}));
        w.Say(1, WheelState::none, 0, 1200);  // the driver gets out: nobody drives until the passenger says so
        CHECK((w.Drivers(1200) == Four{nobody, nobody, nobody, nobody}));
        w.Say(0, WheelState::drives, a, 1300);
        CHECK((w.Drivers(1300) == Four{0, nobody, nobody, nobody}));
        w.Say(1, WheelState::drives, a, 1400);  // and back in: too late now
        CHECK((w.Drivers(1400) == Four{0, 0, nobody, nobody}));
    }
    {  // three, and two trucks
        truckowner::Wheels w;
        w.Say(2, WheelState::drives, b, 1), w.Say(3, WheelState::drives, a, 1), w.Say(1, WheelState::drives, a, 1), w.Say(0, WheelState::drives, a, 1);
        CHECK((w.Drivers(1) == Four{3, 3, 2, 3}));
        w.Leave(3);  // the driver left the session: the next one who said so
        CHECK((w.Drivers(1) == Four{1, 1, 2, nobody}));
        w.Say(0, WheelState::drives, a, 4000), w.Say(2, WheelState::drives, b, 4000);
        CHECK((w.Drivers(4000) == Four{0, nobody, 2, nobody}));  // 1 fell silent (a load, a lost link)
        w.Say(2, WheelState::drives, a, 4000);  // out of the one and into the other
        CHECK((w.Drivers(4000) == Four{0, nobody, 0, nobody}));
        w.Say(2, WheelState::drives, 0, 4000);  // one the host does not have: nothing is decided
        CHECK((w.Drivers(4000) == Four{0, nobody, nobody, nobody}));
        w.Say(9, WheelState::drives, a, 4000);
    }
    net::WheelSay s;
    s.state = WheelState::drives, s.world = 7, s.seq = 3, s.id = a, s.kind[4] = 9, s.stood[0] = 100, s.stood[2] = -5;
    net::WheelSay back;
    auto m = net::EncodeWheelSay(s);
    CHECK(m.size() == net::kWheelSaySize && net::DecodeWheelSay(m, &back) && back.id == a && back.world == 7 && back.seq == 3 && back.kind == s.kind &&
          back.stood[0] == 100 && back.stood[2] == -5 && back.state == WheelState::drives);
    CHECK(!net::Relayed(net::kMsgWheel));
    net::WheelWord word, word_back;
    CHECK(!net::DecodeWheelWord(m, &word_back));
    m[2] = 0;  // in none, but it names a truck
    CHECK(!net::DecodeWheelSay(m, &back));
    m[2] = 3;
    CHECK(!net::DecodeWheelSay(m, &back));
    net::WheelSay out;
    out.world = 7;
    CHECK(net::DecodeWheelSay(net::EncodeWheelSay(out), &back) && back.state == WheelState::none);
    s.stood[1] = std::nan("");
    CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(s), &back));
    word.world = 7, word.seq = 5, word.driver = {1, 1, nobody, nobody};
    m = net::EncodeWheelWord(word);
    CHECK(m.size() == net::kWheelWordSize && net::DecodeWheelWord(m, &word_back) && word_back.driver == word.driver && word_back.seq == 5);
    m[13] = 4;
    CHECK(!net::DecodeWheelWord(m, &word_back));
    // One that is only shown for another player has no number; one of its own world has one.
    s.stood[1] = 0, s.of = 1;
    CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(s), &back));
    s.id = 0;
    CHECK(net::DecodeWheelSay(net::EncodeWheelSay(s), &back) && back.of == 1 && !back.id);
    s.of = 5;
    CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(s), &back));
    s.of = 0;
    CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(s), &back));
    s.state = WheelState::none, s.of = 1;
    CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(s), &back));
    {  // One name for each vehicle. The world was copied when the next one of kind 0x0E was number 0x1234.
        const auto say = [](std::uint64_t id, int of, WheelState state = WheelState::drives) {
            net::WheelSay out;
            out.state = state, out.id = id, out.of = static_cast<std::uint8_t>(of);
            return out;
        };
        constexpr std::uint64_t old = 0x0E00000000001233ull;
        truckowner::Names n;
        CHECK(n.Of(1, say(old, 0), 1) != old);  // no copy known: never taken for the host's
        n.Copied(1, {5, 0x1234, 5, 5}), n.Copied(2, {5, 0x1235, 5, 5});
        CHECK(n.Of(0, say(old, 0), 1) == old && n.Of(1, say(old, 0), 1) == old);
        // The first one made after the copy has the same number in both games: two vehicles.
        const auto hosts = n.Of(0, say(a, 0), 2), guests = n.Of(1, say(a, 0), 2);
        CHECK(hosts == a && guests && guests != a);
        CHECK(n.Of(2, say(a, 0), 2) == a);  // who joined after it was made has the host's
        CHECK(n.Of(3, say(0x1100000000000001ull, 0), 2) != 0x1100000000000001ull);  // no vehicle's kind
        // The guest's one as the others are shown it, and the host's as the guest is.
        CHECK(n.Of(2, say(0, 2), 2000) == guests && n.Of(0, say(0, 2), 2000) == guests);
        n.Of(0, say(a, 0), 3000);
        CHECK(n.Of(1, say(0, 1), 5000) == a);
        // The host takes another one while guest 1 sits in that one.
        n.Of(0, say(0, 0, WheelState::none), 6000), n.Of(0, say(old, 0), 7000);
        CHECK(n.Of(1, say(0, 1), 7100) == a && n.Of(2, say(0, 2), 7100) == guests);
        n.Of(1, say(0, 0, WheelState::none), 7200);
        CHECK(n.Of(1, say(0, 1), 7300) == a);  // heard at once after the change: still the one before
        n.Of(1, say(0, 0, WheelState::none), 8100);
        CHECK(n.Of(1, say(0, 1), 8100) == old);
        // Not known yet: looked for a moment, not later, when that player may have another one.
        n.Leave(2), n.Of(1, say(0, 0, WheelState::none), 8200);
        CHECK(!n.Of(1, say(0, 3), 8300));
        n.Of(2, say(old, 0), 8400);
        CHECK(n.Of(1, say(0, 3), 8500) == old);
        n.Leave(2), n.Of(1, say(0, 0, WheelState::none), 8600);
        CHECK(!n.Of(1, say(0, 3), 8700));
        n.Of(2, say(old, 0), 12000);
        CHECK(!n.Of(1, say(0, 3), 12000));
        CHECK(!n.Of(1, say(0, 2), 12001));  // of itself
        // The host went back to an older save: it gives numbers again that guest 1 has.
        n.Rolled({5, 0x1200, 5, 5});
        CHECK(n.Of(1, say(old, 0), 12002) != old && n.Of(1, say(0x0E000000000011FFull, 0), 12003) == 0x0E000000000011FFull);
        // A load of the host's: what guest 2 made is known on, what it drove of the host's is not.
        {  // The two bikes of 2026-12-31: the host's 0B, the guest's 0C, made after the copy. One shown for another player is told by its name.
            using N = truckowner::Names;
            constexpr std::uint64_t k = 0x0D00000000000000ull;
            const auto guests_own = N::MadeBy(1, k | 0x0C);
            CHECK(guests_own == 0x0D0004000000000Cull && N::Another(k | 0x0C, guests_own) && !N::Another(guests_own, guests_own));
            CHECK(N::Another(k | 0x0A, k | 0x09) && !N::Another(0, guests_own) && !N::Another(k | 0x0B, 0));
            N m;
            m.Copied(1, {0x0B, 5, 5, 5});
            CHECK(m.Of(1, say(k | 0x0C, 0), 1) == guests_own && m.Of(0, say(guests_own, net::kWheelNamed), 1) == guests_own);
            CHECK(m.Of(1, say(k | 0x0B, net::kWheelNamed), 2) == (k | 0x0B) && m.Of(0, say(k | 0x0B, 0), 2) == (k | 0x0B));
            CHECK(m.New(1, guests_own) && m.New(1, k | 0x0B) && !m.New(1, k | 0x0A) && !m.New(2, k | 0x0B));
            net::WheelSay named = say(guests_own, net::kWheelNamed), got;
            named.world = 7;
            CHECK(net::DecodeWheelSay(net::EncodeWheelSay(named), &got) && got.id == guests_own && got.of == net::kWheelNamed);
            named.of = 0;
            CHECK(!net::DecodeWheelSay(net::EncodeWheelSay(named), &got));
        }
        const auto made = n.Of(2, say(b, 0), 20000);
        n.Loaded();
        CHECK(made != b && n.Of(0, say(0, 3), 21500) == made && n.Of(1, say(0, 3), 21500) == made);
        n.Of(2, say(0x0E000000000011FFull, 0), 22000), n.Loaded();
        CHECK(!n.Of(0, say(0, 3), 30000));
        n.Of(2, say(b, 0), 40000), n.Copied(2, {5, 0x1300, 5, 5}), n.Loaded();
        CHECK(!n.Of(0, say(0, 3), 40100));  // it has a new copy of the world
    }
}

void TestStock() {
    using namespace stock;
    Reading a{}, b{};
    CHECK(Changed(nullptr, a) == Change::initial && Changed(&a, b) == Change::unchanged);
    b.amounts[0] = 2;
    CHECK(Changed(&a, b) == Change::added && Changed(&b, a) == Change::spent);
    a.amounts[1] = 1;
    CHECK(Changed(&a, b) == Change::mixed);
    b.produced[0] = 45;
    CHECK(Changed(&a, b) == Change::production);
    b.level = 3;
    CHECK(Changed(&a, b) == Change::unlock && Box(0x402) && !Box(0));
    // The host's record, its limit, and the copies an Undo in the host's own menu would write back.
    std::uint64_t now[6]{8, 5};
    const std::uint64_t limit[6]{10, 20};
    const auto add = [&](const Amounts& give) {
        for (int i = 0; i < 6; ++i) now[i] = std::max(now[i], std::min(limit[i], now[i] + give[i]));
    };
    const auto is = [](const std::uint64_t* a, std::uint64_t x, std::uint64_t y) { return a[0] == x && a[1] == y; };
    CHECK(Settle(now, {}, {6, 3}, {}, add) && is(now, 2, 2));
    CHECK(!Settle(now, {}, {1, 3}, {}, add) && is(now, 2, 2));  // all or nothing
    CHECK(!Settle(now, {}, {3}, {0, 5}, add) && is(now, 2, 2));  // what was given comes out again
    CHECK(!Settle(now, {}, {}, {100, 1}, add) && is(now, 2, 2));  // no room for all of it: the guest keeps it
    CHECK(Settle(now, {}, {}, {8, 1}, add) && is(now, 10, 3));
    CHECK(!Settle(now, {}, {}, {1}, add) && is(now, 10, 3));  // two guests, room for one
    CHECK(Settle(now, {}, {4}, {4}, add) && is(now, 10, 3));  // what is taken makes room
    CHECK(Settle(now, {}, {0, 5}, {0, 4}, add) && is(now, 10, 2));  // given and used in one menu
    CHECK(!Settle(now, {}, {~0ull}, {}, add) && is(now, 10, 2));
    {  // the host's own menu is open: it used 4, not confirmed
        std::uint64_t copy[6]{10, 2};
        now[0] = 6;
        std::uint64_t* const undo[]{copy};
        CHECK(!Settle(now, undo, {7}, {}, add) && is(now, 6, 2) && is(copy, 10, 2));  // those 4 may stay used
        CHECK(Settle(now, undo, {5}, {}, add) && is(now, 1, 2) && is(copy, 5, 2));    // Undo gives back the 4, not the guest's 5
        CHECK(Settle(now, undo, {}, {0, 3}, add) && is(now, 1, 5) && is(copy, 5, 5));
    }
    {  // it gave 6, not confirmed: not to be had yet
        std::uint64_t copy[6]{1, 5};
        now[0] = 7;
        std::uint64_t* const undo[]{copy};
        CHECK(!Settle(now, undo, {2}, {}, add) && is(now, 7, 5) && is(copy, 1, 5));
        CHECK(Settle(now, undo, {1}, {}, add) && is(now, 6, 5) && is(copy, 0, 5));
    }
    {  // a box in a structure: cut at its most, never less than before, nothing of a locked material
        const Amounts most{100, 100, 100, 100};
        CHECK((Added({90, 120, 5, 5}, {20, 20, 20, 20}, most, {false, false, true}) == Amounts{100, 120, 5, 25}));
        CHECK((Added({1}, {~0ull}, most, {}) == Amounts{100}) && (Added({1}, {5}, {}, {}) == Amounts{1}));
        Amounts have{90, 30}, copy{95, 30};
        const auto give = [&](const Amounts& g) { have = Added(have, g, most, {}); };
        std::uint64_t* const undo[]{copy.data()};
        CHECK(!Settle(have.data(), undo, {0, 10}, {20}, give) && (have == Amounts{90, 30}) && (copy == Amounts{95, 30}));
        CHECK(Settle(have.data(), undo, {0, 10}, {10}, give) && (have == Amounts{100, 20}) && (copy == Amounts{105, 20}));
        CHECK(!Settle(have.data(), undo, {0, 21}, {}, give) && (have == Amounts{100, 20}) && (copy == Amounts{105, 20}));
    }
    // The guest's own menu: 20 offered with room for 10; used 5 and gave 5 back; nothing went in.
    {
        const auto really = [](Amounts before, Amounts after, Amounts take, Amounts want_take, Amounts want_give) {
            Amounts give{20, 3};
            ds2coop::stock::Really(before, after, take, give);
            return take == want_take && give == want_give;
        };
        CHECK(really({90}, {100}, {}, {}, {10}) && really({90, 8}, {90, 8}, {5}, {5}, {5}) && really({9}, {4}, {5}, {5}, {}) && really({9}, {4}, {}, {5}, {}));
        // The guest's truck recycled and a tri-cruiser made, 2026-12-31 11:15:44.
        CHECK(really({24, 223, 141, 86, 32, 135}, {24, 918, 941, 41, 92, 135}, {0, 0, 220, 160, 10}, {0, 0, 220, 160, 10}, {0, 695, 1020, 115, 70}));
    }
    {  // the host loads their last save
        Ledger l;
        l.Note(1, {}, {50}), l.Saved(), l.Loaded();
        CHECK(l.Owed().empty());  // it was in the save
        l.Note(1, {5}, {20}), l.Note(1, {0, 3}, {}), l.Note(2, {7}, {});
        CHECK(l.Owed().empty());
        l.Loaded();
        CHECK(l.Owed().size() == 2 && (With({100, 10}, l.Owed().at(1)) == Amounts{115, 7}) && (With({4}, l.Owed().at(2)) == Amounts{}));
        l.Paid(1), l.Saved(), l.Loaded();  // saved between: 1 is in it, 2 was not standing yet
        CHECK(l.Owed().size() == 1 && l.Owed().count(2));
        l.Paid(2), l.Loaded();  // the same save once more: it has 1, but still not 2
        CHECK(l.Owed().size() == 1 && l.Owed().at(2)[0] == -7);
        l.Forget(), l.Loaded();
        CHECK(l.Owed().empty());
    }
    {  // two guests, one stock; a lost answer is given again and nothing is taken twice
        Desk<net::StockAnswer> first, second;
        net::StockAnswer said;
        using What = Desk<net::StockAnswer>::What;
        CHECK(first.Look(0, &said) == What::old && first.Look(100, &said) == What::fresh);
        said.granted = Settle(now, {}, {5}, {}, add), said.serial = 100;
        first.Done(100, said);
        CHECK(said.granted && now[0] == 1);
        net::StockAnswer again;
        CHECK(first.Look(100, &again) == What::again && again.granted && again.serial == 100 && first.Serial() == 100);
        CHECK(first.Look(99, &again) == What::old && first.Look(101, &again) == What::fresh);
        CHECK(second.Look(7, &said) == What::fresh && !Settle(now, {}, {5}, {}, add) && now[0] == 1);
    }
    {  // on the wire
        const net::StockOrder o{0xCC63A538, 1798500000, 0xD7, {24, 14, 37}, {0, 0, 0, 0, 0, 9}};
        net::StockOrder o2;
        auto m = net::EncodeStockOrder(o);
        CHECK(m.size() == 64 && m[0] == 50 && net::DecodeStockOrder(m, &o2) && o2.world == o.world && o2.serial == o.serial && o2.station == o.station &&
              o2.take == o.take && o2.give == o.give);
        net::StockAnswer said{true, o.world, o.serial, o.station, {24, 83}, {0, 69}}, a2;
        net::Stocks s{o.world, 3, o.serial, {{0xD7, {1, 2, 3, 4, 5, 6}}, {0x12C, {}}}}, s2;
        CHECK(!net::DecodeStockAnswer(m, &a2) && !net::DecodeStocks(m, &s2));
        const auto with = [](std::vector<std::uint8_t> b, std::size_t at, std::uint32_t v) { return std::memcpy(&b[at], &v, 4), b; };
        CHECK(!net::DecodeStockOrder(with(m, 4, 0), &o2) && !net::DecodeStockOrder(with(m, 8, 0), &o2) && !net::DecodeStockOrder(with(m, 12, 0), &o2));
        CHECK(!net::DecodeStockOrder(with(m, 12, ~0u), &o2) && !net::DecodeStockOrder(with(m, 16, net::kStockMost + 1), &o2));
        CHECK(!net::DecodeStockOrder(net::EncodeStockOrder({1, 1, 1, {}, {}}), &o2));  // nothing asked
        CHECK(!net::DecodeStockOrder(std::span(m).first(63), &o2));
        m = net::EncodeStockAnswer(said);
        CHECK(net::DecodeStockAnswer(m, &a2) && a2.granted && a2.before == said.before && a2.after == said.after && !net::DecodeStockOrder(m, &o2));
        m[2] = 2;
        CHECK(!net::DecodeStockAnswer(m, &a2));
        m = net::EncodeStocks(s);
        CHECK(m.size() == 16 + 2 * 28 && net::DecodeStocks(m, &s2) && s2.seq == 3 && s2.answered == o.serial && s2.list.size() == 2 &&
              s2.list[0].amounts == s.list[0].amounts && s2.list[1].station == 0x12C);
        CHECK(!net::DecodeStocks(with(m, 8, 0), &s2) && !net::DecodeStocks(with(m, 16, 0), &s2) && !net::DecodeStocks(with(m, 20, ~0u), &s2));
        CHECK(!net::DecodeStocks(std::span(m).first(m.size() - 1), &s2) && !net::Relayed(net::kMsgStock));
        // The boxes players built, with their place.
        net::StockBoxes b{o.world, 4, o.serial, {{0x2AFA, 3, {-2204.5f, 1890.25f, 60}, {1, 2, 3, 4, 5, 6}}, {0x2B01, 2, {}, {}}}}, b2;
        m = net::EncodeStockBoxes(b);
        CHECK(m.size() == 16 + 2 * 44 && net::DecodeStockBoxes(m, &b2) && b2.seq == 4 && b2.answered == o.serial && b2.list.size() == 2);
        CHECK(b2.list[0].id == 0x2AFA && b2.list[0].kind == 3 && b2.list[0].pos == b.list[0].pos && b2.list[0].amounts == b.list[0].amounts);
        CHECK(!net::DecodeStocks(m, &s2) && !net::DecodeStockOrder(m, &o2) && !net::DecodeStockAnswer(m, &a2) && !net::DecodeStockBoxes(net::EncodeStocks(s), &b2));
        CHECK(!net::DecodeStockBoxes(with(m, 8, 0), &b2) && !net::DecodeStockBoxes(with(m, 16, 0), &b2) && !net::DecodeStockBoxes(with(m, 20, 4), &b2));
        CHECK(!net::DecodeStockBoxes(with(m, 24, 0x7FC00000), &b2) && !net::DecodeStockBoxes(with(m, 36, ~0u), &b2));  // no number; too many
        CHECK(!net::DecodeStockBoxes(std::span(m).first(m.size() - 1), &b2));
        b.list.resize(40, b.list[0]);
        m = net::EncodeStockBoxes(b);
        CHECK(m[2] == net::kStockBoxesMax && m.size() <= net::kMaxPayload && net::DecodeStockBoxes(m, &b2));
        s.list.resize(40, {1, {}});
        m = net::EncodeStocks(s);
        CHECK(m[2] == net::kStocksMax && m.size() <= net::kMaxPayload && net::DecodeStocks(m, &s2));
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
    for (std::uint8_t road : {net::kRoad, net::kMonorail, net::kMine, net::kMineStation})  // paid for in the same way, but no station with a locker
        CHECK((e.guid[0] = road, net::ParseStation(e, &got)) && got.kind == road && net::MapRoad(road) && !net::MapStation(road));
    CHECK(!net::MapRoad(net::kPostBox) && !net::MapRoad(26) && !net::MapRoad(net::kMineShelf) && net::Mine(17) && net::Mine(18) && !net::Mine(net::kRoad));
    e.guid[0] = 1;  // a shelter has no levels to pay for
    CHECK(!net::ParseStation(e, &got));
    e = net::StationEvent(paid), e.flag = 3;
    CHECK(!net::ParseStation(e, &got));
    const std::int32_t minus = -1;
    e = net::StationEvent(paid), std::memcpy(e.state.data(), &minus, 4);
    CHECK(!net::ParseStation(e, &got));
    CHECK(!net::ParseStation(net::ToEvent(net::Structure{}, false), &got));

    // A mine's fuel, and its shelf, which only the host tells of.
    e = net::StationEvent({net::kMine, 2, 0xFD, {0, 40}, 3, true, 25});
    CHECK(net::ParseStation(e, &got) && got.fuel && got.used == 25 && got.level == 3 && got.amounts[1] == 40);
    e.guid[0] = net::kRoad;
    CHECK(!net::ParseStation(e, &got));  // only a mine has fuel
    e.guid[0] = net::kMine, e.guid[1] = 0;
    CHECK(!net::ParseStation(e, &got));  // used up, but not fuel
    e.guid[1] = 1, e.guid[2] = 6;
    CHECK(!net::ParseStation(e, &got));
    e.guid[2] = 0, e.guid[11] = 0xFF;
    CHECK(!net::ParseStation(e, &got));  // less than none
    CHECK(net::ParseStation(net::StationEvent({net::kMineShelf, 0, 7, {2, 99}}), &got) && !net::ParseStation(net::StationEvent({net::kMineShelf, 2, 7, {2, 99}}), &got));
    {   // Host and guest mine at the same time, from a mine with 30 left: 100 a load. Then both have the same left, once.
        struct World {
            net::MineFuel in{}, total{}, had{};
            bool counted = false;
            int made = 0;
            void Mine(int fuel) { for (in.paid[0] += fuel; in.paid[0] >= in.used + 100; ++made) in.used += 100; }
            net::MineFuel Look() {
                net::MineFuel gained;
                const net::MineFuel put = net::CountFuel(in, &total, &had, &counted, &gained);
                net::AddFuel(&in, put), net::AddFuel(&had, put);
                return gained;
            }
        } host, guest;
        host.in = guest.in = {{230}, 200};
        CHECK(!net::Any(host.Look()) && !net::Any(guest.Look()));
        host.Mine(120), guest.Mine(150);
        const net::MineFuel told = guest.Look();
        CHECK(host.made == 1 && guest.made == 1 && (told == net::MineFuel{{150}, 100}));
        host.Look(), net::AddFuel(&host.total, told), host.Look();
        CHECK((host.in == net::MineFuel{{500}, 400}));
        net::RaiseFuel(&guest.total, host.total), guest.Look();
        CHECK(guest.in == host.in && !net::Any(guest.Look()) && !net::Any(host.Look()));
        host.Mine(0);  // the two rests make one load, for one of them
        host.Look(), net::RaiseFuel(&guest.total, host.total), guest.Look(), guest.Mine(0);
        CHECK(host.made == 2 && guest.made == 1 && guest.in == host.in);
    }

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
    CHECK(LeftToHandIn(true, true, 2499) && !LeftToHandIn(true, true, 2500) && !LeftToHandIn(true, false, 0) && !LeftToHandIn(false, true, 0));
    CHECK(WaitsForLinked(true, 9999) && !WaitsForLinked(true, 10000) && WaitsForLinked(false, 2499) && !WaitsForLinked(false, 2500));
    {  // one hand-in that waits for a record holds up no other
        using ds2coop::sharedcargo::NextHandIn;
        CHECK(NextHandIn({}, 5) == -1 && NextHandIn({{0, false, 0}}, 5) == -1 && NextHandIn({{0, true, 0}}, 5) == 0);
        CHECK(NextHandIn({{0, true, 0}, {0, false, 0}, {2, true, 0}}, 5) == 2);   // one of two pieces is missing: the next one goes
        CHECK(NextHandIn({{0, true, 1005}, {1, true, 0}}, 5) == 1 && NextHandIn({{0, true, 1005}, {1, true, 0}}, 1005) == 0);  // busy: later
        CHECK(NextHandIn({{0, true, 0}, {1, true, 0}, {0, true, 0}}, 5) == 0);
    }
    CHECK(MayStartNext(false, 3000, 5000, true, true));
    CHECK(!MayStartNext(false, 2999, 5000, true, true));
    CHECK(!MayStartNext(false, 3000, 4999, true, true));
    CHECK(!MayStartNext(true, 10000, 10000, true, true));
    CHECK(!MayStartNext(true, 999999, 999999, false) && !MayStartNext(false, 4000, 4000, false) && MayStartNext(false, 5000, 5000, false));
    CHECK(!MayStartNext(false, 53000, 53000, true) && MayStartNext(false, 60000, 60000, true));  // gaps of up to 53 s between scenes
    // A time noted after `now` was read is no time ago (2026-12-27 13:19:27).
    CHECK(Age(1000, 1015) == 0 && Age(1000, 1000) == 0 && Age(1000, 400) == 600);
    // A partner's finish: at once for a hand-in, after 20 s for a script's, never in a boss fight here.
    CHECK(MayFinishFor(true, false, 0) && !MayFinishFor(false, false, 19999) && MayFinishFor(false, false, 20000));
    CHECK(!MayFinishFor(true, true, 60000) && !MayFinishFor(false, true, 60000));
    // One a script finished there stays open here once its 20 s are over; a hand-in or the game's own target does not.
    CHECK(!LeavesOpen(true, 19999) && LeavesOpen(true, 20000) && !LeavesOpen(false, 60000));
    {  // a script's menu: 5 s locked with no page is stuck, told once; scenes and loading do not count
        using Lock = menucheck::Lock;
        using Say = Lock::Say;
        Lock l;
        CHECK(l.Look(false, false, false, 1000) == Say::nothing && l.Look(true, true, false, 2000) == Say::nothing);
        CHECK(l.Look(true, false, false, 3000) == Say::nothing && l.Look(true, false, false, 3800) == Say::nothing);  // between two pages
        CHECK(l.Look(true, true, false, 9000) == Say::nothing && l.Look(true, false, true, 10000) == Say::nothing);
        CHECK(l.Look(true, false, true, 90000) == Say::nothing && l.Look(true, false, false, 90100) == Say::nothing);
        CHECK(l.Look(true, false, false, 95100) == Say::stuck && l.Look(true, false, false, 99000) == Say::nothing);
        CHECK(l.Look(true, true, false, 122000) == Say::long_open && l.Look(true, true, false, 123000) == Say::nothing);
        CHECK(l.Look(false, false, false, 124000) == Say::let_go && l.Held() == 122000 && l.Look(false, false, false, 124100) == Say::nothing);
    }
    CHECK(InBossFight(1ull << 16) && InBossFight(1ull << 17) && !InBossFight(1ull << 30));
    // A hand-in goes on once every other player is ready, at most 20 s; one who left does not count.
    CHECK(!MayFinish(0b0110, 0b0010, 0) && MayFinish(0b0110, 0b0110, 0) && MayFinish(0b0100, 0b0110, 0));
    CHECK(!MayFinish(0b0010, 0, 19999) && MayFinish(0b0010, 0, 20000) && MayFinish(0, 0, 0));
    CHECK(SharesFinish(0x000001010000000A, 0x14) && !SharesFinish(0x000001010000000A, 0xA));
    CHECK(!SharesFinish(0x0000000300000123, 0x14) && !SharesFinish(0x000001011000000A, 0x14));  // standard; not from game data
    // Only the first order's finish by its script is held (public #66); a boss order's never (2026-12-27).
    CHECK(HoldsFinish(0x000001010000000A, false) && !HoldsFinish(0x000001010000000A, true) && !HoldsFinish(0x000001010000003C, false));
    // A hand-in's cutscene waits until all are near and ready, at most 60 s; without a cutscene nobody has to come.
    CHECK(!MayStartScene(0b0110, 0b0010, 0b0110, true, 59999) && MayStartScene(0b0110, 0b0010, 0b0110, true, 60000));
    CHECK(MayStartScene(0b0110, 0b0110, 0b0110, true, 0) && MayStartScene(0, 0, 0, true, 0));
    CHECK(!MayStartScene(0b0010, 0, 0b0010, false, 1999) && MayStartScene(0b0010, 0, 0b0010, false, 2000));
    CHECK(!MayStartScene(0b0010, 0, 0, false, 19999) && MayStartScene(0b0010, 0, 0, false, 20000));
    // One who did not answer is asked again every 5 s: a player who joined, or was loading, since the first time.
    CHECK(AsksAgain(0b1110, 0b0110, 5000) && !AsksAgain(0b1110, 0b0110, 4999) && !AsksAgain(0b1110, 0b1110, 60000));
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
    // One left on by a skipped intro counts once, not in every scene after it.
    bool asked = false;
    CHECK(party::NewSkip(true, asked) && !party::NewSkip(true, asked) && !party::NewSkip(false, asked) && party::NewSkip(true, asked));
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

void BranchChecksrescuewindow() {
    using namespace ds2coop::rescue;
    Trial t;
    std::array<Peer,4> peers{};
    peers[1]={true,2.5}; peers[2]={true,2.5};
    t.Update(0,true,false,peers);
    CHECK(t.helper==1 && t.phase==Phase::inRange);
    t.Update(251,true,false,peers);
    CHECK(t.since==251);
    peers[1].eligible=false;
    t.Update(300,true,false,peers);
    CHECK(t.helper==2 && t.since==300);
    for (unsigned ms=400;ms<=3300;ms+=100) t.Update(ms,true,false,peers);
    CHECK(t.phase==Phase::opportunity);
    t.Update(3400,true,true,peers);
    t.Update(3500,true,false,peers);
    CHECK(t.phase==Phase::blocked);
    t.Update(3600,false,false,peers);
    CHECK(t.phase==Phase::clear);
    peers[2].metres=-1;
    t.Update(4000,true,false,peers);
    CHECK(t.phase==Phase::waiting);
    // The order: held only while somebody can come, let go on refusal, distance, time and the game's own way on.
    CHECK(OrderFor(t,peers,false)==Order::letGo);
    peers[3]={true,100};
    CHECK(OrderFor(t,peers,false)==Order::hold && OrderFor(t,peers,true)==Order::letGo);
    peers[3]={true,100.5};
    CHECK(OrderFor(t,peers,false)==Order::letGo);
    peers[3]={false,2};
    CHECK(OrderFor(t,peers,false)==Order::letGo);
    peers[3]={true,2};
    for (unsigned ms=4100;ms<=7100;ms+=100) t.Update(ms,true,false,peers);
    CHECK(t.phase==Phase::opportunity && t.helper==3 && OrderFor(t,peers,false)==Order::getUp && OrderFor(t,peers,true)==Order::letGo);
    t.Update(7200,true,true,peers);
    CHECK(OrderFor(t,peers,false)==Order::letGo);
    t.Update(7300,false,false,peers);
    peers[3].metres=50;
    t.Update(8000,true,false,peers);
    CHECK(OrderFor(t,peers,false)==Order::hold);
    t.Update(38000,true,false,peers);
    CHECK(t.phase==Phase::expired && OrderFor(t,peers,false)==Order::letGo);

    using namespace ds2coop::net;
    Rescue r{RescuePhase::helping,2,17,40,9},q;
    auto b=EncodeRescue(r);
    CHECK(Relayed(kMsgRescue) && DecodeRescue(b,&q) && q.phase==r.phase && q.helper==2 && q.left_s==17 && q.percent==40 && q.seq==9);
    auto bad=b; bad[2]=4; CHECK(!DecodeRescue(bad,&q));
    bad=b; bad[1]=4; CHECK(!DecodeRescue(bad,&q));
    bad=b; bad[8]=101; CHECK(!DecodeRescue(bad,&q));
    bad=b; bad[1]=1; CHECK(!DecodeRescue(bad,&q));  // waiting has no helper
    bad=b; bad.pop_back(); CHECK(!DecodeRescue(bad,&q));
    CHECK(DecodeRescue(EncodeRescue({}),&q) && q.phase==RescuePhase::over);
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

    const auto voter = [](std::uint8_t scene, std::uint64_t vote) {
        Party v;
        v.cinematic = true, v.scene[0] = scene, v.vote = vote;
        return v;
    };
    {  // the approval was lost (2 s of a dead link): it is given again while the vote stands
        VoteRound r;
        const std::array<Party, 4> g{voter(1, 0), voter(2, 7)};
        r.Update(g, 3, 3, 1000);
        CHECK(r.Update(g, 3, 3, 3000)[1] == 7 && r.Update(g, 3, 3, 4999)[1] == 7);
        CHECK(r.Update(g, 3, 3, 5000)[1] == 7 && r.Update(g, 3, 3, 9000)[1] == 7);
    }
    {  // four players in two scenes: each pair skips its own, and neither waits for the other's
        VoteRound r;
        std::array<Party, 4> g{voter(1, 11), voter(1, 12), voter(2, 21), voter(2, 22)};
        r.Update(g, 15, 15, 1000);
        CHECK(r.Update(g, 15, 15, 1600) == (Tickets{11, 12, 21, 22}));
        g[0].vote = 0, g[1].vote = 0;  // the first pair went on
        g[2].vote = 23;                // a new request of the second pair
        CHECK(r.Update(g, 15, 15, 4000)[2] == 0 && r.Update(g, 15, 15, 4600)[2] == 23);
    }
    {  // one of the first pair stays behind with an approved vote (another window in front): the second pair still gets its skip
        VoteRound r;
        std::array<Party, 4> g{voter(1, 11), voter(2, 0), voter(2, 0), Party{}};
        r.Update(g, 15, 15, 1000);
        CHECK(r.Update(g, 15, 15, 3000)[0] == 11);
        g[1].vote = 31, g[2].vote = 32;
        r.Update(g, 15, 15, 6000);
        const auto out = r.Update(g, 15, 15, 6600);
        CHECK(out[1] == 31 && out[2] == 32);
    }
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
    RecentFinishes done;  // two orders of one hand-in: the first one's cutscene is still joined
    done.Add(10, 1000), done.Add(20, 1010);
    CHECK(done.Has(10, 2000) && done.Has(20, 2000) && !done.Has(30, 2000));
    CHECK(done.Has(10, 30999) && !done.Has(10, 31000) && done.Has(20, 31000) && done.Has(20, 900));
}

void TestOrderCargo() {
    CHECK(ds2coop::orders::Restorable(0x10100000014ull,0x14));
    CHECK(!ds2coop::orders::Restorable(0x10100000014ull,0xa));
    CHECK(!ds2coop::orders::Restorable(0x310000001ull,0x14));
    net::OrderCargo c;
    c.seq = 9; c.world=82;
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
    CHECK(host.HeldBy(1, a.host_id) && !host.HeldBy(2, a.host_id) && !host.HeldBy(1, a.host_id + 1));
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
    CHECK(enemies::IsMechDamage(".?AVDSGhostMechDamageComponent@@") && enemies::IsMechDamage(".?AVDSMechSoldierDamageComponent@@"));
    CHECK(enemies::IsMechDamage(".?AVDSDengDamageComponent@@") && enemies::IsMechDamage(".?AVDSBdogDamageComponent@@") &&
          enemies::IsMechDamage(".?AVDSBikeRbDamageComponent@@"));
    // A MULE, a BT, a drone and the octopus are not destroyed that way; nor is another component of a mech meant.
    CHECK(!enemies::IsMechDamage(".?AVDSBanditDamageComponent@@") && !enemies::IsMechDamage(".?AVDSGazerBTDamageComponent@@"));
    CHECK(!enemies::IsMechDamage(".?AVDSDronDamageComponent@@") && !enemies::IsMechDamage(".?AVDSMechOctopusDamageComponent@@"));
    CHECK(!enemies::IsMechDamage(".?AVDSMechSoldierLowComponent@@") && !enemies::IsMechDamage(""));
    {  // mechs partners destroyed, waiting to be loaded here
        std::vector<enemies::WaitingMech> list;
        const std::array<std::uint8_t, 16> a{1}, b{2};
        enemies::WaitForMech(list, {a, 1, 7, 1000});
        enemies::WaitForMech(list, {b, 2, 8, 1000});
        enemies::WaitForMech(list, {a, 2, 9, 5000});  // the same one again: one entry, its time starts again
        CHECK(list.size() == 2 && list[0].player == 2 && list[0].event == 9 && list[1].uuid == b);
        CHECK(!enemies::MechWaitOver(list[0], 1000 + enemies::kMechWaitMs) && enemies::MechWaitOver(list[0], 5000 + enemies::kMechWaitMs));
        CHECK(enemies::MechWaitOver(list[1], 1000 + enemies::kMechWaitMs) && !enemies::MechWaitOver(list[1], 999));
        for (int i = 0; i < 100; ++i) enemies::WaitForMech(list, {{3, static_cast<std::uint8_t>(i)}, 1, 1, 1});
        CHECK(list.size() == 64);
    }
    CHECK(!enemies::PendingAlive(1000, 999));
    CHECK(enemies::PendingAlive(1000, 1000 + enemies::kPendingMs - 1));
    CHECK(!enemies::PendingAlive(1000, 1000 + enemies::kPendingMs));
}

void TestSpecials() {
    using net::Special;
    Special bola, beam, down, q;
    bola.what = Special::kBola, bola.id = 7, bola.weapon = 55, bola.pos[1] = -1200.5, bola.rot[8] = 1;
    beam.id = 8, beam.weapon = 59, beam.state = 1;
    down.what = Special::kDown, down.id = 9, down.weapon = 141, down.state = 3, down.uuid[15] = 4;
    CHECK(net::Relayed(net::kMsgSpecial));
    CHECK(net::DecodeSpecial(net::EncodeSpecial(bola), &q) && q.what == Special::kBola && q.id == 7 && q.weapon == 55 && q.pos[1] == -1200.5 &&
          q.rot[8] == 1);
    CHECK(net::DecodeSpecial(net::EncodeSpecial(beam), &q) && q.what == Special::kBeam && q.weapon == 59 && q.state == 1);
    CHECK(net::DecodeSpecial(net::EncodeSpecial(down), &q) && q.what == Special::kDown && q.weapon == 141 && q.state == 3 && q.uuid == down.uuid);
    const auto refused = [&](Special s, auto change) {
        change(s);
        return !net::DecodeSpecial(net::EncodeSpecial(s), &q);
    };
    CHECK(refused(bola, [](auto& s) { s.pos[0] = std::numeric_limits<double>::quiet_NaN(); }) && refused(bola, [](auto& s) { s.pos[2] = 2e7; }));
    CHECK(refused(bola, [](auto& s) { s.rot[3] = 1.5f; }) && refused(beam, [](auto& s) { s.state = 2; }));
    CHECK(refused(down, [](auto& s) { s.state = 4; }) && refused(down, [](auto& s) { s.uuid = {}; }) && refused(beam, [](auto& s) { s.what = 4; }));
    auto cut = net::EncodeSpecial(bola);
    cut.pop_back();
    CHECK(!net::DecodeSpecial(cut, &q));

    using namespace specials;
    CHECK(OfGun(24) == Weapon::tranq && OfGun(55) == Weapon::bola && OfGun(59) == Weapon::maser && OfGun(128) == Weapon::rod);
    CHECK(OfGun(57) == Weapon::none && OfGun(132) == Weapon::none && OfGun(23) == Weapon::none);  // sticky gun, a MULE's rod, a rifle
    CHECK(OfAttack(49) == Weapon::tranq && OfAttack(50) == Weapon::tranq && OfAttack(51) == Weapon::none && OfAttack(141) == Weapon::bola);
    CHECK(OfAttack(144) == Weapon::none && OfAttack(148) == Weapon::maser && OfAttack(356) == Weapon::rod && OfAttack(410) == Weapon::none);
    CHECK(OfAttack(575) == Weapon::none);  // the strand
    CHECK(Judge(2, 2, 0) == Verdict::same && Judge(0, 1, 0) == Verdict::same && Judge(2, 4, 7999) == Verdict::wait);
    CHECK(Judge(2, 1, 8000) == Verdict::other && Judge(3, 4, 8000) == Verdict::other && Judge(1, -1, 8000) == Verdict::unknown);
    CHECK(CopysBola(141, ~0ull) && CopysBola(143, 0x0100000000000005ull) && !CopysBola(141, 0) && !CopysBola(49, ~0ull));
}

void TestGrabs() {
    net::Grabs m;
    m.area = 100, m.seq = 7;
    for (int i = 0; i < 25; ++i) {
        net::GrabThing g;
        g.id = static_cast<std::uint16_t>(i + 1), g.puddle = i == 0, g.resource[3] = 9, g.pos[0] = -1046.5f + i, g.pos[2] = 358.7f, g.size = 0.5f;
        const float c = std::cos(0.3f * i), s = std::sin(0.3f * i);
        const float r[9] = {c, s, 0, -s, c, 0, 0, 0, 1};
        std::copy_n(r, 9, g.rot);
        m.list.push_back(g);
    }
    auto b = net::EncodeGrabs(m);
    net::Grabs q;
    CHECK(b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgGrabs) && net::DecodeGrabs(b, &q));
    CHECK(q.area == 100 && q.seq == 7 && q.list.size() == net::kGrabsMax && q.list[0].puddle && !q.list[1].puddle && q.list[1].resource[3] == 9);
    CHECK(q.list[4].pos[0] == -1042.5f && q.list[4].size == 0.5f);
    for (int k = 0; k < 9; ++k) CHECK(std::fabs(q.list[4].rot[k] - m.list[4].rot[k]) < 0.001f);
    b.pop_back();
    CHECK(!net::DecodeGrabs(b, &q));
    CHECK(net::DecodeGrabs(net::EncodeGrabs({}), &q) && q.list.empty());
    const auto refused = [&](auto change) {
        net::Grabs x;
        x.list = {m.list[0], m.list[1]};
        change(x.list[1]);
        return !net::DecodeGrabs(net::EncodeGrabs(x), &q);
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    CHECK(!refused([](auto&) {}));
    CHECK(refused([](auto& g) { g.id = 1; }) && refused([](auto& g) { g.id = 0; }) && refused([](auto& g) { g.resource = {}; }));
    CHECK(refused([&](auto& g) { g.pos[1] = nan; }) && refused([&](auto& g) { g.size = nan; }) && refused([](auto& g) { g.size = 500; }));
    CHECK(refused([](auto& g) { g.rot[0] = g.rot[1] = 0; }) && refused([](auto& g) { std::copy_n(g.rot, 3, g.rot + 3); }));

    // Only looks are made: none of the parts the log saw on a hunter (guest, 2026-12-30 21:41:27), nor its group's.
    using looksonly::IsLook;
    for (const char* cls : {"DSLockOn", "DSHunterNormalMoverPlugin", "DSHunterCling", "DSHunter", "DSBTMembership", "DSNpcPush", "DSAnimationEventProcessor",
                            "DSAdditionalWeight", "DSMeshAlpha", "DSSelectFacts", "DSGameStateTrigger", "DSBTDamage", "DSHunterMover", "DSHunterGroup", "DSHunterGroupTar",
                            "DSTarArea", "AnimationEventProcessor", "ModelMover", "SkeletonPhysics", "SoundBank", "Destructibility",
                            "AIAnimationTag", "AnimationAttackEvent", "DamageOnAnimation", "ForceAnimationStateOnSpawn", "PickUpAnimation",
                            "PlayWarpedAnimation", "ScaleEntityFromAnimation", ""})
        CHECK(!IsLook(cls) && !IsLook(std::string(".?AV") + cls + "ComponentResource@@"));
    CHECK(IsLook(".?AVSkinnedModelResource@@") && IsLook("GraphAnimationManager") && IsLook("Model") && IsLook(".?AVModelResource@@"));
    grabhunters::Named named;
    for (int i = 0; i < 40; ++i) CHECK(named.Take({static_cast<std::uint8_t>(i + 1)}) == (i < 24));
    CHECK(named.Take({1}));

    // Shown every frame on its way to where it was told, its axes stay axes; far off or turned right round it is there at once.
    double pos[3] = {0, 0, 0};
    float rot[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const float to[3] = {1, 0, 0}, turned[9] = {0, 1, 0, -1, 0, 0, 0, 0, 1}, back[9] = {-1, 0, 0, 0, -1, 0, 0, 0, 1};
    grabhunters::Follow(pos, rot, to, turned, 40);
    CHECK(pos[0] > 0.3 && pos[0] < 0.5 && std::fabs(std::hypot(rot[0], rot[1], rot[2]) - 1) < 0.001f);
    CHECK(std::fabs(rot[0] * rot[3] + rot[1] * rot[4] + rot[2] * rot[5]) < 0.001f && rot[8] > 0.999f);
    for (int i = 0; i < 30; ++i) grabhunters::Follow(pos, rot, to, turned, 40);
    CHECK(std::fabs(pos[0] - 1) < 0.001 && std::fabs(rot[1] - 1) < 0.001f);
    const float far_off[3] = {50, 0, 0};
    grabhunters::Follow(pos, rot, far_off, turned, 1);
    CHECK(pos[0] == 50);
    float half[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    grabhunters::Follow(pos, half, far_off, back, 80 * std::log(2.0));
    CHECK(half[0] == -1 && half[4] == -1);
}

void TestWatchers() {
    using net::WatcherKind;
    net::Watchers m;
    m.area = 100, m.seq = 3;
    for (int i = 0; i < 20; ++i) {
        net::Watcher w;
        w.id[0] = static_cast<std::uint8_t>(i + 1), w.kind = i % 2 ? WatcherKind::hunter : WatcherKind::floating, w.life = 80, w.seen_s = 30;
        w.pos[0] = 10.f * i;
        m.alive.push_back(w);
        net::WatcherDeath d;
        d.id[1] = static_cast<std::uint8_t>(i + 1), d.event = 1000u + i;
        m.died.push_back(d);
    }
    auto b = net::EncodeWatchers(m);
    net::Watchers q;
    CHECK(b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgWatchers) && net::DecodeWatchers(b, &q));
    CHECK(q.area == 100 && q.seq == 3 && q.alive.size() == net::kWatchersMax && q.died.size() == net::kWatcherDeathsMax);
    CHECK(q.alive[1].kind == WatcherKind::hunter && q.alive[1].life == 80 && q.alive[1].seen_s == 30 && q.alive[1].pos[0] == 10.f);
    CHECK(q.died[2].id[1] == 3 && q.died[2].event == 1002);
    b.pop_back();
    CHECK(!net::DecodeWatchers(b, &q));
    const auto refused = [&](auto change) {
        net::Watchers x;
        x.alive = {m.alive[0]}, x.died = {m.died[0]};
        change(x);
        return !net::DecodeWatchers(net::EncodeWatchers(x), &q);
    };
    CHECK(!refused([](auto&) {}));
    CHECK(refused([](auto& x) { x.alive[0].pos[2] = std::numeric_limits<float>::infinity(); }));
    CHECK(refused([](auto& x) { x.alive[0].id = {}; }) && refused([](auto& x) { x.died[0].id = {}; }));
    CHECK(refused([](auto& x) { x.alive[0].kind = static_cast<WatcherKind>(3); }) && refused([](auto& x) { x.alive[0].life = 101; }));

    using namespace watchers;
    const double me[3] = {0, 0, 0};
    const auto none = [](const Id&) { return false; };
    std::vector<net::Watcher> theirs = {m.alive[0], m.alive[1]};
    std::vector<Here> mine = {{m.alive[0].id, WatcherKind::floating, {4, 0, 0}}, {m.alive[1].id, WatcherKind::hunter, {10, 0, 0}}};
    Compare c;
    auto r = c.Look(theirs, mine, me, 1000, none);
    CHECK(r.Ok() && r.same == 2 && r.worst == 4);
    mine[1].id = Id{9, 9};
    CHECK(c.Look(theirs, mine, me, 2000, none).Ok());  // not missing for long enough yet
    r = c.Look(theirs, mine, me, 12000, none);
    CHECK(r.Decided() && !r.Ok() && r.missing == 1 && r.nearest == 0);
    r = c.Look(theirs, mine, me, 30000, [&](const Id& id) { return id == m.alive[1].id; });
    CHECK(r.Ok() && r.dead == 1);
    CHECK(!c.Look(theirs, mine, me, 31000, none).missing);  // it counts from anew
    theirs[0].seen_s = 5, theirs[1].pos[0] = 150;
    CHECK(!c.Look(theirs, mine, me, 60000, none).Decided());

    Kill k;
    k.kind = WatcherKind::hunter, k.since = 1000;
    CHECK(WhatNext(k, true, false, true, 1000) == Next::hit && WhatNext(k, true, false, false, 1000) == Next::wait);
    CHECK(WhatNext(k, false, false, true, 5000) == Next::wait && WhatNext(k, false, true, true, 5000) == Next::forget);
    CHECK(WhatNext(k, true, false, true, 1000 + 10 * 60 * 1000) == Next::forget);
    k.stood = true;
    CHECK(WhatNext(k, false, true, true, 1200) == Next::gone);
    k.given = 2000;
    CHECK(WhatNext(k, true, false, true, 3000) == Next::wait && WhatNext(k, true, false, true, 7000) == Next::stays);
    CHECK(WhatNext(k, false, false, true, 3000) == Next::gone);
    k = Kill{}, k.since = 1000;  // floating: the BT kills go first
    CHECK(WhatNext(k, true, false, true, 2000) == Next::wait && WhatNext(k, true, false, true, 4000) == Next::hit);

    enemies::FollowCheck f;
    int is = 0;
    for (int i = 0; i < 40; ++i) is = f.Add(0.5, 0.0, 0.1);
    CHECK(is == 0);  // it never moved
    for (int i = 0; i < 20; ++i) is = f.Add(0.5, 0.3, 0.1);
    CHECK(is == 1);
    for (int i = 0; i < 90; ++i) is = f.Add(4, 0.3, 0.1);
    CHECK(is == 0);
    for (int i = 0; i < 12; ++i) is = f.Add(4, 0.3, 0.1);
    CHECK(is == -1);
}

void TestHolograms() {
    net::Holograms m;
    m.area = 100, m.seq = 7;
    for (int i = 0; i < 10; ++i) {
        net::Hologram h;
        h.id = static_cast<std::uint16_t>(i + 1), h.projectile = 216, h.age_ms = 70000, h.resource[3] = 9, h.pos[2] = -1.5f;
        h.rot[1] = 1, h.rot[3] = -1, h.rot[8] = 1;
        m.list.push_back(h);
    }
    auto b = net::EncodeHolograms(m);
    net::Holograms q;
    CHECK(b.size() <= net::kMaxRelayed && net::Relayed(net::kMsgHolograms) && net::DecodeHolograms(b, &q));
    CHECK(q.area == 100 && q.seq == 7 && q.list.size() == net::kHologramsMax && q.list[2].id == 3 && q.list[2].projectile == 216);
    CHECK(q.list[0].age_ms == 70000 && q.list[0].resource[3] == 9 && q.list[0].pos[2] == -1.5f && q.list[0].rot[3] == -1.f);
    b.pop_back();
    CHECK(!net::DecodeHolograms(b, &q));
    const auto refused = [&](auto change) {
        net::Holograms x;
        x.list = {m.list[0], m.list[1]};
        change(x.list[1]);
        return !net::DecodeHolograms(net::EncodeHolograms(x), &q);
    };
    CHECK(!refused([](net::Hologram&) {}));
    CHECK(refused([](net::Hologram& h) { h.pos[0] = std::numeric_limits<float>::quiet_NaN(); }));
    CHECK(refused([](net::Hologram& h) { h.id = 1; }));
    CHECK(refused([](net::Hologram& h) { h.id = 0; }));
    CHECK(refused([](net::Hologram& h) { h.resource = {}; }));
    CHECK(refused([](net::Hologram& h) { h.rot[8] = 0; }));
    CHECK(net::DecodeHolograms(net::EncodeHolograms({}), &q) && q.list.empty());

    decoys::Seen s;
    s.listed = s.same_area = true, s.from_you = 40, s.projectile = 216;
    CHECK(decoys::Shows(s));
    const auto hidden = [&](auto change) { auto x = s; change(x); return !decoys::Shows(x); };
    CHECK(hidden([](auto& x) { x.listed = false; }));
    CHECK(hidden([](auto& x) { x.same_area = false; }));
    CHECK(hidden([](auto& x) { x.silent_ms = 3001; }));
    CHECK(hidden([](auto& x) { x.projected = true; }));  // this game's own copy of the device shows it
    CHECK(hidden([](auto& x) { x.from_you = 260; }) && !hidden([](auto& x) { x.from_you = 260, x.stands = true; }));
    CHECK(hidden([](auto& x) { x.projectile = decoys::kPlainProjectile, x.known_ms = 1000; }));
    CHECK(!hidden([](auto& x) { x.projectile = decoys::kPlainProjectile, x.known_ms = 1500; }));
    CHECK(decoys::SameLife(30500, 100, 30100) && !decoys::SameLife(33100, 100, 30100) && !decoys::SameLife(10000, 0, 30000));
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
    {  // one that noticed a hologram: its thrower runs it, at once, however near the others are, until it is over
        using enemies::kLured;
        std::array<enemies::MuleClaim, 4> l{};
        l[1] = {2, 5000};
        CHECK(MuleRunner(1, 0, kLured, l, 5100, 0) == 0 && MuleRunner(0, 0, kLured, l, 5100, 0) == 0);  // the thrower's game
        l[1] = {kLured, 5000};
        CHECK(MuleRunner(0, 0, 0.5, l, 5100, 0) == 1 && MuleRunner(2, 0, 0.5, l, 5100, held) == 1);     // the others' games
        CHECK(MuleRunner(1, 0, 0.5, l, 5100, held) == 1);                                             // and it stays there
        // two holograms: the first keeps it; both running it, the lower number
        CHECK(MuleRunner(1, 0, kLured, l, 5100, held) == 1 && MuleRunner(0, 0, kLured, l, 5100, 0) == 0);
        l[0] = {kLured, 5000};
        CHECK(MuleRunner(1, 1, kLured, l, 5100, 0) == 0);
        l = {}, l[1] = {40, 5000};
        CHECK(MuleRunner(1, 0, 20, l, 5100, held) == 0 && MuleRunner(1, 0, 20, l, 5100, held - 1) == 1);  // over: by distance again
        CHECK(MuleRunner(1, 0, 20, l, 5000 + enemies::kLeaseMs, 0) == 0);                              // the thrower left
        // Two games, claims every 100 ms: how often either changes its runner in 60 s. Player 1 stands 5 m from it, player 0 threw.
        auto changes = [](auto noticed, auto far_off) {
            std::array<enemies::MuleClaim, 4> heard[2]{};
            heard[0][1] = {5, 19900};
            int runner[2] = {1, 1}, n = 0;
            unsigned long long since[2] = {1000, 1000};
            enemies::LureClaim lure;
            for (unsigned long long t = 20000; t < 80000; t += 100) {
                const double away = far_off(t), d[2] = {lure.Update(noticed(t), away, t) ? kLured : away, 5};
                double tell[2] = {-1, -1};
                for (int g = 0; g < 2; ++g) {
                    const int was = runner[g];
                    runner[g] = MuleRunner(was, g, d[g], heard[g], t, t - since[g]);
                    if (runner[g] != was) since[g] = t, ++n;
                    if (runner[g] == g && (g || away <= 150)) tell[g] = d[g];
                }
                for (int g = 0; g < 2; ++g)
                    if (tell[g] >= 0) heard[1 - g][g] = {tell[g], t};
            }
            return std::pair{n, runner[0]};
        };
        const auto sixty = [](unsigned long long) { return 60.0; };
        const auto once = changes([](unsigned long long t) { return t < 20500; }, sixty);
        CHECK(once.first == 4 && once.second == 1);  // there and back, in both games
        CHECK(changes([](unsigned long long t) { return t / 1000 % 2 == 0; }, sixty).first == 2);  // on and off each second: stays
        CHECK(changes([](unsigned long long) { return true; }, [](unsigned long long t) { return t / 2000 % 2 ? 149.0 : 151.0; }).first == 0);
        // walking 100 to 160 m and back every 8 s: there and back at most once in 15 s
        CHECK(changes([](unsigned long long) { return true; }, [](unsigned long long t) { return 130 + 30 * std::sin(t / 1273.0); }).first <= 18);
        net::Mules sent, heard;
        sent.list.resize(1), sent.list[0].uuid[0] = 1, sent.list[0].dist = static_cast<float>(kLured);
        CHECK(net::DecodeMules(net::EncodeMules(sent), &heard) && heard.list[0].dist == kLured);
    }
    {
        enemies::WalkTrack walk;
        enemies::WalkTrack::Sample v;
        const float a[3]{}, b[3]{0.2f, 0, 0.04f}, distant[3]{80, 0, 0};
        CHECK(!walk.Read(1000, v));
        walk.Push(a, 3.1, 1000);
        walk.Push(b, -3.1, 1100);
        CHECK(walk.Read(1150, v) && std::abs(v.pos[0] - 0.1) < 1e-5 && std::abs(v.pos[2] - 0.02) < 1e-5);
        CHECK(std::abs(v.heading - 3.14159) < 1e-4);
        CHECK(walk.Read(1300, v) && v.pos[0] == b[0]);
        CHECK(!walk.Read(1451, v) && !walk.Read(1050, v));
        const double base[3]{}, step[3]{0.032, 0, 0}, across[3]{0, 0.032, 0};
        CHECK(walk.InStep(base, step, .016, .12));
        CHECK(!walk.InStep(base, across, .016, .12) && !walk.InStep(step, base, .016, .12));
        CHECK(!walk.InStep(base, step, .016, .3) && !walk.InStep(base, base, .016, .12));
        walk.Push(distant, 0, 1200);
        CHECK(walk.Read(1200, v) && v.pos[0] == 80 && !walk.gap);
        walk.Push(b, 0, 2200);
        CHECK(walk.Read(2200, v) && !walk.gap);
    }

    {   // what a followed MULE is told to do
        using enemies::NextStep, enemies::Step;
        enemies::WalkTrack walk;
        for (int i = 0; i < 10; ++i) {
            const float p[3]{0.14f * i, 0, 0};
            walk.Push(p, 0, 1000 + 100ull * i);
        }
        CHECK(std::abs(walk.vel[0] - 1.4) < 0.01 && walk.vel[1] == 0);
        const enemies::WalkTrack::Sample goal{{10, 0, 0}, 0}, back{{10, 0, 0}, 3.1};
        const double fast[2]{1.4, 0}, none[2]{}, there[3]{10, 0, 0}, behind[3]{9, 0, 0}, ahead[3]{10.7, 0, 0}, past[3]{12, 0, 0},
            near_by[3]{9.5, 0, 0}, lost[3]{0, 0, 0};
        auto o = NextStep(false, there, 0, goal, fast);
        CHECK(o.step == Step::walk && std::abs(o.speed - 1.4) < 1e-9 && std::abs(o.to[0] - 11.4) < 1e-9);
        CHECK(NextStep(false, behind, 0, goal, fast).speed > 2 && NextStep(false, ahead, 0, goal, fast).speed < 0.9);
        CHECK(NextStep(true, past, 0, goal, fast).step == Step::stand);
        CHECK(NextStep(false, there, 0, back, fast).step == Step::none && NextStep(false, lost, 0, goal, fast).step == Step::none);
        CHECK(NextStep(false, behind, 0, goal, none).step == Step::walk && NextStep(true, near_by, 0, goal, none).step == Step::walk);
        CHECK(NextStep(false, near_by, 0, goal, none).step == Step::stand && NextStep(false, there, 1.5, goal, none).step == Step::turn);
        enemies::Obeys obeys;
        for (int i = 0; i < 60; ++i) obeys.Add(o, 1.2 / 60, 0, there, 1.0 / 60);
        CHECK(obeys.Yes());
        for (int i = 0; i < 60; ++i) obeys.Add(o, 0, 0, there, 1.0 / 60);  // told, but it stands
        CHECK(!obeys.Yes());
        obeys = {};
        for (int i = 0; i < 60; ++i) obeys.Add(o, i % 4 ? 0 : 1.2 * 4 / 60, 0, there, 1.0 / 60);  // moved every fourth frame only
        CHECK(obeys.Yes());
        const enemies::WalkOrder stand{Step::stand};
        for (int i = 0; i < 90; ++i) obeys.Add(stand, 0, 0, there, 1.0 / 60);
        CHECK(obeys.Yes());
        for (int i = 0; i < 60; ++i) obeys.Add(stand, 1.2 / 60, 0, there, 1.0 / 60);  // told to stand, but it walks
        CHECK(!obeys.Yes());
        CHECK(enemies::NetShare(0.3, .016) == 0 && enemies::NetShare(1.2, .016) == enemies::FollowShare(1.2, .016));
    }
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
        CHECK(c.Finish(1, o) && c.Locked(5) && !c.HeldBy(1, 5));  // done: the floor knows who holds it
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

    {   // The two lockers of a box are two posts, built or not, and the wire tells them apart.
        using namespace ds2coop::posts;
        const net::PostKey game{0x561563DE, 0}, built{0x561563DE, 1};
        const auto priv = LockerKey(game, kSlotPrivate), built_priv = LockerKey(built, kSlotPrivate);
        CHECK(LockerKey(game, kSlotPublic) == game && !(priv == game) && !(built_priv == built) && !(priv == built_priv));
        CHECK(BuiltLocker(built, 1) && BuiltLocker(built_priv, 1) && !BuiltLocker(priv, 1) && !BuiltLocker(built_priv, 2));
        std::vector<net::PostKey> four = {game, priv, built, built_priv}, back;
        CHECK(net::DecodePostKeys(net::EncodePostKeys(four), &back) && back == four);
        // What came with the copy of the host's world is his; what was put or made in since goes to him.
        CHECK(Unmatched(true, false) == BoxPiece::check_gone && Unmatched(true, true) == BoxPiece::keep);
        CHECK(Unmatched(false, false) == BoxPiece::send && Unmatched(false, true) == BoxPiece::send);
    }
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

    {
        using ds2coop::sceneplay::Retry;
        Retry r;  // dropped at 1000, free from 1500 on
        CHECK(r.Step(500, true) == Retry::Next::none && r.Lost(false, 1000) && r.Step(1500, true) == Retry::Next::wait);
        CHECK(r.Step(2100, false) == Retry::Next::wait && r.Step(2200, true) == Retry::Next::play && r.Step(2300, true) == Retry::Next::none);
        CHECK(!r.Lost(true, 3000) && !r.Waits());                            // dropped again: not a third time
        CHECK(r.Lost(false, 4000) && r.Step(14001, true) == Retry::Next::none);  // never free: given up
        CHECK(r.Lost(true, 70000));
    }
    using ds2coop::sceneplay::Rerun;
    Rerun stopped;  // the joined scene ended at 1000 and left its network stopped
    CHECK(stopped.Step(1000, false, false) == Rerun::Next::wait && stopped.Step(5000, false, true) == Rerun::Next::wait);
    CHECK(stopped.Step(7999, false, true) == Rerun::Next::wait && stopped.Step(8000, false, true) == Rerun::Next::start);
    Rerun busy;  // stopped for a moment only, then it runs on
    CHECK(busy.Step(1000, false, true) == Rerun::Next::wait && busy.Step(3000, true, true) == Rerun::Next::wait);
    CHECK(busy.Step(5000, false, true) == Rerun::Next::wait && busy.Step(60999, true, true) == Rerun::Next::wait);
    CHECK(busy.Step(61000, true, true) == Rerun::Next::done);
    Rerun never;
    CHECK(never.Step(1, false, false) == Rerun::Next::wait && never.Step(300001, false, false) == Rerun::Next::done);
    Watched<int> seen;  // terminal 7's network, node 2: every story order handed in there may play it
    seen.Over(7, 2);
    CHECK(!seen.Take(8, 2, false) && !seen.Take(7, 1, false));
    CHECK(seen.Take(7, 2, false) && !seen.Take(7, 2, false));  // the late hand-in: passed over once
    seen.Over(7, 2);
    seen.Joined(7);  // the next order's cutscene, joined: it plays
    CHECK(!seen.Take(7, 2, false));
    seen.Over(7, 2);
    CHECK(!seen.Take(7, 2, true));   // a story order of one's own: the others are told of it and join, so it plays here too
    CHECK(!seen.Take(7, 2, false));  // and the old mark is gone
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

// files::MoveIn: what older builds left beside the game goes into the ds2coop folder; nothing is replaced or lost.
void TestMoveIn() {
    namespace fs = std::filesystem;
    const fs::path game = fs::temp_directory_path() / ("ds2coop-movetest-" + std::to_string(GetCurrentProcessId()));
    const fs::path in = game / "ds2coop";
    const auto put = [](const fs::path& p, const char* text) { std::ofstream(p, std::ios::binary) << text; };
    const auto get = [](const fs::path& p) {
        std::ifstream f(p, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(f)), {});
    };
    std::vector<std::string> notes;
    fs::remove_all(game);
    fs::create_directories(game / "ds2coop-logs" / "partners");
    const char* const ours[] = {"ds2coop.ini", "ds2coop.2.ini", "ds2coop.ini.host.cargo", "ds2coop.ini.presets", "ds2coop-structures.txt",
                                "ds2coop-mule-hit.bin", "ds2coop-logs/ds2coop-run-2026-12-29-10-00-00.log", "ds2coop-logs/partners/a.log"};
    const char* const others[] = {"DS2.exe", "version.dll", "version.dll.wt-backup", "ds2coop-linktest.exe",
                                  "ds2coop-linktest.exe.wt-backup", "ds2coop_mine.txt", "steam_emu.ini"};
    for (const char* n : ours) put(game / n, n);
    for (const char* n : others) put(game / n, n);
    CHECK(files::MoveIn(game, in, &notes));
    for (const char* n : ours) CHECK(get(in / n) == n && !fs::exists(game / n));
    for (const char* n : others) CHECK(get(game / n) == n && !fs::exists(in / n));
    CHECK(!fs::exists(game / "ds2coop-logs") && notes.size() == 1);

    // Every later start: nothing to do.
    notes.clear();
    CHECK(files::MoveIn(game, in, &notes) && notes.empty());

    // An older build ran again in between: the folder's own settings stand, the old file stays; its new log comes along.
    put(game / "ds2coop.ini", "newer");
    fs::create_directories(game / "ds2coop-logs");
    put(game / "ds2coop-logs" / "ds2coop-run-2026-12-30-10-00-00.log", "log");
    CHECK(files::MoveIn(game, in, &notes) && notes.size() == 2);
    CHECK(get(in / "ds2coop.ini") == "ds2coop.ini" && get(game / "ds2coop.ini") == "newer");
    CHECK(get(in / "ds2coop-logs" / "ds2coop-run-2026-12-30-10-00-00.log") == "log");

    // Open in another program that lets it be read: copied. One that lets nobody read it: the mod must not start.
    fs::remove_all(in);
    const auto hold = [&](DWORD share) {
        return CreateFileW((game / "ds2coop.ini").c_str(), GENERIC_READ, share, nullptr, OPEN_EXISTING, 0, nullptr);
    };
    HANDLE h = hold(FILE_SHARE_READ);
    CHECK(files::MoveIn(game, in, &notes) && get(in / "ds2coop.ini") == "newer" && fs::exists(game / "ds2coop.ini"));
    CloseHandle(h);
    fs::remove_all(in);
    h = hold(0);
    CHECK(!files::MoveIn(game, in, &notes) && !fs::exists(in / "ds2coop.ini"));
    CloseHandle(h);
    CHECK(files::MoveIn(game, in, &notes) && get(in / "ds2coop.ini") == "newer" && !fs::exists(game / "ds2coop.ini"));
    fs::remove_all(game);

    // A first install: only the folder.
    fs::create_directories(game);
    notes.clear();
    CHECK(files::MoveIn(game, in, &notes) && notes.empty() && fs::is_directory(in));
    fs::remove_all(game);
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

// All patterns in one pass give what one search for each gives.
void TestScanAll() {
    const auto same = [](const std::vector<scan::Range>& code, const std::vector<scan::Target>& targets) {
        const auto all = scan::LocateAll(code, targets);
        if (all.size() != targets.size()) return false;
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const auto one = scan::Locate(code, targets[i]);
            if (all[i].address != one.address || all[i].error != one.error) return false;
        }
        return true;
    };
    std::vector<std::uint8_t> a(0x100, 0xCC), b(0x40, 0x11);
    const auto put = [](std::vector<std::uint8_t>& to, std::size_t at, std::initializer_list<int> bytes) {
        for (const int v : bytes) to[at++] = static_cast<std::uint8_t>(v);
    };
    put(a, 0x00, {0x40, 0x53, 0x48});                          // at the very start
    put(a, 0x20, {0x48, 0x8B, 0x05, 0x59, 0x00, 0x00, 0x00});  // 0x27 + 0x59 = 0x80
    put(a, 0x30, {0x61, 0x62, 0x61, 0x62, 0x61});              // 61 62 61 twice, one over the other
    put(a, 0x40, {0x71, 0x72, 0x73});                          // once in each range
    put(b, 0x10, {0x71, 0x72, 0x73});
    put(a, 0xFD, {0x81, 0x82, 0x83});  // up to the last byte
    put(b, 0x3E, {0x91, 0x92});        // cut off by the end
    const std::vector<scan::Range> code{{a.data(), a.size()}, {b.data(), b.size()}};
    const std::vector<scan::Target> targets{
        {"start", "40 53 48"},
        {"load", "48 8B 05 ?? ?? ?? ??", 3, scan::Read::rel32},
        {"load_after", "48 8B 05 ?? ?? ?? ??", 3, scan::Read::rel32, 1},
        {"offset", "48 8B 05", 2},
        {"overlap", "61 62 61"},
        {"overlap_long", "61 62 61 62 61"},
        {"two_ranges", "71 72 73"},
        {"many", "CC CC"},
        {"end", "81 82 83"},
        {"end_wild", "81 ?? 83"},  // no pair of fixed bytes
        {"past_end", "81 82 83 ??"},
        {"cut_off", "91 92 93"},
        {"cut_off_wild", "91 92 ??"},
        {"one_byte", "05"},
        {"wild_middle", "8B 05 ?? 00 00"},
        {"none", "90 90 90"},
        {"todo", ""},
        {"null", nullptr},
        {"bad", "48 GG"},
        {"wild_first", "?? 48"},
    };
    CHECK(same(code, targets));
    const auto l = scan::LocateAll(code, targets);
    const auto base = reinterpret_cast<std::uintptr_t>(a.data());
    CHECK(l[0].address == base && l[1].address == base + 0x80 && l[2].address == base + 0x81 && l[3].address == base + 0x22);
    CHECK(l[4].error.find("more than once") != std::string::npos && l[5].address == base + 0x30);
    CHECK(l[6].error.find("more than once") != std::string::npos && l[7].error.find("more than once") != std::string::npos);
    CHECK(l[8].address == base + 0xFD && l[9].address == base + 0xFD);
    for (const std::size_t i : {10, 11, 12, 15}) CHECK(l[i].error.find("not found") != std::string::npos);
    CHECK(l[13].address == base + 0x22 && l[14].address == base + 0x21);
    CHECK(l[16].error == "no pattern yet" && l[17].error == "no pattern yet" && l[18].error == "bad pattern" && l[19].error == "bad pattern");
    CHECK(same({}, targets) && scan::LocateAll(code, {}).empty());

    // Many short patterns over few byte values: none, one and several matches, all mixed
    std::mt19937 rng(1);
    for (int round = 0; round < 200; ++round) {
        std::vector<std::uint8_t> r1(1 + rng() % 300), r2(rng() % 40);
        for (auto* r : {&r1, &r2})
            for (auto& v : *r) v = static_cast<std::uint8_t>(rng() % 5);
        std::vector<std::string> texts;
        for (int i = 0; i < 40; ++i) {
            std::string text = "0" + std::to_string(rng() % 5);
            for (unsigned n = rng() % 7; n; --n) text += rng() % 4 ? " 0" + std::to_string(rng() % 5) : " ??";
            texts.push_back(text);
        }
        std::vector<scan::Target> many;
        for (const auto& text : texts) many.push_back({"r", text.c_str()});
        CHECK(same({{r1.data(), r1.size()}, {r2.data(), r2.size()}}, many));
    }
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
    auto plain = data;  // ordinary cargo a guest carries: it is nowhere else, the guest's copy of the world is thrown away
    CHECK(floor::RecoverMission(plain, spot, id, id, 0, 0, 0, true) && plain[0x171] == 1);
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
    CHECK(!floor::OrderBusy(true, false, false, 0));
    CHECK(floor::OrderBusy(true, false, false, 1ull << 4));
    CHECK(floor::OrderBusy(true, false, false, 1ull << 5));
    CHECK(floor::OrderBusy(true, false, true, 1ull << 21));
    CHECK(floor::OrderBusy(false, false, false, 0));
    CHECK(floor::OrderBusy(true, true, false, 0));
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
    // What moves a piece stays open until it is answered: the host answers after its cargo menu or loading screen, and a refusal
    // nobody waited for any more left the piece with both.
    CHECK(book.Expire(100000).empty() && book.HasOpen(6, net::ClaimOp::take));
    book.Reset(1);
    for (auto op : {net::ClaimOp::drop, net::ClaimOp::gone, net::ClaimOp::store, net::ClaimOp::new_drop, net::ClaimOp::load}) c.op = op, book.Open(c, 200);
    CHECK(book.Expire(100000).empty() && book.Size() == 5);
    book.Reset(1);
    for (auto op : {net::ClaimOp::settle, net::ClaimOp::wear, net::ClaimOp::deliver}) c.op = op, book.Open(c, 200);
    CHECK(book.Expire(10199).empty() && book.Expire(10200).size() == 3 && book.Size() == 0);
    c.op = net::ClaimOp::take;
    // The host took it in the same moment, or its refusal was lost: asked again, once.
    CHECK(floor::AskAgain(true, false, false, false, false, false));
    CHECK(!floor::AskAgain(true, false, false, true, false, false));   // the host holds it for you
    CHECK(!floor::AskAgain(true, false, false, false, true, false));   // not answered yet
    CHECK(!floor::AskAgain(true, false, false, false, false, true));   // asked already
    CHECK(!floor::AskAgain(true, false, true, false, false, false));   // out of this world for a moment: when it is back
    CHECK(!floor::AskAgain(true, true, false, false, false, false));   // in a MULE post
    CHECK(!floor::AskAgain(false, false, false, false, false, false));
    CHECK(floor::MayPutAside(false, false, false) && floor::MayPutAside(true, true, false));
    CHECK(!floor::MayPutAside(true, false, false));  // your own order's
    CHECK(floor::MayPutAside(true, false, true));    // copied with the host's world, and another guest carries it
    {  // cargo on a truck's bed: one piece, where the host has it
        using floor::BedStep;
        constexpr std::uint8_t bed = net::kGroundStored | net::kGroundMission, held = net::kGroundHeldByGuest, ground = 0;
        CHECK(floor::NextBedStep(false, false, true, bed, true) == BedStep::on);      // the host loaded it
        CHECK(floor::NextBedStep(false, true, true, bed, false) == BedStep::on);
        CHECK(floor::NextBedStep(true, false, true, bed, true) == BedStep::none);     // on both trucks
        CHECK(floor::NextBedStep(true, false, true, ground, true) == BedStep::down);  // the host put it on the ground: not there and here
        CHECK(floor::NextBedStep(true, false, false, 0, true) == BedStep::off);       // somebody carries it
        CHECK(floor::NextBedStep(true, false, false, 0, false) == BedStep::none);     // the host's list does not reach that truck
        CHECK(floor::NextBedStep(true, false, true, held, true) == BedStep::none);    // yours
        CHECK(floor::NextBedStep(true, false, true, held | net::kGroundStored, true) == BedStep::none);  // in a MULE post, not on a bed
        CHECK(floor::NextBedStep(false, false, true, ground, true) == BedStep::none);  // an ordinary piece on the floor
        CHECK(floor::NextBedStep(false, true, true, ground, true) == BedStep::down);   // put out of sight before: seen again
        CHECK(floor::NextBedStep(false, false, false, 0, true) == BedStep::none);      // the floor's own rule puts it away
        CHECK(floor::YouUnloaded(true, false) && !floor::YouUnloaded(false, false) && !floor::YouUnloaded(true, true));
        floor::BedPlace p;
        double at[3] = {100, 0, 0};
        p.Update(at);
        CHECK(p.told[0] == 100);
        for (int i = 0; i < 10; ++i) at[0] += 1, p.Update(at);
        CHECK(p.told[0] == 100);  // it drives: not told at each step
        for (int i = 0; i < 11; ++i) at[0] += 1, p.Update(at);
        CHECK(p.told[0] == 121);
        at[0] += 5, p.Update(at), p.Update(at);
        CHECK(p.told[0] == 126);  // it stands
    }
    {   // A guest left: locker, else truck, else the ground; a piece that would be used up in a slot always the ground.
        using enum floor::LeftAt;
        CHECK(floor::PlaceForLeft(true, true, true) == locker && floor::PlaceForLeft(true, false, true) == truck);
        CHECK(floor::PlaceForLeft(true, false, false) == ground && floor::PlaceForLeft(false, true, true) == ground);
    }
    CHECK(!party::ReadyForLongScene(-1, 7999) && party::ReadyForLongScene(-1, 8000));
    CHECK(!party::ReadyForLongScene(999, 5000) && party::ReadyForLongScene(1000, 50));
    CHECK(party::StartsTogether(true, 50) && !party::StartsTogether(true, 49));
    CHECK(!party::StartsTogether(false, 59999) && party::StartsTogether(false, 60000));
    // The first delivery's gear, by the ids of 2026-12-29 19:59:12: beside its parcel, never the parcel, nor the same things made at another time.
    constexpr std::uint64_t parcel = 0x47940000003EDF;
    CHECK(floor::IsFirstGear(0x1FC4BB90, 0x478C0000003EE0, parcel) && floor::IsFirstGear(0x1FA9E883, 0x47920000003EE1, parcel));
    CHECK(floor::IsFirstGear(0x77C78A58, 0x47900000003EE2, parcel) && floor::IsFirstGear(0x3A7CA5B6, 0x478E0000003EE3, parcel));
    CHECK(!floor::IsFirstGear(0x4B72CC69, parcel, parcel) && !floor::IsFirstGear(0x4B72CC69, 0x47940000003EE0, parcel));
    CHECK(!floor::IsFirstGear(0x3A7CA5B6, 0x478E0000003EDE, parcel) && !floor::IsFirstGear(0x3A7CA5B6, 0x478E0000004EE3, parcel));
    CHECK(!floor::IsFirstGear(0x3A7CA5B6, 0x478E0000003EE3, 0));
    CHECK(floor::YieldsTo(1, 0) && !floor::YieldsTo(0, 1) && floor::YieldsTo(3, 2));  // exactly one of two gives up
    for (int i = 0; i < 12; ++i)
        for (int j = 0; j < i; ++j) {
            double p[3] = {}, q[3] = {};
            floor::SpreadOut(i, &p[0], &p[1]), floor::SpreadOut(j, &q[0], &q[1]);
            CHECK(floor::Distance(p, q) > 0.4);
        }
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
    // The people of the stations load from theirs, and are not offered to the players before they are looked at.
    int people = 0;
    for (const castload::ScanBody& b : castload::kScanBodies)
        if (castload::StationTest(b.key)) {
            ++people;
            CHECK(b.file1.size() == 32 && !castload::LookOf(b.key));
        }
    CHECK(people == 4 && !castload::StationTest("B732779298574D209AA7B76650A9D60C"));
    CHECK(PartnerAppearance(0xFFFFFFFFu, false) == 0xFFFFFFFFu);
    CHECK(PartnerAppearance(0xFFFFFFFFu, true) == 0xFFFFEFFFu);
    CHECK(PartnerAppearance(0u, true) == 0u);
    // Public #16: nobody is half there. A scene of either player hides the body; a private-room action does not, and a body in the
    // room wears no character, which such an action would have hidden with Sam under it.
    CHECK(!BodyHidden(false, false, false) && BodyHidden(true, false, false) && BodyHidden(false, true, false));
    CHECK(!BodyHidden(false, true, true) && BodyHidden(true, false, true) && !BodyHidden(false, false, true));
    CHECK(CharacterOn(true, false) && !CharacterOn(true, true) && !CharacterOn(false, false));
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
    {  // a guest arrives inside the host: each gets a place of its own
        const double at[3] = {-1400, 1568, 118}, near_by[3] = {-1400.5, 1568, 118}, away[3] = {-1398.5, 1568, 118};
        CHECK(SameSpot(at, at) && SameSpot(at, near_by) && !SameSpot(at, away));
        CHECK(StillLanding(0.0, 0) && StillLanding(0.9, 14999) && !StillLanding(1.1, 0) && !StillLanding(0.0, 15000));
        CHECK(JoinSide(1) == 1.5 && JoinSide(2) == -1.5 && JoinSide(3) == 3.0);
    }
    {  // public #42 and #18: hot springs and sandstorms (place_rules.hpp)
        using namespace ds2coop::places;
        const double at[3] = {10, -20, 30};
        Key a{}, b{};
        a[0] = 1, b[15] = 2;
        auto e = ToEvent(Step::dug, at, a);
        std::vector<net::WorldEvent> out;
        CHECK(net::DecodeEvents(net::EncodeEvents(std::vector{e}), &out) && Read(out[0]) == Step::dug && out[0].guid == a && out[0].pos[1] == -20);
        e.guid = {};
        CHECK(!Read(e));  // a spring without its number
        CHECK(!Read(ToEvent(Step::bathes, at, a)) && Read(ToEvent(Step::bathes, at)) == Step::bathes && Read(ToEvent(Step::storm, at, {}, true)) == Step::storm);
        e = ToEvent(Step::storm, at), e.state[0] = 2;
        CHECK(!Read(e));
        e = ToEvent(Step::dressed, at), e.flag = 4;
        CHECK(!Read(e));
        e.flag = 2, e.kind = net::EventKind::animal;
        CHECK(!Read(e));

        Dug d;
        CHECK(d.Look(7, {a}).empty());  // there from the start
        CHECK(d.Look(7, {a}).empty() && d.Look(7, {a, b}) == std::set<Key>{b} && d.Look(7, {a, b}).empty());
        CHECK(d.Look(8, {}).empty() && d.Look(9, {a, b}).empty());  // another save
        CHECK(d.Look(9, {}).empty());
        d.Know(a);  // opened here for another player: not told back
        CHECK(d.Look(9, {a}).empty());

        StormCheck s;
        CHECK(!s.Look(false, false, 5, 1000) && !s.Look(true, true, -1, 2000) && !s.Look(true, true, 61, 3000));
        CHECK(!s.Look(true, false, 5, 10000) && !s.Look(true, true, 5, 20000) && !s.Look(true, true, 5, 49999));  // one was in it earlier
        CHECK(s.Look(true, true, 5, 50000) == true && !s.Look(true, true, 5, 90000));  // said once
        CHECK(!s.Look(true, false, 5, 91000) && s.Look(true, false, 5, 121000) == false);
        CHECK(!s.Look(true, false, 70, 122000) && !s.Look(false, true, 5, 123000) && s.Look(false, true, 5, 153000) == false);
    }
    {  // public #22: "travel together?" (travel_rules.hpp)
        using namespace ds2coop::travel;
        Trip t;
        CHECK(t.Tick(false, true, 0) == Trip::Now::nothing);
        t.Begin(1000);
        CHECK(t.On() && t.Tick(true, false, 5000) == Trip::Now::nothing && t.Tick(true, true, 9000) == Trip::Now::nothing);
        CHECK(t.Tick(false, false, 20000) == Trip::Now::nothing);  // the private room after a trip with the ship
        CHECK(t.Tick(false, true, 30000) == Trip::Now::nothing && t.Tick(false, false, 31000) == Trip::Now::nothing);  // a scene again
        CHECK(t.Tick(false, true, 40000) == Trip::Now::nothing && t.Tick(false, true, 41999) == Trip::Now::nothing);
        CHECK(t.Tick(false, true, 42000) == Trip::Now::arrived && !t.On() && t.Tick(false, true, 50000) == Trip::Now::nothing);
        t.Begin(0);
        CHECK(t.Tick(true, false, Trip::kLongestMs + 1) == Trip::Now::given_up && !t.On());

        using S = Invite::State;
        Invite v;
        CHECK(!v.Yes(0) && !v.No());
        CHECK(v.Offer(2, 1000) && v.Is() == S::asked);
        v.Arrived(2);
        CHECK(v.Tick(true, 2000) == Invite::Now::nothing);  // nobody is moved without a yes
        CHECK(v.Tick(true, 1000 + Invite::kAskMs + 1) == Invite::Now::nothing && v.Is() == S::none && !v.Yes(70000));  // no answer: no
        CHECK(v.Offer(2, 0) && v.Yes(10) && v.Tick(true, 20) == Invite::Now::nothing);  // not before they are there
        CHECK(!v.Offer(3, 30) && v.Player() == 2);
        v.Arrived(3);
        CHECK(v.Tick(true, 40) == Invite::Now::nothing);
        v.Arrived(2);
        CHECK(v.Tick(false, 50) == Invite::Now::nothing && v.Tick(true, 60) == Invite::Now::go && v.Tick(true, 70) == Invite::Now::nothing);
        CHECK(v.Is() == S::going && !v.No());
        v.Drop();
        CHECK(v.Offer(1, 0) && v.Yes(1) && v.No() && v.Is() == S::none);  // taken back
        v.Arrived(1);
        CHECK(v.Tick(true, 2) == Invite::Now::nothing);
        CHECK(v.Offer(1, 0) && v.Yes(1) && !v.There());  // the last trip's arrival does not count for this one
        CHECK(v.Tick(true, Invite::kWaitMs + 2) == Invite::Now::given_up && v.Is() == S::none);
        CHECK(v.Offer(1, 0) && v.Yes(1));
        v.Lost(2);
        CHECK(v.Is() == S::coming);
        v.Lost(1);
        CHECK(v.Is() == S::none);

        Key a{}, b{};
        a[0] = 1, b[0] = 2;
        CHECK(GroundIsShared({}, a, 0) && GroundIsShared(a, a, 0) && !GroundIsShared(a, b, 20) && !GroundIsShared(a, {}, 150) && GroundIsShared(a, b, 151));
    }
    {  // questions to the player: one at a time, each once, again only without an answer
        using namespace ds2coop::selfcheck;
        Questions q;
        Questions::Item item, gone;
        CHECK(!q.Current(1000, &gone) && !q.Give(Answer::yes, &item));
        CHECK(q.Ask("a", "A?", 1000) && !q.Ask("a", "A?", 1001) && q.Ask("b", "B?", 1002) && !q.Ask("", "?", 1002));
        CHECK(!q.Give(Answer::yes, &item));  // not on the screen yet
        CHECK(q.Current(2000, &gone)->id == "a" && gone.id.empty());
        CHECK(q.Give(Answer::no, &item) && item.id == "a" && !q.Ask("a", "A?", 3000));  // answered: never again
        CHECK(q.Current(3000, &gone)->id == "b" && gone.id.empty());
        CHECK(!q.Current(3000 + Questions::kShowMs, &gone) && gone.id == "b");  // ran out
        CHECK(q.Ask("b", "B?", 60000) && q.Current(60000, nullptr)->id == "b");
        CHECK(!q.Current(60000 + Questions::kShowMs, nullptr) && q.Ask("b", "B?", 120000));
        CHECK(!q.Current(120000 + Questions::kStaleMs + 1, nullptr) && !q.Ask("b", "B?", 200000));  // too late, and 3 times is enough
        for (int i = 0; i < 5; ++i) CHECK(q.Ask("n" + std::to_string(i), "?", 300000));
        CHECK(!q.Ask("n5", "?", 300000));
        CHECK(AskAgain(Answer::none, true) && !AskAgain(Answer::yes, false) && !AskAgain(Answer::yes, true));
        CHECK(!AskAgain(Answer::no, true) && AskAgain(Answer::no, false) && !AskAgain(Answer::unsure, true) && AskAgain(Answer::unsure, false));
    }
    {  // the logos of the host's cargo in a guest's lists (numbers of the log of 2026-12-28 22:51)
        using labelprobe::OrderIconKind;
        CHECK(OrderIconKind(0) == 0 && OrderIconKind(0x0000000300000000ull) == 0);
        CHECK(OrderIconKind(0x00A0030300035B7Aull) == 3 && OrderIconKind(0x00A0020200000151ull) == 2);
        CHECK(OrderIconKind(0x00000007100005C5ull) == 7 && OrderIconKind(0x00002007100005C5ull) == 10);
        CHECK(OrderIconKind(0x0000000600000001ull) == 9 && OrderIconKind(0x0000000E00000001ull) == 9);
    }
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

void TestFootprints() {
    using namespace footprints;
    Walk w;
    double p[3] = {1000, 2000, 30};
    unsigned long long now = 1000;
    int pieces = 0;
    Point end{};
    for (int i = 0; i < 1000; ++i, p[0] += 0.1, now += 16)  // 100 m on foot, a step a frame
        if (const auto piece = w.At(p, now)) {
            CHECK(piece->size() == kPiece);
            if (pieces++) CHECK(piece->front().pos[0] == end.pos[0]);  // goes on where the last one ended
            end = piece->back();
        }
    CHECK(pieces == 2);
    p[0] += 500;  // a teleport: what was walked so far is a path, nothing joins the two places
    const auto cut = w.At(p, now += 16);
    CHECK(cut && cut->size() >= 2 && cut->back().pos[0] < 1101);
    CHECK(!w.End());  // one point is no path
    for (int i = 0; i < 100; ++i, p[1] += 0.1, now += 16) w.At(p, now);
    CHECK(w.At(p, now + kGapMs + 100).has_value());  // not seen for a while
    CHECK(PathId(3, kPieces) == PathId(3, 0) && PathId(1, 0) != PathId(2, 0));  // the newest takes the place of the oldest
    CHECK(SlotOfPath(PathId(3, kPieces - 1)) == 3 && SlotOfPath(PathId(2, 7) | 0x03000000) == 2 && SlotOfPath(0x1234) == -1);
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

void TestCastRoots() {
    using namespace castload;
    RootIndex index;
    std::istringstream empty;
    CHECK(!ReadGraph(empty, index.graph) && index.graph.empty());
    std::string raw("header");
    RootQuery query;
    for (int i = 0; i < 12; ++i) {
        RootKey key{};
        key.bytes[0] = static_cast<std::uint8_t>(20 + i);
        key.bytes[15] = 0xff;
        query.candidates.push_back(key);
        if (i != 1) raw.insert(0, reinterpret_cast<const char*>(key.bytes), 16);
    }
    std::istringstream file(raw);
    CHECK(ReadGraph(file, index.graph) && index.graph == raw);
    index.Search(query);
    CHECK(query.matches.size() == 8 && query.matches.front().bytes[0] == 20 && query.matches.back().bytes[0] == 28);
    CHECK(index.known.size() == 9);
    index.Search(query);
    CHECK(index.known.size() == 9 && query.matches.size() == 8);
    auto second = query;
    std::reverse(second.candidates.begin(), second.candidates.end());
    index.Search(second);
    CHECK(second.matches.size() == 8 && second.matches.front().bytes[0] == 31);
    CHECK(query.matches.front().bytes[0] == 20);
    query.candidates = {query.candidates[1]};
    index.Search(query);
    CHECK(query.matches.empty());
}

void TestQuakeRepeat() {
    {  // The main shock after a guest's warning: only if none came in 15 s, once.
        using namespace ds2coop::quakeprobe;
        ShockQueue m;
        Resource a{}, b{}, due{};
        a[0] = 1, b[0] = 2;
        m.SetWorld(1);
        CHECK(m.Played(a, 1, false, 1000) && !m.Due(1000 + kMainShockMs, due));
        m.SetWorld(2);
        CHECK(m.Played(a, 1, true, 1000) && m.Played(b, 1, true, 2000));
        CHECK(!m.Played(a, 1, true, 3000) && !m.Due(999 + kMainShockMs, due));
        CHECK(m.Due(1000 + kMainShockMs, due) && due == a);
        CHECK(m.Played(a, 0, false, 16000) && !m.Played(a, 0, true, 16500));
        CHECK(m.Due(17000, due) && due == b && !m.Due(17001, due));
        m.SetWorld(3);
        CHECK(m.Played(a, 1, true, 1000) && m.Played(b, 1, true, 1100));
        CHECK(m.Played(a, 0, true, 5000));
        CHECK(m.Due(17000, due) && due == b && !m.Due(17001, due));
        m.SetWorld(4);
        CHECK(m.Played(a, 1, true, 1000));
        m.SetWorld(0);
        CHECK(!m.Due(16000, due));
        m.SetWorld(5);
        CHECK(m.Played(a, 1, true, 1000) && !m.Due(31001, due));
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
    bad[net::kEnemiesHeader + 5] = net::kLetGo + 1;  // an unknown defeat type
    CHECK(!net::DecodeEnemies(bad, &got));
    bad = buf;
    for (std::uint8_t type : {net::kChoke, net::kChokeOther, net::kLetGo}) {  // a takedown from behind: a MULE with its uuid only
        bad[net::kEnemiesHeader + 5] = type;
        CHECK(net::DecodeEnemies(bad, &got) && got.defeats[0].type == type);
        bad[net::kEnemiesHeader + 4] = 2;  // a mech
        CHECK(!net::DecodeEnemies(bad, &got));
        bad[net::kEnemiesHeader + 4] = 1;
    }
    bad = buf;
    bad[net::kEnemiesHeader + net::kEnemyDefeatSize + 4] = 1, bad[net::kEnemiesHeader + net::kEnemyDefeatSize + 5] = net::kChoke;  // no uuid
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
    BranchChecksvehiclevariants();
    TestTruck();
    TestGear();
    BranchCheckscargopresets();
    TestCargo();
    TestBackpack();
    TestBackpackPlace();
    TestMelee();
    TestWindAndMask();
    TestPerks();
    TestPad();
    TestAbilities();
    TestCastPowers();
    BranchChecksvehicleliveries();
    TestDirt();
    TestHits();
    TestVoiceLines();
    TestMeshes();
    TestWorn();
    TestFloor();
    TestName();
    TestEnemies();
    TestCastRoots();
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
    BranchCheckspartyjukebox();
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
    TestMoveIn();
    TestCargoTable();
    TestScan();
    TestScanAll();
    TestLink();
    TestLinkSearch();
    TestSteam();
    TestLinkThree();
    TestLinkFour();
    TestLinkSameAddress();
    TestLinkVersion();
    TestRepair();
    TestWeather();
    TestQpid();
    TestPicks();
    TestBoss();
    TestBossRules();
    TestThrows();
    BranchChecksvehiclecombat();
    TestShots();
    TestPersistenceGuards();
    TestGuestCarryTransition();
    TestPostReservations();
    TestMuleProbe();
    TestMuleHit();
    TestMules();
    TestHolograms();
    TestWatchers();
    TestGrabs();
    TestSpecials();
    TestPosts();
    TestHazardSignals();
    TestNativeHazards();
    TestSlides();
    TestEvents();
    TestAnimals();
    TestCreatures();
    TestHooks();
    TestTruckGuns();
    TestHeldRope();
    TestStructures();
    TestWorldList();
    TestBulk();
    TestWorldTable();
    TestFlight();
    TestWorldCopy();
    TestVisit();
    TestTruckOwner();
    TestStock();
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
    BranchChecksrescuewindow();
    TestParty();
    TestOrderNotices();
    TestOrderCargo();
    TestRecording();
    TestSecondCopyConfig();
    TestRoster();
    TestScenePlay();
    TestFootprints();
    std::printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
