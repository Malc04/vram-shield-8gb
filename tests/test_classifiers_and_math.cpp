#include "core/config.hpp"
#include "core/dx12_formats.hpp"
#include "modules/residency_manager.hpp"
#include "modules/vram_telemetry.hpp"

#include <cstdio>
#include <cstdlib>

using namespace vram_shield;

#define CHECK(cond)                                                                              \
    do {                                                                                         \
        if (!(cond)) {                                                                           \
            std::fprintf(stderr, "[FAIL] %s:%d: assertion failed: %s\n", __FILE__, __LINE__, #cond); \
            std::exit(1);                                                                        \
        }                                                                                        \
    } while (0)

static void test_mip_byte_math() {
    // 4096x4096 BC5 (16 B per 4x4 block): 1024 * 1024 * 16 = 16,777,216 bytes (16 MB exact)
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC5_UNORM, 4096, 4096, 0) == 16ull * 1024ull * 1024ull);
    // 4096x4096 BC4 (8 B per 4x4 block): 1024 * 1024 * 8 = 8,388,608 bytes (8 MB exact)
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC4_UNORM, 4096, 4096, 0) == 8ull * 1024ull * 1024ull);
    // Tail mips 4x4, 2x2, 1x1 must each occupy 1 block
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC5_UNORM, 4096, 4096, 10) == 16ull);
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC5_UNORM, 4096, 4096, 11) == 16ull);
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC5_UNORM, 4096, 4096, 12) == 16ull);
    CHECK(compute_texture2d_mip_bytes(DXGI_FORMAT_BC4_UNORM, 4096, 4096, 12) == 8ull);

    const uint64_t bc5_4k_chain = compute_texture2d_mip_chain_bytes(DXGI_FORMAT_BC5_UNORM, 4096, 4096, 13, 1);
    const uint64_t bc5_2k_chain = compute_texture2d_mip_chain_bytes(DXGI_FORMAT_BC5_UNORM, 2048, 2048, 12, 1);
    CHECK(bc5_4k_chain - bc5_2k_chain == 16ull * 1024ull * 1024ull);
}

