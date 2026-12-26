#include "mod/nametag.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "mod/bodies_logic.hpp"
#include "mod/floor.hpp"
#include "mod/log.hpp"
#include "mod/porters.hpp"
#include "mod/scanglow.hpp"
#include "mod/session.hpp"

namespace ds2coop::nametag {
std::atomic<int> g_mode{kAfterScan};

namespace {
constexpr double kAbove = 2.1;  // metres over the feet
constexpr double kCargoAbove = 0.5, kCargoMetres = 80, kCargoApart = 3;  // pieces dropped together get one name
constexpr double kCargoNear = 6;  // this close the name shows without a scan
constexpr std::size_t kMostCargo = 12;

struct Tag {
    double at[3];
    double metres;
    std::string name;
    bool cargo = false;
};
struct Frame {
    game::WorldTransform camera;
    float hfov = 0;
    std::vector<Tag> tags;
};
std::mutex g_mutex;
Frame g_frame;  // under g_mutex
std::atomic<bool> g_draw{false};

// The game's own script calls: Player.GetLastFrameCameraTransform and Player.GetCameraHorizontalFOV.
bool ReadCamera(void* player, game::WorldTransform* camera, float* hfov) {
    using TransformFn = void*(__fastcall*)(void* out, void* player);
    using FovFn = float(__fastcall*)(void* player);
    const auto& a = game::Get();
    __try {
        reinterpret_cast<TransformFn>(a.camera_transform)(camera, player);
        *hfov = reinterpret_cast<FovFn>(a.camera_hfov)(player);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void Hide() {
    g_draw = false;
}

bool NearDropped(const double me[3]) {
    const auto all = floor::DroppedPieces();
    return std::any_of(all.begin(), all.end(), [&](const floor::DroppedPiece& p) {
        return std::hypot(p.pos[0] - me[0], p.pos[1] - me[1], p.pos[2] - me[2]) <= kCargoNear;
    });
}

// Who dropped the cargo your scan found (from: where you scanned) or you stand at, the nearest first.
void TagCargo(const double me[3], const double from[3], std::int32_t yaw, unsigned long long since_scan, std::vector<Tag>* tags) {
    std::vector<Tag> found;
    for (const floor::DroppedPiece& p : floor::DroppedPieces()) {
        const double dx = p.pos[0] - from[0], dy = p.pos[1] - from[1], metres = std::hypot(dx, dy, p.pos[2] - from[2]);
        const bool near_you = std::hypot(p.pos[0] - me[0], p.pos[1] - me[1], p.pos[2] - me[2]) <= kCargoNear;
        if (near_you || (since_scan && metres <= kCargoMetres && since_scan >= scanglow::WaveMs(metres) && scanglow::InScan(dx, dy, yaw)))
            found.push_back({{p.pos[0], p.pos[1], p.pos[2] + kCargoAbove}, metres, "Dropped by " + p.name, true});
    }
    std::sort(found.begin(), found.end(), [](const Tag& a, const Tag& b) { return a.metres < b.metres; });
    std::vector<Tag> kept;
    for (Tag& t : found) {
        const bool shown = std::any_of(kept.begin(), kept.end(), [&](const Tag& k) {
            return k.name == t.name && std::hypot(k.at[0] - t.at[0], k.at[1] - t.at[1], k.at[2] - t.at[2]) < kCargoApart;
        });
        if (!shown && kept.size() < kMostCargo) kept.push_back(std::move(t));
    }
    tags->insert(tags->end(), std::make_move_iterator(kept.begin()), std::make_move_iterator(kept.end()));
}
}  // namespace

bool Camera(game::WorldTransform* at, float* hfov) {
    const auto& a = game::Get();
    if (!a.camera_transform || !a.camera_hfov) return false;
    void* player = game::LocalPlayer();
    return player && ReadCamera(player, at, hfov) && *hfov > 1 && *hfov < 179;
}

void Tick(const game::GameState& w, const net::Pose& mine, int scans, std::int32_t yaw, unsigned long long now) {
    static int last_scans = -1;
    static unsigned long long until = 0;
    static scanglow::ScanReach reach;
    static double from[3] = {};  // where you scanned
    static bool told = false;
    const bool scanned = scans >= 0 && last_scans >= 0 && scans != last_scans;
    if (scans >= 0) last_scans = scans;
    if (scanned) until = now + kScanMs, reach = {}, told = false, std::copy(mine.pos, mine.pos + 3, from);
    const int mode = g_mode;
    const auto& a = game::Get();
    static bool broken = false;
    scanglow::Tick(mode != kOff && now < until && w.known && !w.loading && !w.cutscene, scanned, yaw, now);
    const bool paused = (w.lo & (1ull << 30 | 1ull << 2)) != 0;  // SystemPause, PauseMenu
    const bool near_cargo = porters::On() && NearDropped(mine.pos);
    if (broken || mode == kOff || (mode == kAfterScan && now >= until && !near_cargo) || !w.known || w.loading || w.cutscene || paused ||
        mine.flags != net::Pose::kHasEntity || !session::PartnerConnected() || !a.camera_transform || !a.camera_hfov)
        return Hide();
    void* player = game::LocalPlayer();
    Frame f;
    if (!player) return Hide();
    if (!ReadCamera(player, &f.camera, &f.hfov)) {
        broken = true;
        LOG("[tag] reading the camera failed: no tags in this run");
        return Hide();
    }
    if (!(f.hfov > 1 && f.hfov < 179)) return Hide();
    const int me = session::MyPlayer();
    // Since your scan, less the time the glow takes to fade in: names come together with it. 0 while there is none.
    const unsigned long long started = until - kScanMs + scanglow::kFadeInMs, since = now < until && now > started ? now - started : 0;
    for (int i = 0; i < session::kMaxPlayers; ++i) {
        if (i == me || !session::PlayerConnected(i)) continue;
        const auto peer = session::ReadParty(i);
        if (!peer.pose_ms || now > peer.pose_ms + 1250 || peer.pose.flags != net::Pose::kHasEntity) continue;
        Tag t;
        // Over the body as it is drawn here; where they say they are while there is none.
        game::WorldTransform at;
        void* body = game::BodyInSlot(bodies::SlotOfPlayer(i + 1, me + 1));
        const bool drawn = body && game::GetWorldTransform(body, &at);
        for (int k = 0; k < 3; ++k) t.at[k] = drawn ? at.pos[k] : peer.pose.pos[k];
        t.metres = std::hypot(t.at[0] - mine.pos[0], t.at[1] - mine.pos[1], t.at[2] - mine.pos[2]);
        if (mode == kAfterScan && !reach.At(i, mine.pos, t.at, yaw, since)) continue;  // not found by the scan, or not yet
        t.at[2] += kAbove;
        t.name = session::DisplayName(i);
        f.tags.push_back(std::move(t));
    }
    const std::size_t people = f.tags.size();
    if ((since || near_cargo) && porters::On()) TagCargo(mine.pos, from, yaw, since, &f.tags);
    if (f.tags.size() == people && now >= until) told = false;  // walked away: the next one is logged
    if (static int named = 0; f.tags.size() > people && !told && named < 40 && ++named) {
        told = true;
        const Tag& t = f.tags[people];
        const Spot s = Project(f.camera, f.hfov, 16, 9, t.at);
        LOG("[tag] %s %zu dropped piece(s) or pile(s): \"%s\" at %.0f m, on the screen at %.2f %.2f (%s)", since ? "your scan names" : "near you,", f.tags.size() - people,
            t.name.c_str(), t.metres, s.x, s.y, s.inside ? "in view" : "out of view");
    }
    static int logged = 0;
    if ((scanned || !g_draw) && people && logged < 40 && ++logged) {
        const Tag& t = f.tags.front();
        const Spot s = Project(f.camera, f.hfov, 16, 9, t.at), own = Project(f.camera, f.hfov, 16, 9, mine.pos);
        LOG("[tag] %zu tag(s) %s: %s at %.0f m, on the screen at %.2f %.2f (%s); you at %.2f %.2f (%s), view %.0f degrees",
            people, scanned ? "after your scan" : "on", t.name.c_str(), t.metres, s.x, s.y, s.inside ? "in view" : "out of view",
            own.x, own.y, own.inside ? "in view" : "out of view", f.hfov);
    }
    const bool any = !f.tags.empty();
    {
        std::lock_guard lock(g_mutex);
        g_frame = std::move(f);
    }
    g_draw = any;
}

bool Visible() { return g_draw; }

void Draw() {
    if (!g_draw) return;
    Frame f;
    {
        std::lock_guard lock(g_mutex);
        f = g_frame;
    }
    const auto size = ImGui::GetIO().DisplaySize;
    auto* d = ImGui::GetBackgroundDrawList();
    const float em = ImGui::GetFontSize();
    for (const Tag& t : f.tags) {
        const Spot s = Project(f.camera, f.hfov, size.x, size.y, t.at);
        if (t.cargo && !s.inside) continue;  // only teammates are pointed to at the edge
        char head[160];
        if (t.cargo) std::snprintf(head, sizeof(head), "%s", t.name.c_str());
        else std::snprintf(head, sizeof(head), "%s  %.0f m", t.name.c_str(), t.metres);
        const float half = ImGui::CalcTextSize(head).x / 2;
        const ImVec2 p{std::clamp(s.x * size.x, half, std::max(half, size.x - half)) - half,
                       std::clamp(s.y * size.y - em, 0.0f, std::max(0.0f, size.y - em * 1.2f))};
        d->AddText({p.x + 1, p.y + 1}, IM_COL32(0, 0, 0, 200), head);
        d->AddText(p, IM_COL32(230, 238, 242, 235), head);
    }
}

}  // namespace ds2coop::nametag
