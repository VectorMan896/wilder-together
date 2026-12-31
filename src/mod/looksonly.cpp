#include "mod/looksonly.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <vector>

#include "mod/fxprobe.hpp"
#include "mod/grabhunter_rules.hpp"
#include "mod/hooks.hpp"
#include "mod/log.hpp"

namespace ds2coop::looksonly {
namespace {

template <class T>
T Rd(const void* p, std::size_t at) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + at, &v, sizeof(v));
    return v;
}

// The parts left out of the entity this thread makes now, null while it makes none: the builder (0x12E120) runs inside CreateEntity.
struct Making {
    std::vector<void*> left_out;
    std::string names;
};
thread_local Making* t_making = nullptr;

// 0x163BF0 ties the message handlers of a part to the part. For one that was not made the builder gives it the part's resource, and the
// part's code would run on that. Not tied, the builder marks them as nobody's itself (0x12E9A0) and the game passes them over (0x161A47).
using BindFn = bool(__fastcall*)(void* table, void* handlers, void* part, void* resource);
BindFn g_bind = nullptr;
bool __fastcall BindDetour(void* table, void* handlers, void* part, void* resource) {
    if (const Making* m = t_making; m && part == resource && std::find(m->left_out.begin(), m->left_out.end(), resource) != m->left_out.end())
        return false;
    return g_bind(table, handlers, part, resource);
}

}  // namespace

void Install() {
    void* const f = game::Get().component_bind;
    if (!f || !hooks::Create("component_bind", reinterpret_cast<BindFn>(f), &BindDetour, &g_bind)) g_bind = nullptr;
    LOG("[looks] entities as a picture only: %s", Ready() ? "can be made" : "NOT possible (an address is missing)");
}

bool Ready() { return g_bind && fxprobe::AddHooked(); }

bool LeavesOut(void* resource) {
    Making* m = t_making;
    if (!m || !resource) return false;
    const std::string cls = game::ClassName(resource);
    if (IsLook(cls)) return false;
    m->left_out.push_back(resource);
    m->names += " " + (cls.starts_with(".?AV") ? cls.substr(4, cls.find('@') - 4) : cls);
    return true;
}

std::string Acting(const void* entity) {
    std::string out;
    const char* list = Rd<const char*>(entity, 0xA8);
    const auto n = std::min(Rd<std::uint32_t>(entity, 0xA0), 256u);
    for (std::uint32_t i = 0; list && i < n; ++i) {
        const std::string cls = game::ClassName(Rd<void*>(list, i * std::size_t{8}));
        if (!IsLook(cls)) out += " " + cls;
    }
    if (Rd<void*>(entity, 0xC0)) out += " (a mover)";
    if (const int later = Rd<int>(entity, 0x310)) out += " (" + std::to_string(later) + " to be made later)";
    return out;
}

Made Make(void* resource, const game::WorldTransform& at) {
    Made made;
    // Only a plain entity: a player, a vehicle or a weapon does things without any part.
    if (!Ready() || t_making || !game::IsClass(resource, "EntityResource")) return made.why = "not a plain entity's resource", made;
    Making making;
    {
        game::PlayerSlots slots;  // nothing its start does may stay on your player
        game::SavePlayerSlots(&slots);
        t_making = &making;
        made.entity = game::CreateEntity(resource, at);
        t_making = nullptr;
        game::RestorePlayerSlots(slots, "when a picture of an entity was made");
    }
    made.left_out = making.names;
    if (!made.entity) return made.why = "the game did not make it", made;
    const std::string acting = Acting(made.entity);
    if (!acting.empty()) made.why = "it has parts that act:" + acting;
    else if (!game::IsClass(made.entity, "Entity")) made.why = std::string("it is a ") + game::ClassName(made.entity);
    else if (!Rd<void*>(made.entity, 0xC8)) made.why = "it has no model";
    if (!made.why.empty()) game::RemoveEntity(made.entity, false), made.entity = nullptr;
    else game::SetEntityCollision(made.entity, false);
    return made;
}

}  // namespace ds2coop::looksonly
