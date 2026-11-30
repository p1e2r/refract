#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include "game/game.h"
#include "game/elements/elements.h"
#include "scenes/scene_entities.h"
#include "render/rhi.h"
#include "core/log.h"
#include "script/vscript.h"
#include "audio/entity_sounds.h"
#include <cmath>
#include <chrono>
#include <fstream>
#include <filesystem>
#include <sstream>

namespace rf {

// ---------------------------------------------------------------- settings
void Settings::load(const std::string& path) {
    std::ifstream f(path); std::string k; float v;
    while (f >> k >> v) {
        if (k == "fov") fov = v; else if (k == "sensitivity") sensitivity = v;
        else if (k == "portal_depth") portalDepth = (int)v; else if (k == "fullscreen") fullscreen = v != 0;
        else if (k == "vsync") vsync = v != 0; else if (k == "max_tex") maxTexDim = (int)v;
        else if (k == "exposure") exposure = v;
        else if (k == "subtitles") subtitles = (int)v;
        else if (k == "vol_master") masterVolume = std::clamp(v, 0.f, 1.f);
        else if (k == "vol_music") musicVolume = std::clamp(v, 0.f, 1.f);
        else if (k == "vol_voice") voiceVolume = std::clamp(v, 0.f, 1.f);
        else if (k == "vol_effects") effectsVolume = std::clamp(v, 0.f, 1.f);
    }
}
void Settings::save(const std::string& path) const {
    std::ofstream f(path);
    f << "fov " << fov << "\nsensitivity " << sensitivity << "\nportal_depth " << portalDepth << "\nfullscreen " << fullscreen
      << "\nvsync " << vsync << "\nmax_tex " << maxTexDim << "\nsubtitles " << subtitles << "\nexposure " << exposure
      << "\nvol_master " << masterVolume << "\nvol_music " << musicVolume << "\nvol_voice " << voiceVolume
      << "\nvol_effects " << effectsVolume << "\n";
}
void Settings::applyAudio(Audio* a) const {
    if (!a) return;
    a->setMasterVolume(masterVolume);
    a->setChannelVolume(SoundChannel::Music, musicVolume);
    a->setChannelVolume(SoundChannel::Voice, voiceVolume);
    a->setChannelVolume(SoundChannel::Effects, effectsVolume);
    a->setChannelVolume(SoundChannel::Ambient, effectsVolume);
}

// ---------------------------------------------------------------- constants (Source-like units: inches)
static constexpr float kGravity = 600.f, kMaxSpeed = 175.f, kDuckSpeed = 63.f, kAccel = 10.f, kAirAccel = 10.f,
    kAirCap = 30.f, kFriction = 4.f, kStopSpeed = 100.f, kJumpSpeed = 232.f, kStepSize = 18.f, kNoclipSpeed = 600.f,
    kMaxVel = 3500.f;
static constexpr float kPortalHW = 32.f, kPortalHH = 56.f;

static Vec3 portalPoint(const Portal& a, const Portal& b, Vec3 p) {
    Vec3 d = p - a.o;
    float x = dot(d, a.f), y = dot(d, a.l), z = dot(d, a.u);
    return b.o + b.f * (-x) + b.l * (-y) + b.u * z;
}
static Vec3 portalDir(const Portal& a, const Portal& b, Vec3 d) {
    float x = dot(d, a.f), y = dot(d, a.l), z = dot(d, a.u);
    return b.f * (-x) + b.l * (-y) + b.u * z;
}

// ---------------------------------------------------------------- loading
bool Game::loadMap(const std::string& name, std::string& err) {
    // per-stage timings, so slow stages on real maps are easy to spot in the log
    auto t0 = std::chrono::steady_clock::now(), tl = t0;
    std::string timing;
    auto stage = [&](const char* what) {
        auto now = std::chrono::steady_clock::now();
        timing += std::string(" ") + what + "=" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now - tl).count()) + "ms";
        tl = now;
        setActivity("loading %s: after %s", name.c_str(), what);
    };
    unload();
    auto data = vfs_.read("maps/" + name + ".bsp");
    if (!data) { err = "maps/" + name + ".bsp not found in your game files"; return false; }
    stage("read");
    if (!loadBsp(*data, bsp_, err)) return false;
    stage("parse");
    vfs_.removeTag("pakfile");
    if (!bsp_.pakfile.empty()) {
        auto m = mountZipMemory(bsp_.pakfile);
        if (m) vfs_.addFront(std::move(m), "pakfile");
    }
    ms_.clear(); ms_.init();
    ms_.maxTexDim = settings ? settings->maxTexDim : 1024;
    {
        std::string e2;
        extra_ = BspExtra{};
        if (!loadBspExtra(*data, extra_, e2)) RF_LOG("bsp extra: %s", e2.c_str());
        tree_ = BspTree{};
        if (!loadBspTree(*data, tree_, e2)) RF_LOG("bsp tree: %s", e2.c_str());
    }
    stage("extra");
    dynLights_ = collectDynLights(bsp_.entities);
    world_.lights = &dynLights_;
    models_.lights = &dynLights_;
    sim_.animInfo = [this](const SimObject& o, const std::string& seq, float& dur, bool& loop) {   // for DefaultAnim fallback
        GpuModel* g = models_.get(vfs_, ms_, o.model);
        if (!g->ok || !g->anim) return false;
        int s = g->findSequence(seq);
        if (s < 0) return false;
        const MdlSequence& sq = g->anim->sequences[(size_t)s];
        dur = sq.duration(); loop = sq.looping();
        return true;
    };
    world_.loadCubemaps(extra_, vfs_, name);
    stage("cubemaps");
    sky_.load(ms_, bsp_.entities.empty() ? std::string() : bsp_.entities[0].get("skyname"));
    world_.build(bsp_, ms_);
    world_.modelTransform = [this](int model, Xf& xf) {
        for (const SimBrushModel& b : sim_.brushModels()) if (b.model == model) { xf = b.xf; return b.visible; }
        return true;
    };
    stage("world+materials");
    col_.build(bsp_);
    stage("collision");
    sim_.load(bsp_, &extra_, *this);
    if (audio_) { audio_->onMapLoaded(name); registerEntitySounds(sim_, *audio_, *this); }   // ambient_generic, soundscapes, default sounds
    registerSceneEntities(sim_, *this);   // choreographed scenes + closed captions
    particles_.loadMap(name);
    registerParticleEntities();
    paint_.load(bsp_, world_, ms_, vfs_, sim_.ents);          // gels: paint atlas + info_paint_sprayer
    paintRender_.build(paint_, world_, bsp_, ms_, vfs_);
    turrets_.load(*this);                                     // npc_portal_turret_floor AI
    stage("entities+physics");
    {
        models_.clear();
        overlays_.build(bsp_, extra_, ms_, world_);
        buildStaticProps();
    }
    stage("props+overlays");
    mapName = name;
    // spawn
    origin = {0, 0, 0}; yaw = 0; pitch = 0;
    for (auto& e : bsp_.entities) {
        std::string c = e.get("classname");
        if (c == "info_player_start" || c == "info_player_teamspawn" || c == "info_coop_spawn") {
            origin = e.vec("origin"); Vec3 a = e.vec("angles"); pitch = a.x; yaw = a.y; break;
        }
    }
    // nudge out of the floor if needed
    for (int i = 0; i < 32; i++) {
        Trace t = traceHull(origin, origin);
        if (!t.startSolid) break;
        origin.z += 2;
    }
    velocity = {};
    spawnOrigin_ = origin; spawnYaw_ = yaw; spawnPitch_ = pitch;
    dead = false; deadTime = 0; deaths = 0; stats = MoveStats{};
    portals[0] = {}; portals[1] = {};
    portals[0].color = {0.25f, 0.6f, 1.f};
    portals[1].color = {1.f, 0.55f, 0.1f};
    portals[2] = {}; portals[3] = {};   // co-op partner's pair: purple / green (distinct from blue / orange)
    portals[2].color = {0.62f, 0.25f, 1.f};
    portals[3].color = {0.15f, 0.95f, 0.65f};
    netAvatar = NetAvatar{}; netPings.clear(); viewOffset = {};
    buildChangeLevels();
    pendingLevel.clear(); pendingLandmark.clear();
    if (!scripts_) scripts_ = std::make_shared<ScriptSystem>();
    startGameScripts(*this, vfs_, *scripts_);   // mapspawn.nut, map script, entity vscripts
    loaded_ = true;
    stage("spawn");
    RF_LOG("loaded %s in %lld ms:%s", name.c_str(),
           (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(), timing.c_str());
    return true;
}

