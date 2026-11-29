#pragma once
// Particle systems from the user's own .pcf files (DmeParticleSystemDefinition in binary/text DMX).
// Clean-room implementation: behaviour of each operator is written from its name and parameter
// names as they appear in the files; nothing is taken from Valve code.
#include "core/math.h"
#include "core/vfs.h"
#include "formats/dmx.h"
#include "render/materials.h"
#include "render/rhi.h"
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rf {

// ---- VTF "sheet" resource (tag 0x10,0,0): sprite-sheet sequences used by animated particle sprites.
struct SpriteSheet {
    struct Frame { float duration = 0; float rect[4][4] = {}; };   // per sample: uMin vMin uMax vMax
    struct Sequence { bool clamp = false; float total = 0; std::vector<Frame> frames; };
    std::vector<Sequence> seqs;   // indexed by sequence number (missing numbers have no frames)
    int samples = 1;              // images per frame (1 for version 0 sheets, 4 for version 1)
    bool empty() const { return seqs.empty(); }
};
// Finds and parses the sheet resource of a VTF (7.3+ resource directory). False if there is none / it is malformed.
bool parseVtfSheet(const uint8_t* data, size_t size, SpriteSheet& out);

class ParticleManager {
public:
    using Handle = uint32_t;   // 0 = invalid

    void init(Vfs* vfs, MaterialSystem* ms);   // needs the RHI device (creates the shader)
    // Manifest: "particles_manifest" { "file" "particles/x.pcf" ... } ('!' prefix = preload; all are indexed).
    int loadManifest(const std::string& path);
    // Per map: global manifest (once), then "maps/<map>_particles.txt". Drops instances and material refs
    // (the MaterialSystem is cleared between maps).
    void loadMap(const std::string& map);
    bool loadFile(const std::string& pcfPath);           // index one .pcf's definitions
    bool has(const std::string& name) const;
    std::vector<std::string> definitionNames() const;

    Handle spawn(const std::string& name, Vec3 origin, Vec3 angles = {});
    void stop(Handle h);                                  // stop emitting; dies when its particles are gone
    void destroy(Handle h);                               // remove immediately
    void stopAll();
    void clear();                                         // destroy every instance
    bool alive(Handle h) const;
    void setControlPoint(Handle h, int index, Vec3 pos);
    void setControlPointOrientation(Handle h, int index, Vec3 angles);

    void update(float dt);
    // Draw all live systems for one view (call inside the scene pass). clip: world plane, keeps dot(xyz,p) >= w.
    void draw(const Mat4& vp, Vec3 eye, Vec4 clip, const rhi::RenderState& base, float exposure = 1.f);

    struct Stats { int files = 0, definitions = 0, systems = 0, particles = 0, drawn = 0, unknownFunctions = 0; };
    Stats stats() const;

    struct Def; struct Instance;
    ParticleManager();
    ~ParticleManager();
    ParticleManager(const ParticleManager&) = delete;
    ParticleManager& operator=(const ParticleManager&) = delete;
private:
    Def* find(const std::string& name);
    bool precache(Def& d);
    Instance* get(Handle h) const;
    Instance* create(Def& d, Instance* parent, float delay);
    void destroyInstance(Instance* in);
    void simulate(Instance& in, float dt);
    void emit(Instance& in, int count);
    void drawInstance(Instance& in, const Mat4& vp, Vec3 eye, Vec3 right, Vec3 up, Vec3 fwd, Vec4 clip,
                      const rhi::RenderState& base, float exposure);

    Vfs* vfs_ = nullptr;
    MaterialSystem* ms_ = nullptr;
    rhi::Shader* prog_ = nullptr;
    std::vector<std::shared_ptr<dmx::Document>> docs_;
    std::unordered_map<std::string, std::unique_ptr<Def>> defs_;   // lowercase name
    std::unordered_set<std::string> loadedFiles_;
    bool globalLoaded_ = false;
    std::vector<std::unique_ptr<Instance>> instances_;
    std::unordered_map<Handle, Instance*> byHandle_;
    Handle nextHandle_ = 1;
    std::unordered_set<std::string> unknownLogged_;
    std::unordered_map<std::string, std::shared_ptr<SpriteSheet>> sheets_;
    std::vector<float> verts_;
    mutable Stats stats_;
    uint32_t seed_ = 0x9E3779B9u;
};

} // namespace rf
