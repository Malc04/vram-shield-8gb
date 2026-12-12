// Isolated translation unit using CINTERFACE so that:
// 1) Every D3D12 COM vtable slot index is computed at compile time via offsetof(ID3D12*Vtbl, Method).
// 2) _WIN32 x64 COM struct-by-value ABI (hidden D3D12_RESOURCE_ALLOCATION_INFO* RetVal in RDX)
//    is strictly enforced by the C++ compiler via decltype(ID3D12Device*Vtbl::GetResourceAllocationInfo*).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#define CINTERFACE
#define COBJMACROS
#include <Windows.h>
#include <d3d12.h>
#include <initguid.h>

#include "core/d3d12_vtable.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <vector>

namespace vram_shield {

namespace {

// Exact compile-time vtable indices from Windows SDK d3d12.h
constexpr size_t kSlot_Device_CreateCommittedResource     = offsetof(ID3D12DeviceVtbl, CreateCommittedResource) / sizeof(void*);
constexpr size_t kSlot_Device_GetResourceAllocationInfo   = offsetof(ID3D12DeviceVtbl, GetResourceAllocationInfo) / sizeof(void*);
constexpr size_t kSlot_Device_CreateHeap                  = offsetof(ID3D12DeviceVtbl, CreateHeap) / sizeof(void*);
constexpr size_t kSlot_Device_CreatePlacedResource        = offsetof(ID3D12DeviceVtbl, CreatePlacedResource) / sizeof(void*);
constexpr size_t kSlot_Device4_CreateCommittedResource1   = offsetof(ID3D12Device4Vtbl, CreateCommittedResource1) / sizeof(void*);
constexpr size_t kSlot_Device4_CreateHeap1                = offsetof(ID3D12Device4Vtbl, CreateHeap1) / sizeof(void*);
constexpr size_t kSlot_Device4_GetResourceAllocationInfo1 = offsetof(ID3D12Device4Vtbl, GetResourceAllocationInfo1) / sizeof(void*);
constexpr size_t kSlot_Device8_GetResourceAllocationInfo2 = offsetof(ID3D12Device8Vtbl, GetResourceAllocationInfo2) / sizeof(void*);
constexpr size_t kSlot_Device8_CreateCommittedResource2   = offsetof(ID3D12Device8Vtbl, CreateCommittedResource2) / sizeof(void*);
constexpr size_t kSlot_Device8_CreatePlacedResource1      = offsetof(ID3D12Device8Vtbl, CreatePlacedResource1) / sizeof(void*);
constexpr size_t kSlot_Device10_CreateCommittedResource3  = offsetof(ID3D12Device10Vtbl, CreateCommittedResource3) / sizeof(void*);
constexpr size_t kSlot_Device10_CreatePlacedResource2     = offsetof(ID3D12Device10Vtbl, CreatePlacedResource2) / sizeof(void*);
constexpr size_t kSlot_Device12_GetResourceAllocationInfo3= offsetof(ID3D12Device12Vtbl, GetResourceAllocationInfo3) / sizeof(void*);

constexpr size_t kSlot_CmdList_CopyTextureRegion          = offsetof(ID3D12GraphicsCommandListVtbl, CopyTextureRegion) / sizeof(void*);
constexpr size_t kSlot_CmdList_DiscardResource            = offsetof(ID3D12GraphicsCommandListVtbl, DiscardResource) / sizeof(void*);
constexpr size_t kSlot_CmdList_ResourceBarrier            = offsetof(ID3D12GraphicsCommandListVtbl, ResourceBarrier) / sizeof(void*);
constexpr size_t kSlot_CmdList7_Barrier                   = offsetof(ID3D12GraphicsCommandList7Vtbl, Barrier) / sizeof(void*);

// Exact C-ABI function pointer types extracted directly from SDK Vtbl structs
using PFN_CreateCommittedResource     = decltype(ID3D12DeviceVtbl::CreateCommittedResource);
using PFN_GetResourceAllocationInfo   = decltype(ID3D12DeviceVtbl::GetResourceAllocationInfo);
using PFN_CreateHeap                  = decltype(ID3D12DeviceVtbl::CreateHeap);
using PFN_CreatePlacedResource        = decltype(ID3D12DeviceVtbl::CreatePlacedResource);
using PFN_CreateCommittedResource1    = decltype(ID3D12Device4Vtbl::CreateCommittedResource1);
using PFN_CreateHeap1                 = decltype(ID3D12Device4Vtbl::CreateHeap1);
using PFN_GetResourceAllocationInfo1  = decltype(ID3D12Device4Vtbl::GetResourceAllocationInfo1);
using PFN_GetResourceAllocationInfo2  = decltype(ID3D12Device8Vtbl::GetResourceAllocationInfo2);
using PFN_CreateCommittedResource2    = decltype(ID3D12Device8Vtbl::CreateCommittedResource2);
using PFN_CreatePlacedResource1       = decltype(ID3D12Device8Vtbl::CreatePlacedResource1);
using PFN_CreateCommittedResource3    = decltype(ID3D12Device10Vtbl::CreateCommittedResource3);
using PFN_CreatePlacedResource2       = decltype(ID3D12Device10Vtbl::CreatePlacedResource2);
using PFN_GetResourceAllocationInfo3  = decltype(ID3D12Device12Vtbl::GetResourceAllocationInfo3);

using PFN_CopyTextureRegion           = decltype(ID3D12GraphicsCommandListVtbl::CopyTextureRegion);
using PFN_DiscardResource             = decltype(ID3D12GraphicsCommandListVtbl::DiscardResource);
using PFN_ResourceBarrier             = decltype(ID3D12GraphicsCommandListVtbl::ResourceBarrier);
using PFN_EnhancedBarrier             = decltype(ID3D12GraphicsCommandList7Vtbl::Barrier);

struct DeviceVTableEntry {
    void** vtable = nullptr;
    PFN_CreateCommittedResource     orig_create_committed = nullptr;
    PFN_GetResourceAllocationInfo   orig_alloc_info = nullptr;
    PFN_CreateHeap                  orig_create_heap = nullptr;
    PFN_CreatePlacedResource        orig_create_placed = nullptr;
    PFN_CreateCommittedResource1    orig_create_committed1 = nullptr;
    PFN_CreateHeap1                 orig_create_heap1 = nullptr;
    PFN_GetResourceAllocationInfo1  orig_alloc_info1 = nullptr;
    PFN_GetResourceAllocationInfo2  orig_alloc_info2 = nullptr;
    PFN_CreateCommittedResource2    orig_create_committed2 = nullptr;
    PFN_CreatePlacedResource1       orig_create_placed1 = nullptr;
    PFN_CreateCommittedResource3    orig_create_committed3 = nullptr;
    PFN_CreatePlacedResource2       orig_create_placed2 = nullptr;
    PFN_GetResourceAllocationInfo3  orig_alloc_info3 = nullptr;
};

struct CmdListVTableEntry {
    void** vtable = nullptr;
    PFN_CopyTextureRegion orig_copy_texture_region = nullptr;
    PFN_DiscardResource orig_discard_resource = nullptr;
    PFN_ResourceBarrier orig_resource_barrier = nullptr;
    PFN_EnhancedBarrier orig_enhanced_barrier = nullptr;
};

constexpr size_t kMaxDeviceVTables = 8;
constexpr size_t kMaxCmdListVTables = 16;
constexpr size_t kMaxRegisteredContexts = 8;

struct RegisteredContextEntry {
    std::atomic<bool> active{false};
    ID3D12Device* device = nullptr;
    NativeD3D12HookCallbacks cb{};
};

std::mutex g_hook_mutex;
std::array<DeviceVTableEntry, kMaxDeviceVTables> g_dev_vtables{};
std::atomic<uint32_t> g_dev_vtable_count{0};

std::array<CmdListVTableEntry, kMaxCmdListVTables> g_cmd_vtables{};
std::atomic<uint32_t> g_cmd_vtable_count{0};

std::array<RegisteredContextEntry, kMaxRegisteredContexts> g_contexts{};

bool patch_vtable_slot(void** vtable, size_t slot, void* new_fn, void** out_orig) {
    if (vtable == nullptr || new_fn == nullptr) {
        return false;
    }
    void* current = vtable[slot];
    if (current == new_fn) {
        return true; // Already patched with our hook
    }
    if (out_orig != nullptr) {
        *out_orig = current;
    }
    DWORD old_protect = 0;
    if (!VirtualProtect(&vtable[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_protect)) {
        return false;
    }
    InterlockedExchangePointer(&vtable[slot], new_fn);
    DWORD unused = 0;
    VirtualProtect(&vtable[slot], sizeof(void*), old_protect, &unused);
    return true;
}

void restore_vtable_slot(void** vtable, size_t slot, void* orig_fn) {
    if (vtable == nullptr || orig_fn == nullptr) {
        return;
    }
    DWORD old_protect = 0;
    if (VirtualProtect(&vtable[slot], sizeof(void*), PAGE_EXECUTE_READWRITE, &old_protect)) {
        InterlockedExchangePointer(&vtable[slot], orig_fn);
        DWORD unused = 0;
        VirtualProtect(&vtable[slot], sizeof(void*), old_protect, &unused);
    }
}

const DeviceVTableEntry* find_dev_entry_lockfree(void* iface_ptr) noexcept {
    void** vt = *reinterpret_cast<void***>(iface_ptr);
    const uint32_t n = g_dev_vtable_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i) {
        if (g_dev_vtables[i].vtable == vt) {
            return &g_dev_vtables[i];
        }
    }
    return (n > 0u) ? &g_dev_vtables[0] : nullptr;
}

const CmdListVTableEntry* find_cmd_entry_lockfree(void* iface_ptr) noexcept {
    void** vt = *reinterpret_cast<void***>(iface_ptr);
    const uint32_t n = g_cmd_vtable_count.load(std::memory_order_acquire);
    for (uint32_t i = 0; i < n; ++i) {
        if (g_cmd_vtables[i].vtable == vt) {
            return &g_cmd_vtables[i];
        }
    }
    return (n > 0u) ? &g_cmd_vtables[0] : nullptr;
}

bool is_resource_iid(REFIID riid) noexcept {
    return IsEqualIID(riid, IID_ID3D12Resource) ||
           IsEqualIID(riid, IID_ID3D12Resource1) ||
           IsEqualIID(riid, IID_ID3D12Resource2);
}

bool is_heap_iid(REFIID riid) noexcept {
    return IsEqualIID(riid, IID_ID3D12Heap) ||
           IsEqualIID(riid, IID_ID3D12Heap1);
}

const NativeD3D12HookCallbacks* find_callbacks_for_device(void* dev_iface) noexcept {
    const NativeD3D12HookCallbacks* fallback = nullptr;
    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        if (g_contexts[i].active.load(std::memory_order_acquire)) {
            if (g_contexts[i].device == dev_iface) {
                return &g_contexts[i].cb;
            }
            fallback = &g_contexts[i].cb;
        }
    }
    return fallback;
}

const NativeD3D12HookCallbacks* find_active_trimmed_callbacks() noexcept {
    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        if (g_contexts[i].active.load(std::memory_order_acquire)) {
            const auto& cb = g_contexts[i].cb;
            if (cb.has_active_trimmed_textures && cb.has_active_trimmed_textures(cb.user_data)) {
                return &cb;
            }
        }
    }
    return nullptr;
}

