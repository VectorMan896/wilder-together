#include "net/join_code.hpp"

#include <cstdint>
#include <cstring>

#include "net/crypto.hpp"

namespace ds2coop::join_code {

namespace {
constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";  // Crockford: no I, L, O, U
}

std::string Generate() {
    std::uint8_t raw[kChars];
    if (!crypto::Random(raw)) return {};
    std::string s;
    for (std::uint8_t b : raw) s += kAlphabet[b & 31];  // 256 is a multiple of 32: no bias
    return Format(s);
}

std::string Normalize(const std::string& text) {
    std::string out;
    for (char c : text) {
        if (c == '-' || c == ' ') continue;
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if (c == 'I' || c == 'L') c = '1';
        if (c == 'O') c = '0';
        if (!std::strchr(kAlphabet, c) || c == '\0') return {};
        out += c;
        if (out.size() > kChars) return {};
    }
    return out.size() == kChars ? out : std::string();
}

std::string Format(const std::string& normalized) {
    std::string out;
    for (std::size_t i = 0; i < normalized.size(); ++i) {
        if (i && i % 5 == 0) out += '-';
        out += normalized[i];
    }
    return out;
}

}  // namespace ds2coop::join_code
