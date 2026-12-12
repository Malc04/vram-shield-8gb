#pragma once

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace vram_shield {

enum class VramPressureState : uint8_t {
    Optimal = 0,
    BudgetPressure = 1,
    SpilloverActive = 2,
};

struct VramTelemetrySample {
    uint64_t local_usage_bytes = 0;
    uint64_t local_budget_bytes = 0;
    uint64_t local_available_reservation = 0;
    uint64_t local_current_reservation = 0;

    uint64_t non_local_usage_bytes = 0;
    uint64_t non_local_budget_bytes = 0;

    uint64_t tracked_staging_bytes = 0;      // UPLOAD + READBACK resources legitimately in NON_LOCAL
    uint64_t estimated_spillover_bytes = 0;  // max(0, non_local_usage - tracked_staging_bytes)
    int64_t  non_local_delta_bytes = 0;

    float local_usage_pct = 0.0f;
    float frametime_ms = 0.0f;
    float avg_frametime_ms = 0.0f;
    float p99_frametime_ms = 0.0f;           // 1% worst frametime over rolling window
    uint32_t spillover_spike_events = 0;
    VramPressureState state = VramPressureState::Optimal;
};

// Pure testable pressure & spillover evaluation helper
inline VramPressureState evaluate_vram_pressure(
    uint64_t local_usage_bytes,
    uint64_t local_budget_bytes,
    uint64_t non_local_usage_bytes,
    uint64_t tracked_staging_bytes,
    float warn_ratio,
    float frametime_ms,
    float avg_frametime_ms,
    uint64_t& out_estimated_spillover) noexcept
{
    out_estimated_spillover =
        (non_local_usage_bytes > tracked_staging_bytes)
            ? (non_local_usage_bytes - tracked_staging_bytes)
            : 0ull;

    constexpr uint64_t k32MB = 32ull * 1024ull * 1024ull;
    constexpr uint64_t k64MB = 64ull * 1024ull * 1024ull;

    if (local_budget_bytes > 0u && local_usage_bytes > local_budget_bytes) {
        return VramPressureState::SpilloverActive;
    }

    const bool frametime_spike = (avg_frametime_ms > 0.5f) && (frametime_ms > avg_frametime_ms * 2.0f);
    if (out_estimated_spillover >= k64MB &&
        (frametime_spike || (local_budget_bytes > 0u &&
            static_cast<double>(local_usage_bytes) >= static_cast<double>(local_budget_bytes) * warn_ratio)))
    {
        return VramPressureState::SpilloverActive;
    }

    if (local_budget_bytes > 0u &&
        static_cast<double>(local_usage_bytes) >= static_cast<double>(local_budget_bytes) * warn_ratio)
    {
        return VramPressureState::BudgetPressure;
    }

    if (out_estimated_spillover >= k32MB) {
        return VramPressureState::BudgetPressure;
    }

    return VramPressureState::Optimal;
}

class VramTelemetry {
public:
    static constexpr size_t kHistorySize = 300;

    bool initialize(ID3D12Device* native_device);
    void shutdown();

    // Polls IDXGIAdapter3::QueryVideoMemoryInfo for LOCAL and NON_LOCAL and updates rolling history.
    bool sample(uint64_t tracked_staging_bytes, float warn_ratio);

    [[nodiscard]] bool is_initialized() const noexcept { return adapter3_ != nullptr; }
    [[nodiscard]] const std::string& adapter_name() const noexcept { return adapter_name_; }
    [[nodiscard]] uint64_t dedicated_vram_bytes() const noexcept { return dedicated_vram_bytes_; }
    [[nodiscard]] LUID adapter_luid() const noexcept { return adapter_luid_; }

    VramTelemetrySample get_latest_sample() const;

    // Copies chronologically ordered history buffers for ImGui::PlotLines
    void copy_history(
        std::array<float, kHistorySize>& local_mb_out,
        std::array<float, kHistorySize>& spillover_mb_out,
        std::array<float, kHistorySize>& frametime_ms_out,
        size_t& valid_count_out) const;

private:
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3_;
    LUID adapter_luid_{};
    std::string adapter_name_ = "Unknown Adapter";
    uint64_t dedicated_vram_bytes_ = 0;

    mutable std::mutex mutex_;
    VramTelemetrySample latest_{};
    std::array<float, kHistorySize> local_mb_hist_{};
    std::array<float, kHistorySize> spillover_mb_hist_{};
    std::array<float, kHistorySize> frametime_ms_hist_{};
    size_t hist_cursor_ = 0;
    size_t hist_count_ = 0;

    int64_t qpc_freq_ = 0;
    int64_t last_qpc_ = 0;
    uint64_t prev_non_local_usage_ = 0;
    uint32_t spillover_spikes_ = 0;
};

} // namespace vram_shield
