#include "net/join_code.hpp"

#include <cstdint>
#include <cstdlib>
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

bool ParseSteam(const std::string& text, SteamAddress* out) {
    const auto at = text.find('@');
    if (at == std::string::npos) return false;
    const std::string id = text.substr(at + 1);
    out->code = Normalize(text.substr(0, at));
    if (out->code.empty() || id.size() != 17 || id.find_first_not_of("0123456789") != std::string::npos) return false;
    out->host = std::strtoull(id.c_str(), nullptr, 10);
    return out->host >> 32 == 0x01100001;  // a person's account
}

std::string FormatSteam(const std::string& code, std::uint64_t host) {
    const std::string n = Normalize(code);
    return n.empty() ? "" : Format(n) + "@" + std::to_string(host);
}

std::string FromInvite(const std::string& text) {
    const auto at = text.find(kInvite);
    if (at == std::string::npos) return {};
    const std::size_t from = at + sizeof(kInvite) - 1;
    const std::string address = text.substr(from, text.find_first_of(" \"", from) - from);
    SteamAddress a;
    return ParseSteam(address, &a) ? address : "";
}

}  // namespace ds2coop::join_code
