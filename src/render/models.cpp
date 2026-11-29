#include "render/models.h"
#include "render/gl.h"
#include "core/log.h"
#include "render/lights.h"
#include <algorithm>
#include <cmath>

namespace rf {

static const char* kModelVS = R"(
layout(location=0) in vec3 aPos; layout(location=1) in vec3 aN; layout(location=2) in vec2 aUV;
uniform mat4 uVP; uniform mat4 uM;
out vec3 vN; out vec2 vUV; out vec3 vW;
void main(){
  vec4 w = uM * vec4(aPos, 1.0);
  vW = w.xyz; vN = normalize(mat3(uM) * aN); vUV = aUV;
  gl_Position = uVP * w;
}
)";
static const char* kModelFS = R"(
in vec3 vN; in vec2 vUV; in vec3 vW;
uniform sampler2D tBase; uniform vec4 uClip; uniform vec3 uAmbient; uniform vec3 uTint;
uniform float uAlpha; uniform int uFlags; uniform float uExposure; uniform vec3 uEye;
out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec4 b = texture(tBase, vUV);
  if ((uFlags & 4) != 0 && b.a < 0.5) discard;
  vec3 lin = pow(b.rgb, vec3(2.2)) * uTint;
  vec3 n = normalize(vN);
  // ambient-cube style: brighter from above, a little rim from the view side
  float up = n.z * 0.5 + 0.5;
  vec3 light = uAmbient * (0.55 + 0.6 * up);
  if ((uFlags & 1) != 0) light = vec3(1.0); else light += dynamicLight(vW, n);
  vec3 c = lin * light * uExposure;
  frag = vec4(c, ((uFlags & 8) != 0 ? b.a : 1.0) * uAlpha);
}
)";

void ModelRenderer::init() {
    prog_ = compileProgram(kModelVS, (std::string(dynLightGLSL()) + kModelFS).c_str(), "model");
    glUseProgram(prog_);
    glUniform1i(glGetUniformLocation(prog_, "tBase"), 0);
}

void ModelRenderer::clear() {
    for (auto& [k, m] : cache_) {
        if (m->vbo) glDeleteBuffers(1, &m->vbo);
        if (m->ibo) glDeleteBuffers(1, &m->ibo);
        if (m->vao) glDeleteVertexArrays(1, &m->vao);
    }
    cache_.clear();
}

GpuModel* ModelRenderer::get(Vfs& vfs, MaterialSystem& ms, const std::string& pathIn) {
    std::string path = normalizePath(pathIn);
    auto it = cache_.find(path);
    if (it != cache_.end()) return it->second.get();
    auto gm = std::make_unique<GpuModel>();
    MdlModel mdl; std::string err;
    if (loadMdl(vfs, path, mdl, err) && !mdl.vertices.empty()) {
        std::vector<float> v; v.reserve(mdl.vertices.size() * 8);
        Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
        for (auto& mv : mdl.vertices) {
            v.insert(v.end(), {mv.pos[0], mv.pos[1], mv.pos[2], mv.nrm[0], mv.nrm[1], mv.nrm[2], mv.uv[0], mv.uv[1]});
            mn = vmin(mn, Vec3{mv.pos[0], mv.pos[1], mv.pos[2]}); mx = vmax(mx, Vec3{mv.pos[0], mv.pos[1], mv.pos[2]});
        }
        std::vector<uint32_t> idx;
        for (auto& m : mdl.meshes) {
            if (m.indices.empty()) continue;
            gm->parts.push_back({(int)idx.size(), (int)m.indices.size(), m.material});
            for (uint32_t i : m.indices) idx.push_back(std::min<uint32_t>(i, (uint32_t)mdl.vertices.size() - 1));
        }
        for (auto& name : mdl.materials) gm->mats.push_back(ms.get(name));
        for (auto& fam : mdl.skins) {
            std::vector<Material*> s;
            for (int mi : fam) s.push_back(mi >= 0 && mi < (int)mdl.materials.size() ? gm->mats[mi] : nullptr);
            gm->skins.push_back(s);
        }
        glGenVertexArrays(1, &gm->vao); glBindVertexArray(gm->vao);
        glGenBuffers(1, &gm->vbo); glBindBuffer(GL_ARRAY_BUFFER, gm->vbo);
        glBufferData(GL_ARRAY_BUFFER, v.size() * 4, v.data(), GL_STATIC_DRAW);
        glGenBuffers(1, &gm->ibo); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, gm->ibo);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, idx.size() * 4, idx.data(), GL_STATIC_DRAW);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 32, (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, 32, (void*)12);
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, (void*)24);
        glBindVertexArray(0);
        gm->mins = mn; gm->maxs = mx; gm->ok = true;
    } else RF_LOG("model: %s: %s", path.c_str(), err.c_str());
    GpuModel* raw = gm.get();
    cache_[path] = std::move(gm);
    return raw;
}

