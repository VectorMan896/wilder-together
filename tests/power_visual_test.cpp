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
void *lastTarget{}, *lastEntries{};
bool Play(Collection* c, int i, bool idle) {
    lastEntries = *reinterpret_cast<void**>(static_cast<char*>(c->resource) + 0x18);
    if (!idle || (expected && c->resource != expected) || c->count != (expected == &resource ? 2 : 1) || i >= c->count || c->lists[i].count) return false;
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
// The jump's own effects: made on a body, ended by hand.
Blob warp{}, warpFx[3]{};
void* warpFirst[]{&warpFx[0], &warpFx[1], &warpFx[2]};
int made{}, ended{};
void* endedOne{};
void* Create(void* target, void* effect) {
    void* made_from = effect;
    const int n = static_cast<int>(static_cast<Blob*>(made_from) - warpFx);
    ++made;
    fxs[n] = {};
    Put(fxs[n], 0x48, target);
    const std::array<float, 16> own{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 1, 1};
    Put(fxs[n], 0x70, own);
    return &fxs[n];
}
void End(void* component) { ++ended, endedOne = component; }
}  // namespace
int splashSounds = 0;
namespace ds2coop::abilities::fx {
void Play(int, std::uint8_t step, const double*, bool) { splashSounds += step == under; }
}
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
bool EntityHiddenOverride(const void*) { return false; }
bool IsClass(const void* p, const char* name) {
    if (p >= fxs && p < fxs + 8) return std::strcmp(name, "EffectComponent") == 0;
    if (p >= warpFx && p < warpFx + 3) return std::strcmp(name, "EffectComponentResource") == 0;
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
namespace ds2coop::castload {
void* boardResource = nullptr;
void* VehicleResource(void*, const std::array<std::uint8_t, 16>& key, bool* failed) {
    *failed = !boardResource;
    return key[0] == 0x5F && key[15] == 0xEF ? boardResource : nullptr;
}
bool warpIn = false;
void* ObjectInFile(void*, const std::array<std::uint8_t, 16>&, const char*, bool*) { return warpIn ? &warp : nullptr; }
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
    const char name[48] = "Effect_BodyBubble", tarName[48] = "Effect_HunterDragTar";
    Put(jump, 0x20, name);
    Put(tar, 0x20, tarName);
    const double here[3]{}, there[3]{20, 0, 0};
    // Where effect `n` (counted from 1) stands: locked in the world, its own offset added.
    const auto at = [](int n, float x, float scale = 1) {
        const Blob& f = fxs[n % 8];
        return Get<unsigned char>(f, 0x194) == 1 && Get<float>(f, 0x120) == x && Get<float>(f, 0x128) == 1 && Get<float>(f, 0xF0) == scale;
    };
    // A jump: both ends show at once, each at its own place, and end by themselves.
    fx::Transition(0, &sam, jump_out, here, 100);
    VERIFY(plays == 1 && lastIndex == 0 && lastTarget == &outfit && at(1, 0, 3));  // the bubbles, larger
    samX = 20;
    fx::Transition(0, &sam, jump_in, there, 350);
    fx::TickVisuals(&sam, 351, false);
    VERIFY(plays == 2 && stops == 0 && at(1, 0, 3) && at(2, 20, 3));
    fx::TickVisuals(&sam, 2600, false);
    VERIFY(stops == 1);
    fx::TickVisuals(&sam, 2850, false);
    VERIFY(stops == 2);
    // A dive: one effect where she sinks, splashes that stay where they were as she moves on, one where she comes up.
    samX = 0;
    fx::Transition(0, &sam, dive, here, 3000);
    VERIFY(plays == 3 && lastIndex == 1 && at(3, 0));
    samX = 5;
    fx::TickVisuals(&sam, 3500, false);
    VERIFY(at(3, 0));
    fx::Transition(0, &sam, under, here, 4200);
    fx::TickVisuals(&sam, 4300, false);
    VERIFY(plays == 3);  // too soon
    fx::TickVisuals(&sam, 4500, false);
    VERIFY(plays == 4 && at(4, 5));
    samX = 8;
    fx::TickVisuals(&sam, 4800, false);
    VERIFY(plays == 5 && at(3, 0) && at(4, 5) && at(5, 8));
    VERIFY(splashSounds == 2);  // one with each splash
    fx::TickVisuals(&sam, 5000, false);
    VERIFY(stops == 3 && plays == 5);
    fx::Transition(0, &sam, up, there, 5100);  // no list here has the puddle: the splash alone
    VERIFY(plays == 5);  // once she is half out
    samX = 30;
    fx::TickVisuals(&sam, 5450, false);
    VERIFY(plays == 6 && at(6, 20));
    fx::TickVisuals(&sam, 6300, false);
    VERIFY(plays == 6 && stops == 3 && at(5, 8) && at(6, 20));  // each ends by itself, none follows her
    fx::TickVisuals(&sam, 6600, false);
    VERIFY(stops == 4);
    fx::TickVisuals(&sam, 11000, false);
    VERIFY(stops == 6);
    const int before = stops;
    // Another player's; nothing is stopped during a load, nor on a costume that is gone.
    fx::Transition(1, &remote, dive, here, 12000);
    VERIFY(plays == 7 && lastTarget == &other);
    state.loading = true;
    fx::TickVisuals(&sam, 12100, false);
    VERIFY(stops == before);
    state.loading = false;
    fx::TickVisuals(&sam, 12200, false);
    VERIFY(stops == before + 1);
    fx::Transition(0, &sam, dive, here, 13000);
    VERIFY(plays == 8);
    worn = nullptr;
    fx::TickVisuals(&sam, 13100, false);
    VERIFY(stops == before + 1);
    handles[0] = nullptr;
    fx::TickVisuals(&sam, 13200, false);
    VERIFY(stops == before + 2);
    worn = &outfit;
    // The overlay's try-out: the names of Sam's list, the asked one at your feet.
    fx::Try(2);
    fx::TickVisuals(&sam, 14000, false);
    std::string tried;
    int count = 0;
    VERIFY(fx::Tried(&tried, &count) == 2 && count == 2 && tried == "Effect_HunterDragTar" && plays == 9 && lastIndex == 1 && at(9, 30));
    fx::TickVisuals(&sam, 18000, false);
    VERIFY(stops == before + 3);
    fx::Transition(1, &remote, rain, here, 18100);
    Put(entries, 0, 1025);
    fx::Transition(1, &remote, dive, here, 18200);
    VERIFY(plays == 9);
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
    fx::TickVisuals(&sam, 19400, false);
    VERIFY(plays == 10 && lastTarget == &other && lastIndex == 0);
    fx::TickVisuals(&sam, 21500, false);
    VERIFY(stops == before + 4);
    // The coffin board's effects, from its resource alone: the part with a list of effects, played on the costume.
    Blob boardRes{}, plain{}, part{}, hide{};
    Blob *parts[]{&plain, &part}, *effects[]{&hide};
    const char under_name[48] = "effect_hide_tar";
    Put(boardRes, 0x48, 2);
    Put(boardRes, 0x50, parts);
    Put(part, 0x20, 1);
    Put(part, 0x28, effects);
    Put(hide, 0x20, under_name);
    castload::boardResource = &boardRes;
    Put(other, 0xD8, static_cast<void*>(nullptr));  // the costume has none of its own
    expected = nullptr;  // our own stand-in: only its list counts
    fx::Transition(1, &remote, under, here, 22000);
    fx::TickVisuals(&sam, 22700, false);  // standing still under the ground: one pool, which stays
    VERIFY(plays == 11 && lastTarget == &other && lastIndex == 0 && lastEntries == part.data() + 0x20);
    const int pooled = stops;
    fx::TickVisuals(&sam, 30000, false);
    VERIFY(plays == 11 && stops == pooled);
    // The jump's own effects once their file is in: the first stays where she left, the landing's and the trail are hers, and only
    // the trail is ended.
    bindings.effect_create = reinterpret_cast<void*>(Create);
    bindings.effect_end = reinterpret_cast<void*>(End);
    for (int i = 0; i < 3; ++i) Put(warp, 0x28 + 0x10 * i, 1), Put(warp, 0x30 + 0x10 * i, &warpFirst[i]);
    fx::TickVisuals(&sam, 31000, true);
    VERIFY(!fx::WarpReady());
    castload::warpIn = true;
    fx::TickVisuals(&sam, 31100, true);
    VERIFY(fx::WarpReady());
    fx::Transition(0, &sam, jump_out, here, 32000);
    VERIFY(made == 1 && at(0, 0) && Get<void*>(fxs[0], 0x48) == &outfit);
    fx::Transition(0, &sam, jump_in, there, 32250);
    VERIFY(made == 3 && plays == 11 && Get<unsigned char>(fxs[1], 0x194) == 0);
    fx::TickVisuals(&sam, 32600, true);
    VERIFY(ended == 0);
    fx::TickVisuals(&sam, 32650, true);
    fx::TickVisuals(&sam, 32700, true);
    VERIFY(ended == 1 && endedOne == &fxs[2]);
    // The game lets the file go: the old effects again.
    castload::warpIn = false;
    fx::TickVisuals(&sam, 33000, true);
    VERIFY(!fx::WarpReady());
    return 0;
}
