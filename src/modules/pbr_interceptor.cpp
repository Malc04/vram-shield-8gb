#include "modules/pbr_interceptor.hpp"
#include "modules/residency_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace vram_shield {

namespace {

struct PendingTrimContext {
    bool active = false;
    uint32_t orig_width = 0;
    uint32_t orig_height = 0;
    uint16_t orig_levels = 0;
    uint16_t new_levels = 0;
    uint16_t array_layers = 1;
    uint8_t mip_shift = 1;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
    PbrFormatBucket bucket = PbrFormatBucket::None;
    uint64_t bytes_saved = 0;
    bool alloc_info_was_active = false;
};

thread_local PendingTrimContext g_tls_pending_trim{};

struct PendingRejectDiag {
    bool active = false;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t mips = 0;
    uint16_t layers = 1;
    bool is_reserved = false;
    PbrRejectReason reason = PbrRejectReason::None;
};
thread_local PendingRejectDiag g_tls_pending_reject{};
thread_local bool g_tls_in_internal_copy = false;

struct ScopedInternalCopy {
    bool prev = false;
    ScopedInternalCopy() noexcept : prev(g_tls_in_internal_copy) {
        g_tls_in_internal_copy = true;
    }
    ~ScopedInternalCopy() noexcept {
        g_tls_in_internal_copy = prev;
    }
};

uint16_t calc_full_mip_count(uint32_t w, uint32_t h) noexcept {
    uint32_t dim = std::max(w, h);
    if (dim == 0u) {
        return 1u;
    }
    uint16_t levels = 1u;
    while (dim > 1u) {
        dim >>= 1u;
        ++levels;
    }
    return levels;
}

TextureCandidateDesc to_candidate_desc(const reshade::api::resource_desc& desc) noexcept {
    using reshade::api::resource_flags;
    using reshade::api::resource_usage;

    TextureCandidateDesc out{};
    out.is_texture_2d = (desc.type == reshade::api::resource_type::texture_2d);
    out.is_gpu_only_standard_layout =
        (desc.heap == reshade::api::memory_heap::default_) &&
        ((desc.flags & resource_flags::sparse_binding) == resource_flags::none);
    if (out.is_texture_2d) {
        out.width = desc.texture.width;
        out.height = desc.texture.height;
        out.depth_or_layers = desc.texture.depth_or_layers;
        out.mip_levels = desc.texture.levels;
        out.sample_count = desc.texture.samples;
        out.dxgi_format = reshade_to_dxgi_format(desc.texture.format);
        out.is_cube_compatible = (desc.flags & resource_flags::cube_compatible) != resource_flags::none;
    }
    out.has_rt_ds_uav_flags =
        (desc.usage & (resource_usage::render_target | resource_usage::depth_stencil | resource_usage::unordered_access)) !=
        resource_usage::undefined;
    return out;
}

template <typename TD3D12Desc>
TextureCandidateDesc d3d12_desc_to_candidate(const TD3D12Desc& d) noexcept {
    TextureCandidateDesc out{};
    out.is_texture_2d = (d.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D);
    out.is_gpu_only_standard_layout = (d.Layout == D3D12_TEXTURE_LAYOUT_UNKNOWN);
    out.width = static_cast<uint32_t>(d.Width);
    out.height = d.Height;
    out.depth_or_layers = d.DepthOrArraySize;
    out.mip_levels = (d.MipLevels == 0u && out.is_texture_2d)
        ? calc_full_mip_count(out.width, out.height)
        : d.MipLevels;
    out.sample_count = static_cast<uint16_t>(d.SampleDesc.Count);
    out.dxgi_format = d.Format;
    out.is_cube_compatible = false; // In D3D12 cubemaps are 2D textures with DepthOrArraySize >= 6
    out.has_rt_ds_uav_flags =
        (d.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
                    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) != 0;
    return out;
}

int64_t query_qpc_now() noexcept {
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return now.QuadPart;
}

int64_t query_qpc_freq() noexcept {
    static const int64_t freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    return freq;
}

uint32_t block_aligned_mip_dim(uint32_t base_dim, uint32_t mip_idx, uint32_t block_dim) noexcept {
    const uint32_t raw = (base_dim >> mip_idx) > 0u ? (base_dim >> mip_idx) : 1u;
    return ((raw + block_dim - 1u) / block_dim) * block_dim;
}

bool validate_copy_box_2d(
    const D3D12_BOX* box,
    uint32_t src_w_aligned,
    uint32_t src_h_aligned,
    uint32_t block_dim,
    uint32_t& out_copy_w,
    uint32_t& out_copy_h) noexcept
{
    if (box == nullptr) {
        if (src_w_aligned == 0u || src_h_aligned == 0u) {
            return false;
        }
        out_copy_w = src_w_aligned;
        out_copy_h = src_h_aligned;
        return true;
    }
    if (box->left >= box->right || box->top >= box->bottom || box->front >= box->back || box->back > 1u) {
        return false;
    }
    if (box->right > src_w_aligned || box->bottom > src_h_aligned) {
        return false;
    }
    if (block_dim > 1u) {
        if ((box->left % block_dim) != 0u || (box->top % block_dim) != 0u ||
            (box->right % block_dim) != 0u || (box->bottom % block_dim) != 0u)
        {
            return false;
        }
    }
    out_copy_w = box->right - box->left;
    out_copy_h = box->bottom - box->top;
    return true;
}

bool validate_dst_region_2d(
    uint32_t dst_x,
    uint32_t dst_y,
    uint32_t dst_z,
    uint32_t copy_w,
    uint32_t copy_h,
    uint32_t dst_w_aligned,
    uint32_t dst_h_aligned,
    uint32_t block_dim) noexcept
{
    if (dst_z != 0u) {
        return false;
    }
    if (block_dim > 1u) {
        if ((dst_x % block_dim) != 0u || (dst_y % block_dim) != 0u) {
            return false;
        }
    }
    return (static_cast<uint64_t>(dst_x) + copy_w <= dst_w_aligned) &&
           (static_cast<uint64_t>(dst_y) + copy_h <= dst_h_aligned);
}

} // namespace

void PbrInterceptor::initialize(ModConfig* config, ResidencyManager* residency_mgr) {
    shutdown();
    config_ = config;
    residency_mgr_ = residency_mgr;
}

void PbrInterceptor::shutdown() {
    {
        std::unique_lock<std::shared_mutex> lock(mutex_);
        registry_.clear();
        active_trimmed_count_.store(0u, std::memory_order_release);
    }
    {
        std::lock_guard<std::mutex> dlock(diag_mutex_);
        rejected_diag_.clear();
    }
    config_ = nullptr;
    residency_mgr_ = nullptr;
    log_cb_ = nullptr;
    invalid_copies_dropped_.store(0u, std::memory_order_relaxed);
    diag_log_lines_emitted_.store(0u, std::memory_order_relaxed);
    g_tls_pending_trim = PendingTrimContext{};
    g_tls_pending_reject = PendingRejectDiag{};
    g_tls_in_internal_copy = false;
}

void PbrInterceptor::log_invalid_copy_rate_limited(
    const char* tag,
    DXGI_FORMAT fmt,
    uint32_t orig_w, uint32_t orig_h,
    uint32_t new_w, uint32_t new_h,
    uint32_t src_sub, uint32_t dst_sub,
    uint32_t dst_x, uint32_t dst_y,
    uint32_t fp_w, uint32_t fp_h,
    bool has_src_box)
{
    if (log_cb_ == nullptr) {
        return;
    }
    if (diag_log_lines_emitted_.fetch_add(1u, std::memory_order_relaxed) >= 15u) {
        return;
    }
    const char* fmt_name = dxgi_format_short_name(fmt);
    char fmt_buf[32]{};
    if (fmt_name == nullptr) {
        std::snprintf(fmt_buf, sizeof(fmt_buf), "DXGI(%u)", static_cast<unsigned int>(fmt));
        fmt_name = fmt_buf;
    }
    char msg[256]{};
    std::snprintf(
        msg, sizeof(msg),
        "[VRAM Shield][PBR %s] fmt=%s orig=%ux%u->new=%ux%u src_sub=%u dst_sub=%u dst=(%u,%u) fp=%ux%u src_box=%s",
        tag ? tag : "Copy",
        fmt_name,
        orig_w, orig_h,
        new_w, new_h,
        src_sub, dst_sub,
        dst_x, dst_y,
        fp_w, fp_h,
        has_src_box ? "yes" : "no");
    log_cb_(msg);
}

