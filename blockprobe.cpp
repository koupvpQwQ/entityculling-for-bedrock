#include "blockprobe.h"
#include <windows.h>
#include <intrin.h>
#include <MinHook.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>

namespace {

    constexpr uintptr_t kRva = 0x0293CAF0;
    using Fn = __int64(__fastcall*)(void*, unsigned long long, char);
    Fn        g_orig = nullptr;
    uintptr_t g_base = 0;

    volatile LONG g_armed = 0, g_testReq = 0, g_inTest = 0, g_eyeOk = 0;
    float g_eye[3];

    volatile LONG g_calls = 0, g_nulls = 0, g_modeSeen = 0;
    struct Caller { volatile uintptr_t rva; volatile LONG n; };
    Caller g_caller[16];  volatile LONG g_callerN = 0;
    DWORD  g_tid[8];      volatile LONG g_tidN = 0;
    void* g_reg[4];      volatile LONG g_regN = 0;
    struct Sample { unsigned long long key; uintptr_t ret; int mode; int isNull; };
    Sample g_s[24];       volatile LONG g_sN = 0;

    struct KeyRec { uintptr_t caller; unsigned long long key; int mode; };
    KeyRec g_keys[128];   volatile LONG g_keyN = 0;
    SRWLOCK g_keyLock = SRWLOCK_INIT;
    void NoteKey(uintptr_t caller, unsigned long long key, int mode) {
        AcquireSRWLockExclusive(&g_keyLock);
        bool dup = false;
        for (LONG i = 0; i < g_keyN; ++i)
            if (g_keys[i].caller == caller && g_keys[i].key == key) { dup = true; break; }
        if (!dup && g_keyN < 128) { g_keys[g_keyN].caller = caller; g_keys[g_keyN].key = key; g_keys[g_keyN].mode = mode; ++g_keyN; }
        ReleaseSRWLockExclusive(&g_keyLock);
    }

    void Log(const char* fmt, ...) {
        char buf[600];
        int n = _snprintf_s(buf, sizeof(buf), _TRUNCATE, "[BLKPRB] ");
        va_list ap; va_start(ap, fmt);
        _vsnprintf_s(buf + n, sizeof(buf) - n, _TRUNCATE, fmt, ap);
        va_end(ap);
        OutputDebugStringA(buf);
    }

    void NoteCaller(uintptr_t rva) {
        LONG n = g_callerN; if (n > 16) n = 16;
        for (LONG i = 0; i < n; ++i)
            if (g_caller[i].rva == rva) { InterlockedIncrement(&g_caller[i].n); return; }
        LONG idx = InterlockedIncrement(&g_callerN) - 1;
        if (idx < 16) { g_caller[idx].rva = rva; g_caller[idx].n = 1; }
    }
    void NoteTid(DWORD t) {
        LONG n = g_tidN; if (n > 8) n = 8;
        for (LONG i = 0; i < n; ++i) if (g_tid[i] == t) return;
        LONG idx = InterlockedIncrement(&g_tidN) - 1;
        if (idx < 8) g_tid[idx] = t;
    }
    void NoteRegion(void* r) {
        LONG n = g_regN; if (n > 4) n = 4;
        for (LONG i = 0; i < n; ++i) if (g_reg[i] == r) return;
        LONG idx = InterlockedIncrement(&g_regN) - 1;
        if (idx < 4) g_reg[idx] = r;
    }

