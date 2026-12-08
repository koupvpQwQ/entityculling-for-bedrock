#include "probe.h"
#include "pattern.h"
#include "OcclusionCuller.h"
#include "TerrainCapture.h"
#include "TerrainMesh.h"
#include "PresentHook.h"
#include "blockprobe.h"
#include "vtprobe.h"
#include "CullSettings.h"
#include <windows.h>
#include <intrin.h>
#include <MinHook.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <array>
#include <utility>
#include <cstring>

namespace {

    const char* kTargetFile = "C:\\keiryouka\\probe_target.txt";
    const uintptr_t kExpectedRva = 0x0594F420;

    const char* kPattern =
        "41 57 41 56 41 55 41 54 56 57 55 53 48 81 EC F8 00 00 00 44 0F 29 AC 24 E0 00 00 00 "
        "44 0F 29 A4 24 D0 00 00 00 44 0F 29 9C 24 C0 00 00 00 44 0F 29 94 24 B0 00 00 00 "
        "44 0F 29 8C 24 A0 00 00 00 44 0F 29 84 24 90 00 00 00 0F 29 BC 24 80 00 00 00 "
        "0F 29 74 24 70 44 89 CB 4D 89 C7 48 89 D6 48";

    const char* kSigBE00 =
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC E8 00 00 00 48 8D AC 24 80 00 00 00 "
        "0F 29 7D 50 0F 29 75 40 48 C7 45 38 FE FF FF FF 4C 89 C6 48 89 D7 48 89 CB 4C 89 C1 "
        "E8 ? ? ? ? 41 89 C6 48 8D 0D ? ? ? ? E8 ? ? ? ? 85 C0";

    const char* kSigDF2E0 =
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC F8 00 00 00 48 8D AC 24 80 00 00 00 "
        "44 0F 29 4D 60 44 0F 29 45 50 0F 29 7D 40 0F 29 75 30 48 C7 45 28 FE FF FF FF "
        "48 8B 41 08 48 89 45 E0 4C 8B 71 10 48 8B 41 20 48 89 45 B0 48 8B 71 18 48 8B 06 "
        "48 8B 80 30 05 00 00 48 89 F1 FF 15 ? ? ? ?";

    const char* kSigEBA910 =
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 28 05 00 00 48 8D AC 24 80 00 00 00 "
        "44 0F 29 BD 90 04 00 00 44 0F 29 B5 80 04 00 00 44 0F 29 AD 70 04 00 00 "
        "44 0F 29 A5 60 04 00 00 44 0F 29 9D 50 04 00 00 44 0F 29 95 40 04 00 00 "
        "44 0F 29 8D 30 04 00 00 44 0F 29 85 20 04 00 00 0F 29 BD 10 04 00 00 "
        "0F 29 B5 00 04 00 00 48 C7 85 F8 03 00 00 FE FF FF FF 48 89 D0 49 89 CF 48 8B 49 18";

    const char* kSigBlockEntity =
        "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC B8 00 00 00 48 8D AC 24 80 00 00 00 "
        "48 C7 45 30 FE FF FF FF 4C 89 CE 4C 89 C7 48 89 D3 49 89 CE "
        "4C 8B AA A8 00 00 00 49 8D 55 20 49 8B 01 48 8B 40 30 4C 89 C9 FF 15 ? ? ? ? 90 84 C0";

    using EntRender_t = int(__fastcall*)(void* ctx, void* aux, void* ent, char flag);
    EntRender_t g_orig = nullptr;
    uintptr_t   g_base = 0;

    using BE00_t = int(__fastcall*)(void*, void*, void*, void*, void*, void*, char);
    BE00_t g_origBE00 = nullptr;

    volatile LONG g_enabled = 0;
    volatile LONG g_calls = 0;
    volatile LONG g_camScanDue = 0;

    DWORD g_tids[16];
    volatile LONG g_tidCount = 0;
    SRWLOCK g_lock = SRWLOCK_INIT;

    void* g_seen[64];
    int   g_seenCount = 0;

    float g_target[3];
    float g_cam[3];
    bool  g_haveTarget = false;
    bool  g_haveCam = false;

    constexpr int kSlots = 24;
    volatile LONG g_cnt[kSlots];
    DWORD g_lastTid[kSlots];
    volatile LONG g_multiTid[kSlots];
    const char* g_slotName[kSlots];
    char g_nameBuf[kSlots][32];
    volatile LONG g_rangeCount = -2;
    volatile LONG g_rangeLogDue = 0;
    volatile LONG g_argLog[kSlots];
    volatile LONG g_skip[kSlots];
    volatile LONG g_skipEnt = 0;
    volatile LONG g_skipped = 0;
    uintptr_t g_callers[kSlots][8];

    constexpr int kMaxSnap = 16;
    constexpr int kEntSz = 0x800;
    constexpr int kArgSz = 0x800;
    struct Snap { void* ent; unsigned char e[kEntSz]; unsigned char a[3][kArgSz]; };
    Snap g_snap[kMaxSnap];
    volatile LONG g_snapN = 0;
    volatile LONG g_snapDone = 0;
    volatile LONG g_capture = 0;
    int g_capPhase = 0;
    volatile LONG g_bePassed = 0;
    volatile LONG g_capSlot = 2;
    volatile LONG g_capArgIdx = 2;

    volatile LONG g_aabbOff = -1;
    volatile LONG g_posOff = -1;
    volatile LONG g_camArg = -1;
    volatile LONG g_camOff = -1;
    volatile LONG g_camD = 0;
    struct Cand { int arg, off, d; double v[3]; };
    Cand g_candA[64];
    int  g_candAN = 0;

    volatile LONG& g_distOn = cull::g_mob.dist;
    volatile LONG& g_occlusionOn = cull::g_mob.occ;
    volatile LONG& g_radius = cull::g_mob.radius;
    constexpr float kFpsAll = 70.0f;
    constexpr float kFpsNone = 400.0f;

    void Log(const char* fmt, ...)
    {
        char buf[1500];
        int n = _snprintf_s(buf, sizeof(buf), _TRUNCATE, "[PRB7K] ");
        va_list ap;
        va_start(ap, fmt);
        _vsnprintf_s(buf + n, sizeof(buf) - n, _TRUNCATE, fmt, ap);
        va_end(ap);
        OutputDebugStringA(buf);
    }

