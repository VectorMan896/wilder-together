#include "mod/saves.hpp"
#include "mod/save_backup.hpp"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <filesystem>
#include <map>
#include <string>
#include <system_error>
#include <vector>

#include "mod/feed.hpp"
#include "mod/game.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::saves {


namespace {

// The worker's job: +0x00 SaveDataSlotPC*, +0x08 type (2 write, 3 delete), +0x10 full path (char*, e.g.
// "user:...autosave0.dat"), +0x18 data, +0x20 size.
using JobFn = std::uint8_t(__fastcall*)(void* system, void* job);
JobFn g_write = nullptr;
JobFn g_delete = nullptr;
std::atomic<bool> g_installed{false};
std::atomic<bool> g_blocked{false};
std::atomic<bool> g_held{false};  // Hold
std::atomic<long> g_skipped{0};
constexpr std::uint8_t kSaveOk = 2;

// The backup at the first connection, a guest's or the host's: saves wait for it (the save worker thread waits, the game goes on).
std::atomic<bool> g_backup_started{false};
std::atomic<bool> g_backup_host{false};  // the host's: its saves are written also when the backup fails, or its night would be lost
std::atomic<HANDLE> g_backup_done{nullptr};  // manual-reset event, set when the backup ended (or was never needed)
std::atomic<bool> g_partner_body{false};
std::atomic<int> g_my_player{-1}, g_others{0}, g_bodies{0};  // NoteSession
std::atomic<long> g_host_logged{0};
std::atomic<long> g_written{0};

// The job's path, lower case, or "" if unreadable (read guarded: the worker thread, the game's own memory).
void JobPath(void* job, char* out, std::size_t size) {
    out[0] = 0;
    const char* path = nullptr;
    if (!job || !game::ReadMemory(static_cast<char*>(job) + 0x10, &path, sizeof(path)) || !path) return;
    std::size_t n = 0;
    char c = 0;
    while (n + 1 < size && game::ReadMemory(path + n, &c, 1) && c) out[n++] = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    out[n] = 0;
}

bool IsProfile(void* job) {
    char path[512];
    JobPath(job, path, sizeof(path));
    return ProfilePath(path);
}

// Skipped when blocked, unless it is the options file (it must still be saved). A path that cannot be read is skipped
// too: a save written by mistake is the one thing this must not do.
bool Skip(void* job, const char* what) {
    if (g_held.load(std::memory_order_acquire) && !IsProfile(job)) {
        LOG("[save] visiting the host's world: %s skipped (your save files stay as they were)", what);
        return true;
    }
    if (g_backup_started.load(std::memory_order_acquire)) {
        const HANDLE done = g_backup_done.load(std::memory_order_acquire);
        const bool host = g_backup_host.load(std::memory_order_acquire);
        if (!done && !host) return !IsProfile(job);  // starting, or event creation failed
        if (done && WaitForSingleObject(done, 0) != WAIT_OBJECT_0) {
            // The backup is copying the save files: this save waits for it, at most 2 minutes (the host 20 s,
            // then it is written). Not done by then: this
            // save is skipped (the save on disk is kept), never written over an unbacked-up save (review 2026-12-13).
            LOG("[save] a save waits for the backup to finish");
            if (WaitForSingleObject(done, host ? 20000 : 120000) != WAIT_OBJECT_0 && !host) {
                LOG("[save] the backup is still not done after 2 minutes: this save skipped (the save on disk is kept)");
                return !IsProfile(job);
            }
        }
    }
    char path[512];
    JobPath(job, path, sizeof(path));
    if (!g_blocked.load(std::memory_order_acquire)) {
        if (g_backup_started.load() && !std::strstr(path, "profile.dat") && g_written.fetch_add(1) < 200)
            LOG("[save] %s of %s (guest %d; your partner's copy %s in your world: %d bod%s, %d other player(s) "
                "connected)", what, path[0] ? path : "?", g_my_player.load(), g_partner_body.load() ? "WAS" : "was not",
                g_bodies.load(), g_bodies.load() == 1 ? "y" : "ies", g_others.load());
        else if (g_my_player.load() == 0 && g_others.load() > 0 && !std::strstr(path, "profile.dat") &&
                 g_host_logged.fetch_add(1) < 200)  // logger: the host's own save, as usual
            LOG("[save] host: %s of %s with %d guest(s) connected and %d of their bod%s in your world (each guest's "
                "game saves its own world, guarded as with one guest)", what, path[0] ? path : "?", g_others.load(),
                g_bodies.load(), g_bodies.load() == 1 ? "y" : "ies");
        return false;
    }
    if (ProfilePath(path)) return false;
    const long n = g_skipped.fetch_add(1) + 1;
    if (n <= 200) LOG("[save] guest session: %s of %s skipped (the save on disk is kept as it was)", what, path[0] ? path : "?");
    return true;
}

std::uint8_t __fastcall WriteDetour(void* system, void* job) {
    return Skip(job, "write") ? kSaveOk : g_write(system, job);
}
std::uint8_t __fastcall DeleteDetour(void* system, void* job) {
    return Skip(job, "delete") ? kSaveOk : g_delete(system, job);
}

// Documents\DEATH STRANDING 2 - ON THE BEACH (where the game keeps a folder of saves per account), or empty.
fs::path GameDocuments() {
    PWSTR docs = nullptr;
    fs::path p;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) && docs)
        p = fs::path(docs) / L"DEATH STRANDING 2 - ON THE BEACH";
    CoTaskMemFree(docs);
    return p;
}

