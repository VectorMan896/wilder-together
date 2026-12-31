#include "mod/files.hpp"

#include <windows.h>

#include <cstdio>
#include <iterator>

namespace ds2coop::files {
namespace {

bool Exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool Ends(const std::wstring& name, const wchar_t* end) {
    const std::size_t n = std::wcslen(end);
    return name.size() >= n && !_wcsicmp(name.c_str() + name.size() - n, end);
}

// A file the mod itself wrote beside the game.
bool Ours(const std::wstring& name) {
    if (_wcsnicmp(name.c_str(), L"ds2coop.", 8) && _wcsnicmp(name.c_str(), L"ds2coop-", 8)) return false;
    for (const wchar_t* other : {L".exe", L".dll", L".zip", L".wt-backup", L".wt-new"})
        if (Ends(name, other)) return false;
    return true;
}

std::vector<WIN32_FIND_DATAW> List(const std::wstring& pattern) {
    std::vector<WIN32_FIND_DATAW> out;
    WIN32_FIND_DATAW f;
    if (const HANDLE h = FindFirstFileW(pattern.c_str(), &f); h != INVALID_HANDLE_VALUE) {
        do out.push_back(f);
        while (FindNextFileW(h, &f));
        FindClose(h);
    }
    return out;
}

}  // namespace

std::wstring GameFolder() {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<const wchar_t*>(&GameFolder), &self);
    wchar_t path[MAX_PATH * 2];
    const std::wstring s(path, GetModuleFileNameW(self, path, static_cast<DWORD>(std::size(path))));
    return s.substr(0, s.find_last_of(L"\\/"));
}
std::wstring Folder() { return GameFolder() + L"\\ds2coop"; }
std::wstring Path(const std::wstring& name) { return Folder() + L"\\" + name; }

bool MoveIn(const std::wstring& from, const std::wstring& to, std::vector<std::string>* notes) {
    const auto note = [&](const char* what, const std::wstring& name) {
        char line[400];
        std::snprintf(line, sizeof(line), "%s: %ls", what, name.c_str());
        notes->push_back(line);
    };
    CreateDirectoryW(to.c_str(), nullptr);
    bool all = true;
    int moved = 0;
    for (const WIN32_FIND_DATAW& f : List(from + L"\\ds2coop*")) {
        const std::wstring name = f.cFileName, old = from + L"\\" + name, now = to + L"\\" + name;
        if ((f.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !Ours(name)) continue;
        if (Exists(now)) {
            note("left beside the game, the ds2coop folder has its own", name);
        } else if (MoveFileExW(old.c_str(), now.c_str(), 0)) {
            ++moved;
        } else if (CopyFileW(old.c_str(), now.c_str(), TRUE)) {  // held open by another program
            note("copied, the old one could not be moved", name);
        } else if (Exists(old) && !Exists(now)) {  // else a second copy of the game just moved it
            note("could NOT be moved", name);
            all &= Ends(name, L".log");
        }
    }
    // The logs one by one: one that is open elsewhere stays, and moves at a later start.
    const std::wstring old_logs = from + L"\\ds2coop-logs", logs = to + L"\\ds2coop-logs";
    if (Exists(old_logs)) {
        CreateDirectoryW(logs.c_str(), nullptr);
        for (const WIN32_FIND_DATAW& f : List(old_logs + L"\\*")) {
            const std::wstring name = f.cFileName;
            if (name == L"." || name == L"..") continue;
            if (MoveFileExW((old_logs + L"\\" + name).c_str(), (logs + L"\\" + name).c_str(), 0)) ++moved;
            else note("stays in the old ds2coop-logs", name);
        }
        RemoveDirectoryW(old_logs.c_str());  // only when it is empty
    }
    if (moved) notes->push_back(std::to_string(moved) + " file(s) of older builds moved into the ds2coop folder");
    return all;
}

}  // namespace ds2coop::files
