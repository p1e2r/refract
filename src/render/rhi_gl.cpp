// OpenGL 4.1 core backend of the RHI (fallback renderer).
#include "render/rhi.h"
#include "render/gl.h"
#include "render/shader_table.h"
#include "core/log.h"
#include <SDL3/SDL.h>
#include "imgui.h"
#include "imgui_impl_sdl3.h"
#include "imgui_impl_opengl3.h"
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace rf::rhi {
namespace {

struct GLTexture : Texture { GLuint id = 0; GLenum target = GL_TEXTURE_2D; };
struct GLBuffer : Buffer { GLuint id = 0; };
struct GLShader : Shader { GLuint prog = 0; };
struct GLTarget : RenderTarget { GLuint fbo = 0, depth = 0; };

GLenum cmpGL(Compare c) {
    static const GLenum t[] = {GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL, GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS};
    return t[(int)c];
}
GLenum opGL(StencilOp o) {
    static const GLenum t[] = {GL_KEEP, GL_ZERO, GL_REPLACE, GL_INCR, GL_DECR};
    return t[(int)o];
}

void applySampler(GLenum target, const SamplerDesc& s, bool hasMips) {
    GLenum mag = s.linear ? GL_LINEAR : GL_NEAREST;
    GLenum min = mag;
    if (s.mipmaps && hasMips) min = s.linear ? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST;
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, min);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, mag);
    glTexParameteri(target, GL_TEXTURE_WRAP_S, s.clampU ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    glTexParameteri(target, GL_TEXTURE_WRAP_T, s.clampV ? GL_CLAMP_TO_EDGE : GL_REPEAT);
    if (s.aniso) glTexParameterf(target, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.f);
}

class GLDevice final : public Device {
public:
    explicit GLDevice(SDL_Window* w) : win_(w) {}
    bool init();
    ~GLDevice() override;

    Backend backend() const override { return Backend::GL; }
    const char* description() const override { return desc_.c_str(); }
    bool supportsBC() const override { return glHasS3TC() && !bcDisabledByEnv(); }

    Texture* createTexture(const TextureDesc& d, const void* const* mipData, const size_t* mipSizes) override;
    void destroyTexture(Texture* t) override;
    Buffer* createBuffer(BufferKind kind, size_t bytes, const void* data) override;
    void destroyBuffer(Buffer* b) override;
    Shader* createShader(const char* vs, const char* fs, const VertexLayout& layout, const char* const samplerNames[8]) override;
    RenderTarget* createRenderTarget(Texture* color, bool depthStencil) override;
    void destroyRenderTarget(RenderTarget* rt) override;

    bool beginFrame(int w, int h) override { fbW_ = w; fbH_ = h; return true; }
    void endFrame() override;
    void setVsync(bool on) override { SDL_GL_SetSwapInterval(on ? 1 : 0); }
    void requestScreenshot(const std::string& path) override { shot_ = path; }
    void waitIdle() override { glFinish(); }

    void beginPass(RenderTarget* rt, const float* clearColor, bool clearDepthStencil) override;
    void endPass() override {}
    void setState(const RenderState& s) override { want_ = s; }
    void setShader(Shader* s) override { shader_ = static_cast<GLShader*>(s); }
    void setVertexBuffer(Buffer* b, size_t offset) override { vb_ = static_cast<GLBuffer*>(b); vbOff_ = offset; }
    void setIndexBuffer(Buffer* b) override { ib_ = static_cast<GLBuffer*>(b); }
    void setTexture(int slot, Texture* t, const SamplerDesc* ov) override;
    void setUniforms(int slot, const void* data, size_t bytes) override;
    void draw(int first, int count) override;
    void drawIndexed(int first, int count) override;
    void drawTransient(const void* v, size_t bytes, int count) override;
    void generateMips(Texture* t) override;
    bool updateTexture(Texture* t, int x, int y, int w, int h, const void* rgba8) override;
    bool readback1x1(RenderTarget* rt, float out[4]) override;

    void imguiInit(SDL_Window* w) override { ImGui_ImplSDL3_InitForOpenGL(w, ctx_); ImGui_ImplOpenGL3_Init("#version 410 core"); }
    void imguiNewFrame() override { ImGui_ImplOpenGL3_NewFrame(); }
    void imguiRender(ImDrawData* dd) override { ImGui_ImplOpenGL3_RenderDrawData(dd); dirtyAll(); }
    void imguiShutdown() override { ImGui_ImplOpenGL3_Shutdown(); }

private:
    void applyState(bool force = false);
    void prepareDraw(GLBuffer* vb, size_t vbOff);
    void dirtyAll() { forceState_ = true; boundProg_ = 0; attribsDirty_ = true; }

    SDL_Window* win_;
    SDL_GLContext ctx_ = nullptr;
    std::string desc_;
    GLuint vao_ = 0, ubo_ = 0, stream_ = 0;
    size_t uboSize_ = 4 << 20, uboOff_ = 0; GLint uboAlign_ = 256;
    RenderState want_, cur_; bool forceState_ = true;
    GLShader* shader_ = nullptr; GLuint boundProg_ = 0;
    GLBuffer* vb_ = nullptr; size_t vbOff_ = 0; GLBuffer* ib_ = nullptr;
    GLuint attrBuf_ = ~0u; size_t attrOff_ = ~(size_t)0; const VertexLayout* attrLayout_ = nullptr; bool attribsDirty_ = true;
    unsigned enabledAttribs_ = 0;
    int fbW_ = 0, fbH_ = 0;
    std::string shot_;
};

bool GLDevice::init() {
    ctx_ = SDL_GL_CreateContext(win_);
    if (!ctx_) { RF_LOG("GL context: %s", SDL_GetError()); return false; }
    SDL_GL_MakeCurrent(win_, ctx_);
    if (!loadGL()) { RF_LOG("OpenGL 4.1 is required"); return false; }
    int sb = 0; SDL_GL_GetAttribute(SDL_GL_STENCIL_SIZE, &sb);
    if (sb < 8) RF_LOG("warning: stencil bits = %d, portals need 8", sb);
    desc_ = std::string("OpenGL ") + (const char*)glGetString(GL_VERSION) + " / " + (const char*)glGetString(GL_RENDERER);
    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uboAlign_);
    if (uboAlign_ <= 0) uboAlign_ = 256;
    glGenBuffers(1, &ubo_);
    glBindBuffer(GL_UNIFORM_BUFFER, ubo_);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)uboSize_, nullptr, GL_STREAM_DRAW);
    glGenBuffers(1, &stream_);
    glDisable(GL_CULL_FACE);
    createDefaults();
    return true;
}