void PbrInterceptor::record_rejected_diag(
    DXGI_FORMAT dxgi_format,
    uint32_t width,
    uint32_t height,
    uint16_t mips,
    uint16_t layers,
    PbrDiagHeapKind heap_kind,
    PbrRejectReason reason)
{
    DiagKey key{
        static_cast<uint32_t>(dxgi_format),
        width,
        height,
        mips,
        layers,
        static_cast<uint8_t>(heap_kind),
        static_cast<uint8_t>(reason)
    };
    std::lock_guard<std::mutex> dlock(diag_mutex_);
    auto it = rejected_diag_.find(key);
    if (it != rejected_diag_.end()) {
        ++it->second.count;
        return;
    }
    if (rejected_diag_.size() < 512u) {
        const uint64_t single_bytes = compute_texture2d_mip_chain_bytes(
            dxgi_format, width, height, mips, layers);
        rejected_diag_.emplace(key, DiagVal{1u, single_bytes});
    }
}

void PbrInterceptor::trigger_disable_grace_window() {
    if (config_ == nullptr) {
        return;
    }
    if (config_->alloc_info_ever_trimmed_this_session.load(std::memory_order_relaxed)) {
        const int64_t two_sec_ticks = query_qpc_freq() * 2;
        config_->create_resource_grace_until_qpc.store(query_qpc_now() + two_sec_ticks, std::memory_order_release);
    }
}

bool PbrInterceptor::is_alloc_info_hook_active() const noexcept {
    if (config_ == nullptr) {
        return false;
    }
    return config_->pbr_trim_enabled.load(std::memory_order_relaxed) &&
           config_->pbr_alloc_info_hook_enabled.load(std::memory_order_relaxed);
}

bool PbrInterceptor::is_create_resource_trim_active() const noexcept {
    if (config_ == nullptr) {
        return false;
    }
    if (config_->pbr_trim_enabled.load(std::memory_order_relaxed)) {
        return true;
    }
    const int64_t grace_until = config_->create_resource_grace_until_qpc.load(std::memory_order_acquire);
    return (grace_until > 0 && query_qpc_now() < grace_until);
}

bool PbrInterceptor::detect_placed_resource(ID3D12Resource* resource) const {
    if (resource == nullptr || residency_mgr_ == nullptr) {
        return false;
    }
    return residency_mgr_->is_known_placed_resource(resource);
}

bool PbrInterceptor::on_create_resource(
    reshade::api::resource_desc& desc,
    reshade::api::subresource_data* initial_data)
{
    g_tls_pending_trim.active = false;
    g_tls_pending_reject.active = false;
    if (!is_create_resource_trim_active() || config_ == nullptr) {
        return false;
    }

    const PbrConfigSnapshot cfg = config_->snapshot_pbr();
    const TextureCandidateDesc cand = to_candidate_desc(desc);
    const PbrEvaluation eval = evaluate_pbr_trim_candidate(cand, cfg);

    if (eval.result == PbrCandidateResult::ProtectedSrgbOrUi) {
        protected_srgb_ui_count_.fetch_add(1u, std::memory_order_relaxed);
    }
    if (eval.result != PbrCandidateResult::TrimEligible) {
        const bool is_relevant_heap =
            (desc.heap == reshade::api::memory_heap::default_) ||
            (desc.heap == reshade::api::memory_heap::unknown);
        const uint32_t max_dim = std::max(cand.width, cand.height);
        if (desc.type == reshade::api::resource_type::texture_2d &&
            is_relevant_heap &&
            !cand.has_rt_ds_uav_flags &&
            max_dim >= 1024u)
        {
            g_tls_pending_reject.active = true;
            g_tls_pending_reject.dxgi_format = cand.dxgi_format;
            g_tls_pending_reject.width = cand.width;
            g_tls_pending_reject.height = cand.height;
            g_tls_pending_reject.mips = cand.mip_levels;
            g_tls_pending_reject.layers = cand.depth_or_layers;
            g_tls_pending_reject.is_reserved =
                (desc.heap == reshade::api::memory_heap::unknown) ||
                ((desc.flags & reshade::api::resource_flags::sparse_binding) != reshade::api::resource_flags::none);
            g_tls_pending_reject.reason = eval.reason;
        }
        return false;
    }

    const uint32_t orig_w = desc.texture.width;
    const uint32_t orig_h = desc.texture.height;
    const uint16_t orig_levels = desc.texture.levels;
    const uint8_t shift = eval.mip_shift;
    const uint16_t new_levels = static_cast<uint16_t>(orig_levels - shift);
    const uint16_t layers = desc.texture.depth_or_layers > 0u ? desc.texture.depth_or_layers : 1u;

    desc.texture.width = orig_w >> shift;
    desc.texture.height = orig_h >> shift;
    desc.texture.levels = new_levels;

    // Shift initial_data if present (mostly D3D11/cross-API; in D3D12 ReShade passes nullptr)
    if (initial_data != nullptr) {
        for (uint16_t slice = 0; slice < layers; ++slice) {
            for (uint16_t m = 0; m < new_levels; ++m) {
                initial_data[slice * new_levels + m] = initial_data[slice * orig_levels + (m + shift)];
            }
        }
    }

    g_tls_pending_trim.active = true;
    g_tls_pending_trim.orig_width = orig_w;
    g_tls_pending_trim.orig_height = orig_h;
    g_tls_pending_trim.orig_levels = orig_levels;
    g_tls_pending_trim.new_levels = new_levels;
    g_tls_pending_trim.array_layers = layers;
    g_tls_pending_trim.mip_shift = shift;
    g_tls_pending_trim.dxgi_format = cand.dxgi_format;
    g_tls_pending_trim.bucket = eval.bucket;
    g_tls_pending_trim.bytes_saved = eval.mip0_bytes_saved;
    g_tls_pending_trim.alloc_info_was_active = cfg.alloc_info_hook_enabled;
    return true;
}

void PbrInterceptor::on_init_resource(
    ID3D12Resource* resource,
    const reshade::api::resource_desc& desc)
{
    if (g_tls_pending_reject.active) {
        const PendingRejectDiag rej = g_tls_pending_reject;
        g_tls_pending_reject.active = false;
        if (resource != nullptr) {
            PbrDiagHeapKind heap_kind = PbrDiagHeapKind::GpuOnly;
            if (rej.is_reserved) {
                heap_kind = PbrDiagHeapKind::Reserved;
            } else if (detect_placed_resource(resource)) {
                heap_kind = PbrDiagHeapKind::Placed;
            }
            record_rejected_diag(
                rej.dxgi_format,
                rej.width,
                rej.height,
                rej.mips,
                rej.layers,
                heap_kind,
                rej.reason);
        }
        return;
    }
    if (!g_tls_pending_trim.active) {
        return;
    }
    const PendingTrimContext pending = g_tls_pending_trim;
    g_tls_pending_trim.active = false;
    g_tls_pending_reject.active = false;

    if (resource == nullptr) {
        return;
    }
    // Sanity-verify the created resource matches our trimmed dimensions
    if (desc.type != reshade::api::resource_type::texture_2d ||
        desc.texture.width != (pending.orig_width >> pending.mip_shift) ||
        desc.texture.height != (pending.orig_height >> pending.mip_shift) ||
        desc.texture.levels != pending.new_levels)
    {
        return;
    }

    auto info = std::make_unique<TrimmedTextureInfo>();
    info->orig_width = pending.orig_width;
    info->orig_height = pending.orig_height;
    info->orig_levels = pending.orig_levels;
    info->new_levels = pending.new_levels;
    info->array_layers = pending.array_layers;
    info->mip_shift = pending.mip_shift;
    info->dxgi_format = pending.dxgi_format;
    info->bucket = pending.bucket;
    info->bytes_saved = pending.bytes_saved;
    info->is_placed = detect_placed_resource(resource);
    info->packed_by_alloc_info = info->is_placed && pending.alloc_info_was_active;

    std::unique_lock<std::shared_mutex> lock(mutex_);
    registry_[resource] = std::move(info);
    active_trimmed_count_.store(static_cast<uint32_t>(registry_.size()), std::memory_order_release);
}

