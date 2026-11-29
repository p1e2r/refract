// Refract physics: Jolt integration, BSP brush colliders, portal holes + teleporting. Clean-room (MIT).
#include "game/physics.h"
#include "core/log.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Collision/GroupFilter.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <thread>

namespace rf {

namespace {
constexpr float kS = 0.0254f;            // inches -> metres
constexpr float kInv = 1.f / kS;
constexpr float kPortalHW = 32.f, kPortalHH = 56.f;

namespace Layers { constexpr JPH::ObjectLayer STATIC = 0, MOVING = 1, COUNT = 2; }
namespace BPLayers { constexpr JPH::BroadPhaseLayer STATIC(0), MOVING(1); constexpr unsigned COUNT = 2; }

class BPLayerIface final : public JPH::BroadPhaseLayerInterface {
public:
    unsigned GetNumBroadPhaseLayers() const override { return BPLayers::COUNT; }
    JPH::BroadPhaseLayer GetBroadPhaseLayer(JPH::ObjectLayer l) const override { return l == Layers::STATIC ? BPLayers::STATIC : BPLayers::MOVING; }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    const char* GetBroadPhaseLayerName(JPH::BroadPhaseLayer l) const override { return l == BPLayers::STATIC ? "static" : "moving"; }
#endif
};
class ObjVsBP final : public JPH::ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::BroadPhaseLayer b) const override { return a == Layers::MOVING || b == BPLayers::MOVING; }
};
class ObjPair final : public JPH::ObjectLayerPairFilter {
public:
    bool ShouldCollide(JPH::ObjectLayer a, JPH::ObjectLayer b) const override { return a == Layers::MOVING || b == Layers::MOVING; }
};

inline JPH::Vec3 J(Vec3 v) { return JPH::Vec3(v.x * kS, v.y * kS, v.z * kS); }
inline JPH::Vec3 Jdir(Vec3 v) { return JPH::Vec3(v.x, v.y, v.z); }
inline Vec3 R(JPH::Vec3 v) { return {v.GetX() * kInv, v.GetY() * kInv, v.GetZ() * kInv}; }
inline Vec3 Rdir(JPH::Vec3 v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::Quat toQuat(const Xf& x) {
    JPH::Mat44 m(JPH::Vec4(x.ax[0].x, x.ax[0].y, x.ax[0].z, 0), JPH::Vec4(x.ax[1].x, x.ax[1].y, x.ax[1].z, 0),
                 JPH::Vec4(x.ax[2].x, x.ax[2].y, x.ax[2].z, 0), JPH::Vec4(0, 0, 0, 1));
    return m.GetQuaternion().Normalized();
}
Xf fromJ(JPH::RVec3 p, JPH::Quat q) {
    JPH::Mat44 m = JPH::Mat44::sRotation(q);
    Xf x; x.o = R(JPH::Vec3(p));
    for (int c = 0; c < 3; c++) { JPH::Vec3 a = m.GetColumn3(c); x.ax[c] = {a.GetX(), a.GetY(), a.GetZ()}; }
    return x;
}

void joltTrace(const char* fmt, ...) {
    char buf[512]; va_list ap; va_start(ap, fmt); std::vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    RF_LOG("jolt: %s", buf);
}
#ifdef JPH_ENABLE_ASSERTS
bool joltAssert(const char* expr, const char* msg, const char* file, unsigned line) {
    RF_LOG("jolt assert %s:%u: %s %s", file, line, expr, msg ? msg : "");
    return false;   // don't break
}
#endif

void joltGlobalInit() {
    static std::once_flag once;
    std::call_once(once, [] {
        JPH::RegisterDefaultAllocator();
        JPH::Trace = joltTrace;
        JPH_IF_ENABLE_ASSERTS(JPH::AssertFailed = joltAssert;)
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
    });
}

// Convex hull points of a brush from its planes (outward normals, inside: n.x <= d).
std::vector<Vec3> brushPoints(const Bsp& b, int bi) {
    const BspBrush& br = b.brushes[bi];
    std::vector<const BspPlane*> pl;
    for (int s = 0; s < br.numSides; s++) {
        int si = br.firstSide + s;
        if (si < 0 || si >= (int)b.brushSides.size()) continue;
        int p = b.brushSides[si].plane;
        if (p < 0 || p >= (int)b.planes.size()) continue;
        pl.push_back(&b.planes[p]);
    }
    std::vector<Vec3> pts;
    int n = (int)pl.size();
    for (int i = 0; i < n; i++) for (int j = i + 1; j < n; j++) for (int k = j + 1; k < n; k++) {
        Vec3 a = pl[i]->n, bb = pl[j]->n, c = pl[k]->n;
        Vec3 bc = cross(bb, c);
        float det = dot(a, bc);
        if (std::fabs(det) < 1e-6f) continue;
        Vec3 x = (bc * pl[i]->d + cross(c, a) * pl[j]->d + cross(a, bb) * pl[k]->d) / det;
        bool in = true;
        for (int m = 0; m < n && in; m++) if (dot(pl[m]->n, x) - pl[m]->d > 0.02f) in = false;
        if (!in || std::fabs(x.x) > 40000 || std::fabs(x.y) > 40000 || std::fabs(x.z) > 40000) continue;
        bool dup = false;
        for (auto& q : pts) if (length(q - x) < 0.05f) { dup = true; break; }
        if (!dup) pts.push_back(x);
    }
    return pts;
}

JPH::RefConst<JPH::Shape> hullShape(const std::vector<Vec3>& pts, Vec3 ofs = {}) {
    if (pts.size() < 4) return nullptr;
    JPH::Array<JPH::Vec3> jp;
    for (auto& p : pts) jp.push_back(J(p - ofs));
    JPH::ConvexHullShapeSettings s(jp, 0.004f);
    auto r = s.Create();
    if (r.HasError()) return nullptr;
    return r.Get();
}
} // namespace

