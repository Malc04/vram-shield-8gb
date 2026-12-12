#pragma once

#include "core/config.hpp"
#include "core/dx12_formats.hpp"

#include <d3d12.h>
#include <reshade_api_resource.hpp>
#include <wrl/client.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace vram_shield {

enum class ResidencyClass : uint8_t {
    IgnoreCpu = 0,       // UPLOAD / READBACK / Reserved (unknown)
    NeutralSmall = 1,    // Small (< threshold) non-critical resource (NORMAL if Committed; does not block LOW heap)
    SecondaryLow = 2,    // Heavy (>= threshold) secondary streaming texture/buffer (LOW)
    ProtectedNormal = 3, // Raytracing BVH / acceleration structures (NORMAL; locks shared heap >= NORMAL)
    CriticalMax = 4,     // RTV, DSV, critical UAV, DLSS / Streamline / dlssg_for_sm86 FG buffers (MAXIMUM -> HIGH fallback)
};

struct ResidencyClassifyInput {
    reshade::api::resource_type type = reshade::api::resource_type::unknown;
    reshade::api::memory_heap heap = reshade::api::memory_heap::unknown;
    reshade::api::resource_usage usage = reshade::api::resource_usage::undefined;
    reshade::api::resource_usage initial_state = reshade::api::resource_usage::undefined;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t estimated_bytes = 0;
    std::string_view debug_name;
    bool protect_dlss_fg = true;
    bool demote_secondary = true;
    uint64_t low_priority_threshold_bytes = 4ull * 1024ull * 1024ull;
};

// Pure case-insensitive check for Streamline / DLSS / NGX / FSR3 / dlssg_for_sm86 Frame Gen buffers.
bool is_dlss_fg_debug_name(std::string_view name) noexcept;

// Pure deterministic resource residency classifier (unit-tested in CTest).
ResidencyClass classify_resource_for_residency(const ResidencyClassifyInput& in) noexcept;

// Strict monotonic heap priority state machine:
// Once a shared ID3D12Heap hosts ANY CriticalMax resource (RTV/DSV/critical UAV/DLSS-FG),
// the heap is permanently locked at MAXIMUM/HIGH and can NEVER degrade to LOW or NORMAL
// even if many SecondaryLow textures are subsequently placed into the same heap.
struct MonotonicHeapState {
    bool has_critical = false;
    bool has_protected_normal = false;
    bool has_secondary_low = false;

    constexpr void observe(ResidencyClass cls) noexcept {
        switch (cls) {
        case ResidencyClass::CriticalMax:
            has_critical = true;
            break;
        case ResidencyClass::ProtectedNormal:
            has_protected_normal = true;
            break;
        case ResidencyClass::SecondaryLow:
            has_secondary_low = true;
            break;
        default:
            break;
        }
    }

    [[nodiscard]] constexpr D3D12_RESIDENCY_PRIORITY desired_priority() const noexcept {
        if (has_critical) {
            return D3D12_RESIDENCY_PRIORITY_MAXIMUM;
        }
        if (has_protected_normal) {
            return D3D12_RESIDENCY_PRIORITY_NORMAL;
        }
        if (has_secondary_low) {
            return D3D12_RESIDENCY_PRIORITY_LOW;
        }
        return D3D12_RESIDENCY_PRIORITY_NORMAL;
    }
};

struct ResidencyStats {
    uint32_t committed_critical_max_granted = 0;
    uint32_t committed_critical_high_fallback = 0;
    uint32_t committed_normal = 0;
    uint32_t committed_low = 0;
    uint32_t placed_unmanaged_count = 0;
    uint32_t dlss_fg_protected_count = 0;
    uint32_t dynamic_view_promotions = 0;

    uint32_t heaps_tracked = 0;
    uint32_t heaps_critical_max_granted = 0;
    uint32_t heaps_critical_high_fallback = 0;
    uint32_t heaps_normal = 0;
    uint32_t heaps_low = 0;

    uint64_t critical_bytes = 0;
    uint64_t low_bytes = 0;
    uint64_t tracked_staging_bytes = 0;
    bool wddm_maximum_supported = true;
};

