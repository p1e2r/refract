#pragma once
// Refract gameplay simulation: entity I/O + physics + Portal 2 test-chamber entity behaviour (clean-room, MIT).
//
// RENDERER CONTRACT (read-only use from Game::render & friends):
//   * brushModels()  - every brush entity ("*N" model, N >= 1) with its current model->world transform. Brush model
//                      geometry in the BSP is stored in model space (relative to the entity origin), so draw model N's
//                      faces with `mat`. Skip entries with visible == false (triggers, volumes, disabled func_brush).
//                      brushModelTransform(N) is a convenience lookup (identity for unknown / world).
//   * objects()      - every model-based entity (cubes, buttons, chamber doors, prop_dynamic, ...): model path,
//                      current transform, skin, visibility, plus animation hints (`sequence`, `cycle`, `open`).
//                      `fade` < 1 while a cube is being dissolved by a fizzler (draw darker / transparent).
//   * portals()      - map-placed prop_portal entities and their state. Linkage group 0 is mirrored into
//                      Game::portals[] (that is what the player uses); other groups are only listed here.
//   * fizzlers()     - trigger_portal_cleanser volumes (world-space bounds + enabled) for drawing the field.
// Everything is updated by tick(); pointers into these vectors are invalidated by load()/unload().
#include "formats/bsp.h"
#include "game/collision.h"
#include "game/entities.h"
#include "game/physics.h"
#include "game/transform.h"
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace rf {

class Game;
class Elements;   // game/elements/elements.h (lasers, light bridges, funnels, faith plates)
struct BspExtra;

struct SimBrushModel {
    int model = 0;            // BSP model index (the N of "*N")
    int entity = 0;           // entity id
    std::string classname, targetname;
    Xf xf;                    // model space -> world
    Mat4 mat;                 // same as xf, column-major for GL
    bool visible = true;      // false: never drawn (trigger/volume/disabled)
    bool solid = true;
};

struct SimObject {
    int entity = 0;
    std::string classname, targetname;
    std::string model;        // "models/....mdl" (may not exist in the user's files - draw nothing then)
    Xf xf; Mat4 mat;          // model space -> world
    int skin = 0;
    bool visible = true;
    float fade = 1.f;         // 1 = normal, ->0 while dissolving
    bool dynamic = false;     // physics simulated (cube)
    bool carried = false;     // held by the player
    bool activated = false;   // cube resting on a button / button pressed
    std::string sequence;     // animation name requested by I/O (SetAnimation / DefaultAnim), may be empty
    float sequenceTime = 0;   // seconds since `sequence` was set
    float open = 0;           // 0..1: chamber door open amount, button press depth
    int body = 0;             // bodygroup value ("body" keyvalue / SetBodyGroup), see animation hooks
    std::vector<std::pair<int, int>> bodyGroups;   // SetBodygroup(group, value) requests, applied after `body`
    std::string defaultAnim;  // prop_dynamic DefaultAnim: played again when a one-shot SetAnimation sequence ends
    Vec3 halfExtents{0, 0, 0};// collision box half extents (dynamic/solid objects), 0 if none
};

struct SimPortal {
    int entity = 0;
    std::string targetname;
    int linkage = 0;          // LinkageGroupID
    int which = 0;            // 0 = primary/blue ("PortalTwo" 0), 1 = secondary/orange
    bool active = false;
    Vec3 o, f, l, u;          // origin + frame (f out of the surface)
};

struct SimFizzler { int entity = 0; std::string targetname; Vec3 mins, maxs; bool enabled = true; };

class Sim {
public:
    Sim();
    ~Sim();

    // Build entities + physics for a loaded map. `extra` may be null. Keeps a reference to `bsp` and `game`.
    void load(const Bsp& bsp, const BspExtra* extra, Game& game);
    void unload();
    // Advance gameplay by dt: brush movers, physics (incl. portal teleports), carry, triggers, buttons, entity I/O.
    // Game calls it once per tick after the player has moved.
    void tick(float dt);

    // ---- queries used by Game (player movement / portal gun)
    // Sweep a box against solid brush entities and solid objects (cubes, closed chamber doors).
    // ignoreEntity: entity id to skip (e.g. the carried cube for the player). Returned Trace.entity = hit entity id.
    Trace trace(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask, int ignoreEntity = -1) const;
    // True if a portal centred at pos with surface normal `normal` would overlap a func_noportal_volume /
    // func_portal_bumper (enabled).
    bool blocksPortal(Vec3 pos, Vec3 normal) const;
    // Player pressed USE with view ray (eye, dir). Drops a carried object, picks up a cube, or presses a button.
    bool use(Vec3 eye, Vec3 dir);
    void dropCarried(bool fireOutputs = true);
    int carriedEntity() const { return carried_ >= 0 ? objs_[carried_].entity : -1; }
    // Game notifies: player went through game portal `entered` (0/1 of Game::portals).
    void onPlayerTeleported(int entered);
    // Player's portal gun permissions (weapon_portalgun / map heuristics).
    bool canFire[2] = {true, true};
    bool hasPortalGun = true;
    // Map change request from trigger_changelevel / point_changelevel ("" = none). Game/launcher decides.
    std::string pendingLevelChange;
    Vec3 playerWish{0, 0, 0};   // player's horizontal wish velocity (in/s), used to push cubes

    // ---- renderer data (see contract above)
    const std::vector<SimBrushModel>& brushModels() const { return brushOut_; }
    const std::vector<SimObject>& objects() const { return objs_; }
    const std::vector<SimPortal>& portals() const { return portals_; }
    const std::vector<SimFizzler>& fizzlers() const { return fizzOut_; }
    Mat4 brushModelTransform(int model) const;

    // ---- scripting / debug
    EntitySystem ents;
    Physics* physics() { return phys_.get(); }
    const SimObject* findObject(const std::string& targetname) const;
    // Physics body handle (-1 none) / mutable object by entity id (gels + turrets: src/game/paint, src/game/turrets).
    int objectBody(int entity) const;
    SimObject* objectByEntity(int entity);
    // Brush mover state by targetname: position 0 (closed) .. 1 (open); returns false if not found.
    bool moverPosition(const std::string& targetname, float& pos) const;
    // Teleport / launch an object (by targetname) - for scripts.
    bool setObject(const std::string& targetname, const Vec3* pos, const Vec3* vel);
    Vec3 objectVelocity(const std::string& targetname) const;
    // Send an input like a map output would (target may be a name, wildcard or !player).
    void input(const std::string& target, const std::string& in, const std::string& param, float delay = 0);
    int playerEntity() const { return playerEnt_; }
    Elements& elements() { return *elements_; }   // Portal 2 test elements (owned)
    // --- scripting hooks (VScript, src/script/vscript_game.cpp): by entity id; false if no object/mover
    bool scriptSetOrigin(int entity, Vec3 pos);
    bool scriptSetAngles(int entity, Vec3 ang);
    bool scriptSetVelocity(int entity, Vec3 vel);
    bool scriptGetVelocity(int entity, Vec3& vel) const;
    bool scriptAddObject(int entity);                          // CreateProp: show a runtime prop (model from "model")
    bool scriptSetModel(int entity, const std::string& model);
    bool scriptRemove(int entity);                             // Destroy(): hide the object and drop its body

    // --- animation hooks (prop_dynamic DefaultAnim / SetAnimation / SetDefaultAnimation, bodygroups; tail of sim.cpp)
    // Sim only tracks names and timing (SimObject::sequence / sequenceTime / body); Game maps them onto the model's
    // sequences. Game installs `animInfo` so a finished one-shot sequence can fall back to the default animation.
    std::function<bool(const SimObject&, const std::string& seq, float& duration, bool& looping)> animInfo;
    bool setAnimation(int entity, const std::string& seq);          // restarts at time 0
    bool setDefaultAnimation(int entity, const std::string& seq);   // also plays it when nothing else is playing
    bool setBodyValue(int entity, int body);                        // clears per-group requests
    bool setBodygroup(int entity, int group, int value);

    // ---- co-op / networking (src/net, sim_net.cpp). Player 0 is Game's local player; player 1 is `remote` (host side).
    struct NetPlayer { bool active = false; int entity = 0; Vec3 origin, velocity; float pitch = 0, yaw = 0; bool ducked = false, onGround = false; };
    NetPlayer remote;                  // host: the co-op partner, set by the net layer before every tick
    bool netClient = false;            // client: no authoritative logic; state is applied from snapshots, tick only animates
    bool usePlayer(int player, Vec3 eye, Vec3 dir);        // use()/pickup for player 0 or 1
    void dropCarriedBy(int player, bool fireOutputs = true);
    int carriedObject(int player) const { return player == 0 ? carried_ : carried1_; }   // objs_ index or -1
    void setCarriedObject(int player, int objIndex);       // client: mirror what the host says each player holds
    struct NetObj { Xf xf; bool visible = true, carried = false, activated = false; float open = 0, fade = 1; bool openTarget = false; int carriedBy = -1; };
    size_t netObjectCount() const { return objs_.size(); }
    size_t netMoverCount() const { return movers_.size(); }
    void netGetObject(size_t i, NetObj& out) const;
    void netSetObject(size_t i, const NetObj& in);         // client: apply (physics body + render state)
    void netGetMover(size_t i, float& pos, bool& visible) const;
    void netSetMover(size_t i, float pos, bool visible);   // client: apply, then call netRefreshBrushOut()
    void netRefreshBrushOut();
    bool netObjectRelevant(size_t i) const;       // dynamic bodies, chamber doors, buttons, gun pickups: the objects snapshots carry
    void runAsRemote(const std::function<void()>& fn);   // run fn with the remote player's state swapped into Game

    struct Mover;
    struct Trig;
    struct Button;
private:
    // co-op internals (sim_net.cpp)
    struct RemoteScope;
    void netRemotePre(float dt);
    void netRemotePost(float dt);
    void netClientTick(float dt);
    int carried1_ = -1;           // object carried by the remote player
    int playerPortalBase_ = 0;    // Game::portals index of the active player's first portal (0 local, 2 remote)
    struct AnimState { bool init = false, fresh = true; std::string last; };
    std::vector<AnimState> anim_;
    AnimState& animOf(int objIndex);
    void animTick(float dt);
    void registerAnimInputs();
    void spawnAll();
    void registerInputs();
    void updateMovers(float dt);
    void updatePhysics(float dt);
    void updateCarry(float dt);
    void updateTriggers(float dt);
    void updateButtons(float dt);
    void updateObjects(float dt);
    void syncPortals();
    void pushPlayerByMovers();
    Xf entityXf(const Entity& e) const;
    bool passesFilter(const Entity& trigger, Entity* activator);
    void teleportEntity(Entity& target, Vec3 pos, const Vec3* ang, bool keepVel);
    void dissolve(int objIndex, bool silent);
    void setPortalState(int idx, bool active);
    int objIndexByEntity(int id) const;
    int moverIndexByEntity(int id) const;
    Trace traceModel(int moverIdx, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask) const;
    bool overlapsTrigger(const Trig& t, Vec3 mins, Vec3 maxs) const;

    const Bsp* bsp_ = nullptr;
    Game* game_ = nullptr;
    std::unique_ptr<Physics> phys_;
    std::vector<std::unique_ptr<Mover>> movers_;
    std::vector<std::unique_ptr<Trig>> trigs_;
    std::vector<std::unique_ptr<Button>> buttons_;
    std::vector<SimObject> objs_;
    struct ObjState { int body = -1; int staticBody = -1; float dissolveT = -1; int cubeType = -1; int baseSkin = 0;
                      int parent = 0; Xf local; bool pressing = false; float openTarget = 0; float openSpeed = 1.5f;
                      bool locked = false; int buttonIdx = -1; };
    std::vector<ObjState> ost_;
    std::vector<SimBrushModel> brushOut_;
    std::vector<SimPortal> portals_;
    std::vector<SimFizzler> fizzOut_;
    std::vector<std::vector<int>> modelBrushes_;
    std::vector<int> modelToMover_;
    int playerEnt_ = 0;
    int carried_ = -1;            // index into objs_
    int carryVia_ = -1;           // game portal index the carried object is "through" (relative to the player)
    float carryFar_ = 0;
    Xf carryRel_;                 // carried object's rotation relative to the player's yaw frame
    float time_ = 0;
    bool portalGunPickup_ = false;
    std::unique_ptr<Elements> elements_;
    friend class Elements;
};

} // namespace rf
