#include "net/crypto.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <cstring>

namespace ds2coop::crypto {

namespace {
bool Ok(NTSTATUS s) { return s >= 0; }
}  // namespace

bool Random(std::span<std::uint8_t> out) noexcept {
    return Ok(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}

bool Hmac(Bytes key, std::initializer_list<Bytes> parts, std::uint8_t (&out)[kHmacSize]) noexcept {
    std::uint8_t buf[2048];
    std::size_t n = 0;
    if (parts.size() > 4) return false;
    for (const Bytes& p : parts) {
        if (p.size() > sizeof(buf) - n) return false;
        if (!p.empty()) std::memcpy(buf + n, p.data(), p.size());
        n += p.size();
    }
    const NTSTATUS s = BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()),
                                  buf, static_cast<ULONG>(n), out, kHmacSize);
    SecureZeroMemory(buf, n);
    return Ok(s);
}

bool Equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) noexcept {
    std::uint8_t d = 0;
    for (std::size_t i = 0; i < n; ++i) d |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    return d == 0;
}

AeadKey::~AeadKey() { Clear(); }

AeadKey::AeadKey(AeadKey&& o) noexcept : handle_(o.handle_) { o.handle_ = nullptr; }

AeadKey& AeadKey::operator=(AeadKey&& o) noexcept {
    if (this != &o) {
        Clear();
        handle_ = o.handle_;
        o.handle_ = nullptr;
    }
    return *this;
}

bool AeadKey::Set(const std::uint8_t (&key)[kKeySize]) noexcept {
    Clear();
    BCRYPT_KEY_HANDLE h = nullptr;
    if (!Ok(BCryptGenerateSymmetricKey(BCRYPT_AES_GCM_ALG_HANDLE, &h, nullptr, 0, const_cast<PUCHAR>(key), kKeySize, 0)))
        return false;
    handle_ = h;
    return true;
}

void AeadKey::Clear() noexcept {
    if (handle_) BCryptDestroyKey(static_cast<BCRYPT_KEY_HANDLE>(handle_));
    handle_ = nullptr;
}

bool AeadKey::Seal(const std::uint8_t (&nonce)[kNonceSize], Bytes aad, Bytes plain, std::uint8_t* out,
                   std::uint8_t (&tag)[kTagSize]) const noexcept {
    if (!handle_) return false;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce);
    info.cbNonce = kNonceSize;
    info.pbAuthData = const_cast<PUCHAR>(aad.data());
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = tag;
    info.cbTag = kTagSize;
    ULONG done = 0;
    const NTSTATUS s = BCryptEncrypt(static_cast<BCRYPT_KEY_HANDLE>(handle_), const_cast<PUCHAR>(plain.data()),
                                     static_cast<ULONG>(plain.size()), &info, nullptr, 0, out,
                                     static_cast<ULONG>(plain.size()), &done, 0);
    return Ok(s) && done == plain.size();
}

bool AeadKey::Open(const std::uint8_t (&nonce)[kNonceSize], Bytes aad, Bytes cipher, const std::uint8_t (&tag)[kTagSize],
                   std::uint8_t* out) const noexcept {
    if (!handle_) return false;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = const_cast<PUCHAR>(nonce);
    info.cbNonce = kNonceSize;
    info.pbAuthData = const_cast<PUCHAR>(aad.data());
    info.cbAuthData = static_cast<ULONG>(aad.size());
    info.pbTag = const_cast<PUCHAR>(tag);
    info.cbTag = kTagSize;
    ULONG done = 0;
    const NTSTATUS s = BCryptDecrypt(static_cast<BCRYPT_KEY_HANDLE>(handle_), const_cast<PUCHAR>(cipher.data()),
                                     static_cast<ULONG>(cipher.size()), &info, nullptr, 0, out,
                                     static_cast<ULONG>(cipher.size()), &done, 0);
    return Ok(s) && done == cipher.size();
}

bool ReplayWindow::Check(std::uint64_t counter) const noexcept {
    if (counter == 0) return false;
    if (counter > top_) return true;
    const std::uint64_t age = top_ - counter;
    if (age >= 64) return false;
    return !(bits_ & (1ull << age));
}

void ReplayWindow::Accept(std::uint64_t counter) noexcept {
    if (counter > top_) {
        const std::uint64_t shift = counter - top_;
        bits_ = shift >= 64 ? 0 : bits_ << shift;
        bits_ |= 1;
        top_ = counter;
    } else {
        bits_ |= 1ull << (top_ - counter);
    }
}

}  // namespace ds2coop::crypto
