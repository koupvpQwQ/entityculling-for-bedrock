#include "TerrainCapture.h"
#include "TerrainMesh.h"
#include "Log.h"

#include <MinHook.h>
#include <d3d12.h>

#include <atomic>
#include <mutex>
#include <unordered_map>
#include <array>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <dxgi.h>

#pragma comment(lib, "d3d12.lib")

namespace
{
                                                                   
                        
                                                                   

    struct TrackedHeap
    {
        D3D12_HEAP_DESC desc{};
    };

    struct TrackedResource
    {
        D3D12_GPU_VIRTUAL_ADDRESS gpuAddress = 0;
        UINT64 size = 0;

        D3D12_RESOURCE_DESC desc{};

                  
        D3D12_HEAP_TYPE heapType =
            static_cast<D3D12_HEAP_TYPE>(0);

        D3D12_CPU_PAGE_PROPERTY cpuPageProperty =
            static_cast<D3D12_CPU_PAGE_PROPERTY>(0);

        D3D12_MEMORY_POOL memoryPoolPreference =
            static_cast<D3D12_MEMORY_POOL>(0);

        bool heapPropertiesKnown = false;
        uint8_t* cpuPtr = nullptr;
    };

    std::mutex g_resourceMutex;

    std::map<D3D12_GPU_VIRTUAL_ADDRESS, TrackedResource> g_resources;

    std::unordered_map<
        ID3D12Heap*,
        TrackedHeap
    > g_heaps;

                                                                   
                              
                                                                   

