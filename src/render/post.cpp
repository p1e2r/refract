#include "render/post.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace rf {

void PostFX::init() {
    auto& D = rhi::dev();
    rhi::VertexLayout none;
    static const char* const src[8] = {"tSrc"};
    static const char* const tone[8] = {"tScene", "tBloom"};
    progBright_ = D.createShader("post", "post_bright", none, src);
    progBlur_ = D.createShader("post", "post_blur", none, src);
    progTone_ = D.createShader("post", "post_tone", none, tone);
    progLum_ = D.createShader("post", "post_lum", none, src);
}

void PostFX::destroy() {
    if (!color_) return;
    auto& D = rhi::dev();
    D.waitIdle();
    D.destroyRenderTarget(scene_); D.destroyTexture(color_);
    for (int i = 0; i < 2; i++) { D.destroyRenderTarget(bloomRT_[i]); D.destroyTexture(bloomTex_[i]); bloomRT_[i] = nullptr; bloomTex_[i] = nullptr; }
    D.destroyRenderTarget(lumRT_); D.destroyTexture(lumTex_);
    color_ = nullptr; scene_ = nullptr; lumTex_ = nullptr; lumRT_ = nullptr;
}

static rhi::Texture* makeTex(int w, int h, bool mips) {
    rhi::TextureDesc d; d.format = rhi::Format::RGBA16F; d.width = w; d.height = h;
    d.renderTarget = true; d.mips = mips ? rhi::mipCount(w, h) : 1;
    d.sampler.linear = true; d.sampler.mipmaps = mips; d.sampler.clampU = d.sampler.clampV = true;
    return rhi::dev().createTexture(d);
}

void PostFX::resize(int w, int h) {
    if (w == w_ && h == h_ && color_) return;
    destroy(); w_ = w; h_ = h;
    auto& D = rhi::dev();
    color_ = makeTex(w, h, true);
    scene_ = D.createRenderTarget(color_, true);
    int bw = std::max(1, w / 4), bh = std::max(1, h / 4);
    for (int i = 0; i < 2; i++) { bloomTex_[i] = makeTex(bw, bh, false); bloomRT_[i] = D.createRenderTarget(bloomTex_[i], false); }
    lumTex_ = makeTex(1, 1, false);
    lumRT_ = D.createRenderTarget(lumTex_, false);
}

void PostFX::beginScene(int w, int h) {
    if (!progTone_) init();
    resize(w, h);
    static const float clear[4] = {0.05f, 0.06f, 0.07f, 1};
    rhi::dev().beginPass(scene_, clear, true);
}

void PostFX::endScene(float dt, float userExposure, bool bloom) {
    auto& D = rhi::dev();
    D.endPass();
    D.generateMips(color_);
    rhi::RenderState st; st.depthTest = false; st.depthWrite = false;

    // auto exposure: measure average luminance, adapt toward middle grey (Source-like eye adaptation)
    D.beginPass(lumRT_, nullptr, false);
    D.setState(st);
    D.setShader(progLum_);
    D.setTexture(0, color_);
    D.draw(0, 3);
    D.endPass();
    float lum[4] = {0.18f, 0, 0, 0};
    if (!D.readback1x1(lumRT_, lum)) lum[0] = 0.18f / std::max(exposure_, 1e-3f);   // nothing yet: hold exposure
    float target = std::clamp(0.18f / std::max(lum[0], 1e-3f), 0.6f, 2.2f);
    exposure_ += (target - exposure_) * std::min(1.f, dt * 1.5f);
    float ex = exposure_ * userExposure;

    int bw = std::max(1, w_ / 4), bh = std::max(1, h_ / 4);
    if (bloom) {
        D.beginPass(bloomRT_[0], nullptr, false);
        D.setState(st);
        D.setShader(progBright_);
        float bp[4] = {ex, 0, 0, 0};
        D.setUniforms(1, bp, sizeof bp);
        D.setTexture(0, color_);
        D.draw(0, 3);
        D.endPass();
        for (int pass = 0; pass < 4; pass++) {
            int src = pass & 1, dst = src ^ 1;
            D.beginPass(bloomRT_[dst], nullptr, false);
            D.setState(st);
            D.setShader(progBlur_);
            D.setTexture(0, bloomTex_[src]);
            float dir[4] = {(pass & 1) ? 0.f : 1.5f / bw, (pass & 1) ? 1.5f / bh : 0.f, 0, 0};
            D.setUniforms(1, dir, sizeof dir);
            D.draw(0, 3);
            D.endPass();
        }
    }

    D.beginPass(nullptr, nullptr, false);
    D.setState(st);
    D.setShader(progTone_);
    D.setTexture(0, color_);
    D.setTexture(1, bloom ? bloomTex_[0] : D.white());
    float tp[4] = {ex, bloom ? 0.35f : 0.f, 0, 0};
    D.setUniforms(1, tp, sizeof tp);
    D.draw(0, 3);
}

} // namespace rf
