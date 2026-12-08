#include "Menu.h"
#include "CullSettings.h"
#include "OcclusionCuller.h"
#include "Log.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <MinHook.h>
#include <atomic>
#include <cstdio>
#include "imgui.h"
#include "imgui_impl_dx12.h"

#define STEP(s) do { static bool once = false; if (!once) { once = true; OutputDebugStringA("[menu-step] " s "\n"); } } while (0)

namespace
{
    constexpr UINT kFrames = 4;
    constexpr UINT kSrvCount = 64;

    using Execute_t = void(STDMETHODCALLTYPE*)(ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);
    Execute_t g_origExecute = nullptr;
    std::atomic<ID3D12CommandQueue*> g_queue{ nullptr };

    ID3D12Device* g_dev = nullptr;
    ID3D12DescriptorHeap* g_rtvHeap = nullptr;
    ID3D12DescriptorHeap* g_srvHeap = nullptr;
    ID3D12CommandAllocator* g_alloc[kFrames] = {};
    ID3D12GraphicsCommandList* g_list = nullptr;
    ID3D12Fence* g_fence = nullptr;
    HANDLE g_event = nullptr;
    UINT64 g_fenceValue = 0, g_allocValue[kFrames] = {};
    UINT g_frame = 0;
    bool g_ready = false, g_failed = false, g_open = false, g_prevF7 = false;

    bool g_srvUsed[kSrvCount] = {};
    UINT g_srvInc = 0;

    void SrvAlloc(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu, D3D12_GPU_DESCRIPTOR_HANDLE* gpu)
    {
        UINT i = 0;
        while (i < kSrvCount - 1 && g_srvUsed[i]) ++i;
        g_srvUsed[i] = true;
        *cpu = g_srvHeap->GetCPUDescriptorHandleForHeapStart();
        *gpu = g_srvHeap->GetGPUDescriptorHandleForHeapStart();
        cpu->ptr += (SIZE_T)i * g_srvInc;
        gpu->ptr += (UINT64)i * g_srvInc;
    }

    void SrvFree(ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu, D3D12_GPU_DESCRIPTOR_HANDLE)
    {
        const SIZE_T i = (cpu.ptr - g_srvHeap->GetCPUDescriptorHandleForHeapStart().ptr) / g_srvInc;
        if (i < kSrvCount) g_srvUsed[i] = false;
    }

    void STDMETHODCALLTYPE HkExecute(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists)
    {
        if (!g_queue.load(std::memory_order_relaxed) && q->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT)
        {
            ID3D12CommandQueue* expected = nullptr;
            g_queue.compare_exchange_strong(expected, q);
        }
        g_origExecute(q, n, lists);
    }

    bool Init(IDXGISwapChain* sc, ID3D12CommandQueue* queue)
    {
        if (FAILED(sc->GetDevice(IID_PPV_ARGS(&g_dev)))) return false;
        DXGI_SWAP_CHAIN_DESC sd{};
        if (FAILED(sc->GetDesc(&sd))) return false;

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = 1;
        if (FAILED(g_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_rtvHeap)))) return false;
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kSrvCount;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(g_dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&g_srvHeap)))) return false;
        g_srvInc = g_dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        for (auto& a : g_alloc)
            if (FAILED(g_dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&a)))) return false;
        if (FAILED(g_dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc[0], nullptr, IID_PPV_ARGS(&g_list)))) return false;
        g_list->Close();
        if (FAILED(g_dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g_fence)))) return false;
        g_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_event) return false;

        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.MouseDrawCursor = true;
        ImGui::StyleColorsDark();

        ImGui_ImplDX12_InitInfo info{};
        info.Device = g_dev;
        info.CommandQueue = queue;
        info.NumFramesInFlight = kFrames;
        info.RTVFormat = sd.BufferDesc.Format;
        info.SrvDescriptorHeap = g_srvHeap;
        info.SrvDescriptorAllocFn = SrvAlloc;
        info.SrvDescriptorFreeFn = SrvFree;
        return ImGui_ImplDX12_Init(&info);
    }

    void UpdateInput(HWND hwnd, float w, float h)
    {
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(w, h);

        static LARGE_INTEGER freq{}, last{};
        LARGE_INTEGER now;
        if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        const float dt = last.QuadPart ? (float)(now.QuadPart - last.QuadPart) / freq.QuadPart : 1.0f / 60.0f;
        io.DeltaTime = dt > 0.0f ? dt : 1.0f / 1000.0f;
        last = now;

        POINT p{};
        RECT rc{};
        if (GetCursorPos(&p) && ScreenToClient(hwnd, &p) && GetClientRect(hwnd, &rc) && rc.right > 0 && rc.bottom > 0)
            io.AddMousePosEvent(p.x * w / rc.right, p.y * h / rc.bottom);
        io.AddMouseButtonEvent(0, (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
    }

    void Section(const char* name, cull::Opt& o)
    {
        ImGui::PushID(name);
        ImGui::SeparatorText(name);

        bool dist = o.dist != 0;
        if (ImGui::Checkbox("Distance culling", &dist)) InterlockedExchange(&o.dist, dist);
        int radius = (int)o.radius;
        if (ImGui::SliderInt("Distance", &radius, 8, 128, "%d blocks")) InterlockedExchange(&o.radius, radius);
        bool occlusion = o.occ != 0;
        if (ImGui::Checkbox("Occlusion culling", &occlusion)) InterlockedExchange(&o.occ, occlusion);

        ImGui::PopID();
    }

    void DrawUi()
    {
        ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(360, 0), ImGuiCond_FirstUseEver);
        ImGui::Begin("Culling (F7)");
        Section("Mobs", cull::g_mob);
        Section("Block Entities", cull::g_be);
        float eye[3];
        ImGui::Separator();
        ImGui::Text("Occlusion data: %s", occ::GetEye(eye) ? "ready" : "waiting");
        ImGui::End();
    }

    bool DeviceLost()
    {
        const HRESULT r = g_dev->GetDeviceRemovedReason();
        if (SUCCEEDED(r)) return false;
        char buf[96];
        snprintf(buf, sizeof(buf), "[menu-step] device removed 0x%08lX\n", (unsigned long)r);
        OutputDebugStringA(buf);
        g_failed = true;
        return true;
    }
}