struct Physics::Impl {
    struct Rec {
        JPH::BodyID id;
        int kind = 0;          // 0 world brush, 1 kinematic brush model, 2 dynamic, 3 static box
        int brush = -1;
        bool alive = true, added = true;
        Vec3 bmin, bmax;       // world brush bounds
        std::vector<std::pair<Vec3, float>> planes;   // world brush planes (hole detection)
        Vec3 prevC, c;         // dynamic: centre before/after the step
        uint32_t holeMask = 0; // world brush: portal ends whose hole it is
        uint32_t tubeMask = 0; // dynamic: portal ends whose tube it is in
    };
    class Filter final : public JPH::GroupFilter {
    public:
        Impl* im = nullptr;
        bool CanCollide(const JPH::CollisionGroup& g1, const JPH::CollisionGroup& g2) const override {
            uint32_t a = g1.GetGroupID(), b = g2.GetGroupID();
            if (a >= im->recs.size() || b >= im->recs.size()) return true;
            const Rec& ra = im->recs[a]; const Rec& rb = im->recs[b];
            if (ra.kind == 0 && rb.kind == 2) return !(ra.holeMask & rb.tubeMask);
            if (rb.kind == 0 && ra.kind == 2) return !(rb.holeMask & ra.tubeMask);
            return true;
        }
    };

    BPLayerIface bpl; ObjVsBP ovb; ObjPair op;
    std::unique_ptr<JPH::TempAllocatorImpl> temp;
    std::unique_ptr<JPH::JobSystemThreadPool> jobs;
    std::unique_ptr<JPH::PhysicsSystem> sys;
    JPH::Ref<Filter> filter;
    std::vector<Rec> recs;
    std::vector<PhysPortalPair> pairs;
    std::vector<PhysPortal> ends;   // flattened pairs: 2*i = a, 2*i+1 = b
    float gravity = 600.f;

