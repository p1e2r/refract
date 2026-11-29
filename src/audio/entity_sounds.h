#pragma once
// Entity sounds (clean-room): ambient_generic, env_soundscape(_triggerable) + trigger_soundscape, and default sounds
// for test-chamber entities / portals / player, driven by polling the Sim each tick.
namespace rf {

class Sim; class Audio; class Game;

// Call from Game::loadMap after sim_.load(): registers ambient_generic inputs and resets per-map sound state.
void registerEntitySounds(Sim& sim, Audio& audio, Game& game);
// Call once per Game::tick after sim_.tick().
void updateEntitySounds(Game& game, float dt);
// Game hooks: portal gun shot (placed = a portal was created) and +use that hit nothing usable.
void entitySoundsPortalShot(Game& game, int which, bool placed);
void entitySoundsUseDenied(Game& game);
// Forget per-map state (Game::unload).
void clearEntitySounds(Game& game);

} // namespace rf
