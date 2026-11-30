#pragma once
// Rigid-body physics for Refract on top of Jolt Physics (MIT). Clean-room integration code.
// All positions/velocities in this API are Source units (inches, in/s); conversion to Jolt's metres is internal.
#include "formats/bsp.h"
#include "game/transform.h"
#include <functional>
#include <memory>
#include <vector>

namespace rf {

// One end of a linked portal pair, as physics sees it (origin + orthonormal frame, f = out of the surface).
struct PhysPortal { Vec3 o, f, l, u; };
struct PhysPortalPair { PhysPortal a, b; };   // a <-> b (both directions)

struct PhysRayHit {
    bool hit = false;
    float fraction = 1;
    Vec3 pos, normal;
    int body = -1;          // Physics body handle (-1 none)
    int brush = -1;         // world brush index if a world brush was hit
};

class Physics {
public:
    Physics();
    ~Physics();
    Physics(const Physics&) = delete;
    Physics& operator=(const Physics&) = delete;

    // Static world collider: one convex hull per world (model 0) brush with SOLID|WINDOW|GRATE|MOVEABLE contents.
    // Playerclip-only brushes are skipped. Call once per map before adding other bodies.
    void buildWorld(const Bsp& bsp);
    // Kinematic body made of a brush model's brushes (model-space hulls), placed at `xf`. Returns handle or -1.
    int addBrushModel(const Bsp& bsp, int model, const Xf& xf);
    // Dynamic box (half extents in inches) / sphere. mass in kg. Returns handle.
    int addBox(const Xf& xf, Vec3 halfExtents, float massKg, float friction = 0.8f, float restitution = 0.05f);
    int addSphere(const Xf& xf, float radius, float massKg);
    // Static (immovable) box, e.g. closed chamber-door panel.
    int addStaticBox(const Xf& xf, Vec3 halfExtents);
    void removeBody(int h);
    void setEnabled(int h, bool on);     // removes from / re-adds to the simulation without destroying it
    bool enabled(int h) const;

    // Kinematic target for the next step (brush entities). teleport=true snaps instead of sweeping.
    void moveKinematic(int h, const Xf& xf, float dt, bool teleport = false);
    Xf transform(int h) const;           // body frame (shape origin) in world space
    Vec3 center(int h) const;            // centre of mass
    Vec3 velocity(int h) const;
    Vec3 angularVelocity(int h) const;   // rad/s
    void setVelocity(int h, Vec3 v, Vec3 angular);
    void setTransform(int h, const Xf& xf);
    void setGravityFactor(int h, float g);
    void setSurface(int h, float friction, float restitution);   // per-body override (gel-painted objects)
    void wake(int h);
    void bounds(int h, Vec3& mins, Vec3& maxs) const;   // world AABB
    bool isDynamic(int h) const;
    bool sleeping(int h) const;

    // Linked portal pairs for this step (holes in the world + teleporting). Changes wake dynamic bodies.
    void setPortals(const std::vector<PhysPortalPair>& pairs);
    // Advance the simulation. Dynamic bodies crossing a linked portal are teleported afterwards.
    void step(float dt);

    PhysRayHit raycast(Vec3 start, Vec3 end, int ignoreBody = -1) const;

    // Called after a dynamic body was teleported: (handle, pair index, true if it entered pair.a).
    std::function<void(int, int, bool)> onTeleport;
    float gravity = 600.f;          // in/s^2 (Portal 2 sv_gravity)
    int bodyCount() const;

    // portal frame math shared with Game::checkTeleport
    static Vec3 portalPoint(const PhysPortal& a, const PhysPortal& b, Vec3 p);
    static Vec3 portalDir(const PhysPortal& a, const PhysPortal& b, Vec3 d);

    struct Impl;
private:
    std::unique_ptr<Impl> im_;
};

} // namespace rf