void Game::unload() {
    particles_.clear();
    paint_.unload(); turrets_.unload(); paintRender_.destroy();
    if (scripts_) scripts_->shutdown();
    if (audio_) { audio_->stopAll(); clearEntitySounds(*this); }
    sim_.unload();
    world_.destroy();
    overlays_.destroy();
    staticProps_.clear();
    bsp_ = Bsp{};
    loaded_ = false;
}

// ---------------------------------------------------------------- collision helpers
bool Game::skipForPortal(int brush, Vec3 s, Vec3 e, Vec3 mins, Vec3 maxs) const {
    if (!((portals[0].placed && portals[1].placed) || (portals[2].placed && portals[3].placed))) return false;
    const BspBrush& br = bsp_.brushes[brush];
    Vec3 c = s + (mins + maxs) * 0.5f;
    for (int pi = 0; pi < 4; pi++) {   // both players' pairs (co-op)
        const Portal& p = portals[pi];
        if (!(portals[pi & ~1].placed && portals[pi | 1].placed)) continue;
        float depth = dot(c - p.o, p.f);
        if (depth < -96.f || depth > 72.f) continue;
        float y = dot(c - p.o, p.l), z = dot(c - p.o, p.u);
        float ey = y / (kPortalHW + 4.f), ez = z / (kPortalHH + 4.f);
        if (ey * ey + ez * ez > 1.f) continue;
        // is this brush part of the surface the portal sits on (or directly behind it)?
        for (int k = 0; k < br.numSides; k++) {
            const BspPlane& pl = bsp_.planes[bsp_.brushSides[br.firstSide + k].plane];
            if (dot(pl.n, p.f) > 0.99f && std::fabs(pl.d - dot(p.f, p.o)) < 2.f) return true;
        }
        // brushes behind the portal surface (thick walls) inside the portal tube
        const auto& bx = col_.boxes[brush];
        Vec3 bc = (bx.mins + bx.maxs) * 0.5f;
        if (dot(bc - p.o, p.f) < 0) {
            float by = dot(c - p.o, p.l), bz = dot(c - p.o, p.u); (void)by; (void)bz;
            // only if the brush spans the portal center line
            Vec3 probe = p.o - p.f * 8.f;
            if (probe.x >= bx.mins.x - 1 && probe.x <= bx.maxs.x + 1 && probe.y >= bx.mins.y - 1 && probe.y <= bx.maxs.y + 1 &&
                probe.z >= bx.mins.z - 1 && probe.z <= bx.maxs.z + 1) return true;
        }
    }
    return false;
}

Trace Game::traceHull(Vec3 s, Vec3 e) const {
    Vec3 mn = hullMins(), mx = hullMaxs();
    Trace t = col_.trace(s, e, mn, mx, MASK_PLAYERSOLID, [&](int b, const Vec3& ss, const Vec3& ee) { return skipForPortal(b, ss, ee, mn, mx); });
    if (t.allSolid) return t;
    Trace m = const_cast<Sim&>(sim_).trace(s, e, mn, mx, MASK_PLAYERSOLID, const_cast<Sim&>(sim_).carriedEntity());
    if (m.allSolid || m.fraction < t.fraction) return m;
    return t;
}

// ---------------------------------------------------------------- movement
static Vec3 clipVelocity(Vec3 v, Vec3 n, float overbounce) {
    float b = dot(v, n) * overbounce;
    Vec3 o = v - n * b;
    for (int i = 0; i < 3; i++) if (std::fabs(o[i]) < 0.003f) o[i] = 0;
    float adj = dot(o, n); if (adj < 0) o -= n * adj;
    return o;
}

void Game::slideMove(float dt) {
    Vec3 planes[5]; int np = 0;
    Vec3 orig = velocity;
    float left = dt;
    for (int bump = 0; bump < 4; bump++) {
        if (length(velocity) < 1e-4f) break;
        Vec3 end = origin + velocity * left;
        Trace t = traceHull(origin, end);
        if (t.allSolid) { velocity = {}; return; }
        if (t.fraction > 0) { origin = t.end; np = 0; }
        if (t.fraction == 1) break;
        left -= left * t.fraction;
        if (np >= 5) { velocity = {}; break; }
        planes[np++] = t.normal;
        // find a velocity that slides along all planes
        int i;
        for (i = 0; i < np; i++) {
            velocity = clipVelocity(orig, planes[i], 1.0f);
            int j; for (j = 0; j < np; j++) if (j != i && dot(velocity, planes[j]) < 0) break;
            if (j == np) break;
        }
        if (i == np) {
            if (np != 2) { velocity = {}; break; }
            Vec3 dir = normalize(cross(planes[0], planes[1]));
            velocity = dir * dot(dir, velocity);
        }
        if (dot(velocity, orig) <= 0) { velocity = {}; break; }
        orig = velocity;
    }
}

bool Game::stepMove(float dt) {
    Vec3 o0 = origin, v0 = velocity;
    slideMove(dt);
    Vec3 downPos = origin, downVel = velocity;
    // try stepping up
    origin = o0; velocity = v0;
    Trace up = traceHull(origin, origin + Vec3{0, 0, kStepSize});
    if (!up.allSolid) origin = up.end;
    slideMove(dt);
    Trace dn = traceHull(origin, origin - Vec3{0, 0, kStepSize + 1});
    if (dn.fraction < 1 && dn.normal.z < 0.7f) { origin = downPos; velocity = downVel; return false; }
    if (!dn.allSolid) origin = dn.end;
    float d1 = (downPos.x - o0.x) * (downPos.x - o0.x) + (downPos.y - o0.y) * (downPos.y - o0.y);
    float d2 = (origin.x - o0.x) * (origin.x - o0.x) + (origin.y - o0.y) * (origin.y - o0.y);
    if (d1 > d2) { origin = downPos; velocity = downVel; }
    else velocity.z = downVel.z;
    return true;
}