static void test_pbr_filter_rules() {
    PbrConfigSnapshot cfg{}; // Default: BC5=ON, BC4=ON, ORM=OFF, Arrays=OFF, min_dim=4096

    auto make_base = [](DXGI_FORMAT fmt) {
        TextureCandidateDesc d{};
        d.is_texture_2d = true;
        d.is_gpu_only_standard_layout = true;
        d.width = 4096;
        d.height = 4096;
        d.depth_or_layers = 1;
        d.mip_levels = 13;
        d.sample_count = 1;
        d.has_rt_ds_uav_flags = false;
        d.is_cube_compatible = false;
        d.dxgi_format = fmt;
        return d;
    };

    // Allowed by default: BC5 Normal Maps & BC4 Linear Roughness/AO/Masks
    for (DXGI_FORMAT fmt : {DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_SNORM, DXGI_FORMAT_BC5_TYPELESS}) {
        const auto ev = evaluate_pbr_trim_candidate(make_base(fmt), cfg);
        CHECK(ev.result == PbrCandidateResult::TrimEligible);
        CHECK(ev.bucket == PbrFormatBucket::Bc5Normal);
        CHECK(ev.mip0_bytes_saved == 16ull * 1024ull * 1024ull);
    }
    for (DXGI_FORMAT fmt : {DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_SNORM, DXGI_FORMAT_BC4_TYPELESS}) {
        const auto ev = evaluate_pbr_trim_candidate(make_base(fmt), cfg);
        CHECK(ev.result == PbrCandidateResult::TrimEligible);
        CHECK(ev.bucket == PbrFormatBucket::Bc4Linear);
        CHECK(ev.mip0_bytes_saved == 8ull * 1024ull * 1024ull);
    }

    // Strictly protected: ALL sRGB formats, ALL ambiguous typeless color formats, uncompressed UI/HDR
    for (DXGI_FORMAT fmt : {
            DXGI_FORMAT_BC7_UNORM_SRGB,
            DXGI_FORMAT_BC1_UNORM_SRGB,
            DXGI_FORMAT_BC2_UNORM_SRGB,
            DXGI_FORMAT_BC3_UNORM_SRGB,
            DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
            DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
            DXGI_FORMAT_BC7_TYPELESS,
            DXGI_FORMAT_BC1_TYPELESS,
            DXGI_FORMAT_BC3_TYPELESS,
            DXGI_FORMAT_R8G8B8A8_TYPELESS,
            DXGI_FORMAT_R8G8B8A8_UNORM,
            DXGI_FORMAT_R16G16B16A16_FLOAT})
    {
        const auto ev = evaluate_pbr_trim_candidate(make_base(fmt), cfg);
        CHECK(ev.result == PbrCandidateResult::ProtectedSrgbOrUi);
    }

    // Non-mipmapped texture (UI/HUD/LUT) -> Protected
    {
        auto d = make_base(DXGI_FORMAT_BC5_UNORM);
        d.mip_levels = 1;
        const auto ev = evaluate_pbr_trim_candidate(d, cfg);
        CHECK(ev.result == PbrCandidateResult::ProtectedSrgbOrUi);
        CHECK(ev.reason == PbrRejectReason::TooFewMips);
    }

    // Diagnostic reason checks for sRGB, typeless, flags, and dimension threshold
    {
        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC7_UNORM_SRGB), cfg).reason == PbrRejectReason::SrgbFormat);
        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC7_TYPELESS), cfg).reason == PbrRejectReason::TypelessFormat);

        auto small_bc5 = make_base(DXGI_FORMAT_BC5_UNORM);
        small_bc5.width = 2048;
        small_bc5.height = 2048;
        CHECK(evaluate_pbr_trim_candidate(small_bc5, cfg).reason == PbrRejectReason::TooSmallOrUnaligned);
    }

    // RT/DS/UAV or Reserved/Tiled -> Skipped
    {
        auto d = make_base(DXGI_FORMAT_BC5_UNORM);
        d.has_rt_ds_uav_flags = true;
        const auto ev = evaluate_pbr_trim_candidate(d, cfg);
        CHECK(ev.result == PbrCandidateResult::SkippedOther);
        CHECK(ev.reason == PbrRejectReason::RtDsUavOrMsaa);

        auto d2 = make_base(DXGI_FORMAT_BC5_UNORM);
        d2.is_gpu_only_standard_layout = false;
        CHECK(evaluate_pbr_trim_candidate(d2, cfg).result == PbrCandidateResult::SkippedOther);
    }

    // Arrays / Cubemaps rejected by default (depth_or_layers == 1), enabled only by experimental toggle
    {
        auto arr = make_base(DXGI_FORMAT_BC5_UNORM);
        arr.depth_or_layers = 6;
        CHECK(evaluate_pbr_trim_candidate(arr, cfg).result == PbrCandidateResult::SkippedOther);

        PbrConfigSnapshot cfg_arr = cfg;
        cfg_arr.trim_arrays_and_cubemaps = true;
        const auto ev = evaluate_pbr_trim_candidate(arr, cfg_arr);
        CHECK(ev.result == PbrCandidateResult::TrimEligible);
        CHECK(ev.mip0_bytes_saved == 6ull * 16ull * 1024ull * 1024ull);
    }

    // Optional BC7_UNORM / BC1_UNORM linear ORM: OFF by default, requires >= 10 mips when ON
    {
        auto orm = make_base(DXGI_FORMAT_BC7_UNORM);
        CHECK(evaluate_pbr_trim_candidate(orm, cfg).result == PbrCandidateResult::ProtectedSrgbOrUi);

        PbrConfigSnapshot cfg_orm = cfg;
        cfg_orm.trim_linear_bc7_bc1_orm = true;
        CHECK(evaluate_pbr_trim_candidate(orm, cfg_orm).result == PbrCandidateResult::TrimEligible);

        orm.mip_levels = 8; // Not full mip chain -> still protected!
        CHECK(evaluate_pbr_trim_candidate(orm, cfg_orm).result == PbrCandidateResult::ProtectedSrgbOrUi);

        // Even with ORM ON, BC7_TYPELESS and BC7_UNORM_SRGB remain 100% protected!
        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC7_TYPELESS), cfg_orm).result == PbrCandidateResult::ProtectedSrgbOrUi);
        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC7_UNORM_SRGB), cfg_orm).result == PbrCandidateResult::ProtectedSrgbOrUi);
    }

    // Optional BC3_UNORM (DXT5nm / linear materials): OFF by default, requires >= 10 mips when ON, never SRGB/TYPELESS
    {
        auto bc3 = make_base(DXGI_FORMAT_BC3_UNORM);
        const auto ev_off = evaluate_pbr_trim_candidate(bc3, cfg);
        CHECK(ev_off.result == PbrCandidateResult::ProtectedSrgbOrUi);
        CHECK(ev_off.reason == PbrRejectReason::FormatDisabledOrOther);

        PbrConfigSnapshot cfg_bc3 = cfg;
        cfg_bc3.trim_linear_bc3_dxt5nm = true;
        const auto ev_4k = evaluate_pbr_trim_candidate(bc3, cfg_bc3);
        CHECK(ev_4k.result == PbrCandidateResult::TrimEligible);
        CHECK(ev_4k.bucket == PbrFormatBucket::OptionalBc3Linear);
        CHECK(ev_4k.mip0_bytes_saved == 16ull * 1024ull * 1024ull);

        auto bc3_2k = make_base(DXGI_FORMAT_BC3_UNORM);
        bc3_2k.width = 2048;
        bc3_2k.height = 2048;
        bc3_2k.mip_levels = 12;
        PbrConfigSnapshot cfg_bc3_2k = cfg_bc3;
        cfg_bc3_2k.min_trim_dimension = 2048;
        const auto ev_2k = evaluate_pbr_trim_candidate(bc3_2k, cfg_bc3_2k);
        CHECK(ev_2k.result == PbrCandidateResult::TrimEligible);
        CHECK(ev_2k.bucket == PbrFormatBucket::OptionalBc3Linear);
        CHECK(ev_2k.mip0_bytes_saved == 4ull * 1024ull * 1024ull);

        auto bc3_short = make_base(DXGI_FORMAT_BC3_UNORM);
        bc3_short.mip_levels = 9;
        const auto ev_short = evaluate_pbr_trim_candidate(bc3_short, cfg_bc3);
        CHECK(ev_short.result == PbrCandidateResult::ProtectedSrgbOrUi);
        CHECK(ev_short.reason == PbrRejectReason::TooFewMips);

        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC3_UNORM_SRGB), cfg_bc3).result == PbrCandidateResult::ProtectedSrgbOrUi);
        CHECK(evaluate_pbr_trim_candidate(make_base(DXGI_FORMAT_BC3_TYPELESS), cfg_bc3).result == PbrCandidateResult::ProtectedSrgbOrUi);
    }
}