// -----------------------------------------------------------------------------
// Phase 4: DX12 Tight Alignment Eligibility & Fallback Helpers
// -----------------------------------------------------------------------------

template <typename TD3D12Desc>
bool is_tight_alignment_eligible_desc(
    const TD3D12Desc& d,
    bool is_rt_as_state,
    uint64_t& out_est_saved) noexcept
{
    out_est_saved = 0;
    if (d.Alignment != 0 || is_rt_as_state) {
        return false;
    }

    constexpr D3D12_RESOURCE_FLAGS kForbiddenFlags = static_cast<D3D12_RESOURCE_FLAGS>(
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
        D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
        D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS |
        D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER |
        D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE |
        kD3D12ResourceFlagUseTightAlignment);

    if ((d.Flags & kForbiddenFlags) != 0) {
        return false;
    }

    if (d.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
        d.Width > 0 &&
        d.Width <= 65536 &&
        d.Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR)
    {
        const uint64_t aligned_4k = (static_cast<uint64_t>(d.Width) + 4095ull) & ~4095ull;
        out_est_saved = (aligned_4k < 65536ull) ? (65536ull - aligned_4k) : 0ull;
        return true;
    }

    if (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        d.SampleDesc.Count == 1 &&
        d.Width > 0 && d.Width <= 256 &&
        d.Height > 0 && d.Height <= 256 &&
        d.MipLevels >= 1 &&
        d.DepthOrArraySize == 1 &&
        d.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN)
    {
        const uint64_t raw_bytes = static_cast<uint64_t>(d.Width) * static_cast<uint64_t>(d.Height) * 4ull;
        const uint64_t aligned_4k = std::min<uint64_t>(65536ull, (raw_bytes + 4095ull) & ~4095ull);
        out_est_saved = (aligned_4k < 65536ull) ? (65536ull - aligned_4k) : 0ull;
        return true;
    }

    return false;
}