void Game::categorize() {
    if (velocity.z > 140.f) { onGround = false; return; }
    Trace t = traceHull(origin, origin - Vec3{0, 0, 2});
    onGround = t.fraction < 1 && t.normal.z >= 0.7f;
    if (onGround && t.fraction > 0) origin = t.end;
}

void Game::move(const Input& in, float dt) {
    Vec3 f, l, u; angleVectors(pitch, yaw, f, l, u);
    float fm = (in.fwd ? 1.f : 0.f) - (in.back ? 1.f : 0.f);
    float sm = (in.left ? 1.f : 0.f) - (in.right ? 1.f : 0.f);

    if (noclip) {
        Vec3 wish = f * fm + l * sm + Vec3{0, 0, (in.jump ? 1.f : 0.f) - (in.duck ? 1.f : 0.f)};
        velocity = normalize(wish) * kNoclipSpeed;
        origin += velocity * dt;
        return;
    }

    // duck
    if (in.duck && !ducked) { ducked = true; if (!onGround) origin.z += 36; }
    else if (!in.duck && ducked) {
        // try to stand
        Vec3 test = onGround ? origin : origin - Vec3{0, 0, 36};
        Vec3 mn = {-16, -16, 0}, mx = {16, 16, 72};
        Trace t = col_.trace(test, test, mn, mx, MASK_PLAYERSOLID, [&](int b, const Vec3& s, const Vec3& e) { return skipForPortal(b, s, e, mn, mx); });
        if (!t.startSolid) { ducked = false; origin = test; }
    }

    Vec3 fh = normalize(Vec3{f.x, f.y, 0}), lh = normalize(Vec3{l.x, l.y, 0});
    Vec3 wish = fh * fm + lh * sm;
    float wishSpeed = std::min(1.f, length(wish)) * (ducked ? kDuckSpeed : kMaxSpeed);
    Vec3 wishDir = normalize(wish);
    // test elements: an excursion funnel owns the velocity (no gravity); faith-plate flights suppress air control
    if (sim_.elements().playerMove(*this, wishDir * wishSpeed, dt, wishSpeed)) { slideMove(dt); onGround = false; return; }

    // gels: what is under the feet (propulsion: little friction, slow build-up to a high wish speed)
    const Vec3 v0 = velocity;
    const PaintMoveFx gel = paint_.groundEffects(*this);
    if (!ducked) wishSpeed *= gel.speed;
    if (onGround) {
        // friction
        float sp = length(Vec3{velocity.x, velocity.y, 0});
        if (sp > 0.1f) {
            float drop = std::max(sp, kStopSpeed) * kFriction * gel.friction * dt;
            float ns = std::max(0.f, sp - drop) / sp;
            velocity.x *= ns; velocity.y *= ns;
        }
        if (in.jump) { velocity.z = kJumpSpeed; onGround = false; }
    }
    auto accelerate = [&](float accel, float cap) {
        float ws = std::min(wishSpeed, cap);
        float cur = dot(velocity, wishDir);
        float add = ws - cur;
        if (add <= 0) return;
        float as = std::min(accel * dt * wishSpeed, add);
        velocity += wishDir * as;
    };
    if (onGround) accelerate(kAccel * gel.accel, 1e9f);
    else accelerate(kAirAccel, kAirCap);

    if (!onGround) velocity.z -= kGravity * dt * 0.5f;
    for (int i = 0; i < 3; i++) velocity[i] = std::clamp(velocity[i], -kMaxVel, kMaxVel);

    if (onGround) { velocity.z = 0; stepMove(dt); }
    else slideMove(dt);

    categorize();
    paint_.afterMove(*this, v0, in.jump, in.duck, dt);   // repulsion gel: floor / wall bounce
    if (!onGround) velocity.z -= kGravity * dt * 0.5f;
    else if (velocity.z < 0) velocity.z = 0;
}

void Game::checkTeleport(Vec3 prevCenter) {
    if (!((portals[0].placed && portals[1].placed) || (portals[2].placed && portals[3].placed))) return;
    Vec3 c = origin + (hullMins() + hullMaxs()) * 0.5f;
    for (int i = 0; i < 4; i++) {   // either player's portals (co-op)
        const Portal& a = portals[i]; const Portal& b = portals[i ^ 1];
        if (!(a.placed && b.placed)) continue;
        float d0 = dot(prevCenter - a.o, a.f), d1 = dot(c - a.o, a.f);
        if (!(d0 >= 0 && d1 < 0)) continue;
        float t = d0 / (d0 - d1);
        Vec3 hit = lerp(prevCenter, c, t);
        float y = dot(hit - a.o, a.l) / (kPortalHW + 6.f), z = dot(hit - a.o, a.u) / (kPortalHH + 6.f);
        if (y * y + z * z > 1.f) continue;

        Vec3 nc = portalPoint(a, b, c);
        Vec3 nv = portalDir(a, b, velocity);
        Vec3 f, l, u; angleVectors(pitch, yaw, f, l, u);
        Vec3 nf = portalDir(a, b, f), nu = portalDir(a, b, u);
        // keep the player upright: derive yaw/pitch from new forward
        if (std::fabs(nf.z) > 0.999f) nf = normalize(nf * 0.99f + nu * 0.01f);
        pitch = rad2deg(-std::asin(std::clamp(nf.z, -1.f, 1.f)));
        yaw = rad2deg(std::atan2(nf.y, nf.x));
        // leaving a floor/ceiling portal: Portal games pop you out with at least some speed
        if (b.f.z > 0.7f) { float out = dot(nv, b.f); if (out < 200.f) nv += b.f * (200.f - out); }
        // place new hull center at exit, then make sure it's out of the wall
        Vec3 half = (hullMins() + hullMaxs()) * 0.5f;
        origin = nc - half + b.f * 1.f;
        for (int k = 0; k < 48; k++) {
            if (!traceHull(origin, origin).startSolid) break;
            origin += b.f * 2.f;
        }
        velocity = nv;
        onGround = false;
        teleports++;
        return;
    }
}

