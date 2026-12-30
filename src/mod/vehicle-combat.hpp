#pragma once
#include <atomic>
namespace ds2coop::ridefire {
// Identity token only. The parent may disappear on the next game tick.
inline std::atomic<const void*> parent{nullptr};
enum class Source { ignore, rider, vehicle, unknown, sticky, count };
inline Source Classify(bool replay,const void* ride,const void* first,const void* shooter,
                       bool player,unsigned gun) {
    if (replay) return Source::ignore;
    if (gun==19) return Source::sticky;
    if (!ride) return Source::ignore;
    // A bullet names its shooter by the entity + 0x20 (docs/re/gun-shots.md, step 3).
    if (ride==first || ride==shooter || static_cast<const char*>(ride)+0x20==shooter) return Source::vehicle;
    return player ? Source::rider : Source::unknown;
}
inline const char* Label(Source s) {
    switch (s) {
    case Source::rider:return "player-while-riding";
    case Source::vehicle:return "vehicle-match";
    case Source::sticky:return "sticky-candidate";
    default:return "unattributed";
    }
}
}