static void test_srv_mip_remapping() {
    // 4K -> 2K: orig_levels = 13, new_levels = 12, shift = 1
    {
        uint32_t first = 0, levels = UINT32_MAX;
        CHECK(!remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 0 && levels == UINT32_MAX);
    }
    {
        uint32_t first = 2, levels = UINT32_MAX;
        CHECK(remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 1 && levels == UINT32_MAX);
    }
    {
        uint32_t first = 0, levels = 13;
        CHECK(remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 0 && levels == 12);
    }
    {
        uint32_t first = 0, levels = 1; // Mip 0 only -> binds new top mip (2K)
        CHECK(!remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 0 && levels == 1);
    }
    {
        uint32_t first = 12, levels = 1; // 1x1 tail mip -> 11, 1
        CHECK(remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 11 && levels == 1);
    }
    {
        uint32_t first = 3, levels = 4; // [3, 7) -> [2, 6)
        CHECK(remap_trimmed_srv_mip_range(first, levels, 13, 12, 1));
        CHECK(first == 2 && levels == 4);
    }
}

static void test_barrier_subresource_remapping() {
    // Legacy ResourceBarrier: single 2D texture (13 -> 12 mips)
    CHECK(remap_legacy_subresource(D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, 13, 12, 1, 1).action == SubresourceRemapAction::KeepUnchanged);
    CHECK(remap_legacy_subresource(0, 13, 12, 1, 1).action == SubresourceRemapAction::DropMip0);
    for (uint32_t m = 1; m < 13; ++m) {
        const auto r = remap_legacy_subresource(m, 13, 12, 1, 1);
        CHECK(r.action == SubresourceRemapAction::Remap);
        CHECK(r.new_subresource == m - 1);
    }

    // Legacy ResourceBarrier: 2D array (2 slices, 13 -> 12 mips)
    CHECK(remap_legacy_subresource(13, 13, 12, 2, 1).action == SubresourceRemapAction::DropMip0);
    {
        const auto r = remap_legacy_subresource(14, 13, 12, 2, 1); // slice 1, mip 1 -> slice 1, mip 0 = 12
        CHECK(r.action == SubresourceRemapAction::Remap);
        CHECK(r.new_subresource == 12);
    }
    {
        const auto r = remap_legacy_subresource(25, 13, 12, 2, 1); // slice 1, mip 12 -> slice 1, mip 11 = 23
        CHECK(r.action == SubresourceRemapAction::Remap);
        CHECK(r.new_subresource == 23);
    }

    // Enhanced Barrier D3D12_BARRIER_SUBRESOURCE_RANGE
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, 0, 0, 0, 0, 0};
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::KeepUnchanged);
    }
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{0, 0, 0, 0, 0, 0}; // Legacy index 0 (Mip 0)
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::DropMip0);
    }
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{12, 0, 0, 0, 0, 0}; // Legacy index 12 -> 11
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::Remap);
        CHECK(rng.IndexOrFirstMipLevel == 11 && rng.NumMipLevels == 0);
    }
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{0, 1, 0, 1, 0, 1}; // Mip 0 only range -> Drop
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::DropMip0);
    }
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{0, 13, 0, 1, 0, 1}; // [0, 13) -> [0, 12)
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::Remap);
        CHECK(rng.IndexOrFirstMipLevel == 0 && rng.NumMipLevels == 12);
    }
    {
        D3D12_BARRIER_SUBRESOURCE_RANGE rng{2, 4, 0, 1, 0, 1}; // [2, 6) -> [1, 5)
        CHECK(remap_enhanced_subresource_range(rng, 13, 12, 1, 1) == SubresourceRemapAction::Remap);
        CHECK(rng.IndexOrFirstMipLevel == 1 && rng.NumMipLevels == 4);
    }
}

