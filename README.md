# RTX 3070 VRAM Shield (8 GB DX12 ReShade Add-on)

Add-on nativo en **C++20 / CMake** para **DirectX 12 (Windows x64)** compilado como `.addon64` mediante el SDK header-only de **ReShade Add-on API (`v6.8.0`)**. Diseñado para **NVIDIA RTX 3070 (8 GB GDDR6, `sm_86`)** a 1440p en juegos single-player, conviviendo sin conflictos junto a `dlssg_for_sm86` (`version.dll`) y `dxr-booster-sm86`.

## Arquitectura Modular (4 Fases)

1. **Fase 1 — Telemetría VRAM en tiempo real (`IDXGIAdapter3::QueryVideoMemoryInfo`)**
   - Monitoriza `LocalUsage`, `LocalBudget`, `NonLocal` (RAM compartida) y estima el derrame por PCIe junto a `frametime` medio y `p99`.
2. **Fase 2 — Escudo de Residencia (`ID3D12Device1::SetResidencyPriority`)**
   - Protege Render Targets, Depth/Stencil, UAVs críticos y buffers de DLSS/Frame Generation con prioridad `MAXIMUM` (con fallback automático a `HIGH` según soporte WDDM) y degrada texturas secundarias a `LOW`.
   - Tracking pasivo `Committed` vs `Placed` y modo opcional con hooks nativos de `CreateHeap` / `CreatePlacedResource` con promoción monotónica estricta por `ID3D12Heap*`.
3. **Fase 3 — Recorte Selectivo PBR con Techo Global de Resolución**
   - Deja **100 % intactas** las texturas de color (`*_SRGB`, `*_TYPELESS`) y UI/HUD.
   - Recorta mips superiores según techo global (`target_max_dim = PbrMinTrimDimension >> 1`, `mip_shift` dinámico) en `BC5`, `BC4`, y opcionalmente `BC7_UNORM`/`BC1_UNORM` y `BC3_UNORM` (DXT5nm, `>= 10` mips).
   - Remapeo nativo de `CopyTextureRegion`, `DiscardResource`, `ResourceBarrier`, Enhanced Barriers (`ID3D12GraphicsCommandList7::Barrier`) y `SRV`, más diagnóstico **Top 8 >= 1024 px** ordenado por MB estimados y listener pasivo opcional de `ID3D12InfoQueue1`.
4. **Fase 4 — DX12 Tight Alignment (Experimental, OFF por defecto)**
   - Detecta automáticamente el soporte del driver/GPU mediante `CheckFeatureSupport(D3D12_FEATURE_D3D12_TIGHT_ALIGNMENT)` (`Tier 1`).
   - Inyecta `D3D12_RESOURCE_FLAG_USE_TIGHT_ALIGNMENT` de forma selectiva en recursos `Committed` pequeños sin RTV/DSV/UAV/RT (buffers `<= 64 KB` y texturas 2D no-MSAA `<= 256 px`), con fallback transparente automático si la llamada falla y contadores de ahorro en ImGui.

## Requisitos

- Windows 10/11 x64
- MSVC (Visual Studio 2022/2026 Build Tools, C++20) y Windows SDK
- CMake `>= 3.24` y Ninja

## Compilación y Tests (`CTest`)

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Config Release -Clean
```

El script configura, compila `rtx3070_vram_shield.addon64`, verifica las exportaciones (`DESCRIPTION`, `NAME`) y ejecuta los tests en la GPU (`test_classifiers_and_math` + `d3d12_headless_smoke`).

## Instalación en un juego DX12

Copia `build\x64-release\rtx3070_vram_shield.addon64` junto al ejecutable del juego (donde esté instalado ReShade DX12).
