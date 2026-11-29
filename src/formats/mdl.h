#pragma once
// Source model reader: .mdl (v44-v49) + .vvd (v4) + .dx90.vtx (v7). Clean-room implementation.
// Produces a flat triangle mesh per body-part/model/mesh for LOD 0 (every model of every body part; pick the
// ones to draw with MdlModel::bodyPartModel). Animation data: see formats/mdl_anim.h (MdlModel::anim).
#include "core/math.h"
#include "core/vfs.h"
#include <memory>
#include <string>
#include <vector>

namespace rf {

struct MdlVertex {
    float pos[3];
    float nrm[3];
    float uv[2];
    float tangent[4];     // xyz + sign (from VVD tangent block if present, else zeros)
    uint8_t bone[3];      // up to 3 bone indices
    float weight[3];
    uint8_t numBones;
};

struct MdlMesh {
    int material = 0;             // index into MdlModel::materials (skin family 0 already applied by the reader)
    std::vector<uint32_t> indices; // into MdlModel::vertices, triangle list
    std::vector<uint32_t> vtxToVertex; // LOD 0: per strip group in order, each VTX vertex's model-vertex index
                                       // (same index space as `indices`); this is the order .vhv colors use
    int bodyPart = 0, model = 0;       // which body part / model (bodygroup choice) this mesh belongs to
};

struct MdlBone {
    std::string name;
    int parent = -1;
    Vec3 pos;                     // bind pose, parent-relative
    float quat[4];                // x y z w, parent-relative
    float poseToBone[12];         // 3x4 row-major
    Vec3 rot;                     // bind pose as RadianEuler (base for animated rotations)
    Vec3 posScale{0, 0, 0}, rotScale{0, 0, 0};   // animation value scales
    uint32_t flags = 0;
};

struct MdlBodyPart {
    std::string name;
    int base = 1;                         // body value = sum(modelIndex * base)
    std::vector<std::string> models;      // model names (a "blank" model has no meshes)
};

struct MdlAnimSet;

struct MdlModel {
    std::string name;
    int version = 0;
    uint32_t flags = 0;
    uint32_t checksum = 0;                    // .mdl header checksum (matches .vhv)
    Vec3 hullMin, hullMax, viewMin, viewMax;
    std::vector<MdlVertex> vertices;          // LOD 0, already in model space for the bind pose
    std::vector<MdlMesh> meshes;
    std::vector<std::string> materials;       // resolved material names, without "materials/" and ".vmt";
                                              // chosen by trying each cdmaterials dir + texture name until the .vmt exists in the Vfs
    std::vector<std::vector<int>> skins;      // skin families: skins[family][i] = material index for texture slot i
    std::vector<MdlBone> bones;
    std::vector<std::string> sequences;       // sequence labels
    std::vector<MdlBodyPart> bodyParts;
    std::shared_ptr<const MdlAnimSet> anim;   // sequences + animation data (null if the model has none)
    bool isStatic() const { return bones.size() <= 1; }
    // Model index chosen for body part `part` by a "body" value (Source: (body / base) % numModels).
    int bodyPartModel(int body, int part) const {
        if (part < 0 || part >= (int)bodyParts.size() || bodyParts[part].models.empty()) return 0;
        int b = bodyParts[part].base > 0 ? bodyParts[part].base : 1;
        return (body < 0 ? 0 : body / b) % (int)bodyParts[part].models.size();
    }
};

// path like "models/props/foo.mdl" (normalized). Reads .mdl, .vvd and .dx90.vtx (falls back to .vtx / .dx80.vtx / .sw.vtx).
// Returns false and sets err on failure. Never reads out of bounds.
bool loadMdl(Vfs& vfs, const std::string& path, MdlModel& out, std::string& err);

} // namespace rf
