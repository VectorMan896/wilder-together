#pragma once
// The guest's saves (docs/design-notes.md, "Guest saves"). By default (guest_saves=1) the guest's game saves as usual:
// at the first connection of a game run its save files are backed up, and saves wait for that copy. With
// guest_saves=0 the old rule: nothing is written from the first connection until the game is closed.
// Every DS2 save (manual, auto, quick, checkpoint, pre-encounter, courtesy, quit) and profile.dat go through one
// Nixxes queue: SaveGameSystem -> SaveDataSlotPC::StartWrite -> the "SaveData Thread" worker, which runs each write job
// (SaveDataSystemPC 0x2151880) and delete job (0x2152AE0) and then marks the slot done with their result (2 =
// success). Hooked there: once blocked, a write or delete of anything but profile.dat (the game's options) returns 2
// without touching the disk, so the game finishes its save as usual (its callbacks, the icon, "saved") and the files
// stay as they were before the session (docs/reverse-engineering.md, "Saves").

namespace ds2coop::saves {

// Start-up thread, before hooks::EnableAll. False (logged) if an address is missing: then a guest session cannot
// protect its saves (session.cpp refuses to start one as guest).
bool Install();
// True once Install succeeded.
bool Installed();
// Any thread: from now until the game exits, saves are not written (the guest's first connection). Logged once.
void BlockUntilExit();
// Any thread: the guest's first connection with guest_saves=1: back up the save files (a thread; saves wait for it),
// then saves are written as usual. Once per game run. Each later save is logged, with whether the partner's copy was
// in the world when it was written.
// The host's too, at its first guest (the owner, 2026-12-27): there a failed backup never stops a save.
void BackupThenSave(bool host = false);
// Game thread, every frame: whether the partner's copy exists in this world (for the save log).
void NotePartnerBody(bool present);
// Game thread, every frame: this game's player number (0 the host, 1..3 a guest, -1 no session), how many other
// players are connected and how many bodies are in this world. Three players (docs/three-player.md, "Orders and
// saves"): each guest's game guards its own saves (backup, or blocked) exactly as with one guest, so nothing changes;
// logger only: the host's saves while guests are connected are logged with the guest and body counts (a body is an
// entity in the host's world when it saves), and every guest save line says which guest.
void NoteSession(int my_player, int others, int bodies);
// Any thread: while held no save file is written or deleted, as with BlockUntilExit, but it can end: a visit in the host's world
// (visit.cpp). Its end logs whether every save file is as it was.
void Hold(bool on);
// Whether saves are being skipped now.
bool Blocked();

}  // namespace ds2coop::saves
