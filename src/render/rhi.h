#pragma once
// Refract render hardware interface: a small, GL-like immediate API with two backends —
// Vulkan (default; MoltenVK on macOS) and OpenGL 4.1 core (fallback). Renderers set state, bind
// resources and draw; the Vulkan backend turns state into cached pipelines / descriptor sets.
//
// Conventions shared by both backends:
//  - Matrices are GL-style (column-major, clip z in -1..1); shaders fix up clip space for Vulkan.
//  - Uniform block "Pass" = slot 0, "Draw" = slot 1 (std140), textures in slots 0..7.
//  - Resource state is sticky (like GL) until changed.
#include <cstddef>
#include <cstdint>
#include <string>

struct SDL_Window;
struct ImDrawData;

namespace rf::rhi {

enum class Backend { GL, Vulkan };

enum class Format : uint8_t { RGBA8, RGBA16F, BC1, BC1A, BC2, BC3, D24S8 };
enum class TexType : uint8_t { Tex2D, CubeArray };

struct SamplerDesc {
    bool linear = true;      // mag/min filter
    bool mipmaps = true;     // trilinear when the texture has mips
    bool clampU = false, clampV = false;
    bool aniso = false;      // 8x anisotropic if supported
    bool operator==(const SamplerDesc&) const = default;
};

struct TextureDesc {
    TexType type = TexType::Tex2D;
    Format format = Format::RGBA8;
    int width = 1, height = 1;
    int layers = 1;          // CubeArray: number of cubes * 6
    int mips = 1;            // number of levels provided (or allocated for render targets)
    bool renderTarget = false;
    bool genMips = false;    // generate the full chain from level 0 at upload
    SamplerDesc sampler;
};


enum class Compare : uint8_t { Never, Less, Equal, LEqual, Greater, NotEqual, GEqual, Always };
enum class StencilOp : uint8_t { Keep, Zero, Replace, Incr, Decr };   // Incr/Decr clamp (GL_INCR/GL_DECR)
enum class Blend : uint8_t { Off, Alpha, Additive };                  // Alpha: SA,1-SA  Additive: SA,1

struct RenderState {
    bool depthTest = true, depthWrite = true;
    Compare depthFunc = Compare::LEqual;
    bool stencilTest = false;
    Compare stencilFunc = Compare::Always;
    uint8_t stencilRef = 0;
    StencilOp stencilFail = StencilOp::Keep, depthFail = StencilOp::Keep, stencilPass = StencilOp::Keep;
    bool colorWrite = true;
    Blend blend = Blend::Off;
    bool depthBias = false;
    float biasSlope = 0, biasConst = 0;   // glPolygonOffset(factor, units)
};

enum class AttrFmt : uint8_t { F1, F2, F3, F4 };
struct VertexAttr { uint8_t location; AttrFmt fmt; uint16_t offset; };
struct VertexLayout {
    uint16_t stride = 0;
    uint8_t count = 0;
    VertexAttr attrs[8] = {};
};

enum class BufferKind : uint8_t { Vertex, Index };   // index buffers are uint32

// Resource objects are created/destroyed by the Device; backends derive from these.
struct Texture { TextureDesc desc; };
struct Buffer { BufferKind kind = BufferKind::Vertex; size_t size = 0; };
struct Shader { VertexLayout layout; std::string name; };
struct RenderTarget { Texture* color = nullptr; bool depthStencil = false; int width = 0, height = 0; };

// Per-view constants (shader block "Pass", slot 0). Must match src/render/shaders/pass.glsl.
struct PassUniforms {
    float vp[16];
    float clip[4];
    float eye[4];          // xyz, w = exposure
    int32_t misc[4];       // x = dynamic light count
    float lightPos[8][4];
    float lightColor[8][4];
    float lightDir[8][4];
};

class Device {
public:
    virtual ~Device() = default;
    virtual Backend backend() const = 0;
    virtual const char* description() const = 0;
    virtual bool supportsBC() const = 0;

