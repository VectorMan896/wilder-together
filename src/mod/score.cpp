#include "mod/score.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "mod/session.hpp"
#include "net/score.hpp"

namespace ds2coop::score {
namespace {

using FacilityFn = void(__fastcall*)(void*, const char* facility, void* inst, const char* result);
FacilityFn g_facility = nullptr;

struct Finish {
    net::Score score;
    bool likes = false;  // the game gave its likes: it did finish
};
thread_local std::optional<Finish> t_finish;
net::Score g_told;  // the last order another player finished; g_mutex

std::mutex g_mutex;
net::ScoreBook g_book;  // under g_mutex
std::map<std::uint64_t, int> g_carried;  // lost cargo a guest carries, by order: the guest (under g_mutex)
struct Theirs {
    net::Score score;
    int player = 0;
    std::uint64_t at = 0;
    double metres = -1;
};
std::vector<Theirs> g_theirs;  // game thread

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// The record the grading page reads (0x208 bytes): handle +0, likes rows +0x20 (count) / +0x28, numbers +0x30, damage
// +0x5C, grade +0x5D. Null without one.
char* Record(std::uint64_t handle) {
    char* sys = Rd<char*>(Rd<char*>(game::Get().mission_system_global, 0), 0x10);
    void* find = game::Get().order_record;
    if (!sys || !find) return nullptr;
    __try {
        return reinterpret_cast<char*(__fastcall*)(void*, std::uint64_t)>(find)(sys + 0x410, handle);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// The record also has the pieces delivered +8 (count) and how many there had to be +0x18, and the page's lines from +0xD0, 0x30 bytes each, their
// count at +0x1F0: kind +0x2C, rank +0x2D (GetMissionResultEvaluationRank 0x144E1D0).
constexpr std::size_t kLines = 0xD0, kLine = 0x30, kLineCount = 0x1F0, kLineKind = 0x2C;
int Lines(const char* r) { return std::clamp(Rd<std::int32_t>(r, kLineCount), 0, static_cast<std::int32_t>(net::kMaxRanks)); }

void ReadPage(net::Score* s) {
    const char* r = Record(s->handle);
    const auto n = Rd<std::int32_t>(r, 0x20);
    const char* rows = Rd<const char*>(r, 0x28);
    if (!r || !rows || n <= 0 || n > 512) return;
    std::vector<net::ScoreRow> read(static_cast<std::size_t>(n));
    if (!game::ReadMemory(rows, read.data(), read.size() * sizeof(net::ScoreRow))) return;
    s->rows = std::move(read);
    s->numbers = Rd<std::array<std::uint8_t, 16>>(r, 0x30);
    s->damage = Rd<std::uint8_t>(r, 0x5C), s->grade = Rd<std::uint8_t>(r, 0x5D);
    for (int i = 0; i < Lines(r); ++i) s->ranks.push_back(Rd<std::array<std::uint8_t, 2>>(r, kLines + i * kLine + kLineKind));
    std::erase_if(s->ranks, [](const auto& k) { return k[1] > 4; });
}

// The game's own copy of a row list allocates in its heap and frees the old one.
bool WriteRecord(char* r, const net::Score& s) {
    void* assign = game::Get().order_rows_assign;
    if (!r || !assign) return false;
    struct {
        const void* rows;
        std::int32_t count;
    } view{s.rows.data(), static_cast<std::int32_t>(s.rows.size())};
    __try {
        reinterpret_cast<void*(__fastcall*)(void*, const void*)>(assign)(r + 0x20, &view);
        std::memcpy(r + 0x30, s.numbers.data(), 16);
        r[0x5C] = static_cast<char>(s.damage), r[0x5D] = static_cast<char>(s.grade);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// `r`: a record just written to. The value written beside a line's rank (as "0/2") stays this game's own.
void WriteLines(char* r, const net::Score& s) {
    std::string lines;
    for (int i = 0; i < Lines(r); ++i) {
        char* line = r + kLines + i * kLine + kLineKind;
        for (const auto& k : s.ranks)
            if (k[0] == static_cast<std::uint8_t>(line[0])) {
                lines += " " + std::to_string(k[0]) + ":" + std::to_string(line[1]) + ">" + std::to_string(k[1]);
                line[1] = static_cast<char>(k[1]);
            }
    }
    // Cargo that did not go through this game's hand-in counts as wholly damaged (0x13B95C0): none was asked for, then.
    const int had = *reinterpret_cast<std::int32_t*>(r + 8), wanted = *reinterpret_cast<std::int32_t*>(r + 0x18);
    if (!had && s.delivered) *reinterpret_cast<std::int32_t*>(r + 0x18) = 0;
    LOG("[score] the page's lines of %016llX (kind:rank here>theirs):%s; pieces here %d of %d, theirs %u",
        static_cast<unsigned long long>(s.handle), lines.empty() ? " none" : lines.c_str(), had, wanted, s.delivered);
}

bool WritePage(const net::Score& s) {
    char* r = Record(s.handle);
    if (!WriteRecord(r, s)) return false;
    WriteLines(r, s);
    return true;
}

std::uint32_t Total(const net::Score& s) { return s.likes[0] + s.likes[1] + s.likes[2] + s.likes[3] + s.likes[4]; }

bool AddLikes(const net::Score& s) {
    std::uint64_t likes[5];
    std::copy(s.likes.begin(), s.likes.end(), likes);
    if (std::all_of(std::begin(likes), std::end(likes), [](std::uint64_t l) { return !l; })) return true;
    void* add = game::Get().add_likes;
    if (!add) return false;
    __try {
        reinterpret_cast<void(__fastcall*)(const std::uint64_t*)>(add)(likes);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// As the game's own (0xB32C20): points +0x38 f64, pieces +0x40 u32, with its caps. The lookup reads only the id at +0x28.
bool AddPoints(const net::Score& s) {
    if (!s.facility || (s.points <= 0 && !s.delivered)) return true;
    void* find = game::Get().facility_record;
    if (!find) return false;
    alignas(8) char facility[0x30] = {};
    std::memcpy(facility + 0x28, &s.facility, 4);
    __try {
        char* r = reinterpret_cast<char*(__fastcall*)(void*, const void*)>(find)(nullptr, facility);
        if (!r) return false;
        auto& points = *reinterpret_cast<double*>(r + 0x38);
        auto& pieces = *reinterpret_cast<std::uint32_t*>(r + 0x40);
        points = std::min(points + s.points, 9999999.9);
        pieces = std::min(pieces + s.delivered, 99999u);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void LogScore(const char* what, const net::Score& s) {
    LOG("[score] %s %016llX: likes %u %u %u %u %u, facility %08X points %.1f pieces %u, grade %u, %zu row(s)", what,
        static_cast<unsigned long long>(s.handle), s.likes[0], s.likes[1], s.likes[2], s.likes[3], s.likes[4], s.facility, s.points,
        s.delivered, s.grade, s.rows.size());
}

// result: the pieces +8 (count) / +0x10, 0x20 bytes each, +8 the piece's data with its points at +0x60.
void __fastcall FacilityDetour(void* a, const char* facility, void* inst, const char* result) {
    if (t_finish && facility) {
        net::Score& s = t_finish->score;
        s.facility = Rd<std::uint32_t>(facility, 0x28);
        const int n = std::clamp(Rd<std::int32_t>(result, 8), 0, 4096);
        const char* pieces = Rd<const char*>(result, 0x10);
        s.delivered = static_cast<std::uint16_t>(n);
        for (int i = 0; i < n; ++i) s.points += std::max(0.0f, Rd<float>(Rd<const char*>(pieces, i * 0x20 + 8), 0x60));
    }
    g_facility(a, facility, inst, result);
}

// The page showed the host's own C after "the grading page shows theirs" (2026-12-26 23:30:55): it is looked at once a second for a
// minute, and written again when the game made the record anew. No record: the page shows a C (0x144E190 answers 1).
struct Page {
    net::Score best;
    std::uint64_t until = 0, next = 0;
    int seen = -2;
};
Page g_page;  // game thread
void WatchPage(std::uint64_t now) {
    if (now >= g_page.until || now < g_page.next) return;
    g_page.next = now + 1000;
    const char* r = Record(g_page.best.handle);
    const int grade = r ? Rd<std::uint8_t>(r, 0x5D) : -1;
    if (grade != g_page.seen)
        LOG("[score] the page's record of %016llX: %s, grade %d, wanted %u", static_cast<unsigned long long>(g_page.best.handle),
            r ? "there" : "GONE", grade, g_page.best.grade);
    g_page.seen = grade;
    if (r && grade != g_page.best.grade) WritePage(g_page.best), g_page.seen = -2;
}

void Give(const net::Score& missing, int player, bool page_due, bool page_done) {
    const bool likes = AddLikes(missing), points = AddPoints(missing);
    LogScore("added here:", missing);
    LOG("[score] from player %d's score%s%s%s", player + 1, likes ? "" : "; the likes FAILED", points ? "" : "; no such facility here",
        !page_due ? "" : page_done ? "; the grading page shows theirs" : "; the grading page could not be changed");
}

// True once `t` is dealt with.
bool Apply(const Theirs& t, std::uint64_t now) {
    using Step = net::ScoreBook::Step;
    const bool taken = orderlog::Taken(t.score.handle);  // this player still hands in their own
    net::ScoreBook::Owed o;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        o = g_book.Take(t.score, t.at, now, taken, orderlog::JoinsScene(t.metres), session::MyPlayer());
    }
    if (o.step == Step::wait) return false;
    if (o.step == Step::in_progress || o.step == Step::not_near || o.step == Step::their_extra)
        LOG("[score] %016llX of player %d: nothing added, %s", static_cast<unsigned long long>(t.score.handle), t.player + 1,
            o.step == Step::in_progress ? "it is still in progress here"
            : o.step == Step::not_near  ? "you were not near" : "lost cargo is an extra of who carried it");
    else {
        if (o.page) g_page = {o.best, now + 60000};
        Give(o.missing, t.player, o.page, o.page && WritePage(o.best));
    }
    return true;
}

}  // namespace

Finishing::Finishing(std::uint64_t handle, const std::uint8_t* uuid) {
    if (!session::PartnerConnected()) return;
    t_finish.emplace();
    t_finish->score.handle = handle;
    std::memcpy(t_finish->score.uuid.data(), uuid, 16);
    int carrier = 0;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (const auto it = g_carried.find(handle); it != g_carried.end()) carrier = it->second, g_carried.erase(it);
    }
    if (carrier && session::GetStatus().list[carrier].present) t_finish->score.carrier = static_cast<std::uint8_t>(carrier);
}

Finishing::~Finishing() {
    if (!t_finish) return;
    const Finish f = *std::exchange(t_finish, std::nullopt);
    if (!f.likes) return;
    net::Score s = f.score;
    ReadPage(&s);
    LogScore("finished here:", s);
    {  // a better one was told before: on the page before the game goes on to it
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_told.handle == s.handle && g_told.uuid == s.uuid && Total(g_told) > Total(s)) WritePage(g_told);
    }
    if (s.carrier) LOG("[score] player %d carried this lost cargo: the likes are theirs, not yours", s.carrier + 1);
    session::QueueScore(s);
    const std::uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_mutex);
    g_book.Finished(s, now);
}

void Carried(std::uint64_t handle, int player) {
    if (!net::LostCargo(handle)) return;
    std::lock_guard<std::mutex> l(g_mutex);
    if (player) g_carried[handle] = player;
    else g_carried.erase(handle);
}

bool NoteLikes(const std::uint64_t (&likes)[5]) {
    if (!t_finish) return false;
    t_finish->likes = true;
    for (int c = 0; c < 5; ++c)
        t_finish->score.likes[c] = static_cast<std::uint32_t>(std::min<std::uint64_t>(likes[c], net::kMaxScoreLikes));
    return t_finish->score.carrier != 0;
}

void Tick(std::uint64_t now) {
    std::vector<session::PartnerScore> in;
    session::TakePartnerScores(&in);
    for (session::PartnerScore& p : in) {
        LogScore("told of", p.score);
        if (!net::LostCargo(p.score.handle)) {
            std::lock_guard<std::mutex> l(g_mutex);
            g_told = p.score;
        }
        g_theirs.push_back({std::move(p.score), p.player, now, orderlog::MetresFrom(p.player)});
    }
    std::erase_if(g_theirs, [&](const Theirs& t) { return Apply(t, now); });
    WatchPage(now);
}

void Install() {
    const game::Addresses& a = game::Get();
    if (a.facility_add) hooks::Create("facility_add", reinterpret_cast<FacilityFn>(a.facility_add), &FacilityDetour, &g_facility);
    LOG("[score] likes and scores are shared%s%s%s", a.order_record && a.order_rows_assign ? "" : "; not the grading page: an address is missing",
        g_facility && a.facility_record ? "" : "; not the connection points: an address is missing", a.add_likes ? "" : "; NOT the likes");
}

}  // namespace ds2coop::score
