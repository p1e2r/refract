#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include "render/world.h"
#include "render/gl.h"
#include "core/log.h"
#include "formats/vtf.h"
#include "render/lights.h"
#include <cmath>
#include <map>
#include <cstring>

namespace rf {

static const char* kWorldVS = R"(
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec2 aLM;
layout(location=3) in vec3 aN; layout(location=4) in float aAlpha; layout(location=5) in float aCube;
uniform mat4 uVP;
out vec2 vUV; out vec2 vLM; out vec3 vN; out float vA; out vec3 vW; flat out float vCube;
void main(){ vUV=aUV; vLM=aLM; vN=aN; vA=aAlpha; vW=aPos; vCube=aCube; gl_Position=uVP*vec4(aPos,1.0); }
)";
static const char* kWorldFS = R"(
in vec2 vUV; in vec2 vLM; in vec3 vN; in float vA; in vec3 vW; flat in float vCube;
uniform samplerCubeArray tEnv; uniform vec3 uEye; uniform vec3 uEnvTint;
uniform sampler2D tBase; uniform sampler2D tBase2; uniform sampler2D tLM; uniform sampler2D tLM1; uniform sampler2D tLM2; uniform sampler2D tLM3; uniform sampler2D tBump;
uniform vec4 uClip; uniform vec3 uColor; uniform float uAlpha; uniform int uFlags; uniform float uExposure;
out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec4 b = texture(tBase, vUV);
  if ((uFlags & 2) != 0) b = mix(b, texture(tBase2, vUV), clamp(vA, 0.0, 1.0));
  if ((uFlags & 4) != 0 && b.a < 0.5) discard;
  vec3 lin = pow(b.rgb, vec3(2.2)) * uColor;
  vec3 light;
  if ((uFlags & 1) != 0) light = vec3(1.0);
  else if ((uFlags & 8) != 0) {
    // bumped lightmaps: three lightmaps along a fixed tangent-space basis, weighted by the normal map
    vec3 n = normalize(texture(tBump, vUV).xyz * 2.0 - 1.0);
    const vec3 B0 = vec3(0.81649658, 0.0, 0.57735027);
    const vec3 B1 = vec3(-0.40824829, 0.70710678, 0.57735027);
    const vec3 B2 = vec3(-0.40824829, -0.70710678, 0.57735027);
    vec3 w = vec3(max(dot(n, B0), 0.0), max(dot(n, B1), 0.0), max(dot(n, B2), 0.0));
    w *= w;
    float ws = max(w.x + w.y + w.z, 1e-4);
    light = (texture(tLM1, vLM).rgb * w.x + texture(tLM2, vLM).rgb * w.y + texture(tLM3, vLM).rgb * w.z) / ws;
  } else light = texture(tLM, vLM).rgb;
  if ((uFlags & 1) == 0) light += dynamicLight(vW, normalize(vN));
  vec3 c = lin * light * uExposure;
  if ((uFlags & 16) != 0) c += lin * b.a * uExposure;   // $selfillum (mask in base alpha)
  if ((uFlags & 32) != 0 && vCube >= 0.0) {
    vec3 n = normalize(vN);
    vec3 r = reflect(normalize(vW - uEye), n);
    vec3 env = texture(tEnv, vec4(r.x, r.z, -r.y, vCube)).rgb;     // Source Z-up -> GL cube space
    float mask = ((uFlags & 64) != 0) ? b.a : (((uFlags & 128) != 0) ? texture(tBump, vUV).a : 1.0);
    c += pow(env, vec3(2.2)) * uEnvTint * mask * uExposure;
  }
  frag = vec4(c, b.a * uAlpha);
}
)";

