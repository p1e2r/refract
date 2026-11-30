// Refract gels: paint atlas, splats, info_paint_sprayer blobs, painted objects. Clean-room (MIT).
#include "game/paint/paint.h"
#include "game/game.h"
#include "core/log.h"
#include "core/vfs.h"
#include "formats/keyvalues.h"
#include "render/materials.h"
#include "render/world.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace rf {

namespace {
std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
int channelOf(PaintType t) {
    switch (t) { case PaintType::Bounce: return 0; case PaintType::Speed: return 1; case PaintType::Portal: return 2; default: return -1; }
}
PaintType typeOfChannel(int c) {
    static const PaintType t[3] = {PaintType::Bounce, PaintType::Speed, PaintType::Portal};
    return c >= 0 && c < 3 ? t[c] : PaintType::None;
}
uint32_t hash32(uint32_t x) { x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16; return x; }
constexpr float kPortalHW = 32.f, kPortalHH = 56.f;
constexpr uint32_t kBlobMask = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_MOVEABLE;
constexpr uint32_t kContentsWater = 0x20;   // water brushes wash gel away
}

const char* paintTypeName(PaintType t) {
    switch (t) {
        case PaintType::Bounce: return "bounce"; case PaintType::Speed: return "speed"; case PaintType::Portal: return "portal";
        case PaintType::Erase: return "erase"; default: return "none";
    }
}
PaintType paintTypeFromKey(int v) {
    switch (v) { case 0: return PaintType::Bounce; case 2: return PaintType::Speed; case 3: return PaintType::Portal;
                 case 4: return PaintType::Erase; default: return PaintType::None; }
}
Vec3 paintColor(PaintType t) {
    switch (t) {
        case PaintType::Bounce: return {0.02f, 0.45f, 1.0f};
        case PaintType::Speed: return {1.0f, 0.42f, 0.02f};
        case PaintType::Portal: return {0.86f, 0.86f, 0.86f};
        case PaintType::Erase: return {0.55f, 0.75f, 0.85f};
        default: return {1, 1, 1};
    }
}

float PaintSystem::rnd() { rng_ = hash32(rng_ + 0x6D2B79F5u); return (rng_ & 0xFFFFFF) / 16777216.f; }

// ------------------------------------------------------------------ material rules
// Not paintable: nodraw/tools, sky, translucent/water/additive, and materials that opt out with "$paintable" "0" or
// "%nopaint" "1" (also checked in a Patch material's include). Black (%noportal) panels ARE paintable.
bool PaintSystem::paintableMaterial(const std::string& name, MaterialSystem& ms, Vfs& vfs) {
    std::string key = lower(name);
    auto it = matPaintable_.find(key);
    if (it != matPaintable_.end()) return it->second;
    bool ok = true;
    Material* m = ms.get(name);
    if (m->noDraw || m->sky || m->translucent || m->water || m->additive || key.rfind("tools/", 0) == 0) ok = false;
    std::string path = "materials/" + key + ".vmt";
    for (int depth = 0; ok && depth < 3; depth++) {
        auto txt = vfs.readText(path);
        if (!txt) break;
        KV root = parseKeyValues(*txt);
        if (root.children.empty()) break;
        const KV& sh = root.children[0];
        auto optOut = [](const KV& b) {
            std::string p = b.get("$paintable", "1"), np = b.get("%nopaint", b.get("$nopaint", "0"));
            return p == "0" || (np != "0" && !np.empty());
        };
        if (optOut(sh)) { ok = false; break; }
        bool patched = false;
        for (const KV& c : sh.children) if (c.isBlock && (lower(c.key) == "replace" || lower(c.key) == "insert") && optOut(c)) { ok = false; patched = true; }
        if (patched || lower(sh.key) != "patch") break;
        std::string inc = lower(sh.get("include"));
        if (inc.empty()) break;
        path = inc;
    }
    matPaintable_[key] = ok;
    return ok;
}

// ------------------------------------------------------------------ load
void PaintSystem::unload() {
    enabled_ = false; atlas_.clear(); faces_.clear(); facePainted_.clear(); faceIndex_.clear(); grid_.clear();
    blobs_.clear(); sprayers_.clear(); objPaint_.clear(); objTrack_.clear(); matPaintable_.clear();
    dirty_ = false; aw_ = ah_ = 0; ents_ = nullptr; bounceCool_ = 0; playerBounces = 0; lastBounceSpeed = 0;
    splats = blobsSpawned = blobsTeleported = blobsFizzled = blobsWashed = 0;
    version_++;
}