void Game::tick(const Input& in, float dt) {
    setActivity("playing %s", mapName.c_str());
    if (!loaded_) return;
    time_ += dt;
    float sens = settings ? settings->sensitivity : 2.5f;
    yaw -= in.mouseDX * 0.022f * sens;
    pitch += in.mouseDY * 0.022f * sens;
    pitch = std::clamp(pitch, -89.f, 89.f);
    roll *= std::max(0.f, 1.f - dt * 6.f);
    if (yaw > 180) yaw -= 360;
    if (yaw < -180) yaw += 360;

    if (dead) { deadTime += dt; velocity = {}; if (deadTime >= 2.f) respawn(); }
    else if (health() <= 0.f) { dead = true; deadTime = 0; deaths++; velocity = {}; lastMessage = "You died"; messageTime = 2.f; }
    Vec3 prevC = origin + (hullMins() + hullMaxs()) * 0.5f;
    if (!dead) move(in, dt);
    if (!noclip && !dead) checkTeleport(prevC);
    if (!noclip && pendingLevel.empty()) checkChangeLevels();

    Vec3 f, l, u; angleVectors(pitch, yaw, f, l, u);
    if (in.use && !lastUse_ && !sim_.use(eye(), f)) entitySoundsUseDenied(*this);
    lastUse_ = in.use;
    sim_.tick(dt);
    paint_.tick(dt, *this);      // sprayer blobs, splats, painted objects
    turrets_.tick(dt, *this);
    stats.maxZ = std::max(stats.maxZ, origin.z); stats.minZ = std::min(stats.minZ, origin.z);
    stats.maxSpeed = std::max(stats.maxSpeed, length(velocity)); stats.maxHSpeed = std::max(stats.maxHSpeed, length(Vec3{velocity.x, velocity.y, 0}));
    particles_.update(dt);
    tickScenes(dt);
    if (scripts_) scripts_->tick(dt);   // VScript think functions
    if (!sim_.pendingLevelChange.empty() && pendingLevel.empty()) {
        pendingLevel = sim_.pendingLevelChange; sim_.pendingLevelChange.clear();
        pendingLandmark.clear(); landmarkOffset = {};
        for (auto& e : bsp_.entities)
            if (e.get("classname") == "trigger_changelevel" && e.get("map") == pendingLevel && !e.get("landmark").empty()) {
                pendingLandmark = e.get("landmark");
                for (auto& lm : bsp_.entities)
                    if (lm.get("classname") == "info_landmark" && lm.get("targetname") == pendingLandmark) landmarkOffset = origin - lm.vec("origin");
                break;
            }
    }
    if (in.fireBlue) entitySoundsPortalShot(*this, 0, firePortal(0, eye(), f));
    if (in.fireOrange) entitySoundsPortalShot(*this, 1, firePortal(1, eye(), f));
    updateEntitySounds(*this, dt);   // listener + entity/default sounds (no-op without audio)
    for (auto& p : portals) if (p.placed) p.open = std::min(1.f, p.open + dt * 4.f);
    if (messageTime > 0) messageTime -= dt;
}

// ---------------------------------------------------------------- portal placement
// Texinfo of the visible world face that contains point p on a plane with normal n (or -1).
int Game::faceTexinfoAt(Vec3 p, Vec3 n) const {
    for (const BspFace& f : bsp_.faces) {
        if (f.plane >= bsp_.planes.size() || f.dispinfo >= 0) continue;
        Vec3 fn = bsp_.planes[f.plane].n; float fd = bsp_.planes[f.plane].d;
        if (f.side) { fn = -fn; fd = -fd; }
        if (dot(fn, n) < 0.99f || std::fabs(dot(fn, p) - fd) > 1.5f) continue;
        // point in convex polygon
        bool inside = true; int cnt = 0; Vec3 prev{}, first{};
        auto vtx = [&](int i) { int e = bsp_.surfedges[f.firstEdge + i]; int ei = std::abs(e);
            return bsp_.verts[e >= 0 ? bsp_.edges[ei][0] : bsp_.edges[ei][1]]; };
        for (int i = 0; i < f.numEdges && inside; i++) {
            Vec3 a = vtx(i), b = vtx((i + 1) % f.numEdges);
            float side = dot(cross(b - a, p - a), fn);
            if (std::fabs(side) < 1e-3f) continue;
            int sg = side > 0 ? 1 : -1;
            if (cnt == 0) cnt = sg; else if (sg != cnt) inside = false;
        }
        (void)prev; (void)first;
        if (inside) return f.texinfo;
    }
    return -1;
}

bool Game::surfacePortalable(const Trace& t) const {
    int ti = t.texinfo;
    auto unusable = [&](int x) {
        if (x < 0 || x >= (int)bsp_.texinfo.size()) return true;
        if (bsp_.texinfo[x].flags & SURF_NODRAW) return true;
        const std::string& nm = bsp_.texName(x);
        return nm.empty() || ms_.get(nm)->noDraw;
    };
    if (unusable(ti)) ti = faceTexinfoAt(t.end, t.normal);   // brush side carries no visible material: use the face
    if (ti < 0 || ti >= (int)bsp_.texinfo.size()) return false;
    const bool gel = paint_.portalable(t.end, t.normal);   // conversion gel makes any (drawn) surface portalable
    if (bsp_.texinfo[ti].flags & ((gel ? 0u : SURF_NOPORTAL) | SURF_SKY | SURF_SKY2D | SURF_TRANS | SURF_NODRAW)) return false;
    const std::string& n = bsp_.texName(ti);
    if (n.empty()) return false;
    Material* m = ms_.get(n);
    if ((m->noPortal && !gel) || m->translucent || m->water || m->sky) return false;
    std::string ln = m->name;
    if (ln.rfind("tools/", 0) == 0) return false;
    return true;
}

bool Game::fitPortal(int which, Vec3& o, Vec3 f, Vec3 l, Vec3 u, const BspPlane& plane) {
    for (int iter = 0; iter < 16; iter++) {
        Vec3 push{};
        bool ok = true;
        const float samples[][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}, {0.71f, 0.71f}, {-0.71f, 0.71f}, {0.71f, -0.71f}, {-0.71f, -0.71f}};
        for (auto& s : samples) {
            Vec3 q = o + l * (s[0] * kPortalHW) + u * (s[1] * kPortalHH);
            // surface must exist & be the same plane & be portalable
            Trace t = col_.line(q + f * 4.f, q - f * 4.f, MASK_PORTALSHOT);
            bool good = t.fraction < 1 && dot(t.normal, f) > 0.99f && std::fabs(dot(t.end, f) - dot(o, f)) < 1.5f && surfacePortalable(t);
            // nothing sticking out in front between center and edge
            if (good) { Trace c = col_.line(o + f * 2.f, q + f * 2.f, MASK_PORTALSHOT); if (c.fraction < 1) good = false; }
            if (!good) { ok = false; push -= (l * s[0] + u * s[1]) * 6.f; }
        }
        // don't overlap the other portal on the same plane
        for (int k = 0; k < 4; k++) {   // every other placed portal (both players' pairs)
            if (k == portalBase + which || !portals[k].placed) continue;
            const Portal& po = portals[k];
            if (!(dot(po.f, f) > 0.99f && std::fabs(dot(po.o - o, f)) < 2.f)) continue;
            Vec3 d = o - po.o;
            float y = dot(d, l) / (2 * kPortalHW), z = dot(d, u) / (2 * kPortalHH);
            if (y * y + z * z < 1.f) { ok = false; Vec3 dd = normalize(l * y + u * z); if (length(dd) < 0.5f) dd = u; push += dd * 8.f; }
        }
        if (ok) return true;
        o += push;
        o -= f * (dot(o, f) - dot(f, f) * (plane.d * (dot(plane.n, f) > 0 ? 1.f : -1.f)) );
    }
    return false;
}

