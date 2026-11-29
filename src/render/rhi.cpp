#include "render/rhi.h"
#include "core/log.h"
#include "miniz.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace rf::rhi {

static Device* g_dev = nullptr;
Device& dev() { return *g_dev; }
void setDevice(Device* d) { g_dev = d; }

void Device::createDefaults() {
    uint8_t px[8 * 8 * 4];
    std::memset(px, 255, sizeof px);
    TextureDesc d; d.width = d.height = 8; d.sampler.linear = false; d.sampler.mipmaps = false;
    const void* p = px; size_t sz = sizeof px;
    white_ = createTexture(d, &p, &sz);
    uint8_t cube[6 * 4]; std::memset(cube, 0, sizeof cube);
    TextureDesc c; c.type = TexType::CubeArray; c.width = c.height = 1; c.layers = 6;
    c.sampler.mipmaps = false; c.sampler.clampU = c.sampler.clampV = true;
    const void* cp = cube; size_t cs = sizeof cube;
    dummyCube_ = createTexture(c, &cp, &cs);
}

uint16_t floatToHalf(float f) {
    uint32_t x; std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000;
    int32_t e = (int32_t)((x >> 23) & 0xFF) - 127 + 15;
    uint32_t m = x & 0x7FFFFF;
    if (((x >> 23) & 0xFF) == 0xFF) return (uint16_t)(sign | 0x7C00 | (m ? 0x200 : 0));
    if (e >= 31) return (uint16_t)(sign | 0x7C00);
    if (e <= 0) {
        if (e < -10) return (uint16_t)sign;
        m |= 0x800000;
        uint32_t shift = (uint32_t)(14 - e);
        uint32_t h = m >> shift;
        uint32_t rem = m & ((1u << shift) - 1), half = 1u << (shift - 1);
        if (rem > half || (rem == half && (h & 1))) h++;
        return (uint16_t)(sign | h);
    }
    uint32_t h = sign | ((uint32_t)e << 10) | (m >> 13);
    uint32_t rem = m & 0x1FFF;
    if (rem > 0x1000 || (rem == 0x1000 && (h & 1))) h++;   // round to nearest even (may carry into exponent: correct)
    return (uint16_t)h;
}

bool writePng(const std::string& path, const uint8_t* rgba, int w, int h) {
    size_t len = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(rgba, w, h, 4, &len);
    if (!png) return false;
    std::ofstream(path, std::ios::binary).write((const char*)png, (std::streamsize)len);
    mz_free(png);
    RF_LOG("screenshot: %s", path.c_str());
    return true;
}

bool bcDisabledByEnv() {
    const char* v = SDL_getenv("REFRACT_NO_BC");
    return v && *v && *v != '0';
}

int mipCount(int w, int h) {
    int n = 1;
    while (w > 1 || h > 1) { w = std::max(1, w / 2); h = std::max(1, h / 2); n++; }
    return n;
}

} // namespace rf::rhi