void PbrInterceptor::on_destroy_resource(ID3D12Resource* resource) {
    if (resource == nullptr || !has_active_trimmed_textures()) {
        return;
    }
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (registry_.erase(resource) > 0u) {
        active_trimmed_count_.store(static_cast<uint32_t>(registry_.size()), std::memory_order_release);
    }
}

bool PbrInterceptor::on_create_resource_view(
    ID3D12Resource* resource,
    reshade::api::resource_view_desc& view_desc)
{
    if (resource == nullptr || !has_active_trimmed_textures()) {
        return false;
    }
    // CRITICAL: When game calls CreateShaderResourceView(res, nullptr, dst), ReShade converts
    // nullptr to resource_view_type::unknown. We MUST return false so ReShade keeps pDesc = nullptr!
    using reshade::api::resource_view_type;
    if (view_desc.type != resource_view_type::texture_2d &&
        view_desc.type != resource_view_type::texture_2d_array &&
        view_desc.type != resource_view_type::texture_cube &&
        view_desc.type != resource_view_type::texture_cube_array)
    {
        return false;
    }

    uint16_t orig_levels = 0;
    uint16_t new_levels = 0;
    uint8_t mip_shift = 1;
    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto it = registry_.find(resource);
        if (it == registry_.end()) {
            return false;
        }
        orig_levels = it->second->orig_levels;
        new_levels = it->second->new_levels;
        mip_shift = it->second->mip_shift;
    }

    if (remap_trimmed_srv_mip_range(
            view_desc.texture.first_level,
            view_desc.texture.levels,
            orig_levels,
            new_levels,
            mip_shift))
    {
        srv_views_remapped_.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }
    return false;
}

bool PbrInterceptor::on_copy_buffer_to_texture(
    reshade::api::command_list* cmd_list,
    reshade::api::resource source,
    uint64_t source_offset,
    uint32_t row_length,
    uint32_t slice_height,
    reshade::api::resource dest,
    uint32_t dest_subresource,
    const reshade::api::subresource_box* dest_box)
{
    if (!has_active_trimmed_textures() || cmd_list == nullptr || dest.handle == 0u) {
        return false;
    }

    auto* dst_res = reinterpret_cast<ID3D12Resource*>(dest.handle);
    uint32_t orig_w = 0, orig_h = 0;
    uint16_t orig_levels = 0, new_levels = 0, array_layers = 1;
    uint8_t mip_shift = 1;
    DXGI_FORMAT dxgi_fmt = DXGI_FORMAT_UNKNOWN;
    UploadIndexingMode mode = UploadIndexingMode::Unknown;

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto it = registry_.find(dst_res);
        if (it == registry_.end()) {
            return false;
        }
        TrimmedTextureInfo& info = *it->second;
        orig_w = info.orig_width;
        orig_h = info.orig_height;
        orig_levels = info.orig_levels;
        new_levels = info.new_levels;
        array_layers = info.array_layers;
        mip_shift = info.mip_shift;
        dxgi_fmt = info.dxgi_format;

        mode = static_cast<UploadIndexingMode>(info.upload_mode.load(std::memory_order_relaxed));
        if (mode == UploadIndexingMode::Unknown) {
            const uint32_t total_new_subs = static_cast<uint32_t>(new_levels) * array_layers;
            if (dest_subresource >= total_new_subs) {
                mode = UploadIndexingMode::OriginalMips;
                info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
            } else {
                const uint32_t mip_candidate = dest_subresource % orig_levels;
                const auto bi = get_dxgi_format_block_info(dxgi_fmt);
                const uint32_t expected_orig_w = block_aligned_mip_dim(orig_w, mip_candidate, bi.block_dim);
                const uint32_t expected_new_w = block_aligned_mip_dim(orig_w >> mip_shift, mip_candidate, bi.block_dim);
                const uint32_t observed_w = (row_length > 0u) ? row_length : (dest_box ? dest_box->width() : 0u);

                if (observed_w > 0u && expected_orig_w != expected_new_w) {
                    if (observed_w == expected_orig_w) {
                        mode = UploadIndexingMode::OriginalMips;
                        info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
                    } else if (observed_w == expected_new_w) {
                        mode = UploadIndexingMode::AdaptedMips;
                        info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
                    }
                }
            }
        }
    }

    if (mode == UploadIndexingMode::AdaptedMips) {
        return false; // Engine queried GetDesc() and already uploads adapted 2K mips
    }

    // Default Unknown -> OriginalMips because caller's const D3D12_RESOURCE_DESC* was never mutated
    const auto remap = remap_legacy_subresource(dest_subresource, orig_levels, new_levels, array_layers, mip_shift);
    if (remap.action == SubresourceRemapAction::DropMip0) {
        mip0_uploads_dropped_.fetch_add(1u, std::memory_order_relaxed);
        pcie_upload_bytes_saved_.fetch_add(
            compute_texture2d_mip_bytes(dxgi_fmt, orig_w, orig_h, 0u),
            std::memory_order_relaxed);
        return true; // Discard Mip 0 upload!
    }

    if (remap.action == SubresourceRemapAction::Remap) {
        const uint32_t new_mip = remap.new_subresource % new_levels;
        const auto bi = get_dxgi_format_block_info(dxgi_fmt);
        const uint32_t expected_w = block_aligned_mip_dim(orig_w >> mip_shift, new_mip, bi.block_dim);
        const uint32_t expected_h = block_aligned_mip_dim(orig_h >> mip_shift, new_mip, bi.block_dim);

        const bool is_full_subresource =
            dest_box == nullptr ||
            (dest_box->left == 0u && dest_box->top == 0u && dest_box->front == 0u &&
             dest_box->width() == expected_w && dest_box->height() == expected_h);

        cmd_list->copy_buffer_to_texture(
            source,
            source_offset,
            row_length,
            slice_height,
            dest,
            remap.new_subresource,
            is_full_subresource ? nullptr : dest_box);
        return true; // Suppress original out-of-range subresource copy
    }

    return false;
}

