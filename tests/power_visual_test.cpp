// Exercise the production effect selector, timing and teardown against synthetic
// entity lists. These mocks cannot establish visibility or validate DS2's ABI.
#include "mod/powerfx.hpp"
#include "mod/powervisual.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/castload.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>

using namespace ds2coop;
using namespace abilities;
namespace {
using fx::native::Collection;
using Blob = std::array<unsigned char, 512>;
template<class T> T Get(const Blob& b, int off) { T v; std::memcpy(&v, b.data() + off, sizeof(v)); return v; }
template<class T> void Put(Blob& b, int off, T value) { std::memcpy(b.data() + off, &value, sizeof(value)); }
game::Addresses bindings;
game::GameState state;
Blob sam{}, data{}, resource{}, entries{}, jump{}, tar{}, remote{}, outfit{}, other{}, fxs[8]{};
Blob *items[]{&jump, &tar};
void* handles[8]{};
void* worn = &outfit;
double samX = 0;
int plays{}, stops{}, lastIndex{};
void* expected = &resource;
void* lastTarget{};
bool Play(Collection* c, int i, bool idle) {
    if (!idle || c->resource != expected || c->count != (expected == &resource ? 2 : 1) || i >= c->count || c->lists[i].count) return false;
    ++plays;
    lastTarget = c->target;
    lastIndex = i;
    const int n = plays % 8;  // each effect its own component, with an offset of 1 m up and no turn
    fxs[n] = {};
    Put(fxs[n], 0x48, c->target);
    const std::array<float, 16> own{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1};
    Put(fxs[n], 0x70, own);
    handles[n] = fxs[n].data() + 0x20;
    c->lists[i] = {1, 1, &handles[n]};
    return true;
}
void Stop(Collection* c, int i) {
    if (c->lists[i].count) ++stops;
    c->lists[i].count = 0;
}
}  // namespace
namespace ds2coop::log {
void Write(const char*, ...) {}
}
namespace ds2coop::game {
const Addresses& Get() { return bindings; }
Build GameBuild() { return Build::v1_10_89; }
GameState ReadGameState() { return state; }
void* BodyInSlot(int slot) { return slot == 1 ? &remote : nullptr; }
void* LocalPlayerEntity() { return &sam; }
bool GetWorldTransform(void* p, WorldTransform* out) {
    *out = {};
    out->pos[0] = p == &sam ? samX : 0;
    out->rot[0] = out->rot[4] = out->rot[8] = 1;
    return true;
}
bool IsKindOf(const void* p, const char*) { return p != nullptr; }
bool IsClass(const void* p, const char* name) {
    if (p >= fxs && p < fxs + 8) return std::strcmp(name, "EffectComponent") == 0;
    return std::strcmp(name, p == &jump ? "ArtPartsEffectGroupResource" : "ArtPartsEffectResource") == 0;
}
bool ReadMemory(const void* at, void* out, std::size_t size) {
    std::memcpy(out, at, size);
    return true;
}
bool WriteMemory(void* at, const void* in, std::size_t size) {
    std::memcpy(at, in, size);
    return true;
}
}
namespace ds2coop::fxprobe {
void* Board() { return nullptr; }
}
namespace ds2coop::castload {
void* WornEntity() { return worn; }
void* DressedEntity(int slot) { return slot == 1 ? &other : nullptr; }
}