    JPH::BodyInterface& bi() { return sys->GetBodyInterface(); }
    const JPH::BodyInterface& bi() const { return sys->GetBodyInterface(); }

    int addRec(const JPH::BodyCreationSettings& s0, int kind, JPH::EActivation act) {
        JPH::BodyCreationSettings s = s0;
        int h = (int)recs.size();
        s.mCollisionGroup = JPH::CollisionGroup(filter, (JPH::CollisionGroup::GroupID)h, 0);
        s.mUserData = (JPH::uint64)h;
        JPH::Body* b = bi().CreateBody(s);
        if (!b) { RF_LOG("physics: out of bodies"); return -1; }
        bi().AddBody(b->GetID(), act);
        Rec r; r.id = b->GetID(); r.kind = kind;
        recs.push_back(std::move(r));
        return h;
    }
    bool valid(int h) const { return h >= 0 && h < (int)recs.size() && recs[h].alive; }

    void computeHoles() {
        for (auto& r : recs) r.holeMask = 0;
        for (size_t e = 0; e < ends.size() && e < 32; e++) {
            const PhysPortal& p = ends[e];
            Vec3 c0 = p.o + p.l * (kPortalHW + 8) + p.u * (kPortalHH + 8), c1 = p.o - p.l * (kPortalHW + 8) - p.u * (kPortalHH + 8);
            Vec3 c2 = p.o + p.l * (kPortalHW + 8) - p.u * (kPortalHH + 8), c3 = p.o - p.l * (kPortalHW + 8) + p.u * (kPortalHH + 8);
            Vec3 rmin = vmin(vmin(c0, c1), vmin(c2, c3)) - Vec3{2, 2, 2}, rmax = vmax(vmax(c0, c1), vmax(c2, c3)) + Vec3{2, 2, 2};
            Vec3 probe = p.o - p.f * 8.f;
            for (auto& r : recs) {
                if (!r.alive || r.kind != 0) continue;
                if (r.bmin.x > rmax.x + 16 || r.bmax.x < rmin.x - 16 || r.bmin.y > rmax.y + 16 || r.bmax.y < rmin.y - 16 ||
                    r.bmin.z > rmax.z + 16 || r.bmax.z < rmin.z - 16) continue;
                bool hole = false;
                bool overlap = !(r.bmin.x > rmax.x || r.bmax.x < rmin.x || r.bmin.y > rmax.y || r.bmax.y < rmin.y ||
                                 r.bmin.z > rmax.z || r.bmax.z < rmin.z);
                if (overlap)
                    for (auto& [n, d] : r.planes)
                        if (dot(n, p.f) > 0.99f && std::fabs(d - dot(p.f, p.o)) < 2.f) { hole = true; break; }
                if (!hole && probe.x >= r.bmin.x - 1 && probe.x <= r.bmax.x + 1 && probe.y >= r.bmin.y - 1 &&
                    probe.y <= r.bmax.y + 1 && probe.z >= r.bmin.z - 1 && probe.z <= r.bmax.z + 1) hole = true;
                if (hole) r.holeMask |= 1u << e;
            }
        }
    }
    uint32_t tubeMaskAt(Vec3 c) const {
        uint32_t m = 0;
        for (size_t e = 0; e < ends.size() && e < 32; e++) {
            const PhysPortal& p = ends[e];
            Vec3 d = c - p.o;
            float depth = dot(d, p.f);
            if (depth < -80.f || depth > 64.f) continue;
            float y = dot(d, p.l) / kPortalHW, z = dot(d, p.u) / kPortalHH;
            if (y * y + z * z <= 1.f) m |= 1u << e;
        }
        return m;
    }
};

Physics::Physics() : im_(std::make_unique<Impl>()) {
    joltGlobalInit();
    im_->temp = std::make_unique<JPH::TempAllocatorImpl>(32 * 1024 * 1024);
    int threads = std::clamp((int)std::thread::hardware_concurrency() - 1, 1, 3);
    im_->jobs = std::make_unique<JPH::JobSystemThreadPool>(JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers, threads);
    im_->filter = new Impl::Filter();
    im_->filter->im = im_.get();
    im_->sys = std::make_unique<JPH::PhysicsSystem>();
}