void PaintSystem::load(const Bsp& bsp, const WorldRenderer& world, MaterialSystem& ms, Vfs& vfs, EntitySystem& ents) {
    unload();
    ents_ = &ents;
    std::string pim = bsp.entities.empty() ? std::string() : bsp.entities[0].get("paintinmap");
    const char* env = std::getenv("REFRACT_PAINT");
    enabled_ = pim == "1" || (env && std::string(env) == "1");

    // ---- sprayers (always: blobs still fly and paint objects in maps without paint maps)
    for (Entity& e : ents.all()) {
        if (e.classname != "info_paint_sprayer") continue;
        PaintSprayer s;
        s.entity = e.id; s.name = e.targetname;
        Xf x = Xf::fromAngles(e.origin, e.angles);
        { Vec3 o; if (std::sscanf(e.get("origin").c_str(), "%f %f %f", &o.x, &o.y, &o.z) == 3) x.o = o;
          Vec3 a; if (std::sscanf(e.get("angles").c_str(), "%f %f %f", &a.x, &a.y, &a.z) == 3) x = Xf::fromAngles(x.o, a); }
        s.o = x.o; s.f = x.ax[0]; s.l = x.ax[1]; s.u = x.ax[2];
        s.type = paintTypeFromKey(e.getInt("paint_type", e.getInt("painttype", 0)));
        s.rate = e.getFloat("blobs_per_second", 20.f);
        s.minSpeed = e.getFloat("min_speed", 100.f);
        s.maxSpeed = std::max(s.minSpeed, e.getFloat("max_speed", s.minSpeed));
        s.spreadRadius = e.getFloat("blob_spread_radius", 0.f);
        s.spreadAngle = e.getFloat("blob_spread_angle", 8.f);
        s.maxBlobs = std::max(1, e.getInt("maxblobcount", 250));
        s.active = e.getInt("start_active", 0) != 0;
        s.drawOnly = e.getInt("draw_only", 0) != 0;
        s.silent = e.getInt("silent", 0) != 0;
        sprayers_.push_back(s);
    }
    auto sprayerOf = [this](Entity& e) -> PaintSprayer* { for (auto& s : sprayers_) if (s.entity == e.id) return &s; return nullptr; };
    auto on = [&](const char* in, std::function<void(PaintSprayer&, const std::string&)> fn) {
        ents.onInput("info_paint_sprayer", in, [=](EntitySystem&, Entity& e, const std::string& p, Entity*, Entity*) {
            if (PaintSprayer* s = sprayerOf(e)) fn(*s, p); return true; });
    };
    on("start", [](PaintSprayer& s, const std::string&) { s.active = true; });
    on("startpaint", [](PaintSprayer& s, const std::string&) { s.active = true; });
    on("stop", [](PaintSprayer& s, const std::string&) { s.active = false; });
    on("stoppaint", [](PaintSprayer& s, const std::string&) { s.active = false; });
    on("toggle", [](PaintSprayer& s, const std::string&) { s.active = !s.active; });
    on("changepainttype", [](PaintSprayer& s, const std::string& p) { s.type = paintTypeFromKey(std::atoi(p.c_str())); });

    // ---- atlas parallel to the lightmap atlas
    int W = world.lmAtlasW(), H = world.lmAtlasH();
    const auto& lms = world.faceLightmaps();
    if (!enabled_ || W <= 0 || H <= 0 || lms.size() != bsp.faces.size() || bsp.models.empty()) {
        if (!sprayers_.empty() || pim == "1") RF_LOG("paint: %zu sprayers, paint maps %s", sprayers_.size(), enabled_ ? "unavailable" : "off (no paintinmap)");
        enabled_ = false;
        return;
    }
    scale_ = (size_t)W * H <= (size_t)2048 * 2048 ? 2 : 1;
    if (const char* sc = std::getenv("REFRACT_PAINT_SCALE")) scale_ = std::clamp(std::atoi(sc), 1, 4);
    aw_ = W * scale_; ah_ = H * scale_;
    atlas_.assign((size_t)aw_ * ah_ * 4, 0);
    faceIndex_.assign(bsp.faces.size(), -1);
    const BspModel& m0 = bsp.models[0];
    int skipped = 0;
    for (int fi = m0.firstFace; fi < m0.firstFace + m0.numFaces && fi < (int)bsp.faces.size(); fi++) {
        const BspFace& f = bsp.faces[fi];
        const WorldRenderer::FaceLm& lm = lms[fi];
        if (lm.x < 0 || f.dispinfo >= 0 || f.texinfo < 0 || f.texinfo >= (int)bsp.texinfo.size() || f.plane >= bsp.planes.size()) continue;
        const BspTexInfo& ti = bsp.texinfo[f.texinfo];
        if (ti.flags & (SURF_NODRAW | SURF_SKY | SURF_SKY2D | SURF_TRANS | SURF_TRIGGER | SURF_HINT | SURF_SKIP | SURF_WARP)) continue;
        if (!paintableMaterial(bsp.texName(f.texinfo), ms, vfs)) { skipped++; continue; }
        PaintFace pf;
        pf.face = fi; pf.lmX = lm.x; pf.lmY = lm.y;
        pf.n = bsp.planes[f.plane].n; pf.d = bsp.planes[f.plane].d;
        if (f.side) { pf.n = -pf.n; pf.d = -pf.d; }
        // luxel (s,t) -> world: solve [S;T;N] P = (s + lmMins - S.w, t + lmMins - T.w, d)
        Vec3 S{ti.lv[0][0], ti.lv[0][1], ti.lv[0][2]}, T{ti.lv[1][0], ti.lv[1][1], ti.lv[1][2]}, N = pf.n;
        float det = dot(S, cross(T, N));
        if (std::fabs(det) < 1e-9f) continue;
        Vec3 c0 = cross(T, N) / det, c1 = cross(N, S) / det, c2 = cross(S, T) / det;   // columns of the inverse
        auto solve = [&](float a, float b, float c) { return c0 * a + c1 * b + c2 * c; };
        Vec3 base = solve(f.lmMins[0] - ti.lv[0][3], f.lmMins[1] - ti.lv[1][3], pf.d);
        Vec3 A = c0, B = c1;   // per luxel
        pf.rx = (lm.x - 1) * scale_; pf.ry = (lm.y - 1) * scale_;
        pf.rw = (lm.w + 2) * scale_; pf.rh = (lm.h + 2) * scale_;
        float s0 = (pf.rx + 0.5f) / scale_ - lm.x - 0.5f, t0 = (pf.ry + 0.5f) / scale_ - lm.y - 0.5f;
        pf.p0 = base + A * s0 + B * t0; pf.ds = A / (float)scale_; pf.dt = B / (float)scale_;
        float a = dot(pf.ds, pf.ds), b = dot(pf.ds, pf.dt), d = dot(pf.dt, pf.dt), gd = a * d - b * b;
        if (std::fabs(gd) < 1e-12f) continue;
        pf.inv[0] = d / gd; pf.inv[1] = -b / gd; pf.inv[2] = -b / gd; pf.inv[3] = a / gd;
        Vec3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (int i = 0; i < f.numEdges; i++) {
            int e = bsp.surfedges[f.firstEdge + i]; int ei = std::abs(e);
            Vec3 v = bsp.verts[e >= 0 ? bsp.edges[ei][0] : bsp.edges[ei][1]];
            mn = vmin(mn, v); mx = vmax(mx, v);
        }
        pf.mins = mn - Vec3{1, 1, 1}; pf.maxs = mx + Vec3{1, 1, 1};
        faceIndex_[fi] = (int)faces_.size();
        faces_.push_back(pf);
    }
    facePainted_.assign(faces_.size(), 0);
    // grid broadphase
    if (!faces_.empty()) {
        Vec3 mn{1e30f, 1e30f, 1e30f}, mx{-1e30f, -1e30f, -1e30f};
        for (auto& f : faces_) { mn = vmin(mn, f.mins); mx = vmax(mx, f.maxs); }
        gmin_ = mn - Vec3{64, 64, 64};
        Vec3 size = mx - gmin_ + Vec3{64, 64, 64};
        cell_ = 128.f;
        while ((size_t)(size.x / cell_ + 1) * (size_t)(size.y / cell_ + 1) * (size_t)(size.z / cell_ + 1) > 400000) cell_ *= 2;
        gx_ = (int)(size.x / cell_) + 1; gy_ = (int)(size.y / cell_) + 1; gz_ = (int)(size.z / cell_) + 1;
        grid_.assign((size_t)gx_ * gy_ * gz_, {});
        for (int i = 0; i < (int)faces_.size(); i++) {
            int a[3], b[3]; cellRange(faces_[i].mins, faces_[i].maxs, a, b);
            for (int z = a[2]; z <= b[2]; z++) for (int y = a[1]; y <= b[1]; y++) for (int x = a[0]; x <= b[0]; x++)
                grid_[((size_t)z * gy_ + y) * gx_ + x].push_back(i);
        }
    }
    version_++;
    RF_LOG("paint: atlas %dx%d (x%d of the lightmap atlas), %zu paintable faces (%d unpaintable materials), %zu sprayers",
           aw_, ah_, scale_, faces_.size(), skipped, sprayers_.size());
}

