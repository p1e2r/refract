#include "render/overlays.h"
#include "render/gl.h"
#include "core/log.h"
#include <algorithm>

namespace rf {

static const char* kOvVS = R"(
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV; layout(location=2) in vec3 aLight;
uniform mat4 uVP; out vec2 vUV; out vec3 vL; out vec3 vW;
void main(){ vUV = aUV; vL = aLight; vW = aPos; gl_Position = uVP * vec4(aPos, 1.0); }
)";
static const char* kOvFS = R"(
in vec2 vUV; in vec3 vL; in vec3 vW;
uniform sampler2D tBase; uniform vec4 uClip; uniform float uExposure; uniform int uUnlit; uniform vec3 uColor;
out vec4 frag;
void main(){
  if (dot(uClip.xyz, vW) < uClip.w) discard;
  vec4 b = texture(tBase, vUV);
  vec3 c = pow(b.rgb, vec3(2.2)) * uColor * (uUnlit != 0 ? vec3(1.0) : vL) * uExposure;
  c = c / (1.0 + max(max(c.r, c.g), c.b) * 0.15);
  frag = vec4(pow(clamp(c, 0.0, 1.0), vec3(1.0/2.2)), b.a);
}
)";

void OverlayRenderer::init() {
    prog_ = compileProgram(kOvVS, kOvFS, "overlay");
    glUseProgram(prog_);
    glUniform1i(glGetUniformLocation(prog_, "tBase"), 0);
}

void OverlayRenderer::destroy() {
    if (vbo_) glDeleteBuffers(1, &vbo_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    vbo_ = vao_ = 0; batches_.clear();
}

void OverlayRenderer::build(const Bsp& bsp, const BspExtra& extra, MaterialSystem& ms, const WorldRenderer& world) {
    destroy();
    if (!prog_) init();
    struct V { float p[3], uv[2], l[3]; };
    std::vector<std::pair<Material*, std::vector<V>>> groups;
    std::vector<int> orders;
    for (const Overlay& ov : extra.overlays) {
        const std::string& name = bsp.texName(ov.texinfo);
        if (name.empty()) continue;
        Material* m = ms.get(name);
        if (m->noDraw) continue;
        Vec3 n = normalize(ov.basisNormal);
        // The U basis vector is packed into the otherwise-unused z of the first three UV points.
        Vec3 bu = normalize(Vec3{ov.uvPoints[0].z, ov.uvPoints[1].z, ov.uvPoints[2].z});
        if (length(bu) < 0.5f) { bu = std::fabs(n.z) > 0.9f ? Vec3{1, 0, 0} : normalize(cross(Vec3{0, 0, 1}, n)); }
        Vec3 bv = normalize(cross(n, bu));
        Vec3 light{0, 0, 0}; int nf = 0;
        for (int f : ov.faces) if (f >= 0) { light += world.faceLight(f); nf++; }
        light = nf ? light / (float)nf : Vec3{0.6f, 0.6f, 0.6f};
        const float uvs[4][2] = {{ov.u[0], ov.v[0]}, {ov.u[0], ov.v[1]}, {ov.u[1], ov.v[1]}, {ov.u[1], ov.v[0]}};
        V q[4];
        for (int i = 0; i < 4; i++) {
            Vec3 p = ov.origin + bu * ov.uvPoints[i].x + bv * ov.uvPoints[i].y + n * 0.1f;
            q[i] = {{p.x, p.y, p.z}, {uvs[i][0], uvs[i][1]}, {light.x, light.y, light.z}};
        }
        std::vector<V>* dst = nullptr;
        for (auto& g : groups) if (g.first == m) dst = &g.second;
        if (!dst) { groups.push_back({m, {}}); orders.push_back((ov.faceCountAndRenderOrder >> 14) & 3); dst = &groups.back().second; }
        for (int i : {0, 1, 2, 0, 2, 3}) dst->push_back(q[i]);
    }
    std::vector<V> all;
    for (size_t gi = 0; gi < groups.size(); gi++) {
        batches_.push_back({groups[gi].first, (int)all.size(), (int)groups[gi].second.size(), orders[gi]});
        all.insert(all.end(), groups[gi].second.begin(), groups[gi].second.end());
    }
    std::stable_sort(batches_.begin(), batches_.end(), [](auto& a, auto& b) { return a.order < b.order; });
    if (all.empty()) return;
    glGenVertexArrays(1, &vao_); glBindVertexArray(vao_);
    glGenBuffers(1, &vbo_); glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, all.size() * sizeof(V), all.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(V), (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(V), (void*)12);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 3, GL_FLOAT, GL_FALSE, sizeof(V), (void*)20);
    glBindVertexArray(0);
    RF_LOG("overlays: %zu quads in %zu batches", all.size() / 6, batches_.size());
}

void OverlayRenderer::draw(const Mat4& vp, Vec4 clip, float exposure) {
    if (!vao_) return;
    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uVP"), 1, GL_FALSE, vp.m);
    glUniform4f(glGetUniformLocation(prog_, "uClip"), clip.x, clip.y, clip.z, clip.w);
    glUniform1f(glGetUniformLocation(prog_, "uExposure"), exposure);
    int uUnlit = glGetUniformLocation(prog_, "uUnlit"), uColor = glGetUniformLocation(prog_, "uColor");
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(-1, -4);
    glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);
    for (auto& b : batches_) {
        glBindTexture(GL_TEXTURE_2D, b.mat->base);
        glUniform1i(uUnlit, b.mat->unlit ? 1 : 0);
        glUniform3f(uColor, b.mat->color[0], b.mat->color[1], b.mat->color[2]);
        glDrawArrays(GL_TRIANGLES, b.first, b.count);
    }
    glBindVertexArray(0);
    glDisable(GL_POLYGON_OFFSET_FILL);
    glDepthMask(GL_TRUE); glDisable(GL_BLEND);
}

} // namespace rf
