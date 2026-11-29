#pragma once
// HDR scene target + auto exposure + bloom + filmic tonemap. The scene is rendered linear into an
// RGBA16F target (with depth/stencil for portals), then resolved to the window.
#include "render/rhi.h"

namespace rf {

class PostFX {
public:
    ~PostFX() { destroy(); }
    void init();
    void resize(int w, int h);
    void beginScene(int w, int h);     // begins the HDR scene pass (cleared)
    void endScene(float dt, float userExposure, bool bloom);   // resolves into the window pass (left open for UI)
    float exposure() const { return exposure_; }
private:
    void destroy();
    int w_ = 0, h_ = 0;
    rhi::Texture* color_ = nullptr;
    rhi::RenderTarget* scene_ = nullptr;
    rhi::Texture* bloomTex_[2] = {};
    rhi::RenderTarget* bloomRT_[2] = {};
    rhi::Texture* lumTex_ = nullptr;
    rhi::RenderTarget* lumRT_ = nullptr;
    rhi::Shader *progBright_ = nullptr, *progBlur_ = nullptr, *progTone_ = nullptr, *progLum_ = nullptr;
    float exposure_ = 1.f;
};

}
