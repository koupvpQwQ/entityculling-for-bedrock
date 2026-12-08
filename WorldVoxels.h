#pragma once
#include <cstdint>
#include <vector>
#include "TerrainMesh.h"

namespace wv
{
    constexpr int kN = 256, kNy = 128;
    constexpr int kReachXZ = 112, kReachY = 48;

    constexpr int kTriCap = 512;
    constexpr int kTriTexels = kTriCap * 3;
    constexpr int kChunkSlots = (kN / 16) * (kN / 16) * (kNy / 16);

    inline int ChunkSlot(int cx, int cy, int cz)
    {
        return ((cy % kNy + kNy) % kNy / 16) * 256 + ((cz % kN + kN) % kN / 16) * 16 + ((cx % kN + kN) % kN / 16);
    }

    void SetCameraApprox(const float pos[3]);
    bool GetCameraWorld(float out[3]);

    bool IsOpaque(int wx, int wy, int wz);

    bool Ingest(const std::vector<TerrainDraw>& draws);

    struct ChunkData
    {
        int x = 0, y = 0, z = 0;
        std::vector<uint8_t>  occ;
        std::vector<uint32_t> col;
        uint32_t              triCount = 0;
        std::vector<float>    tri;
        std::vector<uint16_t> cell;
    };
    bool DrainDirty(std::vector<ChunkData>& out, size_t maxChunks);

    inline int Wrap(int v, int n) { int r = v % n; return r < 0 ? r + n : r; }
}