Physics::~Physics() {
    if (im_ && im_->sys) {
        auto& bi = im_->bi();
        for (auto& r : im_->recs) {
            if (!r.alive) continue;
            if (r.added) bi.RemoveBody(r.id);
            bi.DestroyBody(r.id);
        }
    }
}

void Physics::buildWorld(const Bsp& bsp) {
    auto& im = *im_;
    unsigned maxBodies = (unsigned)std::min<size_t>(65536, bsp.brushes.size() + 8192);
    im.sys->Init(maxBodies, 0, 65536, 20480, im.bpl, im.ovb, im.op);
    JPH::PhysicsSettings ps;
    ps.mUseBodyPairContactCache = false;     // portal holes change collision pairs every step
    im.sys->SetPhysicsSettings(ps);
    im.sys->SetGravity(JPH::Vec3(0, 0, -gravity * kS));
    im.gravity = gravity;
    int made = 0, skipped = 0;
    const uint32_t solid = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    for (int i = 0; i < (int)bsp.brushes.size(); i++) {
        if (!(bsp.brushes[i].contents & solid)) continue;
        int model = i < (int)bsp.brushModel.size() ? bsp.brushModel[i] : 0;
        if (model != 0) continue;
        auto pts = brushPoints(bsp, i);
        if (pts.size() < 4) { skipped++; continue; }
        Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
        for (auto& p : pts) { mn = vmin(mn, p); mx = vmax(mx, p); }
        Vec3 c = (mn + mx) * 0.5f;
        auto shape = hullShape(pts, c);
        if (!shape) { skipped++; continue; }
        JPH::BodyCreationSettings s(shape, JPH::RVec3(J(c)), JPH::Quat::sIdentity(), JPH::EMotionType::Static, Layers::STATIC);
        s.mFriction = 0.8f;
        int h = im.addRec(s, 0, JPH::EActivation::DontActivate);
        if (h < 0) break;
        auto& r = im.recs[h];
        r.brush = i; r.bmin = mn; r.bmax = mx;
        const BspBrush& br = bsp.brushes[i];
        for (int k = 0; k < br.numSides; k++) {
            int si = br.firstSide + k; if (si < 0 || si >= (int)bsp.brushSides.size()) continue;
            const BspPlane& pl = bsp.planes[bsp.brushSides[si].plane];
            r.planes.push_back({pl.n, pl.d});
        }
        made++;
    }
    im.sys->OptimizeBroadPhase();
    RF_LOG("physics: %d world brush colliders (%d degenerate skipped)", made, skipped);
}

int Physics::addBrushModel(const Bsp& bsp, int model, const Xf& xf) {
    auto& im = *im_;
    const uint32_t solid = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_GRATE | CONTENTS_MOVEABLE;
    JPH::StaticCompoundShapeSettings comp;
    JPH::RefConst<JPH::Shape> single;
    int n = 0;
    for (int i = 0; i < (int)bsp.brushes.size(); i++) {
        if (i >= (int)bsp.brushModel.size() || bsp.brushModel[i] != model) continue;
        if (!(bsp.brushes[i].contents & solid)) continue;
        auto shape = hullShape(brushPoints(bsp, i));
        if (!shape) continue;
        comp.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), shape);
        single = shape; n++;
    }
    if (n == 0) return -1;
    JPH::RefConst<JPH::Shape> shape = single;
    if (n > 1) {
        auto r = comp.Create();
        if (r.HasError()) { RF_LOG("physics: brush model %d compound failed: %s", model, r.GetError().c_str()); return -1; }
        shape = r.Get();
    }
    JPH::BodyCreationSettings s(shape, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EMotionType::Kinematic, Layers::MOVING);
    s.mFriction = 0.8f;
    return im.addRec(s, 1, JPH::EActivation::Activate);
}

