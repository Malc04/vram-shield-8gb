#include "core/reshade_pch.hpp"
#include "core/config.hpp"

#include <algorithm>

namespace vram_shield {

namespace {

void load_bool(const char* key, std::atomic<bool>& target) {
    bool val = target.load(std::memory_order_relaxed);
    if (reshade::get_config_value(nullptr, kConfigSection, key, val)) {
        target.store(val, std::memory_order_relaxed);
    }
}

void save_bool(const char* key, const std::atomic<bool>& source) {
    const bool val = source.load(std::memory_order_relaxed);
    reshade::set_config_value(nullptr, kConfigSection, key, val);
}

void load_u32(const char* key, std::atomic<uint32_t>& target, uint32_t min_v, uint32_t max_v) {
    uint32_t val = target.load(std::memory_order_relaxed);
    if (reshade::get_config_value(nullptr, kConfigSection, key, val)) {
        target.store(std::clamp(val, min_v, max_v), std::memory_order_relaxed);
    }
}

void save_u32(const char* key, const std::atomic<uint32_t>& source) {
    const uint32_t val = source.load(std::memory_order_relaxed);
    reshade::set_config_value(nullptr, kConfigSection, key, val);
}

void load_f32(const char* key, std::atomic<float>& target, float min_v, float max_v) {
    float val = target.load(std::memory_order_relaxed);
    if (reshade::get_config_value(nullptr, kConfigSection, key, val)) {
        target.store(std::clamp(val, min_v, max_v), std::memory_order_relaxed);
    }
}

void save_f32(const char* key, const std::atomic<float>& source) {
    const float val = source.load(std::memory_order_relaxed);
    reshade::set_config_value(nullptr, kConfigSection, key, val);
}

} // namespace

void load_config_from_reshade(ModConfig& cfg) {
    load_bool("TelemetryEnabled", cfg.telemetry_enabled);
    load_bool("ShowMiniHud", cfg.show_mini_hud);
    load_f32("SpilloverWarnRatio", cfg.spillover_warn_ratio, 0.70f, 0.99f);

    load_bool("ResidencyEnabled", cfg.residency_enabled);
    load_bool("ProtectDlssFgBuffers", cfg.protect_dlss_fg_buffers);
    load_bool("DemoteSecondaryTextures", cfg.demote_secondary_textures);
    load_u32("LowPriorityThresholdMB", cfg.low_priority_threshold_mb, 1u, 64u);
    load_bool("PlacedHeapHooksEnabled", cfg.placed_heap_hooks_enabled);

    load_bool("PbrTrimEnabled", cfg.pbr_trim_enabled);
    load_bool("TrimBc5Normals", cfg.trim_bc5_normals);
    load_bool("TrimBc4Roughness", cfg.trim_bc4_roughness);
    load_bool("TrimLinearBc7Bc1Orm", cfg.trim_linear_bc7_bc1_orm);
    load_bool("TrimLinearBc3Dxt5nm", cfg.trim_linear_bc3_dxt5nm);
    load_bool("TrimArraysAndCubemaps", cfg.trim_arrays_and_cubemaps);
    load_bool("PbrAllocInfoHookEnabled", cfg.pbr_alloc_info_hook_enabled);
    load_u32("PbrMinTrimDimension", cfg.pbr_min_trim_dimension, 1024u, 8192u);

    load_bool("TightAlignmentEnabled", cfg.tight_alignment_enabled);
}

void save_config_to_reshade(const ModConfig& cfg) {
    save_bool("TelemetryEnabled", cfg.telemetry_enabled);
    save_bool("ShowMiniHud", cfg.show_mini_hud);
    save_f32("SpilloverWarnRatio", cfg.spillover_warn_ratio);

    save_bool("ResidencyEnabled", cfg.residency_enabled);
    save_bool("ProtectDlssFgBuffers", cfg.protect_dlss_fg_buffers);
    save_bool("DemoteSecondaryTextures", cfg.demote_secondary_textures);
    save_u32("LowPriorityThresholdMB", cfg.low_priority_threshold_mb);
    save_bool("PlacedHeapHooksEnabled", cfg.placed_heap_hooks_enabled);

    save_bool("PbrTrimEnabled", cfg.pbr_trim_enabled);
    save_bool("TrimBc5Normals", cfg.trim_bc5_normals);
    save_bool("TrimBc4Roughness", cfg.trim_bc4_roughness);
    save_bool("TrimLinearBc7Bc1Orm", cfg.trim_linear_bc7_bc1_orm);
    save_bool("TrimLinearBc3Dxt5nm", cfg.trim_linear_bc3_dxt5nm);
    save_bool("TrimArraysAndCubemaps", cfg.trim_arrays_and_cubemaps);
    save_bool("PbrAllocInfoHookEnabled", cfg.pbr_alloc_info_hook_enabled);
    save_u32("PbrMinTrimDimension", cfg.pbr_min_trim_dimension);

    save_bool("TightAlignmentEnabled", cfg.tight_alignment_enabled);
}

} // namespace vram_shield