// Every save file of every account, but the options: size and time.
std::map<fs::path, std::pair<std::uintmax_t, fs::file_time_type>> SaveFiles() {
    std::map<fs::path, std::pair<std::uintmax_t, fs::file_time_type>> out;
    std::error_code ec;
    for (const auto& account : fs::directory_iterator(GameDocuments(), ec)) {
        if (!account.is_directory(ec) || Lower(account.path().filename().wstring()) == L"ds2coop-backups") continue;
        for (const auto& f : fs::directory_iterator(account, ec))
            if (Lower(f.path().filename().wstring()) != L"profile.dat") out[f.path()] = {f.file_size(ec), f.last_write_time(ec)};
    }
    return out;
}

bool MakeBackup() {
    const fs::path root = GameDocuments();
    std::error_code ec;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t stamp[64];
    swprintf_s(stamp, L"%04u-%02u-%02u %02u-%02u-%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    const fs::path backups = root / L"ds2coop-backups";
    const fs::path dest = backups / stamp;
    std::vector<std::wstring> names;
    for (const auto& d : fs::directory_iterator(backups, ec))
        if (const std::wstring n = d.path().filename().wstring(); d.is_directory(ec) && BackupStamp(n)) names.push_back(n);
    if (!names.empty())
        if (const std::wstring last = *std::max_element(names.begin(), names.end()); SavesUnchanged(root, backups / last)) {
            LOG("[save] backup: no save has changed since %ls, that copy stands", last.c_str());
            return true;
        }
    const unsigned files = CopyAccounts(root, dest);
    if (!files) return false;
    LOG("[save] backup: %u file(s) copied to %ls", files, dest.c_str());
    // Only folders named like this code names them ("YYYY-MM-DD HH-MM-SS") are removed.
    names.push_back(stamp);
    for (const std::wstring& n : OldBackups(names)) {
        fs::remove_all(backups / n, ec);
        if (!ec) LOG("[save] backup: the old backup %ls removed", n.c_str());
    }
    return true;
}

DWORD WINAPI BackupThread(void*) {
    bool complete = false;
    try {
        complete = MakeBackup();
    } catch (const std::exception& e) {
        LOG("[save] backup failed: %s", e.what());
    }
    if (!complete && g_backup_host.load()) {
        LOG("[save] backup FAILED: the host's saves are written all the same");
        feed::Post("Your saves could not be copied before this session");
    } else if (!complete) {
        g_blocked.store(true);
        LOG("[save] backup incomplete: saves blocked for this run");
    }
    SetEvent(g_backup_done.load());
    return 0;
}

}  // namespace

bool Install() {
    if (!game::Get().save_write || !game::Get().save_delete) {
        LOG("[save] address missing: a guest's saves could not be protected (no guest sessions)");
        return false;
    }
    const bool ok = hooks::Create("save_write", game::Get().save_write, &WriteDetour, &g_write) &&
                    hooks::Create("save_delete", game::Get().save_delete, &DeleteDetour, &g_delete);
    g_installed.store(ok);
    if (!ok) LOG("[save] hooks failed: a guest's saves could not be protected (no guest sessions)");
    return ok;
}

bool Installed() { return g_installed.load(); }

void BlockUntilExit() {
    if (g_blocked.exchange(true)) return;
    LOG("[save] guest session: the game's saves are not written until it is closed (profile.dat still is)");
}

void BackupThenSave(bool host) {
    if (g_blocked.load()) return;  // nothing is written (a second copy of the game)
    if (host && !g_backup_started.load()) g_backup_host.store(true, std::memory_order_release);
    if (g_backup_started.exchange(true)) return;  // once per game run
    const HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!done) {
        if (!host) g_blocked.store(true);
        LOG("[save] backup event creation failed: %s", host ? "no backup" : "saves blocked for this run");
        return;
    }
    g_backup_done.store(done, std::memory_order_release);
    LOG("[save] %s session: your game saves as usual; your saves are backed up first", host ? "host" : "guest");
    if (HANDLE th = CreateThread(nullptr, 0, &BackupThread, nullptr, 0, nullptr)) {
        CloseHandle(th);
    } else {
        LOG("[save] backup: could not start (error %lu)%s", GetLastError(), host ? "" : ": saves are not written this session instead");
        if (!host) g_blocked.store(true);
        SetEvent(done);
    }
}

void NotePartnerBody(bool present) { g_partner_body.store(present, std::memory_order_relaxed); }

void NoteSession(int my_player, int others, int bodies) {
    g_my_player.store(my_player, std::memory_order_relaxed);
    g_others.store(others, std::memory_order_relaxed);
    g_bodies.store(bodies, std::memory_order_relaxed);
    g_partner_body.store(bodies > 0, std::memory_order_relaxed);  // false again once the last body is gone
}

void Hold(bool on) {
    static std::map<fs::path, std::pair<std::uintmax_t, fs::file_time_type>> s_files;
    if (on == g_held.load()) return;
    if (on) s_files = SaveFiles();
    else LOG("[save] the visit is over: %zu save file(s), %s", s_files.size(), SaveFiles() == s_files ? "all as they were"
             : g_blocked.load() ? "changed by the other copy of the game on this PC (this one writes none)" : "NOT all as they were");
    g_held.store(on, std::memory_order_release);
    LOG("[save] save files are %s", on ? "closed: nothing is written until your own world stands again" : "written again");
}

bool Blocked() { return g_blocked.load(); }

}  // namespace ds2coop::saves
