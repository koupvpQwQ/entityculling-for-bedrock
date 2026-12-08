#define NOMINMAX
#include "WorldVoxels.h"
#include "Log.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
namespace
{
    std::mutex g_camMx;
    float g_camApprox[3] = {};
    bool  g_camValid = false;
    float g_camPrecise[3] = {};
    bool  g_camPreciseValid = false;

    std::mutex g_gridMx;
    std::vector<uint8_t>  g_occ;
    std::vector<uint32_t> g_color;
    std::atomic<const uint8_t*> g_occRead{ nullptr };

    struct ChunkKey
    {
        int x, y, z;
        bool operator==(const ChunkKey& o) const { return x == o.x && y == o.y && z == o.z; }
    };
    struct KeyHash
    {
        size_t operator()(const ChunkKey& k) const
        {
            return (size_t)((uint32_t)k.x * 73856093u ^ (uint32_t)k.y * 19349663u ^ (uint32_t)k.z * 83492791u);
        }
    };
    std::unordered_set<ChunkKey, KeyHash> g_dirty;

    struct MeshStore { std::vector<float> tri; uint32_t n = 0; std::vector<uint16_t> cell; };
    std::unordered_map<ChunkKey, MeshStore, KeyHash> g_mesh;

    struct DrawSig { uint64_t id; uint32_t ver; };
    struct Chunk { std::vector<DrawSig> sigs; };
    std::unordered_map<ChunkKey, Chunk, KeyHash> g_chunks;

    int Round16(float v) { return (int)std::lround(v / 16.0f) * 16; }

    inline size_t Idx(int wx, int wy, int wz)
    {
        return ((size_t)wv::Wrap(wy, wv::kNy) * wv::kN + wv::Wrap(wz, wv::kN)) * wv::kN + wv::Wrap(wx, wv::kN);
    }

    float Half(uint16_t h)
    {
        const uint32_t s = (h >> 15) & 1, e = (h >> 10) & 0x1F, m = h & 0x3FF;
        const float v = e == 0 ? std::ldexp((float)m, -24) : std::ldexp((float)(m | 0x400), (int)e - 25);
        return s ? -v : v;
    }

    uint64_t DrawId(const TerrainDraw& d)
    {
        uint64_t h = d.vbBase ^ ((uint64_t)d.vbOffset << 1);
        const uint64_t K = 0x9E3779B97F4A7C15ull;
        h = (h * K) ^ (((uint64_t)d.ibOffset << 32) | d.startIndex);
        h = (h * K) ^ (((uint64_t)d.indexCount << 32) | (uint32_t)d.baseVertex);
        return h;
    }

    struct RawTri { float p[3][3]; uint32_t rgb; int lo[3], hi[3]; bool diag; };
    struct FaceRec { RawTri t; uint32_t abgr; };

    struct LocalChunk
    {
        uint8_t  occ[4096];
        uint32_t col[4096];
        uint8_t  owned[4096];
        std::vector<RawTri>  mesh;
        std::vector<FaceRec> faces;
        LocalChunk() { memset(occ, 0, sizeof(occ)); memset(col, 0, sizeof(col)); memset(owned, 0, sizeof(owned)); }
    };

    void TriRange(const float p[3][3], const float n[3], int lo[3], int hi[3])
    {
        for (int a = 0; a < 3; ++a)
        {
            const float mn = std::min({ p[0][a], p[1][a], p[2][a] });
            const float mx = std::max({ p[0][a], p[1][a], p[2][a] });
            lo[a] = (int)std::floor(mn + 0.01f);
            hi[a] = (int)std::ceil(mx - 0.01f) - 1;
            if (hi[a] < lo[a]) { const int c = (int)std::lround(mn); lo[a] = hi[a] = n[a] > 0 ? c - 1 : c; }
            lo[a] = std::max(lo[a], 0); hi[a] = std::min(hi[a], 15);
        }
    }

    template <class F> void ForCells(const RawTri& t, F f)
    {
        for (int y = t.lo[1]; y <= t.hi[1]; ++y)
            for (int z = t.lo[2]; z <= t.hi[2]; ++z)
                for (int x = t.lo[0]; x <= t.hi[0]; ++x) f((y * 16 + z) * 16 + x);
    }