static void test_residency_classifier_and_monotonic_heap() {
    using reshade::api::memory_heap;
    using reshade::api::resource_type;
    using reshade::api::resource_usage;

    // DLSS / Streamline / Frame Gen debug names
    CHECK(is_dlss_fg_debug_name("SL.DLSSG.OpticalFlow"));
    CHECK(is_dlss_fg_debug_name("NGX_MotionVectors_1440p"));
    CHECK(is_dlss_fg_debug_name("FSR3_HUDLessColor"));
    CHECK(!is_dlss_fg_debug_name("T_Rock_Cliff_01_N"));

    // Render target -> CriticalMax
    {
        ResidencyClassifyInput in{};
        in.type = resource_type::texture_2d;
        in.heap = memory_heap::default_;
        in.usage = resource_usage::render_target | resource_usage::shader_resource;
        in.width = 2560;
        in.height = 1440;
        CHECK(classify_resource_for_residency(in) == ResidencyClass::CriticalMax);
    }

    // Large 16MB streaming texture -> SecondaryLow
    {
        ResidencyClassifyInput in{};
        in.type = resource_type::texture_2d;
        in.heap = memory_heap::default_;
        in.usage = resource_usage::shader_resource;
        in.width = 4096;
        in.height = 4096;
        in.estimated_bytes = 16ull * 1024ull * 1024ull;
        CHECK(classify_resource_for_residency(in) == ResidencyClass::SecondaryLow);
    }

    // Raytracing BVH -> ProtectedNormal
    {
        ResidencyClassifyInput in{};
        in.type = resource_type::buffer;
        in.heap = memory_heap::default_;
        in.usage = resource_usage::acceleration_structure;
        in.estimated_bytes = 32ull * 1024ull * 1024ull;
        CHECK(classify_resource_for_residency(in) == ResidencyClass::ProtectedNormal);
    }

    // Strict Monotonic Heap State Machine
    {
        MonotonicHeapState heap{};
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_NORMAL);

        heap.observe(ResidencyClass::SecondaryLow);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_LOW);

        // Small neutral streaming texture keeps texture pool heap at LOW
        heap.observe(ResidencyClass::NeutralSmall);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_LOW);

        // Placing ONE CriticalMax resource promotes permanently to MAXIMUM
        heap.observe(ResidencyClass::CriticalMax);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_MAXIMUM);

        // Placing subsequent SecondaryLow or NeutralSmall resources NEVER downgrades the heap!
        for (int i = 0; i < 10; ++i) {
            heap.observe(ResidencyClass::SecondaryLow);
            heap.observe(ResidencyClass::NeutralSmall);
            CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_MAXIMUM);
        }
    }

    // ProtectedNormal (BVH) prevents heap from degrading to LOW
    {
        MonotonicHeapState heap{};
        heap.observe(ResidencyClass::SecondaryLow);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_LOW);
        heap.observe(ResidencyClass::ProtectedNormal);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_NORMAL);
        heap.observe(ResidencyClass::SecondaryLow);
        CHECK(heap.desired_priority() == D3D12_RESIDENCY_PRIORITY_NORMAL);
    }
}

