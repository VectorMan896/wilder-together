#include "mod/worldcheck.hpp"

#include <array>
#include <optional>
#include <utility>
#include <vector>

#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "mod/score.hpp"
#include "mod/posts.hpp"
#include "mod/session.hpp"
#include "mod/visit.hpp"
#include "mod/worldshare.hpp"
#include "net/worldtable.hpp"

namespace ds2coop::worldcheck {
namespace {

using net::Table;

constexpr const char* Name(Table t) { return t == Table::orders ? "orders" : "facilities"; }
std::vector<net::TableRow> Here(Table t) {
    if (t == Table::lost) return orderlog::LostDestinations();
    return t == Table::orders ? orderlog::Orders() : t == Table::facilities ? score::Facilities() : t == Table::corpus ? worldshare::Corpus() : worldshare::Tracks();
}

void Host(unsigned long long now) {
    static unsigned long long s_next = 0;
    static std::uint8_t s_round = 0;
    if (now < s_next) return;
    s_next = now + net::kTableEveryMs;
    ++s_round;
    std::vector<std::vector<std::uint8_t>> out;
    for (const Table t : {Table::orders, Table::facilities, Table::corpus, Table::tracks, Table::lost})
        for (auto& m : net::EncodeTable(t, session::World(), s_round, Here(t))) out.push_back(std::move(m));
    session::QueueTables(std::move(out));
}

struct Side {
    net::Drift drift;
    std::size_t differ = SIZE_MAX;  // as last logged
};
std::array<Side, 2> g_sides;
bool g_told = false;  // the player was told that something stays different

void Check(const net::WholeTable& host, unsigned long long now) {
    if (host.kind == Table::lost) return posts::Destinations(host.world, host.rows);
    if (host.kind == Table::corpus || host.kind == Table::tracks) return worldshare::Take(host, now);
    Side& side = g_sides[static_cast<int>(host.kind) - 1];
    const auto here = Here(host.kind);
    const auto differ = net::Compare(here, host.rows);
    if (differ.size() != side.differ) {
        side.differ = differ.size();
        LOG("[same] %s: the host's %zu, yours %zu, %zu differ", Name(host.kind), host.rows.size(), here.size(), differ.size());
    }
    for (const auto& due : side.drift.Step(differ, now)) {
        const net::TableDiff& d = due.diff;
        const bool last = due.tries > net::kDriftTries;
        const bool did = !last && (host.kind == Table::orders ? orderlog::Correct(d, now) : score::Correct(d, now));
        LOG("[same] %s %016llX: %d, %u at the host's, %d, %u here: %s", Name(host.kind), static_cast<unsigned long long>(d.key), d.host.value,
            d.host.level, d.here.value, d.here.level, last ? "it STAYS different" : did ? "corrected here" : "nothing to correct it with");
        if (last && !std::exchange(g_told, true))
            feed::Post("Your copy of the host's world differs. The Main tab of the menu can load it again");
    }
}

void Guest(unsigned long long now, bool settled) {
    static net::TableInbox s_inbox;
    static std::uint32_t s_world = 0;
    std::vector<std::vector<std::uint8_t>> in;
    session::TakeTables(&in);
    const std::uint32_t world = visit::Here() ? session::World() : 0;
    if (world != s_world) {
        s_world = world, s_inbox = {}, g_sides = {}, g_told = false;
        posts::Destinations(0, {});
    }
    worldshare::Tick(world != 0, settled, now);
    if (!world) return;
    for (const auto& m : in) {
        std::optional<net::WholeTable> whole;
        if (!s_inbox.Add(m, &whole)) LOG("[same] a table of %zu bytes from the host is malformed", m.size());
        else if (whole && whole->world == world && settled) Check(*whole, now);
    }
}

}  // namespace

void Tick(unsigned long long now, bool ready) {
    if (!session::Active()) return;
    const auto gs = game::ReadGameState();
    // Outside scenes, an open terminal and a boss fight: what changes there is not told yet, and must not be touched.
    const bool settled = ready && gs.known && !gs.loading && !gs.cutscene && !(gs.lo & (1ull | 1ull << 16));
    if (session::MyPlayer() > 0) Guest(now, settled);
    else if (session::MyPlayer() == 0 && settled && session::PartnerConnected()) Host(now);
}

}  // namespace ds2coop::worldcheck
