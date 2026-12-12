#include "core/reshade_pch.hpp"
#include "ui/overlay_panel.hpp"
#include "core/d3d12_vtable.hpp"
#include "core/device_context.hpp"

#include <algorithm>
#include <array>
#include <cstdio>

namespace vram_shield {

namespace {

constexpr double kBytesToMB = 1.0 / (1024.0 * 1024.0);
constexpr double kBytesToGB = 1.0 / (1024.0 * 1024.0 * 1024.0);

ImVec4 color_for_pressure(VramPressureState state) noexcept {
    switch (state) {
    case VramPressureState::SpilloverActive: return ImVec4(0.95f, 0.22f, 0.22f, 1.0f);
    case VramPressureState::BudgetPressure:  return ImVec4(0.98f, 0.72f, 0.16f, 1.0f);
    case VramPressureState::Optimal:
    default:                                 return ImVec4(0.20f, 0.85f, 0.42f, 1.0f);
    }
}

const char* label_for_pressure(VramPressureState state) noexcept {
    switch (state) {
    case VramPressureState::SpilloverActive: return "DERRAME PCIe ACTIVO (Riesgo Stutter)";
    case VramPressureState::BudgetPressure:  return "PRESION VRAM ALTA (Cerca del Budget)";
    case VramPressureState::Optimal:
    default:                                 return "OPTIMO (GDDR6 Saludable)";
    }
}

DeviceContext* get_device_context(reshade::api::effect_runtime* runtime) {
    if (runtime == nullptr) {
        return nullptr;
    }
    auto* dev = runtime->get_device();
    if (dev == nullptr || dev->get_api() != reshade::api::device_api::d3d12) {
        return nullptr;
    }
    return dev->get_private_data<DeviceContext>();
}

} // namespace

void draw_settings_overlay(reshade::api::effect_runtime* runtime, ModConfig& cfg) {
    DeviceContext* ctx = get_device_context(runtime);
    if (ctx == nullptr || ctx->native_device == nullptr) {
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f),
            "RTX 3070 VRAM Shield solo opera en DirectX 12 (dispositivo DX12 no activo).");
        return;
    }

    bool config_dirty = false;
    const NativeHookStats hook_stats = get_native_hook_stats();

    // Cabecera de hardware
    ImGui::Text("GPU DX12 (LUID): %s (%.2f GB GDDR6)",
        ctx->telemetry.adapter_name().c_str(),
        static_cast<double>(ctx->telemetry.dedicated_vram_bytes()) * kBytesToGB);
    ImGui::TextDisabled("Coexistencia dlssg_for_sm86: OK (ReShade Add-on API, sin proxy SwapChain)");
    ImGui::TextDisabled("Hooks CmdList Barreras: %u vtable(s) | EnhancedBarrier: %s | Hooks Device: %u",
        hook_stats.cmdlist_vtables_hooked,
        hook_stats.enhanced_barrier_hooked ? "SI" : "NO",
        hook_stats.device_vtables_hooked);

    bool mini_hud = cfg.show_mini_hud.load(std::memory_order_relaxed);
    if (ImGui::Checkbox("Mostrar Mini-HUD compacto en ventana flotante", &mini_hud)) {
        cfg.show_mini_hud.store(mini_hud, std::memory_order_relaxed);
        config_dirty = true;
    }

    ImGui::Separator();

    // =========================================================================
    // FASE 1: Telemetria VRAM Real (IDXGIAdapter3::QueryVideoMemoryInfo)
    // =========================================================================
    if (ImGui::CollapsingHeader("Fase 1: Telemetria VRAM Real (DXGI 1.4)", ImGuiTreeNodeFlags_DefaultOpen)) {
        bool tel_on = cfg.telemetry_enabled.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Activar Telemetria DXGI en tiempo real", &tel_on)) {
            cfg.telemetry_enabled.store(tel_on, std::memory_order_relaxed);
            config_dirty = true;
        }

        float warn_pct = cfg.spillover_warn_ratio.load(std::memory_order_relaxed) * 100.0f;
        if (ImGui::SliderFloat("Umbral Alerta Presion (%)", &warn_pct, 75.0f, 98.0f, "%.0f%%")) {
            cfg.spillover_warn_ratio.store(warn_pct / 100.0f, std::memory_order_relaxed);
            config_dirty = true;
        }

        const VramTelemetrySample s = ctx->telemetry.get_latest_sample();
        const ImVec4 state_col = color_for_pressure(s.state);
        ImGui::TextColored(state_col, "Estado: %s", label_for_pressure(s.state));

        const float local_frac = (s.local_budget_bytes > 0u)
            ? std::clamp(static_cast<float>(static_cast<double>(s.local_usage_bytes) / static_cast<double>(s.local_budget_bytes)), 0.0f, 1.0f)
            : 0.0f;

        char local_overlay[128]{};
        std::snprintf(local_overlay, sizeof(local_overlay), "GDDR6 Local: %.0f / %.0f MB (%.1f%%)",
            static_cast<double>(s.local_usage_bytes) * kBytesToMB,
            static_cast<double>(s.local_budget_bytes) * kBytesToMB,
            s.local_usage_pct);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, state_col);
        ImGui::ProgressBar(local_frac, ImVec2(-1.0f, 0.0f), local_overlay);
        ImGui::PopStyleColor();

        const double headroom_mb = (s.local_budget_bytes > s.local_usage_bytes)
            ? static_cast<double>(s.local_budget_bytes - s.local_usage_bytes) * kBytesToMB
            : -static_cast<double>(s.local_usage_bytes - s.local_budget_bytes) * kBytesToMB;
        ImGui::Text("Margen libre GDDR6 vs Budget: %+.0f MB", headroom_mb);

        // Non-Local PCIe breakdown: Staging vs Estimated Evicted Spillover
        const double non_local_mb = static_cast<double>(s.non_local_usage_bytes) * kBytesToMB;
        const double staging_mb = static_cast<double>(s.tracked_staging_bytes) * kBytesToMB;
        const double spillover_mb = static_cast<double>(s.estimated_spillover_bytes) * kBytesToMB;

        ImGui::Text("RAM Compartida (PCIe Non-Local): %.1f MB  |  Staging UPLOAD/READBACK: %.1f MB",
            non_local_mb, staging_mb);
        ImGui::TextColored(
            spillover_mb >= 64.0 ? ImVec4(0.95f, 0.28f, 0.25f, 1.0f) : ImVec4(0.75f, 0.85f, 0.95f, 1.0f),
            "Derrame Real Estimado (Evicted GDDR6 -> RAM): %.1f MB  |  Picos Derrame: %u",
            spillover_mb, s.spillover_spike_events);
        ImGui::Text("Frametime: %.2f ms  |  Media: %.2f ms  |  1%% Peor (p99): %.2f ms",
            s.frametime_ms, s.avg_frametime_ms, s.p99_frametime_ms);

        std::array<float, VramTelemetry::kHistorySize> local_hist{};
        std::array<float, VramTelemetry::kHistorySize> spill_hist{};
        std::array<float, VramTelemetry::kHistorySize> ft_hist{};
        size_t hist_n = 0;
        ctx->telemetry.copy_history(local_hist, spill_hist, ft_hist, hist_n);
        if (hist_n > 2u) {
            const float max_vram_scale = std::max(8192.0f, static_cast<float>(s.local_budget_bytes * kBytesToMB) * 1.1f);
            ImGui::PlotLines("GDDR6 (MB)", local_hist.data(), static_cast<int>(hist_n), 0, nullptr, 0.0f, max_vram_scale, ImVec2(0.0f, 52.0f));
            ImGui::PlotLines("Frametime (ms)", ft_hist.data(), static_cast<int>(hist_n), 0, nullptr, 0.0f, 40.0f, ImVec2(0.0f, 44.0f));
        }
    }

    ImGui::Separator();

    // =========================================================================
    // FASE 2: Gestor de ID3D12Device1::SetResidencyPriority
    // =========================================================================
    if (ImGui::CollapsingHeader("Fase 2: Blindaje de Residencia (SetResidencyPriority)", ImGuiTreeNodeFlags_DefaultOpen)) {
        bool res_on = cfg.residency_enabled.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Activar Gestor de Prioridades GDDR6", &res_on)) {
            cfg.residency_enabled.store(res_on, std::memory_order_relaxed);
            config_dirty = true;
            if (res_on) {
                ctx->residency.reapply_all_priorities();
            } else {
                ctx->residency.restore_all_to_normal();
            }
        }

        bool protect_fg = cfg.protect_dlss_fg_buffers.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Blindar buffers DLSS / Streamline / dlssg_for_sm86 Frame Gen", &protect_fg)) {
            cfg.protect_dlss_fg_buffers.store(protect_fg, std::memory_order_relaxed);
            config_dirty = true;
        }

        bool demote_sec = cfg.demote_secondary_textures.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Asignar prioridad LOW a recursos secundarios pesados", &demote_sec)) {
            cfg.demote_secondary_textures.store(demote_sec, std::memory_order_relaxed);
            config_dirty = true;
        }

        int low_mb = static_cast<int>(cfg.low_priority_threshold_mb.load(std::memory_order_relaxed));
        if (ImGui::SliderInt("Umbral recurso secundario LOW (MB)", &low_mb, 1, 32)) {
            cfg.low_priority_threshold_mb.store(static_cast<uint32_t>(low_mb), std::memory_order_relaxed);
            config_dirty = true;
        }

        bool placed_hooks = cfg.placed_heap_hooks_enabled.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Opcional: Hooks nativos Heaps Placed (UE5/REDengine/D3D12MA)", &placed_hooks)) {
            cfg.placed_heap_hooks_enabled.store(placed_hooks, std::memory_order_relaxed);
            config_dirty = true;
            if (placed_hooks) {
                ctx->ensure_native_device_hooks_installed();
            }
        }
        ImGui::SetItemTooltip(
            "Intercepta CreateHeap/1 y CreatePlacedResource/1/2 con promocion monotonica estricta por ID3D12Heap*:\n"
            "si un heap compartido aloja al menos un RTV/DSV/UAV critico o buffer FG, NUNCA se degrada a LOW.\n"
            "Desactivado por defecto. Para capturar todos los heaps desde el arranque, reinicia el juego tras activarlo.");

        if (ImGui::Button("Re-aplicar prioridades ahora")) {
            ctx->residency.reapply_all_priorities();
        }
        ImGui::SameLine();
        if (ImGui::Button("Restaurar todos a NORMAL")) {
            ctx->residency.restore_all_to_normal();
        }

        const ResidencyStats rs = ctx->residency.get_stats();
        ImGui::Text("Modo WDDM Critico: %s",
            rs.wddm_maximum_supported
                ? "MAXIMUM (0xC8000000) concedido"
                : "Fallback automatico a HIGH (0xA0010000, proceso sin privilegios elevados)");
        ImGui::Text("Committed -> MAX: %u | HIGH(fallback): %u | NORMAL: %u | LOW: %u",
            rs.committed_critical_max_granted,
            rs.committed_critical_high_fallback,
            rs.committed_normal,
            rs.committed_low);
        ImGui::Text("DLSS/FG blindados: %u | Promociones por vista RTV/DSV/UAV: %u | Placed sin hook: %u",
            rs.dlss_fg_protected_count,
            rs.dynamic_view_promotions,
            rs.placed_unmanaged_count);
        if (placed_hooks || rs.heaps_tracked > 0u) {
            ImGui::Text("Heaps Placed (%u) -> MAX: %u | HIGH: %u | NORMAL: %u | LOW: %u",
                rs.heaps_tracked,
                rs.heaps_critical_max_granted,
                rs.heaps_critical_high_fallback,
                rs.heaps_normal,
                rs.heaps_low);
        }
        ImGui::TextDisabled("Volumen gestionado -> Critico: %.1f MB | Secundario LOW: %.1f MB",
            static_cast<double>(rs.critical_bytes) * kBytesToMB,
            static_cast<double>(rs.low_bytes) * kBytesToMB);
    }

    ImGui::Separator();

    // =========================================================================
    // FASE 3: Interceptor PBR Selectivo (Recorte Mip 0 al vuelo)
    // =========================================================================
    if (ImGui::CollapsingHeader("Fase 3: Interceptor PBR Selectivo (Recorte Mip 0)", ImGuiTreeNodeFlags_DefaultOpen)) {
        bool pbr_on = cfg.pbr_trim_enabled.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Activar Recorte Selectivo PBR (Color sRGB e Interfaz 100%% intactos)", &pbr_on)) {
            if (!pbr_on) {
                ctx->pbr.trigger_disable_grace_window();
            }
            cfg.pbr_trim_enabled.store(pbr_on, std::memory_order_relaxed);
            config_dirty = true;
        }

        bool trim_bc5 = cfg.trim_bc5_normals.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Normal Maps (BC5_UNORM/SNORM/TYPELESS - ahorra 16 MB/4K)", &trim_bc5)) {
            cfg.trim_bc5_normals.store(trim_bc5, std::memory_order_relaxed);
            config_dirty = true;
        }

        bool trim_bc4 = cfg.trim_bc4_roughness.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Roughness / AO / Mascaras lineales (BC4 - ahorra 8 MB/4K)", &trim_bc4)) {
            cfg.trim_bc4_roughness.store(trim_bc4, std::memory_order_relaxed);
            config_dirty = true;
        }

        bool trim_orm = cfg.trim_linear_bc7_bc1_orm.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Opcional: ORM lineales explicitos (BC7_UNORM / BC1_UNORM, >= 10 mips)", &trim_orm)) {
            cfg.trim_linear_bc7_bc1_orm.store(trim_orm, std::memory_order_relaxed);
            config_dirty = true;
        }
        ImGui::SetItemTooltip("Nunca recorta formatos *_SRGB ni BC7/BC1_TYPELESS.");

        bool trim_bc3 = cfg.trim_linear_bc3_dxt5nm.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Opcional: Materiales / Normal DXT5nm (BC3_UNORM, >= 10 mips)", &trim_bc3)) {
            cfg.trim_linear_bc3_dxt5nm.store(trim_bc3, std::memory_order_relaxed);
            config_dirty = true;
        }
        ImGui::SetItemTooltip("Nunca recorta BC3_UNORM_SRGB ni BC3_TYPELESS (ahorra 16 MB/4K, 4 MB/2K).");

        bool trim_arrays = cfg.trim_arrays_and_cubemaps.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Experimental: Permitir Texture2DArray / Cubemaps (por defecto solo 2D simples)", &trim_arrays)) {
            cfg.trim_arrays_and_cubemaps.store(trim_arrays, std::memory_order_relaxed);
            config_dirty = true;
        }

        bool alloc_hook = cfg.pbr_alloc_info_hook_enabled.load(std::memory_order_relaxed);
        if (ImGui::Checkbox("Experimental (probar primero en OFF): Empaquetado Placed (GetResourceAllocationInfo 0/1/2/3)", &alloc_hook)) {
            if (!alloc_hook) {
                ctx->pbr.trigger_disable_grace_window();
            }
            cfg.pbr_alloc_info_hook_enabled.store(alloc_hook, std::memory_order_relaxed);
            config_dirty = true;
            if (alloc_hook) {
                ctx->ensure_native_device_hooks_installed();
            }
        }
        ImGui::SetItemTooltip(
            "Intercepta GetResourceAllocationInfo(1/2/3) con el mismo predicado determinista sin estado\n"
            "para que D3D12MA/UE5 empaqueten realmente a tamano 2K dentro de los ID3D12Heap.\n"
            "Incluye ventana de gracia de 2s al desactivar para evitar desbordes en hilos de streaming.");

        const uint32_t cur_dim = cfg.pbr_min_trim_dimension.load(std::memory_order_relaxed);
        int dim_idx = (cur_dim <= 2048u) ? 1 : 0;
        const char* dim_items[] = { ">= 4096 px (4K -> 2K, Recomendado 1440p)", ">= 2048 px (2K -> 1K, Agresivo)" };
        if (ImGui::Combo("Umbral de Recorte Mip 0", &dim_idx, dim_items, 2)) {
            cfg.pbr_min_trim_dimension.store(dim_idx == 1 ? 2048u : 4096u, std::memory_order_relaxed);
            config_dirty = true;
        }

        const PbrInterceptorStats ps = ctx->pbr.get_stats();
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(0.35f, 0.92f, 0.55f, 1.0f),
            "Ahorro Fisico Directo (Committed): %.1f MB (%u texturas)",
            static_cast<double>(ps.committed_physical_bytes_saved) * kBytesToMB,
            ps.committed_trimmed_active);
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 1.0f, 1.0f),
            "Ahorro Fisico Empaquetado (Placed + AllocInfo): %.1f MB (%u texturas)",
            static_cast<double>(ps.placed_packed_physical_bytes_saved) * kBytesToMB,
            ps.placed_packed_trimmed_active);
        ImGui::TextColored(ImVec4(0.88f, 0.82f, 0.45f, 1.0f),
            "Ahorro Ancho Banda / Cache L2 (Placed sin AllocInfo): %.1f MB (%u texturas)",
            static_cast<double>(ps.placed_unpacked_bandwidth_bytes_saved) * kBytesToMB,
            ps.placed_unpacked_trimmed_active);
        ImGui::SetItemTooltip("Sin el hook de GetResourceAllocationInfo, el hueco en el ID3D12Heap queda pre-dimensionado a 4K, pero se ahorra 75%% de subida PCIe y footprint en cache L2.");

        ImGui::Text("Recortadas activas -> BC5: %u | BC4: %u | BC3 DXT5nm: %u | ORM (BC7/BC1): %u",
            ps.bc5_normals_trimmed, ps.bc4_linear_trimmed, ps.bc3_linear_trimmed, ps.orm_linear_trimmed);
        ImGui::Text("Protegidas (Color sRGB / Typeless / UI intactas): %llu",
            static_cast<unsigned long long>(ps.protected_srgb_ui_count));
        ImGui::TextDisabled("Mip 0 descartados PCIe: %llu (%.1f MB) | SRV remapeados: %llu | CopyTex: %llu",
            static_cast<unsigned long long>(ps.mip0_uploads_dropped),
            static_cast<double>(ps.pcie_upload_bytes_saved) * kBytesToMB,
            static_cast<unsigned long long>(ps.srv_views_remapped),
            static_cast<unsigned long long>(ps.copy_tex_regions_remapped));
        ImGui::TextDisabled("Barreras Subresource -> Mip0 descartadas: %llu | Remapeadas: %llu | AllocInfo: %llu | OOB desc.: %llu",
            static_cast<unsigned long long>(ps.barriers_mip0_dropped),
            static_cast<unsigned long long>(ps.barriers_subresource_remapped),
            static_cast<unsigned long long>(ps.alloc_info_queries_trimmed),
            static_cast<unsigned long long>(ps.invalid_copies_dropped));

        if (ps.top_rejected_count > 0u) {
            ImGui::TextDisabled("Top %u texturas 2D >= 1024px (sin RTV/DSV/UAV, por MB totales):", ps.top_rejected_count);
            for (uint32_t i = 0; i < ps.top_rejected_count; ++i) {
                const auto& e = ps.top_rejected[i];
                const char* fmt_name = dxgi_format_short_name(e.format);
                char fmt_buf[32]{};
                if (fmt_name == nullptr) {
                    std::snprintf(fmt_buf, sizeof(fmt_buf), "DXGI(%u)", static_cast<unsigned int>(e.format));
                    fmt_name = fmt_buf;
                }
                const double total_mb = static_cast<double>(e.total_estimated_bytes) * kBytesToMB;
                ImGui::TextDisabled("  %ux  %s  %ux%u (m:%u arr:%u)  %.1f MB  [%s | %s]",
                    e.count, fmt_name, e.width, e.height, e.mips, e.layers,
                    total_mb,
                    pbr_diag_heap_label(e.heap_kind),
                    pbr_reject_reason_label(e.reason));
            }
        }
    }

    if (ImGui::CollapsingHeader("Fase 4: Tight Alignment (0%% perdida visual)")) {
        const TightAlignmentStats ta = ctx->get_tight_alignment_stats();
        const bool tier1 = (ta.supported_tier >= TightAlignmentTier::Tier1);

        ImGui::Text("Soporte GPU/Driver: %s",
            tier1 ? "Tier 1 (Soportado)" : "No soportado por driver/OS actual");

        bool ta_on = cfg.tight_alignment_enabled.load(std::memory_order_relaxed);
        ImGui::BeginDisabled(!tier1);
        if (ImGui::Checkbox("Activar Tight Alignment (Experimental: buffers <= 64 KB y texturas <= 256 px)", &ta_on)) {
            cfg.tight_alignment_enabled.store(ta_on, std::memory_order_relaxed);
            config_dirty = true;
        }
        ImGui::EndDisabled();
        if (!tier1) {
            ImGui::TextDisabled("Aviso: requiere Windows 11 24H2+ / Agility SDK y driver NVIDIA compatible con Tight Alignment Tier 1.");
        }
        ImGui::SetItemTooltip(
            "Inyecta D3D12_RESOURCE_FLAG_USE_TIGHT_ALIGNMENT en recursos Committed pequenos (sin RTV/DSV/UAV/RT).\n"
            "Reduce el padding de 64 KB a 4 KB con fallback automatico transparente si falla.");

        ImGui::Text("Compactados: %llu | Fallbacks: %llu | Ahorro padding est.: %.2f MB",
            static_cast<unsigned long long>(ta.tight_aligned_count),
            static_cast<unsigned long long>(ta.tight_aligned_fallbacks),
            static_cast<double>(ta.estimated_padding_bytes_saved) * kBytesToMB);
    }

    if (config_dirty) {
        save_config_to_reshade(cfg);
    }
}