void WorldRenderer::initShaders() {
    prog_ = compileProgram(kWorldVS, (std::string(dynLightGLSL()) + kWorldFS).c_str(), "world");
    glUseProgram(prog_);
    glUniform1i(glGetUniformLocation(prog_, "tBase"), 0);
    glUniform1i(glGetUniformLocation(prog_, "tBase2"), 1);
    glUniform1i(glGetUniformLocation(prog_, "tLM"), 2);
    glUniform1i(glGetUniformLocation(prog_, "tLM1"), 3);
    glUniform1i(glGetUniformLocation(prog_, "tLM2"), 4);
    glUniform1i(glGetUniformLocation(prog_, "tLM3"), 5);
    glUniform1i(glGetUniformLocation(prog_, "tBump"), 6);
    glUniform1i(glGetUniformLocation(prog_, "tEnv"), 7);
    uEye_ = glGetUniformLocation(prog_, "uEye");
    uEnvTint_ = glGetUniformLocation(prog_, "uEnvTint");
    uVP_ = glGetUniformLocation(prog_, "uVP");
    uClip_ = glGetUniformLocation(prog_, "uClip");
    uColor_ = glGetUniformLocation(prog_, "uColor");
    uAlpha_ = glGetUniformLocation(prog_, "uAlpha");
    uFlags_ = glGetUniformLocation(prog_, "uFlags");
    uExposure_ = glGetUniformLocation(prog_, "uExposure");
}

namespace {
struct Atlas {
    int w = 2048, h = 0, x = 0, y = 0, rowH = 0;
    std::vector<float> px[4]; // rgb float: flat + 3 bump directions
    bool alloc(int bw, int bh, int& ox, int& oy) {
        if (bw > w) return false;
        if (x + bw > w) { x = 0; y += rowH; rowH = 0; }
        ox = x; oy = y; x += bw; rowH = std::max(rowH, bh);
        if (y + rowH > h) { int nh = std::max(64, h); while (y + rowH > nh) nh *= 2; for (auto& p : px) p.resize((size_t)w * nh * 3, 0.f); h = nh; }
        return true;
    }
    float* at(int ax, int ay, int layer = 0) { return &px[layer][((size_t)ay * w + ax) * 3]; }
};
inline Vec3 decodeLux(const ColorRGBExp32& c) {
    float s = std::ldexp(1.f, c.e) / 255.f;
    return {c.r * s, c.g * s, c.b * s};
}
}

