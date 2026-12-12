#include "core/config.hpp"
#include "core/d3d12_vtable.hpp"
#include "core/dx12_formats.hpp"
#include "modules/pbr_interceptor.hpp"
#include "modules/residency_manager.hpp"
#include "modules/vram_telemetry.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace vram_shield;

#define CHECK_HR(hr, msg)                                                                           \
    do {                                                                                            \
        if (FAILED(hr)) {                                                                           \
            std::fprintf(stderr, "[FAIL] %s:%d: %s (HRESULT=0x%08lX)\n", __FILE__, __LINE__, msg, static_cast<unsigned long>(hr)); \
            std::exit(1);                                                                           \
        }                                                                                           \
    } while (0)

#define CHECK(cond, msg)                                                                            \
    do {                                                                                            \
        if (!(cond)) {                                                                              \
            std::fprintf(stderr, "[FAIL] %s:%d: %s (%s)\n", __FILE__, __LINE__, msg, #cond);        \
            std::exit(1);                                                                           \
        }                                                                                           \
    } while (0)

struct SmokeHarness {
    ModConfig config;
    VramTelemetry telemetry;
    ResidencyManager residency;
    PbrInterceptor pbr;
    TightAlignmentTier tight_tier = TightAlignmentTier::NotSupported;
    uint64_t tight_ok = 0;
    uint64_t tight_fb = 0;
    uint64_t tight_saved = 0;
};

static bool cb_tight_active(void* ud) {
    auto* h = static_cast<SmokeHarness*>(ud);
    return h->tight_tier >= TightAlignmentTier::Tier1 &&
           h->config.tight_alignment_enabled.load(std::memory_order_relaxed);
}

static void cb_tight_result(void* ud, bool ok, uint64_t saved) {
    auto* h = static_cast<SmokeHarness*>(ud);
    if (ok) {
        ++h->tight_ok;
        h->tight_saved += saved;
    } else {
        ++h->tight_fb;
    }
}

static void cb_committed_created(
    void* ud,
    ID3D12Device*,
    const D3D12_HEAP_PROPERTIES* heap_props,
    D3D12_HEAP_FLAGS heap_flags,
    ID3D12Resource* res)
{
    static_cast<SmokeHarness*>(ud)->residency.on_native_committed_resource_created(res, heap_props, heap_flags);
}
static bool cb_placed_active(void* ud) {
    return static_cast<SmokeHarness*>(ud)->config.placed_heap_hooks_enabled.load(std::memory_order_relaxed);
}
static void cb_heap_created(void* ud, ID3D12Device*, ID3D12Heap* heap, const D3D12_HEAP_DESC* desc) {
    static_cast<SmokeHarness*>(ud)->residency.on_native_heap_created(heap, desc);
}
static void cb_placed_created(void* ud, ID3D12Device*, ID3D12Heap* heap, ID3D12Resource* res, const D3D12_RESOURCE_DESC*, const D3D12_RESOURCE_DESC1*) {
    static_cast<SmokeHarness*>(ud)->residency.on_native_placed_resource_created(heap, res);
}
static bool cb_alloc_active(void* ud) {
    return static_cast<SmokeHarness*>(ud)->pbr.is_alloc_info_hook_active();
}
static bool cb_rewrite_alloc_v0(void* ud, UINT n, const D3D12_RESOURCE_DESC* in_d, D3D12_RESOURCE_DESC* out_d) {
    return static_cast<SmokeHarness*>(ud)->pbr.rewrite_alloc_descs_v0(n, in_d, out_d);
}
static bool cb_rewrite_alloc_v1(void* ud, UINT n, const D3D12_RESOURCE_DESC1* in_d, D3D12_RESOURCE_DESC1* out_d) {
    return static_cast<SmokeHarness*>(ud)->pbr.rewrite_alloc_descs_v1(n, in_d, out_d);
}
static bool cb_has_trimmed(void* ud) {
    return static_cast<SmokeHarness*>(ud)->pbr.has_active_trimmed_textures();
}
static bool cb_native_copy_tex_region(
    void* ud,
    ID3D12GraphicsCommandList* cmd,
    const D3D12_TEXTURE_COPY_LOCATION* dst,
    UINT dx, UINT dy, UINT dz,
    const D3D12_TEXTURE_COPY_LOCATION* src,
    const D3D12_BOX* box,
    PFN_NativeCopyTextureRegion orig_fn)
{
    return static_cast<SmokeHarness*>(ud)->pbr.on_native_copy_texture_region(cmd, dst, dx, dy, dz, src, box, orig_fn);
}
static bool cb_rewrite_legacy_barriers(void* ud, UINT n, const D3D12_RESOURCE_BARRIER* in_b, D3D12_RESOURCE_BARRIER* out_b, UINT* out_n) {
    return static_cast<SmokeHarness*>(ud)->pbr.rewrite_legacy_barriers(n, in_b, out_b, out_n);
}
static bool cb_rewrite_enhanced_barriers(void* ud, UINT32 ng, const D3D12_BARRIER_GROUP* in_g, std::vector<D3D12_BARRIER_GROUP>& out_g, std::vector<D3D12_TEXTURE_BARRIER>& out_t) {
    return static_cast<SmokeHarness*>(ud)->pbr.rewrite_enhanced_barriers(ng, in_g, out_g, out_t);
}

static ComPtr<IDXGIAdapter1> pick_best_hardware_adapter() {
    ComPtr<IDXGIFactory6> factory6;
    if (SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory6))) && factory6) {
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0 && desc.DedicatedVideoMemory > 0) {
                return adapter;
            }
        }
    }

    ComPtr<IDXGIFactory4> factory4;
    CHECK_HR(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory4)), "CreateDXGIFactory2");
    ComPtr<IDXGIAdapter1> best;
    SIZE_T best_vram = 0;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory4->EnumAdapters1(i, &adapter) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            if (desc.DedicatedVideoMemory > best_vram) {
                best_vram = desc.DedicatedVideoMemory;
                best = adapter;
            }
        }
    }
    return best;
}

