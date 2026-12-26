#include "mod/log.hpp"

#include <windows.h>

#include <cstdarg>
#include <algorithm>
#include <cstdio>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace ds2coop::log {

namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
std::wstring g_name;  // this run's file name
}  // namespace

namespace {
std::wstring RunName(const SYSTEMTIME& t, const wchar_t* tag = L"") {
    wchar_t name[128];
    std::swprintf(name, std::size(name), L"\\ds2coop-run-%04u-%02u-%02u-%02u-%02u-%02u%ls.log", t.wYear, t.wMonth, t.wDay,
                  t.wHour, t.wMinute, t.wSecond, tag);
    return name;
}

// An older build's ds2coop.log into dir, under the local time it was last written; then the oldest runs are deleted
// so that, with the one about to start, kKeptRuns stay.
void KeepLastRun(const wchar_t* path, const std::wstring& dir) {
    CreateDirectoryW(dir.c_str(), nullptr);
    WIN32_FILE_ATTRIBUTE_DATA a{};
    SYSTEMTIME utc{}, t{};
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &a) && FileTimeToSystemTime(&a.ftLastWriteTime, &utc) &&
        SystemTimeToTzSpecificLocalTime(nullptr, &utc, &t))
        MoveFileExW(path, (dir + RunName(t)).c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED);
    std::vector<std::wstring> runs;  // the names sort by date
    WIN32_FIND_DATAW f;
    if (const HANDLE h = FindFirstFileW((dir + L"\\ds2coop-run-*.log").c_str(), &f); h != INVALID_HANDLE_VALUE) {
        do runs.emplace_back(f.cFileName);
        while (FindNextFileW(h, &f));
        FindClose(h);
    }
    std::sort(runs.begin(), runs.end());
    for (std::size_t i = 0; i + kKeptRuns <= runs.size(); ++i) DeleteFileW((dir + L"\\" + runs[i]).c_str());
}
}  // namespace

bool Open(const wchar_t* legacy, const wchar_t* dir, const wchar_t* tag) {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_file) fclose(g_file);
    const std::wstring d(dir);
    KeepLastRun(legacy, d);
    SYSTEMTIME now{};
    GetLocalTime(&now);
    g_name = RunName(now, tag).substr(1);
    g_file = _wfsopen((d + L"\\" + g_name).c_str(), L"w", _SH_DENYWR);
    return g_file != nullptr;
}

std::wstring CurrentName() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_name;
}

namespace {
std::atomic<void (*)(const char*)> g_watch{nullptr};
void WriteLine(bool flush, const char* fmt, va_list ap) {
    char line[2048];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = std::snprintf(line, sizeof(line), "%02u:%02u:%02u.%03u [%5lu] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds,
                          GetCurrentThreadId());
    std::vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    std::lock_guard<std::mutex> l(g_mutex);
    if (!g_file) return;
    std::fputs(line, g_file);
    std::fputc('\n', g_file);
    if (flush) std::fflush(g_file);
    if (auto* w = g_watch.load(std::memory_order_relaxed)) w(line + n);
}
}  // namespace

void Write(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteLine(true, fmt, ap);
    va_end(ap);
}

void WriteQuiet(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    WriteLine(false, fmt, ap);
    va_end(ap);
}

void SetLineWatcher(void (*watch)(const char* line)) { g_watch.store(watch); }

void Flush() {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_file) std::fflush(g_file);
}

void Close() {
    std::lock_guard<std::mutex> l(g_mutex);
    if (g_file) fclose(g_file);
    g_file = nullptr;
}

}  // namespace ds2coop::log
