#include "vtprobe.h"
#include <windows.h>
#include <intrin.h>
#include <MinHook.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <utility>

namespace {
    constexpr uintptr_t kVt = 0x0F2EFDC0;
    constexpr int kN = 24;
    uintptr_t g_base = 0;
    float g_eye[3]; volatile LONG g_eyeOk = 0;
    volatile LONG g_on = 0, g_cnt[kN], g_left[kN], g_match[kN];
    uintptr_t g_rva[kN];
    struct CallerStat { volatile uintptr_t rva; volatile LONG n; };
    CallerStat g_cs[kN][8];
    void NoteCaller(int s, uintptr_t rva) {
        for (int i = 0; i < 8; ++i) {
            if (g_cs[s][i].rva == rva) { InterlockedIncrement(&g_cs[s][i].n); return; }
            if (g_cs[s][i].rva == 0) {
                InterlockedCompareExchangePointer((PVOID volatile*)&g_cs[s][i].rva, (PVOID)rva, nullptr);
                if (g_cs[s][i].rva == rva) { InterlockedIncrement(&g_cs[s][i].n); return; }
            }
        }
    }

    void Log(const char* f, ...) {
        char b[500]; int n = _snprintf_s(b, sizeof(b), _TRUNCATE, "[VTPRB] ");
        va_list ap; va_start(ap, f); _vsnprintf_s(b + n, sizeof(b) - n, _TRUNCATE, f, ap); va_end(ap);
        OutputDebugStringA(b);
    }
    bool Rd(const void* p, void* out, size_t n) {
        __try { memcpy(out, p, n); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    // true if 3 ints at p look like block coords near the eye
    bool NearBlock(const void* p) {
        int v[3];
        if ((uintptr_t)p < 0x10000 || !Rd(p, v, 12) || !g_eyeOk) return false;
        return abs(v[0] - (int)floorf(g_eye[0])) < 300 && abs(v[1] - (int)floorf(g_eye[1])) < 300 && abs(v[2] - (int)floorf(g_eye[2])) < 300;
    }
    void LogArgs(int n, void* a[5]) {
        char line[400]; int o = 0;
        for (int i = 1; i < 5; ++i) {
            int v[3] = {}; bool ok = (uintptr_t)a[i] > 0x10000 && Rd(a[i], v, 12);
            o += _snprintf_s(line + o, sizeof(line) - o, _TRUNCATE, " a%d=%p%s", i, a[i], "");
            if (ok) o += _snprintf_s(line + o, sizeof(line) - o, _TRUNCATE, "[%d,%d,%d]", v[0], v[1], v[2]);
        }
        Log("slot%d rva=0x%llX%s", n, (unsigned long long)g_rva[n], line);
    }

    using G = __int64(__fastcall*)(void*, void*, void*, void*, void*, void*);
    template<int N> struct H {
        static G orig;
        static __int64 __fastcall Hk(void* a, void* b, void* c, void* d, void* e, void* f) {
            const uintptr_t ret = (uintptr_t)_ReturnAddress() - g_base;
            const __int64 rv = orig(a, b, c, d, e, f);
            if (g_on) {
                NoteCaller(N, ret);
                InterlockedIncrement(&g_cnt[N]);
                if (N == 4 || N == 14 || N == 15) {
                    int p[3];
                    if (Rd(b, p, 12) && InterlockedDecrement(&g_left[N]) >= 0) {
                        uintptr_t q[4] = {};
                        const bool isPtr = (uintptr_t)rv > 0x10000 && N == 4 && Rd((void*)rv, q, 32);
                        Log("slot%d pos=[%d,%d,%d] caller=0x%llX rv=0x%llX tid=%lu", N, p[0], p[1], p[2],
                            (unsigned long long)ret, (unsigned long long)rv, GetCurrentThreadId());
                        if (isPtr) Log("  slot4 rv->[0x%llX 0x%llX 0x%llX 0x%llX]", (unsigned long long)q[0], (unsigned long long)q[1],
                            (unsigned long long)q[2], (unsigned long long)q[3]);
                    }
                }
                if (N == 15) {
                    uintptr_t q[6] = {};
                    if ((uintptr_t)rv > 0x10000 && Rd((void*)rv, q, 48))
                        Log("  slot15 rv-> %llX %llX %llX %llX %llX %llX",
                            (unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2],
                            (unsigned long long)q[3], (unsigned long long)q[4], (unsigned long long)q[5]);
                }
            }
            return rv;
        }
    };
    template<int N> G H<N>::orig = nullptr;

    template<int N> void Inst(uintptr_t vt) {
        if (N < 4 || N == 6 || N == 13) return;   // destructor, stubs, thunks, 8-12 byte bodies
        uintptr_t fn = *(uintptr_t*)(vt + N * 8);
        if (fn - g_base > 0x20000000) return;
        g_rva[N] = fn - g_base;
        for (int i = 0; i < N; ++i) if (g_rva[i] == g_rva[N]) { g_rva[N] = 0; return; }   // duplicate slot
        if (MH_CreateHook((void*)fn, &H<N>::Hk, (void**)&H<N>::orig) != MH_OK || MH_EnableHook((void*)fn) != MH_OK) {
            Log("slot%d hook failed rva=0x%llX", N, (unsigned long long)g_rva[N]); g_rva[N] = 0; return;
        }
    }
    template<size_t... I> void InstAll(uintptr_t vt, std::index_sequence<I...>) { (Inst<(int)I>(vt), ...); }

    DWORD WINAPI Worker(LPVOID) {
        bool p = false; ULONGLONG t0 = 0;
        for (;;) {
            Sleep(50);
            bool k = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) && (GetAsyncKeyState('U') & 0x8000);
            if (k && !p) {
                if (!g_on) { for (int i = 0; i < kN; ++i) { g_cnt[i] = 0; g_match[i] = 0; g_left[i] = 3; } g_on = 1; t0 = GetTickCount64(); Log("START (RShift+U again to stop)"); }
                else {
                    g_on = 0; double s = (GetTickCount64() - t0) / 1000.0;
                    Log("STOP %.1fs eye=(%.1f %.1f %.1f)", s, g_eye[0], g_eye[1], g_eye[2]);
                    for (int i = 0; i < kN; ++i) if (g_rva[i]) Log("RESULT slot%d rva=0x%llX calls/s=%.0f nearBlockArgs=%ld", i, (unsigned long long)g_rva[i], g_cnt[i] / s, g_match[i]);
                }
            }
            p = k;
        }
    }
} // namespace

void VtProbe_SetView(const float* e) { g_eye[0] = e[0]; g_eye[1] = e[1]; g_eye[2] = e[2]; g_eyeOk = 1; }

void VtProbe_Install() {
    g_base = (uintptr_t)GetModuleHandleW(nullptr);
    uintptr_t vt = g_base + kVt;
    // skip slot 0 (deleting destructor), tiny stubs and CFG thunks by RVA: hook only slots 4..21
    uintptr_t keep[kN] = {};
    for (int i = 0; i < kN; ++i) { uintptr_t fn = *(uintptr_t*)(vt + i * 8); keep[i] = fn; }
InstAllSlots:
    InstAll(vt, std::make_index_sequence<22>{});   // slots 0..21; see note on skipped slots below
    HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    Log("installed");
}