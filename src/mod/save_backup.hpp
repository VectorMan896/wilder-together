#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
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
