#include "core/reshade_pch.hpp"

#include "core/config.hpp"
#include "core/d3d12_vtable.hpp"
#include "core/device_context.hpp"
#include "ui/overlay_panel.hpp"

#include <d3d12.h>
#include <cstdio>

extern "C" __declspec(dllexport) const char* NAME = "RTX 3070 VRAM & Residency Shield";
extern "C" __declspec(dllexport) const char* DESCRIPTION =
    "DX12 VRAM telemetry, SetResidencyPriority shield, and selective PBR Mip-0 trimmer for 8GB RTX 3070 (sm_86) at 1440p. Coexists with dlssg_for_sm86.";

namespace {

vram_shield::ModConfig g_config{};

void on_init_device(reshade::api::device* device) {
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return;
    }

    auto* ctx = device->create_private_data<vram_shield::DeviceContext>();
    if (ctx == nullptr) {
        return;
    }
    auto* native_dev = reinterpret_cast<ID3D12Device*>(device->get_native());
    ctx->initialize(native_dev, &g_config);

    ctx->telemetry.sample(0u, g_config.spillover_warn_ratio.load(std::memory_order_relaxed));
    const auto sample = ctx->telemetry.get_latest_sample();
    const auto hook_stats = vram_shield::get_native_hook_stats();
    char msg[320]{};
    std::snprintf(
        msg, sizeof(msg),
        "RTX 3070 VRAM Shield: Initialized on DX12 (%s, Dedicated=%.0f MB, Local=%.0f/%.0f MB, CommittedAllowlist=%s, PlacedHeapHooks=%s).",
        ctx->telemetry.adapter_name().c_str(),
        static_cast<double>(ctx->telemetry.dedicated_vram_bytes()) / (1024.0 * 1024.0),
        static_cast<double>(sample.local_usage_bytes) / (1024.0 * 1024.0),
        static_cast<double>(sample.local_budget_bytes) / (1024.0 * 1024.0),
        hook_stats.committed_hooks_installed ? "ON" : "OFF",
        g_config.placed_heap_hooks_enabled.load(std::memory_order_relaxed) ? "ON" : "OFF");
    reshade::log::message(reshade::log::level::info, msg);
}

void on_destroy_device(reshade::api::device* device) {
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return;
    }

    if (auto* ctx = device->get_private_data<vram_shield::DeviceContext>()) {
        ctx->shutdown();
    }
    device->destroy_private_data<vram_shield::DeviceContext>();
}

void on_init_command_list(reshade::api::command_list* cmd_list) {
    if (cmd_list == nullptr) {
        return;
    }
    auto* device = cmd_list->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return;
    }
    if (auto* ctx = device->get_private_data<vram_shield::DeviceContext>()) {
        auto* native_cmd = reinterpret_cast<ID3D12GraphicsCommandList*>(cmd_list->get_native());
        ctx->on_command_list_initialized(native_cmd);
    }
}

bool on_create_resource(
    reshade::api::device* device,
    reshade::api::resource_desc& desc,
    reshade::api::subresource_data* initial_data,
    reshade::api::resource_usage)
{
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return false;
    }
    auto* ctx = device->get_private_data<vram_shield::DeviceContext>();
    return (ctx != nullptr) && ctx->pbr.on_create_resource(desc, initial_data);
}

void on_init_resource(
    reshade::api::device* device,
    const reshade::api::resource_desc& desc,
    const reshade::api::subresource_data*,
    reshade::api::resource_usage initial_state,
    reshade::api::resource resource)
{
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || resource.handle == 0u) {
        return;
    }
    auto* ctx = device->get_private_data<vram_shield::DeviceContext>();
    if (ctx == nullptr) {
        return;
    }
    auto* native_res = reinterpret_cast<ID3D12Resource*>(resource.handle);

    // Run ResidencyManager first so Placed vs Committed classification is ready for Phase 3 stats
    ctx->residency.on_init_resource(native_res, desc, initial_state);
    ctx->pbr.on_init_resource(native_res, desc);
}

void on_destroy_resource(reshade::api::device* device, reshade::api::resource resource) {
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || resource.handle == 0u) {
        return;
    }
    if (auto* ctx = device->get_private_data<vram_shield::DeviceContext>()) {
        auto* native_res = reinterpret_cast<ID3D12Resource*>(resource.handle);
        ctx->pbr.on_destroy_resource(native_res);
        ctx->residency.on_destroy_resource(native_res);
    }
}

bool on_create_resource_view(
    reshade::api::device* device,
    reshade::api::resource resource,
    reshade::api::resource_usage,
    reshade::api::resource_view_desc& desc)
{
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || resource.handle == 0u) {
        return false;
    }
    auto* ctx = device->get_private_data<vram_shield::DeviceContext>();
    if (ctx == nullptr) {
        return false;
    }
    auto* native_res = reinterpret_cast<ID3D12Resource*>(resource.handle);
    return ctx->pbr.on_create_resource_view(native_res, desc);
}

