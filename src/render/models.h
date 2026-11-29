#pragma once
#include "formats/mdl.h"
#include "formats/mdl_anim.h"
#include "render/materials.h"
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace rf {

constexpr int kMaxGpuBones = 128;   // bone palette size of the skinned model shader (model_skin.vert)

struct GpuModel {
    bool ok = false;
    rhi::Buffer* vbo = nullptr; rhi::Buffer* ibo = nullptr;
    rhi::Buffer* vboSkin = nullptr;               // skinned vertex layout (bone indices + weights); null for static models
    struct Part { int first, count, material; int bodyPart = 0, model = 0; };
    std::vector<Part> parts;
    std::shared_ptr<const MdlAnimSet> anim;       // sequences + animation data (null: none)
    std::vector<MdlBodyPart> bodyParts;           // bodygroups ("body" value -> model per part)
    bool multiBody = false;                       // some body part has more than one model
    bool skinnable = false;                       // >1 bone, animated, and vboSkin built
    int sequenceCount() const { return anim ? (int)anim->sequences.size() : 0; }
    // Sequence by label / activity (case-insensitive), -1 if none.
    int findSequence(const std::string& name) const { return anim ? anim->findSequence(name) : -1; }
    int findSequenceContaining(const std::string& sub) const { return anim ? anim->findSequenceContaining(sub) : -1; }
    const MdlSequence* sequence(int i) const { return anim && i >= 0 && i < (int)anim->sequences.size() ? &anim->sequences[(size_t)i] : nullptr; }
    // Bodygroup helpers: body value = sum(modelIndex(part) * base(part)).
    bool partVisible(int body, const Part& p) const {
        if (!multiBody || p.bodyPart < 0 || p.bodyPart >= (int)bodyParts.size()) return true;
        const MdlBodyPart& bp = bodyParts[(size_t)p.bodyPart];
        int b = bp.base > 0 ? bp.base : 1;
        return (body < 0 ? 0 : body / b) % std::max<int>(1, (int)bp.models.size()) == p.model;
    }
    int bodygroupCount() const { return (int)bodyParts.size(); }
    int bodygroupIndex(const std::string& name) const;            // by body part name, -1 if none
    // Body value with body part `group` switched to model `value` (others unchanged).
    int withBodygroup(int body, int group, int value) const;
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
    int body = 0;               // bodygroup selection ("body" keyvalue)
    std::vector<float> palette; // skinning palette (3x4 row-major per bone, see poseInstance); empty = static fast path
};

// Evaluate sequence `seq` at `cycle` (0..1) into inst.palette (poseParams: user units, indexed by MdlAnimSet::poseParams,
// may be null). Clears the palette (static path) when the model is not skinnable or the sequence is invalid / has no motion.
void poseInstance(ModelInstance& inst, int seq, float cycle, const float* poseParams = nullptr);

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
    rhi::Shader* skinProg_ = nullptr;
    std::unordered_map<std::string, std::unique_ptr<GpuModel>> cache_;
};

// Source angles (pitch yaw roll, degrees) + origin → model matrix (model space is Source's: X fwd, Y left, Z up).
Mat4 sourceTransform(Vec3 origin, Vec3 angles, float scale = 1.f);

} // namespace rf
