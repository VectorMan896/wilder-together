#include "mod/truckseats.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>

#include "imgui.h"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/nametag.hpp"

namespace ds2coop::truckseats {
namespace {
struct Map {
    struct Seat {
        Id id{};
        std::string name;
        Point local{};
        bool matched{};
    };
    std::array<Seat, kSeats> seats{};
    unsigned count{}, matched{}, distinct{};
    bool bike{};
};
struct Frame {
    Map map;
    game::WorldTransform camera{}, truck{};
    float fov{};
    bool camera_ok{};
};
std::atomic<bool> enabled{}, visible{};
std::mutex guard;
Frame frame;

// Never hold a joint reference. The model and its pose blocks can change on streaming.
struct Survey {
    void* vehicle{}; // identity comparison only
    bool local{};
    unsigned tries{};
    std::uint64_t next{};
    Map map;
} survey;

template<class T>
T Read(const void* p, std::size_t off) {
    T value{};
    if (!p || !game::ReadMemory(static_cast<const char*>(p)+off, &value, sizeof(value))) return {};
    return value;
}
void* Ptr(const void* p, std::size_t off) { return Read<void*>(p, off); }

std::string Name(const void* p) {
    char name[96]{};
    if (!p || !game::ReadMemory(p, name, sizeof(name))) return {};
    for (unsigned i = 0; i < sizeof(name); ++i) {
        if (!name[i]) return {name, i};
        if (name[i] < ' ' || name[i] > '~') return {};
    }
    return {}; // never match truncated names
}

Map Measure(void* truck) {
    Map out;
    const void* res = Ptr(Ptr(Ptr(truck, 0x68), 0), 0x20);
    if (!res) return out;
    out.bike = game::IsKindOf(res, ".?AVDSVehicleMotorbikeResource@@");
    if (!out.bike && !game::IsKindOf(res, ".?AVDSVehicleTruckResource@@")) return out;
    // On a bike +0x180 is SteeringToBank. SeatRotate is a single reference.
    const unsigned count = out.bike ? 1u : Read<unsigned>(res, 0x180);
    const auto* refs = out.bike ? res : Ptr(res, 0x188);
    if (!refs || !count || count > kSeats) return out;
    out.count = count;
    for (unsigned i = 0; i < count; ++i) {
        const auto* joint = Ptr(refs, out.bike ? 0x140 : i * sizeof(void*));
        if (!joint || !game::IsKindOf(joint, ".?AVJointID@@")) continue;
        out.seats[i].id = Read<Id>(joint, 0x10);
        out.seats[i].name = Name(Ptr(joint, 0x20));
    }
    const char* slot = game::FinishedPose(game::FindComponent(truck, "SkinnedModel"));
    const auto* skeleton = Ptr(slot, 0x20);
    const auto* joints = Ptr(skeleton, 0x38);
    const auto* matrices = Ptr(slot, 0x40);
    const auto n = Read<unsigned>(skeleton, 0x30);
    const auto first = Read<std::uintptr_t>(slot, 0x30), last = Read<std::uintptr_t>(slot, 0x38);
    if (!joints || !matrices || !n || n > 1024 || !first || last <= first || (last-first)/0x30 < n ||
        Read<int>(slot, 0x28) != 3) return out;
    Locations locations;
    for (unsigned j = 0; j < n; ++j) {
        const auto name = Name(Ptr(joints, j*0x20 + 0x10));
        const auto id = Read<Id>(joints, j*0x20);
        for (unsigned i = 0; i < count; ++i) {
            auto& seat = out.seats[i];
            if (seat.matched || !SameJoint(seat.id, id, !name.empty() && seat.name == name)) continue;
            if (seat.name.empty()) seat.name = name;
            float m[12]{};
            if (!game::ReadMemory(static_cast<const char*>(matrices) + j*0x30, m, sizeof(m))) continue;
            Point p{m[3], m[7], m[11]};
            if (!Valid(p) || std::hypot(p[0],p[1],p[2]) < .01) continue;
            seat.local = p;
            seat.matched = true;
            ++out.matched;
            locations.Add(p);
        }
    }
    out.distinct = locations.size;
    return out;
}

void Report(const Map& map, const game::WorldTransform& truck, void* driver) {
    game::WorldTransform rider{};
    const bool have = driver && game::GetWorldTransform(driver, &rider);
    LOG("[vehicle] %s seat map %s: %u references, %u matched, %u distinct positions",
        map.bike ? "bike" : "truck",
        driver ? "driver" : "copy", map.count, map.matched, map.distinct);
    for (unsigned i=0; i<map.count; ++i) {
        const auto& s = map.seats[i];
        if (!s.matched) {
            LOG("[vehicle] seat %u %s: unresolved", i+1, s.name.empty() ? "(no name)" : s.name.c_str());
            continue;
        }
        const auto p = ToWorld(truck.pos, truck.rot, s.local);
        const double gap = have ? Distance(p, {rider.pos[0],rider.pos[1],rider.pos[2]}) : -1;
        LOG("[vehicle] seat %u %s: right %.2f forward %.2f up %.2f m, driver root distance %.2f",
            i+1, s.name.c_str(), s.local[0], s.local[1], s.local[2], gap);
    }
}
}  // namespace

bool Enabled() { return enabled.load(); }
bool Visible() { return Enabled() && visible.load(); }

void Reset() {
    survey = {};
    if (visible.exchange(false) || Enabled()) {
        std::lock_guard lock(guard);
        frame = {};
    }
}

void Tick(void* vehicle, void* driver, std::uint64_t now) {
    if (!vehicle || (!driver && !Enabled())) {
        if (survey.vehicle) Reset();
        return;
    }
    if (vehicle != survey.vehicle || survey.local != (driver != nullptr)) {
        Reset();
        survey.vehicle = vehicle;
        survey.local = driver != nullptr;
        survey.next = now + 400; // let the skeleton finish its first pose
    }
    if (!Enabled() && (survey.tries >= 5 || now < survey.next)) return;
    Frame fresh;
    if (!game::GetWorldTransform(vehicle, &fresh.truck)) return Reset();
    if (now >= survey.next && (survey.tries < 5 || Enabled())) {
        Map m = Measure(vehicle);
        ++survey.tries;
        if (survey.tries == 1 || survey.tries == 5 || m.matched != survey.map.matched)
            Report(m, fresh.truck, driver);
        survey.map = std::move(m);
        survey.next = now + 1000;
    }
    if (!Enabled()) {
        visible = false;
        return;
    }
    fresh.map = survey.map;
    fresh.camera_ok = fresh.map.matched && nametag::Camera(&fresh.camera, &fresh.fov);
    std::lock_guard lock(guard);
    visible = fresh.camera_ok;
    frame = std::move(fresh);
}

void Options() {
    bool on = Enabled();
    if (ImGui::Checkbox("Show vehicle seat joints", &on)) enabled.store(on);
    if (!on) return;
    std::lock_guard lock(guard);
    const Map& m = frame.map;
    if (!m.count) ImGui::TextDisabled("Ride a truck or bike, or stand within 15 m of a partner's vehicle.");
    else {
        ImGui::TextDisabled("%u joints, %u matched, %u distinct positions. Preview only.", m.count, m.matched, m.distinct);
        for (unsigned i=0; i<m.count; ++i)
            ImGui::TextDisabled("%u   %s%s", i+1, m.seats[i].name.c_str(), m.seats[i].matched ? "" : " (unresolved)");
    }
}

void Draw() {
    if (!Visible()) return;
    Frame f;
    {
        std::lock_guard lock(guard);
        f = frame;
    }
    const auto size = ImGui::GetIO().DisplaySize;
    if (!f.camera_ok || size.x <= 0 || size.y <= 0) return;
    auto* draw = ImGui::GetBackgroundDrawList();
    for (unsigned i=0; i<f.map.count; ++i) {
        const auto& s = f.map.seats[i];
        if (!s.matched) continue;
        const auto at = ToWorld(f.truck.pos, f.truck.rot, s.local);
        const auto p = nametag::Project(f.camera, f.fov, size.x, size.y, at.data());
        if (!p.inside) continue;
        const ImVec2 centre(p.x*size.x, p.y*size.y);
        char label[12]{};
        std::snprintf(label, sizeof(label), "%u", i+1);
        auto text = ImGui::CalcTextSize(label);
        const float radius = ImGui::GetFontSize()*.8f;
        draw->AddCircleFilled(centre, radius, IM_COL32(9,25,35,230));
        draw->AddCircle(centre, radius, IM_COL32(88,224,255,255));
        draw->AddText({centre.x - text.x*.5f, centre.y - text.y*.5f}, IM_COL32_WHITE, label);
    }
}
}  // namespace ds2coop::truckseats
