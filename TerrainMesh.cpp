#define NOMINMAX
#include "TerrainMesh.h"
#include "Log.h"
#include "Snapshot.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <unordered_map>

namespace
{
    constexpr uint32_t kPageShift = 16;
    constexpr uint32_t kPage = 1u << kPageShift;
    constexpr uint64_t kMaxTotalBytes = 1ull << 30;

    struct Page { std::vector<uint8_t> data; uint32_t ver = 0; };
    struct Shadow
    {
        uint64_t size = 0;
        uint32_t lastVer = 0;
        std::unordered_map<uint32_t, Page> pages;
    };

    std::mutex                 g_shadowMx;
    std::map<uint64_t, Shadow> g_shadow;
    uint32_t                   g_verCounter = 0;
    uint64_t                   g_totalBytes = 0;

    std::mutex                   g_drawMx;
    std::vector<TerrainDraw>     g_building, g_published;
    uint32_t                     g_pubSeq = 0, g_frames = 0;
    std::map<uint32_t, uint64_t> g_hist;
    std::map<uint32_t, uint64_t> g_seenIdx;

    std::mutex      g_camMx;
    CameraSnapshot  g_latestCam{};
    CameraSnapshot  g_pubCam{};
    CameraSnapshot  g_prevCam{};
    constexpr bool  kCamLag = false;

    std::atomic<uint64_t> g_missed{ 0 }, g_recorded{ 0 }, g_noIb{ 0 };

    std::map<uint64_t, Shadow>::iterator FindLocked(uint64_t va)
    {
        auto it = g_shadow.upper_bound(va);
        if (it == g_shadow.begin()) return g_shadow.end();
        --it;
        if (va - it->first >= it->second.size) return g_shadow.end();
        return it;
    }

    std::map<uint64_t, Shadow>::iterator EraseLocked(std::map<uint64_t, Shadow>::iterator it)
    {
        g_totalBytes -= (uint64_t)it->second.pages.size() * kPage;
        return g_shadow.erase(it);
    }

    bool ReadRangeLocked(const Shadow& s, uint64_t off, uint64_t n, uint8_t* out, uint32_t* maxVer)
    {
        bool any = false;
        uint64_t pos = off, end = off + n;
        while (pos < end)
        {
            uint32_t pi = (uint32_t)(pos >> kPageShift);
            uint32_t po = (uint32_t)(pos & (kPage - 1));
            uint64_t chunk = std::min<uint64_t>(kPage - po, end - pos);
            auto it = s.pages.find(pi);
            if (it != s.pages.end())
            {
                memcpy(out + (pos - off), it->second.data.data() + po, (size_t)chunk);
                if (maxVer && it->second.ver > *maxVer) *maxVer = it->second.ver;
                any = true;
            }
            else memset(out + (pos - off), 0, (size_t)chunk);
            pos += chunk;
        }
        return any;
    }
}

void terrain::OnBufferCreated(uint64_t gpuVa, uint64_t size)
{
    std::lock_guard<std::mutex> g(g_shadowMx);
    auto it = FindLocked(gpuVa);
    if (it != g_shadow.end()) EraseLocked(it);
    auto lo = g_shadow.lower_bound(gpuVa);
    while (lo != g_shadow.end() && lo->first < gpuVa + size) lo = EraseLocked(lo);
}

