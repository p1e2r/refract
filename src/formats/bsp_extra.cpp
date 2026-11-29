#include "formats/bsp_extra.h"
#include "core/log.h"
#include "core/lzma.h"
#include <cstring>
#include <cctype>

namespace rf {
namespace {

struct Lump { int ofs = 0, len = 0, ver = 0; };

template <class T> T rd(const uint8_t* p) { T v; std::memcpy(&v, p, sizeof(T)); return v; }
Vec3 rv3(const uint8_t* p) { return {rd<float>(p), rd<float>(p + 4), rd<float>(p + 8)}; }

// Same detection as bsp.cpp: lump_t is {ofs,len,ver,fourCC} or {ver,ofs,len,fourCC}.
bool readDirectory(const Bytes& d, Lump* L, std::string& err) {
    auto parse = [&](bool alt) {
        int bad = 0;
        for (int i = 0; i < 64; i++) {
            const uint8_t* p = d.data() + 8 + i * 16;
            int a = rd<int>(p), c1 = rd<int>(p + 4), c2 = rd<int>(p + 8);
            if (!alt) L[i] = {a, c1, c2}; else L[i] = {c1, c2, a};
            if (L[i].len < 0 || L[i].ofs < 0 || (L[i].len > 0 && (size_t)L[i].ofs + (size_t)L[i].len > d.size())) bad++;
            else if (L[i].len > 0 && L[i].ofs < 1036) bad++;
        }
        return bad;
    };
    if (parse(false) > 0) {
        if (parse(true) > 0) { err = "corrupt lump directory"; return false; }
        RF_LOG("bsp_extra: using alternate lump_t layout");
    }
    return true;
}

std::string normModel(const char* s, size_t maxLen) {
    size_t n = 0;
    while (n < maxLen && s[n]) n++;
    std::string r(s, n);
    for (auto& c : r) { if (c == '\\') c = '/'; c = (char)std::tolower((unsigned char)c); }
    return r;
}

// Required stride for a version (0 = unknown version).
size_t versionSize(int v) {
    switch (v) {
        case 4: return 56; case 5: return 60; case 6: return 64; case 7: return 68;
        case 8: return 68; case 9: return 72; case 10: return 76; case 11: return 80;
        default: return 0;
    }
}

void parseProp(const uint8_t* p, int ver, size_t stride, StaticProp& o) {
    o.origin = rv3(p); o.angles = rv3(p + 12);
    o.model = rd<uint16_t>(p + 24);
    o.solid = p[30]; o.flags = p[31];
    o.skin = rd<int>(p + 32);
    o.fadeMin = rd<float>(p + 36); o.fadeMax = rd<float>(p + 40);
    o.lightingOrigin = rv3(p + 44);
    o.disableShadows = (o.flags & 0x10) != 0;  // STATIC_PROP_NO_SHADOW
    // diffuse modulation: color32 at 64 for v7 (any stride >= 68) and v8+
    if (ver >= 7 && stride >= 68) std::memcpy(o.color, p + 64, 4);
    if (ver >= 11 && stride >= 80) {
        float s = rd<float>(p + 76);
        if (s > 0.f && std::isfinite(s)) o.scale = s;
    }
}

bool parseSprp(const uint8_t* d, size_t len, int ver, StaticProps& out) {
    size_t pos = 0;
    auto need = [&](size_t n) { return n <= len - pos; };
    if (!need(4)) return false;
    int dictN = rd<int>(d + pos); pos += 4;
    if (dictN < 0 || (size_t)dictN > (len - pos) / 128) { RF_LOG("sprp: bad dict count %d", dictN); return false; }
    out.models.reserve((size_t)dictN);
    for (int i = 0; i < dictN; i++) { out.models.push_back(normModel((const char*)d + pos, 128)); pos += 128; }
    if (!need(4)) return false;
    int leafN = rd<int>(d + pos); pos += 4;
    if (leafN < 0 || (size_t)leafN > (len - pos) / 2) { RF_LOG("sprp: bad leaf count %d", leafN); return false; }
    pos += (size_t)leafN * 2;
    if (!need(4)) return false;
    int propN = rd<int>(d + pos); pos += 4;
    out.version = ver;
    if (propN <= 0) return true;
    size_t remain = len - pos;
    size_t stride = remain / (size_t)propN;
    size_t expect = versionSize(ver);
    if (remain % (size_t)propN != 0) {
        RF_LOG("sprp: v%d remaining %zu not divisible by %d props; trying expected stride %zu", ver, remain, propN, expect);
        stride = expect;
    }
    RF_LOG("sprp: version %d stride %zu props %d (expected %zu)", ver, stride, propN, expect);
    if (expect == 0) { RF_LOG("sprp: unknown version %d, skipping", ver); return false; }
    if (stride < expect) { RF_LOG("sprp: stride %zu too small for v%d, skipping", stride, ver); return false; }
    if (stride == 0 || (size_t)propN > remain / stride) { RF_LOG("sprp: prop array exceeds lump"); return false; }
    out.props.resize((size_t)propN);
    for (int i = 0; i < propN; i++) parseProp(d + pos + (size_t)i * stride, ver, stride, out.props[(size_t)i]);
    return true;
}

} // namespace

bool loadBspExtra(const Bytes& d, BspExtra& out, std::string& err) {
    out = BspExtra{};
    if (d.size() < 1036 || std::memcmp(d.data(), "VBSP", 4) != 0) { err = "not a VBSP file"; return false; }
    Lump L[64];
    if (!readDirectory(d, L, err)) return false;

    // Game lump -> static props
    const Lump& gl = L[35];
    if (gl.len >= 4) {
        const uint8_t* g = d.data() + gl.ofs;
        int n = rd<int>(g);
        if (n < 0 || (size_t)n > ((size_t)gl.len - 4) / 16) {
            RF_LOG("bsp_extra: bad game lump count %d", n);
        } else {
            for (int i = 0; i < n; i++) {
                const uint8_t* e = g + 4 + (size_t)i * 16;
                int id = rd<int>(e);
                uint16_t flags = rd<uint16_t>(e + 4), ver = rd<uint16_t>(e + 6);
                int fofs = rd<int>(e + 8), flen = rd<int>(e + 12);
                if (id != 0x73707270) continue;  // 'sprp'
                const uint8_t* sdata = nullptr; size_t slen = 0;
                Bytes dec;
                bool compressed = (flags & 1) != 0;
                if (!compressed && fofs >= 0 && flen >= 4 && (size_t)fofs + 4 <= d.size() &&
                    std::memcmp(d.data() + fofs, "LZMA", 4) == 0) compressed = true;
                if (compressed) {
                    // compressed entry size = next entry's fileofs - this fileofs (last: lump end)
                    int64_t endOfs = (int64_t)gl.ofs + gl.len;
                    for (int k = 0; k < n; k++) {
                        int64_t o = rd<int>(g + 4 + (size_t)k * 16 + 8);
                        if (o > fofs && o < endOfs) endOfs = o;
                    }
                    if (fofs < 0 || endOfs <= fofs || (size_t)endOfs > d.size()) {
                        RF_LOG("bsp_extra: sprp compressed game lump out of range"); continue;
                    }
                    if (!decompressValveLzma(d.data() + fofs, (size_t)(endOfs - fofs), dec)) {
                        RF_LOG("bsp_extra: sprp game lump failed to decompress"); continue;
                    }
                    sdata = dec.data(); slen = dec.size();
                } else {
                    if (fofs < 0 || flen < 0 || (size_t)fofs + (size_t)flen > d.size()) {
                        RF_LOG("bsp_extra: sprp game lump out of range"); continue;
                    }
                    sdata = d.data() + fofs; slen = (size_t)flen;
                }
                StaticProps sp;
                if (parseSprp(sdata, slen, ver, sp)) out.staticProps = std::move(sp);
                else RF_LOG("bsp_extra: failed to parse sprp v%d", (int)ver);
            }
        }
    }

    // Overlays (lump 45), 352 bytes each
    const Lump& ol = L[45];
    if (ol.len > 0) {
        size_t n = (size_t)ol.len / 352;
        out.overlays.resize(n);
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = d.data() + ol.ofs + i * 352;
            Overlay& o = out.overlays[i];
            o.id = rd<int>(p);
            o.texinfo = rd<int16_t>(p + 4);
            o.faceCountAndRenderOrder = rd<uint16_t>(p + 6);
            int fc = o.faceCountAndRenderOrder & 0x3FFF;
            if (fc > 64) fc = 64;
            for (int k = 0; k < fc; k++) o.faces.push_back(rd<int>(p + 8 + k * 4));
            for (int k = 0; k < 2; k++) o.u[k] = rd<float>(p + 264 + k * 4);
            for (int k = 0; k < 2; k++) o.v[k] = rd<float>(p + 272 + k * 4);
            for (int k = 0; k < 4; k++) o.uvPoints[k] = rv3(p + 280 + k * 12);
            o.origin = rv3(p + 328);
            o.basisNormal = rv3(p + 340);
        }
    }

    // Cubemaps (lump 42), 16 bytes each
    const Lump& cl = L[42];
    if (cl.len > 0) {
        size_t n = (size_t)cl.len / 16;
        out.cubemaps.resize(n);
        for (size_t i = 0; i < n; i++) {
            const uint8_t* p = d.data() + cl.ofs + i * 16;
            for (int k = 0; k < 3; k++) out.cubemaps[i].origin[k] = rd<int>(p + k * 4);
            out.cubemaps[i].size = rd<int>(p + 12);
        }
    }
    RF_LOG("bsp_extra: %zu static props, %zu models, %zu overlays, %zu cubemaps",
           out.staticProps.props.size(), out.staticProps.models.size(), out.overlays.size(), out.cubemaps.size());
    return true;
}

} // namespace rf