void on_init_resource_view(
    reshade::api::device* device,
    reshade::api::resource resource,
    reshade::api::resource_usage usage_type,
    const reshade::api::resource_view_desc&,
    reshade::api::resource_view)
{
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12 || resource.handle == 0u) {
        return;
    }
    if (auto* ctx = device->get_private_data<vram_shield::DeviceContext>()) {
        auto* native_res = reinterpret_cast<ID3D12Resource*>(resource.handle);
        ctx->residency.on_init_resource_view(native_res, usage_type);
    }
}

bool on_copy_resource(
    reshade::api::command_list* cmd_list,
    reshade::api::resource source,
    reshade::api::resource dest)
{
    if (cmd_list == nullptr) {
        return false;
    }
    auto* device = cmd_list->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return false;
    }
    auto* ctx = device->get_private_data<vram_shield::DeviceContext>();
    return (ctx != nullptr) && ctx->pbr.on_copy_resource(cmd_list, source, dest);
}

void on_present(
    reshade::api::command_queue* queue,
    reshade::api::swapchain*,
    const reshade::api::rect*,
    const reshade::api::rect*,
    uint32_t,
    const reshade::api::rect*)
{
    if (queue == nullptr || !g_config.telemetry_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    auto* device = queue->get_device();
    if (device == nullptr || device->get_api() != reshade::api::device_api::d3d12) {
        return;
    }
    if (auto* ctx = device->get_private_data<vram_shield::DeviceContext>()) {
        ctx->telemetry.sample(
            ctx->residency.tracked_staging_bytes(),
            g_config.spillover_warn_ratio.load(std::memory_order_relaxed));
    }
}

void on_draw_settings_overlay(reshade::api::effect_runtime* runtime) {
    vram_shield::draw_settings_overlay(runtime, g_config);
}

void on_draw_window_overlay(reshade::api::effect_runtime* runtime) {
    vram_shield::draw_floating_hud_overlay(runtime, g_config);
}

} // namespace

BOOL APIENTRY DllMain(HMODULE hModule, DWORD fdwReason, LPVOID) {
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hModule);
        if (!reshade::register_addon(hModule)) {
            return FALSE;
        }
        vram_shield::load_config_from_reshade(g_config);

        reshade::register_event<reshade::addon_event::init_device>(&on_init_device);
        reshade::register_event<reshade::addon_event::destroy_device>(&on_destroy_device);
        reshade::register_event<reshade::addon_event::init_command_list>(&on_init_command_list);
        reshade::register_event<reshade::addon_event::create_resource>(&on_create_resource);
        reshade::register_event<reshade::addon_event::init_resource>(&on_init_resource);
        reshade::register_event<reshade::addon_event::destroy_resource>(&on_destroy_resource);
        reshade::register_event<reshade::addon_event::create_resource_view>(&on_create_resource_view);
        reshade::register_event<reshade::addon_event::init_resource_view>(&on_init_resource_view);
        reshade::register_event<reshade::addon_event::copy_resource>(&on_copy_resource);
        reshade::register_event<reshade::addon_event::present>(&on_present);

        reshade::register_overlay(nullptr, &on_draw_settings_overlay);
        reshade::register_overlay("RTX 3070 VRAM Shield", &on_draw_window_overlay);
        break;

    case DLL_PROCESS_DETACH:
        reshade::unregister_overlay("RTX 3070 VRAM Shield", &on_draw_window_overlay);
        reshade::unregister_overlay(nullptr, &on_draw_settings_overlay);

        reshade::unregister_event<reshade::addon_event::present>(&on_present);
        reshade::unregister_event<reshade::addon_event::copy_resource>(&on_copy_resource);
        reshade::unregister_event<reshade::addon_event::init_resource_view>(&on_init_resource_view);
        reshade::unregister_event<reshade::addon_event::create_resource_view>(&on_create_resource_view);
        reshade::unregister_event<reshade::addon_event::destroy_resource>(&on_destroy_resource);
        reshade::unregister_event<reshade::addon_event::init_resource>(&on_init_resource);
        reshade::unregister_event<reshade::addon_event::create_resource>(&on_create_resource);
        reshade::unregister_event<reshade::addon_event::init_command_list>(&on_init_command_list);
        reshade::unregister_event<reshade::addon_event::destroy_device>(&on_destroy_device);
        reshade::unregister_event<reshade::addon_event::init_device>(&on_init_device);

        vram_shield::uninstall_all_native_vtable_hooks();
        reshade::unregister_addon(hModule);
        break;
    }

    return TRUE;
}