bool PbrInterceptor::on_copy_texture_region(
    reshade::api::command_list* cmd_list,
    reshade::api::resource source,
    uint32_t source_subresource,
    const reshade::api::subresource_box* source_box,
    reshade::api::resource dest,
    uint32_t dest_subresource,
    const reshade::api::subresource_box* dest_box,
    reshade::api::filter_mode filter)
{
    if (g_tls_in_internal_copy || !has_active_trimmed_textures() || cmd_list == nullptr) {
        return false;
    }

    auto* src_res = reinterpret_cast<ID3D12Resource*>(source.handle);
    auto* dst_res = reinterpret_cast<ID3D12Resource*>(dest.handle);

    bool src_trimmed = false;
    bool dst_trimmed = false;
    LegacySubresourceRemapResult src_remap{SubresourceRemapAction::KeepUnchanged, source_subresource};
    LegacySubresourceRemapResult dst_remap{SubresourceRemapAction::KeepUnchanged, dest_subresource};

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        if (src_res != nullptr) {
            auto sit = registry_.find(src_res);
            if (sit != registry_.end()) {
                src_trimmed = true;
                const auto& si = *sit->second;
                src_remap = remap_legacy_subresource(source_subresource, si.orig_levels, si.new_levels, si.array_layers, si.mip_shift);
            }
        }
        if (dst_res != nullptr) {
            auto dit = registry_.find(dst_res);
            if (dit != registry_.end()) {
                dst_trimmed = true;
                const auto& di = *dit->second;
                dst_remap = remap_legacy_subresource(dest_subresource, di.orig_levels, di.new_levels, di.array_layers, di.mip_shift);
            }
        }
    }

    if (!src_trimmed && !dst_trimmed) {
        return false;
    }

    // If either side refers to the dropped Mip 0, suppress this copy safely
    if (src_remap.action == SubresourceRemapAction::DropMip0 ||
        dst_remap.action == SubresourceRemapAction::DropMip0)
    {
        mip0_uploads_dropped_.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    const uint32_t final_src_sub = (src_remap.action == SubresourceRemapAction::Remap) ? src_remap.new_subresource : source_subresource;
    const uint32_t final_dst_sub = (dst_remap.action == SubresourceRemapAction::Remap) ? dst_remap.new_subresource : dest_subresource;

    cmd_list->copy_texture_region(source, final_src_sub, source_box, dest, final_dst_sub, dest_box, filter);
    copy_tex_regions_remapped_.fetch_add(1u, std::memory_order_relaxed);
    return true;
}

bool PbrInterceptor::on_copy_resource(
    reshade::api::command_list* cmd_list,
    reshade::api::resource source,
    reshade::api::resource dest)
{
    if (g_tls_in_internal_copy || !has_active_trimmed_textures() || cmd_list == nullptr) {
        return false;
    }

    auto* native_cmd = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
    auto* src_res = reinterpret_cast<ID3D12Resource*>(source.handle);
    auto* dst_res = reinterpret_cast<ID3D12Resource*>(dest.handle);
    return on_copy_resource_native(native_cmd, src_res, dst_res);
}

bool PbrInterceptor::on_copy_resource_native(
    ID3D12GraphicsCommandList* native_cmd,
    ID3D12Resource* src_res,
    ID3D12Resource* dst_res)
{
    if (g_tls_in_internal_copy || !has_active_trimmed_textures() || native_cmd == nullptr) {
        return false;
    }

    uint16_t src_new_levels = 0, dst_new_levels = 0;
    uint16_t layers = 1;
    uint8_t src_shift = 0, dst_shift = 0;

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto sit = registry_.find(src_res);
        if (sit != registry_.end()) {
            src_new_levels = sit->second->new_levels;
            layers = sit->second->array_layers;
            src_shift = sit->second->mip_shift;
        }
        auto dit = registry_.find(dst_res);
        if (dit != registry_.end()) {
            dst_new_levels = dit->second->new_levels;
            layers = dit->second->array_layers;
            dst_shift = dit->second->mip_shift;
        }
    }

    // If neither or both were trimmed with identical mip_shift, native CopyResource succeeds directly
    if (src_shift == dst_shift) {
        return false;
    }

    // One side has a higher mip_shift (smaller top-level dimensions) than the other:
    // Copy the matching common mip chain subresource-by-subresource directly via native CopyTextureRegion
    // (preserving pSrcBox = nullptr so 2x2/1x1 BCn mips never get an unaligned D3D12_BOX).
    const bool src_is_smaller = (src_shift > dst_shift);
    const uint8_t rel_shift = src_is_smaller
        ? static_cast<uint8_t>(src_shift - dst_shift)
        : static_cast<uint8_t>(dst_shift - src_shift);
    uint16_t common_levels = src_is_smaller ? src_new_levels : dst_new_levels;
    uint16_t big_levels = static_cast<uint16_t>(common_levels + rel_shift);

    if (src_res != nullptr && dst_res != nullptr) {
        const D3D12_RESOURCE_DESC sdesc = src_res->GetDesc();
        const D3D12_RESOURCE_DESC ddesc = dst_res->GetDesc();
        const bool dims_valid =
            sdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            ddesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
            sdesc.MipLevels > 0u && ddesc.MipLevels > 0u &&
            sdesc.DepthOrArraySize == ddesc.DepthOrArraySize &&
            sdesc.DepthOrArraySize == layers;
        bool mip_chain_valid = false;
        if (dims_valid) {
            const D3D12_RESOURCE_DESC& small_desc = src_is_smaller ? sdesc : ddesc;
            const D3D12_RESOURCE_DESC& big_desc = src_is_smaller ? ddesc : sdesc;
            common_levels = small_desc.MipLevels;
            big_levels = big_desc.MipLevels;
            const UINT64 expected_w = std::max<UINT64>(1ull, big_desc.Width >> rel_shift);
            const UINT expected_h = std::max<UINT>(1u, big_desc.Height >> rel_shift);
            mip_chain_valid =
                big_levels >= static_cast<uint16_t>(common_levels + rel_shift) &&
                small_desc.Width == expected_w &&
                small_desc.Height == expected_h;
        }
        if (!dims_valid || !mip_chain_valid) {
            invalid_copies_dropped_.fetch_add(1u, std::memory_order_relaxed);
            log_invalid_copy_rate_limited(
                "CopyResource",
                sdesc.Format,
                static_cast<uint32_t>(sdesc.Width), sdesc.Height,
                static_cast<uint32_t>(ddesc.Width), ddesc.Height,
                sdesc.MipLevels, ddesc.MipLevels,
                0u, 0u, 0u, 0u, false);
            return true;
        }
    }

    ScopedInternalCopy internal_guard;
    for (uint16_t slice = 0; slice < layers; ++slice) {
        for (uint16_t m = 0; m < common_levels; ++m) {
            D3D12_TEXTURE_COPY_LOCATION src_loc{};
            src_loc.pResource = src_res;
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src_loc.SubresourceIndex = src_is_smaller ? (m + slice * common_levels) : ((m + rel_shift) + slice * big_levels);

            D3D12_TEXTURE_COPY_LOCATION dst_loc{};
            dst_loc.pResource = dst_res;
            dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst_loc.SubresourceIndex = src_is_smaller ? ((m + rel_shift) + slice * big_levels) : (m + slice * common_levels);

            native_cmd->CopyTextureRegion(&dst_loc, 0u, 0u, 0u, &src_loc, nullptr);
        }
    }
    copy_tex_regions_remapped_.fetch_add(static_cast<uint64_t>(common_levels) * layers, std::memory_order_relaxed);
    return true;
}

