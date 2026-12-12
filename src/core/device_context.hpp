#pragma once

#include "core/config.hpp"
#include "core/d3d12_vtable.hpp"
#include "modules/pbr_interceptor.hpp"
#include "modules/residency_manager.hpp"
#include "modules/vram_telemetry.hpp"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <atomic>

namespace vram_shield {

// Stored per reshade::api::device via device->create_private_data<DeviceContext>().
struct __declspec(uuid("B4E73070-86A4-4D12-9A21-77F400080001")) DeviceContext {
    ID3D12Device* native_device = nullptr;
    ModConfig* config = nullptr;

    VramTelemetry telemetry;
    ResidencyManager residency;
    PbrInterceptor pbr;

    std::atomic<bool> device_hooks_installed{false};

    ID3D12InfoQueue1* info_queue1 = nullptr;
    DWORD info_queue_cookie = 0;
    std::atomic<uint32_t> info_queue_errors_logged{0};

    TightAlignmentTier tight_alignment_tier = TightAlignmentTier::NotSupported;
    std::atomic<uint64_t> tight_aligned_count{0};
    std::atomic<uint64_t> tight_aligned_fallbacks{0};
    std::atomic<uint64_t> tight_aligned_bytes_saved{0};

    [[nodiscard]] TightAlignmentStats get_tight_alignment_stats() const noexcept {
        TightAlignmentStats s{};
        s.supported_tier = tight_alignment_tier;
        s.tight_aligned_count = tight_aligned_count.load(std::memory_order_relaxed);
        s.tight_aligned_fallbacks = tight_aligned_fallbacks.load(std::memory_order_relaxed);
        s.estimated_padding_bytes_saved = tight_aligned_bytes_saved.load(std::memory_order_relaxed);
        return s;
    }

    bool initialize(ID3D12Device* dev, ModConfig* cfg);
    void shutdown();

    // Installs native ID3D12Device vtable hooks lazily if an optional feature is enabled.
    void ensure_native_device_hooks_installed();

    // Installs native ID3D12GraphicsCommandList(7) barrier hooks on command list creation.
    void on_command_list_initialized(ID3D12GraphicsCommandList* native_cmd_list);
};

} // namespace vram_shield