bool Game::firePortal(int which, Vec3 start, Vec3 dir) {
    Trace t = col_.line(start, start + dir * 16384.f, MASK_PORTALSHOT);
    auto fail = [&](const char* msg) { lastMessage = msg; messageTime = 1.5f; return false; };
    if (!sim_.hasPortalGun || !sim_.canFire[which]) return false;
    if (t.fraction >= 1 || t.side < 0) return fail("Portal shot hit nothing");
    if (!surfacePortalable(t)) return fail("Surface can't hold a portal");
    Vec3 f = t.normal;
    Vec3 u;
    if (std::fabs(f.z) < 0.7f) u = normalize(Vec3{0, 0, 1} - f * f.z);
    else { Vec3 d = dir - f * dot(dir, f); u = normalize(f.z > 0 ? d : -d); if (length(u) < 0.5f) u = {1, 0, 0}; }
    Vec3 l = cross(u, f);
    Vec3 o = t.end + f * 0.0f;
    o = o - f * (dot(o, f) - t.planeDist * (dot(t.normal, f) > 0 ? 1.f : -1.f)); // snap onto plane
    BspPlane pl{t.normal, t.planeDist, 0};
    if (!fitPortal(which, o, f, l, u, pl)) return fail("Portal doesn't fit there");
    if (sim_.blocksPortal(o, f)) return fail("Surface can't hold a portal");
    Portal& p = portals[portalBase + which];
    p.placed = true; p.o = o; p.f = f; p.l = l; p.u = u; p.open = 0;
    return true;
}

// ---------------------------------------------------------------- rendering
// All drawing goes through the RHI (Vulkan or GL). rs_ mirrors GL-style global state so the
// recursive stencil portal algorithm reads the same as a classic GL implementation.
using rhi::Compare; using rhi::StencilOp;

void Game::initRender() {
    if (!audio_) { audio_.reset(Audio::create(vfs_)); if (settings) settings->applyAudio(audio_.get()); }
    world_.initShaders();
    models_.init();
    overlays_.init();
    beams_.init();
    particles_.init(&vfs_, &ms_);
    sky_.init();
    rhi::VertexLayout L; L.stride = 20; L.count = 2;
    L.attrs[0] = {0, rhi::AttrFmt::F3, 0};
    L.attrs[1] = {1, rhi::AttrFmt::F2, 12};
    static const char* const none[8] = {};
    portalProg_ = rhi::dev().createShader("portal", "portal", L, none);
    fsProg_ = rhi::dev().createShader("fill", "fill", rhi::VertexLayout{}, none);
}

void Game::drawPortalMesh(int which, const Mat4& vp, Vec4 clip, bool tube, float r, float g, float b, float a, bool rim) {
    const Portal& p = portals[which];
    const int N = 64;
    float scale = rim ? 1.06f : 1.f;
    float open = rim ? p.open : 1.f;
    std::vector<float> v;
    auto push = [&](Vec3 q, float ex, float ey) { v.insert(v.end(), {q.x, q.y, q.z, ex, ey}); };
    Vec3 c = p.o + p.f * (rim ? 0.25f : 0.1f);
    auto ring = [&](int i, float depth) {
        float t = (float)i / N * 2 * kPi;
        float ex = std::cos(t) * scale, ey = std::sin(t) * scale;
        return std::pair<Vec3, Vec2>{c + p.l * (ex * kPortalHW * open) + p.u * (ey * kPortalHH * open) - p.f * depth, Vec2{ex, ey}};
    };
    for (int i = 0; i < N; i++) {
        auto [p0, e0] = ring(i, 0); auto [p1, e1] = ring(i + 1, 0);
        push(c, 0, 0); push(p0, e0.x, e0.y); push(p1, e1.x, e1.y);
        if (tube) {
            auto [q0, f0] = ring(i, 40); auto [q1, f1] = ring(i + 1, 40);
            push(p0, e0.x, e0.y); push(q0, f0.x, f0.y); push(q1, f1.x, f1.y);
            push(p0, e0.x, e0.y); push(q1, f1.x, f1.y); push(p1, e1.x, e1.y);
            Vec3 bc = c - p.f * 40.f;
            push(bc, 0, 0); push(q1, f1.x, f1.y); push(q0, f0.x, f0.y);
        }
    }
    auto& D = rhi::dev();
    D.setShader(portalProg_);
    rhi::PassUniforms pu = makePassUniforms(vp, clip, Vec3{}, 1.f, nullptr);
    D.setUniforms(0, &pu, sizeof pu);
    float u[8] = {r, g, b, a, rim ? 1.f : 0.f, time_, 0, 0};
    D.setUniforms(1, u, sizeof u);
    D.setState(rs_);
    D.drawTransient(v.data(), v.size() * sizeof(float), (int)(v.size() / 5));
}

void Game::fullscreen(float r, float g, float b, float a, bool farDepth) {
    auto& D = rhi::dev();
    D.setShader(fsProg_);
    float u[8] = {r, g, b, a, farDepth ? 0.99999f : -0.9999f, 0, 0, 0};
    D.setUniforms(1, u, sizeof u);
    D.setState(rs_);
    D.draw(0, 3);
}

