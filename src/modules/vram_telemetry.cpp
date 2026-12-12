#include "modules/vram_telemetry.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace vram_shield {

namespace {

std::string wide_to_utf8(const wchar_t* wstr) {
    if (wstr == nullptr || wstr[0] == L'\0') {
        return "Unknown GPU";
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return "Unknown GPU";
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

bool VramTelemetry::initialize(ID3D12Device* native_device) {
    shutdown();
    if (native_device == nullptr) {
        return false;
    }

    // Resolve exact adapter via GetAdapterLuid() -> EnumAdapterByLuid()
    // Avoids touching IDXGISwapChain (dlssg_for_sm86 proxy swapchain) and avoids
    // picking Intel UHD / Parsec Virtual Display on multi-adapter systems.
    adapter_luid_ = native_device->GetAdapterLuid();

    Microsoft::WRL::ComPtr<IDXGIFactory4> factory4;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory4))) || !factory4) {
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
    if (FAILED(factory4->EnumAdapterByLuid(adapter_luid_, IID_PPV_ARGS(&adapter3))) || !adapter3) {
        return false;
    }

    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter3->GetDesc1(&desc))) {
        adapter_name_ = wide_to_utf8(desc.Description);
        dedicated_vram_bytes_ = static_cast<uint64_t>(desc.DedicatedVideoMemory);
    }

    adapter3_ = std::move(adapter3);

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    qpc_freq_ = freq.QuadPart;
    last_qpc_ = 0;

    return true;
}

void VramTelemetry::shutdown() {
    std::lock_guard<std::mutex> lock(mutex_);
    adapter3_.Reset();
    adapter_name_ = "Unknown Adapter";
    dedicated_vram_bytes_ = 0;
    latest_ = VramTelemetrySample{};
    local_mb_hist_.fill(0.0f);
    spillover_mb_hist_.fill(0.0f);
    frametime_ms_hist_.fill(0.0f);
    hist_cursor_ = 0;
    hist_count_ = 0;
    last_qpc_ = 0;
    prev_non_local_usage_ = 0;
    spillover_spikes_ = 0;
}

bool VramTelemetry::sample(uint64_t tracked_staging_bytes, float warn_ratio) {
    if (!adapter3_) {
        return false;
    }

    DXGI_QUERY_VIDEO_MEMORY_INFO local_info{};
    DXGI_QUERY_VIDEO_MEMORY_INFO non_local_info{};

    const HRESULT hr_local = adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &local_info);
    const HRESULT hr_non_local = adapter3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &non_local_info);
    if (FAILED(hr_local)) {
        return false;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);

    std::lock_guard<std::mutex> lock(mutex_);

    float dt_ms = 0.0f;
    if (last_qpc_ != 0 && qpc_freq_ > 0) {
        dt_ms = static_cast<float>(static_cast<double>(now.QuadPart - last_qpc_) * 1000.0 / static_cast<double>(qpc_freq_));
        dt_ms = std::clamp(dt_ms, 0.0f, 500.0f);
    }
    last_qpc_ = now.QuadPart;

    const uint64_t non_local_usage = SUCCEEDED(hr_non_local) ? non_local_info.CurrentUsage : 0ull;
    const uint64_t non_local_budget = SUCCEEDED(hr_non_local) ? non_local_info.Budget : 0ull;

    // Rolling frametime statistics
    float avg_ft = dt_ms;
    float p99_ft = dt_ms;
    if (hist_count_ > 0) {
        double sum = 0.0;
        std::vector<float> sorted_ft;
        sorted_ft.reserve(hist_count_);
        for (size_t i = 0; i < hist_count_; ++i) {
            const float v = frametime_ms_hist_[i];
            sum += v;
            sorted_ft.push_back(v);
        }
        avg_ft = static_cast<float>(sum / static_cast<double>(hist_count_));
        std::sort(sorted_ft.begin(), sorted_ft.end());
        const size_t idx99 = std::min(sorted_ft.size() - 1, (sorted_ft.size() * 99) / 100);
        p99_ft = sorted_ft[idx99];
    }

    uint64_t est_spillover = 0;
    const VramPressureState pressure = evaluate_vram_pressure(
        local_info.CurrentUsage,
        local_info.Budget,
        non_local_usage,
        tracked_staging_bytes,
        warn_ratio,
        dt_ms,
        avg_ft,
        est_spillover);

    const int64_t nl_delta = static_cast<int64_t>(non_local_usage) - static_cast<int64_t>(prev_non_local_usage_);
    prev_non_local_usage_ = non_local_usage;

    if (pressure == VramPressureState::SpilloverActive && nl_delta > (4ll * 1024ll * 1024ll)) {
        ++spillover_spikes_;
    }

    VramTelemetrySample s{};
    s.local_usage_bytes = local_info.CurrentUsage;
    s.local_budget_bytes = local_info.Budget;
    s.local_available_reservation = local_info.AvailableForReservation;
    s.local_current_reservation = local_info.CurrentReservation;
    s.non_local_usage_bytes = non_local_usage;
    s.non_local_budget_bytes = non_local_budget;
    s.tracked_staging_bytes = tracked_staging_bytes;
    s.estimated_spillover_bytes = est_spillover;
    s.non_local_delta_bytes = nl_delta;
    s.local_usage_pct = (local_info.Budget > 0u)
        ? static_cast<float>(static_cast<double>(local_info.CurrentUsage) * 100.0 / static_cast<double>(local_info.Budget))
        : 0.0f;
    s.frametime_ms = dt_ms;
    s.avg_frametime_ms = avg_ft;
    s.p99_frametime_ms = p99_ft;
    s.spillover_spike_events = spillover_spikes_;
    s.state = pressure;

    latest_ = s;

    constexpr float kInvMB = 1.0f / (1024.0f * 1024.0f);
    local_mb_hist_[hist_cursor_] = static_cast<float>(local_info.CurrentUsage) * kInvMB;
    spillover_mb_hist_[hist_cursor_] = static_cast<float>(est_spillover) * kInvMB;
    frametime_ms_hist_[hist_cursor_] = dt_ms;
    hist_cursor_ = (hist_cursor_ + 1u) % kHistorySize;
    if (hist_count_ < kHistorySize) {
        ++hist_count_;
    }

    return true;
}

VramTelemetrySample VramTelemetry::get_latest_sample() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_;
}

void VramTelemetry::copy_history(
    std::array<float, kHistorySize>& local_mb_out,
    std::array<float, kHistorySize>& spillover_mb_out,
    std::array<float, kHistorySize>& frametime_ms_out,
    size_t& valid_count_out) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    valid_count_out = hist_count_;
    if (hist_count_ == 0u) {
        return;
    }

    const size_t start = (hist_count_ == kHistorySize) ? hist_cursor_ : 0u;
    for (size_t i = 0; i < hist_count_; ++i) {
        const size_t src = (start + i) % kHistorySize;
        local_mb_out[i] = local_mb_hist_[src];
        spillover_mb_out[i] = spillover_mb_hist_[src];
        frametime_ms_out[i] = frametime_ms_hist_[src];
    }
}

} // namespace vram_shield
