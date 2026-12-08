#pragma once
#include <atomic>
#include <cstdint>
#include <vector>
#include "Snapshot.h"

struct TerrainDraw
{
    uint64_t vbBase = 0, ibBase = 0;
    uint32_t vbOffset = 0, ibOffset = 0;
    uint32_t vbSize = 0, ibSize = 0;
    uint32_t stride = 0;
    uint32_t ibFormat = 0;
    uint32_t indexCount = 0, startIndex = 0;
    int32_t  baseVertex = 0;
    float    origin[3] = { 0, 0, 0 };
    bool     hasOrigin = false;
    float    ent[16] = {};
    float    bones[16 * 24] = {};
    uint32_t nBones = 0;
    bool     hasEnt = false;
};

inline constexpr uint32_t kMaxDrawsPerFrame = 20000;

namespace terrain
{
    inline std::atomic<bool>     g_enabled{ true };
    inline std::atomic<uint32_t> g_strideFilter{ 0 };
    inline std::atomic<uint32_t> g_minIndex{ 0 };
    inline std::atomic<int>      g_posFormat{ 1 };
    inline std::atomic<bool>     g_capturing{ true };

    void OnBufferCreated(uint64_t gpuVa, uint64_t size);
    void OnCopy(uint64_t dstBase, uint64_t dstSize, uint64_t dstOffset, const void* src, uint64_t n);
    void OnDraw(uint64_t vbVa, uint32_t vbSize, uint32_t stride,
        uint64_t ibVa, uint32_t ibSize, uint32_t ibFormat,
        uint32_t indexCount, uint32_t startIndex, int32_t baseVertex,
        const float* origin, const float* ent = nullptr, uint32_t nBones = 0);
    void EndFrame();
    void Clear();

    bool FetchDraws(uint32_t& lastSeq, std::vector<TerrainDraw>& out);
    bool GetPublishedCamera(CameraSnapshot& out);
    void SetLatestCamera(const CameraSnapshot& c);
    int  ReadWindow(uint64_t base, uint32_t off, uint32_t size, uint32_t knownVersion,
        std::vector<uint8_t>& out, uint32_t& newVersion);
    std::vector<uint32_t> GetSeenStrides();

    inline constexpr uint32_t kPageBytes = 1u << 16;
    struct DirtyPage { uint32_t pageIdx = 0; std::vector<uint8_t> data; };
    uint64_t GetShadowSize(uint64_t base);
    bool CopyDirtyPages(uint64_t base, uint32_t sinceVer, uint32_t maxPages,
        std::vector<DirtyPage>& out, uint32_t& newVer);
}

inline bool IsTerrainCandidate(const TerrainDraw& d)
{
    if (d.stride < 12) return false;
    uint32_t sf = terrain::g_strideFilter.load();
    if (sf && d.stride != sf) return false;
    return d.indexCount >= terrain::g_minIndex.load();
}