GLDevice::~GLDevice() {
    destroyTexture(white_); destroyTexture(dummyCube_);
    if (ubo_) glDeleteBuffers(1, &ubo_);
    if (stream_) glDeleteBuffers(1, &stream_);
    if (vao_) glDeleteVertexArrays(1, &vao_);
    if (ctx_) SDL_GL_DestroyContext(ctx_);
}

Texture* GLDevice::createTexture(const TextureDesc& d, const void* const* data, const size_t* sizes) {
    auto* t = new GLTexture; t->desc = d;
    glGenTextures(1, &t->id);
    if (d.type == TexType::CubeArray) {
        t->target = GL_TEXTURE_CUBE_MAP_ARRAY;
        glBindTexture(t->target, t->id);
        glTexImage3D(t->target, 0, GL_RGBA8, d.width, d.height, d.layers, 0, GL_RGBA, GL_UNSIGNED_BYTE, data ? data[0] : nullptr);
        SamplerDesc s = d.sampler; s.clampU = s.clampV = true;
        applySampler(t->target, s, false);
        return t;
    }
    glBindTexture(GL_TEXTURE_2D, t->id);
    GLenum cf = 0;
    switch (d.format) {
        case Format::BC1: cf = GL_COMPRESSED_RGB_S3TC_DXT1_EXT; break;
        case Format::BC1A: cf = GL_COMPRESSED_RGBA_S3TC_DXT1_EXT; break;
        case Format::BC2: cf = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT; break;
        case Format::BC3: cf = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT; break;
        default: break;
    }
    int levels = d.renderTarget ? 1 : std::max(1, d.mips);
    for (int l = 0; l < levels; l++) {
        int w = std::max(1, d.width >> l), h = std::max(1, d.height >> l);
        const void* p = data ? data[l] : nullptr;
        if (cf) glCompressedTexImage2D(GL_TEXTURE_2D, l, cf, w, h, 0, (GLsizei)sizes[l], p);
        else if (d.format == Format::RGBA16F) glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, p);
        else glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, p);
    }
    bool hasMips = d.mips > 1 || d.genMips;
    // generate before clamping MAX_LEVEL (glGenerateMipmap only fills levels up to MAX_LEVEL)
    if (d.genMips && !cf) glGenerateMipmap(GL_TEXTURE_2D);
    else if (!d.renderTarget) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
    applySampler(GL_TEXTURE_2D, d.sampler, hasMips);
    return t;
}