void PaintSystem::cellRange(Vec3 mn, Vec3 mx, int c0[3], int c1[3]) const {
    const int dims[3] = {gx_, gy_, gz_};
    for (int k = 0; k < 3; k++) {
        c0[k] = std::clamp((int)std::floor((mn[k] - gmin_[k]) / cell_), 0, dims[k] - 1);
        c1[k] = std::clamp((int)std::floor((mx[k] - gmin_[k]) / cell_), 0, dims[k] - 1);
    }
}

bool PaintSystem::texelOf(const PaintFace& f, Vec3 p, float& x, float& y) const {
    Vec3 q = p - f.p0;
    float a = dot(q, f.ds), b = dot(q, f.dt);
    x = f.inv[0] * a + f.inv[1] * b;
    y = f.inv[2] * a + f.inv[3] * b;
    return x > -0.5f && y > -0.5f && x < f.rw - 0.5f && y < f.rh - 0.5f;
}

void PaintSystem::markDirty(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    if (!dirty_) { dx0_ = x; dy0_ = y; dx1_ = x + w; dy1_ = y + h; dirty_ = true; }
    else { dx0_ = std::min(dx0_, x); dy0_ = std::min(dy0_, y); dx1_ = std::max(dx1_, x + w); dy1_ = std::max(dy1_, y + h); }
    version_++;
}

