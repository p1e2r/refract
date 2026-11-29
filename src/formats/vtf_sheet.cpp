// VTF "sheet" resource reader (sprite-sheet sequences for animated particle sprites). Clean-room implementation
// from the public VTF 7.3 resource-directory description; every read is bounds-checked.
#include "formats/vtf_sheet.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace rf {

bool parseVtfSheet(const uint8_t* d, size_t size, SpriteSheet& out) {
    out = SpriteSheet{};
    auto rd32 = [&](size_t o) -> uint32_t { return (uint32_t)d[o] | ((uint32_t)d[o + 1] << 8) | ((uint32_t)d[o + 2] << 16) | ((uint32_t)d[o + 3] << 24); };
    if (!d || size < 80 || std::memcmp(d, "VTF\0", 4) != 0) return false;
    uint32_t major = rd32(4), minor = rd32(8);
    if (major != 7 || minor < 3) return false;
    uint32_t numRes = rd32(68);
    if (numRes > 256 || 80 + (uint64_t)numRes * 8 > size) return false;
    for (uint32_t i = 0; i < numRes; i++) {
        size_t e = 80 + (size_t)i * 8;
        if (!(d[e] == 0x10 && d[e + 1] == 0 && d[e + 2] == 0)) continue;
        if (d[e + 3] & 0x2) return false;   // "no data chunk" flag: sheets always carry data
        uint64_t off = rd32(e + 4);
        if (off + 4 > size) return false;
        uint32_t len = rd32((size_t)off);
        if (off + 4 + (uint64_t)len > size) return false;
        const uint8_t* p = d + off + 4; const uint8_t* end = p + len;
        // two layouts are tried: frames directly after the sequence header, or a stored total time first
        for (int variant = 0; variant < 2; variant++) {
            SpriteSheet s;
            const uint8_t* q = p;
            auto ri = [&](int32_t& v) { if (end - q < 4) return false; std::memcpy(&v, q, 4); q += 4; return true; };
            auto rf_ = [&](float& v) { if (end - q < 4) return false; std::memcpy(&v, q, 4); q += 4; return std::isfinite(v); };
            int32_t ver, nseq;
            if (!ri(ver) || !ri(nseq) || ver < 0 || ver > 1 || nseq < 0 || nseq > 1024) return false;
            s.samples = ver == 0 ? 1 : 4;
            bool ok = true;
            for (int32_t k = 0; k < nseq && ok; k++) {
                int32_t num, clamp, nframes; float total = 0;
                if (!ri(num) || !ri(clamp) || !ri(nframes) || num < 0 || num > 1023 || nframes < 0 ||
                    (size_t)nframes > (size_t)(end - q) / 4) { ok = false; break; }
                if (variant == 1 && !rf_(total)) { ok = false; break; }
                if ((size_t)num >= s.seqs.size()) s.seqs.resize((size_t)num + 1);
                SpriteSheet::Sequence& sq = s.seqs[(size_t)num];
                sq.clamp = clamp != 0; sq.frames.clear(); sq.total = 0;
                for (int32_t f = 0; f < nframes && ok; f++) {
                    SpriteSheet::Frame fr;
                    if (!rf_(fr.duration)) { ok = false; break; }
                    for (int smp = 0; smp < s.samples && ok; smp++)
                        for (int c = 0; c < 4; c++) if (!rf_(fr.rect[smp][c])) { ok = false; break; }
                    sq.total += std::max(fr.duration, 0.f);
                    sq.frames.push_back(fr);
                }
            }
            if (ok && q == end) { out = std::move(s); return !out.seqs.empty(); }
        }
        return false;
    }
    return false;
}

} // namespace rf