void GLDevice::destroyTexture(Texture* t) {
    if (!t) return;
    auto* g = static_cast<GLTexture*>(t);
    glDeleteTextures(1, &g->id);
    delete g;
}

Buffer* GLDevice::createBuffer(BufferKind kind, size_t bytes, const void* data) {
    auto* b = new GLBuffer; b->kind = kind; b->size = bytes;
    glGenBuffers(1, &b->id);
    GLenum tgt = kind == BufferKind::Index ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
    glBindBuffer(tgt, b->id);
    glBufferData(tgt, (GLsizeiptr)bytes, data, GL_STATIC_DRAW);
    attribsDirty_ = true;
    return b;
}

void GLDevice::destroyBuffer(Buffer* b) {
    if (!b) return;
    auto* g = static_cast<GLBuffer*>(b);
    glDeleteBuffers(1, &g->id);
    if (vb_ == g) vb_ = nullptr;
    if (ib_ == g) ib_ = nullptr;
    attribsDirty_ = true;
    delete g;
}

Shader* GLDevice::createShader(const char* vs, const char* fs, const VertexLayout& layout, const char* const samplers[8]) {
    const EmbeddedShader* v = findShader((std::string(vs) + ".vert").c_str());
    const EmbeddedShader* f = findShader((std::string(fs) + ".frag").c_str());
    auto* s = new GLShader; s->layout = layout; s->name = std::string(vs) + "/" + fs;
    if (!v || !f) { RF_LOG("shader %s: not embedded", s->name.c_str()); return s; }
    s->prog = compileProgram(v->glsl, f->glsl, s->name.c_str());   // prepends "#version 410 core"
    glUseProgram(s->prog);
    for (int i = 0; i < 8; i++) if (samplers && samplers[i]) {
        GLint loc = glGetUniformLocation(s->prog, samplers[i]);
        if (loc >= 0) glUniform1i(loc, i);
    }
    GLuint bi = glGetUniformBlockIndex(s->prog, "Pass"); if (bi != GL_INVALID_INDEX) glUniformBlockBinding(s->prog, bi, 0);
    bi = glGetUniformBlockIndex(s->prog, "Draw"); if (bi != GL_INVALID_INDEX) glUniformBlockBinding(s->prog, bi, 1);
    boundProg_ = 0;
    return s;
}

RenderTarget* GLDevice::createRenderTarget(Texture* color, bool ds) {
    auto* rt = new GLTarget; rt->color = color; rt->depthStencil = ds;
    rt->width = color->desc.width; rt->height = color->desc.height;
    glGenFramebuffers(1, &rt->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, static_cast<GLTexture*>(color)->id, 0);
    if (ds) {
        glGenRenderbuffers(1, &rt->depth); glBindRenderbuffer(GL_RENDERBUFFER, rt->depth);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, rt->width, rt->height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rt->depth);
    }
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) RF_LOG("GL: render target incomplete");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    return rt;
}

