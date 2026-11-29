// VTF texture reader (versions 7.0 - 7.5). Clean-room implementation.
#include "formats/vtf.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace rf {

namespace {

enum Fmt {
    F_RGBA8888 = 0, F_ABGR8888 = 1, F_RGB888 = 2, F_BGR888 = 3, F_RGB565 = 4, F_I8 = 5,
    F_IA88 = 6, F_A8 = 8, F_RGB888_BS = 9, F_BGR888_BS = 10, F_ARGB8888 = 11,
    F_BGRA8888 = 12, F_DXT1 = 13, F_DXT3 = 14, F_DXT5 = 15, F_BGRX8888 = 16,
    F_BGR565 = 17, F_BGRX5551 = 18, F_BGRA4444 = 19, F_DXT1_A = 20, F_BGRA5551 = 21,
    F_UV88 = 22, F_UVWQ8888 = 23, F_RGBA16F = 24, F_RGBA16 = 25,
    F_ATI2N = 34, F_ATI1N = 35   // BC5 (two-channel normal maps) / BC4 (single channel)
};

uint32_t rd32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
uint32_t rd16(const uint8_t* p) { return uint32_t(p[0]) | (uint32_t(p[1]) << 8); }

// One 8-byte single-channel block (BC4 / the alpha half of DXT5) -> 16 values, row-major.
void decodeBc4Block(const uint8_t* b, uint8_t out[16]) {
    uint8_t pal[8];
    pal[0] = b[0]; pal[1] = b[1];
    if (pal[0] > pal[1]) for (int i = 1; i < 7; i++) pal[i + 1] = uint8_t(((7 - i) * pal[0] + i * pal[1]) / 7);
    else { for (int i = 1; i < 5; i++) pal[i + 1] = uint8_t(((5 - i) * pal[0] + i * pal[1]) / 5); pal[6] = 0; pal[7] = 255; }
    uint64_t bits = 0;
    for (int i = 0; i < 6; i++) bits |= uint64_t(b[2 + i]) << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = pal[(bits >> (3 * i)) & 7];
}

// BC4 -> gray RGBA, BC5 -> normal map RGBA with Z reconstructed (x,y in red/green).
void decodeBc45(bool two, const uint8_t* src, uint32_t w, uint32_t h, uint8_t* o) {
    uint32_t bw = std::max<uint32_t>(1, (w + 3) / 4), bh = std::max<uint32_t>(1, (h + 3) / 4);
    for (uint32_t by = 0; by < bh; by++) for (uint32_t bx = 0; bx < bw; bx++) {
        const uint8_t* blk = src + (size_t(by) * bw + bx) * (two ? 16 : 8);
        uint8_t c0[16], c1[16];
        decodeBc4Block(blk, c0);
        if (two) decodeBc4Block(blk + 8, c1);
        for (int py = 0; py < 4; py++) for (int px = 0; px < 4; px++) {
            uint32_t x = bx * 4 + px, y = by * 4 + py;
            if (x >= w || y >= h) continue;
            uint8_t* d = o + (size_t(y) * w + x) * 4;
            int i = py * 4 + px;
            if (!two) { d[0] = d[1] = d[2] = c0[i]; d[3] = 255; continue; }
            float nx = c0[i] / 127.5f - 1.f, ny = c1[i] / 127.5f - 1.f;
            float nz = std::sqrt(std::max(0.f, 1.f - nx * nx - ny * ny));
            d[0] = c0[i]; d[1] = c1[i]; d[2] = uint8_t(std::lround((nz * 0.5f + 0.5f) * 255.f)); d[3] = 255;
        }
    }
}

bool isDxt(int f) { return f == F_DXT1 || f == F_DXT3 || f == F_DXT5 || f == F_DXT1_A; }
bool isBc45(int f) { return f == F_ATI1N || f == F_ATI2N; }

// Returns bytes per pixel for uncompressed formats, 0 if unknown/compressed.
int bpp(int f) {
    switch (f) {
    case F_RGBA8888: case F_ABGR8888: case F_ARGB8888: case F_BGRA8888:
    case F_BGRX8888: case F_UVWQ8888: return 4;
    case F_RGB888: case F_BGR888: case F_RGB888_BS: case F_BGR888_BS: return 3;
    case F_RGB565: case F_BGR565: case F_BGRX5551: case F_BGRA4444: case F_BGRA5551:
    case F_UV88: case F_IA88: return 2;
    case F_I8: case F_A8: return 1;
    case F_RGBA16F: case F_RGBA16: return 8;
    default: return 0;
    }
}

bool knownFormat(int f) { return isDxt(f) || isBc45(f) || bpp(f) != 0; }

// Returns size in bytes of one image; 0 on unknown format.
uint64_t imageSize(int f, uint32_t w, uint32_t h) {
    if (isDxt(f) || isBc45(f)) {
        uint64_t bw = std::max<uint32_t>(1, (w + 3) / 4), bh = std::max<uint32_t>(1, (h + 3) / 4);
        uint64_t bs = (f == F_DXT1 || f == F_DXT1_A || f == F_ATI1N) ? 8 : 16;
        return bw * bh * bs;
    }
    return uint64_t(w) * h * uint64_t(bpp(f));
}

float halfToFloat(uint16_t h) {
    int s = (h >> 15) & 1, e = (h >> 10) & 31, m = h & 1023;
    float v;
    if (e == 0) v = std::ldexp(float(m), -24);
    else if (e == 31) v = m ? 0.0f : 1e30f; // NaN -> 0, inf -> huge (clamped later)
    else v = std::ldexp(float(m | 1024), e - 25);
    return s ? -v : v;
}

uint8_t half8(uint16_t h) {
    float x = halfToFloat(h);
    if (!(x > 0.0f)) return 0;
    if (x >= 1.0f) return 255;
    return uint8_t(std::pow(x, 1.0f / 2.2f) * 255.0f + 0.5f);
}

uint8_t e5(uint32_t x) { return uint8_t((x << 3) | (x >> 2)); }
uint8_t e6(uint32_t x) { return uint8_t((x << 2) | (x >> 4)); }
uint8_t e4(uint32_t x) { return uint8_t(x * 17); }

void convertToRGBA(int f, const uint8_t* s, uint32_t w, uint32_t h, uint8_t* o) {
    size_t n = size_t(w) * h;
    for (size_t i = 0; i < n; i++, o += 4) {
        switch (f) {
        case F_RGBA8888: case F_UVWQ8888: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = s[3]; s += 4; break;
        case F_ABGR8888: o[0] = s[3]; o[1] = s[2]; o[2] = s[1]; o[3] = s[0]; s += 4; break;
        case F_ARGB8888: o[0] = s[1]; o[1] = s[2]; o[2] = s[3]; o[3] = s[0]; s += 4; break;
        case F_BGRA8888: o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3]; s += 4; break;
        case F_BGRX8888: o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = 255; s += 4; break;
        case F_RGB888: o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; o[3] = 255; s += 3; break;
        case F_BGR888: o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = 255; s += 3; break;
        case F_RGB888_BS:
            o[0] = s[0]; o[1] = s[1]; o[2] = s[2];
            o[3] = (s[0] == 0 && s[1] == 0 && s[2] == 255) ? 0 : 255; s += 3; break;
        case F_BGR888_BS:
            o[0] = s[2]; o[1] = s[1]; o[2] = s[0];
            o[3] = (s[2] == 0 && s[1] == 0 && s[0] == 255) ? 0 : 255; s += 3; break;
        case F_RGB565: { uint32_t v = rd16(s); o[0] = e5(v >> 11); o[1] = e6((v >> 5) & 63); o[2] = e5(v & 31); o[3] = 255; s += 2; break; }
        case F_BGR565: { uint32_t v = rd16(s); o[2] = e5(v >> 11); o[1] = e6((v >> 5) & 63); o[0] = e5(v & 31); o[3] = 255; s += 2; break; }
        case F_BGRX5551: case F_BGRA5551: {
            uint32_t v = rd16(s);
            o[0] = e5((v >> 10) & 31); o[1] = e5((v >> 5) & 31); o[2] = e5(v & 31);
            o[3] = (f == F_BGRX5551) ? 255 : ((v >> 15) ? 255 : 0); s += 2; break; }
        case F_BGRA4444: { uint32_t v = rd16(s); o[3] = e4(v >> 12); o[0] = e4((v >> 8) & 15); o[1] = e4((v >> 4) & 15); o[2] = e4(v & 15); s += 2; break; }
        case F_I8: o[0] = o[1] = o[2] = s[0]; o[3] = 255; s += 1; break;
        case F_IA88: o[0] = o[1] = o[2] = s[0]; o[3] = s[1]; s += 2; break;
        case F_A8: o[0] = o[1] = o[2] = 255; o[3] = s[0]; s += 1; break;
        case F_UV88: o[0] = uint8_t(s[0] ^ 0x80); o[1] = uint8_t(s[1] ^ 0x80); o[2] = 255; o[3] = 255; s += 2; break;
        case F_RGBA16F:
            for (int c = 0; c < 4; c++) { uint16_t hv = uint16_t(rd16(s + c * 2)); o[c] = (c == 3) ? uint8_t(std::min(255.0f, std::max(0.0f, halfToFloat(hv)) * 255.0f + 0.5f)) : half8(hv); }
            s += 8; break;
        case F_RGBA16:
            for (int c = 0; c < 4; c++) o[c] = s[c * 2 + 1];
            s += 8; break;
        default: o[0] = o[1] = o[2] = 0; o[3] = 255; break;
        }
    }
}

