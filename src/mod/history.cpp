#include "mod/history.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>

#include "mod/files.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"

namespace ds2coop::history {
namespace {
constexpr std::uintmax_t kMost = 2u << 20;  // bytes; then the file starts again and the last one is kept as .old

std::wstring FilePath() { return files::Path(L"ds2coop-history.txt"); }
}  // namespace

std::string Order(unsigned long long handle, int piece) {
    char s[48];
    if (piece < 0) std::snprintf(s, sizeof(s), "order %016llX", handle);
    else std::snprintf(s, sizeof(s), "order %016llX piece %d", handle, piece);
    return s;
}

void Note(int player, const char* what, const std::string& of) {
    if (session::MyPlayer() != 0 || player < 0) return;
    const std::string name = session::DisplayName(player), line = name + '\t' + what + '\t' + of;
    static std::mutex s_lock;
    static std::map<std::string, ULONGLONG> s_last;
    const ULONGLONG now = GetTickCount64();
    std::lock_guard<std::mutex> l(s_lock);
    std::erase_if(s_last, [&](const auto& x) { return now - x.second > 120000; });
    if (!s_last.try_emplace(line, now).second) return;
    LOG("[history] %s %s %s", name.c_str(), what, of.c_str());
    const std::wstring path = FilePath();
    WIN32_FILE_ATTRIBUTE_DATA at{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &at) && at.nFileSizeLow > kMost)
        MoveFileExW(path.c_str(), (path + L".old").c_str(), MOVEFILE_REPLACE_EXISTING);
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char when[32];
    std::snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::ofstream(path, std::ios::app) << when << '\t' << line << '\n';
}

}  // namespace ds2coop::history