void GLDevice::destroyRenderTarget(RenderTarget* r) {
    if (!r) return;
    auto* rt = static_cast<GLTarget*>(r);
    glDeleteFramebuffers(1, &rt->fbo);
    if (rt->depth) glDeleteRenderbuffers(1, &rt->depth);
    delete rt;
}

void GLDevice::beginPass(RenderTarget* r, const float* clear, bool clearDS) {
    auto* rt = static_cast<GLTarget*>(r);
    glBindFramebuffer(GL_FRAMEBUFFER, rt ? rt->fbo : 0);
    glViewport(0, 0, rt ? rt->width : fbW_, rt ? rt->height : fbH_);
    GLbitfield bits = 0;
    if (clear) { glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); glClearColor(clear[0], clear[1], clear[2], clear[3]); bits |= GL_COLOR_BUFFER_BIT; }
    if (clearDS) { glDepthMask(GL_TRUE); glStencilMask(0xFF); glClearDepth(1.0); glClearStencil(0); bits |= GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT; }
    if (bits) glClear(bits);
    forceState_ = true;
}

void GLDevice::applyState(bool force) {
    const RenderState& s = want_;
    RenderState& c = cur_;
    force |= forceState_;
    forceState_ = false;
    if (force || s.depthTest != c.depthTest) { if (s.depthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST); }
    if (force || s.depthWrite != c.depthWrite) glDepthMask(s.depthWrite ? GL_TRUE : GL_FALSE);
    if (force || s.depthFunc != c.depthFunc) glDepthFunc(cmpGL(s.depthFunc));
    if (force || s.stencilTest != c.stencilTest) { if (s.stencilTest) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST); }
    if (force || s.stencilFunc != c.stencilFunc || s.stencilRef != c.stencilRef) glStencilFunc(cmpGL(s.stencilFunc), s.stencilRef, 0xFF);
    if (force || s.stencilFail != c.stencilFail || s.depthFail != c.depthFail || s.stencilPass != c.stencilPass)
        glStencilOp(opGL(s.stencilFail), opGL(s.depthFail), opGL(s.stencilPass));
    if (force) glStencilMask(0xFF);
    if (force || s.colorWrite != c.colorWrite) { GLboolean m = s.colorWrite ? GL_TRUE : GL_FALSE; glColorMask(m, m, m, m); }
    if (force || s.blend != c.blend) {
        if (s.blend == Blend::Off) glDisable(GL_BLEND);
        else { glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, s.blend == Blend::Additive ? GL_ONE : GL_ONE_MINUS_SRC_ALPHA); }
    }
    if (force || s.depthBias != c.depthBias || s.biasSlope != c.biasSlope || s.biasConst != c.biasConst) {
        if (s.depthBias) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(s.biasSlope, s.biasConst); }
        else glDisable(GL_POLYGON_OFFSET_FILL);
    }
    if (force) { glDisable(GL_CULL_FACE); glDisable(GL_SCISSOR_TEST); }
    c = s;
}

void GLDevice::setTexture(int slot, Texture* t, const SamplerDesc* ov) {
    auto* g = static_cast<GLTexture*>(t ? t : white_);
    glActiveTexture(GL_TEXTURE0 + slot);
    glBindTexture(g->target, g->id);
    if (ov && !(*ov == g->desc.sampler)) {
        g->desc.sampler = *ov;
        applySampler(g->target, *ov, g->desc.mips > 1 || g->desc.genMips);
    }
}

void GLDevice::setUniforms(int slot, const void* data, size_t bytes) {
    size_t off = (uboOff_ + (size_t)uboAlign_ - 1) / (size_t)uboAlign_ * (size_t)uboAlign_;
    glBindBuffer(GL_UNIFORM_BUFFER, ubo_);
    if (off + bytes > uboSize_) { glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)uboSize_, nullptr, GL_STREAM_DRAW); off = 0; }
    glBufferSubData(GL_UNIFORM_BUFFER, (GLintptr)off, (GLsizeiptr)bytes, data);
    glBindBufferRange(GL_UNIFORM_BUFFER, (GLuint)slot, ubo_, (GLintptr)off, (GLsizeiptr)bytes);
    uboOff_ = off + bytes;
}

