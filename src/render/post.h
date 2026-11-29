#pragma once
// HDR scene target + auto exposure + bloom + filmic tonemap. The scene is rendered linear into an
// RGBA16F target (with depth/stencil for portals), then resolved to the window.
namespace rf {

class PostFX {
public:
    void init();
    void resize(int w, int h);
    void beginScene(int w, int h);     // binds the HDR framebuffer
    void endScene(float dt, float userExposure, bool bloom);   // resolves to the default framebuffer
    float exposure() const { return exposure_; }
private:
    void destroy();
    int w_ = 0, h_ = 0;
    unsigned fbo_ = 0, color_ = 0, depth_ = 0;
    unsigned bloomFbo_[2] = {0, 0}, bloomTex_[2] = {0, 0};
    unsigned lumFbo_ = 0, lumTex_ = 0;
    unsigned progBright_ = 0, progBlur_ = 0, progTone_ = 0, progLum_ = 0, vao_ = 0;
    float exposure_ = 1.f;
};

}
