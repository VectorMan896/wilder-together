#include "mod/truckbones.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::truckbones {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

using Id = std::array<std::uint8_t, 16>;
using Pose = std::vector<std::array<float, 12>>;

std::string Name(const void* text) {
    char b[96]{};
    if (!text || !game::ReadMemory(text, b, sizeof(b) - 1)) return "";
    for (const char* c = b; *c; ++c)
        if (*c < ' ' || *c > '~') return "";
    return b;
}

// The finished pose, as truckseats.cpp reads it: the skeleton at +0x20 (count +0x30, joints of 0x20 bytes at +0x38), 3x4 matrices at +0x40.
bool ReadPose(void* truck, const void** joints, Pose* out) {
    const char* slot = game::FinishedPose(game::FindComponent(truck, "SkinnedModel"));
    const void* skeleton = Rd<void*>(slot, 0x20);
    const auto n = Rd<std::uint32_t>(skeleton, 0x30);
    const auto first = Rd<std::uintptr_t>(slot, 0x30), last = Rd<std::uintptr_t>(slot, 0x38);
    const void* matrices = Rd<void*>(slot, 0x40);
    *joints = Rd<void*>(skeleton, 0x38);
    if (!*joints || !matrices || !n || n > 1024 || !first || last <= first || (last - first) / 0x30 < n || Rd<int>(slot, 0x28) != 3) return false;
    out->resize(n);
    return game::ReadMemory(matrices, out->data(), n * 0x30);
}

// DSTruckSoundResource +0x1A0: the joint the game calls the passenger's seat.
bool PassengerJoint(void* truck, Id* out) {
    const void* res = Rd<void*>(Rd<void*>(Rd<void*>(truck, 0x68), 0), 0x20);
    for (std::size_t off = 0x20; res && off < 0xC00; off += 8) {
        const void* sound = Rd<void*>(res, off);
        if (!sound || !game::IsKindOf(sound, ".?AVDSTruckSoundResource@@")) continue;
        const void* joint = Rd<void*>(sound, 0x1A0);
        if (!joint || !game::IsKindOf(joint, ".?AVJointID@@")) return false;
        return *out = Rd<Id>(joint, 0x10), true;
    }
    return false;
}

struct Watch {
    void* truck = nullptr;
    Pose from;
    std::vector<float> moved, turned;  // the most since `from`
    unsigned long long since = 0, until = 0;
    const char* what = "";
} g_watch;
bool g_listed = false;

void List(void* truck) {
    const void* joints = nullptr;
    Pose pose;
    if (!ReadPose(truck, &joints, &pose)) return;
    g_listed = true;
    Id seat{};
    const bool has_seat = PassengerJoint(truck, &seat);
    LOG("[passenger] the truck has %zu joints; the game's passenger seat joint: %s", pose.size(), has_seat ? "named" : "none found");
    for (std::size_t j = 0; j < pose.size(); ++j) {
        const char* at = static_cast<const char*>(joints) + j * 0x20;
        const bool is_seat = has_seat && Rd<Id>(at, 0) == seat;
        const auto& m = pose[j];
        LOG("[passenger] joint %zu %s, parent %d: right %.2f forward %.2f up %.2f%s", j, Name(Rd<void*>(at, 0x10)).c_str(), Rd<std::int16_t>(at, 0x1C), m[3], m[7], m[11],
            is_seat ? " = PASSENGER SEAT" : "");
    }
}

void Start(void* truck, const char* what, unsigned long long now, unsigned long long ms) {
    const void* joints = nullptr;
    g_watch = {};
    if (!ReadPose(truck, &joints, &g_watch.from)) return;
    g_watch.truck = truck, g_watch.what = what, g_watch.since = now, g_watch.until = now + ms;
    g_watch.moved.assign(g_watch.from.size(), 0), g_watch.turned.assign(g_watch.from.size(), 0);
}

void Report() {
    const void* joints = nullptr;
    Pose pose;
    std::vector<std::size_t> order;
    for (std::size_t j = 0; j < g_watch.moved.size(); ++j)
        if (g_watch.moved[j] > 0.02f || g_watch.turned[j] > 0.05f) order.push_back(j);
    std::sort(order.begin(), order.end(), [](std::size_t a, std::size_t b) { return g_watch.moved[a] > g_watch.moved[b]; });
    LOG("[passenger] joints that moved while %s: %zu of %zu", g_watch.what, order.size(), g_watch.moved.size());
    if (ReadPose(g_watch.truck, &joints, &pose) && pose.size() == g_watch.moved.size())
        for (std::size_t i = 0; i < order.size() && i < 40; ++i)
            LOG("[passenger]   joint %zu %s: %.2f m, turned %.2f", order[i], Name(Rd<void*>(static_cast<const char*>(joints) + order[i] * 0x20, 0x10)).c_str(),
                g_watch.moved[order[i]], g_watch.turned[order[i]]);
    g_watch = {};
}

}  // namespace

void Tick(void* riding, unsigned long long now) {
    static void* s_riding = nullptr;
    static int s_reports = 0;
    if (riding && !game::IsKindOf(riding, ".?AVDSVehicleTruck@@")) riding = nullptr;
    if (riding && !g_listed) List(riding);
    // Your body leaves the truck at the end of getting out, so that is watched from the last look of the drive on.
    if (riding != s_riding) {
        if (g_watch.truck) Report(), ++s_reports;
        if (riding && s_reports < 12) Start(riding, "you got in", now, 4000);
        s_riding = riding;
    }
    if (!g_watch.truck) return;
    if (!game::IsKindOf(g_watch.truck, ".?AVDSVehicleTruck@@")) return void(g_watch = {});
    const void* joints = nullptr;
    Pose pose;
    if (!ReadPose(g_watch.truck, &joints, &pose) || pose.size() != g_watch.from.size()) return;
    for (std::size_t j = 0; j < pose.size(); ++j) {
        const auto &a = g_watch.from[j], &b = pose[j];
        g_watch.moved[j] = std::max(g_watch.moved[j], std::hypot(b[3] - a[3], b[7] - a[7], b[11] - a[11]));
        float turn = 0;
        for (int k : {0, 1, 2, 4, 5, 6, 8, 9, 10}) turn = std::max(turn, std::fabs(b[k] - a[k]));
        g_watch.turned[j] = std::max(g_watch.turned[j], turn);
    }
    if (now < g_watch.until) return;
    Report(), ++s_reports;
    if (riding) Start(riding, "you drove and got out", now, 3600000);
}

}  // namespace ds2coop::truckbones
