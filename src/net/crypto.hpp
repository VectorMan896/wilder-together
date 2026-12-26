#pragma once
// Cryptography for the link, on Windows CNG (bcrypt.dll): no third-party code.
//   HMAC-SHA256  keys and handshake authentication
//   AES-256-GCM  every packet after the handshake (encrypted and authenticated)
//   system RNG   join codes and handshake nonces
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>

namespace ds2coop::crypto {

inline constexpr std::size_t kHmacSize = 32;
inline constexpr std::size_t kKeySize = 32;
inline constexpr std::size_t kTagSize = 16;
inline constexpr std::size_t kNonceSize = 12;

using Bytes = std::span<const std::uint8_t>;

bool Random(std::span<std::uint8_t> out) noexcept;

// HMAC-SHA256 over the concatenation of `parts` (at most 4, at most 2048 bytes in all).
bool Hmac(Bytes key, std::initializer_list<Bytes> parts, std::uint8_t (&out)[kHmacSize]) noexcept;

// Constant-time comparison (for MACs).
bool Equal(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) noexcept;

// One AES-256-GCM key. Not copyable; movable.
class AeadKey {
public:
    AeadKey() = default;
    ~AeadKey();
    AeadKey(const AeadKey&) = delete;
    AeadKey& operator=(const AeadKey&) = delete;
    AeadKey(AeadKey&& o) noexcept;
    AeadKey& operator=(AeadKey&& o) noexcept;

    bool Set(const std::uint8_t (&key)[kKeySize]) noexcept;
    void Clear() noexcept;
    bool Valid() const noexcept { return handle_ != nullptr; }

    // out must hold plain.size() bytes; tag gets kTagSize bytes. The nonce must never repeat for one key.
    bool Seal(const std::uint8_t (&nonce)[kNonceSize], Bytes aad, Bytes plain, std::uint8_t* out,
              std::uint8_t (&tag)[kTagSize]) const noexcept;
    // false when the tag does not match (tampered, wrong key, wrong aad) or on an error; out holds cipher.size() bytes.
    bool Open(const std::uint8_t (&nonce)[kNonceSize], Bytes aad, Bytes cipher, const std::uint8_t (&tag)[kTagSize],
              std::uint8_t* out) const noexcept;

private:
    void* handle_ = nullptr;  // BCRYPT_KEY_HANDLE
};

// Sliding replay window over 64-bit packet counters (counter 0 is never valid).
class ReplayWindow {
public:
    // true if `counter` was not seen yet and is not too old. Call Accept only after the packet authenticated.
    bool Check(std::uint64_t counter) const noexcept;
    void Accept(std::uint64_t counter) noexcept;
    void Reset() noexcept { top_ = 0, bits_ = 0; }

private:
    std::uint64_t top_ = 0;   // highest accepted counter
    std::uint64_t bits_ = 0;  // bit i set: counter top_ - i accepted
};

}  // namespace ds2coop::crypto
