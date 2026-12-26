#include "mod/likes.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>

#include "imgui.h"
#include "mod/config.hpp"
#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "mod/session.hpp"
#include "net/likes.hpp"

namespace ds2coop::likes {
namespace {

constexpr double kNearMetres = 10;
constexpr int kService = 3;  // the category a player's like counts for

int g_key = 0;
std::string g_key_name;
std::atomic<bool> g_pressed{false};
std::mutex g_mutex;
net::Likes g_mine;  // under g_mutex: for the board
bool g_have_mine = false;

// The likes received, the total the game's own screens show (docs/re/likes.md): another counter than the porter likes.
char* Manager() {
    void* m = nullptr;
    void* at = game::Get().likes_manager_global;
    return at && game::ReadMemory(at, &m, sizeof(m)) ? static_cast<char*>(m) : nullptr;
}

bool ReadReceived(std::uint64_t (&parts)[2]) {  // in the game, online
    const char* m = Manager();
    return m && game::ReadMemory(m + 0x20, parts, sizeof(parts)) && parts[0] <= net::kMaxReceived && parts[1] <= net::kMaxReceived;
}

// One more from another player, as the game counts an online like (0x1E05FD7): the total and what was added to it.
bool AddReceived() {
    std::uint64_t parts[2];
    if (!ReadReceived(parts)) return false;
    char* m = Manager();
    std::uint64_t added = 0;
    if (!m || !game::ReadMemory(m + 0x38, &added, 8)) return false;
    const std::uint64_t total = std::min(parts[1] + 1, net::kMaxReceived);
    added = std::min(added + 1, net::kMaxReceived);
    return game::WriteMemory(m + 0x28, &total, 8) && game::WriteMemory(m + 0x38, &added, 8);
}

// Through the game's own function, as a delivery's likes: it applies the difficulty and its cap.
bool CallAddLikes(std::uint64_t service) {
    void* add = game::Get().add_likes;
    if (!add) return false;
    std::uint64_t likes[5] = {};
    likes[kService] = service;
    __try {
        reinterpret_cast<void(__fastcall*)(const std::uint64_t*)>(add)(likes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game cuts off fractions, and a difficulty that lowers likes may make 1 nothing: then a little more is given.
bool AddOne() {
    std::array<std::uint64_t, 5> before{}, after{};
    std::array<std::uint8_t, 5> levels{};
    if (!orderlog::ReadPorter(&before, &levels)) return false;
    for (std::uint64_t give = 1; give <= 5; ++give) {
        if (!CallAddLikes(give) || !orderlog::ReadPorter(&after, &levels)) return false;
        if (after[kService] > before[kService]) return true;
    }
    return false;
}

void Give(std::uint64_t now) {
    static net::LikeLimit limits[session::kMaxPlayers];
    int nearest = -1;
    double metres = kNearMetres;
    for (int p = 0; p < session::kMaxPlayers; ++p) {
        if (p == session::MyPlayer() || !session::PlayerConnected(p)) continue;
        const double m = orderlog::MetresFrom(p);
        if (m >= 0 && m <= metres) nearest = p, metres = m;
    }
    if (nearest < 0) {
        feed::Post("No player near enough to like");
        return;
    }
    const std::string name = session::DisplayName(nearest);
    if (!limits[nearest].Take(now)) {
        feed::Post("You liked %s enough for now", name.c_str());
        return;
    }
    session::QueueLike(nearest);
    feed::Post("You gave %s a like", name.c_str());
    LOG("[likes] given to player %d, %.1f m away", nearest + 1, metres);
}

void Receive() {
    static net::LikeLimit limits[session::kMaxPlayers] = {net::LikeLimit{55000}, net::LikeLimit{55000}, net::LikeLimit{55000},
                                                           net::LikeLimit{55000}};
    std::vector<session::PartnerLike> in;
    session::TakeLikes(&in);
    for (const session::PartnerLike& l : in) {
        const bool allowed = limits[l.player].Take(l.at);
        const bool added = allowed && AddOne();
        const bool total = allowed && AddReceived();
        LOG("[likes] from player %d: %s; the likes received %s", l.player + 1, added ? "added" : allowed ? "FAILED" : "too many in a minute, not added",
            total ? "+1" : "unchanged");
        if (added) feed::Post("%s gave you a like", session::DisplayName(l.player).c_str());
    }
}

}  // namespace

void Install(const std::string& key) {
    g_key = OverlayKeyCode(key);
    g_key_name = key;
    LOG("[likes] %s", g_key ? (key + " gives the nearest player a like").c_str() : "no key to give likes (like_key=off)");
}

void OnKey(int vk) {
    if (g_key && vk == g_key) g_pressed = true;
}

int Key() { return g_key; }

void Tick(bool ready, bool playing, std::uint64_t now) {
    static net::LikesEarned earned;
    static bool was_active = false, s_loaded = true;
    const bool active = session::Active();
    if (active && !was_active) earned.Restart();
    was_active = active;
    const bool pressed = g_pressed.exchange(false);
    if (!ready) {
        s_loaded = true;
        earned.Pause();  // the next save's total is not earned
        return;
    }
    if (active && playing) Receive();
    if (pressed && playing && session::PartnerConnected()) Give(now);
    static std::uint64_t s_ms = 0;
    if (now - s_ms < 250) return;
    s_ms = now;
    net::Likes l;
    if (!orderlog::ReadPorter(&l.likes, &l.levels)) return;
    std::uint64_t parts[2] = {};
    const bool have = ReadReceived(parts);
    l.received = std::min(parts[0] + parts[1], net::kMaxReceived);
    if (std::exchange(s_loaded, false))  // does a new game start at 0, or with the last world's?
        LOG("[likes] a world is loaded: porter likes %llu; the likes received %llu in the game, %llu online%s", l.Total(), parts[0], parts[1],
            have ? "" : " (NOT read)");
    l.session = earned.Add(l.Total());
    if (active) session::PublishLikes(l);
    std::lock_guard<std::mutex> lock(g_mutex);
    g_mine = l, g_have_mine = true;
}

void Draw(float wrap) {
    ImGui::SeparatorText("Likes");
    static const char* const kColumns[] = {"Player", "Likes received", "Porter likes", "This session", "Delivery", "Battle", "Stealth", "Service", "Bridge link"};
    if (ImGui::BeginTable("##likes", int(std::size(kColumns)), ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        for (const char* c : kColumns) ImGui::TableSetupColumn(c);
        ImGui::TableHeadersRow();
        const int me = session::Active() ? session::MyPlayer() : -1;
        const auto row = [](const std::string& name, const net::Likes* l) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            if (!l) {
                ImGui::TextDisabled("...");
                return;
            }
            ImGui::Text("%llu", static_cast<unsigned long long>(l->received));
            ImGui::TableNextColumn();
            ImGui::Text("%llu", static_cast<unsigned long long>(l->Total()));
            ImGui::TableNextColumn();
            ImGui::Text("+%u", l->session);
            for (const std::uint8_t level : l->levels) {
                ImGui::TableNextColumn();
                ImGui::Text("level %u", unsigned(level));
            }
        };
        net::Likes mine;
        bool have = false;
        {
            std::lock_guard<std::mutex> lock(g_mutex);
            mine = g_mine, have = g_have_mine;
        }
        if (me < 0) row("You", have ? &mine : nullptr);
        for (int p = 0; me >= 0 && p < session::kMaxPlayers; ++p) {
            if (p == me) {
                row(session::DisplayName(p) + " (you)", have ? &mine : nullptr);
            } else if (session::PlayerConnected(p)) {
                net::Likes theirs;
                const bool known = session::ReadLikes(p, &theirs);
                row(session::DisplayName(p), known ? &theirs : nullptr);
            }
        }
        ImGui::EndTable();
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    if (g_key)
        ImGui::TextDisabled("%s gives the nearest player (within %.0f m) a like. It counts in their own game, at most %d a minute.",
                            g_key_name.c_str(), kNearMetres, int(net::kLikesPerMinute));
    ImGui::PopTextWrapPos();
}

// The likes of a building or a sign: its record's three counters together, as the game does (0x1E087F0): from others (+8), given here (+0xC)
// and by the world's own porters (+0x10). False: no record, or its lock is held.
bool ReadRecord(std::uint32_t id, std::int32_t* all, std::int32_t* others) {
    char* m = Manager();
    if (!m || !id) return false;
    bool found = false;
    __try {
        auto* lock = reinterpret_cast<PSRWLOCK>(m + 0x10);
        if (!TryAcquireSRWLockExclusive(lock)) return false;
        __try {
            const char* list = *reinterpret_cast<char* const*>(m);
            const std::int32_t n = list ? *reinterpret_cast<const std::int32_t*>(list) : 0;
            const std::int32_t* const* records = list ? *reinterpret_cast<const std::int32_t* const* const*>(list + 8) : nullptr;
            for (std::int32_t i = 0; i < n && !found; ++i) {
                const std::int32_t* r = records[i];
                if (!r || static_cast<std::uint32_t>(r[0]) != id) continue;
                const std::int64_t sum = std::int64_t{r[2]} + r[3] + r[4];
                if (sum < 0) break;
                *all = static_cast<std::int32_t>(std::min<std::int64_t>(sum, 10'000'000)), found = true;
                if (others) *others = r[2];
            }
        } __finally {
            ReleaseSRWLockExclusive(lock);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return found;
}

// Through the function the game's online system uses for other players' (0x1E05920).
bool AddToRecord(std::uint32_t id, std::int32_t add) {
    std::int32_t all = 0, others = 0;
    void* set = game::Get().set_record_likes;
    if (!set || !ReadRecord(id, &all, &others)) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(void*, std::uint32_t, std::uint32_t)>(set)(nullptr, id, static_cast<std::uint32_t>(others + add));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace ds2coop::likes