bool PaintSystem::takeDirty(int& x, int& y, int& w, int& h) {
    if (!dirty_) { w = h = 0; return false; }
    x = dx0_; y = dy0_; w = dx1_ - dx0_; h = dy1_ - dy0_;
    dirty_ = false;
    return true;
}

void PaintSystem::clearAll() {
    if (atlas_.empty()) return;
    std::fill(atlas_.begin(), atlas_.end(), 0);
    markDirty(0, 0, aw_, ah_);
}

// ------------------------------------------------------------------ splat / query
int PaintSystem::splat(Vec3 p, Vec3 n, float r, PaintType t, uint32_t seed) {
    if (!enabled_ || faces_.empty() || r <= 0 || t == PaintType::None) return 0;
    if (t == PaintType::Erase) erasedThisTick_ = true;
    int a[3], b[3]; cellRange(p - Vec3{r, r, r}, p + Vec3{r, r, r}, a, b);
    std::vector<int> cand;
    for (int z = a[2]; z <= b[2]; z++) for (int y = a[1]; y <= b[1]; y++) for (int x = a[0]; x <= b[0]; x++)
        for (int fi : grid_[((size_t)z * gy_ + y) * gx_ + x]) cand.push_back(fi);
    std::sort(cand.begin(), cand.end()); cand.erase(std::unique(cand.begin(), cand.end()), cand.end());
    const int ch = channelOf(t);
    const float ph = (hash32(seed) & 1023) / 1023.f * 6.2831853f, ph2 = (hash32(seed * 7 + 3) & 1023) / 1023.f * 6.2831853f;
    int changed = 0;
    for (int fi : cand) {
        PaintFace& f = faces_[fi];
        float dp = dot(f.n, p) - f.d;
        if (dp < -2.f || dp > r) continue;                     // behind the face / too far in front
        if (dot(f.n, n) < -0.5f) continue;
        if (p.x + r < f.mins.x || p.x - r > f.maxs.x || p.y + r < f.mins.y || p.y - r > f.maxs.y || p.z + r < f.mins.z || p.z - r > f.maxs.z) continue;
        float cx, cy; texelOf(f, p - f.n * dp, cx, cy);
        float lx = length(f.ds), ly = length(f.dt);
        int rx = (int)std::ceil(r / std::max(lx, 1e-3f)) + 1, ry = (int)std::ceil(r / std::max(ly, 1e-3f)) + 1;
        int x0 = std::max(0, (int)cx - rx), x1 = std::min(f.rw - 1, (int)cx + rx);
        int y0 = std::max(0, (int)cy - ry), y1 = std::min(f.rh - 1, (int)cy + ry);
        if (x0 > x1 || y0 > y1) continue;
        Vec3 tu = normalize(f.ds), tv = normalize(cross(f.n, tu));
        bool any = false;
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) {
            Vec3 w = f.p0 + f.ds * (float)x + f.dt * (float)y;
            Vec3 d = w - p;
            float dist = length(d);
            float ang = std::atan2(dot(d, tv), dot(d, tu));
            float rr = r * (0.86f + 0.09f * std::sin(ang * 3.f + ph) + 0.05f * std::sin(ang * 7.f + ph2));
            float cov = std::clamp((rr - dist) / (rr * 0.35f), 0.f, 1.f);
            if (cov <= 0) continue;
            uint8_t c = (uint8_t)std::lround(cov * 255.f);
            uint8_t* px = &atlas_[(((size_t)(f.ry + y)) * aw_ + f.rx + x) * 4];
            bool mod = false;
            for (int k = 0; k < 3; k++) {
                uint8_t nv = (k == ch) ? std::max(px[k], c) : std::min<uint8_t>(px[k], (uint8_t)(255 - c));
                if (nv != px[k]) { px[k] = nv; mod = true; }
            }
            if (mod) { changed++; any = true; }
        }
        if (any) { markDirty(f.rx + x0, f.ry + y0, x1 - x0 + 1, y1 - y0 + 1); if (ch >= 0) facePainted_[fi] = 1; }
    }
    splats++;
    return changed;
}

