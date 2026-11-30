// Portal 2 test elements hub (clean-room, MIT): spawning, entity inputs, beam tracing through portals,
// collision/movement hooks and script commands. Behaviour per element lives in lasers/bridges/funnels/catapults.cpp.
#include "game/elements/elements.h"
#include "game/game.h"
#include "game/sim.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace rf {

namespace {
constexpr float kPortalHW = 32.f, kPortalHH = 56.f;   // same portal ellipse as Game
Vec3 parseVec3(const std::string& s, Vec3 def = {}) {
    Vec3 v; return std::sscanf(s.c_str(), "%f %f %f", &v.x, &v.y, &v.z) == 3 ? v : def;
}
std::string lowerStr(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
bool startEnabled(const Entity& e) {
    // Portal 2 projectors/funnels: "StartEnabled" (default on); also accept the generic "StartDisabled".
    return e.getInt("startenabled", 1) != 0 && e.getInt("startdisabled", 0) == 0;
}
}

int Elements::objIndex(int entity) const { return sim_ ? sim_->objIndexByEntity(entity) : -1; }
bool Elements::portalPair() const { return game_ && game_->portals[0].placed && game_->portals[1].placed; }

void Elements::unload() {
    if (sim_ && sim_->phys_) {
        for (Bridge& b : bridges_) for (int h : b.bodies) sim_->phys_->removeBody(h);
    }
    lasers_.clear(); targets_.clear(); bridges_.clear(); funnels_.clear(); catapults_.clear(); funnelObjs_.clear();
    playerFunnel_ = playerFunnelSeg_ = -1; airSuppress_ = 0; time_ = 0;
    playerHealth = 100.f; playerLaserHits = 0;
    sim_ = nullptr; game_ = nullptr;
}

void Elements::load(Sim& sim) {
    unload();
    sim_ = &sim; game_ = sim.game_;
    loadId_++;
    registerInputs();
    spawn();
    if (!lasers_.empty() || !targets_.empty() || !bridges_.empty() || !funnels_.empty() || !catapults_.empty())
        RF_LOG("elements: %zu lasers, %zu laser targets, %zu bridges, %zu funnels, %zu catapults", lasers_.size(),
               targets_.size(), bridges_.size(), funnels_.size(), catapults_.size());
}

void Elements::spawn() {
    Sim& S = *sim_;
    auto frameOf = [&](const Entity& e, Vec3& o, Vec3& f, Vec3& l, Vec3& u) {
        Xf x = Xf::fromAngles(parseVec3(e.get("origin")), parseVec3(e.get("angles")));
        o = x.o; f = x.ax[0]; l = x.ax[1]; u = x.ax[2];
    };
    // Visible model for an element entity (drawn through the Sim's object list; no collision box).
    auto addModel = [&](const Entity& e, const char* defModel) {
        SimObject o;
        o.entity = e.id; o.classname = e.classname; o.targetname = e.targetname;
        o.model = lowerStr(e.get("model", defModel));
        o.xf = Xf::fromAngles(parseVec3(e.get("origin")), parseVec3(e.get("angles"))); o.mat = o.xf.toMat4();
        o.skin = e.getInt("skin", 0);
        S.objs_.push_back(o); S.ost_.push_back({});
    };
    for (Entity& e : S.ents.all()) {
        const std::string& c = e.classname;
        if (c == "env_portal_laser") {
            Laser L; L.entity = e.id; L.targetname = e.targetname;
            frameOf(e, L.origin, L.f, L.l, L.u);
            L.on = e.getInt("startstate", 0) == 0;    // 0 = start on, 1 = start off
            e.enabled = L.on;
            lasers_.push_back(L);
            addModel(e, "models/props/laser_emitter.mdl");
        } else if (c == "prop_laser_catcher" || c == "prop_laser_relay") {
            LaserTarget t; t.entity = e.id; t.targetname = e.targetname; t.relay = c == "prop_laser_relay";
            Vec3 l; frameOf(e, t.origin, t.f, l, t.u);
            t.center = t.relay ? t.origin : t.origin + t.f * laser::kCatcherDepth;
            t.radius = t.relay ? laser::kRelayRadius : laser::kCatcherRadius;
            targets_.push_back(t);
            addModel(e, t.relay ? "models/props/laser_relay.mdl" : "models/props/laser_catcher.mdl");
        } else if (c == "prop_wall_projector") {
            Bridge b; b.entity = e.id; b.targetname = e.targetname;
            frameOf(e, b.origin, b.f, b.l, b.u);
            b.enabled = startEnabled(e); e.enabled = b.enabled;
            bridges_.push_back(b);
            addModel(e, "models/props/wall_emitter.mdl");
        } else if (c == "prop_tractor_beam") {
            Funnel fn; fn.entity = e.id; fn.targetname = e.targetname;
            frameOf(e, fn.origin, fn.f, fn.l, fn.u);
            fn.enabled = startEnabled(e); e.enabled = fn.enabled;
            fn.force = e.getFloat("linearforce", 250.f);
            fn.radius = funnel::kRadius;
            funnels_.push_back(fn);
            addModel(e, "models/props/tractor_beam_emitter.mdl");
        } else if (c == "trigger_catapult") {
            std::string mdl = e.get("model");
            int mi = (mdl.size() > 1 && mdl[0] == '*') ? std::atoi(mdl.c_str() + 1) : -1;
            if (mi <= 0 || mi >= (int)S.bsp_->models.size()) continue;
            Catapult k; k.entity = e.id; k.targetname = e.targetname;
            Vec3 o = parseVec3(e.get("origin"));
            k.mins = S.bsp_->models[mi].mins + o; k.maxs = S.bsp_->models[mi].maxs + o;
            k.playerSpeed = e.getFloat("playerspeed", 450.f);
            k.physicsSpeed = e.getFloat("physicsspeed", 450.f);
            k.launchTarget = e.get("launchtarget");
            Vec3 ld = parseVec3(e.get("launchdirection"), {-90, 0, 0});
            Vec3 f, l, u; angleVectors(ld.x, ld.y, f, l, u); k.launchDir = f;
            k.useExactVelocity = e.getInt("useexactvelocity", 0) != 0;
            k.useThreshold = e.getInt("usethresholdcheck", 0) != 0;
            k.lowerThreshold = e.getFloat("lowerthreshold", 0.15f);
            k.upperThreshold = e.getFloat("upperthreshold", 0.30f);
            k.onlyVelocityCheck = e.getInt("onlyvelocitycheck", 0) != 0;
            k.airCtrlSuppression = e.getFloat("airctrlsupressiontime", -1.f);
            catapults_.push_back(k);
        }
    }
    // Redirection cubes without an explicit model use the redirection cube model.
    for (size_t i = 0; i < S.objs_.size(); i++) {
        if (S.objs_[i].classname != "prop_weighted_cube" || S.ost_[i].cubeType != 2) continue;
        if (const Entity* e = S.ents.byId(S.objs_[i].entity); e && e->get("model").empty())
            S.objs_[i].model = "models/props/reflection_cube.mdl";
    }
}

void Elements::registerInputs() {
    EntitySystem& E = sim_->ents;
    auto laserOf = [this](Entity& e) -> Laser* { for (auto& l : lasers_) if (l.entity == e.id) return &l; return nullptr; };
    auto setLaser = [laserOf](Entity& e, int mode) {   // 0 off 1 on 2 toggle
        if (Laser* l = laserOf(e)) { l->on = mode == 2 ? !l->on : mode == 1; e.enabled = l->on; }
        return true;
    };
    E.onInput("env_portal_laser", "turnon", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { return setLaser(e, 1); });
    E.onInput("env_portal_laser", "turnoff", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { return setLaser(e, 0); });
    E.onInput("env_portal_laser", "toggle", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) { return setLaser(e, 2); });