int Physics::addBox(const Xf& xf, Vec3 he, float mass, float friction, float restitution) {
    auto& im = *im_;
    float r = std::min(0.02f, std::min(he.x, std::min(he.y, he.z)) * kS * 0.5f);
    JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(J(he), r);
    JPH::BodyCreationSettings s(shape, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EMotionType::Dynamic, Layers::MOVING);
    s.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    s.mMassPropertiesOverride.mMass = mass;
    s.mFriction = friction; s.mRestitution = restitution;
    s.mLinearDamping = 0.05f; s.mAngularDamping = 0.3f;
    s.mMotionQuality = JPH::EMotionQuality::LinearCast;
    s.mMaxLinearVelocity = 3500.f * kS * 1.5f;
    int h = im.addRec(s, 2, JPH::EActivation::Activate);
    if (h >= 0) im.recs[h].prevC = im.recs[h].c = center(h);
    return h;
}

int Physics::addSphere(const Xf& xf, float radius, float mass) {
    auto& im = *im_;
    JPH::RefConst<JPH::Shape> shape = new JPH::SphereShape(radius * kS);
    JPH::BodyCreationSettings s(shape, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EMotionType::Dynamic, Layers::MOVING);
    s.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    s.mMassPropertiesOverride.mMass = mass;
    s.mFriction = 0.6f; s.mRestitution = 0.1f;
    s.mLinearDamping = 0.05f; s.mAngularDamping = 0.2f;
    s.mMotionQuality = JPH::EMotionQuality::LinearCast;
    s.mMaxLinearVelocity = 3500.f * kS * 1.5f;
    int h = im.addRec(s, 2, JPH::EActivation::Activate);
    if (h >= 0) im.recs[h].prevC = im.recs[h].c = center(h);
    return h;
}

int Physics::addStaticBox(const Xf& xf, Vec3 he) {
    auto& im = *im_;
    JPH::RefConst<JPH::Shape> shape = new JPH::BoxShape(J(he), std::min(0.01f, std::min(he.x, std::min(he.y, he.z)) * kS * 0.5f));
    JPH::BodyCreationSettings s(shape, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EMotionType::Kinematic, Layers::MOVING);
    return im.addRec(s, 3, JPH::EActivation::Activate);
}

void Physics::removeBody(int h) {
    auto& im = *im_;
    if (!im.valid(h)) return;
    auto& r = im.recs[h];
    if (r.added) im.bi().RemoveBody(r.id);
    im.bi().DestroyBody(r.id);
    r.alive = false; r.added = false;
}

void Physics::setEnabled(int h, bool on) {
    auto& im = *im_;
    if (!im.valid(h)) return;
    auto& r = im.recs[h];
    if (on == r.added) return;
    if (on) im.bi().AddBody(r.id, JPH::EActivation::Activate); else im.bi().RemoveBody(r.id);
    r.added = on;
}
bool Physics::enabled(int h) const { return im_->valid(h) && im_->recs[h].added; }
bool Physics::isDynamic(int h) const { return im_->valid(h) && im_->recs[h].kind == 2; }
int Physics::bodyCount() const { return (int)im_->recs.size(); }

void Physics::moveKinematic(int h, const Xf& xf, float dt, bool teleport) {
    auto& im = *im_;
    if (!im.valid(h)) return;
    if (teleport || dt <= 0) im.bi().SetPositionAndRotation(im.recs[h].id, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EActivation::Activate);
    else im.bi().MoveKinematic(im.recs[h].id, JPH::RVec3(J(xf.o)), toQuat(xf), dt);
}

