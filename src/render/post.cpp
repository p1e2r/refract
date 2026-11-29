#include "render/post.h"
#include "render/gl.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace rf {

static const char* kVS = R"(
const vec2 P[3] = vec2[3](vec2(-1,-1), vec2(3,-1), vec2(-1,3));
out vec2 vUV;
void main(){ vUV = P[gl_VertexID] * 0.5 + 0.5; gl_Position = vec4(P[gl_VertexID], 0.0, 1.0); }
)";
static const char* kBright = R"(
in vec2 vUV; uniform sampler2D tSrc; uniform float uExposure; out vec4 frag;
void main(){
  vec3 c = texture(tSrc, vUV).rgb * uExposure;
  float l = max(max(c.r, c.g), c.b);
  frag = vec4(c * smoothstep(1.0, 2.5, l), 1.0);
}
)";
static const char* kBlur = R"(
in vec2 vUV; uniform sampler2D tSrc; uniform vec2 uDir; out vec4 frag;
void main(){
  const float w[5] = float[5](0.2270270, 0.1945946, 0.1216216, 0.0540540, 0.0162162);
  vec3 c = texture(tSrc, vUV).rgb * w[0];
  for (int i = 1; i < 5; i++) { c += texture(tSrc, vUV + uDir * float(i)).rgb * w[i]; c += texture(tSrc, vUV - uDir * float(i)).rgb * w[i]; }
  frag = vec4(c, 1.0);
}
)";
static const char* kLum = R"(
in vec2 vUV; uniform sampler2D tSrc; out vec4 frag;
void main(){
  // average log-luminance over a coarse grid of the scene
  float s = 0.0;
  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
    vec3 c = textureLod(tSrc, (vec2(x, y) + 0.5) / 8.0, 4.0).rgb;
    s += log(max(dot(c, vec3(0.2126, 0.7152, 0.0722)), 1e-4));
  }
  frag = vec4(exp(s / 64.0), 0.0, 0.0, 1.0);
}
)";
static const char* kTone = R"(
in vec2 vUV; uniform sampler2D tScene; uniform sampler2D tBloom; uniform float uExposure; uniform float uBloom;
out vec4 frag;
vec3 filmic(vec3 x) {   // smooth filmic curve (Hable-style constants), white point 6
  const float A=0.22, B=0.30, C=0.10, D=0.20, E=0.01, F=0.30;
  return ((x*(A*x+C*B)+D*E)/(x*(A*x+B)+D*F))-E/F;
}
void main(){
  vec3 c = texture(tScene, vUV).rgb * uExposure + texture(tBloom, vUV).rgb * uBloom;
  vec3 t = filmic(c * 2.0) / filmic(vec3(6.0));
  frag = vec4(pow(clamp(t, 0.0, 1.0), vec3(1.0/2.2)), 1.0);
}
)";

void PostFX::init() {
    progBright_ = compileProgram(kVS, kBright, "post-bright");
    progBlur_ = compileProgram(kVS, kBlur, "post-blur");
    progTone_ = compileProgram(kVS, kTone, "post-tone");
    progLum_ = compileProgram(kVS, kLum, "post-lum");
    glGenVertexArrays(1, &vao_);
}

void PostFX::destroy() {
    if (fbo_) { glDeleteFramebuffers(1, &fbo_); glDeleteTextures(1, &color_); glDeleteRenderbuffers(1, &depth_); }
    if (bloomFbo_[0]) { glDeleteFramebuffers(2, bloomFbo_); glDeleteTextures(2, bloomTex_); }
    if (lumFbo_) { glDeleteFramebuffers(1, &lumFbo_); glDeleteTextures(1, &lumTex_); }
    fbo_ = color_ = depth_ = lumFbo_ = lumTex_ = 0; bloomFbo_[0] = bloomFbo_[1] = bloomTex_[0] = bloomTex_[1] = 0;
}

static unsigned makeTex(int w, int h, GLenum ifmt, bool mips) {
    unsigned t; glGenTextures(1, &t); glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, ifmt, w, h, 0, GL_RGBA, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mips ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return t;
}

void PostFX::resize(int w, int h) {
    if (w == w_ && h == h_ && fbo_) return;
    destroy(); w_ = w; h_ = h;
    color_ = makeTex(w, h, GL_RGBA16F, true);
    glGenRenderbuffers(1, &depth_); glBindRenderbuffer(GL_RENDERBUFFER, depth_);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, w, h);
    glGenFramebuffers(1, &fbo_); glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth_);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) RF_LOG("post: scene FBO incomplete");
    int bw = std::max(1, w / 4), bh = std::max(1, h / 4);
    glGenFramebuffers(2, bloomFbo_);
    for (int i = 0; i < 2; i++) {
        bloomTex_[i] = makeTex(bw, bh, GL_RGBA16F, false);
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bloomTex_[i], 0);
    }
    lumTex_ = makeTex(1, 1, GL_RGBA16F, false);
    glGenFramebuffers(1, &lumFbo_); glBindFramebuffer(GL_FRAMEBUFFER, lumFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, lumTex_, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void PostFX::beginScene(int w, int h) {
    if (!progTone_) init();
    resize(w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glViewport(0, 0, w, h);
}

void PostFX::endScene(float dt, float userExposure, bool bloom) {
    glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_BLEND);
    glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, color_);
    glGenerateMipmap(GL_TEXTURE_2D);

    // auto exposure: measure average luminance, adapt toward middle grey (Source-like eye adaptation)
    glBindFramebuffer(GL_FRAMEBUFFER, lumFbo_); glViewport(0, 0, 1, 1);
    glUseProgram(progLum_);
    glUniform1i(glGetUniformLocation(progLum_, "tSrc"), 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    float lum[4] = {0.18f, 0, 0, 0};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, lum);
    float target = std::clamp(0.18f / std::max(lum[0], 1e-3f), 0.6f, 2.2f);
    exposure_ += (target - exposure_) * std::min(1.f, dt * 1.5f);
    float ex = exposure_ * userExposure;

    int bw = std::max(1, w_ / 4), bh = std::max(1, h_ / 4);
    if (bloom) {
        glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[0]); glViewport(0, 0, bw, bh);
        glUseProgram(progBright_);
        glUniform1i(glGetUniformLocation(progBright_, "tSrc"), 0);
        glUniform1f(glGetUniformLocation(progBright_, "uExposure"), ex);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glUseProgram(progBlur_);
        glUniform1i(glGetUniformLocation(progBlur_, "tSrc"), 0);
        for (int pass = 0; pass < 4; pass++) {
            int src = pass & 1, dst = src ^ 1;
            glBindFramebuffer(GL_FRAMEBUFFER, bloomFbo_[dst]);
            glBindTexture(GL_TEXTURE_2D, bloomTex_[src]);
            glUniform2f(glGetUniformLocation(progBlur_, "uDir"), (pass & 1) ? 0.f : 1.5f / bw, (pass & 1) ? 1.5f / bh : 0.f);
            glDrawArrays(GL_TRIANGLES, 0, 3);
        }
    }

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w_, h_);
    glUseProgram(progTone_);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, color_);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, bloomTex_[0]);
    glUniform1i(glGetUniformLocation(progTone_, "tScene"), 0);
    glUniform1i(glGetUniformLocation(progTone_, "tBloom"), 1);
    glUniform1f(glGetUniformLocation(progTone_, "uExposure"), ex);
    glUniform1f(glGetUniformLocation(progTone_, "uBloom"), bloom ? 0.35f : 0.f);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(0);
}

} // namespace rf
