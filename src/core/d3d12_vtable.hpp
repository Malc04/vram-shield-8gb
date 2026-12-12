#pragma once

#include <d3d12.h>
#include <cstdint>
#include <vector>

namespace vram_shield {

// Agility SDK Tight Alignment compat constants (SDK 10.0.26100.0 defines the alignment macros but not the enum values yet)
inline constexpr D3D12_FEATURE kD3D12FeatureTightAlignment = static_cast<D3D12_FEATURE>(54);
inline constexpr D3D12_RESOURCE_FLAGS kD3D12ResourceFlagUseTightAlignment = static_cast<D3D12_RESOURCE_FLAGS>(0x400);

enum class TightAlignmentTier : uint32_t {
    NotSupported = 0,
    Tier1 = 1,
};

struct TightAlignmentStats {
    TightAlignmentTier supported_tier = TightAlignmentTier::NotSupported;
    uint64_t tight_aligned_count = 0;
    uint64_t tight_aligned_fallbacks = 0;
    uint64_t estimated_padding_bytes_saved = 0;
};

using PFN_NativeCopyTextureRegion = void (STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList* This,
    const D3D12_TEXTURE_COPY_LOCATION* pDst,
    UINT DstX,
    UINT DstY,
    UINT DstZ,
    const D3D12_TEXTURE_COPY_LOCATION* pSrc,
    const D3D12_BOX* pSrcBox);

using PFN_NativeDiscardResource = void (STDMETHODCALLTYPE*)(
    ID3D12GraphicsCommandList* This,
    ID3D12Resource* pResource,
    const D3D12_DISCARD_REGION* pRegion);

// Callbacks invoked from native D3D12 vtable hooks (implemented in modules, wired in DeviceContext / tests).
struct NativeD3D12HookCallbacks {
    void* user_data = nullptr;

    // Phase 2: Passive Committed vs Placed origin tracking (always active to prevent calling
    // SetResidencyPriority on Placed/Reserved/SwapChain resources, which removes the D3D12 device!)
    void (*on_committed_resource_created)(
        void* user_data,
        ID3D12Device* dev,
        const D3D12_HEAP_PROPERTIES* heap_props,
        D3D12_HEAP_FLAGS heap_flags,
        ID3D12Resource* resource) = nullptr;

    // Phase 2: Optional Placed Heap Tracking (active only when placed_heap_hooks_enabled == true)
    bool (*is_placed_heap_hooks_active)(void* user_data) = nullptr;
    void (*on_heap_created)(void* user_data, ID3D12Device* dev, ID3D12Heap* heap, const D3D12_HEAP_DESC* desc) = nullptr;
    void (*on_placed_resource_created)(
        void* user_data,
        ID3D12Device* dev,
        ID3D12Heap* heap,
        ID3D12Resource* resource,
        const D3D12_RESOURCE_DESC* desc_v0,
        const D3D12_RESOURCE_DESC1* desc_v1) = nullptr;

    // Phase 3: Optional Stateless GetResourceAllocationInfo (0/1/2/3)
    bool (*is_alloc_info_hook_active)(void* user_data) = nullptr;
    bool (*rewrite_alloc_descs_v0)(
        void* user_data,
        UINT count,
        const D3D12_RESOURCE_DESC* in_descs,
        D3D12_RESOURCE_DESC* out_descs) = nullptr;
    bool (*rewrite_alloc_descs_v1)(
        void* user_data,
        UINT count,
        const D3D12_RESOURCE_DESC1* in_descs,
        D3D12_RESOURCE_DESC1* out_descs) = nullptr;

    // Phase 3: Critical Per-Subresource Barrier & Lossless CopyTextureRegion Remapping
    // (active whenever TrimmedTextureRegistry > 0)
    bool (*has_active_trimmed_textures)(void* user_data) = nullptr;
    bool (*on_native_copy_texture_region)(
        void* user_data,
        ID3D12GraphicsCommandList* cmd_list,
        const D3D12_TEXTURE_COPY_LOCATION* dst,
        UINT dst_x,
        UINT dst_y,
        UINT dst_z,
        const D3D12_TEXTURE_COPY_LOCATION* src,
        const D3D12_BOX* src_box,
        PFN_NativeCopyTextureRegion orig_fn) = nullptr;
    bool (*on_native_discard_resource)(
        void* user_data,
        ID3D12GraphicsCommandList* cmd_list,
        ID3D12Resource* resource,
        const D3D12_DISCARD_REGION* region,
        PFN_NativeDiscardResource orig_fn) = nullptr;
    bool (*rewrite_legacy_barriers)(
        void* user_data,
        UINT num_barriers,
        const D3D12_RESOURCE_BARRIER* in_barriers,
        D3D12_RESOURCE_BARRIER* out_barriers,
        UINT* out_num_barriers) = nullptr;
    bool (*rewrite_enhanced_barriers)(
        void* user_data,
        UINT32 num_groups,
        const D3D12_BARRIER_GROUP* in_groups,
        std::vector<D3D12_BARRIER_GROUP>& out_groups,
        std::vector<D3D12_TEXTURE_BARRIER>& out_tex_barriers) = nullptr;

    // Phase 4: Optional DX12 Tight Alignment (active only when TightAlignmentEnabled && Tier1)
    bool (*is_tight_alignment_active)(void* user_data) = nullptr;
    void (*on_tight_alignment_result)(void* user_data, bool succeeded, uint64_t estimated_bytes_saved) = nullptr;
};

struct NativeHookStats {
    uint32_t device_vtables_hooked = 0;
    uint32_t cmdlist_vtables_hooked = 0;
    bool enhanced_barrier_hooked = false;
    bool copy_tex_region_hooked = false;
    bool committed_hooks_installed = false;
    bool alloc_info_v0_hooked = false;
    bool alloc_info_v1_hooked = false;
    bool alloc_info_v2_hooked = false;
    bool alloc_info_v3_hooked = false;
    bool create_heap_hooked = false;
    bool create_placed_hooked = false;
};

// Registers/unregisters per-device callback tables (safe when probe/secondary ID3D12Devices are created & destroyed).
void register_native_d3d12_context(ID3D12Device* native_device, const NativeD3D12HookCallbacks& callbacks);
void unregister_native_d3d12_context(ID3D12Device* native_device);

// Installs CreateCommittedResource/1/2/3, CreateHeap/1, CreatePlacedResource/1/2, GetResourceAllocationInfo/1/2/3
// on native ID3D12Device vtable(s). Idempotent: safe to call multiple times.
bool install_native_device_vtable_hooks(ID3D12Device* native_device);

// Installs CopyTextureRegion, ResourceBarrier (and ID3D12GraphicsCommandList7::Barrier if available)
// on native command list vtable(s). Idempotent across DIRECT, COMPUTE, COPY command lists.
bool install_native_cmdlist_vtable_hooks(ID3D12GraphicsCommandList* native_cmd_list);

// Queries ID3D12Device::CheckFeatureSupport(D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT) safely.
TightAlignmentTier query_tight_alignment_support(ID3D12Device* native_device) noexcept;

// Restores every patched vtable slot cleanly via VirtualProtect.
void uninstall_all_native_vtable_hooks();

NativeHookStats get_native_hook_stats();

} // namespace vram_shield
