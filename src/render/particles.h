#pragma once
// Particle systems from the user's own .pcf files (DmeParticleSystemDefinition in binary/text DMX).
// Clean-room implementation: behaviour of each operator is written from its name and parameter
// names as they appear in the files; nothing is taken from Valve code.
#include "core/math.h"
#include "core/vfs.h"
#include "formats/dmx.h"
#include "formats/vtf_sheet.h"
#include "render/materials.h"
#include "render/rhi.h"
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rf {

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
    // Call once per rendered frame before the first draw(): resets the per-frame vertex budget shared by all
    // views (portal views get at most half of what is left, so the main view always has room).
    void beginFrame();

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
    std::unordered_map<std::string, std::unique_ptr<Def>> defs_;   // lowercase name
    std::unordered_set<std::string> loadedFiles_;
    bool globalLoaded_ = false;
    bool mapMode_ = false;                                          // loading a per-map manifest
    std::unordered_map<std::string, std::unique_ptr<Def>> shadowed_; // global defs replaced by the current map's files
    std::unordered_set<std::string> mapDefs_, mapFiles_;            // names / files added by the current map
    size_t frameBudget_ = 3u << 20, drawBudget_ = 0;                                        // bytes of transient vertices left this frame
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
