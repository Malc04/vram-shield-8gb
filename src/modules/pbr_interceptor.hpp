#pragma once

#include "core/config.hpp"
#include "core/d3d12_vtable.hpp"
#include "core/dx12_formats.hpp"

#include <d3d12.h>
#include <reshade_api_device.hpp>
#include <reshade_api_resource.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

namespace vram_shield {

class ResidencyManager;

using PbrLogCallback = void (*)(const char* message);

enum class UploadIndexingMode : uint8_t {
    Unknown = 0,
    OriginalMips = 1,
    AdaptedMips = 2,
};

struct TrimmedTextureInfo {
    uint32_t orig_width = 0;
    uint32_t orig_height = 0;
    uint16_t orig_levels = 0;
    uint16_t new_levels = 0;
    uint16_t array_layers = 1;
    uint8_t  mip_shift = 1;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
    PbrFormatBucket bucket = PbrFormatBucket::None;
    uint64_t bytes_saved = 0;
    bool is_placed = false;
    bool packed_by_alloc_info = false;
    std::atomic<uint8_t> upload_mode{static_cast<uint8_t>(UploadIndexingMode::Unknown)};
};

enum class PbrDiagHeapKind : uint8_t {
    GpuOnly = 0,
    Placed = 1,
    Reserved = 2,
};

constexpr const char* pbr_diag_heap_label(PbrDiagHeapKind k) noexcept {
    switch (k) {
        case PbrDiagHeapKind::GpuOnly:  return "gpu_only";
        case PbrDiagHeapKind::Placed:   return "placed";
        case PbrDiagHeapKind::Reserved: return "reserved";
    }
    return "unknown";
}

struct PbrDiagEntry {
    DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t mips = 0;
    uint16_t layers = 1;
    PbrDiagHeapKind heap_kind = PbrDiagHeapKind::GpuOnly;
    PbrRejectReason reason = PbrRejectReason::None;
    uint32_t count = 0;
    uint64_t total_estimated_bytes = 0;
};

struct PbrInterceptorStats {
    // Separated honest VRAM savings accounting (Committed vs Placed)
    uint32_t committed_trimmed_active = 0;
    uint64_t committed_physical_bytes_saved = 0;

    uint32_t placed_packed_trimmed_active = 0;
    uint64_t placed_packed_physical_bytes_saved = 0;

    uint32_t placed_unpacked_trimmed_active = 0;
    uint64_t placed_unpacked_bandwidth_bytes_saved = 0;

    // Breakdown by PBR format
    uint32_t bc5_normals_trimmed = 0;
    uint32_t bc4_linear_trimmed = 0;
    uint32_t orm_linear_trimmed = 0;
    uint32_t bc3_linear_trimmed = 0;

    // Protection & runtime interception counters
    uint64_t protected_srgb_ui_count = 0;
    uint64_t mip0_uploads_dropped = 0;
    uint64_t pcie_upload_bytes_saved = 0;
    uint64_t srv_views_remapped = 0;
    uint64_t copy_tex_regions_remapped = 0;
    uint64_t barriers_mip0_dropped = 0;
    uint64_t barriers_subresource_remapped = 0;
    uint64_t alloc_info_queries_trimmed = 0;
    uint64_t invalid_copies_dropped = 0;

    // Top 8 protected/rejected Texture2D >= 1024px without RTV/DSV/UAV flags (sorted by total estimated MB)
    std::array<PbrDiagEntry, 8> top_rejected{};
    uint32_t top_rejected_count = 0;
};

class PbrInterceptor {
public:
    void initialize(ModConfig* config, ResidencyManager* residency_mgr);
    void shutdown();
    void set_log_callback(PbrLogCallback cb) noexcept { log_cb_ = cb; }

    // Grace window (~2 seconds / 120 frames) when disabling alloc_info_hook or pbr_trim_enabled
    // so any in-flight Placed resource reserving a 2K slot via GetResourceAllocationInfo still creates 2K.
    void trigger_disable_grace_window();

    [[nodiscard]] bool has_active_trimmed_textures() const noexcept {
        return active_trimmed_count_.load(std::memory_order_relaxed) > 0u;
    }

    [[nodiscard]] bool is_alloc_info_hook_active() const noexcept;

    // ReShade addon_event handlers
    bool on_create_resource(
        reshade::api::resource_desc& desc,
        reshade::api::subresource_data* initial_data);

    void on_init_resource(
        ID3D12Resource* resource,
        const reshade::api::resource_desc& desc);

    void on_destroy_resource(ID3D12Resource* resource);

    bool on_create_resource_view(
        ID3D12Resource* resource,
        reshade::api::resource_view_desc& view_desc);

    bool on_copy_buffer_to_texture(
        reshade::api::command_list* cmd_list,
        reshade::api::resource source,
        uint64_t source_offset,
        uint32_t row_length,
        uint32_t slice_height,
        reshade::api::resource dest,
        uint32_t dest_subresource,
        const reshade::api::subresource_box* dest_box);

    bool on_copy_texture_region(
        reshade::api::command_list* cmd_list,
        reshade::api::resource source,
        uint32_t source_subresource,
        const reshade::api::subresource_box* source_box,
        reshade::api::resource dest,
        uint32_t dest_subresource,
        const reshade::api::subresource_box* dest_box,
        reshade::api::filter_mode filter);

    bool on_copy_resource(
        reshade::api::command_list* cmd_list,
        reshade::api::resource source,
        reshade::api::resource dest);