// -----------------------------------------------------------------------------
// Hook Implementations: ID3D12Device* Committed, Heap & Placed Tracking (Phase 2 & 4)
// -----------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE Hook_CreateCommittedResource(
    ID3D12Device* This,
    const D3D12_HEAP_PROPERTIES* pHeapProperties,
    D3D12_HEAP_FLAGS HeapFlags,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialResourceState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    REFIID riidResource,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const auto* cb = find_callbacks_for_device(This);

    HRESULT hr = E_FAIL;
    uint64_t est_saved = 0;
    const bool is_rt_as = (InitialResourceState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    if (cb != nullptr &&
        cb->is_tight_alignment_active &&
        cb->is_tight_alignment_active(cb->user_data) &&
        pDesc != nullptr &&
        is_tight_alignment_eligible_desc(*pDesc, is_rt_as, est_saved))
    {
        D3D12_RESOURCE_DESC tight_desc = *pDesc;
        tight_desc.Flags |= kD3D12ResourceFlagUseTightAlignment;
        hr = entry->orig_create_committed(
            This, pHeapProperties, HeapFlags, &tight_desc, InitialResourceState, pOptimizedClearValue, riidResource, ppvResource);
        if (SUCCEEDED(hr)) {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, true, est_saved);
            }
        } else {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, false, 0);
            }
            hr = entry->orig_create_committed(
                This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, riidResource, ppvResource);
        }
    } else {
        hr = entry->orig_create_committed(
            This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, riidResource, ppvResource);
    }

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeapProperties != nullptr && is_resource_iid(riidResource)) {
        if (cb != nullptr && cb->on_committed_resource_created) {
            cb->on_committed_resource_created(
                cb->user_data, This, pHeapProperties, HeapFlags, static_cast<ID3D12Resource*>(*ppvResource));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateCommittedResource1(
    ID3D12Device4* This,
    const D3D12_HEAP_PROPERTIES* pHeapProperties,
    D3D12_HEAP_FLAGS HeapFlags,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialResourceState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    ID3D12ProtectedResourceSession* pProtectedSession,
    REFIID riidResource,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const auto* cb = find_callbacks_for_device(This);

    HRESULT hr = E_FAIL;
    uint64_t est_saved = 0;
    const bool is_rt_as = (InitialResourceState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    if (cb != nullptr &&
        cb->is_tight_alignment_active &&
        cb->is_tight_alignment_active(cb->user_data) &&
        pDesc != nullptr &&
        is_tight_alignment_eligible_desc(*pDesc, is_rt_as, est_saved))
    {
        D3D12_RESOURCE_DESC tight_desc = *pDesc;
        tight_desc.Flags |= kD3D12ResourceFlagUseTightAlignment;
        hr = entry->orig_create_committed1(
            This, pHeapProperties, HeapFlags, &tight_desc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
        if (SUCCEEDED(hr)) {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, true, est_saved);
            }
        } else {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, false, 0);
            }
            hr = entry->orig_create_committed1(
                This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
        }
    } else {
        hr = entry->orig_create_committed1(
            This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
    }

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeapProperties != nullptr && is_resource_iid(riidResource)) {
        if (cb != nullptr && cb->on_committed_resource_created) {
            cb->on_committed_resource_created(
                cb->user_data, reinterpret_cast<ID3D12Device*>(This), pHeapProperties, HeapFlags, static_cast<ID3D12Resource*>(*ppvResource));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateCommittedResource2(
    ID3D12Device8* This,
    const D3D12_HEAP_PROPERTIES* pHeapProperties,
    D3D12_HEAP_FLAGS HeapFlags,
    const D3D12_RESOURCE_DESC1* pDesc,
    D3D12_RESOURCE_STATES InitialResourceState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    ID3D12ProtectedResourceSession* pProtectedSession,
    REFIID riidResource,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const auto* cb = find_callbacks_for_device(This);

    HRESULT hr = E_FAIL;
    uint64_t est_saved = 0;
    const bool is_rt_as = (InitialResourceState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
    if (cb != nullptr &&
        cb->is_tight_alignment_active &&
        cb->is_tight_alignment_active(cb->user_data) &&
        pDesc != nullptr &&
        is_tight_alignment_eligible_desc(*pDesc, is_rt_as, est_saved))
    {
        D3D12_RESOURCE_DESC1 tight_desc = *pDesc;
        tight_desc.Flags |= kD3D12ResourceFlagUseTightAlignment;
        hr = entry->orig_create_committed2(
            This, pHeapProperties, HeapFlags, &tight_desc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
        if (SUCCEEDED(hr)) {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, true, est_saved);
            }
        } else {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, false, 0);
            }
            hr = entry->orig_create_committed2(
                This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
        }
    } else {
        hr = entry->orig_create_committed2(
            This, pHeapProperties, HeapFlags, pDesc, InitialResourceState, pOptimizedClearValue, pProtectedSession, riidResource, ppvResource);
    }

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeapProperties != nullptr && is_resource_iid(riidResource)) {
        if (cb != nullptr && cb->on_committed_resource_created) {
            cb->on_committed_resource_created(
                cb->user_data, reinterpret_cast<ID3D12Device*>(This), pHeapProperties, HeapFlags, static_cast<ID3D12Resource*>(*ppvResource));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateCommittedResource3(
    ID3D12Device10* This,
    const D3D12_HEAP_PROPERTIES* pHeapProperties,
    D3D12_HEAP_FLAGS HeapFlags,
    const D3D12_RESOURCE_DESC1* pDesc,
    D3D12_BARRIER_LAYOUT InitialLayout,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    ID3D12ProtectedResourceSession* pProtectedSession,
    UINT32 NumCastableFormats,
    const DXGI_FORMAT* pCastableFormats,
    REFIID riidResource,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const auto* cb = find_callbacks_for_device(This);

    HRESULT hr = E_FAIL;
    uint64_t est_saved = 0;
    if (cb != nullptr &&
        cb->is_tight_alignment_active &&
        cb->is_tight_alignment_active(cb->user_data) &&
        pDesc != nullptr &&
        is_tight_alignment_eligible_desc(*pDesc, false, est_saved))
    {
        D3D12_RESOURCE_DESC1 tight_desc = *pDesc;
        tight_desc.Flags |= kD3D12ResourceFlagUseTightAlignment;
        hr = entry->orig_create_committed3(
            This, pHeapProperties, HeapFlags, &tight_desc, InitialLayout, pOptimizedClearValue,
            pProtectedSession, NumCastableFormats, pCastableFormats, riidResource, ppvResource);
        if (SUCCEEDED(hr)) {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, true, est_saved);
            }
        } else {
            if (cb->on_tight_alignment_result) {
                cb->on_tight_alignment_result(cb->user_data, false, 0);
            }
            hr = entry->orig_create_committed3(
                This, pHeapProperties, HeapFlags, pDesc, InitialLayout, pOptimizedClearValue,
                pProtectedSession, NumCastableFormats, pCastableFormats, riidResource, ppvResource);
        }
    } else {
        hr = entry->orig_create_committed3(
            This, pHeapProperties, HeapFlags, pDesc, InitialLayout, pOptimizedClearValue,
            pProtectedSession, NumCastableFormats, pCastableFormats, riidResource, ppvResource);
    }

    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeapProperties != nullptr && is_resource_iid(riidResource)) {
        if (cb != nullptr && cb->on_committed_resource_created) {
            cb->on_committed_resource_created(
                cb->user_data, reinterpret_cast<ID3D12Device*>(This), pHeapProperties, HeapFlags, static_cast<ID3D12Resource*>(*ppvResource));
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateHeap(
    ID3D12Device* This,
    const D3D12_HEAP_DESC* pDesc,
    REFIID riid,
    void** ppvHeap)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const HRESULT hr = entry->orig_create_heap(This, pDesc, riid, ppvHeap);
    if (SUCCEEDED(hr) && ppvHeap != nullptr && *ppvHeap != nullptr && pDesc != nullptr && is_heap_iid(riid)) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_placed_heap_hooks_active && cb->is_placed_heap_hooks_active(cb->user_data) && cb->on_heap_created) {
                cb->on_heap_created(cb->user_data, This, static_cast<ID3D12Heap*>(*ppvHeap), pDesc);
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreateHeap1(
    ID3D12Device4* This,
    const D3D12_HEAP_DESC* pDesc,
    ID3D12ProtectedResourceSession* pProtectedSession,
    REFIID riid,
    void** ppvHeap)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const HRESULT hr = entry->orig_create_heap1(This, pDesc, pProtectedSession, riid, ppvHeap);
    if (SUCCEEDED(hr) && ppvHeap != nullptr && *ppvHeap != nullptr && pDesc != nullptr && is_heap_iid(riid)) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_placed_heap_hooks_active && cb->is_placed_heap_hooks_active(cb->user_data) && cb->on_heap_created) {
                cb->on_heap_created(cb->user_data, reinterpret_cast<ID3D12Device*>(This), static_cast<ID3D12Heap*>(*ppvHeap), pDesc);
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreatePlacedResource(
    ID3D12Device* This,
    ID3D12Heap* pHeap,
    UINT64 HeapOffset,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    REFIID riid,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const HRESULT hr = entry->orig_create_placed(This, pHeap, HeapOffset, pDesc, InitialState, pOptimizedClearValue, riid, ppvResource);
    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeap != nullptr && is_resource_iid(riid)) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->on_placed_resource_created) {
                cb->on_placed_resource_created(cb->user_data, This, pHeap, static_cast<ID3D12Resource*>(*ppvResource), pDesc, nullptr);
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreatePlacedResource1(
    ID3D12Device8* This,
    ID3D12Heap* pHeap,
    UINT64 HeapOffset,
    const D3D12_RESOURCE_DESC1* pDesc,
    D3D12_RESOURCE_STATES InitialState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    REFIID riid,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const HRESULT hr = entry->orig_create_placed1(This, pHeap, HeapOffset, pDesc, InitialState, pOptimizedClearValue, riid, ppvResource);
    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeap != nullptr && is_resource_iid(riid)) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->on_placed_resource_created) {
                cb->on_placed_resource_created(cb->user_data, reinterpret_cast<ID3D12Device*>(This), pHeap, static_cast<ID3D12Resource*>(*ppvResource), nullptr, pDesc);
            }
        }
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hook_CreatePlacedResource2(
    ID3D12Device10* This,
    ID3D12Heap* pHeap,
    UINT64 HeapOffset,
    const D3D12_RESOURCE_DESC1* pDesc,
    D3D12_BARRIER_LAYOUT InitialLayout,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    UINT32 NumCastableFormats,
    const DXGI_FORMAT* pCastableFormats,
    REFIID riid,
    void** ppvResource)
{
    const auto* entry = find_dev_entry_lockfree(This);
    const HRESULT hr = entry->orig_create_placed2(
        This, pHeap, HeapOffset, pDesc, InitialLayout, pOptimizedClearValue,
        NumCastableFormats, pCastableFormats, riid, ppvResource);
    if (SUCCEEDED(hr) && ppvResource != nullptr && *ppvResource != nullptr && pHeap != nullptr && is_resource_iid(riid)) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->on_placed_resource_created) {
                cb->on_placed_resource_created(cb->user_data, reinterpret_cast<ID3D12Device*>(This), pHeap, static_cast<ID3D12Resource*>(*ppvResource), nullptr, pDesc);
            }
        }
    }
    return hr;
}