    bool SafeCall(void* region, unsigned long long key, char mode, __int64* out) {
        __try { *out = g_orig(region, key, mode); return true; }
        __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    }
    void DumpQ(const char* tag, const void* p, int nq) {
        __try {
            for (int i = 0; i < nq; ++i) {
                uintptr_t v = ((const uintptr_t*)p)[i];
                if (v - g_base < 0x20000000) Log("%s +0x%02X = 0x%llX (module rva 0x%llX)", tag, i * 8, (unsigned long long)v, (unsigned long long)(v - g_base));
                else                         Log("%s +0x%02X = 0x%llX", tag, i * 8, (unsigned long long)v);
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER) { Log("%s dump fault", tag); }
    }
    void RunTest(void* region, unsigned long long curKey, char curMode) {
        InterlockedExchange(&g_inTest, 1);
        const int cx = (int)floorf(g_eye[0]) >> 4, cz = (int)floorf(g_eye[2]) >> 4;
        Log("TEST region=%p tid=%lu eye=(%.1f %.1f %.1f) chunk=(%d %d)", region, GetCurrentThreadId(), g_eye[0], g_eye[1], g_eye[2], cx, cz);
        {
            __int64 r = 0; bool ok = SafeCall(region, curKey, curMode, &r);
            Log("TEST control replay key=0x%llX mode=%d -> %s %p", curKey, (int)curMode, ok ? "ret" : "FAULT", (void*)r);
        }
        struct Case { const char* name; int x, z; bool zHigh; };
        const Case cases[] = {
            { "near z<<32|x", cx,          cz, true  }, { "near x<<32|z", cx,          cz, false },
            { "east z<<32|x", cx + 1,      cz, true  }, { "east x<<32|z", cx + 1,      cz, false },
            { "far  z<<32|x", cx + 100000, cz, true  }, { "far  x<<32|z", cx + 100000, cz, false },
        };
        for (const Case& c : cases)
            for (int m = 0; m < 2; ++m) {
                unsigned long long key = c.zHigh ? (((unsigned long long)(unsigned)c.z << 32) | (unsigned)c.x)
                    : (((unsigned long long)(unsigned)c.x << 32) | (unsigned)c.z);
                __int64 r = 0; bool ok = SafeCall(region, key, (char)m, &r);
                Log("TEST %s mode=%d key=0x%llX -> %s %p", c.name, m, key, ok ? "ret" : "FAULT", (void*)r);
                if (ok && r && m == 0 && c.x < cx + 1000) DumpQ("  res", (void*)r, 12);
            }
        Log("TEST done");
        InterlockedExchange(&g_inTest, 0);
    }

    __int64 __fastcall Hk(void* region, unsigned long long key, char mode) {
        const uintptr_t ret = (uintptr_t)_ReturnAddress() - g_base;
        const __int64 r = g_orig(region, key, mode);
        if (g_armed) {
            LONG c = InterlockedIncrement(&g_calls);
            if (!r) InterlockedIncrement(&g_nulls);
            InterlockedOr(&g_modeSeen, mode ? 2 : 1);
            NoteCaller(ret); NoteTid(GetCurrentThreadId()); NoteRegion(region);
            NoteKey(ret, key, (int)mode);
            if (g_sN < 24 && (c % 211) == 0) {
                LONG i = InterlockedIncrement(&g_sN) - 1;
                if (i < 24) g_s[i] = { key, ret, (int)mode, r == 0 };
            }
        }
        if (g_testReq && g_eyeOk && !g_inTest && InterlockedExchange(&g_testReq, 0)) RunTest(region, key, mode);
        return r;
    }

    void ResetStats() {
        g_calls = g_nulls = g_modeSeen = 0; g_callerN = 0; g_tidN = 0; g_regN = 0; g_sN = 0; g_keyN = 0;
        for (auto& c : g_caller) { c.rva = 0; c.n = 0; }
    }
    void Report() {
        const int cx = (int)floorf(g_eye[0]) >> 4, cz = (int)floorf(g_eye[2]) >> 4;
        Log("REPORT calls=%ld nulls=%ld modeBits=%ld threads=%ld regions=%ld viewChunk=(%d %d)",
            g_calls, g_nulls, g_modeSeen, g_tidN, g_regN, cx, cz);
        for (LONG i = 0; i < g_tidN && i < 8; ++i) Log("  tid[%ld]=%lu", i, g_tid[i]);
        for (LONG i = 0; i < g_callerN && i < 16; ++i) Log("  caller rva=0x%llX n=%ld", (unsigned long long)g_caller[i].rva, g_caller[i].n);
        for (LONG i = 0; i < g_sN && i < 24; ++i)
            Log("  key=0x%llX lo=%d hi=%d mode=%d null=%d callerRva=0x%llX", g_s[i].key,
                (int)(g_s[i].key & 0xFFFFFFFFull), (int)(g_s[i].key >> 32), g_s[i].mode, g_s[i].isNull, (unsigned long long)g_s[i].ret);
        Log("  eye=(%.1f %.1f %.1f) distinctKeys=%ld", g_eye[0], g_eye[1], g_eye[2], g_keyN);
        for (LONG i = 0; i < g_keyN && i < 128; ++i)
            Log("  K caller=0x%llX key=0x%llX lo=%d hi=%d mode=%d", (unsigned long long)g_keys[i].caller,
                g_keys[i].key, (int)(g_keys[i].key & 0xFFFFFFFFull), (int)(g_keys[i].key >> 32), g_keys[i].mode);
    }

    DWORD WINAPI Worker(LPVOID) {
        bool pB = false, pV = false;
        auto chord = [](int vk, bool& prev) {
            bool k = (GetAsyncKeyState(VK_RSHIFT) & 0x8000) && (GetAsyncKeyState(vk) & 0x8000);
            bool r = k && !prev; prev = k; return r;
            };
        for (;;) {
            Sleep(50);
            if (chord('B', pB)) {
                if (!g_armed) { ResetStats(); g_armed = 1; Log("window START (press RShift+B again to stop and report)"); }
                else { g_armed = 0; Report(); }
            }
            if (chord('V', pV)) { g_testReq = 1; Log("TEST requested (runs at next slot-12 call)"); }
        }
    }

}

void BlockProbe_SetView(const float* e) { g_eye[0] = e[0]; g_eye[1] = e[1]; g_eye[2] = e[2]; g_eyeOk = 1; }

void BlockProbe_Install() {
    g_base = (uintptr_t)GetModuleHandleW(nullptr);
    void* a = (void*)(g_base + kRva);
    if (MH_CreateHook(a, &Hk, (void**)&g_orig) != MH_OK || MH_EnableHook(a) != MH_OK) { Log("slot12 hook failed"); return; }
    HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
    if (h) CloseHandle(h);
    Log("installed at rva 0x%llX", (unsigned long long)kRva);
}