    using ExecuteCommandLists_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12CommandQueue*,
            UINT,
            ID3D12CommandList* const*
            );

    using IASetVertexBuffers_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*,
            UINT,
            UINT,
            const D3D12_VERTEX_BUFFER_VIEW*
            );

    using IASetIndexBuffer_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*,
            const D3D12_INDEX_BUFFER_VIEW*
            );

    using DrawIndexedInstanced_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*,
            UINT,
            UINT,
            UINT,
            INT,
            UINT
            );

    using CreateCommittedResource_t =
        HRESULT(STDMETHODCALLTYPE*)(
            ID3D12Device*,
            const D3D12_HEAP_PROPERTIES*,
            D3D12_HEAP_FLAGS,
            const D3D12_RESOURCE_DESC*,
            D3D12_RESOURCE_STATES,
            const D3D12_CLEAR_VALUE*,
            REFIID,
            void**
            );

    using CreateHeap_t =
        HRESULT(STDMETHODCALLTYPE*)(
            ID3D12Device*,
            const D3D12_HEAP_DESC*,
            REFIID,
            void**
            );

    using CreatePlacedResource_t =
        HRESULT(STDMETHODCALLTYPE*)(
            ID3D12Device*,
            ID3D12Heap*,
            UINT64,
            const D3D12_RESOURCE_DESC*,
            D3D12_RESOURCE_STATES,
            const D3D12_CLEAR_VALUE*,
            REFIID,
            void**
            );

    ExecuteCommandLists_t g_origExecuteCommandLists = nullptr;

    IASetVertexBuffers_t g_origSetVertexBuffers = nullptr;
    IASetIndexBuffer_t g_origSetIndexBuffer = nullptr;
    DrawIndexedInstanced_t g_origDrawIndexed = nullptr;

    CreateCommittedResource_t g_origCreateCommittedResource = nullptr;
    CreateHeap_t g_origCreateHeap = nullptr;
    CreatePlacedResource_t g_origCreatePlacedResource = nullptr;

            
    using CopyBufferRegion_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*,
            ID3D12Resource*, UINT64,
            ID3D12Resource*, UINT64,
            UINT64
            );
    CopyBufferRegion_t g_origCopyBufferRegion = nullptr;
    using CopyTextureRegion_t = void(STDMETHODCALLTYPE*)(
        ID3D12GraphicsCommandList*,
        const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT,
        const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
    CopyTextureRegion_t g_origCopyTex = nullptr;

            
    using CreateReservedResource_t =
        HRESULT(STDMETHODCALLTYPE*)(
            ID3D12Device*,
            const D3D12_RESOURCE_DESC*,
            D3D12_RESOURCE_STATES,
            const D3D12_CLEAR_VALUE*,
            REFIID,
            void**
            );
    CreateReservedResource_t g_origCreateReservedResource = nullptr;

    using DrawInstanced_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*, UINT, UINT, UINT, UINT);
    DrawInstanced_t g_origDrawInstanced = nullptr;

    using ExecuteIndirect_t =
        void(STDMETHODCALLTYPE*)(
            ID3D12GraphicsCommandList*,
            ID3D12CommandSignature*,
            UINT,
            ID3D12Resource*, UINT64,
            ID3D12Resource*, UINT64);
    ExecuteIndirect_t g_origExecuteIndirect = nullptr;

    std::atomic<uint64_t> g_drawInstancedCount{ 0 };
    std::atomic<uint64_t> g_indirectCount{ 0 };
    std::atomic<uint64_t> g_copyTotal{ 0 };
    std::atomic<uint64_t> g_copyMirrored{ 0 };
    std::atomic<uint64_t> g_copyMirroredBytes{ 0 };
    std::atomic<uint64_t> g_copyToBig{ 0 };
                                                                   
                        
                                                                   

    struct CommandListState
    {
        std::array<
            D3D12_VERTEX_BUFFER_VIEW,
            D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT
        > vertexBuffers{};

        D3D12_INDEX_BUFFER_VIEW indexBuffer{};
        uint32_t rootConsts[16][16] = {};
        uint8_t  rootConstCount[16] = {};
        D3D12_GPU_VIRTUAL_ADDRESS rootCbv[16] = {};
        D3D12_GPU_VIRTUAL_ADDRESS rootSrv[16] = {};         
        UINT64   rootTable[16] = {};                                                       
        UINT64   rtv0 = 0;                                            
        UINT64   dsv = 0;                              
        UINT     numRtv = 0;           
        bool     rtBackbuffer = false;         
    };

    std::mutex g_stateMutex;

    std::unordered_map<
        ID3D12GraphicsCommandList*,
        CommandListState
    > g_states;

                                                                   
               
                                                                   

    std::atomic<uint64_t> g_executeCount{ 0 };
    std::atomic<uint64_t> g_vertexBufferCallCount{ 0 };
    std::atomic<uint64_t> g_indexBufferCallCount{ 0 };
    std::atomic<uint64_t> g_drawCallCount{ 0 };

    std::atomic<uint64_t> g_resourceCount{ 0 };
    std::atomic<uint64_t> g_resGen{ 0 };                                                        
    std::atomic<uint64_t> g_heapCount{ 0 };
    std::atomic<uint64_t> g_placedResourceCount{ 0 };

                                                                   
                            
                                                                   

    void RegisterResource(
        ID3D12Resource* resource,
        const D3D12_RESOURCE_DESC* desc,
        D3D12_HEAP_TYPE heapType,
        D3D12_CPU_PAGE_PROPERTY cpuPageProperty,
        D3D12_MEMORY_POOL memoryPoolPreference,
        const char* source)
    {
        if (!resource || !desc)
            return;

        if (desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
            return;

        TrackedResource info{};

        info.gpuAddress = resource->GetGPUVirtualAddress();
        info.size = desc->Width;
        info.desc = *desc;

        info.heapType = heapType;
        info.cpuPageProperty = cpuPageProperty;
        info.memoryPoolPreference = memoryPoolPreference;

        if (info.gpuAddress == 0)
            return;

                                                                                     
                                                                
        const bool cpuVisible =
            heapType == D3D12_HEAP_TYPE_UPLOAD ||
            (heapType == D3D12_HEAP_TYPE_CUSTOM &&
                cpuPageProperty != D3D12_CPU_PAGE_PROPERTY_UNKNOWN &&
                cpuPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                memoryPoolPreference == D3D12_MEMORY_POOL_L0);
        if (cpuVisible && info.size <= (64ull << 20))
        {
            void* mp = nullptr;
            D3D12_RANGE none{ 0, 0 };
            if (SUCCEEDED(resource->Map(0, &none, &mp)) && mp)
            {
                resource->AddRef();
                info.cpuPtr = static_cast<uint8_t*>(mp);
            }
        }


        {
            std::lock_guard<std::mutex> lock(g_resourceMutex);
            auto it = g_resources.lower_bound(info.gpuAddress);
            if (it != g_resources.begin())
            {
                auto p = std::prev(it);
                if (p->first + p->second.size > info.gpuAddress) it = p;
            }
            while (it != g_resources.end() && it->first < info.gpuAddress + info.size)
                it = g_resources.erase(it);
            g_resources[info.gpuAddress] = info;
        }
        ++g_resGen;
        terrain::OnBufferCreated(info.gpuAddress, info.size);
        uint64_t count = ++g_resourceCount;

        if (count <= 300 || info.size >= (16ull << 20))
        {
            Logf(
                "[TerrainCapture] Resource #%llu Source=%s GPUVA=0x%llX Size=%llu Heap=%u CPUPage=%u MemoryPool=%u",
                (unsigned long long)count,
                source,
                (unsigned long long)info.gpuAddress,
                (unsigned long long)info.size,
                (unsigned)info.heapType,
                (unsigned)info.cpuPageProperty,
                (unsigned)info.memoryPoolPreference
            );
        }
    }

                                                                   
                             
                                                                   

    bool FindTrackedResource(
        D3D12_GPU_VIRTUAL_ADDRESS gpuAddress,
        TrackedResource& out,
        UINT64& offset)
    {
        std::lock_guard<std::mutex> lock(g_resourceMutex);

        auto it = g_resources.upper_bound(gpuAddress);
        if (it == g_resources.begin())
            return false;
        --it;

        const UINT64 diff = gpuAddress - it->first;
        if (diff >= it->second.size)
            return false;

        out = it->second;
        offset = diff;
        return true;
    }
                                                                   
                                                      
                                                               

                                                           
    bool CbvPtr(D3D12_GPU_VIRTUAL_ADDRESS va, const float*& p, uint64_t& availFloats)
    {
        struct Cache
        {
            uint64_t gen = ~0ull;
            D3D12_GPU_VIRTUAL_ADDRESS base = 0;
            UINT64 size = 0;
            uint8_t* cpu = nullptr;
        };
        static thread_local Cache c;

        if (c.gen != g_resGen.load() || !c.cpu || va < c.base || va - c.base >= c.size)
        {
            TrackedResource r{};
            UINT64 off = 0;
            if (!FindTrackedResource(va, r, off) || !r.cpuPtr) return false;
            c.gen = g_resGen.load();
            c.base = r.gpuAddress;
            c.size = r.size;
            c.cpu = r.cpuPtr;
        }
        const UINT64 off = va - c.base;
        p = reinterpret_cast<const float*>(c.cpu + off);
        availFloats = (c.size - off) / 4;
        return true;
    }

                                                 
                                                                
    bool ExtractChunkOrigin(const D3D12_GPU_VIRTUAL_ADDRESS* cbv, float* out)
    {
        static std::atomic<uint32_t> s_log{ 0 };

        for (int r = 2; r <= 3; ++r)
        {
            if (!cbv[r]) continue;
            const float* m = nullptr;
            uint64_t avail = 0;
            if (!CbvPtr(cbv[r], m, avail)) continue;
            const uint64_t n = avail < 64 ? avail : 64;

            for (uint64_t i = 0; i + 16 <= n; i += 4)
            {
                auto z = [&](int k) { return std::fabs(m[i + k]) < 1e-4f; };
                auto o = [&](int k) { return std::fabs(m[i + k] - 1.0f) < 1e-4f; };
                if (!(o(0) && z(1) && z(2) && z(3) &&
                    z(4) && o(5) && z(6) && z(7) &&
                    z(8) && z(9) && o(10) && z(11) && o(15))) continue;

                const float tx = m[i + 12], ty = m[i + 13], tz = m[i + 14];
                if (!std::isfinite(tx) || !std::isfinite(ty) || !std::isfinite(tz)) continue;
                const float s = std::fabs(tx) + std::fabs(ty) + std::fabs(tz);
                if (s < 1e-6f || s > 1.0e5f) continue;                                

                out[0] = tx; out[1] = ty; out[2] = tz;
                if (s_log.fetch_add(1) < 12)
                    Logf("[Origin] root%d float+%llu -> %.4f %.4f %.4f", r, (unsigned long long)i, tx, ty, tz);
                return true;
            }
        }
        return false;
    }
                                                                      
    
                                                                   
                                   
                                                                   

    HRESULT STDMETHODCALLTYPE HookCreateCommittedResource(
        ID3D12Device* device,
        const D3D12_HEAP_PROPERTIES* heapProperties,
        D3D12_HEAP_FLAGS heapFlags,
        const D3D12_RESOURCE_DESC* desc,
        D3D12_RESOURCE_STATES initialState,
        const D3D12_CLEAR_VALUE* clearValue,
        REFIID riid,
        void** resourceOut)
    {
        HRESULT hr = g_origCreateCommittedResource(
            device,
            heapProperties,
            heapFlags,
            desc,
            initialState,
            clearValue,
            riid,
            resourceOut
        );

        if (FAILED(hr) || !resourceOut || !*resourceOut || !desc)
            return hr;

        if (desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
        {
            return hr;
        }

        ID3D12Resource* resource = nullptr;

        HRESULT queryResult =
            reinterpret_cast<IUnknown*>(*resourceOut)->QueryInterface(
                IID_PPV_ARGS(&resource)
            );

        if (FAILED(queryResult) || !resource)
            return hr;

        D3D12_HEAP_TYPE heapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_CPU_PAGE_PROPERTY cpuPage =
            D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        D3D12_MEMORY_POOL memoryPool =
            D3D12_MEMORY_POOL_UNKNOWN;

        if (heapProperties)
        {
            heapType = heapProperties->Type;
            cpuPage = heapProperties->CPUPageProperty;
            memoryPool = heapProperties->MemoryPoolPreference;
        }

        RegisterResource(
            resource,
            desc,
            heapType,
            cpuPage,
            memoryPool,
            "Committed"
        );

        resource->Release();

        return hr;
    }

                                                                   
                      
                                                                   

    HRESULT STDMETHODCALLTYPE HookCreateHeap(
        ID3D12Device* device,
        const D3D12_HEAP_DESC* desc,
        REFIID riid,
        void** heapOut)
    {
        HRESULT hr = g_origCreateHeap(
            device,
            desc,
            riid,
            heapOut
        );

        if (FAILED(hr) || !heapOut || !*heapOut || !desc)
            return hr;

        ID3D12Heap* heap = nullptr;

        HRESULT queryResult =
            reinterpret_cast<IUnknown*>(*heapOut)->QueryInterface(
                IID_PPV_ARGS(&heap)
            );

        if (FAILED(queryResult) || !heap)
            return hr;

        TrackedHeap info{};
        info.desc = *desc;

        {
            std::lock_guard<std::mutex> lock(g_resourceMutex);

            g_heaps[heap] = info;
        }

        uint64_t count = ++g_heapCount;

        if (count <= 300)
        {
            Logf(
                "[TerrainCapture] Heap #%llu Ptr=%p Size=%llu Type=%u CPUPage=%u MemoryPool=%u Flags=0x%X",
                (unsigned long long)count,
                heap,
                (unsigned long long)desc->SizeInBytes,
                (unsigned)desc->Properties.Type,
                (unsigned)desc->Properties.CPUPageProperty,
                (unsigned)desc->Properties.MemoryPoolPreference,
                (unsigned)desc->Flags
            );
        }

        heap->Release();

        return hr;
    }

                                                                   
                                
                                                                   

    HRESULT STDMETHODCALLTYPE HookCreatePlacedResource(
        ID3D12Device* device,
        ID3D12Heap* heap,
        UINT64 heapOffset,
        const D3D12_RESOURCE_DESC* desc,
        D3D12_RESOURCE_STATES initialState,
        const D3D12_CLEAR_VALUE* clearValue,
        REFIID riid,
        void** resourceOut)
    {
        HRESULT hr = g_origCreatePlacedResource(
            device,
            heap,
            heapOffset,
            desc,
            initialState,
            clearValue,
            riid,
            resourceOut
        );

        if (FAILED(hr) || !resourceOut || !*resourceOut || !desc)
            return hr;

        if (desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
        {
            return hr;
        }

        ID3D12Resource* resource = nullptr;

        HRESULT queryResult =
            reinterpret_cast<IUnknown*>(*resourceOut)->QueryInterface(
                IID_PPV_ARGS(&resource)
            );

        if (FAILED(queryResult) || !resource)
            return hr;

        D3D12_HEAP_TYPE heapType = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_CPU_PAGE_PROPERTY cpuPage =
            D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
        D3D12_MEMORY_POOL memoryPool =
            D3D12_MEMORY_POOL_UNKNOWN;

        bool heapFound = false;

        {
            std::lock_guard<std::mutex> lock(g_resourceMutex);

            auto it = g_heaps.find(heap);

            if (it != g_heaps.end())
            {
                const auto& properties = it->second.desc.Properties;

                heapType = properties.Type;
                cpuPage = properties.CPUPageProperty;
                memoryPool = properties.MemoryPoolPreference;

                heapFound = true;
            }
        }

        RegisterResource(
            resource,
            desc,
            heapType,
            cpuPage,
            memoryPool,
            "Placed"
        );

        uint64_t count = ++g_placedResourceCount;

        if (count <= 300)
        {
            Logf(
                "[TerrainCapture] PlacedResource #%llu Heap=%p HeapOffset=%llu HeapFound=%u",
                (unsigned long long)count,
                heap,
                (unsigned long long)heapOffset,
                heapFound ? 1 : 0
            );
        }

        resource->Release();

        return hr;
    }

                                                                   
                                                               
                                                               

    const char* HeapName(const D3D12_HEAP_PROPERTIES& hp)
    {
        switch (hp.Type)
        {
        case D3D12_HEAP_TYPE_DEFAULT:  return "DEFAULT";
        case D3D12_HEAP_TYPE_UPLOAD:   return "UPLOAD";
        case D3D12_HEAP_TYPE_READBACK: return "READBACK";
        case D3D12_HEAP_TYPE_CUSTOM:   return "CUSTOM";
        default: return "?";
        }
    }

    void MirrorUploadCopy(
        ID3D12Resource* dst, UINT64 dstOffset,
        ID3D12Resource* src, UINT64 srcOffset,
        UINT64 numBytes)
    {
        ++g_copyTotal;
        if (!dst || !src || numBytes == 0)
            return;

        D3D12_RESOURCE_DESC dd = dst->GetDesc();
        if (dd.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
            return;

        D3D12_HEAP_PROPERTIES sp{};
        D3D12_HEAP_FLAGS sf{};
        bool hasSrcHeap = SUCCEEDED(src->GetHeapProperties(&sp, &sf));

        bool big = dd.Width >= (16ull << 20);
        if (big)
        {
            uint64_t n = ++g_copyToBig;
            if (n <= 30)
            {
                D3D12_HEAP_PROPERTIES dp{};
                D3D12_HEAP_FLAGS df{};
                bool hasDst = SUCCEEDED(dst->GetHeapProperties(&dp, &df));
                Logf("[TerrainCapture] CopyToBig #%llu dstVA=0x%llX dstW=%llu dstOff=%llu n=%llu "
                    "src=%s cpu=%u pool=%u (hasSrc=%d) dst=%s cpu=%u pool=%u (hasDst=%d)",
                    (unsigned long long)n,
                    (unsigned long long)dst->GetGPUVirtualAddress(),
                    (unsigned long long)dd.Width,
                    (unsigned long long)dstOffset, (unsigned long long)numBytes,
                    HeapName(sp), (unsigned)sp.CPUPageProperty, (unsigned)sp.MemoryPoolPreference, hasSrcHeap ? 1 : 0,
                    HeapName(dp), (unsigned)dp.CPUPageProperty, (unsigned)dp.MemoryPoolPreference, hasDst ? 1 : 0);
            }
        }

                                                                                
        if (!hasSrcHeap)
            return;
        bool cpuReadable =
            sp.Type == D3D12_HEAP_TYPE_UPLOAD ||
            (sp.Type == D3D12_HEAP_TYPE_CUSTOM &&
                sp.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE &&
                sp.MemoryPoolPreference == D3D12_MEMORY_POOL_L0);
        if (!cpuReadable)
            return;

        D3D12_GPU_VIRTUAL_ADDRESS base = dst->GetGPUVirtualAddress();
        if (!base)
            return;

        D3D12_RANGE readRange{ (SIZE_T)srcOffset, (SIZE_T)(srcOffset + numBytes) };
        void* p = nullptr;
        if (FAILED(src->Map(0, &readRange, &p)) || !p)
            return;

        terrain::OnCopy(base, dd.Width, dstOffset,
            static_cast<const uint8_t*>(p) + srcOffset, numBytes);

        D3D12_RANGE writeRange{ 0, 0 };
        src->Unmap(0, &writeRange);

        ++g_copyMirrored;
        g_copyMirroredBytes += numBytes;
    }

    void STDMETHODCALLTYPE HookCopyBufferRegion(
        ID3D12GraphicsCommandList* commandList,
        ID3D12Resource* dst, UINT64 dstOffset,
        ID3D12Resource* src, UINT64 srcOffset,
        UINT64 numBytes)
    {
        MirrorUploadCopy(dst, dstOffset, src, srcOffset, numBytes);
        g_origCopyBufferRegion(commandList, dst, dstOffset, src, srcOffset, numBytes);
    }

    void STDMETHODCALLTYPE HookCopyTextureRegion(
        ID3D12GraphicsCommandList* cl,
        const D3D12_TEXTURE_COPY_LOCATION* dst,
        UINT dx, UINT dy, UINT dz,
        const D3D12_TEXTURE_COPY_LOCATION* src,
        const D3D12_BOX* box)
    {
        g_origCopyTex(cl, dst, dx, dy, dz, src, box);
    }

    HRESULT STDMETHODCALLTYPE HookCreateReservedResource(
        ID3D12Device* device,
        const D3D12_RESOURCE_DESC* desc,
        D3D12_RESOURCE_STATES initialState,
        const D3D12_CLEAR_VALUE* clearValue,
        REFIID riid,
        void** resourceOut)
    {
        HRESULT hr = g_origCreateReservedResource(
            device, desc, initialState, clearValue, riid, resourceOut);

        if (FAILED(hr) || !resourceOut || !*resourceOut || !desc)
            return hr;

        if (desc->Dimension != D3D12_RESOURCE_DIMENSION_BUFFER)
        {
            return hr;
        }

        ID3D12Resource* resource = nullptr;
        if (FAILED(reinterpret_cast<IUnknown*>(*resourceOut)->QueryInterface(
            IID_PPV_ARGS(&resource))) || !resource)
            return hr;

                                                    
        RegisterResource(
            resource, desc,
            static_cast<D3D12_HEAP_TYPE>(0),
            static_cast<D3D12_CPU_PAGE_PROPERTY>(0),
            static_cast<D3D12_MEMORY_POOL>(0),
            "Reserved");

        resource->Release();
        return hr;
    }

    void STDMETHODCALLTYPE HookDrawInstanced(
        ID3D12GraphicsCommandList* cl,
        UINT vertexCount, UINT instanceCount, UINT startVertex, UINT startInstance)
    {
        ++g_drawInstancedCount;
        g_origDrawInstanced(cl, vertexCount, instanceCount, startVertex, startInstance);
    }

    void STDMETHODCALLTYPE HookExecuteIndirect(
        ID3D12GraphicsCommandList* cl,
        ID3D12CommandSignature* sig,
        UINT maxCount,
        ID3D12Resource* argBuf, UINT64 argOffset,
        ID3D12Resource* countBuf, UINT64 countOffset)
    {
        uint64_t n = ++g_indirectCount;
        if (n <= 40)
        {
            D3D12_HEAP_PROPERTIES hp{};
            D3D12_HEAP_FLAGS hf{};
            bool hasHeap = argBuf && SUCCEEDED(argBuf->GetHeapProperties(&hp, &hf));
            Logf("[TerrainCapture] ExecuteIndirect #%llu sig=%p max=%u arg=%p VA=0x%llX off=%llu size=%llu heap=%u cpu=%u pool=%u hasHeap=%d count=%p",
                (unsigned long long)n, sig, maxCount, argBuf,
                (unsigned long long)(argBuf ? argBuf->GetGPUVirtualAddress() : 0),
                (unsigned long long)argOffset,
                (unsigned long long)(argBuf ? argBuf->GetDesc().Width : 0),
                (unsigned)hp.Type, (unsigned)hp.CPUPageProperty,
                (unsigned)hp.MemoryPoolPreference, hasHeap ? 1 : 0, countBuf);
        }
        g_origExecuteIndirect(cl, sig, maxCount, argBuf, argOffset, countBuf, countOffset);
    }
                                                                   
                               
                                                                   

    void STDMETHODCALLTYPE HookExecuteCommandLists(
        ID3D12CommandQueue* queue,
        UINT numCommandLists,
        ID3D12CommandList* const* commandLists)
    {
        uint64_t count = ++g_executeCount;

        if (count <= 10)                                  
        {
            Logf(
                "[TerrainCapture] ExecuteCommandLists #%llu queue=%p count=%u",
                (unsigned long long)count,
                queue,
                numCommandLists
            );

            for (UINT i = 0; i < numCommandLists; ++i)
            {
                ID3D12CommandList* list = commandLists[i];

                if (!list)
                    continue;

                void** vt = *reinterpret_cast<void***>(list);

                Logf(
                    "  CL[%u]=%p vtable=%p",
                    i,
                    list,
                    vt
                );

                Logf(
                    "  CL[%u] DrawIndexed=%p IAIndex=%p IAVertex=%p",
                    i,
                    vt[13],
                    vt[43],
                    vt[44]
                );
            }
        }

        g_origExecuteCommandLists(
            queue,
            numCommandLists,
            commandLists
        );
    }

                                                                   
                              
                                                                   

    void STDMETHODCALLTYPE HookIASetVertexBuffers(
        ID3D12GraphicsCommandList* commandList,
        UINT startSlot,
        UINT numViews,
        const D3D12_VERTEX_BUFFER_VIEW* views)
    {
        uint64_t count = ++g_vertexBufferCallCount;

        if (count <= 40)
        {
            Logf(
                "[TerrainCapture] IASetVertexBuffers #%llu CL=%p StartSlot=%u NumViews=%u",
                (unsigned long long)count,
                commandList,
                startSlot,
                numViews
            );

            if (views)
            {
                for (UINT i = 0; i < numViews; ++i)
                {
                    Logf(
                        "  VB[%u] GPUVA=0x%llX Size=%u Stride=%u",
                        startSlot + i,
                        (unsigned long long)views[i].BufferLocation,
                        views[i].SizeInBytes,
                        views[i].StrideInBytes
                    );
                }
            }
        }

        g_origSetVertexBuffers(
            commandList,
            startSlot,
            numViews,
            views
        );

        if (!commandList)
            return;

        if (startSlot >= D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT)
            return;

        std::lock_guard<std::mutex> lock(g_stateMutex);

        auto& state = g_states[commandList];

        for (UINT i = 0; i < numViews; ++i)
        {
            UINT slot = startSlot + i;

            if (slot >= state.vertexBuffers.size())
                break;

            if (views)
                state.vertexBuffers[slot] = views[i];
            else
                state.vertexBuffers[slot] = {};
        }
    }

                                                                   
                            
                                                                   

    void STDMETHODCALLTYPE HookIASetIndexBuffer(
        ID3D12GraphicsCommandList* commandList,
        const D3D12_INDEX_BUFFER_VIEW* view)
    {
        uint64_t count = ++g_indexBufferCallCount;

        if (count <= 40)
        {
            Logf(
                "[TerrainCapture] IASetIndexBuffer #%llu CL=%p",
                (unsigned long long)count,
                commandList
            );

            if (view)
            {
                Logf(
                    "  IB GPUVA=0x%llX Size=%u Format=%u",
                    (unsigned long long)view->BufferLocation,
                    view->SizeInBytes,
                    (unsigned)view->Format
                );
            }
            else
            {
                Logf("  IB=NULL");
            }
        }

        g_origSetIndexBuffer(commandList, view);

        if (!commandList)
            return;

        std::lock_guard<std::mutex> lock(g_stateMutex);

        auto& state = g_states[commandList];

        if (view)
            state.indexBuffer = *view;
        else
            state.indexBuffer = {};
    }

                                                                   
                            
                                                               
    using SetRoot32_t = void(STDMETHODCALLTYPE*)(
        ID3D12GraphicsCommandList*, UINT, UINT, const void*, UINT);
    using SetRootCbv_t = void(STDMETHODCALLTYPE*)(
        ID3D12GraphicsCommandList*, UINT, D3D12_GPU_VIRTUAL_ADDRESS);
    SetRoot32_t  g_origSetRoot32 = nullptr;
    SetRootCbv_t g_origSetRootCbv = nullptr;

    void STDMETHODCALLTYPE HookSetGraphicsRoot32BitConstants(
        ID3D12GraphicsCommandList* cl, UINT rootIndex, UINT num, const void* data, UINT destOffset)
    {
        g_origSetRoot32(cl, rootIndex, num, data, destOffset);
        if (!cl || !data || rootIndex >= 16 || destOffset + num > 16) return;
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto& st = g_states[cl];
        memcpy(&st.rootConsts[rootIndex][destOffset], data, num * 4);
        if (destOffset + num > st.rootConstCount[rootIndex])
            st.rootConstCount[rootIndex] = (uint8_t)(destOffset + num);
    }

    void STDMETHODCALLTYPE HookSetGraphicsRootCbv(
        ID3D12GraphicsCommandList* cl, UINT rootIndex, D3D12_GPU_VIRTUAL_ADDRESS va)
    {
        g_origSetRootCbv(cl, rootIndex, va);
        if (!cl || rootIndex >= 16) return;
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_states[cl].rootCbv[rootIndex] = va;
    }
    using SetRoot32One_t = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
    using SetRootTable_t = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT, D3D12_GPU_DESCRIPTOR_HANDLE);
    SetRoot32One_t  g_origSetRoot32One = nullptr;
    SetRootTable_t  g_origSetRootTable = nullptr;
    SetRootCbv_t    g_origSetRootSrv = nullptr;                            

    void STDMETHODCALLTYPE HookSetGraphicsRoot32BitConstant(
        ID3D12GraphicsCommandList* cl, UINT rootIndex, UINT value, UINT destOffset)
    {
        g_origSetRoot32One(cl, rootIndex, value, destOffset);
        if (!cl || rootIndex >= 16 || destOffset >= 16) return;
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto& st = g_states[cl];
        st.rootConsts[rootIndex][destOffset] = value;
        if (destOffset + 1 > st.rootConstCount[rootIndex])
            st.rootConstCount[rootIndex] = (uint8_t)(destOffset + 1);
    }

    void STDMETHODCALLTYPE HookSetGraphicsRootTable(
        ID3D12GraphicsCommandList* cl, UINT rootIndex, D3D12_GPU_DESCRIPTOR_HANDLE h)
    {
        g_origSetRootTable(cl, rootIndex, h);
        if (!cl || rootIndex >= 16) return;
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_states[cl].rootTable[rootIndex] = h.ptr;
    }

    void STDMETHODCALLTYPE HookSetGraphicsRootSrv(
        ID3D12GraphicsCommandList* cl, UINT rootIndex, D3D12_GPU_VIRTUAL_ADDRESS va)
    {
        g_origSetRootSrv(cl, rootIndex, va);
        if (!cl || rootIndex >= 16) return;
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_states[cl].rootSrv[rootIndex] = va;
    }
    using OMSetRT_t = void(STDMETHODCALLTYPE*)(
        ID3D12GraphicsCommandList*, UINT, const D3D12_CPU_DESCRIPTOR_HANDLE*, BOOL,
        const D3D12_CPU_DESCRIPTOR_HANDLE*);
    OMSetRT_t g_origOMSetRT = nullptr;
    std::mutex g_rtvMx;
    std::unordered_map<UINT64, ID3D12Resource*> g_rtvRes;                             
    std::unordered_set<ID3D12Resource*> g_bbSet;                                        

    using CreateRTV_t = void(STDMETHODCALLTYPE*)(
        ID3D12Device*, ID3D12Resource*, const D3D12_RENDER_TARGET_VIEW_DESC*,
        D3D12_CPU_DESCRIPTOR_HANDLE);
    CreateRTV_t g_origCreateRTV = nullptr;

    void STDMETHODCALLTYPE HookCreateRenderTargetView(
        ID3D12Device* dev, ID3D12Resource* res, const D3D12_RENDER_TARGET_VIEW_DESC* desc,
        D3D12_CPU_DESCRIPTOR_HANDLE dest)
    {
        g_origCreateRTV(dev, res, desc, dest);
        std::lock_guard<std::mutex> lock(g_rtvMx);
        g_rtvRes[dest.ptr] = res;
    }
    void STDMETHODCALLTYPE HookOMSetRenderTargets(
        ID3D12GraphicsCommandList* cl, UINT num, const D3D12_CPU_DESCRIPTOR_HANDLE* rtvs,
        BOOL single, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv)
    {
        g_origOMSetRT(cl, num, rtvs, single, dsv);
        if (!cl) return;
        const UINT64 r0 = (num && rtvs) ? rtvs[0].ptr : 0;
        bool bb = false;
        {
            std::lock_guard<std::mutex> lock(g_rtvMx);
            auto it = g_rtvRes.find(r0);
            bb = it != g_rtvRes.end() && g_bbSet.count(it->second) != 0;
        }
        std::lock_guard<std::mutex> lock(g_stateMutex);
        auto& st = g_states[cl];
        st.numRtv = num;
        st.rtv0 = r0;
        st.dsv = dsv ? dsv->ptr : 0;
        st.rtBackbuffer = bb;
    }
                                                
    std::mutex g_descMx;
    std::unordered_map<UINT64, ID3D12Resource*> g_descRes;                             
    struct GpuHeap { UINT64 gpu, cpu; UINT inc, num; };
    std::vector<GpuHeap> g_gpuHeaps;

    using CreateSRV_t = void(STDMETHODCALLTYPE*)(ID3D12Device*, ID3D12Resource*,
        const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
    using CopyDescSimple_t = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT,
        D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_CPU_DESCRIPTOR_HANDLE, D3D12_DESCRIPTOR_HEAP_TYPE);
    using CopyDesc_t = void(STDMETHODCALLTYPE*)(ID3D12Device*, UINT,
        const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, UINT,
        const D3D12_CPU_DESCRIPTOR_HANDLE*, const UINT*, D3D12_DESCRIPTOR_HEAP_TYPE);
    using SetHeaps_t = void(STDMETHODCALLTYPE*)(ID3D12GraphicsCommandList*, UINT,
        ID3D12DescriptorHeap* const*);
    CreateSRV_t g_origCreateSRV = nullptr;
    CopyDescSimple_t g_origCopySimple = nullptr;
    CopyDesc_t g_origCopyDesc = nullptr;
    SetHeaps_t g_origSetHeaps = nullptr;

    void STDMETHODCALLTYPE HookCreateSRV(ID3D12Device* dev, ID3D12Resource* res,
        const D3D12_SHADER_RESOURCE_VIEW_DESC* desc, D3D12_CPU_DESCRIPTOR_HANDLE dest)
    {
        g_origCreateSRV(dev, res, desc, dest);
        std::lock_guard<std::mutex> lock(g_descMx);
        g_descRes[dest.ptr] = res;
    }

    void STDMETHODCALLTYPE HookCopySimple(ID3D12Device* dev, UINT n,
        D3D12_CPU_DESCRIPTOR_HANDLE dest, D3D12_CPU_DESCRIPTOR_HANDLE src,
        D3D12_DESCRIPTOR_HEAP_TYPE type)
    {
        g_origCopySimple(dev, n, dest, src, type);
        if (type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) return;
        const UINT inc = dev->GetDescriptorHandleIncrementSize(type);
        std::lock_guard<std::mutex> lock(g_descMx);
        for (UINT i = 0; i < n; ++i)
        {
            auto it = g_descRes.find(src.ptr + (UINT64)i * inc);
            g_descRes[dest.ptr + (UINT64)i * inc] = (it != g_descRes.end()) ? it->second : nullptr;
        }
    }

    void STDMETHODCALLTYPE HookCopyDesc(ID3D12Device* dev, UINT nd,
        const D3D12_CPU_DESCRIPTOR_HANDLE* ds, const UINT* dsz, UINT ns,
        const D3D12_CPU_DESCRIPTOR_HANDLE* ss, const UINT* ssz, D3D12_DESCRIPTOR_HEAP_TYPE type)
    {
        g_origCopyDesc(dev, nd, ds, dsz, ns, ss, ssz, type);
        if (type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV || !ds || !ss) return;
        const UINT inc = dev->GetDescriptorHandleIncrementSize(type);
                                                      
        std::lock_guard<std::mutex> lock(g_descMx);
        UINT si = 0, so = 0;
        for (UINT d = 0; d < nd; ++d)
        {
            const UINT cnt = dsz ? dsz[d] : 1;
            for (UINT k = 0; k < cnt; ++k)
            {
                while (si < ns && so >= (ssz ? ssz[si] : 1)) { ++si; so = 0; }
                if (si >= ns) return;
                auto it = g_descRes.find(ss[si].ptr + (UINT64)so * inc);
                g_descRes[ds[d].ptr + (UINT64)k * inc] = (it != g_descRes.end()) ? it->second : nullptr;
                ++so;
            }
        }
    }

    void STDMETHODCALLTYPE HookSetHeaps(ID3D12GraphicsCommandList* cl, UINT n,
        ID3D12DescriptorHeap* const* heaps)
    {
        g_origSetHeaps(cl, n, heaps);
        for (UINT i = 0; heaps && i < n; ++i)
        {
            ID3D12DescriptorHeap* h = heaps[i];
            if (!h) continue;
            const D3D12_DESCRIPTOR_HEAP_DESC hd = h->GetDesc();
            if (hd.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
                !(hd.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE)) continue;
            ID3D12Device* dev = nullptr;
            if (FAILED(h->GetDevice(IID_PPV_ARGS(&dev))) || !dev) continue;
            GpuHeap g{ h->GetGPUDescriptorHandleForHeapStart().ptr,
                       h->GetCPUDescriptorHandleForHeapStart().ptr,
                       dev->GetDescriptorHandleIncrementSize(hd.Type), hd.NumDescriptors };
            dev->Release();
            std::lock_guard<std::mutex> lock(g_descMx);
            bool have = false;
            for (auto& e : g_gpuHeaps) if (e.gpu == g.gpu) { e = g; have = true; break; }
            if (!have) g_gpuHeaps.push_back(g);
        }
    }

    ID3D12Resource* ResolveGpuDesc(UINT64 gpuHandle)
    {
        std::lock_guard<std::mutex> lock(g_descMx);
        for (const auto& g : g_gpuHeaps)
        {
            if (gpuHandle < g.gpu || gpuHandle >= g.gpu + (UINT64)g.num * g.inc) continue;
            const UINT64 cpu = g.cpu + (gpuHandle - g.gpu);
            auto it = g_descRes.find(cpu);
            return it != g_descRes.end() ? it->second : nullptr;
        }
        return nullptr;
    }
    std::mutex g_uiMx;
    std::vector<UiDraw> g_uiCur, g_uiLast;

    void RecordUiDraw(const CommandListState& st, UINT indexCount, UINT startIndex, INT baseVertex)
    {
        const auto& vb = st.vertexBuffers[0];
        if (!st.rtBackbuffer || vb.StrideInBytes == 28) return;               
        if (!vb.BufferLocation || !st.indexBuffer.BufferLocation) return;

        UiDraw d{};
        d.vbVa = vb.BufferLocation;  d.vbSize = vb.SizeInBytes;  d.stride = vb.StrideInBytes;
        d.ibVa = st.indexBuffer.BufferLocation; d.ibSize = st.indexBuffer.SizeInBytes;
        d.ibFmt = (uint32_t)st.indexBuffer.Format;
        d.indexCount = indexCount; d.startIndex = startIndex; d.baseVertex = baseVertex;
        memcpy(d.rootTable, st.rootTable, sizeof(d.rootTable));

        for (int r = 2; r <= 3; ++r)
        {
            const float* m = nullptr; uint64_t av = 0;
            if (st.rootCbv[r] && CbvPtr(st.rootCbv[r], m, av) && av >= 16)
                memcpy(r == 2 ? d.cbv2 : d.cbv3, m, 64);
        }

                                                                
        TrackedResource rv{}, ri{}; UINT64 vo = 0, io = 0;
        if (!FindTrackedResource(vb.BufferLocation, rv, vo) ||
            !FindTrackedResource(st.indexBuffer.BufferLocation, ri, io)) return;
        d.vbBase = rv.gpuAddress; d.vbOffset = (uint32_t)vo;
        d.ibBase = ri.gpuAddress; d.ibOffset = (uint32_t)io;
        {
            ID3D12Resource* tr = ResolveGpuDesc(d.rootTable[1]);
            d.texRes = (uint64_t)tr;
            static std::atomic<uint32_t> s_tl{ 0 };
            if (s_tl.fetch_add(1) < 40)
            {
                if (tr)
                {
                    const D3D12_RESOURCE_DESC td = tr->GetDesc();
                    Logf("[uitex] root1=0x%llX res=%p %llux%u fmt=%u stride=%u idx=%u",
                        (unsigned long long)d.rootTable[1], tr, (unsigned long long)td.Width,
                        td.Height, (unsigned)td.Format, d.stride, indexCount);
                }
                else
                    Logf("[uitex] root1=0x%llX res=NULL stride=%u", (unsigned long long)d.rootTable[1], d.stride);
            }
        }
        {
            const uint32_t ibB = (d.ibFmt == 57) ? 2 : 4;
            std::vector<uint8_t> idxBuf, vtxBuf; uint32_t verI = 0, verV = 0;
            terrain::ReadWindow(d.ibBase, d.ibOffset + startIndex * ibB,
                indexCount * ibB, 0, idxBuf, verI);
            if (idxBuf.size() < (size_t)indexCount * ibB) return;

            uint32_t maxI = 0;
            for (uint32_t i = 0; i < indexCount; ++i)
            {
                const uint32_t v = (ibB == 2)
                    ? reinterpret_cast<const uint16_t*>(idxBuf.data())[i]
                    : reinterpret_cast<const uint32_t*>(idxBuf.data())[i];
                if (v > maxI) maxI = v;
            }
            if (maxI > 65535) return;              

            const uint32_t vbBytes = (maxI + 1) * d.stride;
            terrain::ReadWindow(d.vbBase, d.vbOffset + (uint32_t)(baseVertex * (int)d.stride),
                vbBytes, 0, vtxBuf, verV);
            if (vtxBuf.size() < vbBytes) return;

            d.vertexCount = maxI + 1;
            d.ib = std::move(idxBuf);
            d.vb = std::move(vtxBuf);
        }
        static std::atomic<uint32_t> s_log{ 0 };
        const uint32_t li = s_log.fetch_add(1);
        if (li < 8)
        {
            std::vector<uint8_t> v, ix; uint32_t ver = 0, ver2 = 0;
            const uint32_t ibBytes = (d.ibFmt == 57) ? 2 : 4;
            const int r1 = terrain::ReadWindow(d.vbBase, d.vbOffset + (uint32_t)(baseVertex * (int)d.stride),
                d.stride * 4, 0, v, ver);
            const int r2 = terrain::ReadWindow(d.ibBase, d.ibOffset + startIndex * ibBytes,
                indexCount * ibBytes, 0, ix, ver2);
            Logf("[ui] #%u idx=%u start=%u stride=%u ibFmt=%u shadowVB=%llu shadowIB=%llu rv=%d vbBytes=%zu ri=%d ibBytes=%zu",
                li, indexCount, startIndex, d.stride, d.ibFmt,
                (unsigned long long)terrain::GetShadowSize(d.vbBase),
                (unsigned long long)terrain::GetShadowSize(d.ibBase),
                r1, v.size(), r2, ix.size());
            if (v.size() >= d.stride * 2)
            {
                const float* f = reinterpret_cast<const float*>(v.data());
                const uint32_t* u = reinterpret_cast<const uint32_t*>(v.data());
                for (uint32_t k = 0; k < 2; ++k)
                {
                    const uint32_t n = d.stride / 4;
                    char b[256]; int o = 0;
                    for (uint32_t j = 0; j < n; ++j)
                        o += snprintf(b + o, sizeof(b) - o, "%g(%08X) ", f[k * n + j], u[k * n + j]);
                    Logf("[ui]   v%u: %s", k, b);
                }
            }
            if (ix.size() >= 12 && ibBytes == 2)
            {
                const uint16_t* p = reinterpret_cast<const uint16_t*>(ix.data());
                Logf("[ui]   idx: %u %u %u %u %u %u", p[0], p[1], p[2], p[3], p[4], p[5]);
            }
        }

        std::lock_guard<std::mutex> lock(g_uiMx);
        g_uiCur.push_back(d);
    }
                                                                     
    void LogRootDiag(ID3D12GraphicsCommandList* cl, UINT indexCount, UINT startIndex, INT baseVertex)
    {
        constexpr uint32_t kDiagMax = 6;                                  
        static std::atomic<uint32_t> s_n{ kDiagMax };                    
        static std::atomic<uint32_t> s_lastSf{ 0 };
        static bool s_prevF5 = false;
        bool f5 = (GetAsyncKeyState(VK_F5) & 0x8000) != 0;
        if (f5 && !s_prevF5) s_n = 0;                            
        s_prevF5 = f5;

        const uint32_t sf = terrain::g_strideFilter.load();
        if (s_lastSf.exchange(sf) != sf) s_n = kDiagMax;                           
        if (s_n.load() >= kDiagMax) return;

        CommandListState st;
        {
            std::lock_guard<std::mutex> lock(g_stateMutex);
            auto it = g_states.find(cl);
            if (it == g_states.end()) return;
            st = it->second;
        }
                                                                               
        if (sf ? (st.vertexBuffers[0].StrideInBytes != sf) : (indexCount < 300)) return;
        const uint32_t n = ++s_n;
        Logf("[RootDiag] #%u idx=%u start=%u base=%d vb0=0x%llX stride=%u ib=0x%llX",
            n, indexCount, startIndex, baseVertex,
            (unsigned long long)st.vertexBuffers[0].BufferLocation, st.vertexBuffers[0].StrideInBytes,
            (unsigned long long)st.indexBuffer.BufferLocation);

        for (UINT r = 0; r < 16; ++r)
        {
            if (st.rootConstCount[r])
            {
                char buf[640]; int o = 0;
                for (uint32_t i = 0; i < st.rootConstCount[r] && o < 600; ++i)
                {
                    float f; memcpy(&f, &st.rootConsts[r][i], 4);
                    o += snprintf(buf + o, sizeof(buf) - o, "%08X(%g) ", st.rootConsts[r][i], f);
                }
                Logf("[RootDiag]   root%u consts[%u]: %s", r, (unsigned)st.rootConstCount[r], buf);
            }
            if (st.rootCbv[r])
            {
                TrackedResource res{};
                UINT64 off = 0;
                if (FindTrackedResource(st.rootCbv[r], res, off))
                {
                    char buf[640] = ""; int o = 0;
                    if (res.cpuPtr && off + 64 <= res.size)
                        for (int i = 0; i < 16; ++i)
                        {
                            float f; memcpy(&f, res.cpuPtr + off + i * 4, 4);
                            o += snprintf(buf + o, sizeof(buf) - o, "%g ", f);
                        }
                    Logf("[RootDiag]   root%u CBV va=0x%llX base=0x%llX off=%llu size=%llu cpu=%d: %s",
                        r, (unsigned long long)st.rootCbv[r], (unsigned long long)res.gpuAddress,
                        (unsigned long long)off, (unsigned long long)res.size, res.cpuPtr ? 1 : 0, buf);

                                                                                
                    if (n <= 6 && (r == 2 || r == 3) && res.cpuPtr)
                    {
                        const size_t avail = (size_t)(res.size - off) / 4;
                        const size_t cnt = avail < 256 ? avail : 256;
                        for (size_t i = 0; i < cnt; i += 8)
                        {
                            char b[256]; int o2 = 0;
                            for (size_t k = i; k < i + 8 && k < cnt; ++k)
                            {
                                float f; memcpy(&f, res.cpuPtr + off + k * 4, 4);
                                o2 += snprintf(b + o2, sizeof(b) - o2, "%g ", f);
                            }
                            Logf("[CbvFull] #%u root%u +%zu: %s", n, r, i, b);
                        }
                    }
                }
                else
                    Logf("[RootDiag]   root%u CBV va=0x%llX (resource NOT FOUND)", r, (unsigned long long)st.rootCbv[r]);
            }
            if (st.rootSrv[r])
                Logf("[RootDiag]   root%u SRV va=0x%llX", r, (unsigned long long)st.rootSrv[r]);
            if (st.rootTable[r])
                Logf("[RootDiag]   root%u TABLE h=0x%llX", r, (unsigned long long)st.rootTable[r]);
        }
    }

                                                                   
                                
                                                                   

    void STDMETHODCALLTYPE HookDrawIndexedInstanced(
        ID3D12GraphicsCommandList* cl, UINT indexCount, UINT instanceCount,
        UINT startIndex, INT baseVertex, UINT startInstance)
    {
        ++g_drawCallCount;
        if (terrain::g_capturing.load(std::memory_order_relaxed))
        {
            D3D12_VERTEX_BUFFER_VIEW vb{};
            D3D12_INDEX_BUFFER_VIEW ib{};
            D3D12_GPU_VIRTUAL_ADDRESS cbv[16] = {};
            {
                std::lock_guard<std::mutex> lock(g_stateMutex);
                auto it = g_states.find(cl);
                if (it != g_states.end())
                {
                    vb = it->second.vertexBuffers[0];
                    ib = it->second.indexBuffer;
                    memcpy(cbv, it->second.rootCbv, sizeof(cbv));
                }
            }
            const uint32_t sf = terrain::g_strideFilter.load();
            float org[3] = {};
            if (vb.BufferLocation && ib.BufferLocation && vb.StrideInBytes == sf &&
                ExtractChunkOrigin(cbv, org))
            {
                terrain::OnDraw(vb.BufferLocation, vb.SizeInBytes, vb.StrideInBytes,
                    ib.BufferLocation, ib.SizeInBytes, (uint32_t)ib.Format,
                    indexCount, startIndex, baseVertex, org);
            }
        }
        g_origDrawIndexed(cl, indexCount, instanceCount, startIndex, baseVertex, startInstance);
    }

                                                                   
                   
                                                                   

    bool CreateAndEnableHook(
        void* target,
        void* detour,
        void** original,
        const char* name)
    {
        if (!target)
        {
            Logf(
                "[TerrainCapture] Null target: %s",
                name
            );

            return false;
        }

        MH_STATUS status = MH_CreateHook(
            target,
            detour,
            original
        );

        if (status != MH_OK)
        {
            Logf(
                "[TerrainCapture] CreateHook failed: %s (%d)",
                name,
                (int)status
            );

            return false;
        }

        status = MH_EnableHook(target);

        if (status != MH_OK)
        {
            Logf(
                "[TerrainCapture] EnableHook failed: %s (%d)",
                name,
                (int)status
            );

            return false;
        }

        Logf(
            "[TerrainCapture] Hook installed: %s target=%p",
            name,
            target
        );

        return true;
    }
}

                                                                   
          
                                                                   

bool TerrainCaptureInstall()
{
    Logf("[TerrainCapture] Initializing D3D12 hooks");

    MH_STATUS mhs = MH_Initialize();
    if (mhs != MH_OK && mhs != MH_ERROR_ALREADY_INITIALIZED)
    {
        Logf("[TerrainCapture] MH_Initialize failed %d", (int)mhs);
        return false;
    }

    ID3D12Device* device = nullptr;

    HRESULT hr = D3D12CreateDevice(
        nullptr,
        D3D_FEATURE_LEVEL_11_0,
        IID_PPV_ARGS(&device)
    );

    if (FAILED(hr))
    {
        Logf(
            "[TerrainCapture] D3D12CreateDevice failed: 0x%08lX",
            (unsigned long)hr
        );

        return false;
    }

    bool ok = true;

    void** deviceVtable =
        *reinterpret_cast<void***>(device);

                                 
                                   
                      
                                

    ok &= CreateAndEnableHook(
        deviceVtable[27],
        &HookCreateCommittedResource,
        reinterpret_cast<void**>(&g_origCreateCommittedResource),
        "CreateCommittedResource"
    );

    ok &= CreateAndEnableHook(
        deviceVtable[28],
        &HookCreateHeap,
        reinterpret_cast<void**>(&g_origCreateHeap),
        "CreateHeap"
    );

    ok &= CreateAndEnableHook(
        deviceVtable[29],
        &HookCreatePlacedResource,
        reinterpret_cast<void**>(&g_origCreatePlacedResource),
        "CreatePlacedResource"
    );
    ok &= CreateAndEnableHook(
        deviceVtable[30],
        &HookCreateReservedResource,
        reinterpret_cast<void**>(&g_origCreateReservedResource),
        "CreateReservedResource"
    );
                                                                 
                                                                                
                                                              
                                                                      
                                                                
                                                                                
                                                                       
                                     
                                                                       

    D3D12_COMMAND_QUEUE_DESC queueDesc{};

    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    queueDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.NodeMask = 0;

    ID3D12CommandQueue* queue = nullptr;

    hr = device->CreateCommandQueue(
        &queueDesc,
        IID_PPV_ARGS(&queue)
    );

    if (FAILED(hr))
    {
        Logf("[TerrainCapture] CreateCommandQueue failed");

        device->Release();
        return false;
    }

    void** queueVtable =
        *reinterpret_cast<void***>(queue);

                                                                                
    (void)queueVtable;

                                                                   
                                
                                                                   

    ID3D12CommandAllocator* allocator = nullptr;

    hr = device->CreateCommandAllocator(
        D3D12_COMMAND_LIST_TYPE_DIRECT,
        IID_PPV_ARGS(&allocator)
    );

    if (FAILED(hr))
    {
        Logf("[TerrainCapture] CreateCommandAllocator failed");

        queue->Release();
        device->Release();

        return false;
    }

    ID3D12GraphicsCommandList* commandList = nullptr;

    hr = device->CreateCommandList(
        0,
        D3D12_COMMAND_LIST_TYPE_DIRECT,
        allocator,
        nullptr,
        IID_PPV_ARGS(&commandList)
    );

    if (FAILED(hr))
    {
        Logf("[TerrainCapture] CreateCommandList failed");

        allocator->Release();
        queue->Release();
        device->Release();

        return false;
    }

    void** vtable =
        *reinterpret_cast<void***>(commandList);

    constexpr size_t kDrawIndexedSlot = 13;
    constexpr size_t kIASetIndexBufferSlot = 43;
    constexpr size_t kIASetVertexBuffersSlot = 44;
    constexpr size_t kCopyBufferRegionSlot = 15;               

    Logf(
        "[TerrainCapture] Dummy CommandList=%p vtable=%p",
        commandList,
        vtable
    );

    ok &= CreateAndEnableHook(
        vtable[kIASetVertexBuffersSlot],
        &HookIASetVertexBuffers,
        reinterpret_cast<void**>(&g_origSetVertexBuffers),
        "IASetVertexBuffers"
    );

            
    ok &= CreateAndEnableHook(
        vtable[kCopyBufferRegionSlot],
        &HookCopyBufferRegion,
        reinterpret_cast<void**>(&g_origCopyBufferRegion),
        "CopyBufferRegion"
    );

    ok &= CreateAndEnableHook(
        vtable[16],
        &HookCopyTextureRegion,
        reinterpret_cast<void**>(&g_origCopyTex),
        "CopyTextureRegion"
    );
    ok &= CreateAndEnableHook(
        vtable[kIASetIndexBufferSlot],
        &HookIASetIndexBuffer,
        reinterpret_cast<void**>(&g_origSetIndexBuffer),
        "IASetIndexBuffer");

    ok &= CreateAndEnableHook(
        vtable[38],
        &HookSetGraphicsRootCbv,
        reinterpret_cast<void**>(&g_origSetRootCbv),
        "SetGraphicsRootConstantBufferView");

    ok &= CreateAndEnableHook(
        vtable[kDrawIndexedSlot],
        &HookDrawIndexedInstanced,
        reinterpret_cast<void**>(&g_origDrawIndexed),
        "DrawIndexedInstanced");

    commandList->Release();
    allocator->Release();
    queue->Release();
    device->Release();

    Logf(
        "[TerrainCapture] Initialization %s",
        ok ? "successful" : "failed"
    );

    return ok;
}

                                                                   
            
                                                                   

void TerrainCaptureUninstall()
{
    MH_DisableHook(MH_ALL_HOOKS);
    terrain::Clear();                   

    {
        std::lock_guard<std::mutex> lock(g_stateMutex);
        g_states.clear();
    }

    {
        std::lock_guard<std::mutex> lock(g_resourceMutex);
        g_resources.clear();
        g_heaps.clear();
    }

    Logf("[TerrainCapture] Uninstalled");
}

void TerrainCaptureLogStats()
{
    static uint64_t lastDraw = 0, lastInst = 0, lastInd = 0, lastCopy = 0, lastMir = 0, lastBytes = 0;
    uint64_t d = g_drawCallCount.load();
    uint64_t i = g_drawInstancedCount.load();
    uint64_t e = g_indirectCount.load();
    uint64_t c = g_copyTotal.load();
    uint64_t m = g_copyMirrored.load();
    uint64_t b = g_copyMirroredBytes.load();
    Logf("[TerrainCapture] per-sec drawIndexed=%llu drawInstanced=%llu executeIndirect=%llu copies=%llu mirrored=%llu mirroredKB=%llu",
        (unsigned long long)(d - lastDraw),
        (unsigned long long)(i - lastInst),
        (unsigned long long)(e - lastInd),
        (unsigned long long)(c - lastCopy),
        (unsigned long long)(m - lastMir),
        (unsigned long long)((b - lastBytes) >> 10));
    lastDraw = d; lastInst = i; lastInd = e; lastCopy = c; lastMir = m; lastBytes = b;

    

}
void TerrainCaptureSetBackbuffers(IDXGISwapChain* sc)
{
    DXGI_SWAP_CHAIN_DESC d{};
    if (!sc || FAILED(sc->GetDesc(&d))) return;
    std::lock_guard<std::mutex> lock(g_rtvMx);
    g_bbSet.clear();
    for (UINT i = 0; i < d.BufferCount; ++i)
    {
        ID3D12Resource* r = nullptr;
        if (SUCCEEDED(sc->GetBuffer(i, IID_PPV_ARGS(&r))) && r)
        {
            g_bbSet.insert(r);
            r->Release();                           
        }
    }
}
void TerrainCaptureUiEndFrame()
{
    std::lock_guard<std::mutex> lock(g_uiMx);
    g_uiLast.swap(g_uiCur);
    g_uiCur.clear();
}

void TerrainCaptureSnapshotUi(std::vector<UiDraw>& out)
{
    std::lock_guard<std::mutex> lock(g_uiMx);
    out = g_uiLast;
}