// -----------------------------------------------------------------------------
// Hook Implementations: Stateless GetResourceAllocationInfo 0/1/2/3 (Phase 3)
// Exact _WIN32 x64 COM ABI with hidden RetVal pointer in RDX!
// -----------------------------------------------------------------------------

D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE Hook_GetResourceAllocationInfo(
    ID3D12Device* This,
    D3D12_RESOURCE_ALLOCATION_INFO* RetVal,
    UINT visibleMask,
    UINT numResourceDescs,
    const D3D12_RESOURCE_DESC* pResourceDescs)
{
    const auto* entry = find_dev_entry_lockfree(This);
    if (pResourceDescs != nullptr && numResourceDescs > 0u) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_alloc_info_hook_active && cb->is_alloc_info_hook_active(cb->user_data) && cb->rewrite_alloc_descs_v0) {
                D3D12_RESOURCE_DESC stack_descs[8];
                std::vector<D3D12_RESOURCE_DESC> heap_descs;
                D3D12_RESOURCE_DESC* dst = stack_descs;
                if (numResourceDescs > 8u) {
                    heap_descs.resize(numResourceDescs);
                    dst = heap_descs.data();
                }
                if (cb->rewrite_alloc_descs_v0(cb->user_data, numResourceDescs, pResourceDescs, dst)) {
                    return entry->orig_alloc_info(This, RetVal, visibleMask, numResourceDescs, dst);
                }
            }
        }
    }
    return entry->orig_alloc_info(This, RetVal, visibleMask, numResourceDescs, pResourceDescs);
}

D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE Hook_GetResourceAllocationInfo1(
    ID3D12Device4* This,
    D3D12_RESOURCE_ALLOCATION_INFO* RetVal,
    UINT visibleMask,
    UINT numResourceDescs,
    const D3D12_RESOURCE_DESC* pResourceDescs,
    D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1)
{
    const auto* entry = find_dev_entry_lockfree(This);
    if (pResourceDescs != nullptr && numResourceDescs > 0u) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_alloc_info_hook_active && cb->is_alloc_info_hook_active(cb->user_data) && cb->rewrite_alloc_descs_v0) {
                D3D12_RESOURCE_DESC stack_descs[8];
                std::vector<D3D12_RESOURCE_DESC> heap_descs;
                D3D12_RESOURCE_DESC* dst = stack_descs;
                if (numResourceDescs > 8u) {
                    heap_descs.resize(numResourceDescs);
                    dst = heap_descs.data();
                }
                if (cb->rewrite_alloc_descs_v0(cb->user_data, numResourceDescs, pResourceDescs, dst)) {
                    return entry->orig_alloc_info1(This, RetVal, visibleMask, numResourceDescs, dst, pResourceAllocationInfo1);
                }
            }
        }
    }
    return entry->orig_alloc_info1(This, RetVal, visibleMask, numResourceDescs, pResourceDescs, pResourceAllocationInfo1);
}

