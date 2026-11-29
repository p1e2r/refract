#pragma once
// VTF "sheet" resource (resource tag 0x10,0,0): sprite-sheet sequences used by animated particle sprites.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rf {

struct SpriteSheet {
    struct Frame { float duration = 0; float rect[4][4] = {}; };   // per sample: uMin vMin uMax vMax
    struct Sequence { bool clamp = false; float total = 0; std::vector<Frame> frames; };
    std::vector<Sequence> seqs;   // indexed by sequence number (missing numbers have no frames)
    int samples = 1;              // images per frame (1 for version 0 sheets, 4 for version 1)
    bool empty() const { return seqs.empty(); }
};
// Finds and parses the sheet resource of a VTF (7.3+ resource directory). False if there is none / it is malformed.
bool parseVtfSheet(const uint8_t* data, size_t size, SpriteSheet& out);

} // namespace rf