static void test_vram_pressure_and_spillover_math() {
    constexpr uint64_t kMB = 1024ull * 1024ull;
    uint64_t spillover = 0;

    // Healthy usage: 5500 MB / 7200 MB, 180 MB non-local of which 170 MB is UPLOAD staging -> Optimal
    CHECK(evaluate_vram_pressure(5500 * kMB, 7200 * kMB, 180 * kMB, 170 * kMB, 0.90f, 12.0f, 11.5f, spillover) == VramPressureState::Optimal);
    CHECK(spillover == 10 * kMB);

    // >= 90% budget without overflow -> BudgetPressure
    CHECK(evaluate_vram_pressure(6600 * kMB, 7200 * kMB, 150 * kMB, 150 * kMB, 0.90f, 12.0f, 11.5f, spillover) == VramPressureState::BudgetPressure);
    CHECK(spillover == 0);

    // Local usage exceeds OS budget -> SpilloverActive
    CHECK(evaluate_vram_pressure(7350 * kMB, 7200 * kMB, 400 * kMB, 120 * kMB, 0.90f, 28.0f, 12.0f, spillover) == VramPressureState::SpilloverActive);
    CHECK(spillover == 280 * kMB);

    // Significant evicted spillover + frametime spike (> 2x avg) -> SpilloverActive
    CHECK(evaluate_vram_pressure(6100 * kMB, 7200 * kMB, 320 * kMB, 100 * kMB, 0.90f, 35.0f, 12.0f, spillover) == VramPressureState::SpilloverActive);
    CHECK(spillover == 220 * kMB);
}