bool formatHasAlpha(int f, uint32_t flags) {
    switch (f) {
    case F_RGBA8888: case F_ABGR8888: case F_ARGB8888: case F_BGRA8888: case F_IA88: case F_A8:
    case F_RGB888_BS: case F_BGR888_BS: case F_BGRA4444: case F_BGRA5551: case F_UVWQ8888:
    case F_RGBA16F: case F_RGBA16: case F_DXT3: case F_DXT5: case F_DXT1_A:
        return true;
    default: break;
    }
    return (flags & 0x1000u) || (flags & 0x2000u);
}

void put565(uint16_t c, uint8_t* rgb) {
    rgb[0] = e5(c >> 11); rgb[1] = e6((c >> 5) & 63); rgb[2] = e5(c & 31);
}

void decodeColorBlock(const uint8_t* b, bool allow3, uint8_t pal[4][4]) {
    uint16_t c0 = uint16_t(rd16(b)), c1 = uint16_t(rd16(b + 2));
    put565(c0, pal[0]); put565(c1, pal[1]);
    pal[0][3] = pal[1][3] = pal[2][3] = pal[3][3] = 255;
    if (c0 > c1 || !allow3) {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = uint8_t((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = uint8_t((pal[0][k] + 2 * pal[1][k]) / 3);
        }
    } else {
        for (int k = 0; k < 3; k++) {
            pal[2][k] = uint8_t((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0;
        }
        pal[3][3] = 0;
    }
}

} // namespace

void decodeDxt(TexFormat fmt, const uint8_t* blocks, int w, int h, uint8_t* out) {
    if (!blocks || !out || w <= 0 || h <= 0) return;
    if (fmt == TexFormat::RGBA8) return;
    const int bs = (fmt == TexFormat::DXT1) ? 8 : 16;
    const int bw = (w + 3) / 4, bh = (h + 3) / 4;
    for (int by = 0; by < bh; by++) {
        for (int bx = 0; bx < bw; bx++) {
            const uint8_t* b = blocks + (size_t(by) * bw + bx) * bs;
            const uint8_t* cb = (fmt == TexFormat::DXT1) ? b : b + 8;
            uint8_t pal[4][4];
            decodeColorBlock(cb, fmt == TexFormat::DXT1, pal);
            uint8_t alpha[16];
            if (fmt == TexFormat::DXT3) {
                for (int i = 0; i < 16; i++) {
                    uint8_t v = (b[i / 2] >> ((i & 1) * 4)) & 15;
                    alpha[i] = e4(v);
                }
            } else if (fmt == TexFormat::DXT5) {
                uint8_t a[8]; a[0] = b[0]; a[1] = b[1];
                if (a[0] > a[1]) {
                    for (int k = 1; k <= 6; k++) a[k + 1] = uint8_t(((7 - k) * a[0] + k * a[1]) / 7);
                } else {
                    for (int k = 1; k <= 4; k++) a[k + 1] = uint8_t(((5 - k) * a[0] + k * a[1]) / 5);
                    a[6] = 0; a[7] = 255;
                }
                uint64_t bits = 0;
                for (int i = 0; i < 6; i++) bits |= uint64_t(b[2 + i]) << (8 * i);
                for (int i = 0; i < 16; i++) alpha[i] = a[(bits >> (3 * i)) & 7];
            }
            uint32_t idx = rd32(cb + 4);
            for (int py = 0; py < 4; py++) {
                int y = by * 4 + py;
                if (y >= h) break;
                for (int px = 0; px < 4; px++) {
                    int x = bx * 4 + px;
                    if (x >= w) break;
                    int i = py * 4 + px;
                    const uint8_t* c = pal[(idx >> (2 * i)) & 3];
                    uint8_t* o = out + (size_t(y) * w + x) * 4;
                    o[0] = c[0]; o[1] = c[1]; o[2] = c[2];
                    o[3] = (fmt == TexFormat::DXT1) ? c[3] : alpha[i];
                }
            }
        }
    }
}

std::optional<VtfImage> loadVtf(const uint8_t* data, size_t size, int maxDim, bool forceRGBA) {
    return loadVtfFace(data, size, 0, maxDim, forceRGBA);
}

std::optional<VtfImage> loadVtfFace(const uint8_t* data, size_t size, int face, int maxDim, bool forceRGBA) {
    if (!data || size < 64 || maxDim < 1 || face < 0) return std::nullopt;
    if (std::memcmp(data, "VTF\0", 4) != 0) return std::nullopt;
    uint32_t major = rd32(data + 4), minor = rd32(data + 8);
    if (major != 7 || minor > 5) return std::nullopt;
    uint32_t headerSize = rd32(data + 12);
    uint32_t width = rd16(data + 16), height = rd16(data + 18);
    uint32_t flags = rd32(data + 20);
    uint32_t frames = rd16(data + 24), firstFrame = rd16(data + 26);
    int32_t hiFmt = int32_t(rd32(data + 52));
    uint32_t mipCount = data[56];
    int32_t loFmt = int32_t(rd32(data + 57));
    uint32_t loW = data[61], loH = data[62];
    uint32_t depth = 1;
    if (minor >= 2) {
        if (size < 65) return std::nullopt;
        depth = rd16(data + 63);
        if (depth == 0) depth = 1;
    }
    if (width == 0 || height == 0 || mipCount == 0 || frames == 0) return std::nullopt;
    if (headerSize < 64 || headerSize > size) return std::nullopt;
    if (hiFmt < 0 || !knownFormat(hiFmt)) return std::nullopt;
    if (depth > 4096) return std::nullopt;
    const int fmt = hiFmt;

    // Low-res thumbnail size.
    uint64_t loSize = 0;
    if (loFmt >= 0 && loW > 0 && loH > 0) {
        if (!knownFormat(loFmt)) return std::nullopt;
        loSize = imageSize(loFmt, loW, loH);
    }

    // Locate high-res data.
    uint64_t hiOff = uint64_t(headerSize) + loSize;
    if (minor >= 3) {
        if (size < 80) return std::nullopt;
        uint32_t numRes = rd32(data + 68);
        if (numRes > 256 || 80 + uint64_t(numRes) * 8 > size) return std::nullopt;
        bool found = false;
        for (uint32_t i = 0; i < numRes; i++) {
            const uint8_t* e = data + 80 + size_t(i) * 8;
            if (e[0] == 0x30 && e[1] == 0 && e[2] == 0 && !(e[3] & 0x2)) {
                hiOff = rd32(e + 4);
                found = true;
                break;
            }
        }
        if (!found) return std::nullopt;
    }

    uint32_t faces = 1;
    if (flags & 0x4000u) faces = (minor <= 4 && firstFrame == 0xFFFF) ? 7 : 6;
    if (uint32_t(face) >= faces) return std::nullopt;

    // Compute offset of frame0/face0/slice0 for each mip. Stored smallest to largest.
    auto mipDim = [](uint32_t d, uint32_t l) { return std::max<uint32_t>(1, d >> l); };
    std::vector<uint64_t> offs(mipCount), sizes(mipCount);
    uint64_t cur = hiOff;
    for (int l = int(mipCount) - 1; l >= 0; l--) {
        uint32_t mw = mipDim(width, uint32_t(l)), mh = mipDim(height, uint32_t(l));
        uint64_t sz = imageSize(fmt, mw, mh);
        uint64_t slices = mipDim(depth, uint32_t(l));
        offs[l] = cur;
        sizes[l] = sz;
        cur += sz * slices * faces * frames;
        if (cur > size) {
            // Allow truncation only if the needed image itself fits (checked below); stop accumulating.
            if (offs[l] + sz > size) return std::nullopt;
            // Remaining larger mips cannot be located; mark as unavailable.
            for (int k = l - 1; k >= 0; k--) offs[k] = UINT64_MAX;
            break;
        }
    }

    VtfImage img;
    img.flags = flags;
    img.frames = int(frames);
    img.hasAlpha = formatHasAlpha(fmt, flags);
    img.format = forceRGBA ? TexFormat::RGBA8
                 : (fmt == F_DXT1 || fmt == F_DXT1_A) ? TexFormat::DXT1
                 : fmt == F_DXT3 ? TexFormat::DXT3
                 : fmt == F_DXT5 ? TexFormat::DXT5 : TexFormat::RGBA8;

    // Largest mip that fits maxDim.
    int start = -1;
    for (uint32_t l = 0; l < mipCount; l++) {
        if (mipDim(width, l) <= uint32_t(maxDim) && mipDim(height, l) <= uint32_t(maxDim)) { start = int(l); break; }
    }
    if (start < 0) start = int(mipCount) - 1;

    for (int l = start; l < int(mipCount); l++) {
        uint64_t faceOff = offs[l] == UINT64_MAX ? UINT64_MAX : offs[l] + uint64_t(face) * mipDim(depth, uint32_t(l)) * sizes[l];
        if (faceOff == UINT64_MAX || faceOff + sizes[l] > size) {
            if (img.mips.empty()) return std::nullopt;
            break;
        }
        uint32_t mw = mipDim(width, uint32_t(l)), mh = mipDim(height, uint32_t(l));
        const uint8_t* src = data + faceOff;
        TexMip m;
        m.width = int(mw); m.height = int(mh);
        if (isBc45(fmt)) {
            m.data.assign(size_t(mw) * mh * 4, 0);
            decodeBc45(fmt == F_ATI2N, src, mw, mh, m.data.data());
        } else if (isDxt(fmt)) {
            if (!forceRGBA) {
                m.data.assign(src, src + sizes[l]);
            } else {
                m.data.assign(size_t(mw) * mh * 4, 0);
                decodeDxt(fmt == F_DXT3 ? TexFormat::DXT3 : fmt == F_DXT5 ? TexFormat::DXT5 : TexFormat::DXT1,
                          src, int(mw), int(mh), m.data.data());
            }
        } else {
            m.data.assign(size_t(mw) * mh * 4, 0);
            convertToRGBA(fmt, src, mw, mh, m.data.data());
        }
        img.mips.push_back(std::move(m));
    }
    if (img.mips.empty()) return std::nullopt;
    img.width = img.mips[0].width;
    img.height = img.mips[0].height;
    return img;
}

} // namespace rf