    void Voxelize(const TerrainDraw& d, const std::vector<uint8_t>& vb, const std::vector<uint8_t>& ib, LocalChunk& lc)
    {
        const size_t nv = vb.size() / d.stride;
        if (ib.size() < (size_t)d.indexCount * 2) return;
        const uint16_t* idx = reinterpret_cast<const uint16_t*>(ib.data());
        const uint32_t base = (uint32_t)d.baseVertex;

        for (uint32_t t = 0; t + 3 <= d.indexCount; t += 3)
        {
            float p[3][3]; uint8_t col[4] = { 255, 255, 255, 255 };
            bool ok = true;
            for (int k = 0; k < 3; ++k)
            {
                const size_t v = (size_t)base + idx[t + k];
                if (v >= nv) { ok = false; break; }
                const uint8_t* q = vb.data() + v * d.stride;
                uint16_t h[3]; memcpy(h, q, 6);
                p[k][0] = Half(h[0]); p[k][1] = Half(h[1]); p[k][2] = Half(h[2]);
                if (k == 0) memcpy(col, q + 8, 4);

                {
                    static std::atomic<uint32_t> s_vn{ 0 }, s_logged{ 0 };
                    if (s_vn.fetch_add(1) % 50 == 0 && s_logged.fetch_add(1) < 40)
                    {
                        uint16_t u4[4]; memcpy(u4, q + 12, 8);
                        float f2[2];    memcpy(f2, q + 12, 8);
                        Logf("[vtx] pos=%.2f %.2f %.2f col=%02X%02X%02X%02X | b8-11=%02X%02X%02X%02X "
                            "| h4=%.4f %.4f %.4f %.4f | f2=%.4f %.4f | raw12-19=%02X%02X%02X%02X %02X%02X%02X%02X",
                            p[k][0], p[k][1], p[k][2],
                            q[8], q[9], q[10], q[11], q[8], q[9], q[10], q[11],
                            Half(u4[0]), Half(u4[1]), Half(u4[2]), Half(u4[3]),
                            f2[0], f2[1],
                            q[12], q[13], q[14], q[15], q[16], q[17], q[18], q[19]);
                    }
                }
            }
            if (!ok || (col[3] > 0 && col[3] < 250)) continue;
            const float e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
            const float e2[3] = { p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2] };
            const float n[3] = { e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0] };
            const float an[3] = { std::fabs(n[0]), std::fabs(n[1]), std::fabs(n[2]) };
            const float len = an[0] + an[1] + an[2];
            if (len < 1e-6f) continue;
            const int ax = an[0] > an[1] ? (an[0] > an[2] ? 0 : 2) : (an[1] > an[2] ? 1 : 2);
            const bool axisAligned = an[ax] >= 0.98f * len;

            {
                static std::atomic<uint32_t> s_tn{ 0 }, s_logged{ 0 };
                if (s_tn.fetch_add(1) % 200 < 4 && s_logged.fetch_add(1) < 48)
                {
                    char b[600]; int o = 0;
                    for (int k = 0; k < 3; ++k)
                    {
                        const uint8_t* q = vb.data() + ((size_t)base + idx[t + k]) * d.stride;
                        uint16_t w[10]; memcpy(w, q, 20);
                        o += snprintf(b + o, sizeof(b) - o,
                            "| %.1f,%.1f,%.1f w3=%04X u=%04X v=%04X z=%04X l=%04X ",
                            p[k][0], p[k][1], p[k][2], w[3], w[6], w[7], w[8], w[9]);
                    }
                    Logf("[uv] ax=%d sgn=%c %s", ax, n[ax] > 0 ? '+' : '-', b);
                }
            }

            RawTri tr{};
            memcpy(tr.p, p, sizeof(p));
            tr.rgb = (uint32_t)col[0] << 16 | (uint32_t)col[1] << 8 | col[2];
            tr.diag = !axisAligned;
            TriRange(p, n, tr.lo, tr.hi);

            bool full = false;
            if (axisAligned)
            {
                auto I = [](float v) { return std::fabs(v - std::round(v)) <= 0.02f; };
                const int a1 = (ax + 1) % 3, a2 = (ax + 2) % 3;
                const float mn1 = std::min({ p[0][a1], p[1][a1], p[2][a1] }), mx1 = std::max({ p[0][a1], p[1][a1], p[2][a1] });
                const float mn2 = std::min({ p[0][a2], p[1][a2], p[2][a2] }), mx2 = std::max({ p[0][a2], p[1][a2], p[2][a2] });
                full = I(p[0][ax]) && I(mn1) && I(mx1) && I(mn2) && I(mx2);
            }

