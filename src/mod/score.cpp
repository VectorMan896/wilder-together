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
using PointsFn = void(__fastcall*)(void*, const char* add);
PointsFn g_points = nullptr;

struct Finish {
    net::Score score;
    bool likes = false;  // the game gave its likes: it did finish
    bool terminal = false;  // at the terminal here: the game raises the facility's level itself
};
thread_local std::optional<Finish> t_finish;
using MenuFn=void(__fastcall*)(void*,char*);
MenuFn originalMenu{};
struct Recent { net::Score score; ULONGLONG at{}; };
std::vector<Recent> recent;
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

struct Late {  // your last finish: the results screen may still add to its facility's points
    net::Score score;
    std::uint64_t until = 0;
    bool grew = false;
};
Late g_late;                                   // under g_mutex
std::map<std::uint32_t, std::uint64_t> g_raise;  // facilities whose level is to follow their points, and when (under g_mutex)
std::uint64_t g_check = 0;  // when all facilities are looked at (under g_mutex); 0: not due
constexpr std::uint64_t kLateMs = 90000, kRaiseMs = 5000;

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
    for (int i=0;i<Lines(r);++i) {
        auto offset=kLines+i*kLine;
        auto rank=Rd<std::array<std::uint8_t,2>>(r,offset+kLineKind);
        if (rank[1]>4) continue;
        auto& text=s->values[s->ranks.size()];
        auto* chars=Rd<const char*>(r,offset+0x10);
        for (std::size_t j=0;j<text.size();++j)
            if (!(text[j]=Rd<char>(chars,j))) break;
        if (!net::ValidLine(text)) text={};
        s->ranks.push_back(rank);
    }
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

