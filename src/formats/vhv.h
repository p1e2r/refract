#pragma once
// Static-prop baked vertex lighting ("sp_hdr_<N>.vhv" / "sp_<N>.vhv" in the map pakfile). Clean-room.
//
// Layout: header(40) { i32 version(2); u32 checksum; u32 vertexFlags; u32 vertexSize(4); u32 numVertexes;
//   i32 numMeshes; i32 unused[4] }, then numMeshes x { i32 lod; u32 vertexCount; u32 offset(absolute);
//   i32 unused[4] } (28 bytes each), then vertex data (vertexSize bytes per vertex).
// Per-mesh colors follow the order of that mesh's VTX vertices (strip groups in order, then vertices) --
// i.e. exactly MdlMesh::vtxToVertex, mesh i of the file <-> i-th VTX mesh. NOTE: MdlModel::meshes drops VTX
// meshes with no triangles, so match by walking the VTX meshes in order (a mesh with vtxToVertex.size()==
// vertexCount that is kept corresponds 1:1; an empty VTX mesh has vertexCount 0 here).
#include "core/vfs.h"
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace rf {

struct VhvMesh {
    std::vector<std::array<uint8_t, 4>> colors; // raw file bytes, in file order (usually B,G,R,A)
};

struct VhvData {
    int version = 0;
    uint32_t checksum = 0;      // must equal MdlModel::checksum
    uint32_t vertexFlags = 0;
    uint32_t numVertexes = 0;   // total across all LODs as declared by the header
    std::vector<VhvMesh> meshes; // LOD 0 only, file order
};

struct VhvColor { float r, g, b, a; };

// Convert one raw vertex color to float. Choice: stored bytes are display-referred (gamma-encoded), so
//   linear = (byte/255)^gamma   (default gamma 2.2), then * scale (default 1; some lighting setups want 2).
// bgra=true (default) treats bytes as {B,G,R,A}; false treats them as {R,G,B,A}. Alpha is byte/255, unmodified.
VhvColor vhvLinearize(const std::array<uint8_t, 4>& raw, bool bgra = true, float gamma = 2.2f, float scale = 1.f);

bool loadVhv(const Bytes& data, VhvData& out, std::string& err);

} // namespace rf