            if (full)
            {
                const uint32_t abgr = 0xFF000000u | (uint32_t)col[2] << 16 | (uint32_t)col[1] << 8 | col[0];
                lc.faces.push_back({ tr, abgr });
            }
            else
            {
                lc.mesh.push_back(tr);
                ForCells(tr, [&](int i) { lc.owned[i] = 1; });
            }
        }
    }

    void Finalize(LocalChunk& lc)
    {
        for (const FaceRec& f : lc.faces)
        {
            bool owned = false;
            ForCells(f.t, [&](int i) { owned |= lc.owned[i] != 0; });
            if (owned) { lc.mesh.push_back(f.t); continue; }
            ForCells(f.t, [&](int i) { lc.occ[i] = 255; lc.col[i] = f.abgr; });
        }
        lc.faces.clear();
    }

    void BuildMesh(const std::vector<RawTri>& raw, MeshStore& ms)
    {
        std::vector<const RawTri*> order;
        order.reserve(raw.size());
        for (const RawTri& t : raw) order.push_back(&t);
        std::stable_sort(order.begin(), order.end(), [](const RawTri* a, const RawTri* b) { return a->diag < b->diag; });

        uint16_t cnt[4096] = {};
        int total = 0;
        std::vector<const RawTri*> use;
        for (const RawTri* t : order)
        {
            int n = 0; bool full = false;
            ForCells(*t, [&](int i) { ++n; full |= cnt[i] >= 127; });
            if (n == 0 || full || total + n > wv::kTriCap) continue;
            total += n; use.push_back(t);
            ForCells(*t, [&](int i) { ++cnt[i]; });
        }

        uint16_t start[4096], fill[4096] = {};
        int s = 0;
        for (int i = 0; i < 4096; ++i) { start[i] = (uint16_t)s; s += cnt[i]; }

        ms.n = (uint32_t)total;
        ms.tri.assign((size_t)total * 12, 0.0f);
        ms.cell.assign(4096, 0);
        for (const RawTri* t : use)
        {
            const float* v0 = t->p[0];
            const float e1[3] = { t->p[1][0] - v0[0], t->p[1][1] - v0[1], t->p[1][2] - v0[2] };
            const float e2[3] = { t->p[2][0] - v0[0], t->p[2][1] - v0[1], t->p[2][2] - v0[2] };
            ForCells(*t, [&](int i) {
                float* o = &ms.tri[(size_t)(start[i] + fill[i]++) * 12];
                o[0] = v0[0]; o[1] = v0[1]; o[2] = v0[2]; o[3] = (float)t->rgb;
                o[4] = e1[0]; o[5] = e1[1]; o[6] = e1[2];
                o[8] = e2[0]; o[9] = e2[1]; o[10] = e2[2];
                });
        }
        for (int i = 0; i < 4096; ++i)
            if (cnt[i]) ms.cell[i] = (uint16_t)(start[i] | (cnt[i] << 9));
    }

    void EnsureGridLocked()
    {
        if (!g_occ.empty()) return;
        g_occ.assign((size_t)wv::kN * wv::kNy * wv::kN, 0);
        g_color.assign((size_t)wv::kN * wv::kNy * wv::kN, 0);
        g_occRead.store(g_occ.data(), std::memory_order_release);
    }

    void StoreChunk(const ChunkKey& k, const LocalChunk& lc)
    {
        MeshStore ms;
        if (!lc.mesh.empty()) BuildMesh(lc.mesh, ms);

        std::lock_guard<std::mutex> g(g_gridMx);
        EnsureGridLocked();
        for (int y = 0; y < 16; ++y)
            for (int z = 0; z < 16; ++z)
                for (int x = 0; x < 16; ++x)
                {
                    const size_t gi = Idx(k.x + x, k.y + y, k.z + z);
                    const int li = (y * 16 + z) * 16 + x;
                    g_occ[gi] = lc.occ[li];
                    g_color[gi] = lc.col[li];
                }
        if (ms.n) g_mesh[k] = std::move(ms); else g_mesh.erase(k);
        g_dirty.insert(k);
    }
}

namespace wv
{
    void SetCameraApprox(const float pos[3])
    {
        std::lock_guard<std::mutex> g(g_camMx);
        memcpy(g_camApprox, pos, 12);
        g_camValid = true;
    }