#define VERIFY(x) do { if (!(x)) { std::printf("Failed at %d: %s\n", __LINE__, #x); return 1; } } while (false)
int main() {
    state.known = true;
    bindings.effect_play_index = reinterpret_cast<void*>(Play);
    bindings.effect_stop_index = reinterpret_cast<void*>(Stop);
    Put(sam, 0xD8, &data);
    Put(data, 0xB0, &resource);
    Put(resource, 0x18, &entries);
    Put(entries, 0, 2);
    Put(entries, 8, items);
    // Padding permits fixed-length comparisons against longer candidate names.
    const char name[48] = "Effect_ChiralJump", tarName[48] = "Effect_HunterDragTar";
    Put(jump, 0x20, name);
    Put(tar, 0x20, tarName);
    const double here[3]{}, there[3]{20, 0, 0};
    // Where effect `n` (counted from 1) stands: locked in the world, its own offset added.
    const auto at = [](int n, float x) {
        const Blob& f = fxs[n % 8];
        return Get<unsigned char>(f, 0x194) == 1 && Get<float>(f, 0x120) == x && Get<float>(f, 0x128) == 1 && Get<float>(f, 0xF0) == 1;
    };
    // A jump: both ends show at once, each at its own place, and end by themselves.
    fx::Transition(0, &sam, jump_out, here, 100);
    VERIFY(plays == 1 && lastIndex == 0 && lastTarget == &outfit && at(1, 0));
    samX = 20;
    fx::Transition(0, &sam, jump_in, there, 350);
    fx::TickVisuals(&sam, 351);
    VERIFY(plays == 2 && stops == 0 && at(1, 0) && at(2, 20));
    fx::TickVisuals(&sam, 1650);
    VERIFY(stops == 1);
    fx::TickVisuals(&sam, 1900);
    VERIFY(stops == 2);
    // A dive: one pool. It stays while she sinks, goes along under the ground, starts again if it ends, stays where she comes up.
    samX = 0;
    fx::Transition(0, &sam, dive, here, 2000);
    VERIFY(plays == 3 && lastIndex == 1 && at(3, 0));
    samX = 5;
    fx::TickVisuals(&sam, 2500);
    VERIFY(at(3, 0));
    fx::Transition(0, &sam, under, here, 3200);
    fx::TickVisuals(&sam, 3300);
    VERIFY(at(3, 0));
    fx::TickVisuals(&sam, 3800);
    VERIFY(plays == 3 && at(3, 5));
    handles[3] = nullptr;
    fx::TickVisuals(&sam, 5000);
    VERIFY(plays == 4 && at(4, 5));
    fx::Transition(0, &sam, up, there, 9000);
    samX = 30;
    fx::TickVisuals(&sam, 9500);
    VERIFY(plays == 4 && at(4, 20));
    const int before = stops;
    fx::TickVisuals(&sam, 11000);
    VERIFY(stops == before + 1);
    // Another player's; nothing is stopped during a load, nor on a costume that is gone.
    fx::Transition(1, &remote, dive, here, 12000);
    VERIFY(plays == 5 && lastTarget == &other);
    state.loading = true;
    fx::TickVisuals(&sam, 12100);
    VERIFY(stops == before + 1);
    state.loading = false;
    fx::TickVisuals(&sam, 12200);
    VERIFY(stops == before + 2);
    fx::Transition(0, &sam, dive, here, 13000);
    VERIFY(plays == 6);
    worn = nullptr;
    fx::TickVisuals(&sam, 13100);
    VERIFY(stops == before + 2);
    handles[6] = nullptr;
    fx::TickVisuals(&sam, 13200);
    VERIFY(stops == before + 3);
    worn = &outfit;
    // The overlay's try-out: the names of Sam's list, the asked one at your feet.
    fx::Try(2);
    fx::TickVisuals(&sam, 14000);
    std::string tried;
    int count = 0;
    VERIFY(fx::Tried(&tried, &count) == 2 && count == 2 && tried == "Effect_HunterDragTar" && plays == 7 && lastIndex == 1 && at(7, 30));
    fx::TickVisuals(&sam, 18000);
    VERIFY(stops == before + 4);
    fx::Transition(1, &remote, rain, here, 18100);
    Put(entries, 0, 1025);
    fx::Transition(1, &remote, dive, here, 18200);
    VERIFY(plays == 7);
    // Prefer the dedicated surface group on a resident actor over generic tar.
    Blob effect{}, specialData{}, specialRes{}, head{};
    Blob* one[]{&effect};
    const char surface[48] = "effect_tar_surfacing";
    Put(entries, 0, 2);
    Put(other, 0xD8, &specialData);
    Put(specialData, 0xB0, &specialRes);
    Put(specialRes, 0x18, &head);
    Put(head, 0, 1);
    Put(head, 8, one);
    Put(effect, 0x20, surface);
    expected = &specialRes;
    fx::Transition(1, &remote, up, here, 19000);
    VERIFY(plays == 8 && lastTarget == &other && lastIndex == 0);
    fx::TickVisuals(&sam, 21000);
    VERIFY(stops == before + 5);
    return 0;
}