// Only bounded numeric line values cross the link. Decima owns the strings.
void SetValue(char* line,const net::LineValue& value) {
    const auto& a=game::Get();
    if (!value[0] || !a.string_from_chars || !a.string_release || !a.string_assign) return;
    void* tmp=nullptr;
    __try {
        reinterpret_cast<void*(*)(void**,const char*,int)>(a.string_from_chars)(&tmp,value.data(),static_cast<int>(std::strlen(value.data())));
        if (tmp) {
            reinterpret_cast<void*(*)(void*,void**)>(a.string_assign)(line,&tmp);
            reinterpret_cast<void(*)(void**)>(a.string_release)(&tmp);
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) { LOG("[score] line assignment fault"); }
}
void WriteLines(char* r, const net::Score& s) {
    std::string lines;
    for (int i = 0; i < Lines(r); ++i) {
        char* line = r + kLines + i * kLine + kLineKind;
        for (const auto& k : s.ranks)
            if (k[0] == static_cast<std::uint8_t>(line[0])) {
                lines += " " + std::to_string(k[0]) + ":" + std::to_string(line[1]) + ">" + std::to_string(k[1]);
                line[1] = static_cast<char>(k[1]);
                SetValue(r+kLines+i*kLine+0x10,s.values[&k-s.ranks.data()]);
                break;
            }
    }
    // Cargo that did not go through this game's hand-in counts as wholly damaged (0x13B95C0): none was asked for, then.
    const int had = *reinterpret_cast<std::int32_t*>(r + 8), wanted = *reinterpret_cast<std::int32_t*>(r + 0x18);
    if (!had && s.delivered) *reinterpret_cast<std::int32_t*>(r + 0x18) = 0;
    LOG("[score] the page's lines of %016llX (kind:rank here>theirs):%s; pieces here %d of %d, theirs %u",
        static_cast<unsigned long long>(s.handle), lines.empty() ? " none" : lines.c_str(), had, wanted, s.delivered);
}

void Menu(void* instance,char* result) {
    if (t_finish && result && session::PartnerConnected() &&
        Rd<std::uint64_t>(instance,0x28)==t_finish->score.handle &&
        Rd<std::uint64_t>(result,0)==t_finish->score.handle) {
        auto mine=t_finish->score;
        mine.grade=Rd<std::uint8_t>(result,0x5d);
        const auto world=session::World();
        net::Score best=mine;
        bool matched=false;
        {
            std::lock_guard guard(g_mutex);
            for (const auto& entry:recent) {
                const auto& s=entry.score;
                if (!world || world!=s.world || s.handle!=mine.handle || mine.uuid!=s.uuid ||
                    GetTickCount64()-entry.at>30000 || s.rows.empty() || !s.delivered) continue;
                matched=true;
                if (net::BetterPage(s,best)) best=s;
            }
        }
        // Likes already granted locally must remain unchanged for the difference calculation.
        if (matched && net::BetterPage(best,mine) && WriteRecord(result,best)) WriteLines(result,best);
        LOG("[score] menu %016llX peer %d grade %u -> %u local pieces %d",
            static_cast<unsigned long long>(mine.handle),matched,mine.grade,Rd<std::uint8_t>(result,0x5d),Rd<int>(result,8));
    }
    originalMenu(instance,result);
}

bool WritePage(const net::Score& s) {
    char* r = Record(s.handle);
    if (!WriteRecord(r, s)) return false;
    WriteLines(r, s);
    return true;
}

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

// The facility itself, by its number: the manager's map +0x38 {entries +0, i32 capacity +0xC}, 0x18 bytes an entry {facility, terminal u32 +8,
// hash u32 +0x10 (0: empty)}. Several terminals may share one.
char* FacilityById(void* manager, std::uint32_t id) {
    const char* entries = Rd<const char*>(manager, 0x38);
    const auto slots = Rd<std::int32_t>(manager, 0x38 + 0xC);
    for (std::int32_t i = 0; entries && i < slots && i < 1 << 14; ++i) {
        const char* e = entries + std::size_t(i) * 0x18;
        char* f = Rd<std::uint32_t>(e, 0x10) ? Rd<char*>(e, 0) : nullptr;
        if (f && Rd<std::uint32_t>(f, 0x28) == id) return f;
    }
    return nullptr;
}

// Adds `more` to the facility's points within its own bounds (+0x60, +0x40), as the game's 0x1E14C20. False: not in this world.
bool AddConnection(std::uint32_t id, std::uint32_t more) {
    void* manager = Rd<void*>(game::Get().facility_manager_global, 0);
    char* f = manager ? FacilityById(manager, id) : nullptr;
    void* find = game::Get().facility_record;
    if (!f || !find) return false;
    __try {
        char* r = reinterpret_cast<char*(__fastcall*)(void*, const void*)>(find)(nullptr, f);
        if (!r) return false;
        auto& points = *reinterpret_cast<std::int32_t*>(r + 8);
        const std::int32_t low = *reinterpret_cast<std::int32_t*>(f + 0x60), high = *reinterpret_cast<std::int32_t*>(f + 0x40);
        points = std::min(std::max(points + static_cast<std::int32_t>(more), low), std::max(low, high));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game raises a level only for who is at the terminal (0x144A25D), so the star, what it brings and its script are missing for who
// joined. Its own function does it, from the points; without a new level it does nothing. 0: no, 1: raised, -1: it could not.
int RaiseLevel(std::uint32_t id, std::int32_t* before, std::int32_t* after, std::int32_t* points) {
    void* manager = Rd<void*>(game::Get().facility_manager_global, 0);
    char* f = manager ? FacilityById(manager, id) : nullptr;
    void* find = game::Get().facility_record;
    if (!f || !find || !game::Get().facility_raise || !game::Get().facility_level_up) return -1;
    __try {
        char* r = reinterpret_cast<char*(__fastcall*)(void*, const void*)>(find)(nullptr, f);
        if (!r) return -1;
        *before = *reinterpret_cast<std::int32_t*>(r + 0xC), *points = *reinterpret_cast<std::int32_t*>(r + 8);
        if (f[0x5A]) reinterpret_cast<std::uint64_t(__fastcall*)(void*, void*)>(game::Get().facility_level_up)(nullptr, f);
        else reinterpret_cast<std::uint8_t(__fastcall*)(void*, void*, std::uint8_t)>(game::Get().facility_raise)(manager, f, 1);
        *after = *reinterpret_cast<std::int32_t*>(r + 0xC);
        return *after > *before;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

char* FacilityRecord(void* facility) {
    void* find = game::Get().facility_record;
    if (!facility || !find) return nullptr;
    __try {
        return reinterpret_cast<char*(__fastcall*)(void*, const void*)>(find)(nullptr, facility);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// Outside scenes, loads and an open terminal, where the game does it itself. The check of all facilities repairs a save that joined
// orders on a build before 22fb18d: its stations stayed at level 0, without the materials the level brings (0xB62F70), so nothing could
// be made or recycled there (owner, 2026-12-27).
void RaiseDue(std::uint64_t now) {
    std::vector<std::uint32_t> due;
    bool check = false;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_raise.empty() && (!g_check || now < g_check)) return;
        const auto gs = game::ReadGameState();
        if (!gs.known || gs.loading || gs.cutscene || (gs.lo & 1)) return;
        for (const auto& [id, at] : g_raise)
            if (now >= at) due.push_back(id);
        for (const std::uint32_t id : due) g_raise.erase(id);
        if (g_check && now >= g_check) g_check = 0, check = true;
    }
    for (const std::uint32_t id : due) {
        std::int32_t before = 0, after = 0, points = 0;
        const int did = RaiseLevel(id, &before, &after, &points);
        LOG("[stars] facility %08X: %d points, level %d%s", id, points, before,
            did < 0 ? ": could not be raised here" : did ? (" raised to " + std::to_string(after)).c_str() : ", as its points give");
    }
    if (!check) return;
    int looked = 0, raised = 0;
    for (const net::TableRow& row : Facilities()) {
        std::int32_t before = 0, after = 0, points = 0;
        ++looked;
        if (RaiseLevel(static_cast<std::uint32_t>(row.key), &before, &after, &points) != 1) continue;
        ++raised;
        LOG("[stars] facility %08X was behind: %d points, level %d raised to %d", static_cast<std::uint32_t>(row.key), points, before, after);
    }
    LOG("[stars] levels checked: %d facilities, %d behind and raised", looked, raised);
}

void __fastcall PointsDetour(void* a, const char* add) {
    const auto amount = Rd<std::int32_t>(add, 0);
    const auto id = Rd<std::uint32_t>(Rd<const char*>(add, 8), 0x28);
    const auto why = Rd<std::uint16_t>(add, 0x10);
    g_points(a, add);
    if (amount <= 0 || !id || !session::PartnerConnected()) return;
    const char* where = "";
    if (t_finish) {
        net::Score& s = t_finish->score;
        if (!s.facility) s.facility = id;
        if (s.facility == id) s.connection = std::min(s.connection + static_cast<std::uint32_t>(amount), net::kMaxConnection), where = ", from the order that finishes";
    } else {
        std::lock_guard<std::mutex> l(g_mutex);
        if (g_late.score.facility == id && GetTickCount64() < g_late.until) {
            g_late.score.connection = std::min(g_late.score.connection + static_cast<std::uint32_t>(amount), net::kMaxConnection);
            g_late.grew = true, where = ", after the order that finished";
        }
    }
    LOG("[stars] the game adds %d to facility %08X (why %u)%s", amount, id, why, where);
}

// What came after the finish goes out as the same score again: the others add only what is missing.
void TellLate() {
    net::Score s;
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (!std::exchange(g_late.grew, false)) return;
        s = g_late.score;
        // Without an entry in the others' books it would count as a new one.
        if (net::LostCargo(s.handle) || s.uuid == std::array<std::uint8_t, 16>{}) return;
        g_book.Grew(s);
    }
    session::QueueScore(s);
}

void LogScore(const char* what, const net::Score& s) {
    LOG("[score] %s %016llX: likes %u %u %u %u %u, facility %08X points %.1f pieces %u, stars %u, grade %u, %zu row(s)", what,
        static_cast<unsigned long long>(s.handle), s.likes[0], s.likes[1], s.likes[2], s.likes[3], s.likes[4], s.facility, s.points,
        s.delivered, s.connection, s.grade, s.rows.size());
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
    if (missing.connection) {
        const bool added = AddConnection(missing.facility, missing.connection);
        if (added) {
            std::lock_guard<std::mutex> l(g_mutex);
            g_raise[missing.facility] = GetTickCount64() + kRaiseMs;
        }
        LOG("[stars] facility %08X: %u of player %d's points %s", missing.facility, missing.connection, player + 1, added ? "added here" : "NOT added: it is not in this world");
    }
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
    t_finish->terminal = (game::ReadGameState().lo & 1) != 0;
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
        if (g_told.world == session::World() && g_told.handle == s.handle && g_told.uuid == s.uuid && net::BetterPage(g_told, s)) WritePage(g_told);
    }
    if (s.carrier) LOG("[score] player %d carried this lost cargo: the likes are theirs, not yours", s.carrier + 1);
    session::QueueScore(s);
    const std::uint64_t now = GetTickCount64();
    std::lock_guard<std::mutex> l(g_mutex);
    g_book.Finished(s, now);
    g_late = {s, now + kLateMs};
    if (!f.terminal && s.facility) g_raise[s.facility] = now + kRaiseMs;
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

std::vector<net::TableRow> Facilities() {
    std::map<std::uint32_t, net::TableRow> out;  // several terminals may share one
    void* manager = Rd<void*>(game::Get().facility_manager_global, 0);
    const char* entries = Rd<const char*>(manager, 0x38);
    const auto slots = Rd<std::int32_t>(manager, 0x38 + 0xC);
    for (std::int32_t i = 0; entries && i < slots && i < 1 << 14; ++i) {
        const char* e = entries + std::size_t(i) * 0x18;
        char* f = Rd<std::uint32_t>(e, 0x10) ? Rd<char*>(e, 0) : nullptr;
        const auto id = Rd<std::uint32_t>(f, 0x28);
        if (!id || out.count(id)) continue;
        const char* r = FacilityRecord(f);
        const auto points = Rd<std::int32_t>(r, 8), level = Rd<std::int32_t>(r, 0xC);
        if (r && points >= 0 && level >= 0 && level <= 5) out[id] = {id, points, static_cast<std::uint8_t>(level)};
    }
    std::vector<net::TableRow> rows;
    for (const auto& [id, row] : out) rows.push_back(row);
    return rows;
}

void CheckLevels(std::uint64_t in_ms) {
    std::lock_guard<std::mutex> l(g_mutex);
    g_check = GetTickCount64() + in_ms;
}

bool Correct(const net::TableDiff& d, std::uint64_t now) {
    const auto id = static_cast<std::uint32_t>(d.key);
    std::lock_guard<std::mutex> l(g_mutex);
    if (now < g_late.until || g_raise.count(id)) return false;  // an order was just finished here: its points are still on their way
    void* manager = Rd<void*>(game::Get().facility_manager_global, 0);
    char* r = FacilityRecord(manager ? FacilityById(manager, id) : nullptr);
    if (!r || !game::WriteMemory(r + 8, &d.host.value, 4)) return false;
    if (d.host.level > d.here.level) g_raise[id] = now;
    return d.host.level >= d.here.level;
}

void Tick(std::uint64_t now) {
    static std::uint64_t s_last = 0;  // called only in a playable world: a gap is a load
    if (now - std::exchange(s_last, now) > 1000) CheckLevels(1000);  // a load can take less than 4 s (2026-12-27 20:08:18), and a save can start beside its terminal, opened 3 s later (21:37:05)
    std::vector<session::PartnerScore> in;
    session::TakePartnerScores(&in);
    for (session::PartnerScore& p : in) {
        LogScore("told of", p.score);
        if (!net::LostCargo(p.score.handle)) {
            std::lock_guard<std::mutex> l(g_mutex);
            g_told = p.score;
            if (recent.size()>=32) recent.erase(recent.begin());
            recent.push_back({p.score,GetTickCount64()});
        }
        g_theirs.push_back({std::move(p.score), p.player, now, orderlog::MetresFrom(p.player)});
    }
    std::erase_if(g_theirs, [&](const Theirs& t) { return Apply(t, now); });
    WatchPage(now);
    TellLate();
    RaiseDue(now);
}

void Install() {
    const game::Addresses& a = game::Get();
    if (a.result_menu && a.order_rows_assign) hooks::Create("result menu",a.result_menu,Menu,&originalMenu);
    if (a.facility_add) hooks::Create("facility_add", reinterpret_cast<FacilityFn>(a.facility_add), &FacilityDetour, &g_facility);
    const bool stars = a.facility_points && a.facility_raise && a.facility_level_up && a.facility_manager_global && a.facility_record &&
                       hooks::Create("facility_points", reinterpret_cast<PointsFn>(a.facility_points), &PointsDetour, &g_points);
    LOG("[stars] facilities' stars: %s", stars ? "shared" : "NOT shared, an address is missing");
    LOG("[score] likes and scores are shared%s%s%s", a.order_record && a.order_rows_assign ? "" : "; not the grading page: an address is missing",
        g_facility && a.facility_record ? "" : "; not the connection points: an address is missing", a.add_likes ? "" : "; NOT the likes");
}

}  // namespace ds2coop::score
