#include <cctype>
#include <cstdlib>
#include <string>
#include <vector>
#include "render/materials.h"
#include "render/gl.h"
#include "formats/vtf.h"
#include "core/log.h"
#include <algorithm>
#include <cstdio>

namespace rf {

static std::string lower(std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; }
static std::string stripExt(std::string s) {
    s = normalizePath(s);
    if (s.size() > 4 && (s.ends_with(".vtf") || s.ends_with(".vmt"))) s.resize(s.size() - 4);
    if (s.rfind("materials/", 0) == 0) s = s.substr(10);
    return s;
}

static unsigned makeSolid(uint8_t r, uint8_t g, uint8_t b, uint8_t a, bool checker = false) {
    unsigned id; glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    uint8_t px[8 * 8 * 4];
    for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) {
        bool alt = checker && (((x / 4) ^ (y / 4)) & 1);
        uint8_t* p = px + (y * 8 + x) * 4;
        p[0] = alt ? 0 : r; p[1] = alt ? 0 : g; p[2] = alt ? 0 : b; p[3] = a;
    }
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return id;
}

MaterialSystem::~MaterialSystem() { clear(); }

void MaterialSystem::init() {
    white_ = makeSolid(255, 255, 255, 255);
    missing_ = makeSolid(255, 0, 255, 255, true);
}

void MaterialSystem::clear() {
    for (auto& [k, m] : mats_) delete m;
    mats_.clear();
    for (auto& [k, t] : texs_) if (t.id && t.id != missing_ && t.id != white_) glDeleteTextures(1, &t.id);
    texs_.clear();
}

unsigned MaterialSystem::loadTexture(const std::string& nameIn, GpuTexture* info) {
    std::string name = stripExt(nameIn);
    auto it = texs_.find(name);
    if (it != texs_.end()) { if (info) *info = it->second; return it->second.id; }
    GpuTexture t; t.id = missing_; t.w = t.h = 512;
    auto data = vfs_.read("materials/" + name + ".vtf");
    if (data) {
        bool s3tc = glHasS3TC();
        auto img = loadVtf(data->data(), data->size(), maxTexDim, !s3tc);
        if (img && !img->mips.empty()) {
            unsigned id; glGenTextures(1, &id);
            glBindTexture(GL_TEXTURE_2D, id);
            GLenum cf = 0;
            if (img->format == TexFormat::DXT1) cf = img->hasAlpha ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
            else if (img->format == TexFormat::DXT3) cf = GL_COMPRESSED_RGBA_S3TC_DXT3_EXT;
            else if (img->format == TexFormat::DXT5) cf = GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
            int levels = (int)img->mips.size();
            for (int l = 0; l < levels; l++) {
                auto& m = img->mips[l];
                if (cf) glCompressedTexImage2D(GL_TEXTURE_2D, l, cf, m.width, m.height, 0, (GLsizei)m.data.size(), m.data.data());
                else glTexImage2D(GL_TEXTURE_2D, l, GL_RGBA8, m.width, m.height, 0, GL_RGBA, GL_UNSIGNED_BYTE, m.data.data());
            }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, levels - 1);
            if (levels == 1 && !cf) { glGenerateMipmap(GL_TEXTURE_2D); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1000); }
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            bool clampS = img->flags & 0x4, clampT = img->flags & 0x8;
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clampS ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clampT ? GL_CLAMP_TO_EDGE : GL_REPEAT);
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, 8.f);
            t.id = id; t.alpha = img->hasAlpha;
            // report the ORIGINAL texture size (uv scale is based on full res)
            t.w = img->width; t.h = img->height;
        } else RF_LOG("vtf: failed to decode %s", name.c_str());
    } else RF_LOG("vtf: missing materials/%s.vtf", name.c_str());
    texs_[name] = t;
    if (info) *info = t;
    return t.id;
}

// Loads a VMT and resolves "Patch" shaders. Returns the shader block (key = shader name).
KV MaterialSystem::loadVmt(const std::string& path, int depth) {
    KV empty; empty.isBlock = true;
    if (depth > 8) return empty;
    auto txt = vfs_.readText(path);
    if (!txt) return empty;
    KV root = parseKeyValues(*txt);
    if (root.children.empty()) return empty;
    KV shader = root.children[0];
    if (lower(shader.key) == "patch") {
        std::string inc = normalizePath(shader.get("include"));
        KV base = loadVmt(inc, depth + 1);
        for (auto& ch : shader.children) {
            std::string k = lower(ch.key);
            if (k != "replace" && k != "insert") continue;
            for (auto& kv : ch.children) {
                bool found = false;
                for (auto& b : base.children)
                    if (lower(b.key) == lower(kv.key)) { b = kv; found = true; break; }
                if (!found) base.children.push_back(kv);
            }
        }
        return base;
    }
    return shader;
}

