#include "OcclusionCuller.h"
#include "WorldVoxels.h"
#include "TerrainMesh.h"
#include "Log.h"

#include <windows.h>
#include <atomic>
#include <cmath>
#include <vector>

namespace
{
    constexpr DWORD kPollMs = 10;
    constexpr float kMaxCamGap = 8.0f;
    constexpr ULONGLONG kEyeTimeoutMs = 500;
    constexpr float kMaxRange = 100.0f;
    constexpr float kHalfX = 108.0f;
    constexpr float kHalfY = 44.0f;
    constexpr float kNearIgnore = 1.0f;
    constexpr float kFarIgnore = 0.5f;
    constexpr ULONGLONG kEvalMs = 50;
    constexpr ULONGLONG kHideAfterMs = 200;
    constexpr float kNearAlways2 = 16.0f;

    std::atomic<float> g_approx[3];
    std::atomic<bool>  g_approxValid{ false };
    std::atomic<float> g_off[3];
    std::atomic<bool>  g_offValid{ false };

    bool LoadApprox(float out[3])
    {
        if (!g_approxValid.load(std::memory_order_acquire)) return false;
        for (int i = 0; i < 3; ++i) out[i] = g_approx[i].load(std::memory_order_relaxed);
        return true;
    }

    float Dist3(const float* a, const float* b)
    {
        const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
        return std::sqrt(x * x + y * y + z * z);
    }

    std::atomic<uint32_t> g_rays{ 0 }, g_hidden{ 0 }, g_tested{ 0 };

    DWORD WINAPI IngestThread(LPVOID)
    {
        uint32_t seq = 0;
        std::vector<TerrainDraw> draws;
        ULONGLONG nextLog = GetTickCount64() + 5000;
        ULONGLONG lastGood = 0;

        for (;;)
        {
            Sleep(kPollMs);

            CameraSnapshot cs;
            if (terrain::FetchDraws(seq, draws) && terrain::GetPublishedCamera(cs))
            {
                wv::SetCameraApprox(cs.playerPos);
                bool trusted = false;
                try { trusted = wv::Ingest(draws); }
                catch (...) { Logf("[occ] Ingest threw"); }

                float cam[3];
                if (trusted && wv::GetCameraWorld(cam) && Dist3(cam, cs.playerPos) < kMaxCamGap)
                {
                    for (int i = 0; i < 3; ++i)
                        g_off[i].store(cam[i] - cs.playerPos[i], std::memory_order_relaxed);
                    g_offValid.store(true, std::memory_order_release);
                    lastGood = GetTickCount64();
                }
            }

            const ULONGLONG now = GetTickCount64();
            if (now - lastGood > kEyeTimeoutMs) g_offValid.store(false, std::memory_order_release);

            if (now >= nextLog)
            {
                nextLog = now + 5000;
                uint32_t r, h, t;
                occ::Stats(r, h, t);
                float eye[3] = {};
                const bool ok = occ::GetEye(eye);
                Logf("[occ] eye=%d (%.1f %.1f %.1f) tested=%u hidden=%u rays=%u (5s)",
                    (int)ok, eye[0], eye[1], eye[2], t, h, r);
            }
        }
    }

    bool RayBlocked(const float* o, const float* p)
    {
        g_rays.fetch_add(1, std::memory_order_relaxed);

        float dx = p[0] - o[0], dy = p[1] - o[1], dz = p[2] - o[2];
        const float len = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (len < kNearIgnore + kFarIgnore + 0.01f) return false;
        const float inv = 1.0f / len;
        dx *= inv; dy *= inv; dz *= inv;

        const float tEnd = std::fmin(len - kFarIgnore, kMaxRange);
        if (tEnd <= kNearIgnore) return false;

        int cx = (int)std::floor(o[0]), cy = (int)std::floor(o[1]), cz = (int)std::floor(o[2]);
        const int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
        const float kBig = 1.0e30f;
        const float tdx = dx != 0.0f ? std::fabs(1.0f / dx) : kBig;
        const float tdy = dy != 0.0f ? std::fabs(1.0f / dy) : kBig;
        const float tdz = dz != 0.0f ? std::fabs(1.0f / dz) : kBig;
        float tmx = dx > 0 ? ((float)(cx + 1) - o[0]) / dx : (dx < 0 ? (o[0] - (float)cx) / -dx : kBig);
        float tmy = dy > 0 ? ((float)(cy + 1) - o[1]) / dy : (dy < 0 ? (o[1] - (float)cy) / -dy : kBig);
        float tmz = dz > 0 ? ((float)(cz + 1) - o[2]) / dz : (dz < 0 ? (o[2] - (float)cz) / -dz : kBig);

        float t = 0.0f;
        for (int i = 0; i < 512; ++i)
        {
            if (t >= tEnd) return false;

            if (std::fabs((float)cx + 0.5f - o[0]) > kHalfX ||
                std::fabs((float)cz + 0.5f - o[2]) > kHalfX ||
                std::fabs((float)cy + 0.5f - o[1]) > kHalfY) return false;

            if (t >= kNearIgnore && wv::IsOpaque(cx, cy, cz)) return true;

            if (tmx < tmy && tmx < tmz) { t = tmx; tmx += tdx; cx += sx; }
            else if (tmy < tmz) { t = tmy; tmy += tdy; cy += sy; }
            else { t = tmz; tmz += tdz; cz += sz; }
        }
        return false;
    }