    bool GetCameraWorld(float out[3])
    {
        std::lock_guard<std::mutex> g(g_camMx);
        if (!g_camPreciseValid) return false;
        memcpy(out, g_camPrecise, 12);
        return true;
    }

    bool IsOpaque(int wx, int wy, int wz)
    {
        const uint8_t* p = g_occRead.load(std::memory_order_acquire);
        return p && p[Idx(wx, wy, wz)] != 0;
    }

    bool DrainDirty(std::vector<ChunkData>& out, size_t maxChunks)
    {
        out.clear();
        std::lock_guard<std::mutex> g(g_gridMx);
        for (auto it = g_dirty.begin(); it != g_dirty.end() && out.size() < maxChunks; )
        {
            const ChunkKey& k = *it;
            ChunkData cd;
            cd.x = k.x; cd.y = k.y; cd.z = k.z;
            cd.occ.resize(4096);
            cd.col.resize(4096);
            for (int y = 0; y < 16; ++y)
                for (int z = 0; z < 16; ++z)
                    for (int x = 0; x < 16; ++x)
                    {
                        const size_t gi = Idx(k.x + x, k.y + y, k.z + z);
                        const int li = (y * 16 + z) * 16 + x;
                        cd.occ[li] = g_occ[gi];
                        cd.col[li] = g_color[gi];
                    }
            cd.cell.assign(4096, 0);
            auto mi = g_mesh.find(k);
            if (mi != g_mesh.end())
            {
                cd.cell = mi->second.cell;
                cd.tri = mi->second.tri;
                cd.triCount = mi->second.n;
            }
            out.push_back(std::move(cd));
            it = g_dirty.erase(it);
        }
        return !out.empty();
    }