int main() {
    std::printf("=== RTX 3070 D3D12 Headless Hardware Smoke Test ===\n");

    ComPtr<IDXGIAdapter1> adapter = pick_best_hardware_adapter();
    CHECK(adapter != nullptr, "Must find a hardware DXGI adapter");

    ComPtr<ID3D12Device> device;
    CHECK_HR(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)), "D3D12CreateDevice");

    SmokeHarness h{};
    // Start with default OFF flags (just like Dawnwalker startup!) to exercise Regression Test A
    h.config.placed_heap_hooks_enabled.store(false);
    h.config.pbr_alloc_info_hook_enabled.store(false);

    // -------------------------------------------------------------------------
    // 1. Phase 1: Real DXGI 1.4 VRAM Telemetry via GetAdapterLuid -> EnumAdapterByLuid
    // -------------------------------------------------------------------------
    CHECK(h.telemetry.initialize(device.Get()), "VramTelemetry::initialize");
    CHECK(h.telemetry.sample(0, 0.90f), "VramTelemetry::sample");
    const auto sample = h.telemetry.get_latest_sample();
    std::printf("[Phase 1] Adapter: %s | Dedicated: %.0f MB | Local Usage/Budget: %.1f / %.1f MB | Non-Local: %.1f MB\n",
        h.telemetry.adapter_name().c_str(),
        static_cast<double>(h.telemetry.dedicated_vram_bytes()) / (1024.0 * 1024.0),
        static_cast<double>(sample.local_usage_bytes) / (1024.0 * 1024.0),
        static_cast<double>(sample.local_budget_bytes) / (1024.0 * 1024.0),
        static_cast<double>(sample.non_local_usage_bytes) / (1024.0 * 1024.0));
    CHECK(sample.local_budget_bytes > 0, "Local VRAM budget must be > 0");

    // Initialize Phase 2 & Phase 3 + wire native hooks
    CHECK(h.residency.initialize(device.Get(), &h.config), "ResidencyManager::initialize");
    h.pbr.initialize(&h.config, &h.residency);

    NativeD3D12HookCallbacks cbs{};
    cbs.user_data = &h;
    cbs.on_committed_resource_created = &cb_committed_created;
    cbs.is_placed_heap_hooks_active = &cb_placed_active;
    cbs.on_heap_created = &cb_heap_created;
    cbs.on_placed_resource_created = &cb_placed_created;
    cbs.is_alloc_info_hook_active = &cb_alloc_active;
    cbs.rewrite_alloc_descs_v0 = &cb_rewrite_alloc_v0;
    cbs.rewrite_alloc_descs_v1 = &cb_rewrite_alloc_v1;
    cbs.has_active_trimmed_textures = &cb_has_trimmed;
    cbs.on_native_copy_texture_region = &cb_native_copy_tex_region;
    cbs.rewrite_legacy_barriers = &cb_rewrite_legacy_barriers;
    cbs.rewrite_enhanced_barriers = &cb_rewrite_enhanced_barriers;
    cbs.is_tight_alignment_active = &cb_tight_active;
    cbs.on_tight_alignment_result = &cb_tight_result;
    register_native_d3d12_context(device.Get(), cbs);

    CHECK(install_native_device_vtable_hooks(device.Get()), "install_native_device_vtable_hooks");

    // -------------------------------------------------------------------------
    // 1b. Regression Test A: Dawnwalker Startup Repro (placed_heap_hooks_enabled == false)
    //     Must NEVER call SetResidencyPriority on Placed resources (which triggers RemoveDevice 0x887A0001).
    // -------------------------------------------------------------------------
    {
        D3D12_HEAP_DESC hdesc{};
        hdesc.SizeInBytes = 16ull * 1024ull * 1024ull;
        hdesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        hdesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        hdesc.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;

        ComPtr<ID3D12Heap> heap;
        CHECK_HR(device->CreateHeap(&hdesc, IID_PPV_ARGS(&heap)), "CreateHeap (Regression A)");

        // Exact 1x1 R8G8B8A8_TYPELESS Placed texture from Dawnwalker D3D12Resources.cpp:1050
        D3D12_RESOURCE_DESC tex1x1{};
        tex1x1.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex1x1.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        tex1x1.Width = 1;
        tex1x1.Height = 1;
        tex1x1.DepthOrArraySize = 1;
        tex1x1.MipLevels = 1;
        tex1x1.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
        tex1x1.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> placed_1x1;
        CHECK_HR(device->CreatePlacedResource(
            heap.Get(), 0, &tex1x1, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&placed_1x1)),
            "CreatePlacedResource 1x1 R8G8B8A8_TYPELESS");

        reshade::api::resource_desc rs_1x1{};
        rs_1x1.type = reshade::api::resource_type::texture_2d;
        rs_1x1.heap = reshade::api::memory_heap::default_;
        rs_1x1.usage = reshade::api::resource_usage::shader_resource;
        rs_1x1.texture.width = 1;
        rs_1x1.texture.height = 1;
        rs_1x1.texture.levels = 1;
        rs_1x1.texture.depth_or_layers = 1;
        rs_1x1.texture.samples = 1;
        rs_1x1.texture.format = reshade::api::format::r8g8b8a8_typeless;
        h.residency.on_init_resource(placed_1x1.Get(), rs_1x1, reshade::api::resource_usage::general);

        CHECK_HR(device->GetDeviceRemovedReason(), "Device must remain healthy after Placed 1x1 init with placed_heap_hooks_enabled=false");
        CHECK(h.residency.is_known_placed_resource(placed_1x1.Get()), "Placed 1x1 must be passively tracked as Placed");

        // Also test PbrInterceptor::on_init_resource with residency_enabled=false (previously probed SetResidencyPriority!)
        h.config.residency_enabled.store(false);
        D3D12_RESOURCE_DESC bc5_2k{};
        bc5_2k.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        bc5_2k.Width = 2048;
        bc5_2k.Height = 2048;
        bc5_2k.DepthOrArraySize = 1;
        bc5_2k.MipLevels = 12;
        bc5_2k.Format = DXGI_FORMAT_BC5_UNORM;
        bc5_2k.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> placed_bc5;
        CHECK_HR(device->CreatePlacedResource(
            heap.Get(), 65536, &bc5_2k, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&placed_bc5)),
            "CreatePlacedResource 2K BC5");

        reshade::api::resource_desc rs_bc5_4k{};
        rs_bc5_4k.type = reshade::api::resource_type::texture_2d;
        rs_bc5_4k.heap = reshade::api::memory_heap::default_;
        rs_bc5_4k.usage = reshade::api::resource_usage::shader_resource;
        rs_bc5_4k.texture.width = 4096;
        rs_bc5_4k.texture.height = 4096;
        rs_bc5_4k.texture.levels = 13;
        rs_bc5_4k.texture.depth_or_layers = 1;
        rs_bc5_4k.texture.samples = 1;
        rs_bc5_4k.texture.format = reshade::api::format::bc5_unorm;
        CHECK(h.pbr.on_create_resource(rs_bc5_4k, nullptr), "on_create_resource trims 4K BC5 -> 2K");
        h.residency.on_init_resource(placed_bc5.Get(), rs_bc5_4k, reshade::api::resource_usage::copy_dest);
        h.pbr.on_init_resource(placed_bc5.Get(), rs_bc5_4k);

        CHECK_HR(device->GetDeviceRemovedReason(), "Device must remain healthy after PbrInterceptor Placed init with residency_enabled=false");
        CHECK(h.residency.get_stats().placed_unmanaged_count >= 1u, "placed_unmanaged_count must increment when heap hooks are OFF");

        h.pbr.on_destroy_resource(placed_bc5.Get());
        h.residency.on_destroy_resource(placed_bc5.Get());
        h.residency.on_destroy_resource(placed_1x1.Get());

        h.config.residency_enabled.store(true);
        std::printf("[Regression A] Dawnwalker startup Placed-resource safety (placed_heap_hooks_enabled=false): OK\n");
    }

    // Enable optional Phase 2 & Phase 3 native toggles for the remaining tests
    h.config.placed_heap_hooks_enabled.store(true);
    h.config.pbr_alloc_info_hook_enabled.store(true);

    // -------------------------------------------------------------------------
    // 2. Phase 2: Committed Residency + Automatic MAXIMUM -> HIGH WDDM fallback
    // -------------------------------------------------------------------------
    {
        D3D12_HEAP_PROPERTIES default_hp{};
        default_hp.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC rt_desc{};
        rt_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rt_desc.Width = 2560;
        rt_desc.Height = 1440;
        rt_desc.DepthOrArraySize = 1;
        rt_desc.MipLevels = 1;
        rt_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        rt_desc.SampleDesc.Count = 1;
        rt_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        ComPtr<ID3D12Resource> rt_res;
        CHECK_HR(device->CreateCommittedResource(
            &default_hp, D3D12_HEAP_FLAG_NONE, &rt_desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&rt_res)),
            "CreateCommittedResource RT");
        rt_res->SetName(L"SL.DLSSG.HUDLessColor");

        reshade::api::resource_desc rs_rt{};
        rs_rt.type = reshade::api::resource_type::texture_2d;
        rs_rt.heap = reshade::api::memory_heap::default_;
        rs_rt.usage = reshade::api::resource_usage::render_target | reshade::api::resource_usage::unordered_access;
        rs_rt.texture.width = 2560;
        rs_rt.texture.height = 1440;
        rs_rt.texture.levels = 1;
        rs_rt.texture.depth_or_layers = 1;
        rs_rt.texture.format = reshade::api::format::r16g16b16a16_float;
        h.residency.on_init_resource(rt_res.Get(), rs_rt, reshade::api::resource_usage::render_target);

        const auto st = h.residency.get_stats();
        CHECK((st.committed_critical_max_granted + st.committed_critical_high_fallback) == 1u,
              "Committed RT/DLSS-FG resource must be granted MAXIMUM or HIGH fallback");
        CHECK(st.dlss_fg_protected_count == 1u, "DLSS/FG debug name must be detected");
        std::printf("[Phase 2 Committed] WDDM MAXIMUM supported: %s | MAX=%u HIGH_fallback=%u\n",
            st.wddm_maximum_supported ? "YES" : "NO (clean HIGH fallback)",
            st.committed_critical_max_granted,
            st.committed_critical_high_fallback);

        h.residency.on_destroy_resource(rt_res.Get());
    }

    // -------------------------------------------------------------------------
    // 3. Phase 2: Native CreateHeap + CreatePlacedResource Strict Monotonic Promotion + Destruction Cleanup
    // -------------------------------------------------------------------------
    {
        D3D12_HEAP_DESC hdesc{};
        hdesc.SizeInBytes = 64ull * 1024ull * 1024ull;
        hdesc.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
        hdesc.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        hdesc.Flags = D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;

        ComPtr<ID3D12Heap> shared_heap;
        CHECK_HR(device->CreateHeap(&hdesc, IID_PPV_ARGS(&shared_heap)), "CreateHeap (Tier-2 shared)");
        CHECK(h.residency.get_stats().heaps_tracked == 1u, "CreateHeap hook must track shared heap");

        // Place a secondary 2K BC5 texture (4+ MB) -> heap must drop to LOW
        D3D12_RESOURCE_DESC tex_desc{};
        tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex_desc.Width = 2048;
        tex_desc.Height = 2048;
        tex_desc.DepthOrArraySize = 1;
        tex_desc.MipLevels = 12;
        tex_desc.Format = DXGI_FORMAT_BC5_UNORM;
        tex_desc.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> placed_tex1;
        CHECK_HR(device->CreatePlacedResource(
            shared_heap.Get(), 0, &tex_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&placed_tex1)),
            "CreatePlacedResource #1");

        reshade::api::resource_desc rs_tex{};
        rs_tex.type = reshade::api::resource_type::texture_2d;
        rs_tex.heap = reshade::api::memory_heap::default_;
        rs_tex.usage = reshade::api::resource_usage::shader_resource;
        rs_tex.texture.width = 2048;
        rs_tex.texture.height = 2048;
        rs_tex.texture.levels = 12;
        rs_tex.texture.depth_or_layers = 1;
        rs_tex.texture.format = reshade::api::format::bc5_unorm;
        h.residency.on_init_resource(placed_tex1.Get(), rs_tex, reshade::api::resource_usage::general);

        CHECK(h.residency.get_stats().heaps_low == 1u, "Shared heap with only SecondaryLow texture must become LOW");

        // Now place a critical Render Target into the SAME heap -> monotonic promotion to MAXIMUM/HIGH
        D3D12_RESOURCE_DESC placed_rt_desc{};
        placed_rt_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        placed_rt_desc.Width = 1920;
        placed_rt_desc.Height = 1080;
        placed_rt_desc.DepthOrArraySize = 1;
        placed_rt_desc.MipLevels = 1;
        placed_rt_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        placed_rt_desc.SampleDesc.Count = 1;
        placed_rt_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        ComPtr<ID3D12Resource> placed_rt;
        CHECK_HR(device->CreatePlacedResource(
            shared_heap.Get(), 16ull * 1024ull * 1024ull, &placed_rt_desc, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&placed_rt)),
            "CreatePlacedResource RT");

        reshade::api::resource_desc rs_placed_rt{};
        rs_placed_rt.type = reshade::api::resource_type::texture_2d;
        rs_placed_rt.heap = reshade::api::memory_heap::default_;
        rs_placed_rt.usage = reshade::api::resource_usage::render_target;
        rs_placed_rt.texture.width = 1920;
        rs_placed_rt.texture.height = 1080;
        rs_placed_rt.texture.levels = 1;
        rs_placed_rt.texture.depth_or_layers = 1;
        rs_placed_rt.texture.format = reshade::api::format::r8g8b8a8_unorm;
        h.residency.on_init_resource(placed_rt.Get(), rs_placed_rt, reshade::api::resource_usage::render_target);

        {
            const auto st = h.residency.get_stats();
            CHECK(st.heaps_low == 0u, "Shared heap must no longer be LOW after hosting RT");
            CHECK((st.heaps_critical_max_granted + st.heaps_critical_high_fallback) == 1u,
                  "Shared heap must monotonically promote to MAXIMUM/HIGH");
        }

        // Place ANOTHER SecondaryLow texture in the SAME heap -> must NEVER degrade back to LOW!
        ComPtr<ID3D12Resource> placed_tex2;
        CHECK_HR(device->CreatePlacedResource(
            shared_heap.Get(), 32ull * 1024ull * 1024ull, &tex_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&placed_tex2)),
            "CreatePlacedResource #2");
        h.residency.on_init_resource(placed_tex2.Get(), rs_tex, reshade::api::resource_usage::general);

        {
            const auto st = h.residency.get_stats();
            CHECK(st.heaps_low == 0u, "Monotonic heap MUST NEVER degrade to LOW");
            CHECK((st.heaps_critical_max_granted + st.heaps_critical_high_fallback) == 1u,
                  "Monotonic heap must remain MAXIMUM/HIGH");
        }

        h.residency.on_destroy_resource(placed_tex1.Get());
        h.residency.on_destroy_resource(placed_rt.Get());
        h.residency.on_destroy_resource(placed_tex2.Get());
        placed_tex1.Reset();
        placed_rt.Reset();
        placed_tex2.Reset();
        shared_heap.Reset();

        // SetPrivateDataInterface destruction notifier must have fired synchronously on final Release!
        CHECK(h.residency.get_stats().heaps_tracked == 0u, "Destroyed ID3D12Heap must be unregistered via SetPrivateDataInterface");
        std::printf("[Phase 2 Placed Heap] Strict monotonic promotion + COM destruction cleanup verified.\n");
    }

    // -------------------------------------------------------------------------
    // 4. Phase 3: Stateless GetResourceAllocationInfo (0/1/2) VTable Hook Verification
    // -------------------------------------------------------------------------
    {
        D3D12_RESOURCE_DESC bc5_4k{};
        bc5_4k.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        bc5_4k.Width = 4096;
        bc5_4k.Height = 4096;
        bc5_4k.DepthOrArraySize = 1;
        bc5_4k.MipLevels = 13;
        bc5_4k.Format = DXGI_FORMAT_BC5_UNORM;
        bc5_4k.SampleDesc.Count = 1;
        bc5_4k.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        D3D12_RESOURCE_DESC srgb_4k = bc5_4k;
        srgb_4k.Format = DXGI_FORMAT_BC7_UNORM_SRGB;

        const D3D12_RESOURCE_ALLOCATION_INFO bc5_info = device->GetResourceAllocationInfo(0, 1, &bc5_4k);
        const D3D12_RESOURCE_ALLOCATION_INFO srgb_info = device->GetResourceAllocationInfo(0, 1, &srgb_4k);

        std::printf("[Phase 3 AllocInfo v0] 4K BC5_UNORM -> %.2f MB (trimmed 2K) | 4K BC7_SRGB -> %.2f MB (protected 4K)\n",
            static_cast<double>(bc5_info.SizeInBytes) / (1024.0 * 1024.0),
            static_cast<double>(srgb_info.SizeInBytes) / (1024.0 * 1024.0));

        CHECK(bc5_info.SizeInBytes > 4ull * 1024ull * 1024ull && bc5_info.SizeInBytes < 10ull * 1024ull * 1024ull,
              "GetResourceAllocationInfo must report 2K size (~5.4 MB) for 4K BC5_UNORM");
        CHECK(srgb_info.SizeInBytes >= 20ull * 1024ull * 1024ull,
              "GetResourceAllocationInfo must keep full 4K size (~21.4 MB) for BC7_UNORM_SRGB");

        ComPtr<ID3D12Device8> dev8;
        if (SUCCEEDED(device.As(&dev8)) && dev8) {
            D3D12_RESOURCE_DESC1 bc4_4k{};
            bc4_4k.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            bc4_4k.Width = 4096;
            bc4_4k.Height = 4096;
            bc4_4k.DepthOrArraySize = 1;
            bc4_4k.MipLevels = 13;
            bc4_4k.Format = DXGI_FORMAT_BC4_UNORM;
            bc4_4k.SampleDesc.Count = 1;
            bc4_4k.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

            D3D12_RESOURCE_ALLOCATION_INFO1 info1{};
            const D3D12_RESOURCE_ALLOCATION_INFO bc4_info = dev8->GetResourceAllocationInfo2(0, 1, &bc4_4k, &info1);
            std::printf("[Phase 3 AllocInfo v2] 4K BC4_UNORM -> %.2f MB (trimmed 2K)\n",
                static_cast<double>(bc4_info.SizeInBytes) / (1024.0 * 1024.0));
            CHECK(bc4_info.SizeInBytes > 2ull * 1024ull * 1024ull && bc4_info.SizeInBytes < 5ull * 1024ull * 1024ull,
                  "GetResourceAllocationInfo2 must report 2K size (~2.7 MB) for 4K BC4_UNORM");
        }
    }

    // -------------------------------------------------------------------------
    // 5. Phase 3: Per-Subresource ResourceBarrier & Enhanced Barrier VTable Hook on Live RTX 3070 Queue
    // -------------------------------------------------------------------------
    {
        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        ComPtr<ID3D12CommandQueue> queue;
        CHECK_HR(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue)), "CreateCommandQueue");

        ComPtr<ID3D12CommandAllocator> alloc;
        CHECK_HR(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)), "CreateCommandAllocator");

        ComPtr<ID3D12GraphicsCommandList> cmd;
        CHECK_HR(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cmd)), "CreateCommandList");

        CHECK(install_native_cmdlist_vtable_hooks(cmd.Get()), "install_native_cmdlist_vtable_hooks");

        // Create actual trimmed 2048x2048 (12 mips) BC5_UNORM texture, registered as trimmed 4K (13 mips)
        D3D12_HEAP_PROPERTIES default_hp{};
        default_hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC trimmed_desc{};
        trimmed_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        trimmed_desc.Width = 2048;
        trimmed_desc.Height = 2048;
        trimmed_desc.DepthOrArraySize = 1;
        trimmed_desc.MipLevels = 12;
        trimmed_desc.Format = DXGI_FORMAT_BC5_UNORM;
        trimmed_desc.SampleDesc.Count = 1;

        ComPtr<ID3D12Resource> trimmed_tex;
        CHECK_HR(device->CreateCommittedResource(
            &default_hp, D3D12_HEAP_FLAG_NONE, &trimmed_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&trimmed_tex)),
            "CreateCommittedResource trimmed 2K texture");

        h.pbr.register_trimmed_resource_for_test(
            trimmed_tex.Get(), 4096, 4096, 13, 1, DXGI_FORMAT_BC5_UNORM, false, false);

        // Engine issues per-subresource transition barriers for original mips 0..12
        // (Subresource 0 MUST be dropped; Subresources 1..12 MUST remap to 0..11 so Subresource 12 doesn't crash/device-remove!)
        std::vector<D3D12_RESOURCE_BARRIER> to_copy(13);
        std::vector<D3D12_RESOURCE_BARRIER> to_srv(13);
        for (UINT m = 0; m < 13; ++m) {
            to_copy[m].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_copy[m].Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
            to_copy[m].Transition.pResource = trimmed_tex.Get();
            to_copy[m].Transition.Subresource = m;
            to_copy[m].Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
            to_copy[m].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;

            to_srv[m] = to_copy[m];
            to_srv[m].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            to_srv[m].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }

        cmd->ResourceBarrier(static_cast<UINT>(to_copy.size()), to_copy.data());
        cmd->ResourceBarrier(static_cast<UINT>(to_srv.size()), to_srv.data());

        // Also test Enhanced Barrier (ID3D12GraphicsCommandList7::Barrier) if supported by the RTX 3070 driver
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 opts12{};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &opts12, sizeof(opts12))) &&
            opts12.EnhancedBarriersSupported)
        {
            ComPtr<ID3D12GraphicsCommandList7> cmd7;
            if (SUCCEEDED(cmd.As(&cmd7)) && cmd7) {
                D3D12_TEXTURE_BARRIER tb[2]{};
                // Barrier 0: Mip 0 only -> MUST be dropped
                tb[0].SyncBefore = D3D12_BARRIER_SYNC_ALL;
                tb[0].SyncAfter = D3D12_BARRIER_SYNC_ALL;
                tb[0].AccessBefore = D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
                tb[0].AccessAfter = D3D12_BARRIER_ACCESS_SHADER_RESOURCE;
                tb[0].LayoutBefore = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
                tb[0].LayoutAfter = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
                tb[0].pResource = trimmed_tex.Get();
                tb[0].Subresources = {0, 1, 0, 1, 0, 1};

                // Barrier 1: Full original mip range [0, 13) -> MUST remap to [0, 12)
                tb[1] = tb[0];
                tb[1].Subresources = {0, 13, 0, 1, 0, 1};

                D3D12_BARRIER_GROUP grp{};
                grp.Type = D3D12_BARRIER_TYPE_TEXTURE;
                grp.NumBarriers = 2;
                grp.pTextureBarriers = tb;
                cmd7->Barrier(1, &grp);
                std::printf("[Phase 3 EnhancedBarrier] Exercised ID3D12GraphicsCommandList7::Barrier on RTX 3070.\n");
            }
        }

        CHECK_HR(cmd->Close(), "CommandList::Close");

        ID3D12CommandList* lists[1] = {cmd.Get()};
        queue->ExecuteCommandLists(1, lists);

        ComPtr<ID3D12Fence> fence;
        CHECK_HR(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
        HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CHECK(evt != nullptr, "CreateEventW");
        CHECK_HR(queue->Signal(fence.Get(), 1), "Queue::Signal");
        CHECK_HR(fence->SetEventOnCompletion(1, evt), "Fence::SetEventOnCompletion");
        WaitForSingleObject(evt, 5000);
        CloseHandle(evt);

        CHECK_HR(device->GetDeviceRemovedReason(), "Device must NOT be removed after remapped per-subresource barriers");

        const auto ps = h.pbr.get_stats();
        std::printf("[Phase 3 Barriers] Mip0 dropped=%llu | Subresources remapped=%llu | GetDeviceRemovedReason=S_OK\n",
            static_cast<unsigned long long>(ps.barriers_mip0_dropped),
            static_cast<unsigned long long>(ps.barriers_subresource_remapped));
        CHECK(ps.barriers_mip0_dropped >= 2u, "At least 2 Mip-0 barriers must have been dropped");
        CHECK(ps.barriers_subresource_remapped >= 24u, "At least 24 subresource barriers must have been remapped");

        // ---------------------------------------------------------------------
        // 6. Regression Test B: Full 4K -> 2K BC5_UNORM 13-Mip Chain Upload
        //    Including 2x2 (mip 11) and 1x1 (mip 12) via native CopyTextureRegion!
        // ---------------------------------------------------------------------
        {
            D3D12_RESOURCE_DESC orig_4k_desc = trimmed_desc;
            orig_4k_desc.Width = 4096;
            orig_4k_desc.Height = 4096;
            orig_4k_desc.MipLevels = 13;

            D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[13]{};
            UINT64 total_upload_bytes = 0;
            device->GetCopyableFootprints(&orig_4k_desc, 0, 13, 0, footprints, nullptr, nullptr, &total_upload_bytes);

            D3D12_HEAP_PROPERTIES upload_hp{};
            upload_hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC buf_desc{};
            buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            buf_desc.Width = total_upload_bytes;
            buf_desc.Height = 1;
            buf_desc.DepthOrArraySize = 1;
            buf_desc.MipLevels = 1;
            buf_desc.Format = DXGI_FORMAT_UNKNOWN;
            buf_desc.SampleDesc.Count = 1;
            buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            ComPtr<ID3D12Resource> upload_buf;
            CHECK_HR(device->CreateCommittedResource(
                &upload_hp, D3D12_HEAP_FLAG_NONE, &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload_buf)),
                "CreateCommittedResource upload staging buffer");

            CHECK_HR(alloc->Reset(), "CommandAllocator::Reset");
            CHECK_HR(cmd->Reset(alloc.Get(), nullptr), "CommandList::Reset");

            D3D12_RESOURCE_BARRIER to_copy_all{};
            to_copy_all.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            to_copy_all.Transition.pResource = trimmed_tex.Get();
            to_copy_all.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            to_copy_all.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            to_copy_all.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            cmd->ResourceBarrier(1, &to_copy_all);

            for (UINT m = 0; m < 13; ++m) {
                D3D12_TEXTURE_COPY_LOCATION src_loc{};
                src_loc.pResource = upload_buf.Get();
                src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                src_loc.PlacedFootprint = footprints[m];

                D3D12_TEXTURE_COPY_LOCATION dst_loc{};
                dst_loc.pResource = trimmed_tex.Get();
                dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                dst_loc.SubresourceIndex = m;

                cmd->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);
            }

            D3D12_RESOURCE_BARRIER to_srv_all = to_copy_all;
            to_srv_all.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            to_srv_all.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            cmd->ResourceBarrier(1, &to_srv_all);

            CHECK_HR(cmd->Close(), "CommandList::Close (Regression B)");
            ID3D12CommandList* lists_b[1] = {cmd.Get()};
            queue->ExecuteCommandLists(1, lists_b);

            HANDLE evt_b = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            CHECK(evt_b != nullptr, "CreateEventW (Regression B)");
            CHECK_HR(queue->Signal(fence.Get(), 2), "Queue::Signal (Regression B)");
            CHECK_HR(fence->SetEventOnCompletion(2, evt_b), "Fence::SetEventOnCompletion (Regression B)");
            WaitForSingleObject(evt_b, 5000);
            CloseHandle(evt_b);

            CHECK_HR(device->GetDeviceRemovedReason(), "Device must NOT be removed after full 13-mip BC5 upload including 2x2 and 1x1 mips");

            const auto ps_b = h.pbr.get_stats();
            std::printf("[Regression B] Full 13-mip BC5 upload (4096->1x1): Mip0 dropped=%llu | Remapped=%llu | GetDeviceRemovedReason=S_OK\n",
                static_cast<unsigned long long>(ps_b.mip0_uploads_dropped),
                static_cast<unsigned long long>(ps_b.copy_tex_regions_remapped));
            CHECK(ps_b.mip0_uploads_dropped >= 1u, "Mip 0 upload must have been dropped");
            CHECK(ps_b.copy_tex_regions_remapped >= 12u, "All 12 remaining mips (2048..1x1) must have been remapped cleanly");
        }

        h.pbr.on_destroy_resource(trimmed_tex.Get());

        // Regression C: on_copy_resource re-entrancy bypass, Case A partial upload, Case B pSrcBox OOB, AllocInfo MipLevels==0
        {
            static int s_log_calls = 0;
            s_log_calls = 0;
            h.pbr.set_log_callback([](const char* msg) {
                if (msg != nullptr) {
                    ++s_log_calls;
                }
            });

            // 1) on_copy_resource_native re-entrancy bypass (untrimmed 4K BC5 -> trimmed 2K BC5)
            D3D12_HEAP_PROPERTIES def_hp{};
            def_hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            D3D12_RESOURCE_DESC src_4k_desc{};
            src_4k_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            src_4k_desc.Width = 4096;
            src_4k_desc.Height = 4096;
            src_4k_desc.DepthOrArraySize = 1;
            src_4k_desc.MipLevels = 13;
            src_4k_desc.Format = DXGI_FORMAT_BC5_UNORM;
            src_4k_desc.SampleDesc.Count = 1;

            ComPtr<ID3D12Resource> src_4k;
            CHECK_HR(device->CreateCommittedResource(
                &def_hp, D3D12_HEAP_FLAG_NONE, &src_4k_desc, D3D12_RESOURCE_STATE_COPY_SOURCE, nullptr, IID_PPV_ARGS(&src_4k)),
                "CreateCommittedResource 4K BC5 source");

            D3D12_RESOURCE_DESC dst_2k_desc = src_4k_desc;
            dst_2k_desc.Width = 2048;
            dst_2k_desc.Height = 2048;
            dst_2k_desc.MipLevels = 12;

            ComPtr<ID3D12Resource> dst_2k;
            CHECK_HR(device->CreateCommittedResource(
                &def_hp, D3D12_HEAP_FLAG_NONE, &dst_2k_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&dst_2k)),
                "CreateCommittedResource 2K BC5 dest");

            h.pbr.register_trimmed_resource_for_test(dst_2k.Get(), 4096, 4096, 13, 1, DXGI_FORMAT_BC5_UNORM, false, false);

            CHECK_HR(alloc->Reset(), "CommandAllocator::Reset (Regression C)");
            CHECK_HR(cmd->Reset(alloc.Get(), nullptr), "CommandList::Reset (Regression C)");

            const auto before_copy_res = h.pbr.get_stats();
            CHECK(h.pbr.on_copy_resource_native(cmd.Get(), src_4k.Get(), dst_2k.Get()),
                  "on_copy_resource_native must handle 4K->2K copy");
            const auto after_copy_res = h.pbr.get_stats();
            CHECK(after_copy_res.copy_tex_regions_remapped == before_copy_res.copy_tex_regions_remapped + 12u,
                  "on_copy_resource_native must emit 12 CopyTextureRegion calls without double-remapping");
            CHECK(after_copy_res.invalid_copies_dropped == before_copy_res.invalid_copies_dropped,
                  "on_copy_resource_native must not drop valid 4K->2K subresources on re-entry");

            // 2) Case A partial upload (src_box != nullptr, dst_x/y != 0): must NOT trigger false AdaptedMips
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT partial_fp{};
            partial_fp.Offset = 0;
            partial_fp.Footprint.Format = DXGI_FORMAT_BC5_UNORM;
            partial_fp.Footprint.Width = 1024;
            partial_fp.Footprint.Height = 1024;
            partial_fp.Footprint.Depth = 1;
            partial_fp.Footprint.RowPitch = 4096;

            D3D12_HEAP_PROPERTIES up_hp{};
            up_hp.Type = D3D12_HEAP_TYPE_UPLOAD;
            D3D12_RESOURCE_DESC up_desc{};
            up_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            up_desc.Width = 4096ull * 1024ull;
            up_desc.Height = 1;
            up_desc.DepthOrArraySize = 1;
            up_desc.MipLevels = 1;
            up_desc.Format = DXGI_FORMAT_UNKNOWN;
            up_desc.SampleDesc.Count = 1;
            up_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            ComPtr<ID3D12Resource> partial_buf;
            CHECK_HR(device->CreateCommittedResource(
                &up_hp, D3D12_HEAP_FLAG_NONE, &up_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&partial_buf)),
                "CreateCommittedResource partial upload buffer");

            D3D12_TEXTURE_COPY_LOCATION psrc{};
            psrc.pResource = partial_buf.Get();
            psrc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            psrc.PlacedFootprint = partial_fp;

            D3D12_TEXTURE_COPY_LOCATION pdst{};
            pdst.pResource = dst_2k.Get();
            pdst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            pdst.SubresourceIndex = 1; // orig mip 1 (2048x2048) -> remaps to 0

            D3D12_BOX valid_box{0, 0, 0, 256, 256, 1};
            cmd->CopyTextureRegion(&pdst, 256, 256, 0, &psrc, &valid_box);

            // Subsequent mip 0 upload MUST still be dropped (proving partial upload didn't set AdaptedMips)
            const uint64_t drops_before_mip0 = h.pbr.get_stats().mip0_uploads_dropped;
            pdst.SubresourceIndex = 0;
            cmd->CopyTextureRegion(&pdst, 0, 0, 0, &psrc, &valid_box);
            CHECK(h.pbr.get_stats().mip0_uploads_dropped == drops_before_mip0 + 1u,
                  "Partial upload in Case A must not falsely classify texture as AdaptedMips");

            // OOB Case A partial upload (dst_x=2048 + 256 > 2048) must be dropped cleanly
            const uint64_t invalid_before_a = h.pbr.get_stats().invalid_copies_dropped;
            pdst.SubresourceIndex = 1;
            cmd->CopyTextureRegion(&pdst, 2048, 0, 0, &psrc, &valid_box);
            CHECK(h.pbr.get_stats().invalid_copies_dropped == invalid_before_a + 1u,
                  "OOB Case A partial upload must be dropped safely");

            // 3) Case B Texture->Texture with pSrcBox != nullptr out-of-bounds (dst_x=1920 + 256 > 2048)
            D3D12_TEXTURE_COPY_LOCATION b_src{};
            b_src.pResource = src_4k.Get();
            b_src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            b_src.SubresourceIndex = 1; // 2048x2048
            D3D12_TEXTURE_COPY_LOCATION b_dst{};
            b_dst.pResource = dst_2k.Get();
            b_dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            b_dst.SubresourceIndex = 1; // remaps to 0 (2048x2048)

            const uint64_t invalid_before_b = h.pbr.get_stats().invalid_copies_dropped;
            cmd->CopyTextureRegion(&b_dst, 1920, 0, 0, &b_src, &valid_box);
            CHECK(h.pbr.get_stats().invalid_copies_dropped == invalid_before_b + 1u,
                  "OOB Case B pSrcBox copy must be dropped safely");
            CHECK(s_log_calls >= 2, "Rate-limited log callback must record OOB copy diagnostics");

            CHECK_HR(cmd->Close(), "CommandList::Close (Regression C)");
            ID3D12CommandList* lists_c[1] = {cmd.Get()};
            queue->ExecuteCommandLists(1, lists_c);

            HANDLE evt_c = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            CHECK(evt_c != nullptr, "CreateEventW (Regression C)");
            CHECK_HR(queue->Signal(fence.Get(), 3), "Queue::Signal (Regression C)");
            CHECK_HR(fence->SetEventOnCompletion(3, evt_c), "Fence::SetEventOnCompletion (Regression C)");
            WaitForSingleObject(evt_c, 5000);
            CloseHandle(evt_c);

            CHECK_HR(device->GetDeviceRemovedReason(), "Device must remain S_OK after Regression C");

            // 4) AllocInfo v0: MipLevels==0 -> 12 (no underflow) and SMALL_RESOURCE_PLACEMENT_ALIGNMENT skipped
            D3D12_RESOURCE_DESC alloc_in[2]{};
            alloc_in[0] = src_4k_desc;
            alloc_in[0].MipLevels = 0;
            alloc_in[1] = src_4k_desc;
            alloc_in[1].Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
            D3D12_RESOURCE_DESC alloc_out[2]{};
            CHECK(h.pbr.rewrite_alloc_descs_v0(2, alloc_in, alloc_out), "rewrite_alloc_descs_v0 must rewrite MipLevels==0");
            CHECK(alloc_out[0].Width == 2048 && alloc_out[0].Height == 2048 && alloc_out[0].MipLevels == 12,
                  "MipLevels==0 on 4K must rewrite to 12 mips at 2K");
            CHECK(alloc_out[1].Width == 4096 && alloc_out[1].MipLevels == 13,
                  "D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT must not be rewritten");

            h.pbr.on_destroy_resource(dst_2k.Get());
            h.pbr.set_log_callback(nullptr);
            std::printf("[Regression C] Re-entrancy bypass, Case A/B bounds & AllocInfo MipLevels==0: OK\n");
        }
    }

    // -------------------------------------------------------------------------
    // 5. Phase 4: DX12 Tight Alignment (Tier 1 detection + 4 KB buffer probe)
    // -------------------------------------------------------------------------
    {
        h.tight_tier = query_tight_alignment_support(device.Get());
        if (h.tight_tier >= TightAlignmentTier::Tier1) {
            D3D12_RESOURCE_DESC buf_no_tight{};
            buf_no_tight.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            buf_no_tight.Width = 4096;
            buf_no_tight.Height = 1;
            buf_no_tight.DepthOrArraySize = 1;
            buf_no_tight.MipLevels = 1;
            buf_no_tight.Format = DXGI_FORMAT_UNKNOWN;
            buf_no_tight.SampleDesc.Count = 1;
            buf_no_tight.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

            D3D12_RESOURCE_DESC buf_tight = buf_no_tight;
            buf_tight.Flags = kD3D12ResourceFlagUseTightAlignment;

            const D3D12_RESOURCE_ALLOCATION_INFO info_std = device->GetResourceAllocationInfo(0, 1, &buf_no_tight);
            const D3D12_RESOURCE_ALLOCATION_INFO info_ta = device->GetResourceAllocationInfo(0, 1, &buf_tight);

            h.config.tight_alignment_enabled.store(true);
            D3D12_HEAP_PROPERTIES def_hp{};
            def_hp.Type = D3D12_HEAP_TYPE_DEFAULT;
            ComPtr<ID3D12Resource> tight_buf;
            CHECK_HR(device->CreateCommittedResource(
                &def_hp, D3D12_HEAP_FLAG_NONE, &buf_no_tight, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&tight_buf)),
                "CreateCommittedResource 4 KB buffer with TightAlignment hook");
            CHECK_HR(device->GetDeviceRemovedReason(), "Device must remain S_OK after TightAlignment Committed buffer");

            std::printf("[Phase 4 TightAlignment] Tier 1 SUPPORTED | 4KB AllocInfo std=(%llu B, align %llu) vs tight=(%llu B, align %llu) | hook ok=%llu fb=%llu\n",
                static_cast<unsigned long long>(info_std.SizeInBytes),
                static_cast<unsigned long long>(info_std.Alignment),
                static_cast<unsigned long long>(info_ta.SizeInBytes),
                static_cast<unsigned long long>(info_ta.Alignment),
                static_cast<unsigned long long>(h.tight_ok),
                static_cast<unsigned long long>(h.tight_fb));
        } else {
            std::printf("[Phase 4 TightAlignment] Tier 1 NOT SUPPORTED on current driver/OS (clean fallback, toggle disabled).\n");
        }
    }

    h.pbr.shutdown();
    h.residency.shutdown();
    h.telemetry.shutdown();
    unregister_native_d3d12_context(device.Get());
    uninstall_all_native_vtable_hooks();

    std::printf("[PASS] RTX 3070 D3D12 Headless Hardware Smoke Test succeeded completely!\n");
    return 0;
}
