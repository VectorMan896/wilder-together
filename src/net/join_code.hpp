#pragma once
// The join code: 20 random Crockford base32 characters (100 bits), shown as XXXXX-XXXXX-XXXXX-XXXXX.
// It is the session's only secret: both games derive the link key from it, and it never goes on the wire.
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

}  // namespace ds2coop::join_code
