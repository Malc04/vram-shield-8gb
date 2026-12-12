#pragma once

#include <atomic>
#include <cstdint>

namespace vram_shield {

inline constexpr const char* kConfigSection = "RTX3070_VRAM_Shield";

struct PbrConfigSnapshot {
    bool enabled = true;
    bool trim_bc5_normals = true;
    bool trim_bc4_roughness = true;
    bool trim_linear_bc7_bc1_orm = false;     // Optional toggle (OFF by default)
    bool trim_linear_bc3_dxt5nm = false;      // Optional toggle (OFF by default: BC3_UNORM >= 10 mips)
    bool trim_arrays_and_cubemaps = false;    // Optional experimental toggle (OFF by default: depth_or_layers == 1)
    bool alloc_info_hook_enabled = false;     // Optional experimental toggle (OFF by default)
    uint32_t min_trim_dimension = 4096;       // 4096 (4K -> 2K) or 2048 (2K -> 1K)
};

struct ModConfig {
    // Phase 1: DXGI 1.4 VRAM Telemetry
    std::atomic<bool> telemetry_enabled{true};
    std::atomic<bool> show_mini_hud{false};
    std::atomic<float> spillover_warn_ratio{0.90f};

    // Phase 2: ID3D12Device1::SetResidencyPriority Manager
    std::atomic<bool> residency_enabled{true};
    std::atomic<bool> protect_dlss_fg_buffers{true};
    std::atomic<bool> demote_secondary_textures{true};
    std::atomic<uint32_t> low_priority_threshold_mb{4};
    std::atomic<bool> placed_heap_hooks_enabled{false}; // Optional native CreateHeap/CreatePlacedResource hook (OFF by default)

    // Phase 3: Selective PBR Mip-0 Trimmer
    std::atomic<bool> pbr_trim_enabled{true};
    std::atomic<bool> trim_bc5_normals{true};
    std::atomic<bool> trim_bc4_roughness{true};
    std::atomic<bool> trim_linear_bc7_bc1_orm{false};
    std::atomic<bool> trim_linear_bc3_dxt5nm{false};
    std::atomic<bool> trim_arrays_and_cubemaps{false};
    std::atomic<bool> pbr_alloc_info_hook_enabled{false};
    std::atomic<uint32_t> pbr_min_trim_dimension{4096};

    // Grace window QPC timestamp: when disabling pbr_alloc_info_hook_enabled or pbr_trim_enabled
    // while GetResourceAllocationInfo was previously active, keep create_resource trimming
    // active briefly (~2 seconds / 120 frames) so in-flight Placed allocations fit into 2K slots.
    std::atomic<int64_t> create_resource_grace_until_qpc{0};
    std::atomic<bool> alloc_info_ever_trimmed_this_session{false};

    // Phase 4: DX12 Tight Alignment (Experimental, OFF by default)
    std::atomic<bool> tight_alignment_enabled{false};

    [[nodiscard]] PbrConfigSnapshot snapshot_pbr() const noexcept {
        PbrConfigSnapshot s{};
        s.enabled = pbr_trim_enabled.load(std::memory_order_relaxed);
        s.trim_bc5_normals = trim_bc5_normals.load(std::memory_order_relaxed);
        s.trim_bc4_roughness = trim_bc4_roughness.load(std::memory_order_relaxed);
        s.trim_linear_bc7_bc1_orm = trim_linear_bc7_bc1_orm.load(std::memory_order_relaxed);
        s.trim_linear_bc3_dxt5nm = trim_linear_bc3_dxt5nm.load(std::memory_order_relaxed);
        s.trim_arrays_and_cubemaps = trim_arrays_and_cubemaps.load(std::memory_order_relaxed);
        s.alloc_info_hook_enabled = pbr_alloc_info_hook_enabled.load(std::memory_order_relaxed);
        s.min_trim_dimension = pbr_min_trim_dimension.load(std::memory_order_relaxed);
        return s;
    }
};

// Implemented in src/core/config.cpp (linked into .addon64)
void load_config_from_reshade(ModConfig& cfg);
void save_config_to_reshade(const ModConfig& cfg);

} // namespace vram_shield