bool WorldRenderer::build(const Bsp& bsp, MaterialSystem& ms) {
    destroy();
    ms_ = &ms;
    if (!prog_) initShaders();

    // Which faces to draw, and with which offset/rotation (brush entities)
    struct FaceRef { int face; Vec3 org; Vec3 ax[3]; bool rot; };
    std::vector<FaceRef> refs;
    if (!bsp.models.empty())
        for (int i = 0; i < bsp.models[0].numFaces; i++) refs.push_back({bsp.models[0].firstFace + i, {}, {}, false});
    for (auto& e : bsp.entities) {
        std::string mdl = e.get("model");
        if (mdl.size() < 2 || mdl[0] != '*') continue;
        std::string cls = e.get("classname");
        if (cls.rfind("trigger_", 0) == 0 || cls == "func_areaportal" || cls == "func_occluder" || cls == "func_clip_vphysics") continue;
        int mi = std::atoi(mdl.c_str() + 1);
        if (mi <= 0 || mi >= (int)bsp.models.size()) continue;
        Vec3 org = e.vec("origin"), ang = e.vec("angles");
        Vec3 f, l, u; angleVectors(ang.x, ang.y, f, l, u);
        bool rot = std::fabs(ang.x) + std::fabs(ang.y) + std::fabs(ang.z) > 0.01f;
        for (int i = 0; i < bsp.models[mi].numFaces; i++) refs.push_back({bsp.models[mi].firstFace + i, org, {f, l, u}, rot});
    }

    Atlas atlas;
    faceLight_.assign(bsp.faces.size(), Vec3{0.5f, 0.5f, 0.5f});
    std::map<Material*, std::vector<WorldVertex>> opaque, trans;
    std::map<Material*, Vec3> transCenter;
    int skipped = 0;

    // reserve a 4x4 white block at atlas origin for faces without lightmaps (full bright)
    int wx, wy; atlas.alloc(4, 4, wx, wy);
    for (int yy = 0; yy < 4; yy++) for (int xx = 0; xx < 4; xx++) for (int L = 0; L < 4; L++) { float* p = atlas.at(xx, yy, L); p[0] = p[1] = p[2] = 1.f; }

    for (auto& ref : refs) {
        if (ref.face < 0 || ref.face >= (int)bsp.faces.size()) continue;
        const BspFace& f = bsp.faces[ref.face];
        if (f.texinfo < 0 || f.texinfo >= (int)bsp.texinfo.size() || f.numEdges < 3) continue;
        const BspTexInfo& ti = bsp.texinfo[f.texinfo];
        if (ti.flags & (SURF_NODRAW | SURF_SKY | SURF_SKY2D | SURF_TRIGGER | SURF_HINT | SURF_SKIP)) { skipped++; continue; }
        Material* mat = ms.get(bsp.texName(f.texinfo));
        if (mat->noDraw || mat->sky) { skipped++; continue; }
        int tdw = 512, tdh = 512;
        if (ti.texdata >= 0 && ti.texdata < (int)bsp.texdata.size()) { tdw = std::max(1, bsp.texdata[ti.texdata].width); tdh = std::max(1, bsp.texdata[ti.texdata].height); }

        Vec3 n = f.plane < bsp.planes.size() ? bsp.planes[f.plane].n : Vec3{0, 0, 1};
        if (f.side) n = -n;

        // polygon verts
        std::vector<Vec3> poly;
        for (int i = 0; i < f.numEdges; i++) {
            int se = f.firstEdge + i;
            if (se < 0 || se >= (int)bsp.surfedges.size()) break;
            int e = bsp.surfedges[se];
            int ei = std::abs(e);
            if (ei >= (int)bsp.edges.size()) break;
            int vi = e >= 0 ? bsp.edges[ei][0] : bsp.edges[ei][1];
            if (vi >= (int)bsp.verts.size()) break;
            poly.push_back(bsp.verts[vi]);
        }
        if (poly.size() < 3) continue;

        // lightmap
        bool hasLM = f.lightofs >= 0 && f.styles[0] != 255 && !(ti.flags & SURF_NOLIGHT) && !bsp.lighting.empty();
        int lw = f.lmSize[0] + 1, lh = f.lmSize[1] + 1, ax = 0, ay = 0;
        if (hasLM && (lw <= 0 || lh <= 0 || lw > 1024 || lh > 1024)) hasLM = false;
        size_t base = (size_t)std::max(0, f.lightofs) / 4;
        bool bumpLM = (ti.flags & SURF_BUMPLIGHT) != 0;
        size_t need = (size_t)lw * lh * (bumpLM ? 4 : 1);
        if (hasLM && base + need > bsp.lighting.size()) { bumpLM = false; need = (size_t)lw * lh; }
        if (hasLM && base + need > bsp.lighting.size()) hasLM = false;
        if (hasLM && atlas.alloc(lw + 2, lh + 2, ax, ay)) {
            for (int L = 0; L < 4; L++) {
                size_t lb = base + (bumpLM ? (size_t)L * lw * lh : 0);
                for (int y = -1; y <= lh; y++) for (int x = -1; x <= lw; x++) {
                    int sx = std::clamp(x, 0, lw - 1), sy = std::clamp(y, 0, lh - 1);
                    Vec3 c = decodeLux(bsp.lighting[lb + (size_t)sy * lw + sx]);
                    float* p = atlas.at(ax + 1 + x, ay + 1 + y, L);
                    p[0] = c.x; p[1] = c.y; p[2] = c.z;
                }
            }
            Vec3 avg{};
            for (int k = 0; k < lw * lh; k++) avg += decodeLux(bsp.lighting[base + k]);
            faceLight_[ref.face] = avg / (float)(lw * lh);
        } else hasLM = false;

        float faceCube = -1.f;
        if (!cubePos_.empty() && mat->hasEnvmap) {
            Vec3 c{}; for (auto& p : poly) c += p; c = c / (float)poly.size();
            float bd = 1e30f;
            for (size_t k = 0; k < cubePos_.size(); k++) { float d = length(cubePos_[k] - (c + ref.org)); if (d < bd) { bd = d; faceCube = (float)k; } }
        }
        auto xform = [&](Vec3 p) {
            if (ref.rot) p = ref.ax[0] * p.x + ref.ax[1] * p.y + ref.ax[2] * p.z;
            return p + ref.org;
        };
        Vec3 nn = ref.rot ? normalize(ref.ax[0] * n.x + ref.ax[1] * n.y + ref.ax[2] * n.z) : n;
        auto mkv = [&](Vec3 p /*local, undisplaced for LM*/, Vec3 disp, float alpha) {
            WorldVertex v{};
            Vec3 w = xform(disp);
            v.pos[0] = w.x; v.pos[1] = w.y; v.pos[2] = w.z;
            v.uv[0] = (dot(disp, {ti.tv[0][0], ti.tv[0][1], ti.tv[0][2]}) + ti.tv[0][3]) / tdw;
            v.uv[1] = (dot(disp, {ti.tv[1][0], ti.tv[1][1], ti.tv[1][2]}) + ti.tv[1][3]) / tdh;
            if (hasLM) {
                float s = dot(p, {ti.lv[0][0], ti.lv[0][1], ti.lv[0][2]}) + ti.lv[0][3] - f.lmMins[0];
                float t = dot(p, {ti.lv[1][0], ti.lv[1][1], ti.lv[1][2]}) + ti.lv[1][3] - f.lmMins[1];
                s = std::clamp(s, 0.f, (float)f.lmSize[0]); t = std::clamp(t, 0.f, (float)f.lmSize[1]);
                v.lm[0] = (ax + 1 + s + 0.5f) / atlas.w;
                v.lm[1] = (ay + 1 + t + 0.5f);   // divide by final height later
            } else { v.lm[0] = 2.f / atlas.w; v.lm[1] = 2.f; }
            v.nrm[0] = nn.x; v.nrm[1] = nn.y; v.nrm[2] = nn.z;
            v.alpha = alpha;
            v.cube = faceCube;
            return v;
        };

        bool tr = mat->translucent || mat->water || mat->additive;
        auto& out = tr ? trans[mat] : opaque[mat];
        if (tr) { Vec3 c{}; for (auto& p : poly) c += xform(p); transCenter[mat] = c / (float)poly.size(); }

        if (f.dispinfo >= 0 && f.dispinfo < (int)bsp.disps.size() && poly.size() == 4) {
            const BspDispInfo& di = bsp.disps[f.dispinfo];
            int best = 0; float bd = 1e30f;
            for (int i = 0; i < 4; i++) { float d = length(poly[i] - di.start); if (d < bd) { bd = d; best = i; } }
            Vec3 c[4]; for (int i = 0; i < 4; i++) c[i] = poly[(best + i) % 4];
            int ns = (1 << di.power) + 1;
            if (di.power < 1 || di.power > 4 || di.vertStart < 0 || di.vertStart + ns * ns > (int)bsp.dispVerts.size()) continue;
            std::vector<WorldVertex> grid(ns * ns);
            for (int y = 0; y < ns; y++) {
                float ty = (float)y / (ns - 1);
                Vec3 le = lerp(c[0], c[1], ty), re = lerp(c[3], c[2], ty);
                for (int x = 0; x < ns; x++) {
                    float tx = (float)x / (ns - 1);
                    Vec3 bp = lerp(le, re, tx);
                    const BspDispVert& dv = bsp.dispVerts[di.vertStart + y * ns + x];
                    Vec3 dp = bp + dv.v * dv.dist;
                    grid[y * ns + x] = mkv(bp, dp, dv.alpha / 255.f);
                }
            }
            // per-vertex normals from the grid
            for (int y = 0; y < ns; y++) for (int x = 0; x < ns; x++) {
                auto P = [&](int xx, int yy) { xx = std::clamp(xx, 0, ns - 1); yy = std::clamp(yy, 0, ns - 1);
                    auto& g = grid[yy * ns + xx]; return Vec3{g.pos[0], g.pos[1], g.pos[2]}; };
                Vec3 dn = normalize(cross(P(x + 1, y) - P(x - 1, y), P(x, y + 1) - P(x, y - 1)));
                if (dot(dn, nn) < 0) dn = -dn;
                grid[y * ns + x].nrm[0] = dn.x; grid[y * ns + x].nrm[1] = dn.y; grid[y * ns + x].nrm[2] = dn.z;
            }
            for (int y = 0; y < ns - 1; y++) for (int x = 0; x < ns - 1; x++) {
                auto& a = grid[y * ns + x]; auto& b = grid[y * ns + x + 1];
                auto& cc = grid[(y + 1) * ns + x + 1]; auto& d = grid[(y + 1) * ns + x];
                out.push_back(a); out.push_back(b); out.push_back(cc);
                out.push_back(a); out.push_back(cc); out.push_back(d);
            }
        } else {
            std::vector<WorldVertex> pv;
            for (auto& p : poly) pv.push_back(mkv(p, p, 0));
            for (size_t i = 1; i + 1 < pv.size(); i++) { out.push_back(pv[0]); out.push_back(pv[i]); out.push_back(pv[i + 1]); }
        }
    }

    // finalize lightmap V coordinates
    std::vector<WorldVertex> all;
    auto emit = [&](auto& m, bool tr) {
        for (auto& [mat, vs] : m) {
            DrawBatch b{mat, (int)all.size(), (int)vs.size(), tr, tr ? transCenter[mat] : Vec3{}};
            for (auto v : vs) { v.lm[1] /= atlas.h; all.push_back(v); }
            batches_.push_back(b);
        }
    };
    emit(opaque, false);
    emit(trans, true);

    glGenVertexArrays(1, &vao_); glBindVertexArray(vao_);
    glGenBuffers(1, &vbo_); glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, all.size() * sizeof(WorldVertex), all.data(), GL_STATIC_DRAW);
    const int st = sizeof(WorldVertex);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, pos));
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, uv));
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, lm));
    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 3, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, nrm));
    glEnableVertexAttribArray(4); glVertexAttribPointer(4, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, alpha));
    glEnableVertexAttribArray(5); glVertexAttribPointer(5, 1, GL_FLOAT, GL_FALSE, st, (void*)offsetof(WorldVertex, cube));
    glBindVertexArray(0);

    glGenTextures(4, lmTex_);
    for (int L = 0; L < 4; L++) {
        glBindTexture(GL_TEXTURE_2D, lmTex_[L]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB16F, atlas.w, atlas.h, 0, GL_RGB, GL_FLOAT, atlas.px[L].data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    RF_LOG("world: %zu verts, %zu batches, lightmap atlas %dx%d, %d faces skipped", all.size(), batches_.size(), atlas.w, atlas.h, skipped);
    return true;
}

void WorldRenderer::destroy() {
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (lmTex_[0]) glDeleteTextures(4, lmTex_);

    vbo_ = vao_ = 0; for (auto& t : lmTex_) t = 0;
    batches_.clear();
}

void WorldRenderer::draw(const Mat4& vp, Vec3 eye, Vec4 clip, bool translucentPass) {
    if (!vao_) return;
    glUseProgram(prog_);
    glUniformMatrix4fv(uVP_, 1, GL_FALSE, vp.m);
    glUniform4f(uClip_, clip.x, clip.y, clip.z, clip.w);
    glUniform1f(uExposure_, exposure);
    glBindVertexArray(vao_);
    for (int L = 0; L < 4; L++) { glActiveTexture(GL_TEXTURE2 + L); glBindTexture(GL_TEXTURE_2D, lmTex_[L]); }
    glActiveTexture(GL_TEXTURE7); glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, envTex_);
    glUniform3f(uEye_, eye.x, eye.y, eye.z);
    if (lights) uploadDynLights(prog_, *lights, eye); else glUniform1i(glGetUniformLocation(prog_, "uNumLights"), 0);
    std::vector<const DrawBatch*> list;
    for (auto& b : batches_) if (b.translucent == translucentPass) list.push_back(&b);
    if (translucentPass) {
        std::sort(list.begin(), list.end(), [&](auto* a, auto* b) { return length(a->center - eye) > length(b->center - eye); });
        glEnable(GL_BLEND); glDepthMask(GL_FALSE);
    }
    for (auto* b : list) {
        Material* m = b->mat;
        if (translucentPass) glBlendFunc(GL_SRC_ALPHA, m->additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, m->base ? m->base : ms_->whiteTex());
        glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, m->base2 ? m->base2 : ms_->whiteTex());
        glActiveTexture(GL_TEXTURE6); glBindTexture(GL_TEXTURE_2D, m->bump ? m->bump : ms_->whiteTex());
        bool env = m->hasEnvmap && envTex_;
        int flags = (m->unlit ? 1 : 0) | (m->blend ? 2 : 0) | (m->alphaTest ? 4 : 0) | (m->bump ? 8 : 0) | (m->selfIllum ? 16 : 0)
                  | (env ? 32 : 0) | (env && m->envMaskInBaseAlpha ? 64 : 0) | (env && m->envMaskInNormalAlpha && m->bump ? 128 : 0);
        glUniform3f(uEnvTint_, m->envTint[0], m->envTint[1], m->envTint[2]);
        glUniform1i(uFlags_, flags);
        glUniform3f(uColor_, m->color[0], m->color[1], m->color[2]);
        glUniform1f(uAlpha_, translucentPass ? m->alpha : 1.f);
        glDrawArrays(GL_TRIANGLES, b->first, b->count);
    }
    if (translucentPass) { glDisable(GL_BLEND); glDepthMask(GL_TRUE); }
    glBindVertexArray(0);
}

} // namespace rf

