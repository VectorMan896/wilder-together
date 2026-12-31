#pragma once
// Characters seen in cutscenes, made again outside them (#58, docs/re/playable-characters.md). The skeleton watch
// notes each person it follows in a cutscene (Note): its resource key (entity +0x68 StreamingRef: node -> entry, key
// at +0x10), kept in ds2coop-cast.txt (files.hpp); and it holds the model loaded past the cutscene by copying the
// entity's own StreamingRef into one of ours (the game's Assign, request, priority 7, as the suit does). From the F12
// menu, Load makes a held one 3 m in front of you (EntityResource -> CreateEntity). Logs `[cast]`.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ds2coop::castload {

// Passive stream hook. Never takes the cast list lock.
void ObserveStream(const unsigned char* key, void* ref_or_node, bool done);

struct Entry {
    std::string key;    // 32 hex digits: the streaming key (= the resource GUID, path "")
    std::string label;  // resource class, joints, where it was seen
    std::string state;  // "", "loading", "made", "failed: ..."
    std::string name;   // a whole, named character; empty for parts, things and unnamed ones
    std::string note;   // what the owner typed in its name box
    int index = -1;     // for RequestLoad and RequestWear
    bool ready = false;     // held this game run: Load and Wear work at once
    bool can_load = false;  // not held, but the file it is in is known
};

std::vector<Entry> List();  // in the file's order (it does not move)
void SetNote(int index, const std::string& text);  // the name box: saved in ds2coop-cast.txt
void RequestLoad(int index);
void RequestRemoveAll();
// Test: make it on you and hang it on your entity (as the game hangs your suit parts), to see whether it then moves
// with your animation. Off removes it.
void RequestWear(int index);
void RequestTakeOff();
// The character you chose to wear (RequestWear / RequestTakeOff save it in ds2coop-wear.txt): its key, empty for yourself.
std::string ChosenKey();
// The co-op menu: whether a character is worn now, and keeping how its gear sits (game::GearTuning) for the next time.
bool Wearing();
std::string Parts(void* entity);  // its DS components, short
void* WornEntity();  // the made character you wear, or null; game thread only
void RequestSaveGear();
// The worn character's mesh switches, to find its hair: how many, and the one hidden now (1.., 0 none).
int PieceCount();
int HiddenPiece();
void RequestHidePiece(int piece);
// The layers of Sam's raised rain hood on the character you wear, 1..4: the one hidden, 0 none (to find the one that stands off).
int HiddenHoodLayer();
void RequestHideHoodLayer(int layer);
std::string LastNote();

// Game thread: a person the skeleton watch follows in a cutscene (`joints` of its skeleton, `where` its position).
void Note(void* entity, std::size_t joints, const double where[3]);
// A world NPC with its own animation graph (porters, MULEs, ...), outside cutscenes: noted and kept like the cast.
void NoteNpc(void* entity, const double where[3]);

// Game thread, call again until it answers: a vehicle's resource from the game's own files, for a vehicle this game has
// not used. Null: still loading, or (*failed) it cannot be had.
void* VehicleResource(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed);
// The same for a part a partner wears (hat, glasses, clothes) that this game has not loaded: from the file of the player's
// wearable parts (kPartsFile). key: the resource's +0x10 bytes.
void* PartResource(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed);
// The same for an entity with a file of its own, under its own key.
void* EntityFile(void* local_entity, const std::array<std::uint8_t, 16>& key, bool* failed);
// The same for the first object of a class (its RTTI name, a literal) in a file of the game.
void* ObjectInFile(void* local_entity, const std::array<std::uint8_t, 16>& file, const char* cls, bool* failed);
// Game thread, each frame (your entity, or null).
void Tick(void* local_entity);
// Game thread: the character you wear, for the others (its resource's GUID). False: none, or you are in the private
// room, where you are yourself. `pieces`: which of Sam's things you let stay on it (Piece).
bool WornCharacter(std::array<std::uint8_t, 16>* key, std::uint8_t* pieces);
// Game thread, after the bodies move. Place the partner skins, then update all followers (including yours).
// It is loaded from this game's own files; one only a cutscene brings stays Sam until this game has seen it.
void DressBodies(void* local_entity);
// Game thread: the character drawn over the body in this slot, or null.
void* DressedEntity(int slot);
// Game thread: the character worn over this body (yours, `local_entity`, or a partner's copy), or null.
void* WornOver(const void* body, const void* local_entity);

}  // namespace ds2coop::castload
