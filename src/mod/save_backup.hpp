#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace ds2coop::saves {
namespace fs = std::filesystem;

inline bool ProfilePath(std::string_view path) {
    path.remove_prefix(path.find_last_of(":/\\") + 1);
    return path == "profile.dat";
}

inline bool BackupStamp(std::wstring_view name) {
    constexpr std::wstring_view format = L"0000-00-00 00-00-00";
    if (name.size() != format.size()) return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if (format[i] == L'0' ? (name[i] < L'0' || name[i] > L'9') : name[i] != format[i]) return false;
    }
    return true;
}

inline std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

// Whether `backup` holds every save under `root` as it is now (size and time; copies keep the time). profile.dat is written at
// every start and does not count. Throws like CopyAccounts.
inline bool SavesUnchanged(const fs::path& root, const fs::path& backup) {
    bool any = false;
    for (const auto& account : fs::directory_iterator(root)) {
        if (Lower(account.path().filename().wstring()) == L"ds2coop-backups" || !account.is_directory()) continue;
        for (const auto& file : fs::directory_iterator(account)) {
            const auto name = Lower(file.path().filename().wstring());
            if (Lower(file.path().extension().wstring()) != L".dat" || name == L"profile.dat") continue;
            const auto copy = backup / account.path().filename() / file.path().filename();
            if (!fs::is_regular_file(copy) || fs::file_size(copy) != file.file_size() ||
                fs::last_write_time(copy) != file.last_write_time())
                return false;
            any = true;
        }
    }
    return any;
}

// Which backups go (folder names, BackupStamp). The newest 5 stay, the last of each of the newest 7 days, and the oldest of all:
// an evening of restarts must not push out the saves from before it.
inline std::vector<std::wstring> OldBackups(std::vector<std::wstring> names) {
    std::sort(names.begin(), names.end());
    std::vector<std::wstring> gone;
    std::wstring day;
    std::size_t days = 0;
    for (std::size_t i = names.size(); i-- > 1;) {  // the newest first; never the oldest
        const bool last_of_day = names[i].substr(0, 10) != day;
        if (last_of_day) day = names[i].substr(0, 10), ++days;
        if (names.size() - i > 5 && !(last_of_day && days <= 7)) gone.push_back(names[i]);
    }
    return gone;
}

// The caller handles filesystem errors as a failed backup. Only complete snapshots
// get a timestamp directory, so partial copies never count toward retention.
inline unsigned CopyAccounts(const fs::path& root, const fs::path& dest) {
    if (root.empty() || !fs::is_directory(root) || fs::exists(dest)) return 0;
    const fs::path staging = dest.wstring() + L".partial";
    fs::create_directories(dest.parent_path());
    if (!fs::create_directory(staging)) return 0;
    unsigned count = 0;
    for (const auto& account : fs::directory_iterator(root)) {
        if (Lower(account.path().filename().wstring()) == L"ds2coop-backups" || !account.is_directory()) continue;
        std::vector<fs::path> files;
        bool has_data = false;
        for (const auto& file : fs::directory_iterator(account)) {
            const auto ext = Lower(file.path().extension().wstring());
            if (ext != L".dat" && ext != L".cfg") continue;
            if (!file.is_regular_file()) return 0;
            has_data |= ext == L".dat";
            files.push_back(file.path());
        }
        if (!has_data) continue;
        const auto out = staging / account.path().filename();
        fs::create_directory(out);
        for (const auto& f : files) {
            if (!fs::copy_file(f, out / f.filename())) return 0;
            ++count;
        }
    }
    if (count) fs::rename(staging, dest);
    return count;
}
}  // namespace ds2coop::saves