Xf Physics::transform(int h) const {
    if (!im_->valid(h)) return {};
    JPH::RVec3 p; JPH::Quat q;
    im_->bi().GetPositionAndRotation(im_->recs[h].id, p, q);
    return fromJ(p, q);
}
Vec3 Physics::center(int h) const {
    if (!im_->valid(h)) return {};
    return R(JPH::Vec3(im_->bi().GetCenterOfMassPosition(im_->recs[h].id)));
}
Vec3 Physics::velocity(int h) const { return im_->valid(h) ? R(im_->bi().GetLinearVelocity(im_->recs[h].id)) : Vec3{}; }
Vec3 Physics::angularVelocity(int h) const { return im_->valid(h) ? Rdir(im_->bi().GetAngularVelocity(im_->recs[h].id)) : Vec3{}; }
void Physics::setVelocity(int h, Vec3 v, Vec3 w) {
    if (!im_->valid(h)) return;
    im_->bi().SetLinearAndAngularVelocity(im_->recs[h].id, J(v), Jdir(w));
}
void Physics::setTransform(int h, const Xf& xf) {
    auto& im = *im_;
    if (!im.valid(h)) return;
    im.bi().SetPositionAndRotation(im.recs[h].id, JPH::RVec3(J(xf.o)), toQuat(xf), JPH::EActivation::Activate);
    if (im.recs[h].kind == 2) im.recs[h].prevC = im.recs[h].c = center(h);
}
void Physics::setGravityFactor(int h, float g) { if (im_->valid(h)) im_->bi().SetGravityFactor(im_->recs[h].id, g); }
void Physics::setSurface(int h, float f, float r) { if (im_->valid(h)) { im_->bi().SetFriction(im_->recs[h].id, f); im_->bi().SetRestitution(im_->recs[h].id, r); } }
void Physics::wake(int h) { if (im_->valid(h) && im_->recs[h].added) im_->bi().ActivateBody(im_->recs[h].id); }
bool Physics::sleeping(int h) const { return im_->valid(h) && !im_->bi().IsActive(im_->recs[h].id); }
void Physics::bounds(int h, Vec3& mn, Vec3& mx) const {
    mn = mx = {};
    if (!im_->valid(h)) return;
    JPH::BodyLockRead lock(im_->sys->GetBodyLockInterface(), im_->recs[h].id);
    if (!lock.Succeeded()) return;
    JPH::AABox b = lock.GetBody().GetWorldSpaceBounds();
    mn = R(JPH::Vec3(b.mMin)); mx = R(JPH::Vec3(b.mMax));
}

Vec3 Physics::portalPoint(const PhysPortal& a, const PhysPortal& b, Vec3 p) {
    Vec3 d = p - a.o;
    float x = dot(d, a.f), y = dot(d, a.l), z = dot(d, a.u);
    return b.o + b.f * (-x) + b.l * (-y) + b.u * z;
}
Vec3 Physics::portalDir(const PhysPortal& a, const PhysPortal& b, Vec3 d) {
    float x = dot(d, a.f), y = dot(d, a.l), z = dot(d, a.u);
    return b.f * (-x) + b.l * (-y) + b.u * z;
}

void Physics::setPortals(const std::vector<PhysPortalPair>& pairs) {
    auto& im = *im_;
    bool same = pairs.size() == im.pairs.size();
    for (size_t i = 0; same && i < pairs.size(); i++) {
        const PhysPortal* x[2] = {&pairs[i].a, &pairs[i].b}; const PhysPortal* y[2] = {&im.pairs[i].a, &im.pairs[i].b};
        for (int k = 0; k < 2; k++)
            if (length(x[k]->o - y[k]->o) > 0.01f || dot(x[k]->f, y[k]->f) < 0.9999f || dot(x[k]->u, y[k]->u) < 0.9999f) same = false;
    }
    if (same) return;
    im.pairs = pairs;
    im.ends.clear();
    for (auto& p : pairs) { im.ends.push_back(p.a); im.ends.push_back(p.b); }
    im.computeHoles();
    for (size_t h = 0; h < im.recs.size(); h++) if (im.recs[h].alive && im.recs[h].kind == 2) wake((int)h);
}

