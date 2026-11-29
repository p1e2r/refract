#pragma once
#include "formats/mdl.h"
#include "render/materials.h"
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

struct GpuModel {
    bool ok = false;
    rhi::Buffer* vbo = nullptr; rhi::Buffer* ibo = nullptr;
    struct Part { int first, count, material; };
    std::vector<Part> parts;
    std::vector<std::vector<Material*>> skins;   // [skin][materialIndex]
    std::vector<Material*> mats;                  // default
    Vec3 mins, maxs;
};

// One drawable instance (static prop, dynamic prop, cube...).
struct ModelInstance {
    GpuModel* model = nullptr;
    Mat4 xform;                 // model -> world
    int skin = 0;
    Vec3 ambient{1, 1, 1};      // linear light at the prop (sampled from the world)
    Vec3 tint{1, 1, 1};
    Vec3 center; float radius = 64;   // world bounds for culling / sorting
};

class ModelRenderer {
public:
    void init();
    GpuModel* get(Vfs& vfs, MaterialSystem& ms, const std::string& path);  // cached; never null (ok=false on failure)
    void clear();
    const std::vector<struct DynLight>* lights = nullptr;
    void draw(const std::vector<ModelInstance>& list, const Mat4& vp, Vec3 eye, Vec4 clip, bool translucent, MaterialSystem& ms, float exposure,
              const rhi::RenderState& base);
private:
    rhi::Shader* prog_ = nullptr;
    std::unordered_map<std::string, std::unique_ptr<GpuModel>> cache_;
};

// Source angles (pitch yaw roll, degrees) + origin → model matrix (model space is Source's: X fwd, Y left, Z up).
Mat4 sourceTransform(Vec3 origin, Vec3 angles, float scale = 1.f);

} // namespace rf