D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE Hook_GetResourceAllocationInfo2(
    ID3D12Device8* This,
    D3D12_RESOURCE_ALLOCATION_INFO* RetVal,
    UINT visibleMask,
    UINT numResourceDescs,
    const D3D12_RESOURCE_DESC1* pResourceDescs,
    D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1)
{
    const auto* entry = find_dev_entry_lockfree(This);
    if (pResourceDescs != nullptr && numResourceDescs > 0u) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_alloc_info_hook_active && cb->is_alloc_info_hook_active(cb->user_data) && cb->rewrite_alloc_descs_v1) {
                D3D12_RESOURCE_DESC1 stack_descs[8];
                std::vector<D3D12_RESOURCE_DESC1> heap_descs;
                D3D12_RESOURCE_DESC1* dst = stack_descs;
                if (numResourceDescs > 8u) {
                    heap_descs.resize(numResourceDescs);
                    dst = heap_descs.data();
                }
                if (cb->rewrite_alloc_descs_v1(cb->user_data, numResourceDescs, pResourceDescs, dst)) {
                    return entry->orig_alloc_info2(This, RetVal, visibleMask, numResourceDescs, dst, pResourceAllocationInfo1);
                }
            }
        }
    }
    return entry->orig_alloc_info2(This, RetVal, visibleMask, numResourceDescs, pResourceDescs, pResourceAllocationInfo1);
}

D3D12_RESOURCE_ALLOCATION_INFO* STDMETHODCALLTYPE Hook_GetResourceAllocationInfo3(
    ID3D12Device12* This,
    D3D12_RESOURCE_ALLOCATION_INFO* RetVal,
    UINT visibleMask,
    UINT numResourceDescs,
    const D3D12_RESOURCE_DESC1* pResourceDescs,
    const UINT32* pNumCastableFormats,
    const DXGI_FORMAT* const* ppCastableFormats,
    D3D12_RESOURCE_ALLOCATION_INFO1* pResourceAllocationInfo1)
{
    const auto* entry = find_dev_entry_lockfree(This);
    if (pResourceDescs != nullptr && numResourceDescs > 0u) {
        if (const auto* cb = find_callbacks_for_device(This)) {
            if (cb->is_alloc_info_hook_active && cb->is_alloc_info_hook_active(cb->user_data) && cb->rewrite_alloc_descs_v1) {
                D3D12_RESOURCE_DESC1 stack_descs[8];
                std::vector<D3D12_RESOURCE_DESC1> heap_descs;
                D3D12_RESOURCE_DESC1* dst = stack_descs;
                if (numResourceDescs > 8u) {
                    heap_descs.resize(numResourceDescs);
                    dst = heap_descs.data();
                }
                if (cb->rewrite_alloc_descs_v1(cb->user_data, numResourceDescs, pResourceDescs, dst)) {
                    return entry->orig_alloc_info3(
                        This, RetVal, visibleMask, numResourceDescs, dst,
                        pNumCastableFormats, ppCastableFormats, pResourceAllocationInfo1);
                }
            }
        }
    }
    return entry->orig_alloc_info3(
        This, RetVal, visibleMask, numResourceDescs, pResourceDescs,
        pNumCastableFormats, ppCastableFormats, pResourceAllocationInfo1);
}

// -----------------------------------------------------------------------------
// Hook Implementations: CommandList CopyTextureRegion & Barriers (Phase 3)
// -----------------------------------------------------------------------------

void STDMETHODCALLTYPE Hook_CopyTextureRegion(
    ID3D12GraphicsCommandList* This,
    const D3D12_TEXTURE_COPY_LOCATION* pDst,
    UINT DstX,
    UINT DstY,
    UINT DstZ,
    const D3D12_TEXTURE_COPY_LOCATION* pSrc,
    const D3D12_BOX* pSrcBox)
{
    const auto* entry = find_cmd_entry_lockfree(This);
    if (pDst != nullptr && pSrc != nullptr) {
        if (const auto* cb = find_active_trimmed_callbacks()) {
            if (cb->on_native_copy_texture_region &&
                cb->on_native_copy_texture_region(
                    cb->user_data, This, pDst, DstX, DstY, DstZ, pSrc, pSrcBox, entry->orig_copy_texture_region))
            {
                return;
            }
        }
    }
    entry->orig_copy_texture_region(This, pDst, DstX, DstY, DstZ, pSrc, pSrcBox);
}

void STDMETHODCALLTYPE Hook_DiscardResource(
    ID3D12GraphicsCommandList* This,
    ID3D12Resource* pResource,
    const D3D12_DISCARD_REGION* pRegion)
{
    const auto* entry = find_cmd_entry_lockfree(This);
    if (pResource != nullptr && pRegion != nullptr) {
        if (const auto* cb = find_active_trimmed_callbacks()) {
            if (cb->on_native_discard_resource &&
                cb->on_native_discard_resource(cb->user_data, This, pResource, pRegion, entry->orig_discard_resource))
            {
                return;
            }
        }
    }
    entry->orig_discard_resource(This, pResource, pRegion);
}

void STDMETHODCALLTYPE Hook_ResourceBarrier(
    ID3D12GraphicsCommandList* This,
    UINT NumBarriers,
    const D3D12_RESOURCE_BARRIER* pBarriers)
{
    const auto* entry = find_cmd_entry_lockfree(This);
    if (NumBarriers > 0u && pBarriers != nullptr) {
        if (const auto* cb = find_active_trimmed_callbacks()) {
            if (cb->rewrite_legacy_barriers) {
                // Lock-free fast-path: skip lock completely if all barriers are ALL_SUBRESOURCES / non-transition
                bool has_explicit_subresource = false;
                for (UINT i = 0; i < NumBarriers; ++i) {
                    if (pBarriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
                        pBarriers[i].Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
                        pBarriers[i].Transition.pResource != nullptr)
                    {
                        has_explicit_subresource = true;
                        break;
                    }
                }

                if (has_explicit_subresource) {
                    D3D12_RESOURCE_BARRIER stack_buf[32];
                    std::vector<D3D12_RESOURCE_BARRIER> heap_buf;
                    D3D12_RESOURCE_BARRIER* out_ptr = stack_buf;
                    if (NumBarriers > 32u) {
                        heap_buf.resize(NumBarriers);
                        out_ptr = heap_buf.data();
                    }
                    UINT out_count = 0;
                    if (cb->rewrite_legacy_barriers(cb->user_data, NumBarriers, pBarriers, out_ptr, &out_count)) {
                        if (out_count > 0u) {
                            entry->orig_resource_barrier(This, out_count, out_ptr);
                        }
                        return;
                    }
                }
            }
        }
    }
    entry->orig_resource_barrier(This, NumBarriers, pBarriers);
}

