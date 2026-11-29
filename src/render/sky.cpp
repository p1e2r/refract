#include "render/sky.h"
#include "render/gl.h"
#include "core/log.h"

namespace rf {

static const char* kSkyVS = R"(
layout(location=0) in vec3 aPos; layout(location=1) in vec2 aUV;
uniform mat4 uVP; out vec2 vUV;
void main(){ vUV = aUV; vec4 p = uVP * vec4(aPos, 1.0); gl_Position = p.xyww; }
)";
static const char* kSkyFS = R"(
in vec2 vUV; uniform sampler2D tBase; out vec4 frag;
void main(){ frag = vec4(pow(texture(tBase, vUV).rgb, vec3(2.2)), 1.0); }
)";

// Face suffixes and their world directions (Source Z-up). Order matches faces_[].
// NOTE: orientation of each face image should be confirmed against real maps.
static const char* kSuffix[6] = {"ft", "bk", "lf", "rt", "up", "dn"};

void SkyRenderer::init() {
    prog_ = compileProgram(kSkyVS, kSkyFS, "sky");
    glUseProgram(prog_); glUniform1i(glGetUniformLocation(prog_, "tBase"), 0);
    // unit cube faces: center dir, image-right axis, image-up axis
    const Vec3 c[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const Vec3 r[6] = {{0, -1, 0}, {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, -1, 0}, {0, -1, 0}};
    const Vec3 u[6] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    std::vector<float> v;
    for (int f = 0; f < 6; f++) {
        Vec3 q[4] = {c[f] - r[f] - u[f], c[f] + r[f] - u[f], c[f] + r[f] + u[f], c[f] - r[f] + u[f]};
        float uv[4][2] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
        for (int i : {0, 1, 2, 0, 2, 3}) v.insert(v.end(), {q[i].x * 10, q[i].y * 10, q[i].z * 10, uv[i][0], uv[i][1]});
    }
    glGenVertexArrays(1, &vao_); glBindVertexArray(vao_);
    glGenBuffers(1, &vbo_); glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, v.size() * 4, v.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 20, (void*)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 20, (void*)12);
    glBindVertexArray(0);
}

void SkyRenderer::load(MaterialSystem& ms, const std::string& name) {
    for (auto& f : faces_) f = nullptr;
    if (name.empty()) return;
    for (int i = 0; i < 6; i++) {
        Material* m = ms.get("skybox/" + name + "_hdr" + kSuffix[i]);
        if (m->shader.empty()) m = ms.get("skybox/" + name + kSuffix[i]);
        if (m->shader.empty()) { RF_LOG("sky: missing face %s%s", name.c_str(), kSuffix[i]); for (auto& f : faces_) f = nullptr; return; }
        faces_[i] = m;
    }
    RF_LOG("sky: %s", name.c_str());
}

void SkyRenderer::draw(const Mat4& proj, Vec3 f, Vec3 l, Vec3 u) {
    if (!active()) return;
    Mat4 vp = proj * Mat4::view({0, 0, 0}, f, l, u);
    glUseProgram(prog_);
    glUniformMatrix4fv(glGetUniformLocation(prog_, "uVP"), 1, GL_FALSE, vp.m);
    glDepthMask(GL_FALSE);
    glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);
    for (int i = 0; i < 6; i++) {
        glBindTexture(GL_TEXTURE_2D, faces_[i]->base);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glDrawArrays(GL_TRIANGLES, i * 6, 6);
    }
    glBindVertexArray(0);
    glDepthMask(GL_TRUE);
}

}