void Menu_Install()
{
    ID3D12Device* dev = nullptr;
    ID3D12CommandQueue* queue = nullptr;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dev))) &&
        SUCCEEDED(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))))
    {
        void* target = (*reinterpret_cast<void***>(queue))[10];
        if (MH_CreateHook(target, &HkExecute, reinterpret_cast<void**>(&g_origExecute)) != MH_OK ||
            MH_EnableHook(target) != MH_OK)
            Logf("[menu] ExecuteCommandLists hook failed");
    }
    if (queue) queue->Release();
    if (dev) dev->Release();
}

void Menu_Render(IDXGISwapChain* sc)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    const bool f7 = pid == GetCurrentProcessId() && (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    if (f7 && !g_prevF7) g_open = !g_open;
    g_prevF7 = f7;

    ID3D12CommandQueue* queue = g_queue.load();
    if (!g_open || g_failed || !queue) return;

    STEP("1 before Init");
    if (!g_ready)
    {
        if (!Init(sc, queue)) { g_failed = true; Logf("[menu] init failed"); return; }
        g_ready = true;
    }
    STEP("2 after Init");
    if (DeviceLost()) return;

    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(sc->QueryInterface(IID_PPV_ARGS(&sc3)))) return;
    const UINT index = sc3->GetCurrentBackBufferIndex();
    sc3->Release();
    ID3D12Resource* bb = nullptr;
    if (FAILED(sc->GetBuffer(index, IID_PPV_ARGS(&bb)))) return;
    const D3D12_RESOURCE_DESC bd = bb->GetDesc();
    DXGI_SWAP_CHAIN_DESC sd{};
    sc->GetDesc(&sd);

    const UINT f = g_frame++ % kFrames;
    if (g_fence->GetCompletedValue() < g_allocValue[f])
    {
        g_fence->SetEventOnCompletion(g_allocValue[f], g_event);
        WaitForSingleObject(g_event, INFINITE);
    }

    UpdateInput(sd.OutputWindow, (float)bd.Width, (float)bd.Height);
    STEP("3 before NewFrame");
    ImGui_ImplDX12_NewFrame();
    ImGui::NewFrame();
    DrawUi();
    ImGui::Render();

    g_alloc[f]->Reset();
    g_list->Reset(g_alloc[f], nullptr);

    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = bb;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    g_list->ResourceBarrier(1, &b);

    const D3D12_CPU_DESCRIPTOR_HANDLE rtv = g_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    g_dev->CreateRenderTargetView(bb, nullptr, rtv);
    g_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    g_list->SetDescriptorHeaps(1, &g_srvHeap);
    STEP("4 before Draw");
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), g_list);

    b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_list->ResourceBarrier(1, &b);
    g_list->Close();

    ID3D12CommandList* lists[] = { g_list };
    STEP("5 before Execute");
    queue->ExecuteCommandLists(1, lists);
    STEP("6 after Execute");
    queue->Signal(g_fence, ++g_fenceValue);
    g_allocValue[f] = g_fenceValue;
    bb->Release();
    DeviceLost();
}