bool PbrInterceptor::on_native_copy_texture_region(
    ID3D12GraphicsCommandList* cmd_list,
    const D3D12_TEXTURE_COPY_LOCATION* dst,
    UINT dst_x,
    UINT dst_y,
    UINT dst_z,
    const D3D12_TEXTURE_COPY_LOCATION* src,
    const D3D12_BOX* src_box,
    PFN_NativeCopyTextureRegion orig_fn)
{
    if (g_tls_in_internal_copy || !has_active_trimmed_textures() || cmd_list == nullptr || dst == nullptr || src == nullptr || orig_fn == nullptr) {
        return false;
    }

    // Case A: Buffer -> Texture upload (PLACED_FOOTPRINT -> SUBRESOURCE_INDEX)
    // Preserves pSrc->PlacedFootprint (RowPitch, Offset, Format) and pSrcBox (including nullptr for 2x2/1x1 BCn mips).
    if (src->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
        dst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        dst->pResource != nullptr)
    {
        uint32_t orig_w = 0, orig_h = 0;
        uint16_t orig_levels = 0, new_levels = 0, array_layers = 1;
        uint8_t mip_shift = 1;
        DXGI_FORMAT dxgi_fmt = DXGI_FORMAT_UNKNOWN;
        UploadIndexingMode mode = UploadIndexingMode::Unknown;
        const bool is_partial_upload = (src_box != nullptr) || (dst_x != 0u) || (dst_y != 0u) || (dst_z != 0u);

        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            auto it = registry_.find(dst->pResource);
            if (it == registry_.end()) {
                return false;
            }
            TrimmedTextureInfo& info = *it->second;
            orig_w = info.orig_width;
            orig_h = info.orig_height;
            orig_levels = info.orig_levels;
            new_levels = info.new_levels;
            array_layers = info.array_layers;
            mip_shift = info.mip_shift;
            dxgi_fmt = info.dxgi_format;

            mode = static_cast<UploadIndexingMode>(info.upload_mode.load(std::memory_order_relaxed));
            if (mode == UploadIndexingMode::Unknown) {
                const uint32_t total_new_subs = static_cast<uint32_t>(new_levels) * array_layers;
                if (dst->SubresourceIndex >= total_new_subs) {
                    mode = UploadIndexingMode::OriginalMips;
                    info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
                } else if (!is_partial_upload) {
                    const uint32_t mip_candidate = dst->SubresourceIndex % orig_levels;
                    const auto bi = get_dxgi_format_block_info(dxgi_fmt);
                    const uint32_t expected_orig_w = block_aligned_mip_dim(orig_w, mip_candidate, bi.block_dim);
                    const uint32_t expected_new_w = block_aligned_mip_dim(orig_w >> mip_shift, mip_candidate, bi.block_dim);
                    const uint32_t observed_w = src->PlacedFootprint.Footprint.Width;

                    if (observed_w > 0u && expected_orig_w != expected_new_w) {
                        if (observed_w == expected_orig_w) {
                            mode = UploadIndexingMode::OriginalMips;
                            info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
                        } else if (observed_w == expected_new_w) {
                            mode = UploadIndexingMode::AdaptedMips;
                            info.upload_mode.store(static_cast<uint8_t>(mode), std::memory_order_relaxed);
                        }
                    }
                }
            }
        }

        LegacySubresourceRemapResult remap{SubresourceRemapAction::KeepUnchanged, dst->SubresourceIndex};
        if (mode != UploadIndexingMode::AdaptedMips) {
            remap = remap_legacy_subresource(
                dst->SubresourceIndex, orig_levels, new_levels, array_layers, mip_shift);
            if (remap.action == SubresourceRemapAction::DropMip0) {
                const uint32_t dropped_mip = (orig_levels > 0u) ? (dst->SubresourceIndex % orig_levels) : 0u;
                mip0_uploads_dropped_.fetch_add(1u, std::memory_order_relaxed);
                pcie_upload_bytes_saved_.fetch_add(
                    compute_texture2d_mip_bytes(dxgi_fmt, orig_w, orig_h, dropped_mip),
                    std::memory_order_relaxed);
                return true;
            }
        }

        const uint32_t final_dst_sub =
            (mode != UploadIndexingMode::AdaptedMips && remap.action == SubresourceRemapAction::Remap)
                ? remap.new_subresource
                : dst->SubresourceIndex;
        const uint32_t total_new_subs = static_cast<uint32_t>(new_levels) * array_layers;
        const uint32_t new_w = std::max<uint32_t>(1u, orig_w >> mip_shift);
        const uint32_t new_h = std::max<uint32_t>(1u, orig_h >> mip_shift);
        const auto bi = get_dxgi_format_block_info(dxgi_fmt);
        const uint32_t fp_w = src->PlacedFootprint.Footprint.Width;
        const uint32_t fp_h = src->PlacedFootprint.Footprint.Height;

        bool bounds_ok = (new_levels > 0u) && (final_dst_sub < total_new_subs);
        if (bounds_ok) {
            const uint32_t new_mip = final_dst_sub % new_levels;
            const uint32_t dst_mip_w_aligned = block_aligned_mip_dim(new_w, new_mip, bi.block_dim);
            const uint32_t dst_mip_h_aligned = block_aligned_mip_dim(new_h, new_mip, bi.block_dim);
            uint32_t copy_w = 0u, copy_h = 0u;
            bounds_ok =
                validate_copy_box_2d(src_box, fp_w, fp_h, bi.block_dim, copy_w, copy_h) &&
                validate_dst_region_2d(dst_x, dst_y, dst_z, copy_w, copy_h, dst_mip_w_aligned, dst_mip_h_aligned, bi.block_dim);
        }

        if (!bounds_ok) {
            invalid_copies_dropped_.fetch_add(1u, std::memory_order_relaxed);
            log_invalid_copy_rate_limited(
                "CaseA_BufToTex", dxgi_fmt,
                orig_w, orig_h, new_w, new_h,
                0u, final_dst_sub, dst_x, dst_y, fp_w, fp_h, src_box != nullptr);
            return true;
        }

        if (mode == UploadIndexingMode::AdaptedMips) {
            return false;
        }

        if (remap.action == SubresourceRemapAction::Remap) {
            D3D12_TEXTURE_COPY_LOCATION new_dst = *dst;
            new_dst.SubresourceIndex = remap.new_subresource;
            orig_fn(cmd_list, &new_dst, dst_x, dst_y, dst_z, src, src_box);
            copy_tex_regions_remapped_.fetch_add(1u, std::memory_order_relaxed);
            return true;
        }

        return false;
    }

    // Case B: Texture -> Texture copy (SUBRESOURCE_INDEX -> SUBRESOURCE_INDEX)
    if (src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        dst->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX)
    {
        bool src_trimmed = false;
        bool dst_trimmed = false;
        LegacySubresourceRemapResult src_remap{SubresourceRemapAction::KeepUnchanged, src->SubresourceIndex};
        LegacySubresourceRemapResult dst_remap{SubresourceRemapAction::KeepUnchanged, dst->SubresourceIndex};

        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            if (src->pResource != nullptr) {
                auto sit = registry_.find(src->pResource);
                if (sit != registry_.end()) {
                    src_trimmed = true;
                    const auto& si = *sit->second;
                    if (static_cast<UploadIndexingMode>(si.upload_mode.load(std::memory_order_relaxed)) != UploadIndexingMode::AdaptedMips) {
                        src_remap = remap_legacy_subresource(
                            src->SubresourceIndex, si.orig_levels, si.new_levels, si.array_layers, si.mip_shift);
                    }
                }
            }
            if (dst->pResource != nullptr) {
                auto dit = registry_.find(dst->pResource);
                if (dit != registry_.end()) {
                    dst_trimmed = true;
                    const auto& di = *dit->second;
                    if (static_cast<UploadIndexingMode>(di.upload_mode.load(std::memory_order_relaxed)) != UploadIndexingMode::AdaptedMips) {
                        dst_remap = remap_legacy_subresource(
                            dst->SubresourceIndex, di.orig_levels, di.new_levels, di.array_layers, di.mip_shift);
                    }
                }
            }
        }

        if (!src_trimmed && !dst_trimmed) {
            return false;
        }

        if (src_remap.action == SubresourceRemapAction::DropMip0 ||
            dst_remap.action == SubresourceRemapAction::DropMip0)
        {
            mip0_uploads_dropped_.fetch_add(1u, std::memory_order_relaxed);
            return true;
        }

        const UINT final_src_sub = (src_remap.action == SubresourceRemapAction::Remap) ? src_remap.new_subresource : src->SubresourceIndex;
        const UINT final_dst_sub = (dst_remap.action == SubresourceRemapAction::Remap) ? dst_remap.new_subresource : dst->SubresourceIndex;

        // Strict D3D12 subresource & box bounds validation for both full and partial (pSrcBox / dst_x/y/z) copies
        if (src->pResource != nullptr && dst->pResource != nullptr) {
            const D3D12_RESOURCE_DESC sdesc = src->pResource->GetDesc();
            const D3D12_RESOURCE_DESC ddesc = dst->pResource->GetDesc();
            if (sdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                ddesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
                sdesc.MipLevels > 0u && ddesc.MipLevels > 0u)
            {
                const UINT s_total_subs = static_cast<UINT>(sdesc.MipLevels) * std::max<UINT16>(1u, sdesc.DepthOrArraySize);
                const UINT d_total_subs = static_cast<UINT>(ddesc.MipLevels) * std::max<UINT16>(1u, ddesc.DepthOrArraySize);
                bool bounds_ok = (final_src_sub < s_total_subs) && (final_dst_sub < d_total_subs);

                const UINT smip = final_src_sub % sdesc.MipLevels;
                const UINT dmip = final_dst_sub % ddesc.MipLevels;
                const UINT64 sw = std::max<UINT64>(1ull, sdesc.Width >> smip);
                const UINT sh = std::max<UINT>(1u, sdesc.Height >> smip);
                const UINT64 dw = std::max<UINT64>(1ull, ddesc.Width >> dmip);
                const UINT dh = std::max<UINT>(1u, ddesc.Height >> dmip);

                if (bounds_ok) {
                    const auto sbi = get_dxgi_format_block_info(sdesc.Format);
                    const auto dbi = get_dxgi_format_block_info(ddesc.Format);
                    const uint32_t src_w_aligned = block_aligned_mip_dim(static_cast<uint32_t>(sdesc.Width), smip, sbi.block_dim);
                    const uint32_t src_h_aligned = block_aligned_mip_dim(sdesc.Height, smip, sbi.block_dim);
                    const uint32_t dst_w_aligned = block_aligned_mip_dim(static_cast<uint32_t>(ddesc.Width), dmip, dbi.block_dim);
                    const uint32_t dst_h_aligned = block_aligned_mip_dim(ddesc.Height, dmip, dbi.block_dim);
                    uint32_t copy_w = 0u, copy_h = 0u;
                    bounds_ok =
                        validate_copy_box_2d(src_box, src_w_aligned, src_h_aligned, sbi.block_dim, copy_w, copy_h) &&
                        validate_dst_region_2d(dst_x, dst_y, dst_z, copy_w, copy_h, dst_w_aligned, dst_h_aligned, dbi.block_dim);
                    if (bounds_ok && src_box == nullptr && dst_x == 0u && dst_y == 0u && dst_z == 0u) {
                        bounds_ok = (sw == dw && sh == dh);
                    }
                }

                if (!bounds_ok) {
                    invalid_copies_dropped_.fetch_add(1u, std::memory_order_relaxed);
                    log_invalid_copy_rate_limited(
                        "CaseB_TexToTex", ddesc.Format,
                        static_cast<uint32_t>(sdesc.Width), sdesc.Height,
                        static_cast<uint32_t>(ddesc.Width), ddesc.Height,
                        final_src_sub, final_dst_sub, dst_x, dst_y,
                        static_cast<uint32_t>(dw), dh, src_box != nullptr);
                    return true;
                }
            }
        }

        D3D12_TEXTURE_COPY_LOCATION new_src = *src;
        D3D12_TEXTURE_COPY_LOCATION new_dst = *dst;
        new_src.SubresourceIndex = final_src_sub;
        new_dst.SubresourceIndex = final_dst_sub;
        orig_fn(cmd_list, &new_dst, dst_x, dst_y, dst_z, &new_src, src_box);
        copy_tex_regions_remapped_.fetch_add(1u, std::memory_order_relaxed);
        return true;
    }

    // Case C: Texture -> Buffer readback (SUBRESOURCE_INDEX -> PLACED_FOOTPRINT)
    if (src->Type == D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX &&
        dst->Type == D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT &&
        src->pResource != nullptr)
    {
        uint32_t orig_w = 0, orig_h = 0;
        uint16_t orig_levels = 0, new_levels = 0, array_layers = 1;
        uint8_t mip_shift = 1;
        DXGI_FORMAT dxgi_fmt = DXGI_FORMAT_UNKNOWN;
        bool is_adapted = false;
        LegacySubresourceRemapResult src_remap{SubresourceRemapAction::KeepUnchanged, src->SubresourceIndex};
        bool found = false;
        {
            std::shared_lock<std::shared_mutex> lock(mutex_);
            auto sit = registry_.find(src->pResource);
            if (sit != registry_.end()) {
                found = true;
                const auto& si = *sit->second;
                orig_w = si.orig_width;
                orig_h = si.orig_height;
                orig_levels = si.orig_levels;
                new_levels = si.new_levels;
                array_layers = si.array_layers;
                mip_shift = si.mip_shift;
                dxgi_fmt = si.dxgi_format;
                is_adapted = (static_cast<UploadIndexingMode>(si.upload_mode.load(std::memory_order_relaxed)) == UploadIndexingMode::AdaptedMips);
                if (!is_adapted) {
                    src_remap = remap_legacy_subresource(
                        src->SubresourceIndex, si.orig_levels, si.new_levels, si.array_layers, si.mip_shift);
                }
            }
        }
        if (!found) {
            return false;
        }
        if (!is_adapted && src_remap.action == SubresourceRemapAction::DropMip0) {
            mip0_uploads_dropped_.fetch_add(1u, std::memory_order_relaxed);
            return true;
        }

        const UINT final_src_sub = (!is_adapted && src_remap.action == SubresourceRemapAction::Remap)
            ? src_remap.new_subresource
            : src->SubresourceIndex;
        const uint32_t total_new_subs = static_cast<uint32_t>(new_levels) * array_layers;
        const uint32_t new_w = std::max<uint32_t>(1u, orig_w >> mip_shift);
        const uint32_t new_h = std::max<uint32_t>(1u, orig_h >> mip_shift);
        const auto bi = get_dxgi_format_block_info(dxgi_fmt);
        const uint32_t fp_w = dst->PlacedFootprint.Footprint.Width;
        const uint32_t fp_h = dst->PlacedFootprint.Footprint.Height;

        bool bounds_ok = (new_levels > 0u) && (final_src_sub < total_new_subs);
        if (bounds_ok) {
            const uint32_t src_mip = final_src_sub % new_levels;
            const uint32_t src_w_aligned = block_aligned_mip_dim(new_w, src_mip, bi.block_dim);
            const uint32_t src_h_aligned = block_aligned_mip_dim(new_h, src_mip, bi.block_dim);
            uint32_t copy_w = 0u, copy_h = 0u;
            bounds_ok =
                validate_copy_box_2d(src_box, src_w_aligned, src_h_aligned, bi.block_dim, copy_w, copy_h) &&
                validate_dst_region_2d(dst_x, dst_y, dst_z, copy_w, copy_h, fp_w, fp_h, bi.block_dim);
        }

        if (!bounds_ok) {
            invalid_copies_dropped_.fetch_add(1u, std::memory_order_relaxed);
            log_invalid_copy_rate_limited(
                "CaseC_TexToBuf", dxgi_fmt,
                orig_w, orig_h, new_w, new_h,
                final_src_sub, 0u, dst_x, dst_y, fp_w, fp_h, src_box != nullptr);
            return true;
        }

        if (!is_adapted && src_remap.action == SubresourceRemapAction::Remap) {
            D3D12_TEXTURE_COPY_LOCATION new_src = *src;
            new_src.SubresourceIndex = src_remap.new_subresource;
            orig_fn(cmd_list, dst, dst_x, dst_y, dst_z, &new_src, src_box);
            copy_tex_regions_remapped_.fetch_add(1u, std::memory_order_relaxed);
            return true;
        }
        return false;
    }

    return false;
}