static void test_discard_subresource_remapping() {
    // 1) Full range 0..13 on 13-mip trimmed to 12-mip (array_layers == 1) -> Remap to 0..12
    {
        uint32_t first = 0, num = 13;
        CHECK(remap_discard_subresource_range(first, num, 13, 12, 1, 1) == SubresourceRemapAction::Remap);
        CHECK(first == 0 && num == 12);
    }
    // 2) Mip 0 only (0..1) -> DropMip0
    {
        uint32_t first = 0, num = 1;
        CHECK(remap_discard_subresource_range(first, num, 13, 12, 1, 1) == SubresourceRemapAction::DropMip0);
    }
    // 3) Partial range 2..5 (first=2, num=3 -> orig mips 2,3,4) -> Remap to first=1, num=3
    {
        uint32_t first = 2, num = 3;
        CHECK(remap_discard_subresource_range(first, num, 13, 12, 1, 1) == SubresourceRemapAction::Remap);
        CHECK(first == 1 && num == 3);
    }
    // 4) array_layers > 1 (6 slices * 13 -> 6 * 12 = 72)
    {
        uint32_t first = 0, num = 78;
        CHECK(remap_discard_subresource_range(first, num, 13, 12, 6, 1) == SubresourceRemapAction::Remap);
        CHECK(first == 0 && num == 72);

        uint32_t pfirst = 70, pnum = 10;
        CHECK(remap_discard_subresource_range(pfirst, pnum, 13, 12, 6, 1) == SubresourceRemapAction::Remap);
        CHECK(pfirst == 70 && pnum == 2);
    }
}

static void test_global_ceiling_mip_shift() {
    PbrConfigSnapshot cfg{};
    cfg.enabled = true;
    cfg.trim_bc5_normals = true;
    cfg.min_trim_dimension = 2048; // target_max_dim = 1024

    auto make_tex = [](uint32_t w, uint32_t h, uint16_t mips) {
        TextureCandidateDesc d{};
        d.is_texture_2d = true;
        d.is_gpu_only_standard_layout = true;
        d.width = w;
        d.height = h;
        d.depth_or_layers = 1;
        d.mip_levels = mips;
        d.sample_count = 1;
        d.dxgi_format = DXGI_FORMAT_BC5_UNORM;
        return d;
    };

    // 2048x2048 (12 mips) -> mip_shift = 1 (1024x1024, 11 mips), saves mip 0 = 4 MB
    const auto ev_2k = evaluate_pbr_trim_candidate(make_tex(2048, 2048, 12), cfg);
    CHECK(ev_2k.result == PbrCandidateResult::TrimEligible);
    CHECK(ev_2k.mip_shift == 1u);
    CHECK(ev_2k.mip0_bytes_saved == 4ull * 1024ull * 1024ull);

    // 4096x4096 (13 mips) -> mip_shift = 2 (1024x1024, 11 mips), saves mip 0 (16 MB) + mip 1 (4 MB) = 20 MB
    const auto ev_4k = evaluate_pbr_trim_candidate(make_tex(4096, 4096, 13), cfg);
    CHECK(ev_4k.result == PbrCandidateResult::TrimEligible);
    CHECK(ev_4k.mip_shift == 2u);
    CHECK(ev_4k.mip0_bytes_saved == 20ull * 1024ull * 1024ull);

    // Both 2K (orig_mip=1) and 4K (orig_mip=2) map to new_subresource=0 (1024x1024)
    const auto r_2k = remap_legacy_subresource(1u, 12u, 11u, 1u, 1u);
    CHECK(r_2k.action == SubresourceRemapAction::Remap && r_2k.new_subresource == 0u);

    const auto r_4k = remap_legacy_subresource(2u, 13u, 11u, 1u, 2u);
    CHECK(r_4k.action == SubresourceRemapAction::Remap && r_4k.new_subresource == 0u);

    CHECK(remap_legacy_subresource(0u, 13u, 11u, 1u, 2u).action == SubresourceRemapAction::DropMip0);
    CHECK(remap_legacy_subresource(1u, 13u, 11u, 1u, 2u).action == SubresourceRemapAction::DropMip0);
}

int main() {
    test_mip_byte_math();
    test_pbr_filter_rules();
    test_global_ceiling_mip_shift();
    test_srv_mip_remapping();
    test_barrier_subresource_remapping();
    test_discard_subresource_remapping();
    test_residency_classifier_and_monotonic_heap();
    test_vram_pressure_and_spillover_math();
    std::printf("[PASS] All unit tests (test_classifiers_and_math) passed.\n");
    return 0;
}