    void LoadTarget()
    {
        g_haveTarget = g_haveCam = false;
        FILE* f = nullptr;
        if (fopen_s(&f, kTargetFile, "r") != 0 || !f) {
            Log("target file not found: %s", kTargetFile);
            return;
        }
        if (fscanf_s(f, "%f %f %f", &g_target[0], &g_target[1], &g_target[2]) == 3) g_haveTarget = true;
        if (fscanf_s(f, "%f %f %f", &g_cam[0], &g_cam[1], &g_cam[2]) == 3) g_haveCam = true;
        fclose(f);
        Log("target=%d (%.2f %.2f %.2f) cam=%d (%.2f %.2f %.2f)",
            g_haveTarget, g_target[0], g_target[1], g_target[2],
            g_haveCam, g_cam[0], g_cam[1], g_cam[2]);
    }

    void NoteTid(DWORD t)
    {
        for (LONG i = 0; i < g_tidCount; ++i) if (g_tids[i] == t) return;
        AcquireSRWLockExclusive(&g_lock);
        bool found = false;
        for (LONG i = 0; i < g_tidCount; ++i) if (g_tids[i] == t) found = true;
        if (!found && g_tidCount < 16) { g_tids[g_tidCount] = t; g_tidCount++; }
        ReleaseSRWLockExclusive(&g_lock);
    }