// Renders the scene visible where stencil == level. fromPortal = portal index we're looking out of (-1 = main view).
void Game::renderLevel(const Mat4& vp, Vec3 eyeP, Vec3 f, Vec3 l, Vec3 u, Vec4 clip, int level, int fromPortal) {
    const int maxDepth = settings ? std::clamp(settings->portalDepth, 1, 8) : 4;
    auto stencil = [&](int ref, StencilOp pass) { rs_.stencilFunc = Compare::Equal; rs_.stencilRef = (uint8_t)ref; rs_.stencilPass = pass; };
    stencil(level, StencilOp::Keep);
    sky_.draw(proj_, f, l, u, rs_);
    world_.draw(vp, eyeP, clip, false, rs_);
    paintRender_.drawSurfaces(paint_, world_, vp, eyeP, clip, rs_, &dynLights_, 1.f, time_);   // gel layer on the painted world faces
    {
        float ex = 1.f;
        models_.draw(staticProps_, vp, eyeP, clip, false, ms_, ex, rs_);
        models_.draw(simInstances_, vp, eyeP, clip, false, ms_, ex, rs_);
        overlays_.draw(vp, clip, ex, rs_);
    }

    for (int i = 0; i < 4; i++) {   // portals[0..1] = player 0's pair, [2..3] = the co-op partner's pair
        if (!(portals[i & ~1].placed && portals[i | 1].placed)) continue;
        const Portal& p = portals[i];
        if (i == fromPortal) continue;                     // the exit portal is behind us
        if (dot(eyeP - p.o, p.f) <= 0.f) continue;          // back side
        Vec3 d = eyeP - p.o;
        bool near = dot(d, p.f) < 16.f && std::pow(dot(d, p.l) / kPortalHW, 2.f) + std::pow(dot(d, p.u) / kPortalHH, 2.f) < 1.3f;
        // 1) mark portal pixels: stencil level -> level+1
        rs_.colorWrite = false;
        rs_.depthWrite = false;
        stencil(level, StencilOp::Incr);
        if (near) rs_.depthTest = false;
        drawPortalMesh(i, vp, clip, near, 1, 1, 1, 1, false);
        rs_.depthTest = true;
        // 2) clear depth inside
        stencil(level + 1, StencilOp::Keep);
        rs_.depthWrite = true;
        rs_.depthFunc = Compare::Always;
        fullscreen(0, 0, 0, 0, true);
        rs_.depthFunc = Compare::LEqual;
        rs_.colorWrite = true;
        // 3) contents
        const Portal& o = portals[i ^ 1];
        if (level + 1 >= maxDepth) {
            fullscreen(p.color.x * 0.5f, p.color.y * 0.5f, p.color.z * 0.5f, 1, false);
        } else {
            Vec3 ne = portalPoint(p, o, eyeP);
            Vec3 nf = portalDir(p, o, f), nl = portalDir(p, o, l), nu = portalDir(p, o, u);
            Mat4 nvp = proj_ * Mat4::view(ne, nf, nl, nu);
            Vec4 nclip{o.f.x, o.f.y, o.f.z, dot(o.f, o.o) + 0.5f};
            // the far-depth fullscreen pass left color untouched; clear color inside to fog/sky
            fullscreen(0.05f, 0.06f, 0.07f, 1, true);
            renderLevel(nvp, ne, nf, nl, nu, nclip, level + 1, i ^ 1);
            stencil(level + 1, StencilOp::Keep);
        }
        // 4) restore: write portal plane depth and go back to level
        rs_.colorWrite = false;
        stencil(level + 1, StencilOp::Decr);
        rs_.depthFunc = Compare::Always;
        if (near) fullscreen(0, 0, 0, 0, false);
        else drawPortalMesh(i, vp, clip, false, 1, 1, 1, 1, false);
        rs_.depthFunc = Compare::LEqual;
        rs_.colorWrite = true;
        stencil(level, StencilOp::Keep);
    }

    world_.draw(vp, eyeP, clip, true, rs_);
    particles_.draw(vp, eyeP, clip, rs_);
    models_.draw(staticProps_, vp, eyeP, clip, true, ms_, 1.f, rs_);
    models_.draw(simInstances_, vp, eyeP, clip, true, ms_, 1.f, rs_);
    beams_.draw(sim_.elements(), ms_, vfs_, vp, eyeP, clip, rs_);   // lasers, light bridges, funnels
    drawNetOverlays(vp, eyeP, clip);   // co-op partner + pings (src/net/net_game.cpp)
    {   // turret laser sights + tracers (the laser beam look), gel blobs
        std::vector<BeamRenderer::Ribbon> rib;
        for (const TurretBeam& b : turrets_.beams()) rib.push_back({b.a, b.b, {b.color.x, b.color.y, b.color.z}, b.width * 2.2f, b.alpha});
        if (!rib.empty()) beams_.drawRibbons(rib, ms_, vfs_, vp, eyeP, clip, rs_);
        paintRender_.drawBlobs(paint_, vp, eyeP, f, l, u, clip, rs_, 1.f, time_);
    }

    // rims + closed portals (only one placed)
    rs_.blend = rhi::Blend::Alpha; rs_.depthWrite = false;
    rs_.depthBias = true; rs_.biasSlope = -2; rs_.biasConst = -2;
    for (int i = 0; i < 4; i++) {
        const Portal& p = portals[i];
        if (!p.placed || i == fromPortal) continue;
        const bool both = portals[i & ~1].placed && portals[i | 1].placed;
        if (!both) drawPortalMesh(i, vp, clip, false, p.color.x * 0.6f, p.color.y * 0.6f, p.color.z * 0.6f, 0.85f, false);
        drawPortalMesh(i, vp, clip, false, p.color.x, p.color.y, p.color.z, 1, true);
    }
    rs_.depthBias = false;
    rs_.depthWrite = true; rs_.blend = rhi::Blend::Off;
}

// Which model sequence an object plays and at what cycle (0..1). Doors and buttons: "open"/"close" and "down"/"up"
// (falling back to a sequence whose label contains the word; a model with only one of the pair plays it reversed),
// driven by SimObject::open so the animation matches collision. Everything else: SimObject::sequence by label or
// activity, advanced by sequenceTime; no/unknown sequence = the model's first sequence.
struct SimSeqChoice { int seq = -1; float cycle = 0; bool looping = false; float duration = 0; };
static SimSeqChoice chooseSimSequence(const GpuModel& g, const SimObject& o) {
    SimSeqChoice c;
    if (!g.anim || g.anim->sequences.empty()) return c;
    auto find = [&](const char* w) { int s = g.findSequence(w); return s >= 0 ? s : g.findSequenceContaining(w); };
    const std::string& n = o.sequence;
    bool door = o.classname == "prop_testchamber_door";
    if (door || n == "down" || n == "up") {
        const char* fwd = door ? "open" : "down"; const char* back = door ? "close" : "up";
        int sf = find(fwd), sb = find(back);
        bool wantFwd = door ? n != "close" : n == "down";
        if (door || (sf >= 0 || sb >= 0)) {
            if (wantFwd && sf >= 0) { c.seq = sf; c.cycle = door ? o.open : 0; }
            else if (!wantFwd && sb >= 0) { c.seq = sb; c.cycle = door ? 1.f - o.open : 0; }
            else if (sf >= 0) { c.seq = sf; c.cycle = door ? o.open : (wantFwd ? 0.f : 1.f); }   // only "open": play it reversed
            else if (sb >= 0) { c.seq = sb; c.cycle = door ? 1.f - o.open : (wantFwd ? 1.f : 0.f); }
            if (c.seq >= 0) {
                if (!door) {   // buttons: time-driven, reversed when only one direction exists
                    bool rev = (wantFwd && sf < 0) || (!wantFwd && sb < 0);
                    float t = sequenceCycleAt(g.anim->sequences[(size_t)c.seq], o.sequenceTime);
                    c.cycle = rev ? 1.f - t : t;
                }
                c.looping = false; c.duration = g.anim->sequences[(size_t)c.seq].duration();
                return c;
            }
        }
    }
    int s = n.empty() ? -1 : g.findSequence(n);
    if (s < 0 && !n.empty()) s = g.findSequenceContaining(n);
    if (s < 0) s = 0;
    const MdlSequence& sq = g.anim->sequences[(size_t)s];
    c.seq = s; c.looping = sq.looping(); c.duration = sq.duration();
    c.cycle = sequenceCycleAt(sq, o.sequenceTime);
    return c;
}

// Model instances for the Sim's live objects (cubes, buttons, doors...), refreshed every frame.
void Game::refreshSimInstances() {
    simInstances_.clear();
    for (const SimObject& o : sim_.objects()) {
        if (!o.visible || o.model.empty()) continue;
        GpuModel* g = models_.get(vfs_, ms_, o.model);
        if (!g->ok) continue;
        ModelInstance mi;
        mi.model = g; mi.xform = o.mat; mi.skin = o.skin;
        mi.center = o.xf.o; mi.radius = length(g->maxs - g->mins);
        mi.ambient = sampleLight(o.xf.o + Vec3{0, 0, 8});
        mi.tint = Vec3{1, 1, 1} * o.fade;
        if (PaintType pt = paint_.objectPaint(o.entity); pt != PaintType::None) mi.tint = lerp(mi.tint, paintColor(pt) * o.fade, 0.7f);   // gel coat
        mi.body = o.body;
        for (auto& bg : o.bodyGroups) mi.body = g->withBodygroup(mi.body, bg.first, bg.second);
        if (g->skinnable) { SimSeqChoice c = chooseSimSequence(*g, o); poseInstance(mi, c.seq, c.cycle); }
        simInstances_.push_back(mi);
    }
}