void terrain::OnCopy(uint64_t dstBase, uint64_t dstSize, uint64_t dstOffset, const void* src, uint64_t n)
{
    if (!dstBase || dstOffset + n > dstSize) return;
    const uint8_t* p = (const uint8_t*)src;
    std::lock_guard<std::mutex> g(g_shadowMx);
    Shadow& s = g_shadow[dstBase];
    s.size = dstSize;

    uint64_t pos = dstOffset, end = dstOffset + n;
    while (pos < end)
    {
        uint32_t pi = (uint32_t)(pos >> kPageShift);
        uint32_t po = (uint32_t)(pos & (kPage - 1));
        uint64_t chunk = std::min<uint64_t>(kPage - po, end - pos);
        Page& pg = s.pages[pi];
        if (pg.data.empty())
        {
            if (g_totalBytes + kPage > kMaxTotalBytes) { s.pages.erase(pi); return; }
            pg.data.assign(kPage, 0);
            g_totalBytes += kPage;
        }
        memcpy(pg.data.data() + po, p, (size_t)chunk);
        pg.ver = ++g_verCounter;
        s.lastVer = pg.ver;
        p += chunk; pos += chunk;
    }
}
static std::atomic<uint64_t> g_noOrg{ 0 };
void terrain::OnDraw(uint64_t vbVa, uint32_t vbSize, uint32_t stride,
    uint64_t ibVa, uint32_t ibSize, uint32_t ibFormat,
    uint32_t indexCount, uint32_t startIndex, int32_t baseVertex,
    const float* origin, const float* ent, uint32_t nBones)
{
    if (stride == 0 || indexCount == 0) return;

    const uint32_t sf = g_strideFilter.load();
    if (sf)
    {
        if (stride == sf) { if (!origin) { ++g_noOrg; return; } }
        else return;
    }
    else
    {
        std::lock_guard<std::mutex> g(g_drawMx);
        ++g_hist[stride];
        g_seenIdx[stride] += indexCount;
    }
    if (stride == 0 || indexCount == 0) return;

    TerrainDraw d{};
    const uint32_t isz = (ibFormat == 42) ? 4 : 2;
    {
        std::lock_guard<std::mutex> g(g_shadowMx);
        auto v = FindLocked(vbVa);
        auto i = FindLocked(ibVa);
        if (v == g_shadow.end() || i == g_shadow.end()) { ++g_missed; return; }

        d.vbBase = v->first;  d.vbOffset = (uint32_t)(vbVa - v->first);
        d.ibBase = i->first;  d.ibOffset = (uint32_t)(ibVa - i->first);

        uint64_t ibBegin = (uint64_t)d.ibOffset + (uint64_t)startIndex * isz;
        uint64_t ibBytes = (uint64_t)indexCount * isz;
        if (ibBegin + ibBytes > i->second.size) { ++g_noIb; return; }
        std::vector<uint8_t> tmp((size_t)ibBytes);
        if (!ReadRangeLocked(i->second, ibBegin, ibBytes, tmp.data(), nullptr)) { ++g_noIb; return; }

        uint32_t maxIdx = 0;
        if (isz == 2) for (uint32_t k = 0; k < indexCount; ++k) maxIdx = std::max<uint32_t>(maxIdx, ((const uint16_t*)tmp.data())[k]);
        else          for (uint32_t k = 0; k < indexCount; ++k) maxIdx = std::max<uint32_t>(maxIdx, ((const uint32_t*)tmp.data())[k]);

        uint64_t vbNeed = (uint64_t)(maxIdx + 1 + (baseVertex > 0 ? baseVertex : 0)) * stride;
        uint64_t vbRemain = v->second.size - d.vbOffset;
        d.vbSize = (uint32_t)std::min<uint64_t>({ vbNeed, (uint64_t)vbSize, vbRemain });

        uint64_t ibNeed = ((uint64_t)(startIndex + indexCount) * isz + kPage - 1) & ~(uint64_t)(kPage - 1);
        uint64_t ibRemain = i->second.size - d.ibOffset;
        d.ibSize = (uint32_t)std::min<uint64_t>({ ibNeed, (uint64_t)ibSize, ibRemain });
    }
    d.stride = stride;
    d.ibFormat = ibFormat;
    d.indexCount = indexCount;
    d.startIndex = startIndex;
    d.baseVertex = baseVertex;
    if (origin)
    {
        d.origin[0] = origin[0]; d.origin[1] = origin[1]; d.origin[2] = origin[2];
        d.hasOrigin = true;
    }
    if (ent && nBones)
    {
        if (nBones > 24) nBones = 24;
        memcpy(d.ent, ent, 64);
        memcpy(d.bones, ent + 16, (size_t)nBones * 64);
        d.nBones = nBones;
        d.hasEnt = true;
    }
    ++g_recorded;
    std::lock_guard<std::mutex> g(g_drawMx);
    g_building.push_back(d);
}

void terrain::EndFrame()
{
    static ULONGLONG s_next = 0;
    if (g_capturing.load())
    {
        {
            std::lock_guard<std::mutex> c(g_camMx);
            g_pubCam = g_latestCam;
        }
        std::lock_guard<std::mutex> g(g_drawMx);
        g_published.swap(g_building);
        g_building.clear();
        ++g_pubSeq;
    }
    const ULONGLONG now = GetTickCount64();
    const bool next = now >= s_next;
    if (next)
    {
        s_next = now + 50;
        std::lock_guard<std::mutex> g(g_drawMx);
        g_building.clear();
    }
    g_capturing.store(next);

    const bool doLog = (++g_frames % 300 == 0);
    if (!doLog) return;

    size_t shadows, pages = 0;
    uint64_t bytes;
    {
        std::lock_guard<std::mutex> g(g_shadowMx);
        shadows = g_shadow.size();
        bytes = g_totalBytes;
        for (auto& e : g_shadow) pages += e.second.pages.size();
    }
    std::vector<std::pair<uint64_t, uint32_t>> top;
    size_t pub;
    {
        std::lock_guard<std::mutex> g(g_drawMx);
        pub = g_published.size();
        for (auto& e : g_hist) top.push_back({ e.second, e.first });
        g_hist.clear();
    }
    std::sort(top.begin(), top.end(), [](auto& a, auto& b) { return a.first > b.first; });
    Logf("[terrain] published=%zu recorded=%llu shadowMissed=%llu noIb=%llu shadows=%zu pages=%zu shadowMB=%llu",
        pub, (unsigned long long)g_recorded.load(), (unsigned long long)g_missed.load(),
        (unsigned long long)g_noIb.load(), shadows, pages, (unsigned long long)(bytes >> 20));
    for (size_t i = 0; i < top.size() && i < 8; ++i)
        Logf("[terrain]   stride=%u draws=%llu", top[i].second, (unsigned long long)top[i].first);
}

