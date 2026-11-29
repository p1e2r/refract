#pragma once
#include "core/vfs.h"
#include "formats/keyvalues.h"
#include <string>
#include <unordered_map>
#include "render/rhi.h"

namespace rf {

struct GpuTexture { rhi::Texture* id = nullptr; int w = 0, h = 0; bool alpha = false; };

struct Material {
    std::string name;
    std::string shader;          // lowercased
    rhi::Texture* base = nullptr; rhi::Texture* base2 = nullptr;  // base2 for WorldVertexTransition
    int texW = 512, texH = 512;
    bool translucent = false, alphaTest = false, additive = false;
    bool noPortal = false;       // %noportal
    bool noDraw = false;         // tools/nodraw-ish
    bool sky = false;
    bool unlit = false;          // UnlitGeneric / no lightmap
    bool blend = false;          // WorldVertexTransition
    bool water = false;
    float alpha = 1.f;
    float color[3] = {1, 1, 1};
    rhi::Texture* bump = nullptr;  // $bumpmap / $normalmap (tangent space, DirectX-style)
    bool hasEnvmap = false;      // $envmap (env_cubemap -> nearest map cubemap)
    float envTint[3] = {1, 1, 1};
    bool envMaskInBaseAlpha = false;   // $basealphaenvmapmask
    bool envMaskInNormalAlpha = false; // $normalmapalphaenvmapmask
    bool selfIllum = false;      // $selfillum (mask in base alpha)
    bool noCull = false;         // $nocull
    bool decal = false;          // $decal
};

class MaterialSystem {
public:
    explicit MaterialSystem(Vfs& vfs) : vfs_(vfs) {}
    ~MaterialSystem();
    void init();
    // name like "concrete/wall01" (no "materials/" prefix, no ext). Never null.
    Material* get(const std::string& name);
    rhi::Texture* whiteTex() const { return white_; }
    rhi::Texture* loadTexture(const std::string& name, GpuTexture* info = nullptr); // "materials/<name>.vtf"
    void clear();   // drop all (between maps)
    int maxTexDim = 1024;
private:
    KV loadVmt(const std::string& path, int depth);
    Vfs& vfs_;
    std::unordered_map<std::string, Material*> mats_;
    std::unordered_map<std::string, GpuTexture> texs_;
    rhi::Texture* white_ = nullptr; rhi::Texture* missing_ = nullptr;
};

} // namespace rf
