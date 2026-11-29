#pragma once
// VTF texture reader (versions 7.0 - 7.5). Clean-room implementation.
#include <cstdint>
#include <vector>
#include <optional>

namespace rf {

enum class TexFormat { RGBA8, DXT1, DXT3, DXT5 }; // what the GPU upload path expects

struct TexMip {
    int width = 0, height = 0;
    std::vector<uint8_t> data; // RGBA8 tightly packed, or raw DXT blocks
};

struct VtfImage {
    int width = 0, height = 0;   // of the largest mip returned (mips[0])
    TexFormat format = TexFormat::RGBA8;
    uint32_t flags = 0;          // VTF header flags
    int frames = 1;
    bool hasAlpha = false;
    std::vector<TexMip> mips;    // mips[0] is the largest kept; descending to 1x1 (or 4x4 min for DXT is fine)
};

// Decode frame 0, face 0, slice 0.
// maxDim: skip larger mips so mips[0].width,height <= maxDim (keeps memory down).
// Formats: RGBA8888(0) ABGR8888(1) RGB888(2) BGR888(3) RGB565(4) I8(5) IA88(6) A8(8)
// RGB888_BLUESCREEN(9) BGR888_BLUESCREEN(10) ARGB8888(11) BGRA8888(12) DXT1(13) DXT3(14) DXT5(15)
// BGRX8888(16) BGR565(17) BGRX5551(18) BGRA4444(19) DXT1_ONEBITALPHA(20) BGRA5551(21) UV88(22)
// UVWQ8888(23) RGBA16161616F(24, convert to RGBA8 with a simple clamp/tonemap) RGBA16161616(25).
// DXT formats are returned raw (format=DXT*) unless forceRGBA is true, in which case they are
// CPU-decoded to RGBA8. Everything else is converted to RGBA8.
// Cubemap (flag 0x4000 ENVMAP) / volume textures: return face 0 / slice 0 only.
// Returns nullopt on malformed input. Never reads out of bounds.
std::optional<VtfImage> loadVtf(const uint8_t* data, size_t size, int maxDim = 4096, bool forceRGBA = false);

// Same as loadVtf but for cubemap face `face` (0..5: +X? order as stored: right, left, back, front, up, down).
std::optional<VtfImage> loadVtfFace(const uint8_t* data, size_t size, int face, int maxDim = 4096, bool forceRGBA = false);

// CPU DXT decode helpers (also used as GL fallback). out = w*h*4 RGBA8.
void decodeDxt(TexFormat fmt, const uint8_t* blocks, int w, int h, uint8_t* out);

} // namespace rf
