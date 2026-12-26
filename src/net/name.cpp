#include "net/name.hpp"

namespace ds2coop::net {

namespace {
// The length of the well-formed UTF-8 character at s[i] (1..4), or 0 if it is malformed (RFC 3629: no overlongs,
// no surrogates, nothing past U+10FFFF).
std::size_t CharLength(std::string_view s, std::size_t i) {
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(s[k]); };
    const unsigned c = b(i);
    if (c < 0x80) return 1;
    std::size_t n = 0;
    unsigned lo = 0x80, hi = 0xBF;  // the range of the second byte
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c == 0xE0) n = 3, lo = 0xA0;
    else if (c >= 0xE1 && c <= 0xEC) n = 3;
    else if (c == 0xED) n = 3, hi = 0x9F;
    else if (c >= 0xEE && c <= 0xEF) n = 3;
    else if (c == 0xF0) n = 4, lo = 0x90;
    else if (c >= 0xF1 && c <= 0xF3) n = 4;
    else if (c == 0xF4) n = 4, hi = 0x8F;
    else return 0;
    if (i + n > s.size()) return 0;
    if (b(i + 1) < lo || b(i + 1) > hi) return 0;
    for (std::size_t k = 2; k < n; ++k)
        if (b(i + k) < 0x80 || b(i + k) > 0xBF) return 0;
    return n;
}
// Characters that change how text around them is shown and are invisible themselves: zero-width spaces and joiners
// (U+200B..U+200F), direction embeddings and overrides (U+202A..U+202E), isolates (U+2066..U+2069), the BOM (U+FEFF).
bool Invisible(std::string_view ch) {
    if (ch.size() != 3) return false;
    const auto b = [&](std::size_t k) { return static_cast<unsigned char>(ch[k]); };
    if (b(0) == 0xEF) return b(1) == 0xBB && b(2) == 0xBF;
    if (b(0) != 0xE2) return false;
    return (b(1) == 0x80 && ((b(2) >= 0x8B && b(2) <= 0x8F) || (b(2) >= 0xAA && b(2) <= 0xAE))) ||
           (b(1) == 0x81 && b(2) >= 0xA6 && b(2) <= 0xA9);
}
}  // namespace

std::string SanitizeName(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const std::size_t n = CharLength(text, i);
        if (n == 0) {  // a malformed byte: dropped
            ++i;
            continue;
        }
        std::string ch(text.substr(i, n));
        i += n;
        if (n == 1) {
            const auto u = static_cast<unsigned char>(ch[0]);
            if (u < 0x20 || u == 0x7F) continue;  // a control character
            if (ch[0] == '<') ch[0] = '(';
            else if (ch[0] == '>') ch[0] = ')';
            else if (ch[0] == '&') ch[0] = '+';
            else if (ch[0] == ' ' && out.empty()) continue;  // leading spaces
        } else if ((n == 2 && static_cast<unsigned char>(ch[0]) == 0xC2 && static_cast<unsigned char>(ch[1]) < 0xA0) ||
                   Invisible(ch)) {
            continue;  // a C1 control character, or an invisible one
        }
        if (out.size() + n > kNameMax) break;
        out += ch;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::string JsonText(std::string_view json, std::string_view key) {
    const std::string quoted = '"' + std::string(key) + '"';
    std::size_t at = json.find(quoted);
    if (at == json.npos) return {};
    at = json.find_first_not_of(" \t\r\n", at + quoted.size());
    if (at == json.npos || json[at] != ':') return {};
    at = json.find_first_not_of(" \t\r\n", at + 1);
    if (at == json.npos || json[at] != '"') return {};
    const std::size_t end = json.find('"', at + 1);
    if (end == json.npos) return {};
    const std::string_view v = json.substr(at + 1, end - at - 1);
    return v.find('\\') == v.npos ? std::string(v) : std::string();
}

bool ValidName(std::string_view name) { return !name.empty() && SanitizeName(name) == name; }

std::string DefaultName(int player) {
    if (player < 0 || player > 3) return {};
    return "Player " + std::to_string(player + 1);
}

std::vector<std::uint8_t> EncodeName(std::string_view name) {
    if (!ValidName(name)) return {};
    std::vector<std::uint8_t> out(kNameHeader + name.size(), 0);
    out[0] = kMsgName;
    out[2] = static_cast<std::uint8_t>(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) out[kNameHeader + i] = static_cast<std::uint8_t>(name[i]);
    return out;
}

bool DecodeName(std::span<const std::uint8_t> in, std::string* out) {
    if (in.size() < kNameHeader + 1 || in.size() > kNameHeader + kNameMax || in[0] != kMsgName || in[1] || in[3] ||
        in[2] != in.size() - kNameHeader)
        return false;
    std::string name(reinterpret_cast<const char*>(in.data() + kNameHeader), in.size() - kNameHeader);
    if (!ValidName(name)) return false;
    *out = std::move(name);
    return true;
}

}  // namespace ds2coop::net