void STDMETHODCALLTYPE Hook_EnhancedBarrier(
    ID3D12GraphicsCommandList7* This,
    UINT32 NumBarrierGroups,
    const D3D12_BARRIER_GROUP* pBarrierGroups)
{
    const auto* entry = find_cmd_entry_lockfree(This);
    if (NumBarrierGroups > 0u && pBarrierGroups != nullptr) {
        if (const auto* cb = find_active_trimmed_callbacks()) {
            if (cb->rewrite_enhanced_barriers) {
                bool has_tex_subresource = false;
                for (UINT32 g = 0; g < NumBarrierGroups && !has_tex_subresource; ++g) {
                    if (pBarrierGroups[g].Type == D3D12_BARRIER_TYPE_TEXTURE &&
                        pBarrierGroups[g].pTextureBarriers != nullptr)
                    {
                        for (UINT32 b = 0; b < pBarrierGroups[g].NumBarriers; ++b) {
                            const auto& tb = pBarrierGroups[g].pTextureBarriers[b];
                            if (tb.pResource != nullptr &&
                                (tb.Subresources.NumMipLevels > 0u ||
                                 tb.Subresources.IndexOrFirstMipLevel != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES))
                            {
                                has_tex_subresource = true;
                                break;
                            }
                        }
                    }
                }

                if (has_tex_subresource) {
                    std::vector<D3D12_BARRIER_GROUP> out_groups;
                    std::vector<D3D12_TEXTURE_BARRIER> out_tex_barriers;
                    if (cb->rewrite_enhanced_barriers(cb->user_data, NumBarrierGroups, pBarrierGroups, out_groups, out_tex_barriers)) {
                        if (!out_groups.empty()) {
                            entry->orig_enhanced_barrier(This, static_cast<UINT32>(out_groups.size()), out_groups.data());
                        }
                        return;
                    }
                }
            }
        }
    }
    entry->orig_enhanced_barrier(This, NumBarrierGroups, pBarrierGroups);
}

DeviceVTableEntry* get_or_create_dev_entry_locked(void** vt) {
    const uint32_t n = g_dev_vtable_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) {
        if (g_dev_vtables[i].vtable == vt) {
            return &g_dev_vtables[i];
        }
    }
    if (n >= kMaxDeviceVTables) {
        return nullptr;
    }
    g_dev_vtables[n] = DeviceVTableEntry{};
    g_dev_vtables[n].vtable = vt;
    return &g_dev_vtables[n];
}

void publish_dev_entry_if_new_locked(DeviceVTableEntry* entry) {
    const uint32_t n = g_dev_vtable_count.load(std::memory_order_relaxed);
    if (entry == &g_dev_vtables[n]) {
        g_dev_vtable_count.store(n + 1u, std::memory_order_release);
    }
}

CmdListVTableEntry* get_or_create_cmd_entry_locked(void** vt) {
    const uint32_t n = g_cmd_vtable_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < n; ++i) {
        if (g_cmd_vtables[i].vtable == vt) {
            return &g_cmd_vtables[i];
        }
    }
    if (n >= kMaxCmdListVTables) {
        return nullptr;
    }
    g_cmd_vtables[n] = CmdListVTableEntry{};
    g_cmd_vtables[n].vtable = vt;
    return &g_cmd_vtables[n];
}

void publish_cmd_entry_if_new_locked(CmdListVTableEntry* entry) {
    const uint32_t n = g_cmd_vtable_count.load(std::memory_order_relaxed);
    if (entry == &g_cmd_vtables[n]) {
        g_cmd_vtable_count.store(n + 1u, std::memory_order_release);
    }
}

} // namespace

TightAlignmentTier query_tight_alignment_support(ID3D12Device* native_device) noexcept {
    if (native_device == nullptr) {
        return TightAlignmentTier::NotSupported;
    }
    struct FeatureDataTightAlignmentCompat {
        UINT SupportTier = 0;
    } data{};
    const HRESULT hr = native_device->lpVtbl->CheckFeatureSupport(
        native_device,
        kD3D12FeatureTightAlignment,
        &data,
        sizeof(data));
    if (SUCCEEDED(hr) && data.SupportTier >= 1u) {
        return TightAlignmentTier::Tier1;
    }
    return TightAlignmentTier::NotSupported;
}

void register_native_d3d12_context(ID3D12Device* native_device, const NativeD3D12HookCallbacks& callbacks) {
    if (native_device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_hook_mutex);
    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        if (g_contexts[i].active.load(std::memory_order_relaxed) && g_contexts[i].device == native_device) {
            g_contexts[i].cb = callbacks;
            return;
        }
    }
    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        if (!g_contexts[i].active.load(std::memory_order_relaxed)) {
            g_contexts[i].device = native_device;
            g_contexts[i].cb = callbacks;
            g_contexts[i].active.store(true, std::memory_order_release);
            return;
        }
    }
}

void unregister_native_d3d12_context(ID3D12Device* native_device) {
    if (native_device == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_hook_mutex);
    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        if (g_contexts[i].active.load(std::memory_order_relaxed) && g_contexts[i].device == native_device) {
            g_contexts[i].active.store(false, std::memory_order_release);
            g_contexts[i].device = nullptr;
            g_contexts[i].cb = NativeD3D12HookCallbacks{};
        }
    }
}