void terrain::Clear()
{
    { std::lock_guard<std::mutex> g(g_shadowMx); g_shadow.clear(); g_totalBytes = 0; }
    { std::lock_guard<std::mutex> g(g_drawMx);   g_building.clear(); g_published.clear(); }
}

bool terrain::FetchDraws(uint32_t& lastSeq, std::vector<TerrainDraw>& out)
{
    std::lock_guard<std::mutex> g(g_drawMx);
    if (lastSeq == g_pubSeq) return false;
    lastSeq = g_pubSeq;
    out = g_published;
    return true;
}
void terrain::SetLatestCamera(const CameraSnapshot& c)
{
    std::lock_guard<std::mutex> g(g_camMx);
    g_latestCam = c;
}

bool terrain::GetPublishedCamera(CameraSnapshot& out)
{
    std::lock_guard<std::mutex> g(g_camMx);
    out = g_pubCam;
    return out.valid;
}

int terrain::ReadWindow(uint64_t base, uint32_t off, uint32_t size, uint32_t knownVersion,
    std::vector<uint8_t>& out, uint32_t& newVersion)
{
    std::lock_guard<std::mutex> g(g_shadowMx);
    auto it = g_shadow.find(base);
    if (it == g_shadow.end()) return 0;
    const Shadow& s = it->second;
    if ((uint64_t)off + size > s.size) return 0;

    uint32_t maxVer = 0;
    bool any = false;
    for (uint32_t pi = off >> kPageShift; pi <= (off + size - 1) >> kPageShift; ++pi)
    {
        auto p = s.pages.find(pi);
        if (p != s.pages.end()) { any = true; maxVer = std::max(maxVer, p->second.ver); }
    }
    if (!any) return 0;
    newVersion = maxVer;
    if (maxVer == knownVersion) return 1;

    out.resize(size);
    ReadRangeLocked(s, off, size, out.data(), nullptr);
    return 2;
}
std::vector<uint32_t> terrain::GetSeenStrides()
{
    std::vector<std::pair<uint64_t, uint32_t>> v;
    {
        std::lock_guard<std::mutex> g(g_drawMx);
        for (auto& e : g_seenIdx) if (e.first >= 12) v.push_back({ e.second, e.first });
    }
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.first > b.first; });
    std::vector<uint32_t> out;
    for (size_t i = 0; i < v.size() && i < 6; ++i) out.push_back(v[i].second);
    return out;
}
uint64_t terrain::GetShadowSize(uint64_t base)
{
    std::lock_guard<std::mutex> g(g_shadowMx);
    auto it = g_shadow.find(base);
    return it == g_shadow.end() ? 0 : it->second.size;
}

bool terrain::CopyDirtyPages(uint64_t base, uint32_t sinceVer, uint32_t maxPages,
    std::vector<DirtyPage>& out, uint32_t& newVer)
{
    out.clear();
    std::lock_guard<std::mutex> g(g_shadowMx);
    auto it = g_shadow.find(base);
    if (it == g_shadow.end()) return false;
    if (it->second.lastVer <= sinceVer) return false;

    std::vector<std::pair<uint32_t, uint32_t>> v;
    for (auto& e : it->second.pages)
        if (e.second.ver > sinceVer) v.push_back({ e.second.ver, e.first });
    if (v.empty()) return false;

    std::sort(v.begin(), v.end());
    if (v.size() > maxPages) v.resize(maxPages);
    for (auto& p : v)
    {
        DirtyPage dp;
        dp.pageIdx = p.second;
        dp.data = it->second.pages[p.second].data;
        out.push_back(std::move(dp));
        newVer = p.first;
    }
    return true;
}