    bool Ingest(const std::vector<TerrainDraw>& draws)
    {
        static uint32_t s_calls = 0;
        const bool logNow = (++s_calls % 120 == 1);

        float cam[3] = {};
        bool camOk;
        {
            std::lock_guard<std::mutex> g(g_camMx);
            camOk = g_camValid;
            if (camOk) memcpy(cam, g_camApprox, 12);
        }
        if (!camOk)
        {
            if (logNow) Logf("[wv] ingest calls=%u camOk=0 draws=%zu", s_calls, draws.size());
            return false;
        }

        struct Cand { const TerrainDraw* d; ChunkKey k; float c[3]; };
        std::vector<Cand> cands;
        std::unordered_set<uint64_t> seen;
        uint32_t noOrg = 0, badFmt = 0, otherStride = 0;
        for (const TerrainDraw& d : draws)
        {
            if (!d.hasOrigin) { ++noOrg; continue; }
            if (d.baseVertex < 0 || d.ibFormat != 57) { ++badFmt; continue; }
            if (d.stride != 20) { ++otherStride; continue; }

            ChunkKey k{ Round16(d.origin[0] + cam[0]), Round16(d.origin[1] + cam[1]), Round16(d.origin[2] + cam[2]) };
            const uint64_t id = DrawId(d) ^ ((uint64_t)(uint32_t)k.x * 0x9E3779B1ull)
                ^ ((uint64_t)(uint32_t)k.y * 0x85EBCA6Bull) ^ ((uint64_t)(uint32_t)k.z * 0xC2B2AE35ull);
            if (!seen.insert(id).second) continue;

            cands.push_back({ &d, k, { (float)k.x - d.origin[0], (float)k.y - d.origin[1], (float)k.z - d.origin[2] } });
        }

        bool trusted = false;
        float pc[3] = {};
        int cx = 0, cy = 0, cz = 0;
        size_t inliers = 0;
        std::unordered_map<ChunkKey, std::vector<const TerrainDraw*>, KeyHash> byChunk;

        if (!cands.empty())
        {
            for (int a = 0; a < 3; ++a)
            {
                std::vector<float> t;
                t.reserve(cands.size());
                for (const Cand& c : cands) t.push_back(c.c[a]);
                std::nth_element(t.begin(), t.begin() + t.size() / 2, t.end());
                pc[a] = t[t.size() / 2];
            }
            cx = (int)std::lround(pc[0]); cy = (int)std::lround(pc[1]); cz = (int)std::lround(pc[2]);
            for (const Cand& c : cands)
            {
                const bool in = std::fabs(c.c[0] - pc[0]) < 0.05f && std::fabs(c.c[1] - pc[1]) < 0.05f
                    && std::fabs(c.c[2] - pc[2]) < 0.05f;
                if (!in) continue;
                ++inliers;
                if (std::abs(c.k.x - cx) <= wv::kReachXZ && std::abs(c.k.z - cz) <= wv::kReachXZ
                    && std::abs(c.k.y - cy) <= wv::kReachY)
                    byChunk[c.k].push_back(c.d);
            }
            trusted = cands.size() >= 8 && inliers * 10 >= cands.size() * 7;
            if (trusted)
            {
                std::lock_guard<std::mutex> g(g_camMx);
                memcpy(g_camPrecise, pc, 12);
                g_camPreciseValid = true;
            }
        }

        if (logNow)
            Logf("[wv] ingest calls=%u draws=%zu cand=%zu inliers=%zu noOrigin=%u badFmt=%u otherStride=%u trusted=%d "
                "cam approx=%.2f %.2f %.2f precise=%.3f %.3f %.3f",
                s_calls, draws.size(), cands.size(), inliers, noOrg, badFmt, otherStride, (int)trusted,
                cam[0], cam[1], cam[2], pc[0], pc[1], pc[2]);
        if (!trusted) return false;

        {
            using Clock = std::chrono::steady_clock;
            static float s_last[3] = {};
            static Clock::time_point s_time;
            static bool s_has = false;
            const auto now = Clock::now();
            if (s_has && (now - s_time > std::chrono::seconds(3) ||
                std::fabs(pc[0] - s_last[0]) > 32.0f ||
                std::fabs(pc[1] - s_last[1]) > 32.0f ||
                std::fabs(pc[2] - s_last[2]) > 32.0f))
            {
                const LocalChunk empty;
                for (const auto& e : g_chunks) StoreChunk(e.first, empty);
                g_chunks.clear();
            }
            memcpy(s_last, pc, sizeof(s_last));
            s_time = now;
            s_has = true;
        }

        {
            const LocalChunk empty;
            for (auto it = g_chunks.begin(); it != g_chunks.end(); )
            {
                const ChunkKey& k = it->first;
                if (std::abs(k.x - cx) > wv::kReachXZ || std::abs(k.z - cz) > wv::kReachXZ || std::abs(k.y - cy) > wv::kReachY)
                {
                    StoreChunk(k, empty);
                    it = g_chunks.erase(it);
                }
                else ++it;
            }
        }

        for (auto& e : byChunk)
            std::sort(e.second.begin(), e.second.end(),
                [](const TerrainDraw* a, const TerrainDraw* b) { return DrawId(*a) < DrawId(*b); });

        std::vector<uint8_t> vb, ib;
        for (auto& e : byChunk)
        {
            const ChunkKey& k = e.first;
            Chunk& ch = g_chunks[k];

            std::vector<DrawSig> now;
            bool dirty = (ch.sigs.size() != e.second.size());
            for (size_t i = 0; i < e.second.size(); ++i)
            {
                const TerrainDraw& d = *e.second[i];
                uint32_t nv = 0;
                const uint32_t known = (i < ch.sigs.size() && ch.sigs[i].id == DrawId(d)) ? ch.sigs[i].ver : 0;
                const int r = terrain::ReadWindow(d.vbBase, d.vbOffset, d.vbSize, known, vb, nv);
                if (r == 0) { dirty = false; now.clear(); break; }
                if (r == 2 || known == 0) dirty = true;
                now.push_back({ DrawId(d), nv });
            }
            if (now.empty() || !dirty) continue;

            LocalChunk lc;
            for (const TerrainDraw* dp : e.second)
            {
                const TerrainDraw& d = *dp;
                uint32_t v1 = 0, v2 = 0;
                if (terrain::ReadWindow(d.vbBase, d.vbOffset, d.vbSize, 0, vb, v1) != 2) continue;
                if (terrain::ReadWindow(d.ibBase, d.ibOffset + d.startIndex * 2, d.indexCount * 2, 0, ib, v2) != 2) continue;
                Voxelize(d, vb, ib, lc);
            }
            Finalize(lc);
            StoreChunk(k, lc);
            ch.sigs = std::move(now);
        }

        if (logNow)
        {
            size_t filled = 0, dirtyN = 0;
            {
                std::lock_guard<std::mutex> g(g_gridMx);
                for (uint8_t o : g_occ) filled += o != 0;
                dirtyN = g_dirty.size();
            }
            Logf("[wv] chunks=%zu filledVoxels=%zu pendingUpload=%zu", g_chunks.size(), filled, dirtyN);
        }
        return true;
    }
}