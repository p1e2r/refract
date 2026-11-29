#pragma once
// Refract gel rendering (clean-room, MIT): paint overlay pass over painted world faces (samples the paint atlas that
// parallels the lightmap atlas), paint blobs as lit sphere sprites, and beams (turret laser sight + tracers).
// The overlay is drawn right after the opaque world in every portal recursion level (same clip plane / stencil).
#include "core/math.h"
#include "render/rhi.h"
#include <string>
#include <vector>

namespace rf {

class PaintSystem;
class WorldRenderer;
class MaterialSystem;
class Vfs;
struct Bsp;
struct DynLight;
struct TurretBeam;

// Optional game textures/materials (first existing entry is used; else procedural). Configurable in one place.
struct PaintLookTable {
    std::vector<std::string> gelNoise;      // greyscale splat/noise texture (VTF, "materials/<name>.vtf")
    std::vector<std::string> gelBump;       // normal map for the gel surface
    std::vector<std::string> laserMaterial; // turret laser sight (VMT; its $basetexture is used, additive)
    std::vector<std::string> blobTexture;   // paint blob sprite
    static const PaintLookTable& defaults();
};

class PaintRenderer {
public:
    void init();
    void build(const PaintSystem& paint, const WorldRenderer& world, const Bsp& bsp, MaterialSystem& ms, Vfs& vfs);
    void destroy();
    void update(const PaintSystem& paint);    // upload dirty paint texels, refresh draw list (outside or inside a pass)
    void drawSurfaces(const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base, const std::vector<DynLight>* lights,
                      float exposure, float time);
    void drawEffects(const Mat4& vp, Vec3 eye, Vec3 camLeft, Vec3 camUp, Vec4 clip, const rhi::RenderState& base,
                     const PaintSystem& paint, const std::vector<TurretBeam>& beams, float exposure, float time);
    int drawnFaces() const { return drawn_; }
private:
    rhi::Shader* surf_ = nullptr;
    rhi::Shader* fx_ = nullptr;
    rhi::Buffer* vbo_ = nullptr;
    rhi::Texture* atlas_ = nullptr;
    rhi::Texture* noise_ = nullptr; rhi::Texture* bump_ = nullptr; rhi::Texture* laser_ = nullptr; rhi::Texture* blob_ = nullptr;
    const WorldRenderer* world_ = nullptr;
    std::vector<int> faceFirst_, faceCount_;    // per PaintSystem face
    std::vector<std::pair<int, int>> ranges_;   // merged vertex ranges of painted faces
    uint32_t builtVersion_ = ~0u;
    int aw_ = 0, ah_ = 0, drawn_ = 0;
    bool envOn_ = false;
};

} // namespace rf
