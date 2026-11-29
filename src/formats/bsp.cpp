#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include "formats/bsp.h"
#include "core/log.h"
#include "core/lzma.h"
#include <cstring>
#include <cstdlib>
#include <sstream>

namespace rf {

namespace {
struct Lump { int ofs = 0, len = 0, ver = 0; const uint8_t* ptr = nullptr; };

// l.ptr/l.len describe the (already decompressed, bounds-checked) lump payload.
template <class T> bool readArr(const Bytes&, const Lump& l, size_t stride, std::vector<T>& out,
                                void (*conv)(const uint8_t*, T&)) {
    if (l.len <= 0) return true;
    if (!l.ptr) return false;
    size_t n = (size_t)l.len / stride;
    out.resize(n);
    for (size_t i = 0; i < n; i++) conv(l.ptr + i * stride, out[i]);
    return true;
}
template <class T> T rd(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }
Vec3 rv3(const uint8_t* p) { return {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)}; }
}

std::string BspEntity::get(const std::string& k, const std::string& def) const {
    auto it = kv.find(k); return it == kv.end() ? def : it->second;
}
Vec3 BspEntity::vec(const std::string& k, Vec3 def) const {
    auto it = kv.find(k); if (it == kv.end()) return def;
    Vec3 v; if (std::sscanf(it->second.c_str(), "%f %f %f", &v.x, &v.y, &v.z) == 3) return v;
    return def;
}

const std::string& Bsp::texName(int ti) const {
    static const std::string empty;
    if (ti < 0 || ti >= (int)texinfo.size()) return empty;
    int td = texinfo[ti].texdata;
    if (td < 0 || td >= (int)texdata.size()) return empty;
    int id = texdata[td].nameId;
    if (id < 0 || id >= (int)texNames.size()) return empty;
    return texNames[id];
}

std::vector<BspEntity> parseEntityLump(const std::string& t) {
    std::vector<BspEntity> out;
    size_t i = 0, n = t.size();
    auto skipWs = [&] { while (i < n && (unsigned char)t[i] <= ' ') i++; };
    auto readQuoted = [&](std::string& s) -> bool {
        skipWs(); if (i >= n || t[i] != '"') return false; i++;
        size_t st = i; while (i < n && t[i] != '"') i++;
        s.assign(t, st, i - st); if (i < n) i++; return true;
    };
    while (i < n) {
        skipWs(); if (i >= n) break;
        if (t[i] != '{') { i++; continue; }
        i++;
        BspEntity e;
        while (true) {
            skipWs(); if (i >= n) break;
            if (t[i] == '}') { i++; break; }
            std::string k, v;
            if (!readQuoted(k)) { i++; continue; }
            if (!readQuoted(v)) break;
            std::string lk = k; for (auto& c : lk) c = (char)std::tolower((unsigned char)c);
            e.all.emplace_back(lk, v);
            if (!e.kv.count(lk)) e.kv[lk] = v;
        }
        out.push_back(std::move(e));
    }
    return out;
}

