#pragma once
// Player names (docs/link-protocol.md type 13): each game sends its player's name, so the others can show it (the
// owner of a piece on the shared floor). Names cross a trust boundary and end up in the game's UI text, which reads
// markup tags: only printable characters, no '<', '>' or '&', at most kNameMax bytes of well-formed UTF-8.
//   [0] type 13  [1] zero  [2] length u8 (1..kNameMax)  [3] zero  then the name's bytes (no terminator)
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgName = 13;
inline constexpr std::size_t kNameHeader = 4, kNameMax = 32;
inline constexpr std::uint64_t kNameEveryMs = 2000;

// The text as a name: control characters and malformed UTF-8 dropped, '<' '>' '&' made '(' ')' '+', spaces trimmed,
// cut to kNameMax bytes at a character boundary. Empty if nothing is left.
std::string SanitizeName(std::string_view text);
// The plain string value of `key` in a JSON text, or "" (missing, or with escapes in it).
std::string JsonText(std::string_view json, std::string_view key);
// True if `name` is what SanitizeName would make of it and not empty.
bool ValidName(std::string_view name);
// The name shown for a player who sent none (no player_name and no online name): "Player 1" for the host (player 0),
// "Player 2".. "Player 4" for the guests, as the co-op window numbers them. Empty for a player number out of range.
std::string DefaultName(int player);

// Empty for a name that is not ValidName.
std::vector<std::uint8_t> EncodeName(std::string_view name);
// False for a malformed message: wrong type or size, nonzero padding, a name that is not ValidName.
bool DecodeName(std::span<const std::uint8_t> in, std::string* out);

}  // namespace ds2coop::net