void draw_floating_hud_overlay(reshade::api::effect_runtime* runtime, ModConfig& cfg) {
    if (!cfg.show_mini_hud.load(std::memory_order_relaxed)) {
        return;
    }

    DeviceContext* ctx = get_device_context(runtime);
    if (ctx == nullptr) {
        return;
    }

    const VramTelemetrySample s = ctx->telemetry.get_latest_sample();
    const PbrInterceptorStats ps = ctx->pbr.get_stats();
    const ResidencyStats rs = ctx->residency.get_stats();

    const ImVec4 col = color_for_pressure(s.state);
    ImGui::TextColored(col, "RTX 3070 GDDR6: %.0f / %.0f MB (%.1f%%)",
        static_cast<double>(s.local_usage_bytes) * kBytesToMB,
        static_cast<double>(s.local_budget_bytes) * kBytesToMB,
        s.local_usage_pct);
    ImGui::Text("Derrame PCIe est.: %.1f MB | FT: %.1f ms (p99 %.1f)",
        static_cast<double>(s.estimated_spillover_bytes) * kBytesToMB,
        s.frametime_ms, s.p99_frametime_ms);
    ImGui::Text("Residencia Crit: %u/%u | PBR Fisico: %.0f MB | Placed BW: %.0f MB",
        rs.committed_critical_max_granted + rs.heaps_critical_max_granted,
        rs.committed_critical_high_fallback + rs.heaps_critical_high_fallback,
        static_cast<double>(ps.committed_physical_bytes_saved + ps.placed_packed_physical_bytes_saved) * kBytesToMB,
        static_cast<double>(ps.placed_unpacked_bandwidth_bytes_saved) * kBytesToMB);
}

} // namespace vram_shield