struct ResidencyApplyResult {
    bool succeeded = false;
    bool invalid_pageable_placed = false;
    D3D12_RESIDENCY_PRIORITY applied_priority = D3D12_RESIDENCY_PRIORITY_NORMAL;
};

class ResidencyManager {
public:
    ResidencyManager() = default;
    ~ResidencyManager();

    bool initialize(ID3D12Device* native_device, ModConfig* config);
    void shutdown();

    // Native hook callbacks:
    // - on_native_committed_resource_created & on_native_placed_resource_created are always active
    //   passively to maintain a strict positive allowlist of Committed DEFAULT pageables.
    // - on_native_heap_created is active when placed_heap_hooks_enabled == true.
    void on_native_committed_resource_created(
        ID3D12Resource* resource,
        const D3D12_HEAP_PROPERTIES* heap_props,
        D3D12_HEAP_FLAGS heap_flags);
    void on_native_heap_created(ID3D12Heap* heap, const D3D12_HEAP_DESC* desc);
    void on_native_placed_resource_created(ID3D12Heap* heap, ID3D12Resource* resource);

    // ReShade addon_event hooks
    void on_init_resource(
        ID3D12Resource* resource,
        const reshade::api::resource_desc& desc,
        reshade::api::resource_usage initial_state);

    void on_init_resource_view(
        ID3D12Resource* resource,
        reshade::api::resource_usage usage_type);

    void on_destroy_resource(ID3D12Resource* resource);

    // Query helper used by Phase 3 to accurately distinguish Committed vs Placed resources
    [[nodiscard]] bool is_known_placed_resource(ID3D12Resource* resource) const;
    [[nodiscard]] ID3D12Heap* lookup_parent_heap(ID3D12Resource* resource) const;

    // Live ImGui controls
    void reapply_all_priorities();
    void restore_all_to_normal();

    // Direct helper exposed for headless D3D12 smoke verification
    ResidencyApplyResult apply_priority_with_fallback(
        ID3D12Pageable* pageable,
        D3D12_RESIDENCY_PRIORITY desired);

    [[nodiscard]] uint64_t tracked_staging_bytes() const noexcept {
        return tracked_staging_bytes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] ResidencyStats get_stats() const;

    // Called from COM destruction notifier when D3D12 destroys a tracked ID3D12Heap
    void on_heap_destroyed_callback(ID3D12Heap* heap);

private:
    struct CommittedRecord {
        ID3D12Resource* resource = nullptr;
        ResidencyClass res_class = ResidencyClass::NeutralSmall;
        D3D12_RESIDENCY_PRIORITY applied_priority = D3D12_RESIDENCY_PRIORITY_NORMAL;
        uint64_t estimated_bytes = 0;
        bool is_dlss_fg = false;
        bool is_placed = false;
        bool is_staging = false;
    };

    struct HeapRecord {
        ID3D12Heap* heap = nullptr;
        uint64_t size_bytes = 0;
        D3D12_HEAP_FLAGS flags = D3D12_HEAP_FLAG_NONE;
        MonotonicHeapState state{};
        D3D12_RESIDENCY_PRIORITY applied_priority = D3D12_RESIDENCY_PRIORITY_NORMAL;
        bool applied_once = false;
    };

    void promote_heap_locked(HeapRecord& rec, ResidencyClass new_class);

    Microsoft::WRL::ComPtr<ID3D12Device1> device1_;
    ModConfig* config_ = nullptr;
    std::shared_ptr<std::atomic<bool>> alive_flag_;

    mutable std::shared_mutex mutex_;
    std::unordered_set<ID3D12Resource*> committed_default_pageables_;
    std::unordered_map<ID3D12Resource*, CommittedRecord> resources_;
    std::unordered_map<ID3D12Resource*, ID3D12Heap*> placed_to_heap_;
    std::unordered_map<ID3D12Heap*, HeapRecord> heaps_;

    std::atomic<uint64_t> tracked_staging_bytes_{0};
    std::atomic<uint32_t> dlss_fg_protected_count_{0};
    std::atomic<uint32_t> dynamic_view_promotions_{0};
    std::atomic<bool> wddm_maximum_supported_{true};
};

} // namespace vram_shield
