#include "mod/teleport.hpp"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"
#include "net/pose.hpp"

namespace ds2coop::teleport {
namespace {

enum Kind { kNone, kSave, kGoTo, kMagellan };
std::mutex g_lock;  // the request and the note
Kind g_kind = kNone;
double g_to[3] = {};
std::uint16_t g_area = net::kAreaUnknown;
std::string g_note;

void SetNote(const char* text) {
    std::lock_guard<std::mutex> l(g_lock);
    g_note = text;
}

bool CallMagellanInside() {
    auto fn = reinterpret_cast<void(__fastcall*)()>(game::Get().magellan_warp_inside);
    if (!fn) return false;
    __try {
        fn();
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::wstring SpotsPath() {
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path(exe, n);
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"ds2coop-spots.txt";
}

std::string g_save_name;  // under g_lock: the name given with "Save this spot"

void Save(void* entity, std::string name) {
    game::WorldTransform t{};
    char note[160];
    if (!entity || !game::GetWorldTransform(entity, &t)) return SetNote("Saving a spot: your position is not known now.");
    const std::wstring path = SpotsPath();
    SYSTEMTIME st{};
    GetLocalTime(&st);
    FILE* f = nullptr;
    const bool ok = _wfopen_s(&f, path.c_str(), L"a") == 0 && f;
    if (ok) {
        std::fprintf(f, "%.1f %.1f %.1f   saved %04u-%02u-%02u %02u:%02u   area %u%s%s\n", t.pos[0], t.pos[1], t.pos[2], st.wYear,
                     st.wMonth, st.wDay, st.wHour, st.wMinute, game::CurrentArea(), name.empty() ? "" : "   name: ", name.c_str());
        std::fclose(f);
    }
    std::snprintf(note, sizeof(note), "Spot %.1f %.1f %.1f %s", t.pos[0], t.pos[1], t.pos[2],
                  ok ? "saved to ds2coop-spots.txt." : "(ds2coop-spots.txt could not be written).");
    LOG("[teleport] %s", note);
    SetNote(note);
}

void GoTo(void* entity, const double (&to)[3], std::uint16_t area) {
    game::WorldTransform t{};
    char note[160];
    if (!entity || !game::GetWorldTransform(entity, &t)) return SetNote("Going there: your position is not known now.");
    const double from[3] = {t.pos[0], t.pos[1], t.pos[2]};
    for (int i = 0; i < 3; ++i) t.pos[i] = to[i];
    const char* why = Go(entity, t, area);
    std::snprintf(note, sizeof(note), "From %.0f %.0f %.0f to %.1f %.1f %.1f: %s", from[0], from[1], from[2], to[0],
                  to[1], to[2], why ? why : "ok");
    LOG("[teleport] %s", note);
    SetNote(note);
}

}  // namespace

const char* Go(void* entity, const game::WorldTransform& at, std::uint16_t area) {
    const std::uint16_t here = game::CurrentArea();
    if (!net::OtherMap(area, here)) return game::PlaceEntity(entity, at) ? nullptr : "FAILED";
    const auto continent = [](std::uint16_t a) { return a == net::kAreaMexico || a == net::kAreaAustralia; };
    // "Connect the Australian Plate Gate Terminal": a save whose story is not there yet has nothing to go on with in Australia.
    constexpr std::uint64_t kFirstInAustralia = 0x0000010100000050;
    const auto state = game::ReadGameState();
    const char* why = !continent(area) || !continent(here)                                  ? "one of you is not on a continent"
                      : !state.known || state.loading || state.cutscene || (state.lo & (1ull << 3)) ? "not now (a load, a scene or the private room)"
                      : area == net::kAreaAustralia && !orderlog::StoryReached(kFirstInAustralia)
                          ? "your save's story has not reached Australia yet: the other player has to come to you"
                          : game::ChangeArea(area, at);
    LOG("[area] from %s (%u) to %s (%u) at %.1f %.1f %.1f: %s", net::AreaName(here), here, net::AreaName(area), area, at.pos[0],
        at.pos[1], at.pos[2], why ? why : "asked for, the game loads it");
    return why;
}

void RequestSaveSpot(const std::string& name) {
    std::lock_guard<std::mutex> l(g_lock);
    g_kind = kSave;
    g_save_name.clear();
    for (char c : name)  // one line in the file
        if (c != '\n' && c != '\r') g_save_name += c;
}
void RequestGoTo(double x, double y, double z, std::uint16_t area) {
    std::lock_guard<std::mutex> l(g_lock);
    g_kind = kGoTo, g_to[0] = x, g_to[1] = y, g_to[2] = z, g_area = area;
}
void RequestMagellanInside() {
    std::lock_guard<std::mutex> l(g_lock);
    g_kind = kMagellan;
}
std::uint16_t SpotArea(const std::string& line) {
    const auto at = line.find("   area ");
    return at == std::string::npos ? net::kAreaUnknown : static_cast<std::uint16_t>(std::strtoul(line.c_str() + at + 8, nullptr, 10));
}
std::vector<std::string> SavedSpots() {
    std::vector<std::string> lines;
    FILE* f = nullptr;
    if (_wfopen_s(&f, SpotsPath().c_str(), L"r") != 0 || !f) return lines;
    char buf[256];
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        double x, y, z;
        if (std::sscanf(s.c_str(), "%lf %lf %lf", &x, &y, &z) == 3) lines.push_back(s);
    }
    std::fclose(f);
    std::vector<std::string> out(lines.rbegin(), lines.rend());
    if (out.size() > 30) out.resize(30);
    return out;
}

namespace {
// Rewrites ds2coop-spots.txt with `line` (as SavedSpots gave it) changed by `change` (false: removed). Menu thread.
template <class F>
bool Rewrite(const std::string& line, F&& change) {
    std::vector<std::string> lines;
    FILE* f = nullptr;
    if (_wfopen_s(&f, SpotsPath().c_str(), L"r") != 0 || !f) return false;
    char buf[256];
    bool found = false;
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string s(buf);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (!found && s == line) {
            found = true;
            if (!change(s)) continue;
        }
        lines.push_back(s);
    }
    std::fclose(f);
    if (!found || _wfopen_s(&f, SpotsPath().c_str(), L"w") != 0 || !f) return false;
    for (const std::string& s : lines) std::fprintf(f, "%s\n", s.c_str());
    std::fclose(f);
    return true;
}
}  // namespace

void DeleteSpot(const std::string& line) {
    const bool ok = Rewrite(line, [](std::string&) { return false; });
    LOG("[teleport] spot \"%s\" %s", line.c_str(), ok ? "deleted" : "could not be deleted");
    SetNote(ok ? "Spot deleted." : "The spot could not be deleted (ds2coop-spots.txt).");
}

void RenameSpot(const std::string& line, const std::string& name) {
    std::string clean;
    for (char c : name)
        if (c != '\n' && c != '\r') clean += c;
    const bool ok = Rewrite(line, [&](std::string& s) {
        if (const auto at = s.find("   name: "); at != std::string::npos) s.resize(at);
        if (!clean.empty()) s += "   name: " + clean;
        return true;
    });
    LOG("[teleport] spot \"%s\" %s \"%s\"", line.c_str(), ok ? "named" : "could not be named", clean.c_str());
    SetNote(ok ? "Spot named." : "The spot could not be named (ds2coop-spots.txt).");
}

std::string SpotName(const std::string& line) {
    const auto at = line.find("   name: ");
    return at == std::string::npos ? std::string() : line.substr(at + 9);
}
std::string LastNote() {
    std::lock_guard<std::mutex> l(g_lock);
    return g_note;
}

void Tick(void* local_entity) {
    Kind kind;
    double to[3];
    std::uint16_t area;
    std::string name;
    {
        std::lock_guard<std::mutex> l(g_lock);
        kind = g_kind, g_kind = kNone, name = g_save_name, area = g_area;
        for (int i = 0; i < 3; ++i) to[i] = g_to[i];
    }
    if (kind == kSave) Save(local_entity, name);
    if (kind == kGoTo) GoTo(local_entity, to, area);
    if (kind == kMagellan) {
        const bool ok = local_entity && CallMagellanInside();
        LOG("[teleport] the Magellan's warp-inside request: %s", ok ? "asked (works only where the game offers it)" : "FAILED or not found");
        SetNote(ok ? "Asked the game to warp you inside the Magellan (works only where the ship can take you)."
                   : "The Magellan warp is not available now.");
    }
}

}  // namespace ds2coop::teleport
