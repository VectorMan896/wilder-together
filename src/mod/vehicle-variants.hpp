#pragma once
#include "mod/castindex.hpp"
namespace ds2coop::variants {
enum class Source { unavailable, held, resident, file };
inline Source Resolve(std::string_view key,bool held) {
    if (key.size()!=32 || key.find_first_not_of("0")==key.npos ||
        key.find_first_not_of("0123456789ABCDEF")!=key.npos) return Source::unavailable;
    if (held) return Source::held;
    auto f=castload::VehicleFileOf(key);
    if (f.file.empty()) return Source::unavailable;
    return f.resident ? Source::resident : Source::file;
}
}