    uintptr_t ReadPtr(const void* p)
    {
        __try { return *(const uintptr_t*)p; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    }

    void ScanFloats(const char* tag, const void* obj, int size, const float* t, bool wantAabb)
    {
        __try {
            for (int off = 0; off + 24 <= size; off += 4) {
                const float* f = (const float*)((const char*)obj + off);
                if (t && fabsf(f[0] - t[0]) < 0.6f && fabsf(f[1] - t[1]) < 2.5f && fabsf(f[2] - t[2]) < 0.6f)
                    Log("%s pos? off=0x%X (%.3f %.3f %.3f)", tag, off, f[0], f[1], f[2]);
                if (wantAabb) {
                    float dx = f[3] - f[0], dy = f[4] - f[1], dz = f[5] - f[2];
                    if (dx > 0.3f && dx < 0.8f && dy > 1.7f && dy < 2.2f && dz > 0.3f && dz < 0.8f)
                        Log("%s aabb? off=0x%X min(%.2f %.2f %.2f) max(%.2f %.2f %.2f)",
                            tag, off, f[0], f[1], f[2], f[3], f[4], f[5]);
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            Log("%s read fault", tag);
        }
    }

    bool MarkSeen(void* p)
    {
        bool isNew = true;
        AcquireSRWLockExclusive(&g_lock);
        for (int i = 0; i < g_seenCount; ++i) if (g_seen[i] == p) isNew = false;
        if (isNew && g_seenCount < 64) g_seen[g_seenCount++] = p;
        else if (isNew) isNew = false;
        ReleaseSRWLockExclusive(&g_lock);
        return isNew;
    }

    void NoteCaller(int slot, uintptr_t ret, DWORD tid)
    {
        for (int i = 0; i < 8; ++i) if (g_callers[slot][i] == ret) return;
        AcquireSRWLockExclusive(&g_lock);
        for (int i = 0; i < 8; ++i) {
            if (g_callers[slot][i] == ret) break;
            if (g_callers[slot][i] == 0) {
                g_callers[slot][i] = ret;
                Log("%s caller rva=0x%llX tid=%lu", g_slotName[slot],
                    (unsigned long long)(ret - g_base), tid);
                break;
            }
        }
        ReleaseSRWLockExclusive(&g_lock);
    }

    void LogArgs(int slot, void* a, void* b, void* c, void* d)
    {
        void* p[4] = { a, b, c, d };
        for (int i = 0; i < 4; ++i) {
            uintptr_t vt = ReadPtr(p[i]);
            Log("%s arg%d=%p [0]=0x%llX (rva-if-ptr 0x%llX)", g_slotName[slot], i, p[i],
                (unsigned long long)vt, (unsigned long long)(vt - g_base));
            if (slot == 2 && (uintptr_t)p[i] > 0x10000) {
                char tag[32];
                _snprintf_s(tag, sizeof(tag), _TRUNCATE, "BE00.arg%d", i);
                ScanFloats(tag, p[i], 0x800, g_haveTarget ? g_target : nullptr, true);
                if (g_haveCam) ScanFloats("BE00.cam", p[i], 0x400, g_cam, false);
            }
        }
    }

    void SampleRange(void* ctx)
    {
        uintptr_t b = ReadPtr((const char*)ctx + 472);
        uintptr_t e = ReadPtr((const char*)ctx + 480);
        if (!b || e < b || (e - b) > 0x100000) { g_rangeCount = -1; return; }
        LONG n = (LONG)((e - b) / 8);
        g_rangeCount = n;
        if (n > 0 && InterlockedExchange(&g_rangeLogDue, 0)) {
            for (LONG i = 0; i < n && i < 4; ++i) {
                uintptr_t obj = ReadPtr((const char*)b + i * 8);
                uintptr_t vt = obj ? ReadPtr((const void*)obj) : 0;
                Log("rng[%ld]=%p vtableRva=0x%llX", i, (void*)obj, (unsigned long long)(vt - g_base));
                if (obj > 0x10000)
                    ScanFloats("rng", (const void*)obj, 0x800, g_haveTarget ? g_target : nullptr, true);
            }
        }
    }

    void SafeCopyChunks(void* dst, const void* src, int n)
    {
        for (int o = 0; o < n; o += 0x100) {
            __try { memcpy((char*)dst + o, (const char*)src + o, 0x100); }
            __except (EXCEPTION_EXECUTE_HANDLER) { memset((char*)dst + o, 0, 0x100); }
        }
    }

    void CaptureSnap(void* a1, void* a2, void* a3, void* a4)
    {
        if (!g_capture || !a3) return;
        int slot = -1;
        AcquireSRWLockExclusive(&g_lock);
        if (g_snapN < kMaxSnap) {
            bool dup = false;
            for (int i = 0; i < g_snapN; ++i) if (g_snap[i].ent == a3) dup = true;
            if (!dup) { slot = g_snapN; g_snap[slot].ent = a3; g_snapN = slot + 1; }
        }
        ReleaseSRWLockExclusive(&g_lock);
        if (slot < 0) return;
        SafeCopyChunks(g_snap[slot].e, a3, kEntSz);
        void* args[3] = { a1, a2, a4 };
        for (int k = 0; k < 3; ++k) SafeCopyChunks(g_snap[slot].a[k], args[k], kArgSz);
        InterlockedIncrement(&g_snapDone);
    }

    inline float Fl(const unsigned char* b, int off) { float f; memcpy(&f, b + off, 4); return f; }
    inline bool Ok(float v) { return std::isfinite(v) && fabsf(v) < 3.0e7f; }

    bool RdTri(const unsigned char* b, int off, int d, double* o)
    {
        for (int k = 0; k < 3; ++k) {
            if (d) { double x; memcpy(&x, b + off + 8 * k, 8); o[k] = x; }
            else { float x;  memcpy(&x, b + off + 4 * k, 4); o[k] = x; }
            if (!std::isfinite(o[k]) || fabs(o[k]) > 3.0e7) return false;
        }
        return true;
    }

    void AnalyzeEnt(int n)
    {
        int aabb = -1, cnt = 0;
        for (int off = 0; off + 24 <= kEntSz; off += 4) {
            bool all = true; float lo = 1e30f, hi = -1e30f;
            for (int i = 0; i < n && all; ++i) {
                float v[6];
                for (int k = 0; k < 6; ++k) { v[k] = Fl(g_snap[i].e, off + 4 * k); if (!Ok(v[k])) all = false; }
                if (!all) break;
                float dx = v[3] - v[0], dy = v[4] - v[1], dz = v[5] - v[2];
                if (!(dx > 0.1f && dx < 4.f && dy > 0.1f && dy < 4.f && dz > 0.1f && dz < 4.f)) all = false;
                lo = fminf(lo, v[0]); hi = fmaxf(hi, v[0]);
            }
            if (all && hi - lo > 1.0f) {
                if (cnt < 6) Log("aabb cand off=0x%X", off);
                if (aabb < 0) aabb = off;
                ++cnt;
            }
        }
        Log("aabb candidates=%d first=0x%X", cnt, aabb);
        if (aabb < 0) return;
        g_aabbOff = aabb;

        int pos = -1; cnt = 0;
        for (int off = 0; off + 12 <= kEntSz; off += 4) {
            bool all = true;
            for (int i = 0; i < n && all; ++i) {
                const unsigned char* e = g_snap[i].e;
                float px = Fl(e, off), py = Fl(e, off + 4), pz = Fl(e, off + 8);
                float a0 = Fl(e, aabb), a1 = Fl(e, aabb + 4), a2 = Fl(e, aabb + 8);
                float a3 = Fl(e, aabb + 12), a5 = Fl(e, aabb + 20);
                if (!(Ok(px) && Ok(py) && Ok(pz))) { all = false; break; }
                if (fabsf(px - (a0 + a3) * 0.5f) > 0.05f) all = false;
                if (fabsf(pz - (a2 + a5) * 0.5f) > 0.05f) all = false;
                if (fabsf(py - a1) > 2.5f) all = false;
            }
            if (all) { if (cnt < 6) Log("pos cand off=0x%X", off); if (pos < 0) pos = off; ++cnt; }
        }
        Log("pos candidates=%d first=0x%X", cnt, pos);
        if (pos >= 0) g_posOff = pos;

        int rc = 0;
        for (int off = 0; off + 8 <= kEntSz; off += 8) {
            uintptr_t v0; memcpy(&v0, g_snap[0].e + off, 8);
            if (v0 < 0x10000) continue;
            bool same = true;
            for (int i = 1; i < n && same; ++i) if (memcmp(g_snap[i].e + off, g_snap[0].e + off, 8)) same = false;
            if (!same) continue;
            uintptr_t vt = ReadPtr((const void*)v0);
            if (vt - g_base > 0x20000000) continue;
            if (rc++ < 12) Log("region cand ent+0x%X ptr=%p vtRva=0x%llX", off, (void*)v0, (unsigned long long)(vt - g_base));
        }
    }

    void AnalyzeCam(int n, int phase)
    {
        if (g_posOff < 0) return;
        Cand tmp[64]; int tn = 0;
        for (int arg = 0; arg < 3; ++arg)
            for (int d = 0; d < 2; ++d)
                for (int off = 0; off + (d ? 24 : 12) <= kArgSz; off += 4) {
                    double v0[3];
                    const unsigned char* b0 = g_snap[0].a[arg];
                    if (!RdTri(b0, off, d, v0)) continue;
                    if (fabs(v0[0]) + fabs(v0[1]) + fabs(v0[2]) < 0.01) continue;
                    bool ok = true;
                    for (int i = 1; i < n && ok; ++i)
                        if (memcmp(g_snap[i].a[arg] + off, b0 + off, d ? 24 : 12)) ok = false;
                    for (int i = 0; i < n && ok; ++i) {
                        const unsigned char* e = g_snap[i].e;
                        double dx = Fl(e, g_posOff) - v0[0], dy = Fl(e, g_posOff + 4) - v0[1], dz = Fl(e, g_posOff + 8) - v0[2];
                        if (sqrt(dx * dx + dy * dy + dz * dz) > 300.0) ok = false;
                    }
                    if (ok && tn < 64) { tmp[tn++] = { arg, off, d, { v0[0], v0[1], v0[2] } }; }
                }
        Log("cam candidates(phase %d)=%d", phase, tn);
        for (int i = 0; i < tn && i < 8; ++i)
            Log("  cand arg%d+0x%X %s (%.2f %.2f %.2f)", tmp[i].arg, tmp[i].off, tmp[i].d ? "dbl" : "flt",
                tmp[i].v[0], tmp[i].v[1], tmp[i].v[2]);
        if (phase == 0) {
            memcpy(g_candA, tmp, sizeof(Cand) * tn);
            g_candAN = tn;
            return;
        }
        int hit = 0;
        for (int i = 0; i < tn; ++i)
            for (int j = 0; j < g_candAN; ++j) {
                if (tmp[i].arg != g_candA[j].arg || tmp[i].off != g_candA[j].off || tmp[i].d != g_candA[j].d) continue;
                double dx = tmp[i].v[0] - g_candA[j].v[0], dy = tmp[i].v[1] - g_candA[j].v[1], dz = tmp[i].v[2] - g_candA[j].v[2];
                double mv = sqrt(dx * dx + dy * dy + dz * dz);
                if (mv > 2.0) {
                    Log("cam MOVED arg%d+0x%X moved=%.1f", tmp[i].arg, tmp[i].off, mv);
                    if (hit == 0) {
                        g_camArg = tmp[i].arg; g_camD = tmp[i].d; g_camOff = tmp[i].off;
                    }
                    ++hit;
                }
            }
        Log("cam confirmed=%d", hit);
    }

    void Progress()
    {
        int s = 0;
        if (g_bePassed) ++s;
        if (g_aabbOff >= 0) ++s;
        if (g_posOff >= 0) ++s;
        if (g_candAN > 0) ++s;
        if (g_camOff >= 0) ++s;
        const char* hint =
            !g_bePassed ? "BE00 not called: check hook/pattern" :
            g_aabbOff < 0 ? "aabb not found: ent may be wrapper; send arg dump to Codex" :
            g_posOff < 0 ? "pos not found: pos may be double or in another struct" :
            g_candAN == 0 ? "no cam candidate (stand still, retry INSERT; maybe cam is not in a1/a2/a4)" :
            g_camOff < 0 ? "move 10+ blocks then press DELETE" :
            "READY: NUMPAD1 toggles distance skip";
        Log("PROGRESS %d/5 aabb=0x%lX pos=0x%lX cam=arg%ld+0x%lX(%s) | %s",
            s, g_aabbOff, g_posOff, g_camArg, g_camOff, g_camD ? "dbl" : "flt", hint);
    }

    void FinishCapture()
    {
        InterlockedExchange(&g_capture, 0);
        Sleep(100);
        int n = g_snapDone; if (n > kMaxSnap) n = kMaxSnap;
        Log("capture done phase=%d ents=%d", g_capPhase, n);
        if (n < 3) { Log("need >=3 entities"); Progress(); return; }
        if (g_posOff < 0) AnalyzeEnt(n);
        if (g_capSlot == 2) AnalyzeCam(n, g_capPhase);
        Progress();
    }
    constexpr int kUqSz = 1024;
    void* volatile g_uq[kSlots][4][kUqSz];
    volatile LONG g_uqN[kSlots][4];

    inline void NoteUniq(int slot, int ai, void* p)
    {
        if (!p) return;
        unsigned h = (unsigned)(((uintptr_t)p >> 4) * 2654435761u);
        for (int k = 0; k < 16; ++k) {
            void* volatile* cell = &g_uq[slot][ai][(h + k) & (kUqSz - 1)];
            void* prev = InterlockedCompareExchangePointer((PVOID volatile*)cell, p, nullptr);
            if (prev == nullptr) { InterlockedIncrement(&g_uqN[slot][ai]); return; }
            if (prev == p) return;
        }
    }

    struct Rec { unsigned long long key, flag; uintptr_t actor; };
    volatile LONG g_testHalf = 0;
    volatile LONG g_boxPtrOff = 0x248;
    volatile LONG g_recTotal = 0, g_recKept = 0;
    float g_viewPos[3];
    volatile LONG g_viewOk = 0;

    volatile LONG g_findEba = 0, g_findTer = 0;

    void ScanCam(const char* tag, const void* base)
    {
        if (!g_haveCam || !base) return;
        int hits = 0;
        for (int po = -8; po < 0x400 && hits < 20; po += 8) {
            const char* p = po < 0 ? (const char*)base : (const char*)ReadPtr((const char*)base + po);
            if ((uintptr_t)p < 0x10000) continue;
            for (int off = 0; off < 0x400 && hits < 20; off += 4) {
                float f[3];
                __try { memcpy(f, p + off, 12); }
                __except (EXCEPTION_EXECUTE_HANDLER) { break; }
                if (fabsf(f[0] - g_cam[0]) < 2.f && fabsf(f[1] - g_cam[1]) < 3.f && fabsf(f[2] - g_cam[2]) < 2.f) {
                    Log("CAM %s ptr=%d off=0x%X (%.2f %.2f %.2f)", tag, po, off, f[0], f[1], f[2]);
                    ++hits;
                }
            }
        }
        Log("CAM %s done hits=%d", tag, hits);
    }

    uintptr_t g_terA1 = 0, g_player = 0;
    void* g_region = nullptr;

    bool RttiName(uintptr_t obj, char* out, size_t cap)
    {
        __try {
            uintptr_t vt = *(const uintptr_t*)obj;
            if (vt - g_base > 0x20000000) return false;
            uintptr_t col = *(const uintptr_t*)(vt - 8);
            if (col - g_base > 0x20000000 || *(const unsigned*)col != 1) return false;
            strncpy_s(out, cap, (const char*)(g_base + *(const unsigned*)(col + 12) + 16), _TRUNCATE);
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    int CheckBS(const char* tag, uintptr_t obj, int a, int b)
    {
        char name[128];
        if (!RttiName(obj, name, sizeof(name)) || !strstr(name, "BlockSource")) return 0;
        uintptr_t vt = ReadPtr((const void*)obj);
        if (!strcmp(tag, "player")) g_region = (void*)obj;
        Log("BS %s +0x%X +0x%X obj=%p vtRva=0x%llX %s", tag, a, b, (void*)obj,
            (unsigned long long)(vt - g_base), name);
        static uintptr_t dumped = 0;
        if (dumped != vt) {
            dumped = vt;
            for (int i = 0; i < 64; ++i) {
                uintptr_t fn = ReadPtr((const void*)(vt + i * 8));
                Log("BSVT [%d] +0x%X rva=0x%llX", i, i * 8, (unsigned long long)(fn - g_base));
            }
        }
        return 1;
    }

    void FindBlockSource(const char* tag, uintptr_t root)
    {
        if (!root) return;
        int hits = 0;
        for (int a = 0; a < 0x800 && hits < 12; a += 8) {
            uintptr_t p = ReadPtr((const void*)(root + a));
            if (p < 0x10000) continue;
            hits += CheckBS(tag, p, a, -1);
            for (int b = 0; b < 0x400 && hits < 12; b += 8) {
                uintptr_t q = ReadPtr((const void*)(p + b));
                if (q >= 0x10000) hits += CheckBS(tag, q, a, b);
            }
        }
        Log("BS %s done hits=%d", tag, hits);
    }
    void DumpRtti(const char* tag, uintptr_t root)
    {
        if (!root) { Log("RTTI %s root=null", tag); return; }
        char nm[128];
        if (RttiName(root, nm, sizeof(nm))) Log("RTTI %s root=%p %s", tag, (void*)root, nm);
        else Log("RTTI %s root=%p (no rtti)", tag, (void*)root);
        int named = 0, shown = 0;
        for (int a = 0; a < 0x800; a += 8) {
            uintptr_t p = ReadPtr((const void*)(root + a));
            if (p < 0x10000) continue;
            if (RttiName(p, nm, sizeof(nm))) {
                ++named;
                if (strstr(nm, "Block") || strstr(nm, "Dimension") || strstr(nm, "Level") || strstr(nm, "Region") || strstr(nm, "Chunk")) {
                    Log("RTTI %s +0x%X %s", tag, a, nm); ++shown;
                }
            }
            for (int b = 0; b < 0x400; b += 8) {
                uintptr_t q = ReadPtr((const void*)(p + b));
                if (q < 0x10000 || !RttiName(q, nm, sizeof(nm))) continue;
                ++named;
                if (strstr(nm, "Block") || strstr(nm, "Dimension") || strstr(nm, "Level") || strstr(nm, "Region") || strstr(nm, "Chunk")) {
                    if (shown++ < 80) Log("RTTI %s +0x%X +0x%X %s", tag, a, b, nm);
                }
            }
        }
        Log("RTTI %s done named=%d shown=%d", tag, named, shown);
    }

    void UpdateViewPos(void* a1)
    {
        __try {
            void* src = (void*)ReadPtr((const char*)a1 + 0x18);
            if (!src) return;
            using Get_t = const char* (__fastcall*)(void*);
            Get_t get = (Get_t)ReadPtr((const void*)(ReadPtr(src) + 240));
            const char* obj = get ? get(src) : nullptr;
            if (!obj) return;
            g_terA1 = (uintptr_t)a1;
            g_player = (uintptr_t)obj;

            if (InterlockedExchange(&g_findTer, 0)) { ScanCam("terA1", a1); ScanCam("ter240", obj); }
            const float* pos = *(const float* const*)(obj + 576);
            if (!pos) return;
            memcpy(g_viewPos, pos, sizeof(g_viewPos));
            BlockProbe_SetView(g_viewPos);
            VtProbe_SetView(g_viewPos);
            occ::SetViewApprox(g_viewPos);
            CameraSnapshot cs{};
            memcpy(cs.playerPos, g_viewPos, sizeof(cs.playerPos));
            cs.valid = true;
            terrain::SetLatestCamera(cs);
            g_viewOk = 1;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { g_viewOk = 0; }
    }

    bool ReadBox(uintptr_t actor, int off, float* b)
    {
        __try {
            const float* p = *(const float* const*)(actor + off);
            if (!p) return false;
            memcpy(b, p, 24);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        for (int i = 0; i < 6; ++i) if (!std::isfinite(b[i])) return false;
        float dx = b[3] - b[0], dy = b[4] - b[1], dz = b[5] - b[2];
        return dx > 0.1f && dx < 4.f && dy > 0.1f && dy < 4.f && dz > 0.1f && dz < 4.f;
    }

    void FindBoxOff(const Rec* r, size_t n)
    {
        if (n < 3) return;
        if (n > 16) n = 16;
        for (int off = 0; off < 0x800; off += 8) {
            float lo = 1e30f, hi = -1e30f, b[6];
            size_t i = 0;
            for (; i < n && ReadBox(r[i].actor, off, b); ++i) { lo = fminf(lo, b[0]); hi = fmaxf(hi, b[0]); }
            if (i == n && hi - lo > 1.0f) { g_boxPtrOff = off; Log("box ptr off=0x%X", off); return; }
        }
    }
    bool IsOccludedBox(uintptr_t actor, const float* b);
    bool ShouldCull(uintptr_t actor)
    {
        if (g_testHalf && ((actor * 0x9E3779B97F4A7C15ull) >> 63)) return true;
        if (!(g_distOn || g_occlusionOn) || !g_viewOk || g_boxPtrOff < 0) return false;
        float b[6];
        if (!ReadBox(actor, g_boxPtrOff, b)) return false;
        float x = (b[0] + b[3]) * 0.5f - g_viewPos[0];
        float y = (b[1] + b[4]) * 0.5f - g_viewPos[1];
        float z = (b[2] + b[5]) * 0.5f - g_viewPos[2];
        float R = (float)g_radius;
        float d2 = x * x + y * y + z * z;
        if (g_distOn && d2 > R * R) return true;
        if (!g_occlusionOn || d2 < 0.0f) return false;
        return IsOccludedBox(actor, b);
    }
    volatile LONG g_findRegion = 0;
    void DumpVt(const char* tag, uintptr_t obj, int slots)
    {
        uintptr_t vt = ReadPtr((const void*)obj);
        if (vt - g_base > 0x20000000) { Log("VT %s obj=%p vtable not in module", tag, (void*)obj); return; }
        Log("VT %s obj=%p vtRva=0x%llX", tag, (void*)obj, (unsigned long long)(vt - g_base));
        for (int i = 0; i < slots; ++i) {
            uintptr_t fn = ReadPtr((const void*)(vt + i * 8));
            Log("VT %s [%d] rva=0x%llX", tag, i, (unsigned long long)(fn - g_base));
        }
        for (int o = 8; o < 0x40; o += 8)
            Log("VT %s obj+0x%X = 0x%llX", tag, o, (unsigned long long)ReadPtr((const void*)(obj + o)));
    }
    void DiscoverRegion(const Rec* r, size_t n)
    {
        if (n > 8) n = 8;
        if (n < 2 || !g_player) { Log("REGION need >=2 actors and player"); return; }
        int hits = 0;
        for (int off = 0; off < 0x1000 && hits < 24; off += 8) {
            uintptr_t p = ReadPtr((const void*)(r[0].actor + off));
            if (p < 0x10000) continue;
            uintptr_t vt = ReadPtr((const void*)p);
            if (vt - g_base > 0x20000000) continue;
            bool same = true;
            for (size_t i = 1; i < n && same; ++i)
                if (ReadPtr((const void*)(r[i].actor + off)) != p) same = false;
            if (!same) continue;
            bool inPlayer = ReadPtr((const void*)(g_player + off)) == p;
            char nm[128] = "?";
            RttiName(p, nm, sizeof(nm));
            Log("REGION cand actor+0x%X ptr=%p vtRva=0x%llX player=%d %s",
                off, (void*)p, (unsigned long long)(vt - g_base), inPlayer, nm);
            if (off != 0) {
                char tag[32];
                _snprintf_s(tag, sizeof(tag), _TRUNCATE, "act%X", off);
                DumpVt(tag, p, 64);
            }
            ++hits;
        }
        Log("REGION done hits=%d actors=%zu", hits, n);
    }
    struct CullUndo { Rec** slot = nullptr; Rec* oldEnd = nullptr; Rec* newEnd = nullptr; };

    CullUndo FilterRecords(void* acc)
    {
        CullUndo u;
        __try {
            Rec* begin = *(Rec**)((char*)acc + 0x18);
            Rec* end = *(Rec**)((char*)acc + 0x20);
            size_t bytes = (uintptr_t)end - (uintptr_t)begin;
            if (end < begin || bytes % sizeof(Rec) || bytes / sizeof(Rec) > 4096) { g_recTotal = -1; return u; }
            size_t n = bytes / sizeof(Rec);
            g_recTotal = g_recKept = (LONG)n;
            if (InterlockedExchange(&g_findRegion, 0)) DiscoverRegion(begin, n);
            static ULONGLONG nextFind = 0;
            if (g_viewOk && g_boxPtrOff < 0 && GetTickCount64() >= nextFind) {
                nextFind = GetTickCount64() + 1000;
                FindBoxOff(begin, n);
            }
            if (!g_testHalf && !g_distOn && !g_occlusionOn) return u;

            size_t kept = 0;
            for (size_t i = 0; i < n; ++i) {
                if (ShouldCull(begin[i].actor)) continue;
                if (kept != i) { Rec t = begin[kept]; begin[kept] = begin[i]; begin[i] = t; }
                ++kept;
            }
            u.slot = (Rec**)((char*)acc + 0x20);
            u.oldEnd = end;
            u.newEnd = begin + kept;
            *u.slot = u.newEnd;
            g_recKept = (LONG)kept;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { g_recTotal = -1; }
        return u;
    }

    void RestoreRecords(const CullUndo& u)
    {
        if (!u.slot) return;
        __try { if (*u.slot == u.newEnd) *u.slot = u.oldEnd; }
        __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    volatile LONG g_keyLog = 0;
    void LogKey(void* region, void* key, void* mode, uintptr_t ret)
    {
        if (InterlockedDecrement(&g_keyLog) < 0) return;
        unsigned long long k = (unsigned long long)key;
        int lo = (int)(k & 0xFFFFFFFFull), hi = (int)(k >> 32);
        int cx = (int)floorf(g_viewPos[0]) >> 4, cz = (int)floorf(g_viewPos[2]) >> 4;
        Log("BLK12 region=%p key=0x%llX lo=%d hi=%d mode=%d ret=0x%llX | view=(%.1f %.1f %.1f) chunk=(%d %d)",
            region, k, lo, hi, (int)((uintptr_t)mode & 0xFF),
            (unsigned long long)(ret - g_base),
            g_viewPos[0], g_viewPos[1], g_viewPos[2], cx, cz);
    }
    using Gen_t = __int64(__fastcall*)(void*, void*, void*, void*, void*, void*, void*, void*);
    template<int N> struct Counter {
        static Gen_t orig;
        static __int64 __fastcall Hk(void* a, void* b, void* c, void* d,
            void* e, void* f, void* g, void* h)
        {
            if (g_enabled) {
                InterlockedIncrement(&g_cnt[N]);
                NoteUniq(N, 0, a); NoteUniq(N, 1, b); NoteUniq(N, 2, c); NoteUniq(N, 3, d);
                DWORD t = GetCurrentThreadId();
                if (g_lastTid[N] && g_lastTid[N] != t) g_multiTid[N] = 1;
                g_lastTid[N] = t;
                NoteCaller(N, (uintptr_t)_ReturnAddress(), t);
                if (InterlockedDecrement(&g_argLog[N]) >= 0)
                    LogArgs(N, a, b, c, d);
                if (N == 11) LogKey(a, b, c, (uintptr_t)_ReturnAddress());
            }
            if (g_capture && g_capSlot == N) {
                void* ar[4] = { a, b, c, d };
                CaptureSnap(a, b, ar[g_capArgIdx], d);
            }
            if (N == 4) UpdateViewPos(a);
            if (g_skip[N]) return 0;
            if (N == 10 && InterlockedExchange(&g_findEba, 0)) ScanCam("eba", b);
            if (N == 10) {
                const CullUndo u = FilterRecords(a);
                const __int64 ret = orig(a, b, c, d, e, f, g, h);
                RestoreRecords(u);
                return ret;
            }
            return orig(a, b, c, d, e, f, g, h);
        }
    };
    template<int N> Gen_t Counter<N>::orig = nullptr;

    template<int N> void InstallCounter(const char* name, uintptr_t rva)
    {
        void* addr = (void*)(g_base + rva);
        unsigned char b[8] = {};
        __try { for (int i = 0; i < 8; ++i) b[i] = ((unsigned char*)addr)[i]; }
        __except (EXCEPTION_EXECUTE_HANDLER) { Log("%s unreadable", name); return; }
        Log("%s rva=0x%llX bytes=%02X %02X %02X %02X %02X %02X %02X %02X", name,
            (unsigned long long)rva, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        g_slotName[N] = name;
        if (MH_CreateHook(addr, &Counter<N>::Hk, (void**)&Counter<N>::orig) != MH_OK) { Log("%s CreateHook failed", name); return; }
        if (MH_EnableHook(addr) != MH_OK) { Log("%s EnableHook failed", name); return; }
    }

    constexpr int kRegionOff = 0x1F0;
    float g_lastCam[3] = {};

    bool IsOccludedBox(uintptr_t actor, const float* b)
    {
        return occ::IsHidden(actor, b);
    }

    bool ShouldSkipOcc(void* ent, const double*)
    {
        if (!g_occlusionOn || g_aabbOff < 0) return false;
        float b[6];
        memcpy(b, (const char*)ent + g_aabbOff, sizeof(b));
        for (int i = 0; i < 6; ++i) if (!std::isfinite(b[i])) return false;
        return occ::IsHidden((uintptr_t)ent, b);
    }
    bool ShouldSkipEntity(void* ctx, void* aux, void* ent)
    {
        (void)ctx; (void)aux; (void)ent;
        return g_skipEnt != 0;
    }

    bool ShouldSkipDist(void* a1, void* a2, void* a4, void* ent)
    {
        if (!g_distOn && !g_occlusionOn) return false;
        LONG po = g_posOff, ca = g_camArg, co = g_camOff;
        if (po < 0 || ca < 0 || co < 0) return false;
        void* args[3] = { a1, a2, a4 };
        __try {
            const float* p = (const float*)((char*)ent + po);
            const char* cb = (const char*)args[ca] + co;
            double c[3];
            if (g_camD) { const double* d = (const double*)cb; c[0] = d[0]; c[1] = d[1]; c[2] = d[2]; }
            else { const float* f = (const float*)cb;   c[0] = f[0]; c[1] = f[1]; c[2] = f[2]; }

            g_lastCam[0] = (float)c[0]; g_lastCam[1] = (float)c[1]; g_lastCam[2] = (float)c[2];

            double dx = p[0] - c[0], dy = p[1] - c[1], dz = p[2] - c[2];
            double d2 = dx * dx + dy * dy + dz * dz;
            double R = (double)g_radius;

            if (g_distOn && d2 > R * R) return true;
            if (d2 < 16.0) return false;

            return ShouldSkipOcc(ent, c);
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }

    int __fastcall HkEnt(void* ctx, void* aux, void* ent, char flag)
    {
        if (g_enabled) {
            InterlockedIncrement(&g_calls);
            NoteTid(GetCurrentThreadId());

            if (InterlockedExchange(&g_camScanDue, 0) && g_haveCam)
                ScanFloats("cam(aux)", aux, 0x400, g_cam, false);

            if (MarkSeen(ent)) {
                uintptr_t vt = ReadPtr(ent);
                Log("new ent=%p vtableRva=0x%llX", ent, (unsigned long long)(vt - g_base));
                ScanFloats("ent", ent, 0x800, g_haveTarget ? g_target : nullptr, true);
            }
        }
        if (ShouldSkipEntity(ctx, aux, ent)) {
            InterlockedIncrement(&g_skipped);
            return 0;
        }
        return g_orig(ctx, aux, ent, flag);
    }

    int __fastcall HkBE00(void* a1, void* a2, void* a3, void* a4, void* a5, void* a6, char a7)
    {
        if (g_enabled) {
            InterlockedIncrement(&g_cnt[2]);
            NoteUniq(2, 0, a1); NoteUniq(2, 1, a2); NoteUniq(2, 2, a3); NoteUniq(2, 3, a4);
            DWORD t = GetCurrentThreadId();
            if (g_lastTid[2] && g_lastTid[2] != t) g_multiTid[2] = 1;
            g_lastTid[2] = t;
            NoteCaller(2, (uintptr_t)_ReturnAddress(), t);
            if (InterlockedDecrement(&g_argLog[2]) >= 0) LogArgs(2, a1, a2, a3, a4);
        }
        g_bePassed = 1;
        if (g_capSlot == 2) CaptureSnap(a1, a2, a3, a4);

        if (a3 && kRegionOff >= 0) {
            uintptr_t r = ReadPtr((char*)a3 + kRegionOff);
            if (r) g_region = (void*)r;
        }

        if (g_skip[2]) return 0;
        if (a3 && ShouldCull((uintptr_t)a3)) {
            InterlockedIncrement(&g_skipped);
            return 0;
        }
        return g_origBE00(a1, a2, a3, a4, a5, a6, a7);
    }

    using BeRender_t = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t,
        uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
    BeRender_t g_origBe = nullptr;

    bool ReadBeBox(uintptr_t obj, float* b)
    {
        __try { memcpy(b, (const void*)(obj + 0x18), 24); }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        for (int i = 0; i < 3; ++i) {
            const float d = b[i + 3] - b[i];
            if (!(d > 0.1f && d < 3.0f)) return false;
        }
        return true;
    }

    uintptr_t __fastcall HkBlockEntity(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5,
        uintptr_t a6, uintptr_t a7, uintptr_t a8, uintptr_t a9, uintptr_t a10)
    {
        float b[6];
        if ((cull::g_be.dist || cull::g_be.occ) && ReadBeBox(a4, b)) {
            if (cull::g_be.dist && g_viewOk) {
                const float x = (b[0] + b[3]) * 0.5f - g_viewPos[0];
                const float y = (b[1] + b[4]) * 0.5f - g_viewPos[1];
                const float z = (b[2] + b[5]) * 0.5f - g_viewPos[2];
                const float R = (float)cull::g_be.radius;
                if (x * x + y * y + z * z > R * R) return 0;
            }
            if (cull::g_be.occ && occ::IsHidden(a4, b)) return 0;
        }
        return g_origBe(a1, a2, a3, a4, a5, a6, a7, a8, a9, a10);
    }

    void DumpHex(const char* tag, const void* p, int n)
    {
        __try {
            for (int o = 0; o < n; o += 16) {
                const unsigned char* b = (const unsigned char*)p + o;
                Log("%s +%03X: %02X %02X %02X %02X %02X %02X %02X %02X  %02X %02X %02X %02X %02X %02X %02X %02X", tag, o,
                    b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { Log("%s fault", tag); }
    }

    void SelfTestBlocks()
    {
        float eye[3];
        if (!occ::GetEye(eye)) { Log("selftest: eye not ready (terrain not trusted yet)"); return; }
        const int bx = (int)floorf(eye[0]), by = (int)floorf(eye[1]), bz = (int)floorf(eye[2]);
        char line[256]; int p = 0;
        for (int dy = 3; dy >= -4; --dy)
            p += _snprintf_s(line + p, sizeof(line) - p, _TRUNCATE, " y%+d=%d", dy, (int)occ::IsOpaqueAt(bx, by + dy, bz));
        Log("selftest eye=(%.2f %.2f %.2f) column:%s", eye[0], eye[1], eye[2], line);
    }
    DWORD WINAPI Worker(LPVOID)
    {
        bool prevKey = false;
        ULONGLONG last = GetTickCount64();
        bool pIns = false, pDel = false, pHome = false, pN1 = false, pN8 = false, pN2 = false, pN3 = false, pN5 = false;
        bool pN4 = false, pN6 = false, pN7 = false, pN9 = false, pN0 = false, pR = false, pT = false;
        bool pK = false;
        bool pC = false;
        auto edge = [](int vk, bool& prev) { bool k = (GetAsyncKeyState(vk) & 0x8000) != 0; bool r = k && !prev; prev = k; return r; };
        auto chord = [](int vk, bool& prev) {
            bool k = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0 && (GetAsyncKeyState(vk) & 0x8000) != 0;
            bool r = k && !prev; prev = k; return r;
            };
        for (;;) {
            Sleep(50);
            bool kIns = chord('I', pIns), kDel = chord('D', pDel);
            if (kIns || kDel) {
                g_capPhase = kDel ? 1 : 0;
                g_snapN = 0; g_snapDone = 0;
                InterlockedExchange(&g_capture, 1);
                Log("capture start phase=%d", g_capPhase);
            }
            if (chord('H', pHome) && g_capture) FinishCapture();
            if (g_capture && g_snapDone >= kMaxSnap) FinishCapture();

            if (chord('4', pN4)) { g_capSlot = 2; g_capArgIdx = 2; Log("CAP target = BE00 a2"); }
            if (chord('6', pN6)) { g_capSlot = 6; g_capArgIdx = 2; Log("CAP target = E81AB20 a2"); }
            if (chord('7', pN7)) { g_capSlot = 4; g_capArgIdx = 3; Log("CAP target = DF2E0 a3"); }

            if (chord('R', pR)) { InterlockedExchange(&g_findRegion, 1); Log("REGION search"); }
            if (chord('9', pN9)) { InterlockedXor(&g_testHalf, 1); Log("HALF = %ld", g_testHalf); }
            if (chord('0', pN0)) { g_findEba = 1; g_findTer = 1; Log("CAM search"); }
            if (chord('1', pN1)) { InterlockedXor(&g_distOn, 1); Log("DIST = %ld", g_distOn); }
            if (chord('3', pN3)) { InterlockedXor(&g_occlusionOn, 1); Log("OCCLUSION = %ld", g_occlusionOn); }
            if (chord('C', pC)) { InterlockedXor(&cull::g_be.occ, 1); Log("BE OCCLUSION = %ld", cull::g_be.occ); }
            if (chord('5', pN5)) {
                FindBlockSource("player", g_player); FindBlockSource("terA1", g_terA1);
                DumpRtti("player", g_player); DumpRtti("terA1", g_terA1);
            }
            if (chord('T', pT)) SelfTestBlocks();
            if (chord('K', pK)) { InterlockedExchange(&g_keyLog, 60); Log("KEY log armed"); }
            if (chord('8', pN8)) { InterlockedAdd(&g_radius, 8); Log("radius=%ld", g_radius); }
            if (chord('2', pN2) && g_radius > 16) { InterlockedAdd(&g_radius, -8); Log("radius=%ld", g_radius); }
            bool key = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
            if (key && !prevKey) {
                if (!g_enabled) {
                    LoadTarget();
                    AcquireSRWLockExclusive(&g_lock);
                    g_seenCount = 0;
                    g_tidCount = 0;
                    for (int i = 0; i < kSlots; ++i) {
                        g_argLog[i] = 3;
                        g_lastTid[i] = 0;
                        g_multiTid[i] = 0;
                        g_cnt[i] = 0;
                        for (int k = 0; k < 8; ++k) g_callers[i][k] = 0;
                    }
                    ReleaseSRWLockExclusive(&g_lock);
                    InterlockedExchange(&g_calls, 0);
                    InterlockedExchange(&g_camScanDue, 1);
                    InterlockedExchange(&g_enabled, 1);
                    last = GetTickCount64();
                    Log("ON");
                }
                else {
                    InterlockedExchange(&g_enabled, 0);
                    Log("OFF");
                }
            }
            prevKey = key;

            if (g_enabled && GetTickCount64() - last >= 1000) {
                last = GetTickCount64();
                LONG calls = InterlockedExchange(&g_calls, 0);
                char line[600] = {};
                LONG skipped = InterlockedExchange(&g_skipped, 0);
                int p = _snprintf_s(line, sizeof(line), _TRUNCATE, "F420=%ld skipped=%ld", calls, skipped);
                LONG beCnt = 0;
                for (int i = 1; i < kSlots; ++i) {
                    if (!g_slotName[i]) continue;
                    LONG c = InterlockedExchange(&g_cnt[i], 0);
                    if (i == 2) beCnt = c;
                    p += _snprintf_s(line + p, sizeof(line) - p, _TRUNCATE, " %s=%ld%s",
                        g_slotName[i], c, g_multiTid[i] ? "(mt)" : "");
                }
                Log("calls/s %s", line);
                Log("REC total=%ld kept=%ld view=%ld(%.1f %.1f %.1f) boxOff=0x%lX",
                    g_recTotal, g_recKept, g_viewOk, g_viewPos[0], g_viewPos[1], g_viewPos[2], g_boxPtrOff);
                for (int i = 1; i < kSlots; ++i) {
                    if (!g_slotName[i]) continue;
                    Log("UQ %s a0=%ld a1=%ld a2=%ld a3=%ld", g_slotName[i],
                        g_uqN[i][0], g_uqN[i][1], g_uqN[i][2], g_uqN[i][3]);
                    memset((void*)g_uq[i], 0, sizeof(g_uq[i]));
                    for (int k = 0; k < 4; ++k) g_uqN[i][k] = 0;
                }
                if (g_distOn) {
                    double r = beCnt > 0 ? (double)skipped / (double)beCnt : 0.0;
                    if (r > 1.0) r = 1.0;
                    double tAll = 1.0 / kFpsAll, tNone = 1.0 / kFpsNone;
                    Log("EST skip=%.0f%% fps~%.0f (calibrated %.0f..%.0f)", r * 100.0,
                        1.0 / (tNone + (tAll - tNone) * (1.0 - r)), (double)kFpsAll, (double)kFpsNone);
                }
            }
        }
    }

    uintptr_t ResolveSig(const char* name, const char* pat)
    {
        uintptr_t hit = 0;
        const size_t n = CountPattern((void*)g_base, pat, &hit);
        Log("sig %s hits=%zu rva=0x%llX", name, n, (unsigned long long)(n ? hit - g_base : 0));
        return n == 1 ? hit - g_base : 0;
    }

}

void Probe_Start()
{
    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) { Log("MH_Initialize failed %d", st); return; }
    g_base = (uintptr_t)GetModuleHandleW(nullptr);

    uintptr_t hit = 0;
    size_t count = CountPattern((void*)g_base, kPattern, &hit);
    Log("pattern hits=%zu rva=0x%llX", count, (unsigned long long)(count ? hit - g_base : 0));
    if (count != 1) {
        Log("unsupported game version: hooks not installed");
        return;
    }
    terrain::g_strideFilter.store(20);
    if (!TerrainCaptureInstall()) Log("TerrainCaptureInstall failed");
    if (!PresentHook_Install())   Log("PresentHook_Install failed");
    occ::Start();

    const uintptr_t rvaBE00 = ResolveSig("BE00", kSigBE00);
    const uintptr_t rvaDF2E0 = ResolveSig("DF2E0", kSigDF2E0);
    const uintptr_t rvaEBA910 = ResolveSig("EBA910", kSigEBA910);
    const uintptr_t rvaBE = ResolveSig("BE", kSigBlockEntity);
    if (!rvaBE00 || !rvaDF2E0 || !rvaEBA910 || !rvaBE) {
        Log("signature resolve failed: hooks not installed");
        return;
    }
    DumpHex("SIG_BE00", (const void*)(g_base + rvaBE00), 128);
    DumpHex("SIG_DF2E0", (const void*)(g_base + rvaDF2E0), 128);
    DumpHex("SIG_EBA", (const void*)(g_base + rvaEBA910), 128);
    DumpHex("SIG_BE", (const void*)(g_base + rvaBE), 128);

    g_slotName[2] = "BE00";
    void* be00 = (void*)(g_base + rvaBE00);
    if (MH_CreateHook(be00, HkBE00, (void**)&g_origBE00) == MH_OK && MH_EnableHook(be00) == MH_OK)
        Log("hooked BE00");
    else
        Log("BE00 hook failed");

    InstallCounter<4>("DF2E0", rvaDF2E0);
    InstallCounter<10>("EBA910", rvaEBA910);

    void* be = (void*)(g_base + rvaBE);
    if (MH_CreateHook(be, HkBlockEntity, (void**)&g_origBe) == MH_OK && MH_EnableHook(be) == MH_OK)
        Log("hooked BlockEntity");
    else
        Log("BlockEntity hook failed");
}