Mat4 sourceTransform(Vec3 o, Vec3 a, float s) {
    // Source: yaw about Z, then pitch about Y, then roll about X
    float sp = std::sin(deg2rad(a.x)), cp = std::cos(deg2rad(a.x));
    float sy = std::sin(deg2rad(a.y)), cy = std::cos(deg2rad(a.y));
    float sr = std::sin(deg2rad(a.z)), cr = std::cos(deg2rad(a.z));
    Vec3 fwd{cp * cy, cp * sy, -sp};
    // columns: X = forward, Y = left, Z = up (yaw Z, pitch Y, roll X)
    Vec3 left{sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, sr * cp};
    Vec3 up{cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp};
    Mat4 m;
    m.at(0,0) = fwd.x * s;  m.at(1,0) = fwd.y * s;  m.at(2,0) = fwd.z * s;
    m.at(0,1) = left.x * s; m.at(1,1) = left.y * s; m.at(2,1) = left.z * s;
    m.at(0,2) = up.x * s;   m.at(1,2) = up.y * s;   m.at(2,2) = up.z * s;
    m.at(0,3) = o.x; m.at(1,3) = o.y; m.at(2,3) = o.z;
    return m;
}

void ModelRenderer::draw(const std::vector<ModelInstance>& list, const Mat4& vp, Vec3 eye, Vec4 clip, bool translucent, MaterialSystem& ms, float exposure) {
    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uVP"), 1, GL_FALSE, vp.m);
    glUniform4f(glGetUniformLocation(prog_, "uClip"), clip.x, clip.y, clip.z, clip.w);
    glUniform1f(glGetUniformLocation(prog_, "uExposure"), exposure);
    glUniform3f(glGetUniformLocation(prog_, "uEye"), eye.x, eye.y, eye.z);
    if (lights) uploadDynLights(prog_, *lights, eye); else glUniform1i(glGetUniformLocation(prog_, "uNumLights"), 0);
    int uM = glGetUniformLocation(prog_, "uM"), uAmb = glGetUniformLocation(prog_, "uAmbient"), uTint = glGetUniformLocation(prog_, "uTint");
    int uFlags = glGetUniformLocation(prog_, "uFlags"), uAlpha = glGetUniformLocation(prog_, "uAlpha");
    glActiveTexture(GL_TEXTURE0);
    if (translucent) { glEnable(GL_BLEND); glDepthMask(GL_FALSE); }
    for (auto& inst : list) {
        GpuModel* g = inst.model;
        if (!g || !g->ok) continue;
        if (dot(Vec3{clip.x, clip.y, clip.z}, inst.center) + inst.radius < clip.w) continue;
        glUniformMatrix4fv(uM, 1, GL_FALSE, inst.xform.m);
        glUniform3f(uAmb, inst.ambient.x, inst.ambient.y, inst.ambient.z);
        glUniform3f(uTint, inst.tint.x, inst.tint.y, inst.tint.z);
        glBindVertexArray(g->vao);
        const auto& mats = (inst.skin > 0 && inst.skin < (int)g->skins.size()) ? g->skins[inst.skin] : g->mats;
        for (auto& p : g->parts) {
            Material* m = p.material >= 0 && p.material < (int)mats.size() ? mats[p.material] : nullptr;
            if (!m && p.material >= 0 && p.material < (int)g->mats.size()) m = g->mats[p.material];
            bool tr = m && (m->translucent || m->additive);
            if (tr != translucent) continue;
            if (m && m->noDraw) continue;
            if (translucent) glBlendFunc(GL_SRC_ALPHA, m->additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA);
            glBindTexture(GL_TEXTURE_2D, m && m->base ? m->base : ms.whiteTex());
            int flags = (m && m->unlit ? 1 : 0) | (m && m->alphaTest ? 4 : 0) | (tr ? 8 : 0);
            glUniform1i(uFlags, flags);
            glUniform1f(uAlpha, m ? m->alpha : 1.f);
            glDrawElements(GL_TRIANGLES, p.count, GL_UNSIGNED_INT, (void*)(intptr_t)(p.first * 4));
        }
    }
    if (translucent) { glDisable(GL_BLEND); glDepthMask(GL_TRUE); }
    glBindVertexArray(0);
}

} // namespace rf