bool PbrInterceptor::on_native_discard_resource(
    ID3D12GraphicsCommandList* cmd_list,
    ID3D12Resource* resource,
    const D3D12_DISCARD_REGION* region,
    PFN_NativeDiscardResource orig_fn)
{
    if (!has_active_trimmed_textures() || cmd_list == nullptr || resource == nullptr || region == nullptr || orig_fn == nullptr) {
        return false;
    }

    uint32_t orig_w = 0, orig_h = 0;
    uint16_t orig_levels = 0, new_levels = 0, array_layers = 1;
    uint8_t mip_shift = 1;
    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        auto it = registry_.find(resource);
        if (it == registry_.end()) {
            return false;
        }
        const auto& info = *it->second;
        if (static_cast<UploadIndexingMode>(info.upload_mode.load(std::memory_order_relaxed)) == UploadIndexingMode::AdaptedMips) {
            return false;
        }
        orig_w = info.orig_width;
        orig_h = info.orig_height;
        orig_levels = info.orig_levels;
        new_levels = info.new_levels;
        array_layers = info.array_layers;
        mip_shift = info.mip_shift;
    }

    D3D12_DISCARD_REGION new_region = *region;
    const SubresourceRemapAction action = remap_discard_subresource_range(
        new_region.FirstSubresource,
        new_region.NumSubresources,
        orig_levels,
        new_levels,
        array_layers,
        mip_shift);

    if (action == SubresourceRemapAction::DropMip0) {
        return true;
    }

    std::vector<D3D12_RECT> clamped_rects;
    if (new_region.NumRects > 0u && new_region.pRects != nullptr) {
        const LONG new_w = static_cast<LONG>(std::max<uint32_t>(1u, orig_w >> mip_shift));
        const LONG new_h = static_cast<LONG>(std::max<uint32_t>(1u, orig_h >> mip_shift));
        bool covers_full_orig_mip0 = false;
        if (new_region.FirstSubresource == 0u) {
            for (UINT i = 0; i < new_region.NumRects; ++i) {
                const D3D12_RECT& r = new_region.pRects[i];
                if (r.left <= 0 && r.top <= 0 &&
                    r.right >= static_cast<LONG>(orig_w) &&
                    r.bottom >= static_cast<LONG>(orig_h))
                {
                    covers_full_orig_mip0 = true;
                    break;
                }
            }
        }
        if (covers_full_orig_mip0) {
            new_region.NumRects = 0u;
            new_region.pRects = nullptr;
        } else {
            clamped_rects.reserve(new_region.NumRects);
            for (UINT i = 0; i < new_region.NumRects; ++i) {
                D3D12_RECT r = new_region.pRects[i];
                r.left = std::clamp<LONG>(r.left, 0, new_w);
                r.top = std::clamp<LONG>(r.top, 0, new_h);
                r.right = std::clamp<LONG>(r.right, 0, new_w);
                r.bottom = std::clamp<LONG>(r.bottom, 0, new_h);
                if (r.left < r.right && r.top < r.bottom) {
                    clamped_rects.push_back(r);
                }
            }
            if (clamped_rects.empty()) {
                new_region.NumRects = 0u;
                new_region.pRects = nullptr;
            } else {
                new_region.NumRects = static_cast<UINT>(clamped_rects.size());
                new_region.pRects = clamped_rects.data();
            }
        }
    }

    orig_fn(cmd_list, resource, &new_region);
    return true;
}

