#include "PresentHook.h"
#include "TerrainMesh.h"
#include "Menu.h"
#include "Log.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <MinHook.h>
#include <atomic>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

namespace
{
    using Present_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    using Present1_t = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);

    Present_t  g_origPresent = nullptr;
    Present1_t g_origPresent1 = nullptr;

    thread_local int t_depth = 0;
    std::atomic<uint64_t> g_frames{ 0 };

    void OnFrameBoundary(IDXGISwapChain* sc, UINT flags)
    {
        if (t_depth != 0 || (flags & DXGI_PRESENT_TEST)) return;
        terrain::EndFrame();
        Menu_Render(sc);
        uint64_t n = ++g_frames;
        if (n == 1) Logf("[present] first frame boundary");
    }

    HRESULT STDMETHODCALLTYPE HkPresent(IDXGISwapChain* sc, UINT sync, UINT flags)
    {
        OnFrameBoundary(sc, flags);
        ++t_depth;
        HRESULT hr = g_origPresent(sc, sync, flags);
        --t_depth;
        return hr;
    }

    HRESULT STDMETHODCALLTYPE HkPresent1(IDXGISwapChain1* sc, UINT sync, UINT flags,
        const DXGI_PRESENT_PARAMETERS* pp)
    {
        OnFrameBoundary(sc, flags);
        ++t_depth;
        HRESULT hr = g_origPresent1(sc, sync, flags, pp);
        --t_depth;
        return hr;
    }

    LRESULT CALLBACK DummyProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcW(h, m, w, l); }

    template <class T> void SafeRelease(T*& p) { if (p) { p->Release(); p = nullptr; } }
}

bool PresentHook_Install()
{
    bool ok = false;

    MH_STATUS st = MH_Initialize();
    if (st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED)
    {
        Logf("[present] MH_Initialize failed %d", (int)st);
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DummyProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"occ_present_dummy";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd)
    {
        Logf("[present] dummy window failed");
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return ok;
    }

    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    IDXGIFactory4* fac = nullptr;
    IDXGISwapChain* sc = nullptr;
    IDXGISwapChain1* sc1 = nullptr;

    do
    {
        if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev)))) { Logf("[present] D3D12CreateDevice failed"); break; }

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) { Logf("[present] CreateCommandQueue failed"); break; }

        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&fac)))) { Logf("[present] CreateDXGIFactory1 failed"); break; }

        DXGI_SWAP_CHAIN_DESC sd{};
        sd.BufferDesc.Width = 64;
        sd.BufferDesc.Height = 64;
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.SampleDesc.Count = 1;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = 2;
        sd.OutputWindow = hwnd;
        sd.Windowed = TRUE;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        if (FAILED(fac->CreateSwapChain(queue, &sd, &sc))) { Logf("[present] CreateSwapChain failed"); break; }

        void** vt = *reinterpret_cast<void***>(sc);
        void* present = vt[8];
        if (MH_CreateHook(present, &HkPresent, reinterpret_cast<void**>(&g_origPresent)) != MH_OK ||
            MH_EnableHook(present) != MH_OK)
        {
            Logf("[present] hook Present failed");
            break;
        }
        Logf("[present] Present hooked %p", present);
        ok = true;

        if (SUCCEEDED(sc->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1)
        {
            void** vt1 = *reinterpret_cast<void***>(sc1);
            void* present1 = vt1[22];
            if (MH_CreateHook(present1, &HkPresent1, reinterpret_cast<void**>(&g_origPresent1)) == MH_OK &&
                MH_EnableHook(present1) == MH_OK)
                Logf("[present] Present1 hooked %p", present1);
            else
                Logf("[present] hook Present1 failed (Present only)");
        }
    } while (false);

    SafeRelease(sc1);
    SafeRelease(sc);
    SafeRelease(fac);
    SafeRelease(queue);
    SafeRelease(dev);
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    if (ok) Menu_Install();
    return ok;
}