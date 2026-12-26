#pragma once
// The join code: 20 random Crockford base32 characters (100 bits), shown as XXXXX-XXXXX-XXXXX-XXXXX.
// It is the session's only secret: both games derive the link key from it, and it never goes on the wire.
#include <cstdint>
#include <string>

namespace ds2coop::join_code {

inline constexpr std::size_t kChars = 20;

// A new random code, formatted with dashes. Empty if the system RNG failed.
std::string Generate();

// The code's 20 characters, upper case, without dashes or spaces; I/L read as 1 and O as 0.
// Empty if it is not a valid code.
std::string Normalize(const std::string& text);

// "ABCDE-FGHJK-MNPQR-STVWX" from 20 normalized characters.
std::string Format(const std::string& normalized);

// Where a guest finds a host on Steam: "ABCDE-FGHJK-MNPQR-STVWX@<the host's Steam id>". It is typed or pasted as the host's address.
struct SteamAddress {
    std::string code;        // normalized
    std::uint64_t host = 0;  // the account's 64-bit id
};
bool ParseSteam(const std::string& text, SteamAddress* out);
std::string FormatSteam(const std::string& code, std::uint64_t host);  // "" if the code is not valid

// What Steam hands to a friend who accepts an invitation: to the running game, or on the command line of the game it starts.
inline constexpr char kInvite[] = "+ds2coop_join ";
std::string FromInvite(const std::string& text);  // the Steam address in it, or ""

}  // namespace ds2coop::join_code