int PaintSystem::faceAt(Vec3 p, Vec3 n, float tol, std::vector<int>& out) const {
    out.clear();
    if (!enabled_ || faces_.empty()) return 0;
    int a[3], b[3]; cellRange(p, p, a, b);
    for (int fi : grid_[((size_t)a[2] * gy_ + a[1]) * gx_ + a[0]]) {
        const PaintFace& f = faces_[fi];
        if (dot(f.n, n) < 0.7f || std::fabs(dot(f.n, p) - f.d) > tol) continue;
        if (p.x < f.mins.x - tol || p.x > f.maxs.x + tol || p.y < f.mins.y - tol || p.y > f.maxs.y + tol || p.z < f.mins.z - tol || p.z > f.maxs.z + tol) continue;
        out.push_back(fi);
    }
    (void)b;
    return (int)out.size();
}

float PaintSystem::coverage(Vec3 p, Vec3 n, PaintType t, float tol) const {
    int ch = channelOf(t);
    if (ch < 0) return 0;
    std::vector<int> fs; faceAt(p, n, tol, fs);
    float best = 0;
    for (int fi : fs) {
        const PaintFace& f = faces_[fi];
        float x, y;
        if (!texelOf(f, p, x, y)) continue;
        // bilinear, like the GPU sampler
        x = std::clamp(x, 0.f, (float)f.rw - 1.001f); y = std::clamp(y, 0.f, (float)f.rh - 1.001f);
        int ix = (int)x, iy = (int)y; float fx = x - ix, fy = y - iy;
        auto px = [&](int xx, int yy) { return atlas_[(((size_t)(f.ry + std::min(yy, f.rh - 1))) * aw_ + f.rx + std::min(xx, f.rw - 1)) * 4 + ch] / 255.f; };
        float v = (px(ix, iy) * (1 - fx) + px(ix + 1, iy) * fx) * (1 - fy) + (px(ix, iy + 1) * (1 - fx) + px(ix + 1, iy + 1) * fx) * fy;
        best = std::max(best, v);
    }
    return best;
}