bool install_native_device_vtable_hooks(ID3D12Device* native_device) {
    if (native_device == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_hook_mutex);
    bool any_ok = false;

    // Base ID3D12Device
    {
        void** vt = *reinterpret_cast<void***>(native_device);
        if (auto* entry = get_or_create_dev_entry_locked(vt)) {
            void* orig = nullptr;
            if (!entry->orig_create_committed &&
                patch_vtable_slot(vt, kSlot_Device_CreateCommittedResource, reinterpret_cast<void*>(&Hook_CreateCommittedResource), &orig)) {
                entry->orig_create_committed = reinterpret_cast<PFN_CreateCommittedResource>(orig);
                any_ok = true;
            }
            if (!entry->orig_alloc_info &&
                patch_vtable_slot(vt, kSlot_Device_GetResourceAllocationInfo, reinterpret_cast<void*>(&Hook_GetResourceAllocationInfo), &orig)) {
                entry->orig_alloc_info = reinterpret_cast<PFN_GetResourceAllocationInfo>(orig);
                any_ok = true;
            }
            if (!entry->orig_create_heap &&
                patch_vtable_slot(vt, kSlot_Device_CreateHeap, reinterpret_cast<void*>(&Hook_CreateHeap), &orig)) {
                entry->orig_create_heap = reinterpret_cast<PFN_CreateHeap>(orig);
                any_ok = true;
            }
            if (!entry->orig_create_placed &&
                patch_vtable_slot(vt, kSlot_Device_CreatePlacedResource, reinterpret_cast<void*>(&Hook_CreatePlacedResource), &orig)) {
                entry->orig_create_placed = reinterpret_cast<PFN_CreatePlacedResource>(orig);
                any_ok = true;
            }
            publish_dev_entry_if_new_locked(entry);
        }
    }

    // ID3D12Device4 (CreateCommittedResource1, CreateHeap1, GetResourceAllocationInfo1)
    {
        ID3D12Device4* dev4 = nullptr;
        if (SUCCEEDED(native_device->lpVtbl->QueryInterface(native_device, IID_ID3D12Device4, reinterpret_cast<void**>(&dev4))) && dev4 != nullptr) {
            void** vt = *reinterpret_cast<void***>(dev4);
            if (auto* entry = get_or_create_dev_entry_locked(vt)) {
                void* orig = nullptr;
                if (!entry->orig_create_committed1 &&
                    patch_vtable_slot(vt, kSlot_Device4_CreateCommittedResource1, reinterpret_cast<void*>(&Hook_CreateCommittedResource1), &orig)) {
                    entry->orig_create_committed1 = reinterpret_cast<PFN_CreateCommittedResource1>(orig);
                    any_ok = true;
                }
                if (!entry->orig_create_heap1 &&
                    patch_vtable_slot(vt, kSlot_Device4_CreateHeap1, reinterpret_cast<void*>(&Hook_CreateHeap1), &orig)) {
                    entry->orig_create_heap1 = reinterpret_cast<PFN_CreateHeap1>(orig);
                    any_ok = true;
                }
                if (!entry->orig_alloc_info1 &&
                    patch_vtable_slot(vt, kSlot_Device4_GetResourceAllocationInfo1, reinterpret_cast<void*>(&Hook_GetResourceAllocationInfo1), &orig)) {
                    entry->orig_alloc_info1 = reinterpret_cast<PFN_GetResourceAllocationInfo1>(orig);
                    any_ok = true;
                }
                publish_dev_entry_if_new_locked(entry);
            }
            dev4->lpVtbl->Release(dev4);
        }
    }

    // ID3D12Device8 (GetResourceAllocationInfo2, CreateCommittedResource2, CreatePlacedResource1)
    {
        ID3D12Device8* dev8 = nullptr;
        if (SUCCEEDED(native_device->lpVtbl->QueryInterface(native_device, IID_ID3D12Device8, reinterpret_cast<void**>(&dev8))) && dev8 != nullptr) {
            void** vt = *reinterpret_cast<void***>(dev8);
            if (auto* entry = get_or_create_dev_entry_locked(vt)) {
                void* orig = nullptr;
                if (!entry->orig_alloc_info2 &&
                    patch_vtable_slot(vt, kSlot_Device8_GetResourceAllocationInfo2, reinterpret_cast<void*>(&Hook_GetResourceAllocationInfo2), &orig)) {
                    entry->orig_alloc_info2 = reinterpret_cast<PFN_GetResourceAllocationInfo2>(orig);
                    any_ok = true;
                }
                if (!entry->orig_create_committed2 &&
                    patch_vtable_slot(vt, kSlot_Device8_CreateCommittedResource2, reinterpret_cast<void*>(&Hook_CreateCommittedResource2), &orig)) {
                    entry->orig_create_committed2 = reinterpret_cast<PFN_CreateCommittedResource2>(orig);
                    any_ok = true;
                }
                if (!entry->orig_create_placed1 &&
                    patch_vtable_slot(vt, kSlot_Device8_CreatePlacedResource1, reinterpret_cast<void*>(&Hook_CreatePlacedResource1), &orig)) {
                    entry->orig_create_placed1 = reinterpret_cast<PFN_CreatePlacedResource1>(orig);
                    any_ok = true;
                }
                publish_dev_entry_if_new_locked(entry);
            }
            dev8->lpVtbl->Release(dev8);
        }
    }

    // ID3D12Device10 (CreateCommittedResource3, CreatePlacedResource2)
    {
        ID3D12Device10* dev10 = nullptr;
        if (SUCCEEDED(native_device->lpVtbl->QueryInterface(native_device, IID_ID3D12Device10, reinterpret_cast<void**>(&dev10))) && dev10 != nullptr) {
            void** vt = *reinterpret_cast<void***>(dev10);
            if (auto* entry = get_or_create_dev_entry_locked(vt)) {
                void* orig = nullptr;
                if (!entry->orig_create_committed3 &&
                    patch_vtable_slot(vt, kSlot_Device10_CreateCommittedResource3, reinterpret_cast<void*>(&Hook_CreateCommittedResource3), &orig)) {
                    entry->orig_create_committed3 = reinterpret_cast<PFN_CreateCommittedResource3>(orig);
                    any_ok = true;
                }
                if (!entry->orig_create_placed2 &&
                    patch_vtable_slot(vt, kSlot_Device10_CreatePlacedResource2, reinterpret_cast<void*>(&Hook_CreatePlacedResource2), &orig)) {
                    entry->orig_create_placed2 = reinterpret_cast<PFN_CreatePlacedResource2>(orig);
                    any_ok = true;
                }
                publish_dev_entry_if_new_locked(entry);
            }
            dev10->lpVtbl->Release(dev10);
        }
    }

    // ID3D12Device12 (GetResourceAllocationInfo3)
    {
        ID3D12Device12* dev12 = nullptr;
        if (SUCCEEDED(native_device->lpVtbl->QueryInterface(native_device, IID_ID3D12Device12, reinterpret_cast<void**>(&dev12))) && dev12 != nullptr) {
            void** vt = *reinterpret_cast<void***>(dev12);
            if (auto* entry = get_or_create_dev_entry_locked(vt)) {
                void* orig = nullptr;
                if (!entry->orig_alloc_info3 &&
                    patch_vtable_slot(vt, kSlot_Device12_GetResourceAllocationInfo3, reinterpret_cast<void*>(&Hook_GetResourceAllocationInfo3), &orig)) {
                    entry->orig_alloc_info3 = reinterpret_cast<PFN_GetResourceAllocationInfo3>(orig);
                    any_ok = true;
                }
                publish_dev_entry_if_new_locked(entry);
            }
            dev12->lpVtbl->Release(dev12);
        }
    }

    return any_ok || (g_dev_vtable_count.load(std::memory_order_relaxed) > 0u);
}