void Game::render(int w, int h) {
    refreshSimInstances();
    paintRender_.update(paint_);   // upload new gel texels
    post_.beginScene(w, h);
    renderScene(w, h);
    float now = time_;
    float dt = std::clamp(now - lastRenderTime_, 0.f, 0.1f);
    lastRenderTime_ = now;
    post_.endScene(dt > 0 ? dt : 1.f / 60.f, settings ? settings->exposure : 1.f, settings ? settings->bloom : true);
}

void Game::renderScene(int w, int h) {
    // the scene pass was begun (and cleared) by post_.beginScene
    if (!loaded_) return;
    rs_ = rhi::RenderState{};
    rs_.depthTest = true; rs_.depthFunc = Compare::LEqual;
    rs_.stencilTest = true;
    world_.exposure = 1.f;

    float aspect = (float)w / std::max(1, h);
    float hfov = settings ? settings->fov : 90.f;
    // Source: fov is horizontal at 4:3; derive vertical
    float vfov = 2.f * std::atan(std::tan(deg2rad(hfov) * 0.5f) * 0.75f);
    proj_ = Mat4::perspective(vfov, aspect, 3.f, 30000.f);
    Vec3 f, l, u; angleVectors(pitch, yaw, f, l, u);
    Vec3 e = eye() + viewOffset;   // viewOffset: co-op prediction-error smoothing
    Mat4 vp = proj_ * Mat4::view(e, f, l, u);
    particles_.beginFrame();
    renderLevel(vp, e, f, l, u, Vec4{0, 0, 0, -1e9f}, 0, -1);
    rs_.stencilTest = false;
}

} // namespace rf

namespace rf {

// Linear light near a point: average lightmap of the closest lit world face below it (props use this as ambient).
Vec3 Game::sampleLight(Vec3 p) const {
    // Preferred: the map's baked per-leaf ambient cubes (what the game itself uses for props and objects).
    Vec3 cube[6];
    if (tree_.ambientCube(p, cube)) {
        Vec3 side = (cube[0] + cube[1] + cube[2] + cube[3]) * 0.25f;
        Vec3 l = cube[4] * 0.35f + side * 0.5f + cube[5] * 0.15f;
        return vmax(l, Vec3{0.02f, 0.02f, 0.02f});
    }
    Trace t = col_.line(p + Vec3{0, 0, 8}, p - Vec3{0, 0, 512}, MASK_PLAYERSOLID);
    Vec3 hit = t.fraction < 1 ? t.end : p;
    Vec3 n = t.fraction < 1 ? t.normal : Vec3{0, 0, 1};
    float best = 1e30f; int bestFace = -1;
    for (int fi = 0; fi < (int)bsp_.faces.size(); fi++) {
        const BspFace& f = bsp_.faces[fi];
        if (f.plane >= bsp_.planes.size() || f.lightofs < 0) continue;
        Vec3 fn = bsp_.planes[f.plane].n; float fd = bsp_.planes[f.plane].d;
        if (f.side) { fn = -fn; fd = -fd; }
        if (dot(fn, n) < 0.7f) continue;
        float d = std::fabs(dot(fn, hit) - fd);
        if (d > 4.f) continue;
        // distance from hit to face centroid
        Vec3 c{}; int k = 0;
        for (int i = 0; i < f.numEdges; i++) {
            int e = bsp_.surfedges[f.firstEdge + i]; int ei = std::abs(e);
            c += bsp_.verts[e >= 0 ? bsp_.edges[ei][0] : bsp_.edges[ei][1]]; k++;
        }
        if (!k) continue;
        c = c / (float)k;
        float dd = length(c - hit);
        if (dd < best) { best = dd; bestFace = fi; }
    }
    Vec3 l = bestFace >= 0 ? world_.faceLight(bestFace) : Vec3{0.5f, 0.5f, 0.5f};
    // light hitting a floor is roughly what lights the prop; keep a floor so props never go black
    return vmax(l * 1.2f, Vec3{0.04f, 0.04f, 0.04f});
}

void Game::addDebugProp(const std::string& model, Vec3 o, Vec3 a, const std::string& seq, float cycle, int body, float poseParam, int skin) {
    GpuModel* g = models_.get(vfs_, ms_, model);
    if (!g->ok) return;
    ModelInstance mi; mi.model = g; mi.xform = sourceTransform(o, a); mi.ambient = sampleLight(o + Vec3{0, 0, 4});
    mi.center = o; mi.radius = length(g->maxs - g->mins);
    mi.body = body; mi.skin = skin;
    if (g->skinnable) {
        int s = seq.empty() ? 0 : g->findSequence(seq);
        if (s < 0 && !seq.empty()) s = std::atoi(seq.c_str());   // numeric index
        float pp[8] = {poseParam, poseParam, poseParam, poseParam, poseParam, poseParam, poseParam, poseParam};
        poseInstance(mi, s, cycle, pp);
    }
    staticProps_.push_back(mi);
}

void Game::buildStaticProps() {
    staticProps_.clear();
    const auto& sp = extra_.staticProps;
    int ok = 0;
    for (const StaticProp& p : sp.props) {
        if (p.model < 0 || p.model >= (int)sp.models.size()) continue;
        GpuModel* g = models_.get(vfs_, ms_, sp.models[p.model]);
        if (!g->ok) continue;
        ModelInstance mi;
        mi.model = g;
        mi.xform = sourceTransform(p.origin, p.angles, p.scale > 0 ? p.scale : 1.f);
        mi.skin = p.skin;
        Vec3 lo = (length(p.lightingOrigin) > 0.01f) ? p.lightingOrigin : p.origin + Vec3{0, 0, 4};
        mi.ambient = sampleLight(lo);
        mi.tint = {p.color[0] / 255.f, p.color[1] / 255.f, p.color[2] / 255.f};
        Vec4 c = mi.xform * Vec4{(g->mins.x + g->maxs.x) * 0.5f, (g->mins.y + g->maxs.y) * 0.5f, (g->mins.z + g->maxs.z) * 0.5f, 1};
        mi.center = {c.x, c.y, c.z};
        mi.radius = length(g->maxs - g->mins) * 0.5f * (p.scale > 0 ? p.scale : 1.f);
        staticProps_.push_back(mi);
        ok++;
    }
    RF_LOG("static props: %d / %zu drawn (%zu models)", ok, sp.props.size(), sp.models.size());
}

} // namespace rf

