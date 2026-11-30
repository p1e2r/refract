#pragma once
// Refract Aperture floor turrets (npc_portal_turret_floor), clean-room (MIT).
// The Sim owns the turret's physics body (carry, fizzling, tipping physics); this module runs the AI:
// idle scan -> spot the player in a forward cone with line of sight -> deploy -> fire (damages the player through
// Game::damagePlayer) -> search -> retire. A turret knocked over (tipped) stops firing, fires OnTipped and shuts
// down a few seconds later (OnDeath). Carried turrets fire OnPhysGunPickup. Fizzled turrets die. The laser sight and
// bullet tracers are exported as beams for the renderer (BeamRenderer::drawRibbons).
#include "core/math.h"
#include <string>
#include <vector>

namespace rf {

class Game;

struct TurretBeam { Vec3 a, b; Vec3 color; float width = 1.f; float alpha = 1.f; int kind = 0; };   // kind 0 laser, 1 tracer

struct Turret {
    enum State { Idle, Deploy, Firing, Search, Retire, Carried, Tipped, Dead };
    int entity = 0;
    std::string name;
    bool defective = false;   // skeleton ("I'm different") turrets never fire
    State state = Idle;
    float stateT = 0;
    float fireT = 0, seenT = 0, lostT = 0;
    Vec3 aim;                 // current aim direction (world)
    Vec3 eye, laserEnd;       // laser origin / end (world)
    float range = 1024.f;
    bool ammo = true, gagged = false, firedTipped = false, firedDeath = false, wasCarried = false;
    int shots = 0, hits = 0;
    int barrel = 0;
};

struct TurretTuning {
    float coneCos = 0.7071f;    // 45 degree half-angle view cone
    float fireInterval = 0.066f;// ~15 shots/s
    float damage = 4.f;         // per bullet hit
    float spreadDeg = 2.5f;
    float deployTime = 0.45f;
    float loseTime = 1.0f;      // keep firing this long after losing sight
    float searchTime = 4.0f;
    float tipCos = 0.55f;       // up.z below this = tipped (~57 degrees)
    float shutdownTime = 3.0f;  // tipped -> dead
    float aimRate = 4.f;        // rad/s aim tracking
};

class TurretSystem {
public:
    TurretTuning tune;
    void load(Game& g);
    void unload() { turrets_.clear(); beams_.clear(); tracers_.clear(); tracerLife_.clear(); }
    void tick(float dt, Game& g);
    const std::vector<Turret>& turrets() const { return turrets_; }
    Turret* find(const std::string& name);
    const std::vector<TurretBeam>& beams() const { return beams_; }   // rebuilt every tick (laser sights + tracers)
    static const char* stateName(Turret::State s);
    // test aids: knock a turret over (angular kick on its physics body)
    bool tip(const std::string& name, Game& g);
private:
    void think(Turret& t, float dt, Game& g);
    void shoot(Turret& t, Vec3 dir, Game& g);
    void setState(Turret& t, Turret::State s, Game& g);
    void sound(Turret& t, const char* name, Game& g);
    std::vector<Turret> turrets_;
    std::vector<TurretBeam> beams_;
    std::vector<TurretBeam> tracers_;   // short-lived
    std::vector<float> tracerLife_;
    uint32_t rng_ = 12345;
    float rnd();
};

} // namespace rf