PaintType PaintSystem::at(Vec3 p, Vec3 n, float tol) const {
    PaintType best = PaintType::None; float bv = 0.5f;
    for (int c = 0; c < 3; c++) {
        float v = coverage(p, n, typeOfChannel(c), tol);
        if (v >= bv) { bv = v; best = typeOfChannel(c); }
    }
    return best;
}

// ------------------------------------------------------------------ objects
PaintType PaintSystem::objectPaint(int e) const { auto it = objPaint_.find(e); return it == objPaint_.end() ? PaintType::None : it->second; }
void PaintSystem::paintObject(int e, PaintType t) {
    if (t == PaintType::Erase || t == PaintType::None) objPaint_.erase(e); else objPaint_[e] = t;
    version_++;
}

PaintSprayer* PaintSystem::sprayer(const std::string& name) {
    for (auto& s : sprayers_) if (lower(s.name) == lower(name)) return &s;
    return nullptr;
}

// Cubes and other physics objects: a coat of gel (a blob hit) or the gel on the surface they are about to touch changes
// the body's friction / restitution (Physics::setSurface), so painted cubes bounce or slide like the player does.
void PaintSystem::updateObjects(float dt, Game& g) {
    Sim& sim = g.sim();
    Physics* ph = sim.physics();
    if (!ph) return;
    for (const SimObject& o : sim.objects()) {
        int body = o.dynamic ? sim.objectBody(o.entity) : -1;
        if (body < 0) { objTrack_.erase(o.entity); continue; }
        if (o.fade < 1.f || !o.visible) { if (objPaint_.count(o.entity)) paintObject(o.entity, PaintType::Erase); continue; }
        if (o.carried) continue;
        ObjTrack& tr = objTrack_[o.entity];
        Vec3 v = ph->velocity(body), c = ph->center(body);
        float ext = std::max(o.halfExtents.x, std::max(o.halfExtents.y, o.halfExtents.z));
        if (objPaint_.count(o.entity) && g.collision().line(c, c, kContentsWater).startSolid) paintObject(o.entity, PaintType::Erase);   // washed
        PaintType fx = objectPaint(o.entity);
        bool resting = false;
        if (fx == PaintType::None && enabled_) {
            // surface it is about to touch: along its velocity, and straight down (resting)
            Vec3 dirs[2] = {Vec3{0, 0, -1}, length(v) > 20.f ? normalize(v) : Vec3{0, 0, -1}};
            for (int k = 0; k < 2 && fx == PaintType::None; k++) {
                float reach = ext + 6.f + length(v) * dt * 3.f;
                Trace t = g.collision().line(c, c + dirs[k] * reach, kBlobMask);
                if (t.fraction >= 1.f) continue;
                PaintType s = at(t.end, t.normal, 4.f);
                if (s == PaintType::Bounce || s == PaintType::Speed) { fx = s; resting = k == 0 && length(v) < 40.f && t.normal.z > 0.7f; }
            }
        }
        if (fx != tr.fx || !tr.valid) {
            if (fx == PaintType::Speed) ph->setSurface(body, tune.cubeSlideFriction, 0.05f);
            else if (fx == PaintType::Bounce) ph->setSurface(body, 0.6f, tune.cubeBounceRestitution);
            else ph->setSurface(body, 0.8f, 0.05f);
            tr.fx = fx; tr.valid = true;
        }
        // a cube resting on repulsion gel keeps hopping (minimum bounce)
        if (resting && fx == PaintType::Bounce) { ph->setVelocity(body, Vec3{v.x, v.y, tune.bounceMinSpeed * 0.7f}, ph->angularVelocity(body)); ph->wake(body); }
    }
}