namespace rf {
void WorldRenderer::loadCubemaps(const BspExtra& extra, Vfs& vfs, const std::string& mapName) {
    if (envTex_) { glDeleteTextures(1, &envTex_); envTex_ = 0; }
    cubePos_.clear();
    const int S = 64;   // every cubemap is resampled to SxS so they fit one array texture
    std::vector<uint8_t> all;
    // GL cube faces (+X,-X,+Y,-Y,+Z,-Z in GL space) <- Source faces (rt,lf,bk,ft,up,dn) with GL(x,y,z) = Source(x,z,-y)
    const int srcFace[6] = {0, 1, 4, 5, 3, 2};
    for (const Cubemap& cm : extra.cubemaps) {
        std::string base = "materials/maps/" + mapName + "/c" + std::to_string(cm.origin[0]) + "_" + std::to_string(cm.origin[1]) + "_" + std::to_string(cm.origin[2]);
        auto data = vfs.read(base + ".hdr.vtf");
        if (!data) data = vfs.read(base + ".vtf");
        if (!data) continue;
        std::vector<uint8_t> faces((size_t)S * S * 4 * 6);
        bool ok = true;
        for (int f = 0; f < 6 && ok; f++) {
            auto img = loadVtfFace(data->data(), data->size(), srcFace[f], 4096, true);
            if (!img || img->mips.empty()) { ok = false; break; }
            const TexMip& m = img->mips[0];
            for (int y = 0; y < S; y++) for (int x = 0; x < S; x++) {
                int sx = x * m.width / S, sy = y * m.height / S;
                const uint8_t* sp = &m.data[((size_t)sy * m.width + sx) * 4];
                std::copy(sp, sp + 4, &faces[(((size_t)f * S + y) * S + x) * 4]);
            }
        }
        if (!ok) continue;
        all.insert(all.end(), faces.begin(), faces.end());
        cubePos_.push_back({(float)cm.origin[0], (float)cm.origin[1], (float)cm.origin[2]});
    }
    if (cubePos_.empty()) { RF_LOG("cubemaps: none found (envmaps off)"); return; }
    glGenTextures(1, &envTex_);
    glBindTexture(GL_TEXTURE_CUBE_MAP_ARRAY, envTex_);
    glTexImage3D(GL_TEXTURE_CUBE_MAP_ARRAY, 0, GL_RGBA8, S, S, (GLsizei)cubePos_.size() * 6, 0, GL_RGBA, GL_UNSIGNED_BYTE, all.data());
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    RF_LOG("cubemaps: %zu loaded", cubePos_.size());
}
}