bool PbrInterceptor::rewrite_legacy_barriers(
    UINT num_barriers,
    const D3D12_RESOURCE_BARRIER* in_barriers,
    D3D12_RESOURCE_BARRIER* out_barriers,
    UINT* out_num_barriers)
{
    if (num_barriers == 0u || in_barriers == nullptr || out_barriers == nullptr || out_num_barriers == nullptr) {
        return false;
    }

    bool any_modified = false;
    UINT out_idx = 0;

    std::shared_lock<std::shared_mutex> lock(mutex_);
    for (UINT i = 0; i < num_barriers; ++i) {
        D3D12_RESOURCE_BARRIER b = in_barriers[i];
        if (b.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
            b.Transition.Subresource != D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
            b.Transition.pResource != nullptr)
        {
            auto it = registry_.find(b.Transition.pResource);
            if (it != registry_.end()) {
                const auto& info = *it->second;
                const auto mode = static_cast<UploadIndexingMode>(info.upload_mode.load(std::memory_order_relaxed));
                if (mode != UploadIndexingMode::AdaptedMips) {
                    const auto remap = remap_legacy_subresource(
                        b.Transition.Subresource,
                        info.orig_levels,
                        info.new_levels,
                        info.array_layers,
                        info.mip_shift);

                    if (remap.action == SubresourceRemapAction::DropMip0) {
                        any_modified = true;
                        barriers_mip0_dropped_.fetch_add(1u, std::memory_order_relaxed);
                        continue; // Drop Mip 0 barrier!
                    }
                    if (remap.action == SubresourceRemapAction::Remap) {
                        any_modified = true;
                        b.Transition.Subresource = remap.new_subresource;
                        barriers_subresource_remapped_.fetch_add(1u, std::memory_order_relaxed);
                    }
                }
            }
        }
        out_barriers[out_idx++] = b;
    }

    *out_num_barriers = out_idx;
    return any_modified;
}

bool PbrInterceptor::rewrite_enhanced_barriers(
    UINT32 num_groups,
    const D3D12_BARRIER_GROUP* in_groups,
    std::vector<D3D12_BARRIER_GROUP>& out_groups,
    std::vector<D3D12_TEXTURE_BARRIER>& out_tex_barriers)
{
    if (num_groups == 0u || in_groups == nullptr) {
        return false;
    }

    // Reserve exact total texture barrier count first so pointers into out_tex_barriers never invalidate
    size_t total_tex = 0;
    for (UINT32 g = 0; g < num_groups; ++g) {
        if (in_groups[g].Type == D3D12_BARRIER_TYPE_TEXTURE) {
            total_tex += in_groups[g].NumBarriers;
        }
    }
    out_tex_barriers.clear();
    out_tex_barriers.reserve(total_tex);
    out_groups.clear();
    out_groups.reserve(num_groups);

    bool any_modified = false;

    std::shared_lock<std::shared_mutex> lock(mutex_);
    for (UINT32 g = 0; g < num_groups; ++g) {
        const auto& grp = in_groups[g];
        if (grp.Type != D3D12_BARRIER_TYPE_TEXTURE || grp.pTextureBarriers == nullptr || grp.NumBarriers == 0u) {
            out_groups.push_back(grp);
            continue;
        }

        const size_t start_offset = out_tex_barriers.size();
        for (UINT32 b = 0; b < grp.NumBarriers; ++b) {
            D3D12_TEXTURE_BARRIER tb = grp.pTextureBarriers[b];
            if (tb.pResource != nullptr) {
                auto it = registry_.find(tb.pResource);
                if (it != registry_.end()) {
                    const auto& info = *it->second;
                    const auto mode = static_cast<UploadIndexingMode>(info.upload_mode.load(std::memory_order_relaxed));
                    if (mode != UploadIndexingMode::AdaptedMips) {
                        const auto action = remap_enhanced_subresource_range(
                            tb.Subresources,
                            info.orig_levels,
                            info.new_levels,
                            info.array_layers,
                            info.mip_shift);

                        if (action == SubresourceRemapAction::DropMip0) {
                            any_modified = true;
                            barriers_mip0_dropped_.fetch_add(1u, std::memory_order_relaxed);
                            continue;
                        }
                        if (action == SubresourceRemapAction::Remap) {
                            any_modified = true;
                            barriers_subresource_remapped_.fetch_add(1u, std::memory_order_relaxed);
                        }
                    }
                }
            }
            out_tex_barriers.push_back(tb);
        }

        const size_t count = out_tex_barriers.size() - start_offset;
        if (count > 0u) {
            D3D12_BARRIER_GROUP new_grp{};
            new_grp.Type = D3D12_BARRIER_TYPE_TEXTURE;
            new_grp.NumBarriers = static_cast<UINT32>(count);
            new_grp.pTextureBarriers = out_tex_barriers.data() + start_offset;
            out_groups.push_back(new_grp);
        }
    }

    return any_modified;
}