// ------------------------------------------------------------------ blobs
void PaintSystem::emit(float dt, Game& g) {
    (void)g;
    for (int si = 0; si < (int)sprayers_.size(); si++) {
        PaintSprayer& s = sprayers_[si];
        if (ents_) if (Entity* e = ents_->byId(s.entity)) if (e->removed) s.active = false;
        if (!s.active || s.type == PaintType::None) { s.acc = 0; continue; }
        s.acc += s.rate * dt;
        while (s.acc >= 1.f) {
            s.acc -= 1.f;
            if (s.alive >= s.maxBlobs) { s.acc = 0; break; }
            PaintBlob b;
            float a = deg2rad(s.spreadAngle) * std::sqrt(rnd()), az = rnd() * 6.2831853f;
            Vec3 dir = normalize(s.f * std::cos(a) + (s.l * std::cos(az) + s.u * std::sin(az)) * std::sin(a));
            float rr = s.spreadRadius * std::sqrt(rnd()), ra = rnd() * 6.2831853f;
            b.p = s.o + (s.l * std::cos(ra) + s.u * std::sin(ra)) * rr;
            b.v = dir * (s.minSpeed + (s.maxSpeed - s.minSpeed) * rnd());
            b.radius = 3.f + rnd() * 4.f;
            b.splat = tune.splatRadiusMin + (tune.splatRadiusMax - tune.splatRadiusMin) * rnd();
            b.type = s.type; b.sprayer = si; b.drawOnly = s.drawOnly;
            blobs_.push_back(b);
            s.alive++; blobsSpawned++;
        }
    }
}

void PaintSystem::stepBlobs(float dt, Game& g) {
    Sim& sim = g.sim();
    const Portal* P = g.portals;
    bool linked = P[0].placed && P[1].placed;
    std::vector<PaintBlob> keep;
    keep.reserve(blobs_.size());
    auto release = [&](const PaintBlob& b) { if (b.sprayer >= 0 && b.sprayer < (int)sprayers_.size()) sprayers_[b.sprayer].alive--; };
    for (PaintBlob b : blobs_) {
        b.life += dt;
        if (b.life > 12.f || b.p.z < -20000.f) { release(b); continue; }
        b.v.z -= tune.blobGravity * dt;
        Vec3 np = b.p + b.v * dt;
        // water washes gel away
        { Trace wt = g.collision().line(b.p, np, kContentsWater); if (wt.fraction < 1.f || wt.startSolid) { blobsWashed++; release(b); continue; } }
        // fizzlers clean blobs
        bool dead = false;
        for (const SimFizzler& f : sim.fizzlers()) {
            if (!f.enabled) continue;
            if (np.x >= f.mins.x && np.x <= f.maxs.x && np.y >= f.mins.y && np.y <= f.maxs.y && np.z >= f.mins.z && np.z <= f.maxs.z) { dead = true; break; }
        }
        if (dead) { blobsFizzled++; release(b); continue; }
        // linked portals: pass through
        if (linked && b.portalCooldown <= 0) {
            bool moved = false;
            for (int i = 0; i < 2 && !moved; i++) {
                const Portal& a = P[i]; const Portal& o = P[1 - i];
                float d0 = dot(b.p - a.o, a.f), d1 = dot(np - a.o, a.f);
                if (!(d0 >= 0 && d1 < 0)) continue;
                Vec3 hit = lerp(b.p, np, d0 / (d0 - d1));
                float y = dot(hit - a.o, a.l) / kPortalHW, z = dot(hit - a.o, a.u) / kPortalHH;
                if (y * y + z * z > 1.f) continue;
                auto xp = [&](Vec3 q) { Vec3 d = q - a.o; return o.o + o.f * (-dot(d, a.f)) + o.l * (-dot(d, a.l)) + o.u * dot(d, a.u); };
                auto xd = [&](Vec3 d) { return o.f * (-dot(d, a.f)) + o.l * (-dot(d, a.l)) + o.u * dot(d, a.u); };
                b.p = xp(np) + o.f * 1.f; b.v = xd(b.v);
                b.portalCooldown = 2;
                blobsTeleported++;
                moved = true;
            }
            if (moved) { keep.push_back(b); continue; }
        }
        if (b.portalCooldown > 0) b.portalCooldown--;
        Trace t = g.collision().line(b.p, np, kBlobMask);
        Trace m = sim.trace(b.p, np, {}, {}, kBlobMask, -1);
        if (m.fraction < t.fraction && !m.allSolid) {
            int oi = -1000 - m.brush;
            if (m.brush <= -1000 && oi >= 0 && oi < (int)sim.objects().size()) {
                const SimObject& o = sim.objects()[oi];
                if (!b.drawOnly && o.dynamic) paintObject(o.entity, b.type);
            }
            release(b); continue;
        }
        if (t.fraction < 1.f || t.startSolid) {
            if (!b.drawOnly) splat(t.end, t.normal, b.splat, b.type, hash32((uint32_t)blobsSpawned * 2654435761u + (uint32_t)keep.size()));
            release(b); continue;
        }
        b.p = np;
        keep.push_back(b);
    }
    blobs_.swap(keep);
}