bool loadBsp(const Bytes& d, Bsp& b, std::string& err) {
    if (d.size() < 1036 || std::memcmp(d.data(), "VBSP", 4) != 0) { err = "not a VBSP file"; return false; }
    b.version = rd<int>(d.data() + 4);
    if (b.version < 19 || b.version > 21) { err = "unsupported BSP version " + std::to_string(b.version); return false; }

    // lump_t is normally {ofs,len,ver,fourCC}; some v21 branches use {ver,ofs,len,fourCC}.
    Lump L[64];
    auto parseLumps = [&](bool alt) {
        int bad = 0;
        for (int i = 0; i < 64; i++) {
            const uint8_t* p = d.data() + 8 + i * 16;
            int a = rd<int>(p), c1 = rd<int>(p + 4), c2 = rd<int>(p + 8);
            if (!alt) L[i] = {a, c1, c2}; else L[i] = {c1, c2, a};
            if (L[i].len < 0 || L[i].ofs < 0 || (L[i].len > 0 && (size_t)L[i].ofs + L[i].len > d.size())) bad++;
            else if (L[i].len > 0 && L[i].ofs < 1036) bad++;
        }
        return bad;
    };
    if (parseLumps(false) > 0) {
        if (parseLumps(true) > 0) { err = "corrupt lump directory"; return false; }
        RF_LOG("bsp: using alternate lump_t layout");
    }
    // Resolve each lump's payload pointer; LZMA-compressed lumps are decompressed into owned storage.
    std::vector<Bytes> storage;
    storage.reserve(64);
    for (int i = 0; i < 64; i++) {
        if (L[i].len <= 0) { L[i].len = 0; continue; }
        L[i].ptr = d.data() + L[i].ofs;
        if (L[i].len >= 4 && std::memcmp(L[i].ptr, "LZMA", 4) == 0 && i != LUMP_PAKFILE) {
            Bytes dec;
            if (decompressValveLzma(L[i].ptr, (size_t)L[i].len, dec) && dec.size() <= 0x7FFFFFFF) {
                storage.push_back(std::move(dec));
                L[i].ptr = storage.back().data();
                L[i].len = (int)storage.back().size();
                if (L[i].len == 0) L[i].ptr = nullptr;
            } else {
                RF_LOG("bsp: lump %d is LZMA-compressed but failed to decompress, ignoring", i);
                L[i].len = 0; L[i].ptr = nullptr;
            }
        }
    }

    bool ok = true;
    ok &= readArr<BspPlane>(d, L[LUMP_PLANES], 20, b.planes, [](const uint8_t* p, BspPlane& o) {
        o.n = rv3(p); o.d = rd<float>(p + 12); o.type = rd<int>(p + 16); });
    ok &= readArr<Vec3>(d, L[LUMP_VERTEXES], 12, b.verts, [](const uint8_t* p, Vec3& o) { o = rv3(p); });
    ok &= readArr<int>(d, L[LUMP_SURFEDGES], 4, b.surfedges, [](const uint8_t* p, int& o) { o = rd<int>(p); });
    ok &= readArr<std::array<uint16_t,2>>(d, L[LUMP_EDGES], 4, b.edges, [](const uint8_t* p, std::array<uint16_t,2>& o) {
        o[0] = rd<uint16_t>(p); o[1] = rd<uint16_t>(p + 2); });
    ok &= readArr<BspTexInfo>(d, L[LUMP_TEXINFO], 72, b.texinfo, [](const uint8_t* p, BspTexInfo& o) {
        std::memcpy(o.tv, p, 32); std::memcpy(o.lv, p + 32, 32); o.flags = rd<int>(p + 64); o.texdata = rd<int>(p + 68); });
    ok &= readArr<BspTexData>(d, L[LUMP_TEXDATA], 32, b.texdata, [](const uint8_t* p, BspTexData& o) {
        o.reflectivity = rv3(p); o.nameId = rd<int>(p + 12); o.width = rd<int>(p + 16); o.height = rd<int>(p + 20); });
    Lump fl = L[LUMP_FACES].len > 0 ? L[LUMP_FACES] : L[LUMP_FACES_HDR];
    ok &= readArr<BspFace>(d, fl, 56, b.faces, [](const uint8_t* p, BspFace& o) {
        o.plane = rd<uint16_t>(p); o.side = p[2]; o.onNode = p[3]; o.firstEdge = rd<int>(p + 4);
        o.numEdges = rd<short>(p + 8); o.texinfo = rd<short>(p + 10); o.dispinfo = rd<short>(p + 12);
        o.fogId = rd<short>(p + 14); std::memcpy(o.styles, p + 16, 4); o.lightofs = rd<int>(p + 20);
        o.area = rd<float>(p + 24); o.lmMins[0] = rd<int>(p + 28); o.lmMins[1] = rd<int>(p + 32);
        o.lmSize[0] = rd<int>(p + 36); o.lmSize[1] = rd<int>(p + 40); });
    ok &= readArr<BspModel>(d, L[LUMP_MODELS], 48, b.models, [](const uint8_t* p, BspModel& o) {
        o.mins = rv3(p); o.maxs = rv3(p + 12); o.origin = rv3(p + 24);
        o.headnode = rd<int>(p + 36); o.firstFace = rd<int>(p + 40); o.numFaces = rd<int>(p + 44); });
    ok &= readArr<BspBrush>(d, L[LUMP_BRUSHES], 12, b.brushes, [](const uint8_t* p, BspBrush& o) {
        o.firstSide = rd<int>(p); o.numSides = rd<int>(p + 4); o.contents = rd<uint32_t>(p + 8); });
    ok &= readArr<BspBrushSide>(d, L[LUMP_BRUSHSIDES], 8, b.brushSides, [](const uint8_t* p, BspBrushSide& o) {
        o.plane = rd<uint16_t>(p); o.texinfo = rd<short>(p + 2); o.dispinfo = rd<short>(p + 4); o.bevel = p[6]; o.thin = p[7]; });
    ok &= readArr<BspDispInfo>(d, L[LUMP_DISPINFO], 176, b.disps, [](const uint8_t* p, BspDispInfo& o) {
        o.start = rv3(p); o.vertStart = rd<int>(p + 12); o.triStart = rd<int>(p + 16); o.power = rd<int>(p + 20);
        o.mapFace = rd<uint16_t>(p + 36); });
    ok &= readArr<BspDispVert>(d, L[LUMP_DISP_VERTS], 20, b.dispVerts, [](const uint8_t* p, BspDispVert& o) {
        o.v = rv3(p); o.dist = rd<float>(p + 12); o.alpha = rd<float>(p + 16); });

    Lump lh = L[LUMP_LIGHTING_HDR];
    b.hdr = lh.len > 0;
    ok &= readArr<ColorRGBExp32>(d, b.hdr ? lh : L[LUMP_LIGHTING], 4, b.lighting, [](const uint8_t* p, ColorRGBExp32& o) {
        o.r = p[0]; o.g = p[1]; o.b = p[2]; o.e = (int8_t)p[3]; });
    if (!ok) { err = "lump out of range"; return false; }

    // texture names
    const Lump& sd = L[LUMP_TEXDATA_STRING_DATA];
    const Lump& st = L[LUMP_TEXDATA_STRING_TABLE];
    for (int i = 0; i + 4 <= st.len; i += 4) {
        int off = rd<int>(st.ptr + i);
        std::string s;
        if (off >= 0 && off < sd.len) {
            const char* c = (const char*)sd.ptr + off;
            size_t mx = sd.len - off; size_t k = 0; while (k < mx && c[k]) k++;
            s.assign(c, k);
        }
        b.texNames.push_back(s);
    }

    // brush -> model ownership: walk each model's node tree down to its leafs' brush lists
    b.brushModel.assign(b.brushes.size(), -1);
    {
        const Lump& ln = L[LUMP_NODES]; const Lump& ll = L[LUMP_LEAFS]; const Lump& lb = L[LUMP_LEAFBRUSHES];
        int nNodes = ln.len / 32, nLeafs = ll.len / 32, nLB = lb.len / 2;   // v20/21 dnode_t and dleaf_t are 32 bytes
        if (b.version < 20 && ll.len % 56 == 0) nLeafs = ll.len / 56;      // v19 leafs carry ambient lighting
        int leafStride = (b.version < 20 && ll.len % 56 == 0) ? 56 : 32;
        if (nNodes > 0 && nLeafs > 0 && ln.ptr && ll.ptr && lb.ptr) {
            std::vector<int> stack;
            for (int m = (int)b.models.size() - 1; m >= 0; m--) {   // world last so it never steals entity brushes
                stack.assign(1, b.models[m].headnode);
                int guard = 0;
                while (!stack.empty() && guard++ < 4000000) {
                    int n = stack.back(); stack.pop_back();
                    if (n >= 0) {
                        if (n >= nNodes) continue;
                        const uint8_t* p = ln.ptr + n * 32;
                        stack.push_back(rd<int>(p + 4)); stack.push_back(rd<int>(p + 8));
                    } else {
                        int leaf = -1 - n; if (leaf >= nLeafs) continue;
                        const uint8_t* p = ll.ptr + leaf * leafStride;
                        int lbOfs = leafStride == 32 ? 24 : 24;
                        int first = rd<uint16_t>(p + lbOfs), cnt = rd<uint16_t>(p + lbOfs + 2);
                        for (int k = 0; k < cnt && first + k < nLB; k++) {
                            int bi = rd<uint16_t>(lb.ptr + (first + k) * 2);
                            if (bi < (int)b.brushModel.size() && (b.brushModel[bi] < 0 || m > 0)) b.brushModel[bi] = m;
                        }
                    }
                }
            }
        }
        // fallback (no tree / unreferenced brushes): smallest non-world model whose bounds contain the brush
        for (size_t bi = 0; bi < b.brushes.size(); bi++) {
            if (b.brushModel[bi] >= 0) continue;
            const BspBrush& br = b.brushes[bi];
            Vec3 mn{-1e9f, -1e9f, -1e9f}, mx{1e9f, 1e9f, 1e9f};
            for (int s = 0; s < br.numSides; s++) {
                int si = br.firstSide + s; if (si < 0 || si >= (int)b.brushSides.size()) continue;
                if (b.brushSides[si].plane >= b.planes.size()) continue;
                const BspPlane& pl = b.planes[b.brushSides[si].plane];
                for (int a = 0; a < 3; a++) {
                    if (pl.n[a] > 0.9999f) mx[a] = std::min(mx[a], pl.d);
                    else if (pl.n[a] < -0.9999f) mn[a] = std::max(mn[a], -pl.d);
                }
            }
            int best = 0; float bestVol = 1e30f;
            for (int m = 1; m < (int)b.models.size(); m++) {
                const BspModel& md = b.models[m];
                // model bounds are stored in model space; brushes too (both relative to the entity origin)
                if (mn.x >= md.mins.x - 0.5f && mn.y >= md.mins.y - 0.5f && mn.z >= md.mins.z - 0.5f &&
                    mx.x <= md.maxs.x + 0.5f && mx.y <= md.maxs.y + 0.5f && mx.z <= md.maxs.z + 0.5f) {
                    Vec3 s = md.maxs - md.mins; float v = s.x * s.y * s.z;
                    if (v < bestVol) { bestVol = v; best = m; }
                }
            }
            b.brushModel[bi] = best;
        }
    }

    const Lump& el = L[LUMP_ENTITIES];
    if (el.len > 0) b.entities = parseEntityLump(std::string((const char*)el.ptr, el.len));
    const Lump& pk = L[LUMP_PAKFILE];
    if (pk.len > 0) b.pakfile.assign(d.begin() + pk.ofs, d.begin() + pk.ofs + pk.len);

    RF_LOG("bsp v%d: %zu faces, %zu brushes, %zu disps, %zu ents, %zu tex, lighting %s (%zu)",
           b.version, b.faces.size(), b.brushes.size(), b.disps.size(), b.entities.size(),
           b.texNames.size(), b.hdr ? "HDR" : "LDR", b.lighting.size());
    return true;
}

} // namespace rf