Material* MaterialSystem::get(const std::string& nameIn) {
    std::string name = stripExt(nameIn);
    auto it = mats_.find(name);
    if (it != mats_.end()) return it->second;
    auto* m = new Material();
    m->name = name;
    mats_[name] = m;

    KV s = loadVmt("materials/" + name + ".vmt", 0);
    m->shader = lower(s.key);
    if (s.key.empty()) {
        RF_LOG("vmt: missing materials/%s.vmt", name.c_str());
        m->base = missing_;
        return m;
    }
    auto flag = [&](const char* k) { return s.getInt(k, 0) != 0; };
    if (name.rfind("tools/", 0) == 0) {
        if (name.find("toolsskybox") != std::string::npos || name.find("skybox") != std::string::npos) m->sky = true;
        else if (name.find("toolsblack") == std::string::npos) m->noDraw = true;
    }
    if (m->shader == "sky" || m->shader == "sky_hdr_dx9") m->sky = true;
    m->noPortal = flag("%noportal");
    m->translucent = flag("$translucent");
    m->alphaTest = flag("$alphatest");
    m->additive = flag("$additive");
    m->alpha = s.getFloat("$alpha", 1.f);
    if (m->alpha < 0.999f) m->translucent = true;
    m->unlit = m->shader == "unlitgeneric" || m->shader == "unlittwotexture" || m->shader == "sprite";
    m->water = m->shader == "water" || m->shader.find("water") != std::string::npos;
    m->blend = m->shader == "worldvertextransition";
    std::string c = s.get("$color");
    if (!c.empty()) {
        float r, g, b;
        if (std::sscanf(c.c_str(), "[%f %f %f]", &r, &g, &b) == 3 || std::sscanf(c.c_str(), "{%f %f %f}", &r, &g, &b) == 3) {
            if (c[0] == '{') { r /= 255; g /= 255; b /= 255; }
            m->color[0] = r; m->color[1] = g; m->color[2] = b;
        }
    }
    std::string bt = s.get("$basetexture");
    if (m->water && bt.empty()) { m->base = white_; m->color[0] = 0.15f; m->color[1] = 0.25f; m->color[2] = 0.3f; m->unlit = true; m->translucent = true; m->alpha = 0.7f; }
    else if (!bt.empty()) {
        GpuTexture ti; m->base = loadTexture(bt, &ti); m->texW = ti.w; m->texH = ti.h;
    } else m->base = white_;
    std::string bm = s.get("$bumpmap"); if (bm.empty()) bm = s.get("$normalmap");
    if (!bm.empty()) { unsigned id = loadTexture(bm); if (id != missing_) m->bump = id; }
    std::string em = s.get("$envmap");
    if (!em.empty()) {
        m->hasEnvmap = true;
        std::string t = s.get("$envmaptint");
        float r, g, b;
        if (!t.empty() && (std::sscanf(t.c_str(), "[%f %f %f]", &r, &g, &b) == 3 || std::sscanf(t.c_str(), "{%f %f %f}", &r, &g, &b) == 3)) {
            if (t[0] == '{') { r /= 255; g /= 255; b /= 255; }
            m->envTint[0] = r; m->envTint[1] = g; m->envTint[2] = b;
        } else if (!t.empty()) { float v = (float)std::atof(t.c_str()); m->envTint[0] = m->envTint[1] = m->envTint[2] = v; }
        m->envMaskInBaseAlpha = flag("$basealphaenvmapmask");
        m->envMaskInNormalAlpha = flag("$normalmapalphaenvmapmask");
    }
    m->selfIllum = flag("$selfillum");
    m->noCull = flag("$nocull");
    m->decal = flag("$decal");
    std::string bt2 = s.get("$basetexture2");
    if (m->blend && !bt2.empty()) m->base2 = loadTexture(bt2);
    if (!m->base2) m->base2 = m->base;
    return m;
}

} // namespace rf
