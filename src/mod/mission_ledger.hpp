#pragma once
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <span>
#include <vector>

#include "mod/mission_recovery.hpp"

namespace ds2coop::floor {

// One random ticket for each pickup. Never infer identity from a network
// address, a player slot, or a mission handle shared by every save.
inline constexpr std::uint32_t kRestore = 0x80000000u;
struct Receipt {
    std::uint64_t host;
    ReturningPiece piece;
    std::uint32_t ticket;
    bool Valid() const {
        return host && host != ~0ull && ticket && !(ticket & kRestore) &&
               piece.Matches(piece.local, piece.link, piece.name, piece.link, piece.name);
    }
    bool SameRecord(std::uint64_t id, std::uint64_t link, std::uint32_t name) const {
        return host == id && piece.link == link && piece.name == name;
    }
};

// Fixed-width little endian on Windows. Explicit fields only, no engine
// pointers or compiler padding. Host and guest use separate files per copy.
class MissionLedger {
    static constexpr std::size_t kLimit = 512, kHeader = 12, kRow = 32;
    std::vector<Receipt> rows_;
    std::filesystem::path path_;
    bool host_ = false, dirty_ = false;

    static std::uint32_t Sum(std::span<const std::uint8_t> bytes) {
        std::uint32_t h = 2166136261u;
        for (auto b : bytes) h = (h ^ b) * 16777619u;
        return h;
    }

public:
    const Receipt* Find(std::uint64_t id, std::uint64_t link, std::uint32_t name,
                        std::uint32_t ticket = 0) const {
        if (!host_ && !ticket) return nullptr;
        for (const auto& r : rows_)
            if (r.SameRecord(id, link, name) && (!ticket || ticket == r.ticket)) return &r;
        return nullptr;
    }

    bool Allows(std::uint64_t id, std::uint64_t link, std::uint32_t name,
                std::uint32_t key, std::uint32_t request) const {
        const auto ticket = request & ~kRestore;
        const auto* r = Find(id, link, name, ticket);
        return host_ && (request & kRestore) && ticket && r && std::uint32_t(r->piece.local) == key;
    }

    void Forget(std::uint64_t host, std::uint32_t ticket = 0) {
        if (std::erase_if(rows_, [&](const Receipt& r) {
                return r.host == host && (!ticket || r.ticket == ticket);
            })) dirty_ = true;
    }

    void Put(Receipt r) {
        if (!r.Valid()) return;
        Forget(r.host, host_ ? 0 : r.ticket);
        if (rows_.size() == kLimit) rows_.erase(rows_.begin());
        rows_.push_back(r);
        dirty_ = true;
    }

    bool Load(const std::filesystem::path& path, bool host) {
        rows_.clear();
        path_ = path;
        host_ = host;
        dirty_ = false;
        if (path.empty()) return true;
        std::vector<std::uint8_t> bytes(kHeader + kLimit * kRow + 1);
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
        DWORD n = 0;
        const bool read = ReadFile(f, bytes.data(), DWORD(bytes.size()), &n, nullptr) != FALSE;
        CloseHandle(f);
        if (!read || n < kHeader || n == bytes.size()) return false;
        bytes.resize(n);
        const auto* p = bytes.data();
        auto get = [&p](auto& value) {
            std::memcpy(&value, p, sizeof(value));
            p += sizeof(value);
        };
        std::uint32_t magic, count, hash;
        get(magic); get(count); get(hash);
        if (magic != (host ? 0x31485457u : 0x31475457u) || count > kLimit ||
            n != kHeader + count * kRow || Sum(std::span(bytes).subspan(kHeader)) != hash) return false;
        std::vector<Receipt> valid;
        for (std::uint32_t i = 0; i < count; ++i) {
            Receipt r{};
            get(r.host); get(r.piece.local); get(r.piece.link); get(r.piece.name); get(r.ticket);
            if (!r.Valid() || std::any_of(valid.begin(), valid.end(), [&](const auto& old) {
                    return old.host == r.host && (host || old.ticket == r.ticket);
                })) return false;
            valid.push_back(r);
        }
        rows_ = std::move(valid);
        return true;
    }

    // Game thread only, outside the baggage lock. A failed write leaves
    // the previous complete generation intact and is retried later.
    bool Flush() {
        if (!dirty_ || path_.empty()) return true;
        std::vector<std::uint8_t> bytes(kHeader + rows_.size() * kRow);
        auto* p = bytes.data();
        auto put = [&p](auto value) {
            std::memcpy(p, &value, sizeof(value));
            p += sizeof(value);
        };
        put(host_ ? 0x31485457u : 0x31475457u);
        put(std::uint32_t(rows_.size()));
        put(std::uint32_t{});
        for (const auto& r : rows_) {
            put(r.host); put(r.piece.local); put(r.piece.link); put(r.piece.name); put(r.ticket);
        }
        const auto hash = Sum(std::span(bytes).subspan(kHeader));
        std::memcpy(bytes.data() + 8, &hash, sizeof(hash));
        const auto tmp = path_.wstring() + L".tmp";
        HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        DWORD n = 0;
        const bool ok = WriteFile(f, bytes.data(), DWORD(bytes.size()), &n, nullptr) &&
                        n == bytes.size() && FlushFileBuffers(f);
        CloseHandle(f);
        if (!ok || !MoveFileExW(tmp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return false;
        dirty_ = false;
        return true;
    }
};
}  // namespace ds2coop::floor
