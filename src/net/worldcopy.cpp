#include "net/worldcopy.hpp"

#include <windows.h>

#include <bcrypt.h>
#include <compressapi.h>

#include <algorithm>
#include <array>
#include <cstring>

namespace ds2coop::net {
namespace {

constexpr std::size_t kHead = 12, kSum = 0x1EC, kSize = 0x1FC, kVersion = 0x24, kLeast = 0x1000;
constexpr char kMark[4] = {'W', 'T', 'W', '1'};

bool Sum(std::span<const std::uint8_t> save, std::array<std::uint8_t, 16>* out) {
    const auto body = save.subspan(kSaveHead);
    if (BCryptHash(BCRYPT_MD5_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(body.data()), static_cast<ULONG>(body.size()), out->data(), 16) < 0)
        return false;
    (*out)[0] ^= 6;
    return true;
}

}  // namespace

std::size_t SaveSize(std::span<const std::uint8_t> buffer) {
    if (buffer.size() < kSaveHead || buffer[kVersion] != kSaveVersion) return 0;
    std::uint32_t body = 0;
    std::memcpy(&body, &buffer[kSize], 4);
    return body >= kLeast && body <= kSaveMax - kSaveHead && kSaveHead + body <= buffer.size() ? kSaveHead + body : 0;
}

std::vector<std::uint8_t> PackWorld(std::vector<std::uint8_t>* save, std::uint32_t world) {
    std::array<std::uint8_t, 16> sum;
    if (SaveSize(*save) != save->size() || !Sum(*save, &sum)) return {};
    std::memcpy(save->data() + kSum, sum.data(), 16);
    std::vector<std::uint8_t> out(kHead + save->size() + save->size() / 8 + 4096);
    const auto size = static_cast<std::uint32_t>(save->size());
    std::memcpy(&out[0], kMark, 4);
    std::memcpy(&out[4], &world, 4);
    std::memcpy(&out[8], &size, 4);
    COMPRESSOR_HANDLE h = nullptr;
    SIZE_T n = 0;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h)) return {};
    if (!Compress(h, save->data(), save->size(), &out[kHead], out.size() - kHead, &n)) n = 0;
    CloseCompressor(h);
    if (!n) return {};
    out.resize(kHead + n);
    out.shrink_to_fit();
    return out;
}

std::vector<std::uint8_t> UnpackWorld(std::span<const std::uint8_t> packed, std::uint32_t* world, std::string* error) {
    const auto no = [&](const char* why) { return *error = why, std::vector<std::uint8_t>{}; };
    std::uint32_t size = 0;
    if (packed.size() <= kHead || std::memcmp(packed.data(), kMark, 4)) return no("it is not a world");
    std::memcpy(world, &packed[4], 4);
    std::memcpy(&size, &packed[8], 4);
    if (!*world || size < kSaveHead + kLeast || size > kSaveMax) return no("its size is wrong");
    std::vector<std::uint8_t> save(size);
    DECOMPRESSOR_HANDLE h = nullptr;
    SIZE_T n = 0;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &h)) return no("Windows cannot unpack it");
    const bool ok = Decompress(h, &packed[kHead], packed.size() - kHead, save.data(), save.size(), &n) && n == size;
    CloseDecompressor(h);
    if (!ok) return no("it is damaged");
    if (save[kVersion] != kSaveVersion) return no("another version of the save format");
    std::array<std::uint8_t, 16> sum;
    if (SaveSize(save) != size || !Sum(save, &sum) || std::memcmp(sum.data(), &save[kSum], 16)) return no("its checksum is wrong");
    return save;
}

}  // namespace ds2coop::net
