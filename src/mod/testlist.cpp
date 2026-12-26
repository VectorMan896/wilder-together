#include "mod/testlist.hpp"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <map>
#include <set>

#include "mod/log.hpp"

namespace ds2coop::testlist {
namespace {

struct Def {
    const char* title;
    const char* todo;
    const char* proof;
    const char* lines[8];
};
const Def kDefs[] = {
#include "mod/testlist.inc"
};
constexpr int kCount = static_cast<int>(sizeof(kDefs) / sizeof(kDefs[0]));

std::atomic<bool> g_seen[kCount][8];
std::atomic<int> g_left{0};  // lines not seen yet, all tests: matching stops at 0
std::mutex g_mutex;          // the ticks
std::set<std::string> g_ticked;
std::map<std::string, std::string> g_notes;  // title -> comment

std::wstring TicksPath() {
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path(exe, n);
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"ds2coop-tests.txt";
}

void SaveTicks() {  // g_mutex held
    FILE* f = nullptr;
    if (_wfopen_s(&f, TicksPath().c_str(), L"w") != 0 || !f) return;
    // A ticked title alone on its line (the first format); a comment as "note<TAB>title<TAB>text".
    for (const std::string& t : g_ticked) std::fprintf(f, "%s\n", t.c_str());
    for (const auto& [t, n] : g_notes) std::fprintf(f, "note\t%s\t%s\n", t.c_str(), n.c_str());
    std::fclose(f);
}

// Every log line (any thread, inside the log's lock: no logging here).
// The busiest loggers (thousands of lines a minute) are not matched unless a test waits for one of their lines:
// this runs inside the log's lock. Set in Install.
const char* const kNoisy[] = {"[trace]", "[stream]", "[mute]"};
bool g_skip[3] = {true, true, true};
void OnLine(const char* line) {
    if (g_left.load(std::memory_order_relaxed) <= 0) return;
    for (int k = 0; k < 3; ++k)
        if (g_skip[k] && !std::strncmp(line, kNoisy[k], std::strlen(kNoisy[k]))) return;
    for (int i = 0; i < kCount; ++i)
        for (int j = 0; j < 8 && kDefs[i].lines[j]; ++j)
            if (!g_seen[i][j].load(std::memory_order_relaxed) && std::strstr(line, kDefs[i].lines[j]) &&
                !g_seen[i][j].exchange(true))
                g_left.fetch_sub(1);
}

}  // namespace

void Install() {
    int left = 0;
    for (const Def& d : kDefs)
        for (int j = 0; j < 8 && d.lines[j]; ++j) {
            ++left;
            for (int k = 0; k < 3; ++k) g_skip[k] &= !std::strstr(d.lines[j], kNoisy[k]);
        }
    g_left.store(left);
    {
        std::lock_guard<std::mutex> l(g_mutex);
        FILE* f = nullptr;
        if (_wfopen_s(&f, TicksPath().c_str(), L"r") == 0 && f) {
            char buf[2048];
            while (std::fgets(buf, sizeof(buf), f)) {
                std::string s(buf);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (s.rfind("note\t", 0) == 0) {
                    const auto tab = s.find('\t', 5);
                    if (tab != std::string::npos) g_notes[s.substr(5, tab - 5)] = s.substr(tab + 1);
                } else if (!s.empty()) {
                    g_ticked.insert(s);
                }
            }
            std::fclose(f);
        }
    }
    log::SetLineWatcher(&OnLine);
    LOG("[tests] %d test(s) in the Delete Tests tab, %d log line(s) watched, %zu ticked by hand, %zu comment(s)", kCount,
        left, g_ticked.size(), g_notes.size());
}

std::vector<Row> Rows() {
    std::vector<Row> out;
    std::lock_guard<std::mutex> l(g_mutex);
    for (int i = 0; i < kCount; ++i) {
        Row r{kDefs[i].title, kDefs[i].todo, kDefs[i].proof};
        for (int j = 0; j < 8 && kDefs[i].lines[j]; ++j) ++r.lines, r.seen += g_seen[i][j].load() ? 1 : 0;
        r.ticked = g_ticked.count(r.title) > 0;
        if (const auto n = g_notes.find(r.title); n != g_notes.end()) r.note = n->second;
        out.push_back(std::move(r));
    }
    return out;
}

void SetTicked(int i, bool on) {
    if (i < 0 || i >= kCount) return;
    std::lock_guard<std::mutex> l(g_mutex);
    if (on) g_ticked.insert(kDefs[i].title);
    else g_ticked.erase(kDefs[i].title);
    SaveTicks();
}

void SetNote(int i, const std::string& note) {
    if (i < 0 || i >= kCount) return;
    std::string clean;
    for (char c : note) clean += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;  // one line in the file
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    {
        std::lock_guard<std::mutex> l(g_mutex);
        if (clean.empty()) g_notes.erase(kDefs[i].title);
        else g_notes[kDefs[i].title] = clean;
        SaveTicks();
    }
    LOG("[tests] comment on \"%s\": %s", kDefs[i].title, clean.empty() ? "(removed)" : clean.c_str());
}

void ClearTicks() {
    std::lock_guard<std::mutex> l(g_mutex);
    g_ticked.clear();
    SaveTicks();
}

}  // namespace ds2coop::testlist