bool install_native_cmdlist_vtable_hooks(ID3D12GraphicsCommandList* native_cmd_list) {
    if (native_cmd_list == nullptr) {
        return false;
    }

    std::lock_guard<std::mutex> lock(g_hook_mutex);
    bool any_ok = false;

    // Base ID3D12GraphicsCommandList::CopyTextureRegion + ResourceBarrier
    {
        void** vt = *reinterpret_cast<void***>(native_cmd_list);
        if (auto* entry = get_or_create_cmd_entry_locked(vt)) {
            void* orig = nullptr;
            if (!entry->orig_copy_texture_region &&
                patch_vtable_slot(vt, kSlot_CmdList_CopyTextureRegion, reinterpret_cast<void*>(&Hook_CopyTextureRegion), &orig)) {
                entry->orig_copy_texture_region = reinterpret_cast<PFN_CopyTextureRegion>(orig);
                any_ok = true;
            }
            if (!entry->orig_discard_resource &&
                patch_vtable_slot(vt, kSlot_CmdList_DiscardResource, reinterpret_cast<void*>(&Hook_DiscardResource), &orig)) {
                entry->orig_discard_resource = reinterpret_cast<PFN_DiscardResource>(orig);
                any_ok = true;
            }
            if (!entry->orig_resource_barrier &&
                patch_vtable_slot(vt, kSlot_CmdList_ResourceBarrier, reinterpret_cast<void*>(&Hook_ResourceBarrier), &orig)) {
                entry->orig_resource_barrier = reinterpret_cast<PFN_ResourceBarrier>(orig);
                any_ok = true;
            }
            publish_cmd_entry_if_new_locked(entry);
        }
    }

    // ID3D12GraphicsCommandList7::Barrier (Enhanced Barriers)
    {
        ID3D12GraphicsCommandList7* cmd7 = nullptr;
        if (SUCCEEDED(native_cmd_list->lpVtbl->QueryInterface(native_cmd_list, IID_ID3D12GraphicsCommandList7, reinterpret_cast<void**>(&cmd7))) && cmd7 != nullptr) {
            void** vt7 = *reinterpret_cast<void***>(cmd7);
            if (auto* entry = get_or_create_cmd_entry_locked(vt7)) {
                void* orig = nullptr;
                if (!entry->orig_enhanced_barrier &&
                    patch_vtable_slot(vt7, kSlot_CmdList7_Barrier, reinterpret_cast<void*>(&Hook_EnhancedBarrier), &orig)) {
                    entry->orig_enhanced_barrier = reinterpret_cast<PFN_EnhancedBarrier>(orig);
                    any_ok = true;
                }
                publish_cmd_entry_if_new_locked(entry);
            }
            cmd7->lpVtbl->Release(cmd7);
        }
    }

    return any_ok || (g_cmd_vtable_count.load(std::memory_order_relaxed) > 0u);
}

void uninstall_all_native_vtable_hooks() {
    std::lock_guard<std::mutex> lock(g_hook_mutex);

    const uint32_t dev_n = g_dev_vtable_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < dev_n; ++i) {
        auto& e = g_dev_vtables[i];
        if (e.vtable == nullptr) {
            continue;
        }
        restore_vtable_slot(e.vtable, kSlot_Device_CreateCommittedResource, reinterpret_cast<void*>(e.orig_create_committed));
        restore_vtable_slot(e.vtable, kSlot_Device_GetResourceAllocationInfo, reinterpret_cast<void*>(e.orig_alloc_info));
        restore_vtable_slot(e.vtable, kSlot_Device_CreateHeap, reinterpret_cast<void*>(e.orig_create_heap));
        restore_vtable_slot(e.vtable, kSlot_Device_CreatePlacedResource, reinterpret_cast<void*>(e.orig_create_placed));
        restore_vtable_slot(e.vtable, kSlot_Device4_CreateCommittedResource1, reinterpret_cast<void*>(e.orig_create_committed1));
        restore_vtable_slot(e.vtable, kSlot_Device4_CreateHeap1, reinterpret_cast<void*>(e.orig_create_heap1));
        restore_vtable_slot(e.vtable, kSlot_Device4_GetResourceAllocationInfo1, reinterpret_cast<void*>(e.orig_alloc_info1));
        restore_vtable_slot(e.vtable, kSlot_Device8_GetResourceAllocationInfo2, reinterpret_cast<void*>(e.orig_alloc_info2));
        restore_vtable_slot(e.vtable, kSlot_Device8_CreateCommittedResource2, reinterpret_cast<void*>(e.orig_create_committed2));
        restore_vtable_slot(e.vtable, kSlot_Device8_CreatePlacedResource1, reinterpret_cast<void*>(e.orig_create_placed1));
        restore_vtable_slot(e.vtable, kSlot_Device10_CreateCommittedResource3, reinterpret_cast<void*>(e.orig_create_committed3));
        restore_vtable_slot(e.vtable, kSlot_Device10_CreatePlacedResource2, reinterpret_cast<void*>(e.orig_create_placed2));
        restore_vtable_slot(e.vtable, kSlot_Device12_GetResourceAllocationInfo3, reinterpret_cast<void*>(e.orig_alloc_info3));
        e = DeviceVTableEntry{};
    }
    g_dev_vtable_count.store(0u, std::memory_order_release);

    const uint32_t cmd_n = g_cmd_vtable_count.load(std::memory_order_relaxed);
    for (uint32_t i = 0; i < cmd_n; ++i) {
        auto& e = g_cmd_vtables[i];
        if (e.vtable == nullptr) {
            continue;
        }
        restore_vtable_slot(e.vtable, kSlot_CmdList_CopyTextureRegion, reinterpret_cast<void*>(e.orig_copy_texture_region));
        restore_vtable_slot(e.vtable, kSlot_CmdList_DiscardResource, reinterpret_cast<void*>(e.orig_discard_resource));
        restore_vtable_slot(e.vtable, kSlot_CmdList_ResourceBarrier, reinterpret_cast<void*>(e.orig_resource_barrier));
        restore_vtable_slot(e.vtable, kSlot_CmdList7_Barrier, reinterpret_cast<void*>(e.orig_enhanced_barrier));
        e = CmdListVTableEntry{};
    }
    g_cmd_vtable_count.store(0u, std::memory_order_release);

    for (size_t i = 0; i < kMaxRegisteredContexts; ++i) {
        g_contexts[i].active.store(false, std::memory_order_release);
        g_contexts[i].device = nullptr;
        g_contexts[i].cb = NativeD3D12HookCallbacks{};
    }
}

NativeHookStats get_native_hook_stats() {
    std::lock_guard<std::mutex> lock(g_hook_mutex);
    NativeHookStats s{};
    const uint32_t dev_n = g_dev_vtable_count.load(std::memory_order_relaxed);
    s.device_vtables_hooked = dev_n;
    for (uint32_t i = 0; i < dev_n; ++i) {
        const auto& e = g_dev_vtables[i];
        s.committed_hooks_installed |= (e.orig_create_committed != nullptr || e.orig_create_committed1 != nullptr ||
                                        e.orig_create_committed2 != nullptr || e.orig_create_committed3 != nullptr);
        s.alloc_info_v0_hooked |= (e.orig_alloc_info != nullptr);
        s.alloc_info_v1_hooked |= (e.orig_alloc_info1 != nullptr);
        s.alloc_info_v2_hooked |= (e.orig_alloc_info2 != nullptr);
        s.alloc_info_v3_hooked |= (e.orig_alloc_info3 != nullptr);
        s.create_heap_hooked   |= (e.orig_create_heap != nullptr || e.orig_create_heap1 != nullptr);
        s.create_placed_hooked |= (e.orig_create_placed != nullptr || e.orig_create_placed1 != nullptr || e.orig_create_placed2 != nullptr);
    }
    const uint32_t cmd_n = g_cmd_vtable_count.load(std::memory_order_relaxed);
    s.cmdlist_vtables_hooked = cmd_n;
    for (uint32_t i = 0; i < cmd_n; ++i) {
        s.copy_tex_region_hooked |= (g_cmd_vtables[i].orig_copy_texture_region != nullptr);
        s.enhanced_barrier_hooked |= (g_cmd_vtables[i].orig_enhanced_barrier != nullptr);
    }
    return s;
}

} // namespace vram_shield