    auto bridgeOf = [this](Entity& e) -> Bridge* { for (auto& b : bridges_) if (b.entity == e.id) return &b; return nullptr; };
    E.onInput("prop_wall_projector", "enable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Bridge* b = bridgeOf(e)) b->enabled = e.enabled = true; return true; });
    E.onInput("prop_wall_projector", "disable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Bridge* b = bridgeOf(e)) b->enabled = e.enabled = false; return true; });

    auto funnelOf = [this](Entity& e) -> Funnel* { for (auto& f : funnels_) if (f.entity == e.id) return &f; return nullptr; };
    E.onInput("prop_tractor_beam", "enable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Funnel* f = funnelOf(e)) f->enabled = e.enabled = true; return true; });
    E.onInput("prop_tractor_beam", "disable", [=](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (Funnel* f = funnelOf(e)) f->enabled = e.enabled = false; return true; });
    E.onInput("prop_tractor_beam", "setlinearforce", [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
        if (Funnel* f = funnelOf(e)) f->force = (float)std::atof(p.c_str()); return true; });
}

// ------------------------------------------------------------------ shared tracing
float Elements::lineScene(Vec3 s, Vec3 e) const {
    const uint32_t mask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE;
    float fr = game_->collision().line(s, e, mask).fraction;
    Trace m = sim_->trace(s, e, {}, {}, mask | MASK_RF_NOBRIDGE, -1);
    // only brush entities / static boxes here (cubes are handled by the callers that care about them)
    if (m.fraction < fr && m.brush > -1000) fr = m.fraction;
    for (size_t i = 0; i < sim_->objs_.size(); i++) {   // closed chamber doors
        const SimObject& o = sim_->objs_[i];
        if (o.dynamic || o.halfExtents.x <= 0 || !o.visible) continue;
        if (m.brush == -1000 - (int)i && m.fraction < fr) fr = m.fraction;
    }
    return fr;
}

void Elements::traceBeam(Vec3 start, Vec3 dir, Vec3 up, int depth, float maxLen, const std::function<float(Vec3, Vec3)>& hit,
                         std::vector<BeamSegment>& out) const {
    Vec3 pos = start, d = normalize(dir), u = up;
    float remaining = maxLen;
    bool via = false;
    for (int hop = 0; hop <= depth && remaining > 1.f; hop++) {
        Vec3 end = pos + d * remaining;
        float f = hit(pos, end);
        float hitDist = f * remaining;
        int through = -1; float portalDist = 1e30f; Vec3 hp;
        if (portalPair()) {
            for (int i = 0; i < 2; i++) {
                const Portal& a = game_->portals[i];
                float da = dot(pos - a.o, a.f), de = dot(end - a.o, a.f);
                if (!(da > 0.f && de <= 0.f)) continue;
                float t = da / (da - de);
                Vec3 p = pos + (end - pos) * t;
                float y = dot(p - a.o, a.l) / kPortalHW, z = dot(p - a.o, a.u) / kPortalHH;
                if (y * y + z * z > 1.f) continue;
                float dist = t * remaining;
                if (dist <= hitDist + 2.f && dist < portalDist) { portalDist = dist; through = i; hp = p; }
            }
        }
        BeamSegment s; s.a = pos; s.dir = d; s.up = u; s.viaPortal = via;
        if (through < 0) {
            s.length = hitDist; s.b = pos + d * hitDist;
            out.push_back(s);
            return;
        }
        s.length = portalDist; s.b = hp; s.endsInPortal = true;
        out.push_back(s);
        const Portal& a = game_->portals[through]; const Portal& b = game_->portals[1 - through];
        auto pdir = [&](Vec3 v) { float x = dot(v, a.f), y = dot(v, a.l), z = dot(v, a.u); return b.f * (-x) + b.l * (-y) + b.u * z; };
        Vec3 rel = hp - a.o;
        Vec3 np = b.o + b.f * (-dot(rel, a.f)) + b.l * (-dot(rel, a.l)) + b.u * dot(rel, a.u);
        d = normalize(pdir(d)); u = normalize(pdir(u));
        remaining -= portalDist;
        pos = np + d * 0.25f;
        via = true;
    }
}

// Oriented slab sweep: box (mins/maxs) from s to e against the box centred at c with axes ax and half extents he.
static bool sweepObb(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, Vec3 c, const Vec3 ax[3], Vec3 he, float& frac, Vec3& normal) {
    Vec3 hc = (mins + maxs) * 0.5f, hh = (maxs - mins) * 0.5f;
    Vec3 ls = {dot(s + hc - c, ax[0]), dot(s + hc - c, ax[1]), dot(s + hc - c, ax[2])};
    Vec3 d = e - s; Vec3 ld = {dot(d, ax[0]), dot(d, ax[1]), dot(d, ax[2])};
    float len = length(d);
    float tIn = -1e30f, tOut = 1e30f; int axis = -1; float sign = 0;
    for (int a = 0; a < 3; a++) {
        float ext = he[a] + std::fabs(ax[a].x) * hh.x + std::fabs(ax[a].y) * hh.y + std::fabs(ax[a].z) * hh.z;
        if (std::fabs(ld[a]) < 1e-7f) {
            if (ls[a] < -ext || ls[a] > ext) return false;
            continue;
        }
        float ta = (-ext - ls[a]) / ld[a], tb = (ext - ls[a]) / ld[a];
        float sg = -1; if (ta > tb) { std::swap(ta, tb); sg = 1; }
        if (ta > tIn) { tIn = ta; axis = a; sign = sg; }
        tOut = std::min(tOut, tb);
    }
    if (axis < 0 || tIn > tOut || tOut < 0 || tIn > 1) return false;
    if (tIn < 0) {
        // starting in contact: block only if within a hair of the surface and moving into it
        if (tIn * std::max(len, 1e-4f) < -0.25f) return false;
        tIn = 0;
    }
    Vec3 n = ax[axis] * sign;
    if (dot(n, d) >= 0) return false;
    frac = std::max(0.f, tIn - 0.001f / std::max(len, 1e-3f));
    normal = n;
    return true;
}

void Elements::traceSolids(Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs, uint32_t mask, Trace& best) const {
    if ((mask & MASK_RF_NOBRIDGE) || !sim_) return;
    for (size_t bi = 0; bi < bridges_.size(); bi++) {
        const Bridge& b = bridges_[bi];
        if (!b.enabled) continue;
        for (const BeamSegment& sg : b.segs) {
            if (sg.length < 1.f) continue;
            Vec3 ax[3] = {sg.dir, normalize(cross(sg.up, sg.dir)), sg.up};
            Vec3 c = sg.a + sg.dir * (sg.length * 0.5f) - sg.up * (bridge::kThickness * 0.5f);
            Vec3 he{sg.length * 0.5f, bridge::kHalfWidth, bridge::kThickness * 0.5f};
            float fr; Vec3 n;
            if (!sweepObb(s, e, mins, maxs, c, ax, he, fr, n)) continue;
            if (fr < best.fraction) {
                best = Trace{}; best.fraction = fr; best.end = s + (e - s) * fr; best.normal = n;
                best.brush = -5000 - (int)bi; best.entity = b.entity;
            }
        }
    }
}

// ------------------------------------------------------------------ player movement hook
bool Elements::playerMove(Game& g, Vec3 wishVel, float dt, float& wishSpeed) {
    (void)dt;
    playerFunnel_ = playerFunnelSeg_ = -1;
    if (!sim_) return false;
    Vec3 c = g.origin + (g.hullMins() + g.hullMaxs()) * 0.5f;
    for (size_t fi = 0; fi < funnels_.size(); fi++) {
        const Funnel& F = funnels_[fi];
        if (!F.enabled) continue;
        for (size_t si = 0; si < F.segs.size(); si++) {
            const BeamSegment& s = F.segs[si];
            float t = dot(c - s.a, s.dir);
            if (t < 0 || t > s.length) continue;
            Vec3 axisP = s.a + s.dir * t;
            if (length(c - axisP) > F.radius) continue;
            // inside: axial motion (with a soft stop near the beam's ends), centering, a little steering
            float sgn = F.force >= 0 ? 1.f : -1.f, speed = std::fabs(F.force);
            float toEnd = sgn > 0 ? (s.endsInPortal ? 1e9f : s.length - t) : (s.viaPortal ? 1e9f : t);
            float axial = std::clamp((toEnd - funnel::kEndHold) * 4.f, -speed, speed);
            Vec3 pull = (axisP - c) * funnel::kCentering;
            if (length(pull) > funnel::kMaxCentering) pull = normalize(pull) * funnel::kMaxCentering;
            Vec3 steer = wishVel - s.dir * dot(wishVel, s.dir);
            g.velocity = s.dir * (axial * sgn) + pull + steer * funnel::kPlayerSteer;
            g.onGround = false;
            playerFunnel_ = (int)fi; playerFunnelSeg_ = (int)si;
            airSuppress_ = 0;
            return true;
        }
    }
    if (airSuppress_ > 0 && !g.onGround) wishSpeed = 0;
    return false;
}

// ------------------------------------------------------------------ tick
void Elements::tick(float dt) {
    if (!sim_ || !game_) return;
    time_ += dt;
    if (airSuppress_ > 0) { airSuppress_ -= dt; if (game_->onGround) airSuppress_ = 0; }
    tickBridges(dt);
    tickFunnels(dt);
    tickCatapults(dt);
    tickLasers(dt);
}

// ------------------------------------------------------------------ scripted tests
void Elements::script(const std::string& line) {
    std::istringstream ss(line);
    std::string cmd; ss >> cmd;
    if (!sim_ || !game_) { RF_LOG("ELEM no map"); return; }
    if (cmd == "state") {
        for (const Laser& L : lasers_) {
            Vec3 end = L.segs.empty() ? L.origin : L.segs.back().b;
            RF_LOG("ELEM laser %s on %d segs %zu reflectors %zu end %.1f %.1f %.1f", L.targetname.c_str(), L.on, L.segs.size(),
                   L.reflectors.size(), end.x, end.y, end.z);
        }
        for (const LaserTarget& t : targets_)
            RF_LOG("ELEM %s %s powered %d", t.relay ? "relay" : "catcher", t.targetname.c_str(), t.powered);
        for (const Bridge& b : bridges_) {
            float len = 0; for (auto& s : b.segs) len += s.length;
            RF_LOG("ELEM bridge %s enabled %d segs %zu length %.1f", b.targetname.c_str(), b.enabled, b.segs.size(), len);
        }
        for (const Funnel& f : funnels_) {
            float len = 0; for (auto& s : f.segs) len += s.length;
            RF_LOG("ELEM funnel %s enabled %d force %.0f segs %zu length %.1f", f.targetname.c_str(), f.enabled, f.force, f.segs.size(), len);
        }
        for (const Catapult& k : catapults_)
            RF_LOG("ELEM catapult %s launches %d", k.targetname.c_str(), sim_->ents.firedCount(k.targetname, "oncatapulted"));
        Vec3 o = game_->origin, v = game_->velocity;
        RF_LOG("ELEM player pos %.1f %.1f %.1f vel %.1f %.1f %.1f ground %d health %.0f laserhits %d funnel %d", o.x, o.y, o.z,
               v.x, v.y, v.z, game_->onGround, playerHealth, playerLaserHits, playerFunnel_);
        for (size_t i = 0; i < sim_->objs_.size(); i++) {
            const SimObject& ob = sim_->objs_[i];
            if (!ob.dynamic || sim_->ost_[i].body < 0) continue;
            Vec3 c = sim_->phys_->center(sim_->ost_[i].body), vv = sim_->phys_->velocity(sim_->ost_[i].body);
            RF_LOG("ELEM obj %s center %.1f %.1f %.1f vel %.1f %.1f %.1f carried %d", ob.targetname.c_str(), c.x, c.y, c.z,
                   vv.x, vv.y, vv.z, ob.carried);
        }
    } else if (cmd == "setobj") {
        std::string n; Vec3 p; float yaw = 0;
        ss >> n >> p.x >> p.y >> p.z; ss >> yaw;
        for (size_t i = 0; i < sim_->objs_.size(); i++) {
            if (lowerStr(sim_->objs_[i].targetname) != lowerStr(n) || sim_->ost_[i].body < 0) continue;
            Xf x = Xf::fromAngles(p + Vec3{0, 0, 18.f}, {0, yaw, 0});
            sim_->phys_->setTransform(sim_->ost_[i].body, x);
            sim_->phys_->setVelocity(sim_->ost_[i].body, {}, {});
            sim_->phys_->wake(sim_->ost_[i].body);
        }
    } else if (cmd == "portal") {
        int w; Vec3 p, f;
        ss >> w >> p.x >> p.y >> p.z >> f.x >> f.y >> f.z;
        if (w < 0 || w > 1) return;
        f = normalize(f);
        Vec3 u = std::fabs(f.z) < 0.7f ? normalize(Vec3{0, 0, 1} - f * f.z) : normalize(Vec3{1, 0, 0} - f * f.x);
        Portal& P = game_->portals[w];
        P.placed = true; P.o = p; P.f = f; P.u = u; P.l = cross(u, f); P.open = 1;
    } else if (cmd == "fired") {
        std::string n, o; ss >> n >> o;
        RF_LOG("ELEM fired %s %s %d", n.c_str(), o.c_str(), sim_->ents.firedCount(n, o));
    } else RF_LOG("ELEM unknown command '%s'", cmd.c_str());
}

} // namespace rf