void GLDevice::prepareDraw(GLBuffer* vb, size_t vbOff) {
    applyState();
    if (!shader_) return;
    if (boundProg_ != shader_->prog) { glUseProgram(shader_->prog); boundProg_ = shader_->prog; }
    glBindVertexArray(vao_);
    const VertexLayout& L = shader_->layout;
    GLuint id = vb ? vb->id : 0;
    if (attribsDirty_ || id != attrBuf_ || vbOff != attrOff_ || &L != attrLayout_) {
        unsigned want = 0;
        if (id) glBindBuffer(GL_ARRAY_BUFFER, id);
        for (int i = 0; i < L.count && id; i++) {
            const VertexAttr& a = L.attrs[i];
            want |= 1u << a.location;
            glEnableVertexAttribArray(a.location);
            glVertexAttribPointer(a.location, (int)a.fmt + 1, GL_FLOAT, GL_FALSE, L.stride, (void*)(uintptr_t)(vbOff + a.offset));
        }
        for (int i = 0; i < 16; i++) if ((enabledAttribs_ & (1u << i)) && !(want & (1u << i))) glDisableVertexAttribArray(i);
        enabledAttribs_ = want;
        attrBuf_ = id; attrOff_ = vbOff; attrLayout_ = &L; attribsDirty_ = false;
    }
}

void GLDevice::draw(int first, int count) {
    prepareDraw(vb_, vbOff_);
    glDrawArrays(GL_TRIANGLES, first, count);
}

void GLDevice::drawIndexed(int first, int count) {
    prepareDraw(vb_, vbOff_);
    if (ib_) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ib_->id);
    glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_INT, (void*)(intptr_t)(first * 4));
}

void GLDevice::drawTransient(const void* v, size_t bytes, int count) {
    glBindBuffer(GL_ARRAY_BUFFER, stream_);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)bytes, v, GL_STREAM_DRAW);
    GLBuffer tmp; tmp.id = stream_;
    attribsDirty_ = true;
    prepareDraw(&tmp, 0);
    attribsDirty_ = true;
    glDrawArrays(GL_TRIANGLES, 0, count);
}

void GLDevice::generateMips(Texture* t) {
    auto* g = static_cast<GLTexture*>(t);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g->id);
    glGenerateMipmap(GL_TEXTURE_2D);
}

bool GLDevice::updateTexture(Texture* t, int x, int y, int w, int h, const void* rgba8) {
    auto* g = static_cast<GLTexture*>(t);
    if (!g || g->target != GL_TEXTURE_2D || g->desc.format != Format::RGBA8 || w <= 0 || h <= 0) return false;
    GLint prev = 0;
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    glBindTexture(GL_TEXTURE_2D, g->id);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba8);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
    return true;
}

bool GLDevice::readback1x1(RenderTarget* r, float out[4]) {
    auto* rt = static_cast<GLTarget*>(r);
    glBindFramebuffer(GL_FRAMEBUFFER, rt->fbo);
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, out);
    return true;
}

void GLDevice::endFrame() {
    if (!shot_.empty()) {
        int w = fbW_, h = fbH_;
        std::vector<uint8_t> px((size_t)w * h * 4), flip(px.size());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        for (int y = 0; y < h; y++) std::memcpy(&flip[(size_t)y * w * 4], &px[(size_t)(h - 1 - y) * w * 4], (size_t)w * 4);
        writePng(shot_, flip.data(), w, h);
        shot_.clear();
    }
    SDL_GL_SwapWindow(win_);
    uboOff_ = 0;
    glBindBuffer(GL_UNIFORM_BUFFER, ubo_);
    glBufferData(GL_UNIFORM_BUFFER, (GLsizeiptr)uboSize_, nullptr, GL_STREAM_DRAW);   // orphan per frame
}

} // namespace

Device* createGLDevice(SDL_Window* win) {
    auto* d = new GLDevice(win);
    if (!d->init()) { delete d; return nullptr; }
    return d;
}

} // namespace rf::rhi
