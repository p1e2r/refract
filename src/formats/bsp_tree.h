#pragma once
// BSP spatial structures parsed straight from raw VBSP bytes: node/leaf tree, PVS, leaf ambient cubes.
// Clean-room, written from format knowledge. Independent of rf::Bsp (bsp.h) so it can be loaded separately.
#include "core/math.h"
#include "core/vfs.h"
#include <cstdint>
#include <string>
#include <vector>

namespace rf {

struct BspTreePlane { Vec3 n; float d = 0; };            // front side: dot(n,p) - d >= 0
struct BspTreeNode {
    int plane = 0;
    int child[2] = {0, 0};                               // >= 0 node index, < 0 leaf = -(c+1); [0] front, [1] back
    int16_t mins[3] = {0, 0, 0}, maxs[3] = {0, 0, 0};
    uint16_t firstFace = 0, numFaces = 0;
    int16_t area = 0;
};
struct BspTreeLeaf {
    int contents = 0;
    int16_t cluster = -1;                                // -1 = no vis cluster (solid / outside)
    int16_t area = 0;                                    // low 9 bits of the packed area/flags short
    int16_t flags = 0;                                   // high 7 bits
    int16_t mins[3] = {0, 0, 0}, maxs[3] = {0, 0, 0};
    uint16_t firstLeafFace = 0, numLeafFaces = 0, firstLeafBrush = 0, numLeafBrushes = 0;
    int16_t waterDataId = 0;
};
struct BspAmbientSample {
    Vec3 pos;                                            // world position (decoded from the 0..255 bytes + leaf bounds)
    Vec3 cube[6];                                        // linear RGB, order +X,-X,+Y,-Y,+Z,-Z
};

struct BspTree {
    int version = 0;
    std::vector<BspTreePlane> planes;
    std::vector<BspTreeNode> nodes;
    std::vector<BspTreeLeaf> leaves;
    std::vector<uint16_t> leafFaces, leafBrushes;

    // Visibility. numClusters == 0 means "no vis data" (everything visible).
    int numClusters = 0;
    std::vector<uint8_t> visData;                        // raw lump
    std::vector<std::array<int32_t, 2>> visOfs;          // per cluster {PVS, PAS} byte offsets into visData

    // Ambient: per-leaf slice into `ambientSamples` (samples are already decoded).
    std::vector<std::pair<uint32_t, uint32_t>> leafAmbient; // {count, first} per leaf (may be empty)
    std::vector<BspAmbientSample> ambientSamples;

    // Walk the tree from node `headNode` (0 = world). Returns leaf index, or -1 if the tree is empty/corrupt.
    int pointLeaf(Vec3 p, int headNode = 0) const;
    int leafCluster(int leaf) const;                     // -1 for invalid leaf or leaf without cluster
    // PVS row for `cluster` expanded to (numClusters+7)/8 bytes (bit c of byte c>>3, LSB first).
    // Empty vector if no vis data / bad cluster. Truncated RLE data leaves the remaining bits zero.
    std::vector<uint8_t> decompressPVS(int cluster) const;
    std::vector<uint8_t> decompressPAS(int cluster) const;
    // true if `toCluster` is in the PVS of `fromCluster`. No vis data or fromCluster < 0 -> true (draw everything);
    // toCluster < 0 or out of range -> false.
    bool clusterVisible(int fromCluster, int toCluster) const;
    // Interpolated ambient cube at p (linear RGB, +X,-X,+Y,-Y,+Z,-Z). Blends the (up to) 3 nearest samples of
    // p's leaf with weights 1/(dist+1). Returns false if p's leaf has no samples.
    bool ambientCube(Vec3 p, Vec3 out[6]) const;
};

// Decode Source ColorRGBExp32 {r,g,b,exp(signed)} to linear float: c/255 * 2^exp.
Vec3 decodeColorRGBExp32(const uint8_t* p);

bool loadBspTree(const Bytes& bsp, BspTree& out, std::string& err);

} // namespace rf
