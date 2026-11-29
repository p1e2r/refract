// Source model reader (.mdl v44-49 + .vvd v4 + .dx90.vtx v7). Clean-room, written from format knowledge.
#include "formats/mdl.h"
#include "formats/mdl_anim.h"
#include <cstring>

namespace rf {
namespace {

struct Rd {
    const uint8_t* d;
    size_t n;
    bool range(int64_t off, int64_t count, int64_t stride) const {
        if (off < 0 || count < 0 || stride < 0) return false;
        if (count != 0 && stride != 0 && count > (int64_t(1) << 40) / stride) return false;
        return uint64_t(off) <= n && uint64_t(count) * uint64_t(stride) <= n - uint64_t(off);
    }
    template <class T> bool get(int64_t off, T& v) const {
        if (!range(off, 1, sizeof(T))) return false;
        std::memcpy(&v, d + off, sizeof(T));
        return true;
    }
    int32_t i32(int64_t off, bool& ok) const { int32_t v = 0; if (!get(off, v)) ok = false; return v; }
    float f32(int64_t off, bool& ok) const { float v = 0; if (!get(off, v)) ok = false; return v; }
    uint16_t u16(int64_t off, bool& ok) const { uint16_t v = 0; if (!get(off, v)) ok = false; return v; }
    uint8_t u8(int64_t off, bool& ok) const { uint8_t v = 0; if (!get(off, v)) ok = false; return v; }
    Vec3 vec3(int64_t off, bool& ok) const { return {f32(off, ok), f32(off + 4, ok), f32(off + 8, ok)}; }
    bool cstr(int64_t off, std::string& s) const {
        if (off < 0 || uint64_t(off) >= n) return false;
        size_t i = size_t(off);
        while (i < n && d[i]) i++;
        if (i >= n) return false;
        s.assign(reinterpret_cast<const char*>(d + off), i - size_t(off));
        return true;
    }
};

struct MeshRef { int material; int vertOff; int numVerts; };
struct ModelRef { bool present = false; int baseVert = 0; std::vector<MeshRef> meshes; };
struct PartRef { std::vector<ModelRef> models; };

constexpr int kVertSize = 48;

bool fail(std::string& err, const std::string& m) { err = m; return false; }

// Parse the VTX with a given strip-group/strip stride. Commits to `out` only on full success.
bool parseVtx(const Rd& r, int sgStride, int stripStride, const std::vector<PartRef>& parts,
              size_t vertexCount, std::vector<std::vector<uint32_t>>& out,
              std::vector<std::vector<uint32_t>>& vtxOut, std::string& err) {
    bool ok = true;
    int32_t numBodyParts = r.i32(28, ok), bpOff = r.i32(32, ok);
    if (!ok) return fail(err, "vtx: truncated header");
    if (size_t(numBodyParts) != parts.size() || numBodyParts < 0) return fail(err, "vtx: body part count mismatch");
    if (!r.range(bpOff, numBodyParts, 8)) return fail(err, "vtx: bad body part table");
    std::vector<std::vector<uint32_t>> result, vtxResult;
    for (int bi = 0; bi < numBodyParts; bi++) {
        bool any = false;
        for (auto& pm : parts[bi].models) any |= pm.present;
        if (!any) continue;
        int64_t bp = int64_t(bpOff) + int64_t(bi) * 8;
        int32_t numModels = r.i32(bp, ok), modelOff = r.i32(bp + 4, ok);
        if (!ok || numModels < int32_t(parts[bi].models.size()) || !r.range(bp + modelOff, numModels, 8))
            return fail(err, "vtx: bad model table");
      for (int mo = 0; mo < int(parts[bi].models.size()); mo++) {
        const ModelRef& pm = parts[bi].models[size_t(mo)];
        if (!pm.present) continue;
        int64_t md = bp + modelOff + int64_t(mo) * 8;
        int32_t numLods = r.i32(md, ok), lodOff = r.i32(md + 4, ok);
        if (!ok || numLods < 1 || !r.range(md + lodOff, numLods, 12)) return fail(err, "vtx: bad lod table");
        int64_t lod = md + lodOff;
        int32_t numMeshes = r.i32(lod, ok), meshOff = r.i32(lod + 4, ok);
        if (!ok || numMeshes != int32_t(pm.meshes.size())) return fail(err, "vtx: mesh count mismatch");
        if (!r.range(lod + meshOff, numMeshes, 9)) return fail(err, "vtx: bad mesh table");
        for (int mi = 0; mi < numMeshes; mi++) {
            int64_t me = lod + meshOff + int64_t(mi) * 9;
            int32_t numSg = r.i32(me, ok), sgOff = r.i32(me + 4, ok);
            if (!ok || numSg < 0 || !r.range(me + sgOff, numSg, sgStride)) return fail(err, "vtx: bad strip group table");
            const MeshRef& mr = pm.meshes[mi];
            std::vector<uint32_t> idxOut, vtxMap;
            for (int si = 0; si < numSg; si++) {
                int64_t sg = me + sgOff + int64_t(si) * sgStride;
                int32_t nv = r.i32(sg, ok), vo = r.i32(sg + 4, ok), ni = r.i32(sg + 8, ok), io = r.i32(sg + 12, ok),
                        ns = r.i32(sg + 16, ok), so = r.i32(sg + 20, ok);
                if (!ok || nv < 0 || ni < 0 || ns < 0) return fail(err, "vtx: bad strip group");
                if (!r.range(sg + vo, nv, 9) || !r.range(sg + io, ni, 2) || !r.range(sg + so, ns, stripStride))
                    return fail(err, "vtx: strip group arrays out of range");
                // resolve group vertices to VVD indices
                std::vector<uint32_t> gv(static_cast<size_t>(nv), 0u);
                for (int v = 0; v < nv; v++) {
                    uint16_t orig = r.u16(sg + vo + int64_t(v) * 9 + 4, ok);
                    if (mr.numVerts > 0 && orig >= mr.numVerts) return fail(err, "vtx: vertex id beyond mesh vertex count");
                    int64_t fin = int64_t(pm.baseVert) + mr.vertOff + orig;
                    if (fin < 0 || size_t(fin) >= vertexCount) return fail(err, "vtx: vertex id beyond vvd vertex count");
                    gv[size_t(v)] = uint32_t(fin);
                }
                vtxMap.insert(vtxMap.end(), gv.begin(), gv.end());
                for (int t = 0; t < ns; t++) {
                    int64_t st = sg + so + int64_t(t) * stripStride;
                    int32_t sni = r.i32(st, ok), sio = r.i32(st + 4, ok);
                    uint8_t flags = r.u8(st + 18, ok);
                    if (!ok || sni < 0 || sio < 0 || int64_t(sio) + sni > ni) return fail(err, "vtx: strip index range invalid");
                    std::vector<uint32_t> loc(static_cast<size_t>(sni), 0u);
                    for (int k = 0; k < sni; k++) {
                        uint16_t li = r.u16(sg + io + (int64_t(sio) + k) * 2, ok);
                        if (li >= nv) return fail(err, "vtx: index beyond group vertices");
                        loc[size_t(k)] = gv[li];
                    }
                    auto tri = [&](uint32_t a, uint32_t b, uint32_t c) {
                        if (a == b || b == c || a == c) return;
                        idxOut.push_back(a); idxOut.push_back(b); idxOut.push_back(c);
                    };
                    if (flags & 0x2) {
                        for (int k = 0; k + 2 < sni; k++) {
                            if (k & 1) tri(loc[k + 1], loc[k], loc[k + 2]);
                            else tri(loc[k], loc[k + 1], loc[k + 2]);
                        }
                    } else if (flags & 0x1) {
                        if (sni % 3 != 0) return fail(err, "vtx: trilist strip index count not multiple of 3");
                        for (int k = 0; k + 2 < sni; k += 3) tri(loc[k], loc[k + 1], loc[k + 2]);
                    } else if (sni > 0) {
                        return fail(err, "vtx: unknown strip flags");
                    }
                }
            }
            result.push_back(std::move(idxOut));
            vtxResult.push_back(std::move(vtxMap));
        }
      }
    }
    out = std::move(result);
    vtxOut = std::move(vtxResult);
    return true;
}

} // namespace

bool loadMdl(Vfs& vfs, const std::string& pathIn, MdlModel& out, std::string& err) {
    out = MdlModel{};
    std::string path = normalizePath(pathIn);
    std::string base = path;
    if (base.size() > 4 && base.compare(base.size() - 4, 4, ".mdl") == 0) base.resize(base.size() - 4);

    auto mdlB = vfs.read(base + ".mdl");
    if (!mdlB) return fail(err, "mdl: cannot read " + base + ".mdl");
    auto vvdB = vfs.read(base + ".vvd");
    if (!vvdB) return fail(err, "mdl: cannot read " + base + ".vvd");
    std::optional<Bytes> vtxB;
    for (const char* ext : {".dx90.vtx", ".vtx", ".dx80.vtx", ".sw.vtx"}) {
        vtxB = vfs.read(base + ext);
        if (vtxB) break;
    }
    if (!vtxB) return fail(err, "mdl: cannot read " + base + ".dx90.vtx");

    Rd m{mdlB->data(), mdlB->size()}, vv{vvdB->data(), vvdB->size()}, vt{vtxB->data(), vtxB->size()};
    bool ok = true;

    // ---- MDL header ----
    if (m.n < 408) return fail(err, "mdl: file too small for header");
    if (std::memcmp(m.d, "IDST", 4) != 0) return fail(err, "mdl: bad magic");
    int32_t version = m.i32(4, ok), checksum = m.i32(8, ok);
    if (version < 44 || version > 49) return fail(err, "mdl: unsupported version " + std::to_string(version));
    out.version = version;
    out.checksum = uint32_t(checksum);
    {
        char nm[65] = {0};
        std::memcpy(nm, m.d + 12, 64);
        out.name = nm;
    }
    out.hullMin = m.vec3(104, ok); out.hullMax = m.vec3(116, ok);
    out.viewMin = m.vec3(128, ok); out.viewMax = m.vec3(140, ok);
    out.flags = uint32_t(m.i32(152, ok));
    int32_t numBones = m.i32(156, ok), boneIdx = m.i32(160, ok);
    int32_t numSeq = m.i32(188, ok), seqIdx = m.i32(192, ok);
    int32_t numTex = m.i32(204, ok), texIdx = m.i32(208, ok);
    int32_t numCd = m.i32(212, ok), cdIdx = m.i32(216, ok);
    int32_t numSkinRef = m.i32(220, ok), numSkinFam = m.i32(224, ok), skinIdx = m.i32(228, ok);
    int32_t numBody = m.i32(232, ok), bodyIdx = m.i32(236, ok);
    if (!ok) return fail(err, "mdl: truncated header");

    // ---- bones ----
    if (numBones < 0 || !m.range(boneIdx, numBones, 216)) return fail(err, "mdl: bone table out of range");
    for (int i = 0; i < numBones; i++) {
        int64_t b = int64_t(boneIdx) + int64_t(i) * 216;
        MdlBone bone;
        int32_t nameOff = m.i32(b, ok);
        if (!m.cstr(b + nameOff, bone.name)) return fail(err, "mdl: bad bone name");
        bone.parent = m.i32(b + 4, ok);
        if (bone.parent < -1 || bone.parent >= numBones) return fail(err, "mdl: bad bone parent");
        bone.pos = m.vec3(b + 32, ok);
        for (int k = 0; k < 4; k++) bone.quat[k] = m.f32(b + 44 + k * 4, ok);
        bone.rot = m.vec3(b + 60, ok);
        bone.posScale = m.vec3(b + 72, ok);
        bone.rotScale = m.vec3(b + 84, ok);
        for (int k = 0; k < 12; k++) bone.poseToBone[k] = m.f32(b + 96 + k * 4, ok);
        bone.flags = uint32_t(m.i32(b + 160, ok));
        if (!ok) return fail(err, "mdl: truncated bone");
        out.bones.push_back(std::move(bone));
    }

    // ---- textures / cdtextures ----
    if (numTex < 0 || !m.range(texIdx, numTex, 64)) return fail(err, "mdl: texture table out of range");
    if (numCd < 0 || !m.range(cdIdx, numCd, 4)) return fail(err, "mdl: cdtexture table out of range");
    std::vector<std::string> cd;
    for (int i = 0; i < numCd; i++) {
        int32_t o = m.i32(int64_t(cdIdx) + i * 4, ok);
        std::string s;
        if (!m.cstr(o, s)) return fail(err, "mdl: bad cdtexture string");
        cd.push_back(s);
    }
    for (int i = 0; i < numTex; i++) {
        int64_t t = int64_t(texIdx) + int64_t(i) * 64;
        int32_t no = m.i32(t, ok);
        std::string tex;
        if (!m.cstr(t + no, tex)) return fail(err, "mdl: bad texture name");
        auto strip = [](std::string p) {
            p = normalizePath(p);
            if (p.compare(0, 10, "materials/") == 0) p.erase(0, 10);
            return p;
        };
        std::string chosen;
        bool found = false;
        std::vector<std::string> cands;
        for (auto& d : cd) cands.push_back(strip(d + "/" + tex));
        cands.push_back(strip(tex));
        for (auto& c : cands) {
            if (vfs.exists("materials/" + c + ".vmt")) { chosen = c; found = true; break; }
        }
        if (!found) chosen = cands.empty() ? strip(tex) : cands[0];
        out.materials.push_back(chosen);
    }

    // ---- skins ----
    if (numSkinFam < 0 || numSkinRef < 0) return fail(err, "mdl: bad skin counts");
    if (numSkinFam > 0 && numSkinRef > 0) {
        if (!m.range(skinIdx, int64_t(numSkinFam) * numSkinRef, 2)) return fail(err, "mdl: skin table out of range");
        for (int f = 0; f < numSkinFam; f++) {
            std::vector<int> row;
            for (int s = 0; s < numSkinRef; s++) {
                int16_t v = int16_t(m.u16(int64_t(skinIdx) + (int64_t(f) * numSkinRef + s) * 2, ok));
                if (v < 0 || v >= numTex) return fail(err, "mdl: skin entry references missing texture");
                row.push_back(v);
            }
            out.skins.push_back(std::move(row));
        }
    } else {
        std::vector<int> row;
        for (int i = 0; i < numTex; i++) row.push_back(i);
        out.skins.push_back(std::move(row));
        numSkinRef = numTex;
    }

    // ---- sequences (best effort; label only) ----
    if (numSeq > 0 && numSeq < 100000 && m.range(seqIdx, numSeq, 212)) {
        for (int i = 0; i < numSeq; i++) {
            int64_t s = int64_t(seqIdx) + int64_t(i) * 212;
            bool ok2 = true;
            int32_t lo = m.i32(s + 4, ok2);
            std::string lbl;
            if (!ok2 || !m.cstr(s + lo, lbl)) { out.sequences.clear(); break; }
            out.sequences.push_back(lbl);
        }
    }

    // ---- body parts (every model; the renderer picks one per part from the "body" value) ----
    if (numBody < 0 || !m.range(bodyIdx, numBody, 16)) return fail(err, "mdl: bodypart table out of range");
    std::vector<PartRef> parts(static_cast<size_t>(numBody));
    struct MeshOwner { int mat, part, model; };
    std::vector<MeshOwner> meshMat; // skin-applied material per mesh, in VTX walk order
    for (int bi = 0; bi < numBody; bi++) {
        int64_t bp = int64_t(bodyIdx) + int64_t(bi) * 16;
        int32_t nameOff = m.i32(bp, ok), nModels = m.i32(bp + 4, ok), bodyBase = m.i32(bp + 8, ok), modelIdx = m.i32(bp + 12, ok);
        if (!ok || nModels < 0 || nModels > 4096) return fail(err, "mdl: bad bodypart");
        MdlBodyPart bpOut;
        m.cstr(bp + nameOff, bpOut.name);
        bpOut.base = bodyBase > 0 ? bodyBase : 1;
        if (nModels == 0) { out.bodyParts.push_back(std::move(bpOut)); continue; }
        if (!m.range(bp + modelIdx, nModels, 148)) return fail(err, "mdl: model table out of range");
        parts[size_t(bi)].models.resize(size_t(nModels));
        for (int mo = 0; mo < nModels; mo++) {
            int64_t md = bp + modelIdx + int64_t(mo) * 148;
            char mn[65] = {0};
            std::memcpy(mn, m.d + md, 64);
            bpOut.models.push_back(mn);
            int32_t nMeshes = m.i32(md + 72, ok), meshIdx = m.i32(md + 76, ok), vertIdx = m.i32(md + 84, ok);
            if (!ok || nMeshes < 0 || vertIdx < 0 || vertIdx % kVertSize != 0) return fail(err, "mdl: bad model");
            if (nMeshes == 0) continue;
            if (!m.range(md + meshIdx, nMeshes, 116)) return fail(err, "mdl: mesh table out of range");
            ModelRef& mr = parts[size_t(bi)].models[size_t(mo)];
            mr.present = true;
            mr.baseVert = vertIdx / kVertSize;
            for (int k = 0; k < nMeshes; k++) {
                int64_t me = md + meshIdx + int64_t(k) * 116;
                int32_t mat = m.i32(me, ok), nv = m.i32(me + 8, ok), vo = m.i32(me + 12, ok);
                if (!ok || mat < 0 || mat >= numSkinRef || nv < 0 || vo < 0) return fail(err, "mdl: bad mesh");
                mr.meshes.push_back({mat, vo, nv});
                meshMat.push_back({out.skins[0][size_t(mat)], bi, mo});
            }
        }
        out.bodyParts.push_back(std::move(bpOut));
    }

    // ---- VVD ----
    if (vv.n < 64 || std::memcmp(vv.d, "IDSV", 4) != 0) return fail(err, "vvd: bad magic or too small");
    int32_t vvdVer = vv.i32(4, ok), vvdSum = vv.i32(8, ok), vvdLods = vv.i32(12, ok);
    int32_t lod0Verts = vv.i32(16, ok), numFix = vv.i32(48, ok), fixStart = vv.i32(52, ok);
    int32_t vertStart = vv.i32(56, ok), tanStart = vv.i32(60, ok);
    if (!ok || vvdVer != 4) return fail(err, "vvd: unsupported version");
    if (vvdSum != checksum) return fail(err, "vvd: checksum does not match mdl");
    if (vvdLods < 1 || lod0Verts < 0 || numFix < 0) return fail(err, "vvd: bad header");
    if (!vv.range(vertStart, lod0Verts, kVertSize) && numFix == 0) return fail(err, "vvd: vertex data out of range");
    bool haveTan = tanStart > 0;

    std::vector<std::pair<int64_t, int64_t>> runs; // (sourceVertexID, count)
    int64_t total = 0;
    if (numFix > 0) {
        if (!vv.range(fixStart, numFix, 12)) return fail(err, "vvd: fixup table out of range");
        for (int i = 0; i < numFix; i++) {
            int64_t f = int64_t(fixStart) + int64_t(i) * 12;
            int32_t lod = vv.i32(f, ok), src = vv.i32(f + 4, ok), cnt = vv.i32(f + 8, ok);
            if (!ok || src < 0 || cnt < 0) return fail(err, "vvd: bad fixup");
            if (lod < 0) continue;
            if (!vv.range(int64_t(vertStart) + int64_t(src) * kVertSize, cnt, kVertSize))
                return fail(err, "vvd: fixup vertices out of range");
            runs.push_back({src, cnt});
            total += cnt;
            if (total > (int64_t(1) << 26)) return fail(err, "vvd: too many vertices");
        }
    } else {
        runs.push_back({0, lod0Verts});
        total = lod0Verts;
    }
    if (haveTan) {
        int64_t maxV = 0;
        for (auto& run : runs) maxV = std::max(maxV, run.first + run.second);
        if (!vv.range(tanStart, maxV, 16)) return fail(err, "vvd: tangent data out of range");
    }
    out.vertices.reserve(size_t(total));
    for (auto& run : runs) {
        for (int64_t i = 0; i < run.second; i++) {
            int64_t vi = run.first + i;
            int64_t o = int64_t(vertStart) + vi * kVertSize;
            MdlVertex v{};
            for (int k = 0; k < 3; k++) {
                v.weight[k] = vv.f32(o + k * 4, ok);
                v.bone[k] = vv.u8(o + 12 + k, ok);
            }
            v.numBones = vv.u8(o + 15, ok);
            for (int k = 0; k < 3; k++) { v.pos[k] = vv.f32(o + 16 + k * 4, ok); v.nrm[k] = vv.f32(o + 28 + k * 4, ok); }
            v.uv[0] = vv.f32(o + 40, ok); v.uv[1] = vv.f32(o + 44, ok);
            if (haveTan && vv.range(int64_t(tanStart) + vi * 16, 1, 16))
                for (int k = 0; k < 4; k++) v.tangent[k] = vv.f32(int64_t(tanStart) + vi * 16 + k * 4, ok);
            if (!ok) return fail(err, "vvd: truncated vertex");
            out.vertices.push_back(v);
        }
    }

    // ---- VTX ----
    if (vt.n < 36) return fail(err, "vtx: file too small");
    int32_t vtxVer = vt.i32(0, ok), vtxSum = vt.i32(16, ok);
    if (vtxVer != 7) return fail(err, "vtx: unsupported version");
    if (vtxSum != checksum) return fail(err, "vtx: checksum does not match mdl");

    struct Combo { int sg, st; };
    std::vector<Combo> combos = version >= 49 ? std::vector<Combo>{{33, 35}, {25, 27}, {33, 27}, {25, 35}}
                                              : std::vector<Combo>{{25, 27}, {33, 35}, {25, 35}, {33, 27}};
    std::vector<std::vector<uint32_t>> meshIdxs, meshVtx;
    std::string firstErr;
    bool parsed = false;
    for (auto& c : combos) {
        std::string e;
        if (parseVtx(vt, c.sg, c.st, parts, out.vertices.size(), meshIdxs, meshVtx, e)) { parsed = true; break; }
        if (firstErr.empty()) firstErr = e;
    }
    if (!parsed) return fail(err, firstErr.empty() ? "vtx: parse failed" : firstErr);
    if (meshIdxs.size() != meshMat.size()) return fail(err, "vtx: mesh count mismatch");
    for (size_t i = 0; i < meshIdxs.size(); i++) {
        if (meshIdxs[i].empty()) continue;
        MdlMesh mm;
        mm.material = meshMat[i].mat;
        mm.bodyPart = meshMat[i].part;
        mm.model = meshMat[i].model;
        mm.indices = std::move(meshIdxs[i]);
        mm.vtxToVertex = std::move(meshVtx[i]);
        out.meshes.push_back(std::move(mm));
    }
    // ---- animation (never fatal: models without usable animation data render in their bind pose)
    if (numBones > 1 || numSeq > 0) {
        auto shared = std::make_shared<const Bytes>(std::move(*mdlB));
        auto set = loadMdlAnimations(vfs, base, shared);
        if (set && !set->sequences.empty()) out.anim = std::move(set);
    }
    err.clear();
    return true;
}

} // namespace rf
