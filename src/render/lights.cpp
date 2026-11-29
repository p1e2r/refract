#include "render/lights.h"
#include "core/log.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace rf {

static Vec3 parseColor(const std::string& s, float& intensity) {
    float r = 255, g = 255, b = 255, i = 200;
    int n = std::sscanf(s.c_str(), "%f %f %f %f", &r, &g, &b, &i);
    intensity = n >= 4 ? i : 200;
    auto lin = [](float c) { return std::pow(std::clamp(c / 255.f, 0.f, 1.f), 2.2f); };
    return {lin(r), lin(g), lin(b)};
}

std::vector<DynLight> collectDynLights(const std::vector<BspEntity>& ents) {
    std::vector<DynLight> out;
    for (size_t i = 0; i < ents.size(); i++) {
        const BspEntity& e = ents[i];
        std::string c = e.get("classname");
        DynLight L; L.entity = (int)i; L.pos = e.vec("origin");
        Vec3 ang = e.vec("angles"); Vec3 f, l, u; angleVectors(ang.x, ang.y, f, l, u); L.dir = f;
        int sf = std::atoi(e.get("spawnflags", "0").c_str());
        if (c == "env_projectedtexture") {
            float inten; L.color = parseColor(e.get("lightcolor", "255 255 255 200"), inten);
            L.color *= inten / 100.f;
            L.radius = std::max(64.f, (float)std::atof(e.get("farz", "750").c_str()));
            float fov = (float)std::atof(e.get("lightfov", "90").c_str());
            L.cosOuter = std::cos(deg2rad(fov * 0.5f)); L.cosInner = std::cos(deg2rad(fov * 0.35f));
            L.on = !(sf & 1) ? true : false;   // spawnflag 1 = start enabled in some games; treat as on unless explicitly off
            if (e.get("enabled", "1") == "0" || e.get("startactive", "1") == "0") L.on = false;
        } else if (c == "light_dynamic") {
            float inten; L.color = parseColor(e.get("_light", "255 255 255 200"), inten);
            float bright = (float)std::atof(e.get("brightness", "2").c_str());
            L.color *= std::pow(2.f, bright) * 0.25f;
            L.radius = (float)std::atof(e.get("distance", "256").c_str());
            float cone = (float)std::atof(e.get("_cone", "0").c_str());
            float inner = (float)std::atof(e.get("_inner_cone", "0").c_str());
            if (cone > 0 && cone < 90) { L.cosOuter = std::cos(deg2rad(cone)); L.cosInner = std::cos(deg2rad(std::max(1.f, inner))); }
            if (sf & 1) L.on = false;   // starts off? (light_dynamic "Do not light world" is 1 in some versions; refine later)
            L.on = true;
        } else if (c == "point_spotlight") {
            if (sf & 2) continue;   // no dynamic light
            float inten; L.color = parseColor(e.get("rendercolor", "255 255 255") + " 100", inten);
            L.radius = (float)std::atof(e.get("spotlightlength", "500").c_str()) * 1.5f;
            float w = (float)std::atof(e.get("spotlightwidth", "50").c_str());
            float half = std::atan2(w, std::max(1.f, L.radius)); L.cosOuter = std::cos(half * 2.f); L.cosInner = std::cos(half);
            L.on = (sf & 1) != 0;   // start on
        } else continue;
        out.push_back(L);
    }
    if (!out.empty()) RF_LOG("dynamic lights: %zu", out.size());
    return out;
}

void fillPassLights(rhi::PassUniforms& pu, const std::vector<DynLight>* lights, Vec3 eye) {
    std::memset(pu.lightPos, 0, sizeof pu.lightPos);
    std::memset(pu.lightColor, 0, sizeof pu.lightColor);
    std::memset(pu.lightDir, 0, sizeof pu.lightDir);
    pu.misc[0] = 0;
    if (!lights) return;
    std::vector<const DynLight*> on;
    for (auto& l : *lights) if (l.on) on.push_back(&l);
    std::sort(on.begin(), on.end(), [&](auto* a, auto* b) {
        return length(a->pos - eye) - a->radius < length(b->pos - eye) - b->radius; });
    int n = std::min<int>((int)on.size(), kMaxDynLights);
    for (int i = 0; i < n; i++) {
        const DynLight& L = *on[i];
        pu.lightPos[i][0] = L.pos.x; pu.lightPos[i][1] = L.pos.y; pu.lightPos[i][2] = L.pos.z; pu.lightPos[i][3] = L.radius;
        pu.lightColor[i][0] = L.color.x; pu.lightColor[i][1] = L.color.y; pu.lightColor[i][2] = L.color.z; pu.lightColor[i][3] = L.cosInner;
        pu.lightDir[i][0] = L.dir.x; pu.lightDir[i][1] = L.dir.y; pu.lightDir[i][2] = L.dir.z; pu.lightDir[i][3] = L.cosOuter;
    }
    pu.misc[0] = n;
}

rhi::PassUniforms makePassUniforms(const Mat4& vp, Vec4 clip, Vec3 eye, float exposure, const std::vector<DynLight>* lights) {
    rhi::PassUniforms pu{};
    std::memcpy(pu.vp, vp.m, sizeof pu.vp);
    pu.clip[0] = clip.x; pu.clip[1] = clip.y; pu.clip[2] = clip.z; pu.clip[3] = clip.w;
    pu.eye[0] = eye.x; pu.eye[1] = eye.y; pu.eye[2] = eye.z; pu.eye[3] = exposure;
    fillPassLights(pu, lights, eye);
    return pu;
}

}
