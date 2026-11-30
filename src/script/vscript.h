#pragma once
// Refract VScript: Squirrel 3 VM hosting Portal 2-era map scripts (clean-room, MIT).
//
// The API surface (printl, EntFire, Entities.FindByName, CBaseEntity methods, Vector, ...) is implemented from the
// publicly documented function names and their observable behaviour; no Valve code or scripts are used. Scripts are
// loaded at runtime from the user's own files under scripts/vscripts/ through the Vfs.
//
// Lifecycle (per map): init() -> mapSpawn() -> tick(dt) every game tick -> shutdown() on unload.
// The ScriptSystem only depends on EntitySystem + Vfs; engine state (positions, HUD, console, sound) goes through
// ScriptHost callbacks so the system can be unit-tested without a Game (see src/script/vscript_game.cpp).
#include "core/math.h"
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rf {

class EntitySystem;
class Vfs;
struct Entity;

// Engine hooks. Every callback is optional; when absent (or returning false) the Entity's own fields are used.
struct ScriptHost {
    std::function<bool(Entity&, Vec3&)> getOrigin, getAngles, getVelocity;
    std::function<bool(Entity&, Vec3)> setOrigin, setAngles, setVelocity;
    std::function<bool(Entity&, Vec3& mins, Vec3& maxs)> getBounds;           // relative to the origin
    std::function<void(const std::string& text)> centerPrint;                  // ScriptPrintMessageCenterAll
    std::function<void(const std::string& cmd)> console;                       // SendToConsole (already filtered)
    std::function<void(Entity* ent, const std::string& sound, Vec3 pos)> emitSound;
    std::function<void(Entity& ent, const std::string& sound)> stopSound;
    std::function<void(Entity&)> propCreated;                                  // CreateProp: make it visible
    std::function<void(Entity&)> modelChanged;                                 // SetModel
    std::function<void(Entity&)> destroyed;                                    // Destroy(): drop the game object
    std::function<void(const std::string& name, Vec3 origin, Vec3 angles)> dispatchParticle;   // DispatchParticleEffect
    std::string mapName;
    bool multiplayer = false;
};

class ScriptSystem {
public:
    ScriptSystem();
    ~ScriptSystem();
    ScriptSystem(const ScriptSystem&) = delete;
    ScriptSystem& operator=(const ScriptSystem&) = delete;

    // Fresh VM bound to `ents` / `vfs`; registers the generic "*" inputs RunScriptFile / RunScriptCode /
    // CallScriptFunction on `ents`. Safe to call again (closes the previous VM first).
    void init(EntitySystem& ents, Vfs& vfs, ScriptHost host = {});
    void shutdown();
    bool active() const;

    // Map start: scripts/vscripts/mapspawn.nut (root table), the map script scripts/vscripts/maps/<map>.nut if present
    // (root table), then every entity with a "vscripts" key
    // (worldspawn first, logic_script Group00..15 -> EntityGroup), then Precache()/OnPostSpawn() in each scope.
    void mapSpawn();
    // Run due think functions ("thinkfunction" key / AddThinkToEnt). Call after the entity system has updated.
    void tick(float dt);

    // Compile and run `code` in the root table (self == null) or in `self`'s scope. Errors are logged, never thrown.
    bool run(const std::string& code, const std::string& chunkName = "console", Entity* self = nullptr);
    // Run scripts/vscripts/<file>[.nut] in the root table or `self`'s scope.
    bool runFile(const std::string& file, Entity* self = nullptr);
    // Call function `fn` from `self`'s scope (activator/caller exposed as variables during the call).
    bool callFunction(Entity& self, const std::string& fn, Entity* activator = nullptr, Entity* caller = nullptr);
    // Evaluate an expression in the root table and return it as a string ("" + value); "<error>" on failure.
    std::string eval(const std::string& expr);

    int errorCount() const;
    const std::string& lastError() const;
    // Every print()/printl() line also goes here (besides the log); useful for tests.
    std::function<void(const std::string&)> onPrint;

    struct Impl;
private:
    std::unique_ptr<Impl> d_;
};

// SendToConsole / "script" plumbing: main.cpp installs its console executor here.
std::function<void(const std::string&)>& scriptConsoleHook();

class Game;
// Game integration (src/script/vscript_game.cpp): (re)initialise `s` for the map Game just loaded and run mapSpawn().
void startGameScripts(Game& game, Vfs& vfs, ScriptSystem& s);

} // namespace rf