void PaintSystem::tick(float dt, Game& g) {
    emit(dt, g);
    stepBlobs(dt, g);
    updateObjects(dt, g);
    if (erasedThisTick_) { erasedThisTick_ = false; g.paintCheckPortals(); }   // cleansing gel / water may have removed a portal's surface
}

// ------------------------------------------------------------------ player
// Gel under the feet: probe the floor plane under the player and sample the centre and four hull points.
PaintType PaintSystem::footPaint(Game& g) const {
    if (!enabled_) return PaintType::None;
    Trace t = g.collision().line(g.origin + Vec3{0, 0, 2}, g.origin - Vec3{0, 0, 4}, MASK_PLAYERSOLID);
    if (t.fraction >= 1.f || t.normal.z < 0.7f) return PaintType::None;
    int score[3] = {0, 0, 0};
    const float off[5][2] = {{0, 0}, {12, 12}, {-12, 12}, {12, -12}, {-12, -12}};
    for (int i = 0; i < 5; i++) {
        Vec3 d{off[i][0], off[i][1], 0};
        Vec3 p = t.end + d - t.normal * dot(d, t.normal);
        PaintType pt = at(p, t.normal, 3.f);
        int ch = channelOf(pt);
        if (ch >= 0) score[ch] += i == 0 ? 2 : 1;
    }
    int best = -1, bs = 1;
    for (int c = 0; c < 3; c++) if (score[c] > bs) { bs = score[c]; best = c; }
    return best >= 0 ? typeOfChannel(best) : PaintType::None;
}

PaintMoveFx PaintSystem::groundEffects(Game& g) const {
    PaintMoveFx fx;
    if (!enabled_ || !g.onGround) return fx;
    fx.floor = footPaint(g);
    if (fx.floor == PaintType::Speed) { fx.friction = tune.speedFriction; fx.accel = tune.speedAccel; fx.speed = tune.speedMax / 175.f; }
    return fx;
}

void PaintSystem::afterMove(Game& g, Vec3 v0, bool jumpHeld, bool duckHeld, float dt) {
    bounceCool_ = std::max(0.f, bounceCool_ - dt);
    if (!enabled_ || g.noclip || bounceCool_ > 0.f) return;
    // floor: standing on / landing on repulsion gel launches you (crouch to stay put)
    if (g.onGround && !duckHeld && footPaint(g) == PaintType::Bounce) {
        float sp = std::max(tune.bounceMinSpeed, std::max(0.f, -v0.z) * tune.bounceRestitution);
        if (jumpHeld) sp = std::max(sp, tune.bounceJumpSpeed);
        sp = std::min(sp, tune.bounceMaxSpeed);
        g.velocity.z = sp; g.onGround = false;
        playerBounces++; lastBounceSpeed = sp; bounceCool_ = 0.12f;
        return;
    }
    // walls: hitting a repulsion wall reflects the horizontal velocity (with a minimum kick) and pops you up
    Vec3 vh{v0.x, v0.y, 0};
    float sp = length(vh);
    if (sp < tune.wallBounceMinImpact) return;
    Vec3 dir = vh / sp;
    Vec3 c = g.origin + Vec3{0, 0, g.ducked ? 18.f : 36.f};
    Trace t = g.collision().line(c, c + dir * 26.f, MASK_PLAYERSOLID);
    if (t.fraction >= 1.f || std::fabs(t.normal.z) > 0.3f) return;
    Vec3 n = normalize(Vec3{t.normal.x, t.normal.y, 0});
    float vin = -dot(vh, n), after = -(g.velocity.x * n.x + g.velocity.y * n.y);
    if (vin < tune.wallBounceMinImpact || after > vin * 0.6f) return;   // not an impact
    if (at(t.end, t.normal, 3.f) != PaintType::Bounce) return;
    Vec3 tang = vh + n * vin;
    float out = std::max(vin, tune.wallBounceMin);
    g.velocity.x = tang.x + n.x * out; g.velocity.y = tang.y + n.y * out;
    g.velocity.z = std::max(g.velocity.z, tune.wallBounceUp);
    g.onGround = false;
    playerBounces++; lastBounceSpeed = out; bounceCool_ = 0.15f;
}

} // namespace rf
