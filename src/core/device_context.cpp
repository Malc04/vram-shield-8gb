#include "core/reshade_pch.hpp"
#include "core/device_context.hpp"

#include <cstdio>

namespace vram_shield {

namespace {

void cb_pbr_log_warning(const char* msg) {
    if (msg != nullptr) {
        reshade::log::message(reshade::log::level::warning, msg);
    }
}

void CALLBACK cb_d3d12_info_queue_message(
    D3D12_MESSAGE_CATEGORY category,
    D3D12_MESSAGE_SEVERITY severity,
    D3D12_MESSAGE_ID id,
    LPCSTR description,
    void* context)
{
    if (severity != D3D12_MESSAGE_SEVERITY_CORRUPTION &&
        severity != D3D12_MESSAGE_SEVERITY_ERROR)
    {
        return;
    }
    auto* ctx = static_cast<DeviceContext*>(context);
    if (ctx == nullptr) {
        return;
    }
    const uint32_t idx = ctx->info_queue_errors_logged.fetch_add(1u, std::memory_order_relaxed);
    if (idx >= 40u) {
        return;
    }
    const char* sev_str = (severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) ? "CORRUPTION" : "ERROR";
    char buf[1024]{};
    std::snprintf(
        buf, sizeof(buf),
        "[VRAM Shield][D3D12 %s #%u] cat=%d id=%d: %s",
        sev_str,
        idx + 1u,
        static_cast<int>(category),
        static_cast<int>(id),
        description ? description : "(null)");
    reshade::log::message(reshade::log::level::error, buf);
}

void cb_on_committed_resource_created(
    void* user_data,
    ID3D12Device*,
    const D3D12_HEAP_PROPERTIES* heap_props,
    D3D12_HEAP_FLAGS heap_flags,
    ID3D12Resource* resource)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    if (ctx != nullptr) {
        ctx->residency.on_native_committed_resource_created(resource, heap_props, heap_flags);
    }
}

bool cb_is_placed_heap_hooks_active(void* user_data) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr && ctx->config != nullptr &&
           ctx->config->placed_heap_hooks_enabled.load(std::memory_order_relaxed);
}

void cb_on_heap_created(void* user_data, ID3D12Device*, ID3D12Heap* heap, const D3D12_HEAP_DESC* desc) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    if (ctx != nullptr) {
        ctx->residency.on_native_heap_created(heap, desc);
    }
}

void cb_on_placed_resource_created(
    void* user_data,
    ID3D12Device*,
    ID3D12Heap* heap,
    ID3D12Resource* resource,
    const D3D12_RESOURCE_DESC*,
    const D3D12_RESOURCE_DESC1*)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    if (ctx != nullptr) {
        ctx->residency.on_native_placed_resource_created(heap, resource);
    }
}

bool cb_is_alloc_info_hook_active(void* user_data) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr && ctx->pbr.is_alloc_info_hook_active();
}

bool cb_rewrite_alloc_descs_v0(
    void* user_data,
    UINT count,
    const D3D12_RESOURCE_DESC* in_descs,
    D3D12_RESOURCE_DESC* out_descs)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr && ctx->pbr.rewrite_alloc_descs_v0(count, in_descs, out_descs);
}

bool cb_rewrite_alloc_descs_v1(
    void* user_data,
    UINT count,
    const D3D12_RESOURCE_DESC1* in_descs,
    D3D12_RESOURCE_DESC1* out_descs)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr && ctx->pbr.rewrite_alloc_descs_v1(count, in_descs, out_descs);
}

bool cb_has_active_trimmed_textures(void* user_data) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr && ctx->pbr.has_active_trimmed_textures();
}

bool cb_on_native_copy_texture_region(
    void* user_data,
    ID3D12GraphicsCommandList* cmd_list,
    const D3D12_TEXTURE_COPY_LOCATION* dst,
    UINT dst_x,
    UINT dst_y,
    UINT dst_z,
    const D3D12_TEXTURE_COPY_LOCATION* src,
    const D3D12_BOX* src_box,
    PFN_NativeCopyTextureRegion orig_fn)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr &&
           ctx->pbr.on_native_copy_texture_region(cmd_list, dst, dst_x, dst_y, dst_z, src, src_box, orig_fn);
}

bool cb_on_native_discard_resource(
    void* user_data,
    ID3D12GraphicsCommandList* cmd_list,
    ID3D12Resource* resource,
    const D3D12_DISCARD_REGION* region,
    PFN_NativeDiscardResource orig_fn)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr &&
           ctx->pbr.on_native_discard_resource(cmd_list, resource, region, orig_fn);
}

bool cb_is_tight_alignment_active(void* user_data) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr &&
           ctx->tight_alignment_tier >= TightAlignmentTier::Tier1 &&
           ctx->config != nullptr &&
           ctx->config->tight_alignment_enabled.load(std::memory_order_relaxed);
}

void cb_on_tight_alignment_result(void* user_data, bool succeeded, uint64_t estimated_bytes_saved) {
    auto* ctx = static_cast<DeviceContext*>(user_data);
    if (ctx == nullptr) {
        return;
    }
    if (succeeded) {
        ctx->tight_aligned_count.fetch_add(1u, std::memory_order_relaxed);
        if (estimated_bytes_saved > 0u) {
            ctx->tight_aligned_bytes_saved.fetch_add(estimated_bytes_saved, std::memory_order_relaxed);
        }
    } else {
        ctx->tight_aligned_fallbacks.fetch_add(1u, std::memory_order_relaxed);
    }
}