namespace rf {

void Game::buildChangeLevels() {
    changeLevels_.clear();
    for (auto& e : bsp_.entities) {
        if (e.get("classname") != "trigger_changelevel") continue;
        std::string mdl = e.get("model");
        if (mdl.size() < 2 || mdl[0] != '*') continue;
        int mi = std::atoi(mdl.c_str() + 1);
        if (mi <= 0 || mi >= (int)bsp_.models.size()) continue;
        Vec3 o = e.vec("origin");
        ChangeLevelTrigger t;
        t.mins = bsp_.models[mi].mins + o; t.maxs = bsp_.models[mi].maxs + o;
        t.map = e.get("map"); t.landmark = e.get("landmark");
        // spawnflag 2 = "disable touch" (only fires via input)
        t.enabled = !(std::atoi(e.get("spawnflags", "0").c_str()) & 2) && e.get("startdisabled", "0") == "0";
        if (!t.map.empty()) changeLevels_.push_back(t);
    }
    if (!changeLevels_.empty()) RF_LOG("changelevel triggers: %zu", changeLevels_.size());
}

void Game::checkChangeLevels() {
    Vec3 mn = origin + hullMins(), mx = origin + hullMaxs();
    for (auto& t : changeLevels_) {
        if (!t.enabled) continue;
        bool inside = !(mx.x < t.mins.x || mn.x > t.maxs.x || mx.y < t.mins.y || mn.y > t.maxs.y || mx.z < t.mins.z || mn.z > t.maxs.z);
        if (!inside) { t.armed = true; continue; }
        if (!t.armed) continue;   // spawned/arrived inside it: must leave first (no ping-pong between maps)
        pendingLevel = t.map;
        pendingLandmark = t.landmark;
        landmarkOffset = {};
        for (auto& e : bsp_.entities)
            if (e.get("classname") == "info_landmark" && e.get("targetname") == t.landmark) { landmarkOffset = origin - e.vec("origin"); break; }
        RF_LOG("changelevel -> %s (landmark %s)", t.map.c_str(), t.landmark.c_str());
        return;
    }
}

void Game::applyLandmark(const std::string& landmark, Vec3 offset) {
    if (landmark.empty()) return;
    for (auto& e : bsp_.entities)
        if (e.get("classname") == "info_landmark" && e.get("targetname") == landmark) {
            origin = e.vec("origin") + offset;
            for (int i = 0; i < 32 && traceHull(origin, origin).startSolid; i++) origin.z += 2;
            return;
        }
}

} // namespace rf

namespace rf {

static void putV(std::ostream& o, const char* k, Vec3 v) { o << k << ' ' << v.x << ' ' << v.y << ' ' << v.z << '\n'; }

bool Game::saveState(const std::string& path) const {
    if (!loaded_) return false;
    std::string tmp = path + ".tmp";
    {
        std::ofstream o(tmp);
        if (!o) return false;
        o.precision(9);
        o << "refract_save 1\nmap " << mapName << '\n';
        putV(o, "origin", origin); putV(o, "velocity", velocity);
        o << "angles " << pitch << ' ' << yaw << ' ' << roll << '\n';
        o << "ducked " << (ducked ? 1 : 0) << "\nnoclip " << (noclip ? 1 : 0) << "\nteleports " << teleports << '\n';
        for (int i = 0; i < 2; i++) {
            const Portal& p = portals[i];
            o << "portal " << i << ' ' << (p.placed ? 1 : 0) << ' '
              << p.o.x << ' ' << p.o.y << ' ' << p.o.z << ' ' << p.f.x << ' ' << p.f.y << ' ' << p.f.z << ' '
              << p.l.x << ' ' << p.l.y << ' ' << p.l.z << ' ' << p.u.x << ' ' << p.u.y << ' ' << p.u.z << '\n';
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) { std::filesystem::remove(path, ec); std::filesystem::rename(tmp, path, ec); }
    return !ec;
}

bool Game::readSaveMap(const std::string& path, std::string& map) {
    std::ifstream f(path); std::string k;
    if (!(f >> k) || k != "refract_save") return false;
    int ver; f >> ver;
    while (f >> k) { if (k == "map") { f >> map; return true; } std::string rest; std::getline(f, rest); }
    return false;
}

bool Game::loadState(const std::string& path) {
    std::ifstream f(path); std::string k;
    if (!loaded_ || !(f >> k) || k != "refract_save") return false;
    int ver; f >> ver;
    while (f >> k) {
        if (k == "map") { std::string m; f >> m; if (m != mapName) return false; }
        else if (k == "origin") f >> origin.x >> origin.y >> origin.z;
        else if (k == "velocity") f >> velocity.x >> velocity.y >> velocity.z;
        else if (k == "angles") f >> pitch >> yaw >> roll;
        else if (k == "ducked") { int v; f >> v; ducked = v; }
        else if (k == "noclip") { int v; f >> v; noclip = v; }
        else if (k == "teleports") f >> teleports;
        else if (k == "portal") {
            int i, placed; f >> i >> placed;
            Portal tmp;
            f >> tmp.o.x >> tmp.o.y >> tmp.o.z >> tmp.f.x >> tmp.f.y >> tmp.f.z >> tmp.l.x >> tmp.l.y >> tmp.l.z >> tmp.u.x >> tmp.u.y >> tmp.u.z;
            if (i == 0 || i == 1) {
                Portal& p = portals[i];
                p.placed = placed; p.o = tmp.o; p.f = tmp.f; p.l = tmp.l; p.u = tmp.u; p.open = placed ? 1.f : 0.f;
            }
        } else { std::string rest; std::getline(f, rest); }
    }
    onGround = false;
    return true;
}

} // namespace rf

// ---------------------------------------------------------------- particles: info_particle_system
namespace rf {

// effect_name + start_active, cpoint1..63 (named entities whose origins drive those control points), and the
// Start / Stop / StopPlayEndCap / DestroyImmediately / Kill inputs.
void Game::registerParticleEntities() {
    EntitySystem& es = sim_.ents;
    auto handleOf = [](Entity& e) { auto it = e.state.find("rf_particle"); return it == e.state.end() ? 0u : (ParticleManager::Handle)it->second; };
    auto start = [this, handleOf](EntitySystem& sys, Entity& e) {
        ParticleManager::Handle h = handleOf(e);
        if (h && particles_.alive(h)) return;
        h = particles_.spawn(e.get("effect_name"), e.origin, e.angles);
        e.state["rf_particle"] = (float)h;
        if (!h) return;
        for (int i = 1; i < 64; i++) {
            std::string t = e.get("cpoint" + std::to_string(i));
            if (t.empty()) continue;
            auto found = sys.findByName(t);
            if (!found.empty()) particles_.setControlPoint(h, i, found[0]->origin);
        }
    };
    es.onInput("info_particle_system", "start", [start](EntitySystem& sys, Entity& e, const std::string&, Entity*, Entity*) { start(sys, e); return true; });
    auto stopper = [this, handleOf](bool now) {
        return [this, handleOf, now](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
            if (ParticleManager::Handle h = handleOf(e)) { if (now) particles_.destroy(h); else particles_.stop(h); }
            return true;
        };
    };
    es.onInput("info_particle_system", "stop", stopper(false));
    es.onInput("info_particle_system", "stopplayendcap", stopper(false));
    es.onInput("info_particle_system", "destroyimmediately", stopper(true));
    es.onInput("info_particle_system", "kill", [this, handleOf](EntitySystem&, Entity& e, const std::string&, Entity*, Entity*) {
        if (ParticleManager::Handle h = handleOf(e)) particles_.stop(h);
        return false;   // the generic Kill removes the entity
    });
    for (Entity* e : es.findByClass("info_particle_system"))
        if (e->getInt("start_active", 0) != 0 && !e->get("effect_name").empty()) start(es, *e);
}

} // namespace rf
