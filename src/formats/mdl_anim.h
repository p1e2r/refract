#pragma once
// Source model skeletal animation (.mdl v44-v49 sequences + animation descs + per-bone animation data, optional
// external .ani animation blocks, $includemodel animation sources). Clean-room implementation written from
// format knowledge; MIT.
//
// Data model:
//   MdlAnimFile  - one .mdl (the model itself = files[0], or an $includemodel) with its bones and animation descs.
//                  Raw .mdl/.ani bytes are kept (shared) and decoded on demand, like the engine does.
//   MdlSequence  - a playable sequence: label/activity, flags (looping...), a blend grid of animation indices
//                  (into its file's anims), pose-parameter axes, per-bone weights and events.
//   Pose         - per model bone parent-relative position + quaternion.
// Evaluation: poseSequence(set, seq, cycle) -> boneToWorld() -> skinningMatrices() (world * poseToBone).
#include "formats/mdl.h"
#include <memory>
#include <string>
#include <vector>

namespace rf {

struct Quat { float x = 0, y = 0, z = 0, w = 1; };
Quat quatNormalize(Quat q);
Quat quatMul(Quat a, Quat b);
Quat quatBlend(Quat a, Quat b, float t);       // normalized lerp along the shortest arc
Quat quatFromEuler(Vec3 radianEuler);           // RadianEuler: x about X, y about Y, z about Z; R = Rz * Ry * Rx
Quat quatFromAxisAngle(Vec3 axis, float rad);

// 3x4 row-major affine matrix (rotation | translation), same memory layout as MdlBone::poseToBone.
struct Mat34 {
    float m[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};
    static Mat34 fromQuatPos(Quat q, Vec3 p);
    static Mat34 fromArray(const float a[12]);
    Mat34 operator*(const Mat34& b) const;
    Vec3 point(Vec3 v) const;
    Vec3 dir(Vec3 v) const;
    Vec3 origin() const { return {m[0][3], m[1][3], m[2][3]}; }
};

// Packed formats used by animation data (exposed for tests).
float halfToFloat(uint16_t h);
Quat decodeQuat48(const uint8_t* p);   // x:16 y:16 z:15 wneg:1
Quat decodeQuat64(const uint8_t* p);   // x:21 y:21 z:21 wneg:1
Vec3 decodeVector48(const uint8_t* p); // 3 x float16

// mstudioanimdesc_t flags / mstudioseqdesc_t flags we care about
constexpr uint32_t kMdlLooping = 0x0001;
constexpr uint32_t kMdlDelta = 0x0004;
constexpr uint32_t kMdlAllZeros = 0x0020;
constexpr uint32_t kMdlFrameAnim = 0x0040;   // frame-major encoding (best effort, unverified on real files)

struct MdlAnimDesc {
    std::string name;
    float fps = 30.f;
    uint32_t flags = 0;
    int numFrames = 1;
    int animBlock = 0;           // 0: inline in the .mdl; >0: block of the .ani file; -1: no data
    int64_t animIndex = 0;       // relative to the desc (block 0) or to the block's data start
    int sectionFrames = 0;       // >0: data split in sections of this many frames
    int64_t sectionTable = -1;   // absolute .mdl offset of {int animblock; int animindex;}[]
    int64_t descOffset = 0;      // absolute .mdl offset of this desc
};

struct MdlEvent { float cycle = 0; int event = 0; int type = 0; std::string name, options; };

struct MdlSequence {
    std::string label, activity;
    uint32_t flags = 0;
    int activityWeight = 0;
    int file = 0;                 // index into MdlAnimSet::files (its anims / bone table)
    int groupSize[2] = {1, 1};
    int param[2] = {-1, -1};      // index into MdlAnimSet::poseParams (already remapped for include files)
    float paramStart[2] = {0, 0}, paramEnd[2] = {0, 0};
    std::vector<int> anims;       // groupSize[0] * groupSize[1]; anims[y * groupSize[0] + x]
    std::vector<float> boneWeights; // per model bone (empty = all 1)
    std::vector<MdlEvent> events;
    float fadeIn = 0.2f, fadeOut = 0.2f;
    int numFrames = 1;            // of anims[0]
    float fps = 30.f;             // of anims[0]
    bool looping() const { return (flags & kMdlLooping) != 0; }
    float duration() const { return numFrames > 1 && fps > 0 ? float(numFrames - 1) / fps : 0.f; }
};

struct MdlPoseParam { std::string name; uint32_t flags = 0; float start = 0, end = 1, loop = 0; };

struct MdlAnimFile {
    std::string path;
    std::shared_ptr<const Bytes> mdl, ani;
    std::vector<std::pair<int64_t, int64_t>> aniBlocks;   // [block] = (datastart, dataend) in the .ani
    std::vector<MdlBone> bones;
    std::vector<int> boneMap;                             // file bone -> model bone (-1: absent)
    std::vector<MdlAnimDesc> anims;
};

struct MdlAnimSet {
    std::vector<MdlAnimFile> files;        // [0] = the model itself
    std::vector<MdlSequence> sequences;    // own sequences first, then $includemodel ones (new labels only)
    std::vector<MdlPoseParam> poseParams;
    std::vector<std::string> warnings;
    const std::vector<MdlBone>& bones() const { return files[0].bones; }
    // Case-insensitive label match, then activity name match; -1 if none.
    int findSequence(const std::string& name) const;
    // First sequence whose label contains `sub` (case-insensitive); -1 if none.
    int findSequenceContaining(const std::string& sub) const;
    bool hasMotion() const;               // any animation with more than one frame
};

// Parse animation data of an already-loaded .mdl (bytes + optional .ani bytes). Bones are parsed from the
// .mdl again (same layout as loadMdl). Appends sequences/pose params; file gets index `fileIndex`.
bool parseMdlAnimFile(std::shared_ptr<const Bytes> mdl, std::shared_ptr<const Bytes> ani, MdlAnimSet& set,
                      std::string& err);
// Name of the external animation block file referenced by a .mdl header ("" if none), normalized.
std::string mdlAnimBlockName(const Bytes& mdl);
// Build the full animation set for a model: own data, .ani file (via its header name or <base>.ani) and
// $includemodel files (recursively, bone-mapped by name). Never fails hard: problems go to set->warnings.
std::shared_ptr<MdlAnimSet> loadMdlAnimations(Vfs& vfs, const std::string& base, std::shared_ptr<const Bytes> mdl);

// ---- pose evaluation
struct MdlPose {
    std::vector<Vec3> pos;
    std::vector<Quat> q;
};
void poseBind(const MdlAnimSet& set, MdlPose& out);
// Evaluate animation `anim` of file `file` at `frame` (0..numFrames-1, fractional) over `out` (model bones).
// Bones without data in the animation are set to their default (or identity for delta animations).
// Returns false if the data is unavailable (e.g. missing .ani) - `out` is left unchanged then.
bool poseAnim(const MdlAnimSet& set, int file, int anim, float frame, MdlPose& out);
// Full sequence: blend grid (pose parameters in user units, null = all 0), bone weights, delta sequences.
void poseSequence(const MdlAnimSet& set, int seq, float cycle, MdlPose& out, const float* poseParams = nullptr);
void boneToWorld(const std::vector<MdlBone>& bones, const MdlPose& pose, std::vector<Mat34>& world);
// Skinning palette: world[i] * poseToBone[i], 12 floats (3x4 row-major) per bone.
void skinningMatrices(const std::vector<MdlBone>& bones, const std::vector<Mat34>& world, std::vector<float>& out);
// Cycle after `seconds` of playback at `rate`: wraps for looping sequences, clamps to 1 otherwise.
float sequenceCycleAt(const MdlSequence& s, float seconds, float rate = 1.f, bool* finished = nullptr);

} // namespace rf
