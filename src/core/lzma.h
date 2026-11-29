// Clean-room LZMA1 decoder written from the published algorithm description. MIT licensed.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rf {

// Decode a raw LZMA1 stream. props5 = {lc/lp/pb byte, 32-bit LE dictionary size}.
// Exactly dstLen bytes are produced. Returns false on corrupt/truncated input; never reads or
// writes out of bounds.
bool lzmaDecode(const uint8_t* props5, const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen);

// Valve lump/game-lump wrapper: { "LZMA", u32 actualSize, u32 lzmaSize, u8 props[5] } + lzmaSize bytes.
bool decompressValveLzma(const uint8_t* data, size_t len, std::vector<uint8_t>& out);

} // namespace rf
