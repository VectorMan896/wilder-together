#pragma once
// Makes the partner's body block the local player (docs, "Creating an entity", eighteenth test).
// Both players' CapsuleComponents (0x41ECB70) make a PhysicsCharacterMoverProxy (Jolt CharacterVirtual style) with an
// inner rigid body other things collide with. The local player's move cast uses query layer 31 ([proxy+0x50]) and
// the layer-pair table, and every player capsule's inner body has the layer of the player resource (+0x7C): a layer
// layer 31 does not collide with, so you never hit your own capsule, and so you walk through the body too. This moves
// the body's inner body to a layer your query does collide with, through the proxy's own setter (vfunc +0x260,
// 0x2470A30: mover lock, Jolt SetObjectLayer). The body follows its placed pose already (MsgEntityTeleported ->
// CapsuleComponent 0x307AB0 moves the proxy and its inner body).

namespace ds2coop::game {

// Game thread, every frame until it returns true (done, or given up: logged). False: not ready yet (capsule not in
// the world, or the body is under 1 m from the local player: switching then would push the local player out).
bool MakeSolid(void* body, void* local);

}  // namespace ds2coop::game
