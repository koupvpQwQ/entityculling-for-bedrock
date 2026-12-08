#pragma once
#include <vector>
#include <cstdint>
struct IDXGISwapChain;

struct UiDraw
{
    uint64_t vbVa, ibVa;
    uint32_t vbSize, ibSize, ibFmt, stride;
    uint64_t vbBase, ibBase;
    uint32_t vbOffset, ibOffset;
    uint32_t indexCount, startIndex;
    int32_t  baseVertex;
    float    cbv2[16];
    float    cbv3[16];
    uint64_t rootTable[16];
    uint64_t texRes;
    std::vector<uint8_t> vb, ib;
    uint32_t vertexCount;
};

bool TerrainCaptureInstall();
void TerrainCaptureUninstall();
void TerrainCaptureLogStats();
void TerrainCaptureSetBackbuffers(IDXGISwapChain* sc);
void TerrainCaptureUiEndFrame();
void TerrainCaptureSnapshotUi(std::vector<UiDraw>& out);