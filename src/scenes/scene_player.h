#pragma once
// Choreographed scene playback + scene entities (logic_choreographed_scene / scripted_scene /
// logic_scene_list_manager) - clean-room, MIT.
//
// This layer only depends on the EntitySystem and on host callbacks (sound, captions, animation), so it can be
// unit-tested without the renderer/audio. scene_entities.cpp wires it to Game/Sim/Audio.
#include "core/math.h"
#include "scenes/vcd.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace rf {

class EntitySystem;
struct Entity;

// Non-speech events that need an animation system (expression, gesture, sequence, flexanimation, lookat, moveto,
// face, generic, ...). Recorded, and passed to SceneHost::animation if set.
struct SceneAnimEvent {
    SceneEventType type;
    std::string actor;          // VCD actor name
    int actorEntity = 0;        // resolved entity id (0 = unresolved)
    std::string name, param, param2, param3;
    float start = 0, end = 0;   // scene time
    bool begin = true;          // false = event ended
};

struct SceneHost {
    // Play a speech sound. positional: play at `pos` (actor resolved), else 2D. Return 0 if it could not play.
    std::function<uint32_t(const std::string& sound, int actorEntity, bool positional, Vec3 pos)> playSound;
    std::function<void(uint32_t handle)> stopSound;
    std::function<void(uint32_t handle, Vec3 pos)> moveSound;
    std::function<float(const std::string& sound)> soundDuration;          // seconds, 0 = unknown
    std::function<void(const std::string& token, float duration)> caption; // closed caption for a speak event
    std::function<void(const SceneAnimEvent&)> animation;
    std::function<void(const std::string& msg)> log;
    // Optional live position of an entity (e.g. a physics object); falls back to Entity::origin.
    std::function<bool(int entity, Vec3& pos)> positionOf;
};

class ScenePlayer {
public:
    enum class State { Idle, Playing, Paused, WaitingResume, Finished, Canceled };
    struct Fired { SceneEventType type; std::string actor, name, param; float time; };

    ScenePlayer(Scene scene, SceneHost* host);
    ~ScenePlayer();
    ScenePlayer(const ScenePlayer&) = delete;
    ScenePlayer& operator=(const ScenePlayer&) = delete;

    // Resolves an actor name to an entity id + position (return false = unresolved -> 2D sound).
    std::function<bool(const std::string& actor, int& entity, Vec3& pos)> resolveActor;
    std::function<void(int n)> onTrigger;          // firetrigger events (OnTrigger1..16)
    std::function<void()> onFinished;              // reached the end
    std::function<void(const std::string& file)> onSubScene;

    void start();
    void pause();                  // Pause input
    void resume();                 // Resume input (also continues a resumecondition / section wait)
    void cancel();                 // stops sounds; state Canceled (no onFinished)
    void cancelAtNextInterrupt();  // cancels when the playhead is inside an interrupt event (or now if none ahead)
    void update(float dt);

    State state() const { return state_; }
    bool active() const { return state_ == State::Playing || state_ == State::Paused || state_ == State::WaitingResume; }
    float time() const { return t_; }
    float duration() const { return duration_; }
    float rate = 1.f;              // PitchShift
    const Scene& scene() const { return scene_; }
    std::vector<std::string> actorNames() const;
    const std::vector<Fired>& fired() const { return fired_; }   // debugging / tests

private:
    struct Slot { const SceneEvent* ev; std::string actor; bool fired = false, ended = false; uint32_t sound = 0; int loopsLeft = 0; int entity = 0; };
    void fire(Slot& s);
    void endEvent(Slot& s);
    void advanceTo(float t);
    void stopSounds();
    Scene scene_;
    SceneHost* host_;
    std::vector<Slot> slots_;
    std::vector<Fired> fired_;
    State state_ = State::Idle;
    float t_ = 0, duration_ = 0;
    bool cancelAtInterrupt_ = false;
};

// Owns all playing scenes of a map and implements the scene entity classes on an EntitySystem.
class SceneManager {
public:
    SceneManager();
    ~SceneManager();
    SceneManager(const SceneManager&) = delete;
    SceneManager& operator=(const SceneManager&) = delete;
    SceneHost host;
    // Loads a scene by path ("scenes/foo/bar.vcd"); nullptr if missing.
    std::function<std::shared_ptr<const Scene>(const std::string& file)> loader;
    std::function<void(const std::string& file)> dropCached;   // Reload input

    // Register Start/Pause/Resume/Cancel/... handlers for the scene classes on `ents`. Clears playing scenes.
    void attach(EntitySystem& ents);
    void detach();
    void update(float dt);

    // Start a scene not owned by an entity (script command / VScript). Actors are resolved by targetname.
    // Returns a player id (>0) or 0 if the file could not be loaded.
    int playFile(const std::string& file);
    // Start the scene of a scene entity (as the Start input does). False if no SceneFile / not loadable.
    bool startEntity(Entity& e, Entity* activator);
    ScenePlayer* player(int id);
    ScenePlayer* playerForEntity(int entityId);
    int activeCount() const;
    std::vector<SceneAnimEvent> animLog;     // recent animation events (capped at 256)

private:
    struct Running { int id = 0; int entity = 0; int activator = 0; std::unique_ptr<ScenePlayer> p; bool done = false; };
    struct Pending { int entity; int activator; };
    bool actorsBusy(const Entity& e, const Scene& s, int self) const;
    void begin(Entity& e, std::shared_ptr<const Scene> s, Entity* activator);
    bool resolve(Entity* owner, const std::string& actor, int& entity, Vec3& pos);
    EntitySystem* ents_ = nullptr;
    SceneHost wrap_;
    std::vector<Running> running_;
    std::vector<Pending> pending_;
    int nextId_ = 1;
};

} // namespace rf
