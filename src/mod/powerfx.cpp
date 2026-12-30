#include "mod/powerfx.hpp"

#include <windows.h>
#include <array>

#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/nametag.hpp"

namespace ds2coop::abilities::fx {
namespace {

// The executable exports its own SoundEngine. Use only the verified signatures.
// No external audio files, bank loads or changes to the game's listeners.
using Id = std::uint64_t;
using Result = int;
constexpr Result kSuccess = 1;
struct Engine {
    bool (*ready)(){};
    Result (*create)(Id, const char*){};
    Result (*place)(Id, const EmitterTransform&, int){};
    Result (*volume)(Id, Id, float){};
    unsigned (*post)(const char*, Id, unsigned, void (*)(int, void*), void*, unsigned, void*, unsigned){};
    void (*stop)(unsigned, int, int){};
    Result (*release)(Id){};

    Engine() {
        const auto exe = GetModuleHandleW(nullptr);
        const auto bind = [exe]<class T>(T& fn, const char* name) {
            fn = reinterpret_cast<T>(GetProcAddress(exe, name));
        };
        bind(ready, "?IsInitialized@SoundEngine@AK@@YA_NXZ");
        bind(create, "?RegisterGameObj@SoundEngine@AK@@YA?AW4AKRESULT@@_KPEBD@Z");
        bind(place, "?SetPosition@SoundEngine@AK@@YA?AW4AKRESULT@@_KAEBVAkWorldTransform@@W4AkSetPositionFlags@@@Z");
        bind(volume, "?SetGameObjectOutputBusVolume@SoundEngine@AK@@YA?AW4AKRESULT@@_K0M@Z");
        bind(post, "?PostEvent@SoundEngine@AK@@YAIPEBD_KIP6AXW4AkCallbackType@@PEAUAkCallbackInfo@@@ZPEAXIPEAUAkExternalSourceInfo@@I@Z");
        bind(stop, "?StopPlayingID@SoundEngine@AK@@YAXIHW4AkCurveInterpolation@@@Z");
        bind(release, "?UnregisterGameObj@SoundEngine@AK@@YA?AW4AKRESULT@@_K@Z");
        if (!ready || !create || !place || !volume || !post || !stop || !release) {
            ready = nullptr;
            LOG("[power-fx] missing SoundEngine exports, power audio disabled");
        }
    }
};

// Separate fixed emitters preserve both ends of a jump even when the player
// moves or the receiver has not spawned the partner's body yet.
struct Emitter {
    Time until{};
    unsigned playing{};
    Id Key() const { return reinterpret_cast<Id>(this); }
};
std::array<Emitter, 16> emitters;
const Engine* engine{};

void Sound(int source, std::uint8_t step, const double pos[3], float gain, Time now, bool quiet,const char* hazard=nullptr) {
    static Engine api;
    if (!api.ready || !api.ready()) return;
    engine = &api;
    for (auto& e : emitters) {
        if (e.until) continue;
        const Id id = e.Key();
        const auto registered = api.create(id, "Wilder Together power");
        if (registered != kSuccess) {
            LOG("[power-fx] register failed (%d)", registered);
            return;
        }
        const auto placed = api.place(id, EmitterTransform(pos), 3);
        const auto volume = api.volume(id, 0, gain);  // DS2's default listener
        const Cue cue = hazard ? Cue{hazard,nullptr} : SoundFor(step);
        if (placed == kSuccess && volume == kSuccess) {
            for (const char* name : {cue.name, cue.alternate, cue.last}) {
                if (!name) continue;
                e.playing = api.post(name, id, 0, nullptr, nullptr, 0, nullptr, 0);
                if (e.playing) {
                    e.until = now + (step == under ? 1500 : 4000);  // many splashes: their emitters are soon free again
                    if (!quiet) LOG("[power-fx] %s step %u posted %s at %.1f %.1f %.1f, gain %.2f, playing %u",
                        source < 0 ? "local" : "peer", unsigned(step), name, pos[0], pos[1], pos[2], gain, e.playing);
                    return;
                }
            }
        }
        api.release(id);
        LOG("[power-fx] step %u no playing ID (position %d, volume %d)", unsigned(step), placed, volume);
        return;
    }
}

}  // namespace

void Play(int source, std::uint8_t step, const double pos[3], bool quiet) {
    if (!SoundFor(step).name || ((step == jump_out || step == jump_in) && WarpReady())) return;
    const auto state = game::ReadGameState();
    if (!state.known || state.loading || state.cutscene || game::PrivateRoom(state)) return;
    const Point at{pos[0], pos[1], pos[2]};
    game::WorldTransform listener{};
    float fov{};
    if (!at.Valid()) return;
    if (!nametag::Camera(&listener, &fov)) {
        void* me = game::LocalPlayerEntity();
        if (!me || !game::GetWorldTransform(me, &listener)) return;
    }
    const auto distance = at.Distance({listener.pos[0], listener.pos[1], listener.pos[2]});
    const auto gain = Gain(distance);
    if (!gain) return;
    const Time now = GetTickCount64();
    Sound(source, step, pos, gain, now, quiet);
}

void HazardSound(const char* event,const double* pos,double distance,Time now) {
    if (const auto gain=Gain(distance); event && gain>0) Sound(0,0,pos,gain,now,false,event);
}

void Tick(Time now) {
    if (!engine) return;
    const auto state = game::ReadGameState();
    const bool clear = !state.known || state.loading || state.cutscene || game::PrivateRoom(state);
    const auto& api = *engine;
    const bool live = api.ready();
    engine = nullptr;
    for (auto& e : emitters) {
        if (!e.until) continue;
        if (live && !clear && now < e.until) {
            engine = &api;
            continue;
        }
        if (live) {
            api.stop(e.playing, 60, 4);
            api.release(e.Key());
        }
        e = {};
    }
}
}  // namespace ds2coop::abilities::fx