bool PbrInterceptor::rewrite_alloc_descs_v0(
    UINT count,
    const D3D12_RESOURCE_DESC* in_descs,
    D3D12_RESOURCE_DESC* out_descs)
{
    if (!is_alloc_info_hook_active() || count == 0u || in_descs == nullptr || out_descs == nullptr) {
        return false;
    }

    const PbrConfigSnapshot cfg = config_->snapshot_pbr();
    bool any_modified = false;

    for (UINT i = 0; i < count; ++i) {
        out_descs[i] = in_descs[i];
        if (in_descs[i].Alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT ||
            in_descs[i].Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN)
        {
            continue;
        }
        const TextureCandidateDesc cand = d3d12_desc_to_candidate(in_descs[i]);
        const PbrEvaluation eval = evaluate_pbr_trim_candidate(cand, cfg);
        if (eval.result == PbrCandidateResult::TrimEligible) {
            out_descs[i].Width = in_descs[i].Width >> eval.mip_shift;
            out_descs[i].Height = in_descs[i].Height >> eval.mip_shift;
            out_descs[i].MipLevels = static_cast<UINT16>(cand.mip_levels - eval.mip_shift);
            any_modified = true;
        }
    }

    if (any_modified) {
        config_->alloc_info_ever_trimmed_this_session.store(true, std::memory_order_relaxed);
        alloc_info_queries_trimmed_.fetch_add(1u, std::memory_order_relaxed);
    }
    return any_modified;
}

bool PbrInterceptor::rewrite_alloc_descs_v1(
    UINT count,
    const D3D12_RESOURCE_DESC1* in_descs,
    D3D12_RESOURCE_DESC1* out_descs)
{
    if (!is_alloc_info_hook_active() || count == 0u || in_descs == nullptr || out_descs == nullptr) {
        return false;
    }

    const PbrConfigSnapshot cfg = config_->snapshot_pbr();
    bool any_modified = false;

    for (UINT i = 0; i < count; ++i) {
        out_descs[i] = in_descs[i];
        if (in_descs[i].Alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT ||
            in_descs[i].Layout != D3D12_TEXTURE_LAYOUT_UNKNOWN)
        {
            continue;
        }
        const TextureCandidateDesc cand = d3d12_desc_to_candidate(in_descs[i]);
        const PbrEvaluation eval = evaluate_pbr_trim_candidate(cand, cfg);
        if (eval.result == PbrCandidateResult::TrimEligible) {
            out_descs[i].Width = in_descs[i].Width >> eval.mip_shift;
            out_descs[i].Height = in_descs[i].Height >> eval.mip_shift;
            out_descs[i].MipLevels = static_cast<UINT16>(cand.mip_levels - eval.mip_shift);
            any_modified = true;
        }
    }

    if (any_modified) {
        config_->alloc_info_ever_trimmed_this_session.store(true, std::memory_order_relaxed);
        alloc_info_queries_trimmed_.fetch_add(1u, std::memory_order_relaxed);
    }
    return any_modified;
}

void PbrInterceptor::register_trimmed_resource_for_test(
    ID3D12Resource* resource,
    uint32_t orig_width,
    uint32_t orig_height,
    uint16_t orig_levels,
    uint16_t array_layers,
    DXGI_FORMAT fmt,
    bool is_placed,
    bool packed_by_alloc_info)
{
    if (resource == nullptr || orig_levels <= 1u) {
        return;
    }
    auto info = std::make_unique<TrimmedTextureInfo>();
    info->orig_width = orig_width;
    info->orig_height = orig_height;
    info->orig_levels = orig_levels;
    info->new_levels = static_cast<uint16_t>(orig_levels - 1u);
    info->array_layers = array_layers > 0u ? array_layers : 1u;
    info->mip_shift = 1u;
    info->dxgi_format = fmt;
    info->bucket = is_bc5_normal_dxgi_format(fmt) ? PbrFormatBucket::Bc5Normal
                 : is_bc4_linear_dxgi_format(fmt) ? PbrFormatBucket::Bc4Linear
                 : is_optional_bc3_linear_dxgi_format(fmt) ? PbrFormatBucket::OptionalBc3Linear
                                                           : PbrFormatBucket::OptionalLinearOrm;
    info->bytes_saved = compute_texture2d_mip_bytes(fmt, orig_width, orig_height, 0u) * info->array_layers;
    info->is_placed = is_placed;
    info->packed_by_alloc_info = is_placed && packed_by_alloc_info;

    std::unique_lock<std::shared_mutex> lock(mutex_);
    registry_[resource] = std::move(info);
    active_trimmed_count_.store(static_cast<uint32_t>(registry_.size()), std::memory_order_release);
}

PbrInterceptorStats PbrInterceptor::get_stats() const {
    PbrInterceptorStats s{};
    s.protected_srgb_ui_count = protected_srgb_ui_count_.load(std::memory_order_relaxed);
    s.mip0_uploads_dropped = mip0_uploads_dropped_.load(std::memory_order_relaxed);
    s.pcie_upload_bytes_saved = pcie_upload_bytes_saved_.load(std::memory_order_relaxed);
    s.srv_views_remapped = srv_views_remapped_.load(std::memory_order_relaxed);
    s.copy_tex_regions_remapped = copy_tex_regions_remapped_.load(std::memory_order_relaxed);
    s.barriers_mip0_dropped = barriers_mip0_dropped_.load(std::memory_order_relaxed);
    s.barriers_subresource_remapped = barriers_subresource_remapped_.load(std::memory_order_relaxed);
    s.alloc_info_queries_trimmed = alloc_info_queries_trimmed_.load(std::memory_order_relaxed);
    s.invalid_copies_dropped = invalid_copies_dropped_.load(std::memory_order_relaxed);

    {
        std::shared_lock<std::shared_mutex> lock(mutex_);
        for (const auto& [ptr, info] : registry_) {
            if (!info) {
                continue;
            }
            if (!info->is_placed) {
                ++s.committed_trimmed_active;
                s.committed_physical_bytes_saved += info->bytes_saved;
            } else if (info->packed_by_alloc_info) {
                ++s.placed_packed_trimmed_active;
                s.placed_packed_physical_bytes_saved += info->bytes_saved;
            } else {
                ++s.placed_unpacked_trimmed_active;
                s.placed_unpacked_bandwidth_bytes_saved += info->bytes_saved;
            }

            switch (info->bucket) {
            case PbrFormatBucket::Bc5Normal:        ++s.bc5_normals_trimmed; break;
            case PbrFormatBucket::Bc4Linear:        ++s.bc4_linear_trimmed; break;
            case PbrFormatBucket::OptionalLinearOrm:++s.orm_linear_trimmed; break;
            case PbrFormatBucket::OptionalBc3Linear:++s.bc3_linear_trimmed; break;
            default: break;
            }
        }
    }

    {
        std::vector<PbrDiagEntry> all;
        {
            std::lock_guard<std::mutex> dlock(diag_mutex_);
            all.reserve(rejected_diag_.size());
            for (const auto& [k, v] : rejected_diag_) {
                PbrDiagEntry e{};
                e.format = static_cast<DXGI_FORMAT>(k.format);
                e.width = k.width;
                e.height = k.height;
                e.mips = k.mips;
                e.layers = k.layers;
                e.heap_kind = static_cast<PbrDiagHeapKind>(k.heap_kind);
                e.reason = static_cast<PbrRejectReason>(k.reason);
                e.count = v.count;
                e.total_estimated_bytes = static_cast<uint64_t>(v.count) * v.single_bytes;
                all.push_back(e);
            }
        }
        const size_t top_n = std::min<size_t>(8u, all.size());
        if (top_n > 0u) {
            std::partial_sort(
                all.begin(), all.begin() + top_n, all.end(),
                [](const PbrDiagEntry& a, const PbrDiagEntry& b) {
                    if (a.total_estimated_bytes != b.total_estimated_bytes) {
                        return a.total_estimated_bytes > b.total_estimated_bytes;
                    }
                    return a.count > b.count;
                });
            for (size_t i = 0; i < top_n; ++i) {
                s.top_rejected[i] = all[i];
            }
            s.top_rejected_count = static_cast<uint32_t>(top_n);
        }
    }
    return s;
}

} // namespace vram_shield
