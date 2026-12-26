#include "mod/perks.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>

#include <windows.h>
#include "imgui.h"
#include "mod/abilities.hpp"
#include "mod/cargo.hpp"
#include "mod/castindex.hpp"
#include "mod/castload.hpp"
#include "mod/enemies.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/scanglow.hpp"
#include "mod/session.hpp"
#include "net/roster.hpp"

namespace ds2coop::perks {
namespace {
struct View {
    Character who{};
    Sense sense;
    int twin = -1, hp = -1;
    bool down{}, inside{};
};
std::atomic<bool> linkTwins{}, visible{};
std::mutex lock;
View display;

void Publish(const View& view) {
    std::lock_guard guard(lock);
    display = view;
    visible.store(view.sense.count > 0);
}

Character Identify(const std::array<std::uint8_t, 16>& key) {
    char text[33]{};
    constexpr char digits[] = "0123456789ABCDEF";
    for (std::size_t i = 0; i < key.size(); ++i) {
        text[2*i] = digits[key[i] >> 4];
        text[2*i+1] = digits[key[i] & 15];
    }
    const auto* look = castload::LookOf(text);
    return look ? For(look->who) : Character::none;
}
const char* Sensor(Character who) {
    if (who == Character::fragile) return "Fragile";
    if (who == Character::higgs) return "Higgs";
    return "Tomorrow";
}

// An uncostumed Sam can receive Rainy's repairs. Local abilities still require a live worn entity.
bool ReadPlayer(void* entity, game::WorldTransform& t, Character& who) {
    if (!entity) return false;
    const auto state = game::ReadGameState();
    constexpr auto menus = (1ull << 2) | (1ull << 12) | (1ull << 30);
    constexpr auto down = (1ull << 15) | (1ull << 41) | (1ull << 42);
    if (!state.known || state.loading || state.cutscene || game::PrivateRoom(state) || (state.lo & (menus | down)))
        return false;
    void* parent = nullptr;
    if (!game::ReadMemory(static_cast<char*>(entity) + 0x80, &parent, sizeof(parent)) || parent ||
        !game::GetWorldTransform(entity, &t) || !Point{t.pos[0], t.pos[1], t.pos[2]}.Valid()) return false;
    std::array<std::uint8_t, 16> key{};
    std::uint8_t pieces = 0;
    if (castload::WornCharacter(&key, &pieces)) who = Identify(key);
    return true;
}

// Use received outfits, never debug doubles or the appearance of a recycled puppet.
void ScanParty(View& v, const game::WorldTransform& t, bool accept, bool self, bool link, Time now) {
    const Point here{t.pos[0], t.pos[1], t.pos[2]};
    v.inside = self;
    v.twin = -1;
    if (!SensesBTs(v.who)) v.sense = {};
    if ((!link && (!accept || v.inside)) || !session::Active() || session::Replaying()) return;
    const int me = session::MyPlayer();
    if (me < 0 || me >= net::kMaxPlayers) return;
    for (int i = 0; i < net::kMaxPlayers; ++i) {
        if (me == i || !session::PlayerConnected(i)) continue;
        const auto p = session::ReadParty(i);
        if (!Fresh(GetTickCount64(), p.pose_ms, p.status_ms, p.character_ms) ||
            p.pose.flags != net::Pose::kHasEntity || p.status.cinematic) continue;
        const Character other = Identify(p.character);
        const Point there{p.pose.pos[0], p.pose.pos[1], p.pose.pos[2]};
        if (accept && other == Character::rainy && !p.status.down && abilities::Mending(i, now) && InCorefall(here, there))
            v.inside = true;
        if (!link || !Twins(v.who, other)) continue;
        Sense direction;
        direction.Include(here, there, t.rot[3], t.rot[4], 100000);
        if (!direction.count || (v.twin >= 0 && direction.metres >= v.sense.metres)) continue;
        v.twin = i;
        v.sense = direction;
        v.hp = p.status.hp <= 100 ? p.status.hp : -1;
        v.down = p.status.down;
    }
}

}  // namespace

void Tick(void* entity, Time now) {
    static View v;
    static void *previous = nullptr, *skin = nullptr;
    static Time refresh{};
    game::WorldTransform t{};
    static Exposure exposure;
    static Time partyRefresh{};
    static bool tracking = false;
    static std::vector<std::uint64_t> sensed;  // the BTs outlined now
    Character who{};
    const bool ready = ReadPlayer(entity, t, who);
    abilities::Tick(entity, ready, t, who, now);
    if (!ready && !tracking) return;
    if (ready != tracking || previous != entity || skin != castload::WornEntity() || v.who != who) {
        tracking = ready;
        previous = entity;
        skin = castload::WornEntity();
        if (v.twin >= 0) LOG("[perks] Twin link cleared");
        else if (v.sense.count) LOG("[perks] %s sense cleared", Sensor(v.who));
        exposure = {};
        partyRefresh = 0;
        v = {};
        v.who = who;
        refresh = 0;
        sensed.clear();
        scanglow::MarkBts(sensed);
    }
    if (!ready) {
        Publish(v);
        return;
    }
    const bool accept = !session::Replaying();
    const bool self = who == Character::rainy && abilities::Mending(-1, now);
    const bool link = (who == Character::mama || who == Character::lockne) && linkTwins.load();
    if (now >= partyRefresh || (!accept && !self && v.inside) || (self && !v.inside) || (!link && v.twin >= 0)) {
        const int before = v.twin;
        const bool down = v.down;
        ScanParty(v, t, accept, self, link, now);
        partyRefresh = now + 100;
        if (v.twin >= 0 && (before != v.twin || down != v.down))
            LOG("[perks] Twin link to player %d at %.1f m%s", v.twin + 1, v.sense.metres, v.down ? " (down)" : "");
        else if (v.twin < 0 && before >= 0) LOG("[perks] Twin link cleared");
        if (exposure.Pulse(now, v.inside)) {
            const int changed = game::ApplyCorefall(entity);
            if (changed) LOG("[perks] Corefall mended %d carried case(s) (%s)", changed,
                             who == Character::rainy ? "self" : "near Rainy");
        }
    }
    if (SensesBTs(who)) {
        if (now >= refresh) {
            const int had = v.sense.count;
            enemies::SenseBTs(t, v.sense, sensed);
            scanglow::MarkBts(sensed);
            refresh = now + 200;
            if ((!had && v.sense.count) || (who == Character::higgs && had == 1 && v.sense.count > 1))
                LOG("[perks] %s sensed %d BTs, nearest %.1f m", Sensor(who), v.sense.count, v.sense.metres);
            if (had && !v.sense.count) LOG("[perks] %s sense cleared", Sensor(who));
        }
    }
    Publish(v);
}

void Options(std::string_view name) {
    const auto who = For(name);
    View v;
    {
        std::lock_guard guard(lock);
        v = display;
    }
    if (const char* about = abilities::About(who); *about) ImGui::TextDisabled("%s", about);
    ImGui::TextDisabled("A player who wears Rainy mends your cases while her rain falls: stay within 1.5 m (+2%% per second).");
    if (who == Character::none || who == Character::rainy) return;
    if (who != v.who) {
        ImGui::TextDisabled("Ability available while wearing this look on foot in free roam.");
        return;
    }
    if (who == Character::mama || who == Character::lockne) {
        bool on = linkTwins.load();
        if (ImGui::Checkbox("Twin link", &on)) linkTwins.store(on);
        ImGui::TextDisabled("Find the other twin by direction, distance and health. The dial follows your facing.");
        if (on && v.twin < 0) ImGui::TextDisabled("Waiting for the other twin.");
        return;
    }
    if (SensesBTs(who)) {
        ImGui::TextDisabled("Senses BTs within %.0f m and outlines them in red. The top of the dial is the direction your character faces.", kSenseMetres);
        if (who == Character::higgs) ImGui::TextDisabled("Small dots show other contacts by range. The large dot marks the nearest.");
    }
}

bool Visible() { return visible.load(); }

void Draw() {
    if (!Visible()) return;
    View v;
    {
        std::lock_guard guard(lock);
        v = display;
    }
    const auto& s = v.sense;
    if (!s.count || (v.twin >= 0 && !linkTwins.load())) return;
    const auto screen = ImGui::GetIO().DisplaySize;
    const float unit = ImGui::GetFontSize();
    const float radius = 1.25f * unit;
    const ImVec2 centre(screen.x * .5f, screen.y * .12f);
    auto* pen = ImGui::GetForegroundDrawList();
    const bool alert = v.twin >= 0 ? v.down || (v.hp >= 0 && v.hp < 30) : s.metres < 15;
    const auto accent = alert ? IM_COL32(255,174,85,255) : IM_COL32(139,230,247,255);
    pen->AddCircleFilled(centre, radius + 3, IM_COL32(8,18,29,210));
    pen->AddCircle(centre, radius, IM_COL32(207,232,255,155));
    pen->AddLine({centre.x, centre.y-radius}, {centre.x, centre.y-radius*.7f}, accent, 2);
    const bool swarm = v.who == Character::higgs;
    const float scale = radius * .8f;
    if (swarm) {
        for (int i = 0; i < s.count && i < static_cast<int>(s.dots.size()); ++i)
            pen->AddCircleFilled({centre.x + s.dots[i].x*scale, centre.y - s.dots[i].y*scale},
                                 unit*.1f, IM_COL32(224,235,249,215));
    }
    const float distance = swarm ? scale * float(s.metres / kSenseMetres) : scale;
    pen->AddCircleFilled({centre.x + float(s.right)*distance, centre.y - float(s.forward)*distance},
                         unit*.2f, accent);
    char label[64]{};
    const char* height = s.height > 4 ? "  above" : s.height < -4 ? "  below" : "";
    if (v.twin >= 0) {
        char health[16]{};
        if (v.hp >= 0) std::snprintf(health, sizeof(health), "  %d%%", v.hp);
        std::snprintf(label, sizeof(label), "%s  P%d  %.0f m%s%s", v.who == Character::mama ? "Lockne" : "M\xC3\xA5lingen",
                      v.twin + 1, s.metres, height, v.down ? "  DOWN" : health);
    } else {
        std::snprintf(label, sizeof(label), "%d BT%s   %.0f m%s", s.count, s.count == 1 ? "" : "s", s.metres, height);
    }
    const auto size = ImGui::CalcTextSize(label);
    const ImVec2 corner(centre.x-size.x*.5f, centre.y+radius+6);
    pen->AddRectFilled({corner.x-5, corner.y-2}, {corner.x+size.x+5, corner.y+size.y+2}, IM_COL32(8,18,29,210), 4);
    pen->AddText(corner, accent, label);
}
}  // namespace ds2coop::perks