bool cb_rewrite_legacy_barriers(
    void* user_data,
    UINT num_barriers,
    const D3D12_RESOURCE_BARRIER* in_barriers,
    D3D12_RESOURCE_BARRIER* out_barriers,
    UINT* out_num_barriers)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr &&
           ctx->pbr.rewrite_legacy_barriers(num_barriers, in_barriers, out_barriers, out_num_barriers);
}

bool cb_rewrite_enhanced_barriers(
    void* user_data,
    UINT32 num_groups,
    const D3D12_BARRIER_GROUP* in_groups,
    std::vector<D3D12_BARRIER_GROUP>& out_groups,
    std::vector<D3D12_TEXTURE_BARRIER>& out_tex_barriers)
{
    auto* ctx = static_cast<DeviceContext*>(user_data);
    return ctx != nullptr &&
           ctx->pbr.rewrite_enhanced_barriers(num_groups, in_groups, out_groups, out_tex_barriers);
}

} // namespace

bool DeviceContext::initialize(ID3D12Device* dev, ModConfig* cfg) {
    if (dev == nullptr || cfg == nullptr) {
        return false;
    }

    native_device = dev;
    config = cfg;

    telemetry.initialize(dev);
    residency.initialize(dev, cfg);
    pbr.initialize(cfg, &residency);
    pbr.set_log_callback(&cb_pbr_log_warning);

    tight_aligned_count.store(0u, std::memory_order_relaxed);
    tight_aligned_fallbacks.store(0u, std::memory_order_relaxed);
    tight_aligned_bytes_saved.store(0u, std::memory_order_relaxed);
    tight_alignment_tier = query_tight_alignment_support(dev);
    reshade::log::message(
        reshade::log::level::info,
        (tight_alignment_tier >= TightAlignmentTier::Tier1)
            ? "[VRAM Shield][Phase 4] DX12 Tight Alignment: Tier 1 soportado por GPU/driver."
            : "[VRAM Shield][Phase 4] DX12 Tight Alignment: No soportado por driver/OS actual (checkbox deshabilitado).");

    NativeD3D12HookCallbacks cb{};
    cb.user_data = this;
    cb.on_committed_resource_created = &cb_on_committed_resource_created;
    cb.is_placed_heap_hooks_active = &cb_is_placed_heap_hooks_active;
    cb.on_heap_created = &cb_on_heap_created;
    cb.on_placed_resource_created = &cb_on_placed_resource_created;
    cb.is_alloc_info_hook_active = &cb_is_alloc_info_hook_active;
    cb.rewrite_alloc_descs_v0 = &cb_rewrite_alloc_descs_v0;
    cb.rewrite_alloc_descs_v1 = &cb_rewrite_alloc_descs_v1;
    cb.has_active_trimmed_textures = &cb_has_active_trimmed_textures;
    cb.on_native_copy_texture_region = &cb_on_native_copy_texture_region;
    cb.on_native_discard_resource = &cb_on_native_discard_resource;
    cb.is_tight_alignment_active = &cb_is_tight_alignment_active;
    cb.on_tight_alignment_result = &cb_on_tight_alignment_result;
    cb.rewrite_legacy_barriers = &cb_rewrite_legacy_barriers;
    cb.rewrite_enhanced_barriers = &cb_rewrite_enhanced_barriers;
    register_native_d3d12_context(dev, cb);

    // Always install native ID3D12Device vtable hooks for passive Committed vs Placed origin tracking
    // (CreateHeap & GetResourceAllocationInfo rewriting remain strictly gated by their OFF-by-default toggles).
    ensure_native_device_hooks_installed();

    info_queue_errors_logged.store(0u, std::memory_order_relaxed);
    ID3D12InfoQueue1* iq1 = nullptr;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&iq1))) && iq1 != nullptr) {
        DWORD cookie = 0;
        if (SUCCEEDED(iq1->RegisterMessageCallback(
                &cb_d3d12_info_queue_message,
                D3D12_MESSAGE_CALLBACK_FLAG_NONE,
                this,
                &cookie)))
        {
            info_queue1 = iq1;
            info_queue_cookie = cookie;
            reshade::log::message(
                reshade::log::level::info,
                "[VRAM Shield] Passive ID3D12InfoQueue1 error/corruption listener attached (D3D12 Debug Layer active).");
        } else {
            iq1->Release();
        }
    }

    return true;
}

void DeviceContext::shutdown() {
    if (info_queue1 != nullptr) {
        info_queue1->UnregisterMessageCallback(info_queue_cookie);
        info_queue1->Release();
        info_queue1 = nullptr;
        info_queue_cookie = 0;
    }
    unregister_native_d3d12_context(native_device);
    pbr.shutdown();
    residency.shutdown();
    telemetry.shutdown();
    native_device = nullptr;
    config = nullptr;
    tight_alignment_tier = TightAlignmentTier::NotSupported;
    device_hooks_installed.store(false, std::memory_order_relaxed);
}

void DeviceContext::ensure_native_device_hooks_installed() {
    if (native_device == nullptr) {
        return;
    }
    if (!device_hooks_installed.load(std::memory_order_acquire)) {
        if (install_native_device_vtable_hooks(native_device)) {
            device_hooks_installed.store(true, std::memory_order_release);
        }
    }
}

void DeviceContext::on_command_list_initialized(ID3D12GraphicsCommandList* native_cmd_list) {
    if (native_cmd_list == nullptr) {
        return;
    }
    // Always install lightweight fast-path barrier hooks on command list vtables so
    // per-subresource ResourceBarrier / Enhanced Barrier calls are safely remapped
    // whenever Phase 3 has active trimmed textures (zero-lock 1-instruction fast-path when empty).
    install_native_cmdlist_vtable_hooks(native_cmd_list);
}

} // namespace vram_shield