    struct VisCache { uintptr_t key; ULONGLONG nextEval, lastVisible; bool hidden; };
    constexpr int kCacheSize = 4096;
    constexpr int kProbe = 4;
    VisCache g_vis[kCacheSize];
    SRWLOCK g_visLock = SRWLOCK_INIT;

    VisCache& SlotLocked(uintptr_t key, ULONGLONG now)
    {
        const size_t h = (size_t)(((uint64_t)key * 0x9E3779B97F4A7C15ull) >> 52);
        VisCache* victim = nullptr;
        for (int i = 0; i < kProbe; ++i)
        {
            VisCache& v = g_vis[(h + i) & (kCacheSize - 1)];
            if (v.key == key) return v;
            if (!victim || v.nextEval < victim->nextEval) victim = &v;
        }
        *victim = { key, 0, now, false };
        return *victim;
    }

    bool EvalVisible(const float* eye, const float* b)
    {
        const float m = 0.2f;
        const float x0 = b[0] - m, x1 = b[3] + m, z0 = b[2] - m, z1 = b[5] + m;
        const float y0 = b[1] + 0.1f, y1 = b[4] + m;
        const float cx = (b[0] + b[3]) * 0.5f, cy = (b[1] + b[4]) * 0.5f, cz = (b[2] + b[5]) * 0.5f;

        const float pts[10][3] = {
            { cx, cy, cz }, { cx, y1, cz },
            { x0, y1, z0 }, { x1, y1, z0 }, { x0, y1, z1 }, { x1, y1, z1 },
            { x0, y0, z0 }, { x1, y0, z0 }, { x0, y0, z1 }, { x1, y0, z1 } };

        for (const auto& p : pts)
            if (!RayBlocked(eye, p)) return true;

        const float d = 0.4f;
        const float offs[4][2] = { { d, 0 }, { -d, 0 }, { 0, d }, { 0, -d } };
        for (const auto& o : offs)
        {
            const float e2[3] = { eye[0] + o[0], eye[1], eye[2] + o[1] };
            if (!RayBlocked(e2, pts[0]) || !RayBlocked(e2, pts[1])) return true;
        }
        return false;
    }
}

void occ::Start()
{
    static std::atomic<bool> s_started{ false };
    if (s_started.exchange(true)) return;
    HANDLE h = CreateThread(nullptr, 0, IngestThread, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    Logf("[occ] started");
}

void occ::SetViewApprox(const float p[3])
{
    for (int i = 0; i < 3; ++i) g_approx[i].store(p[i], std::memory_order_relaxed);
    g_approxValid.store(true, std::memory_order_release);
}

bool occ::GetEye(float out[3])
{
    float a[3];
    if (!g_offValid.load(std::memory_order_acquire) || !LoadApprox(a)) return false;
    for (int i = 0; i < 3; ++i) out[i] = a[i] + g_off[i].load(std::memory_order_relaxed);
    return true;
}

bool occ::IsOpaqueAt(int wx, int wy, int wz) { return wv::IsOpaque(wx, wy, wz); }

bool occ::IsHidden(uintptr_t key, const float box[6])
{
    float eye[3];
    if (!GetEye(eye)) return false;

    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockExclusive(&g_visLock);
    {
        VisCache& v = SlotLocked(key, now);
        if (now < v.nextEval)
        {
            const bool r = v.hidden;
            ReleaseSRWLockExclusive(&g_visLock);
            return r;
        }
        if (now > v.nextEval + 500) { v.lastVisible = now; v.hidden = false; }
        v.nextEval = now + kEvalMs;
    }
    ReleaseSRWLockExclusive(&g_visLock);

    const float dx = (box[0] + box[3]) * 0.5f - eye[0];
    const float dy = (box[1] + box[4]) * 0.5f - eye[1];
    const float dz = (box[2] + box[5]) * 0.5f - eye[2];
    const bool isNear = dx * dx + dy * dy + dz * dz < kNearAlways2;
    if (!isNear) g_tested.fetch_add(1, std::memory_order_relaxed);
    const bool vis = isNear || EvalVisible(eye, box);

    AcquireSRWLockExclusive(&g_visLock);
    VisCache& v = SlotLocked(key, now);
    if (vis) v.lastVisible = now;
    const bool hidden = !vis && now - v.lastVisible > kHideAfterMs;
    v.hidden = hidden;
    ReleaseSRWLockExclusive(&g_visLock);

    if (hidden) g_hidden.fetch_add(1, std::memory_order_relaxed);
    return hidden;
}

void occ::Stats(uint32_t& rays, uint32_t& hidden, uint32_t& tested)
{
    rays = g_rays.exchange(0);
    hidden = g_hidden.exchange(0);
    tested = g_tested.exchange(0);
}