    // ---- resources
    // data: one pointer per mip level (CubeArray: level 0 holds all layers, face-major). May be null.
    virtual Texture* createTexture(const TextureDesc& d, const void* const* mipData = nullptr, const size_t* mipSizes = nullptr) = 0;
    virtual void destroyTexture(Texture* t) = 0;
    virtual Buffer* createBuffer(BufferKind kind, size_t bytes, const void* data) = 0;
    virtual void destroyBuffer(Buffer* b) = 0;
    // vs/fs: embedded shader base names, e.g. ("post", "post_tone") -> post.vert + post_tone.frag.
    // samplerNames[slot]: GLSL sampler names (GL binds them to units by name), may be null entries.
    virtual Shader* createShader(const char* vs, const char* fs, const VertexLayout& layout,
                                 const char* const samplerNames[8]) = 0;
    // color: RGBA16F/RGBA8 render-target texture; depthStencil: adds a D24S8-class attachment
    virtual RenderTarget* createRenderTarget(Texture* color, bool depthStencil) = 0;
    virtual void destroyRenderTarget(RenderTarget* rt) = 0;

    // ---- frame
    virtual bool beginFrame(int w, int h) = 0;   // false: skip this frame (e.g. minimized)
    virtual void endFrame() = 0;                 // ends the open pass, presents
    virtual void setVsync(bool on) = 0;
    virtual void requestScreenshot(const std::string& path) = 0;   // saved at endFrame (incl. UI)
    virtual void waitIdle() = 0;

    // ---- passes. clearColor == nullptr keeps contents. rt == nullptr is the window.
    virtual void beginPass(RenderTarget* rt, const float* clearColor, bool clearDepthStencil) = 0;
    virtual void endPass() = 0;

    // ---- state + draws (inside a pass)
    virtual void setState(const RenderState& s) = 0;
    virtual void setShader(Shader* s) = 0;
    virtual void setVertexBuffer(Buffer* b, size_t offset = 0) = 0;
    virtual void setIndexBuffer(Buffer* b) = 0;
    virtual void setTexture(int slot, Texture* t, const SamplerDesc* samplerOverride = nullptr) = 0;
    virtual void setUniforms(int slot, const void* data, size_t bytes) = 0;
    virtual void draw(int firstVertex, int count) = 0;
    virtual void drawIndexed(int firstIndex, int count) = 0;
    virtual void drawTransient(const void* vertices, size_t bytes, int count) = 0;   // per-frame streamed vertices

    // ---- misc
    virtual void generateMips(Texture* t) = 0;     // outside a pass
    // Replace a rectangle of mip 0 of an RGBA8 2D texture (tightly packed rows, top row first). Callable any time
    // (Vulkan records it on the upload queue ahead of this frame). Returns false if unsupported for `t`.
    virtual bool updateTexture(Texture* t, int x, int y, int w, int h, const void* rgba8) { (void)t; (void)x; (void)y; (void)w; (void)h; (void)rgba8; return false; }
    // Read texel (0,0) of a float render target (outside a pass). Vulkan returns the value from a
    // previous frame (no GPU stall); false if nothing is available yet.
    virtual bool readback1x1(RenderTarget* rt, float out[4]) = 0;

    // ---- Dear ImGui
    virtual void imguiInit(SDL_Window* win) = 0;
    virtual void imguiNewFrame() = 0;
    virtual void imguiRender(ImDrawData* dd) = 0;   // inside the window pass
    virtual void imguiShutdown() = 0;

    // shared helpers
    Texture* white() const { return white_; }
    Texture* dummyCubeArray() const { return dummyCube_; }
protected:
    void createDefaults();
    Texture* white_ = nullptr;
    Texture* dummyCube_ = nullptr;
};

// Global device (set once at startup).
Device& dev();
void setDevice(Device* d);

// Helpers shared by backends
bool bcDisabledByEnv();   // REFRACT_NO_BC=1 forces the CPU DXT-decode path (testing)
uint16_t floatToHalf(float f);
bool writePng(const std::string& path, const uint8_t* rgba, int w, int h);   // rows top-first
int mipCount(int w, int h);

// Backend factories (window must be created with the matching SDL flag).
Device* createGLDevice(SDL_Window* win);              // null on failure
Device* createVulkanDevice(SDL_Window* win, bool validation, std::string& err);

// Called before creating the window for Vulkan: points SDL at a bundled loader/MoltenVK when present.
void prepareVulkanLoader();

} // namespace rf::rhi