    bool on_copy_resource_native(
        ID3D12GraphicsCommandList* native_cmd,
        ID3D12Resource* src_res,
        ID3D12Resource* dst_res);

    // Native CommandList vtable CopyTextureRegion & barrier rewriters
    bool on_native_copy_texture_region(
        ID3D12GraphicsCommandList* cmd_list,
        const D3D12_TEXTURE_COPY_LOCATION* dst,
        UINT dst_x,
        UINT dst_y,
        UINT dst_z,
        const D3D12_TEXTURE_COPY_LOCATION* src,
        const D3D12_BOX* src_box,
        PFN_NativeCopyTextureRegion orig_fn);

    bool on_native_discard_resource(
        ID3D12GraphicsCommandList* cmd_list,
        ID3D12Resource* resource,
        const D3D12_DISCARD_REGION* region,
        PFN_NativeDiscardResource orig_fn);

    bool rewrite_legacy_barriers(
        UINT num_barriers,
        const D3D12_RESOURCE_BARRIER* in_barriers,
        D3D12_RESOURCE_BARRIER* out_barriers,
        UINT* out_num_barriers);

    bool rewrite_enhanced_barriers(
        UINT32 num_groups,
        const D3D12_BARRIER_GROUP* in_groups,
        std::vector<D3D12_BARRIER_GROUP>& out_groups,
        std::vector<D3D12_TEXTURE_BARRIER>& out_tex_barriers);

    // Native Device vtable stateless GetResourceAllocationInfo (0/1/2/3) rewriters
    bool rewrite_alloc_descs_v0(
        UINT count,
        const D3D12_RESOURCE_DESC* in_descs,
        D3D12_RESOURCE_DESC* out_descs);

    bool rewrite_alloc_descs_v1(
        UINT count,
        const D3D12_RESOURCE_DESC1* in_descs,
        D3D12_RESOURCE_DESC1* out_descs);

    // Test registration helper for headless D3D12 smoke tests
    void register_trimmed_resource_for_test(
        ID3D12Resource* resource,
        uint32_t orig_width,
        uint32_t orig_height,
        uint16_t orig_levels,
        uint16_t array_layers,
        DXGI_FORMAT fmt,
        bool is_placed,
        bool packed_by_alloc_info);

    [[nodiscard]] PbrInterceptorStats get_stats() const;

private:
    bool is_create_resource_trim_active() const noexcept;
    bool detect_placed_resource(ID3D12Resource* resource) const;
    void record_rejected_diag(
        DXGI_FORMAT dxgi_format,
        uint32_t width,
        uint32_t height,
        uint16_t mips,
        uint16_t layers,
        PbrDiagHeapKind heap_kind,
        PbrRejectReason reason);
    void log_invalid_copy_rate_limited(
        const char* tag,
        DXGI_FORMAT fmt,
        uint32_t orig_w, uint32_t orig_h,
        uint32_t new_w, uint32_t new_h,
        uint32_t src_sub, uint32_t dst_sub,
        uint32_t dst_x, uint32_t dst_y,
        uint32_t fp_w, uint32_t fp_h,
        bool has_src_box);

    struct DiagKey {
        uint32_t format = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint16_t mips = 0;
        uint16_t layers = 1;
        uint8_t heap_kind = 0;
        uint8_t reason = 0;
        bool operator==(const DiagKey& o) const noexcept {
            return format == o.format &&
                width == o.width &&
                height == o.height &&
                mips == o.mips &&
                layers == o.layers &&
                heap_kind == o.heap_kind &&
                reason == o.reason;
        }
    };
    struct DiagKeyHash {
        size_t operator()(const DiagKey& k) const noexcept {
            size_t h = std::hash<uint32_t>{}(k.format);
            h ^= std::hash<uint32_t>{}(k.width) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint32_t>{}(k.height) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint16_t>{}(k.mips) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint16_t>{}(k.layers) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint8_t>{}(k.heap_kind) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<uint8_t>{}(k.reason) + 0x9e3779b9u + (h << 6) + (h >> 2);
            return h;
        }
    };
    struct DiagVal {
        uint32_t count = 0;
        uint64_t single_bytes = 0;
    };

    ModConfig* config_ = nullptr;
    ResidencyManager* residency_mgr_ = nullptr;
    PbrLogCallback log_cb_ = nullptr;

    mutable std::shared_mutex mutex_;
    std::unordered_map<ID3D12Resource*, std::unique_ptr<TrimmedTextureInfo>> registry_;
    std::atomic<uint32_t> active_trimmed_count_{0};

    mutable std::mutex diag_mutex_;
    std::unordered_map<DiagKey, DiagVal, DiagKeyHash> rejected_diag_;

    std::atomic<uint64_t> protected_srgb_ui_count_{0};
    std::atomic<uint64_t> mip0_uploads_dropped_{0};
    std::atomic<uint64_t> pcie_upload_bytes_saved_{0};
    std::atomic<uint64_t> srv_views_remapped_{0};
    std::atomic<uint64_t> copy_tex_regions_remapped_{0};
    std::atomic<uint64_t> barriers_mip0_dropped_{0};
    std::atomic<uint64_t> barriers_subresource_remapped_{0};
    std::atomic<uint64_t> alloc_info_queries_trimmed_{0};
    std::atomic<uint64_t> invalid_copies_dropped_{0};
    std::atomic<uint32_t> diag_log_lines_emitted_{0};
};

} // namespace vram_shield