void Physics::step(float dt) {
    auto& im = *im_;
    if (gravity != im.gravity) { im.gravity = gravity; im.sys->SetGravity(JPH::Vec3(0, 0, -gravity * kS)); }
    for (auto& r : im.recs) {
        if (!r.alive || r.kind != 2) continue;
        r.prevC = R(JPH::Vec3(im.bi().GetCenterOfMassPosition(r.id)));
        r.tubeMask = r.added ? im.tubeMaskAt(r.prevC) : 0;
    }
    im.sys->Update(dt, dt > 1.f / 90.f ? 2 : 1, im.temp.get(), im.jobs.get());
    // teleport dynamic bodies whose centre crossed a linked portal's opening
    for (size_t h = 0; h < im.recs.size(); h++) {
        auto& r = im.recs[h];
        if (!r.alive || r.kind != 2 || !r.added) continue;
        r.c = R(JPH::Vec3(im.bi().GetCenterOfMassPosition(r.id)));
        for (size_t e = 0; e < im.ends.size(); e++) {
            const PhysPortal& a = im.ends[e];
            const PhysPortal& b = im.ends[e ^ 1];
            float d0 = dot(r.prevC - a.o, a.f), d1 = dot(r.c - a.o, a.f);
            if (!(d0 >= 0 && d1 < 0)) continue;
            Vec3 hit = lerp(r.prevC, r.c, d0 / (d0 - d1));
            float y = dot(hit - a.o, a.l) / (kPortalHW + 6.f), z = dot(hit - a.o, a.u) / (kPortalHH + 6.f);
            if (y * y + z * z > 1.f) continue;
            Xf x = transform((int)h);
            Xf nx;
            nx.o = portalPoint(a, b, x.o) + b.f * 0.5f;
            for (int k = 0; k < 3; k++) nx.ax[k] = portalDir(a, b, x.ax[k]);
            Vec3 v = portalDir(a, b, velocity((int)h)), w = portalDir(a, b, angularVelocity((int)h));
            im.bi().SetPositionAndRotation(r.id, JPH::RVec3(J(nx.o)), toQuat(nx), JPH::EActivation::Activate);
            im.bi().SetLinearAndAngularVelocity(r.id, J(v), Jdir(w));
            r.c = R(JPH::Vec3(im.bi().GetCenterOfMassPosition(r.id)));
            if (onTeleport) onTeleport((int)h, (int)(e / 2), (e & 1) == 0);
            break;
        }
        r.prevC = r.c;
    }
}

PhysRayHit Physics::raycast(Vec3 s, Vec3 e, int ignore) const {
    PhysRayHit out;
    auto& im = *im_;
    if (!im.sys) return out;
    JPH::RRayCast ray{JPH::RVec3(J(s)), J(e - s)};
    JPH::RayCastResult res;
    bool hit;
    if (im.valid(ignore)) {
        JPH::IgnoreSingleBodyFilter bf(im.recs[ignore].id);
        hit = im.sys->GetNarrowPhaseQuery().CastRay(ray, res, {}, {}, bf);
    } else hit = im.sys->GetNarrowPhaseQuery().CastRay(ray, res);
    if (!hit) return out;
    out.hit = true; out.fraction = res.mFraction;
    out.pos = lerp(s, e, res.mFraction);
    JPH::BodyLockRead lock(im.sys->GetBodyLockInterface(), res.mBodyID);
    if (lock.Succeeded()) {
        const JPH::Body& b = lock.GetBody();
        out.normal = Rdir(b.GetWorldSpaceSurfaceNormal(res.mSubShapeID2, ray.GetPointOnRay(res.mFraction)));
        out.body = (int)b.GetUserData();
        if (out.body >= 0 && out.body < (int)im.recs.size()) out.brush = im.recs[out.body].brush;
    }
    return out;
}

} // namespace rf
