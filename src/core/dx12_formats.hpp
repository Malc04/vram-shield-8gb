#pragma once

#include "core/config.hpp"

#include <d3d12.h>
#include <dxgiformat.h>
#include <reshade_api_format.hpp>

#include <algorithm>
#include <cstdint>

namespace vram_shield {

// Map ReShade API format to DXGI_FORMAT for unified stateless classification.
constexpr DXGI_FORMAT reshade_to_dxgi_format(reshade::api::format fmt) noexcept {
    switch (fmt) {
    case reshade::api::format::bc1_typeless:       return DXGI_FORMAT_BC1_TYPELESS;
    case reshade::api::format::bc1_unorm:          return DXGI_FORMAT_BC1_UNORM;
    case reshade::api::format::bc1_unorm_srgb:     return DXGI_FORMAT_BC1_UNORM_SRGB;
    case reshade::api::format::bc2_typeless:       return DXGI_FORMAT_BC2_TYPELESS;
    case reshade::api::format::bc2_unorm:          return DXGI_FORMAT_BC2_UNORM;
    case reshade::api::format::bc2_unorm_srgb:     return DXGI_FORMAT_BC2_UNORM_SRGB;
    case reshade::api::format::bc3_typeless:       return DXGI_FORMAT_BC3_TYPELESS;
    case reshade::api::format::bc3_unorm:          return DXGI_FORMAT_BC3_UNORM;
    case reshade::api::format::bc3_unorm_srgb:     return DXGI_FORMAT_BC3_UNORM_SRGB;
    case reshade::api::format::bc4_typeless:       return DXGI_FORMAT_BC4_TYPELESS;
    case reshade::api::format::bc4_unorm:          return DXGI_FORMAT_BC4_UNORM;
    case reshade::api::format::bc4_snorm:          return DXGI_FORMAT_BC4_SNORM;
    case reshade::api::format::bc5_typeless:       return DXGI_FORMAT_BC5_TYPELESS;
    case reshade::api::format::bc5_unorm:          return DXGI_FORMAT_BC5_UNORM;
    case reshade::api::format::bc5_snorm:          return DXGI_FORMAT_BC5_SNORM;
    case reshade::api::format::bc6h_typeless:      return DXGI_FORMAT_BC6H_TYPELESS;
    case reshade::api::format::bc6h_ufloat:        return DXGI_FORMAT_BC6H_UF16;
    case reshade::api::format::bc6h_sfloat:        return DXGI_FORMAT_BC6H_SF16;
    case reshade::api::format::bc7_typeless:       return DXGI_FORMAT_BC7_TYPELESS;
    case reshade::api::format::bc7_unorm:          return DXGI_FORMAT_BC7_UNORM;
    case reshade::api::format::bc7_unorm_srgb:     return DXGI_FORMAT_BC7_UNORM_SRGB;
    case reshade::api::format::r8g8b8a8_typeless:  return DXGI_FORMAT_R8G8B8A8_TYPELESS;
    case reshade::api::format::r8g8b8a8_unorm:     return DXGI_FORMAT_R8G8B8A8_UNORM;
    case reshade::api::format::r8g8b8a8_unorm_srgb:return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case reshade::api::format::b8g8r8a8_typeless:  return DXGI_FORMAT_B8G8R8A8_TYPELESS;
    case reshade::api::format::b8g8r8a8_unorm:     return DXGI_FORMAT_B8G8R8A8_UNORM;
    case reshade::api::format::b8g8r8a8_unorm_srgb:return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    case reshade::api::format::b8g8r8x8_typeless:  return DXGI_FORMAT_B8G8R8X8_TYPELESS;
    case reshade::api::format::b8g8r8x8_unorm:     return DXGI_FORMAT_B8G8R8X8_UNORM;
    case reshade::api::format::b8g8r8x8_unorm_srgb:return DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    case reshade::api::format::r10g10b10a2_unorm:  return DXGI_FORMAT_R10G10B10A2_UNORM;
    case reshade::api::format::r11g11b10_float:    return DXGI_FORMAT_R11G11B10_FLOAT;
    case reshade::api::format::r16g16b16a16_float: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case reshade::api::format::r16g16b16a16_unorm: return DXGI_FORMAT_R16G16B16A16_UNORM;
    case reshade::api::format::r32g32b32a32_float: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case reshade::api::format::r16g16_float:       return DXGI_FORMAT_R16G16_FLOAT;
    case reshade::api::format::r32g32_float:       return DXGI_FORMAT_R32G32_FLOAT;
    case reshade::api::format::r32_float:          return DXGI_FORMAT_R32_FLOAT;
    case reshade::api::format::r16_float:          return DXGI_FORMAT_R16_FLOAT;
    case reshade::api::format::r16_unorm:          return DXGI_FORMAT_R16_UNORM;
    case reshade::api::format::r16_uint:           return DXGI_FORMAT_R16_UINT;
    case reshade::api::format::r8_unorm:           return DXGI_FORMAT_R8_UNORM;
    case reshade::api::format::r8_uint:            return DXGI_FORMAT_R8_UINT;
    case reshade::api::format::r8g8_unorm:         return DXGI_FORMAT_R8G8_UNORM;
    case reshade::api::format::d32_float:          return DXGI_FORMAT_D32_FLOAT;
    case reshade::api::format::d32_float_s8_uint:  return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
    case reshade::api::format::d24_unorm_s8_uint:  return DXGI_FORMAT_D24_UNORM_S8_UINT;
    default:                                       return DXGI_FORMAT_UNKNOWN;
    }
}

constexpr bool is_srgb_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return true;
    default:
        return false;
    }
}

// Typeless color formats that engines commonly bind with *_SRGB SRVs later:
// NEVER trim these at creation time, guaranteeing 100% albedo/color protection.
constexpr bool is_ambiguous_typeless_color_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
    case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        return true;
    default:
        return false;
    }
}

// BC5 has NO sRGB variant in DXGI -> always linear 2-channel Normal Maps.
constexpr bool is_bc5_normal_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC5_TYPELESS:
        return true;
    default:
        return false;
    }
}

// BC4 has NO sRGB variant in DXGI -> always linear single-channel Roughness/AO/Mask.
constexpr bool is_bc4_linear_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
    case DXGI_FORMAT_BC4_TYPELESS:
        return true;
    default:
        return false;
    }
}

// Optional non-typeless, non-sRGB ORM formats (opt-in toggle, OFF by default).
constexpr bool is_optional_linear_orm_dxgi_format(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_BC7_UNORM || fmt == DXGI_FORMAT_BC1_UNORM;
}

// Optional non-typeless, non-sRGB BC3_UNORM (DXT5nm Normal Maps / linear materials, opt-in, OFF by default).
constexpr bool is_optional_bc3_linear_dxgi_format(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_BC3_UNORM;
}

constexpr bool is_uncompressed_ui_or_hdr_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8X8_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC6H_TYPELESS:
        return true;
    default:
        return false;
    }
}

constexpr bool is_dlss_fg_candidate_dxgi_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_R16G16_FLOAT:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R11G11B10_FLOAT:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R16_UINT:
        return true;
    default:
        return false;
    }
}

struct FormatBlockInfo {
    uint32_t block_dim = 1;       // 4 for BCn, 1 for uncompressed
    uint32_t bytes_per_unit = 4;  // bytes per 4x4 block (BCn) or per texel
};

constexpr FormatBlockInfo get_dxgi_format_block_info(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS:
    case DXGI_FORMAT_BC1_UNORM:
    case DXGI_FORMAT_BC1_UNORM_SRGB:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        return {4u, 8u};
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC5_TYPELESS:
    case DXGI_FORMAT_BC5_UNORM:
    case DXGI_FORMAT_BC5_SNORM:
    case DXGI_FORMAT_BC6H_TYPELESS:
    case DXGI_FORMAT_BC6H_UF16:
    case DXGI_FORMAT_BC6H_SF16:
    case DXGI_FORMAT_BC7_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
        return {4u, 16u};
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_R8_TYPELESS:
        return {1u, 1u};
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_D16_UNORM:
        return {1u, 2u};
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R32G32_FLOAT:
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        return {1u, 8u};
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        return {1u, 16u};
    default:
        return {1u, 4u};
    }
}

constexpr uint64_t compute_texture2d_mip_bytes(DXGI_FORMAT fmt, uint32_t width, uint32_t height, uint32_t mip_index) noexcept {
    const uint32_t mw = (width >> mip_index) > 0u ? (width >> mip_index) : 1u;
    const uint32_t mh = (height >> mip_index) > 0u ? (height >> mip_index) : 1u;
    const FormatBlockInfo bi = get_dxgi_format_block_info(fmt);
    const uint64_t units_x = (static_cast<uint64_t>(mw) + bi.block_dim - 1u) / bi.block_dim;
    const uint64_t units_y = (static_cast<uint64_t>(mh) + bi.block_dim - 1u) / bi.block_dim;
    return units_x * units_y * bi.bytes_per_unit;
}

constexpr uint64_t compute_texture2d_mip_chain_bytes(
    DXGI_FORMAT fmt,
    uint32_t width,
    uint32_t height,
    uint16_t levels,
    uint16_t array_layers) noexcept
{
    const uint16_t safe_levels = levels > 0u ? levels : 1u;
    const uint16_t safe_layers = array_layers > 0u ? array_layers : 1u;
    uint64_t single_slice = 0;
    for (uint16_t m = 0; m < safe_levels; ++m) {
        single_slice += compute_texture2d_mip_bytes(fmt, width, height, m);
    }
    return single_slice * safe_layers;
}

enum class PbrFormatBucket : uint8_t {
    None = 0,
    Bc5Normal = 1,
    Bc4Linear = 2,
    OptionalLinearOrm = 3,
    OptionalBc3Linear = 4,
};

enum class PbrCandidateResult : uint8_t {
    SkippedOther = 0,
    ProtectedSrgbOrUi = 1,
    TrimEligible = 2,
};

struct TextureCandidateDesc {
    bool is_texture_2d = false;
    bool is_gpu_only_standard_layout = false; // GPU DEFAULT heap & standard layout (not Reserved/Tiled)
    uint32_t width = 0;
    uint32_t height = 0;
    uint16_t depth_or_layers = 1;
    uint16_t mip_levels = 1;
    uint16_t sample_count = 1;
    bool has_rt_ds_uav_flags = false;
    bool is_cube_compatible = false;
    DXGI_FORMAT dxgi_format = DXGI_FORMAT_UNKNOWN;
};

enum class PbrRejectReason : uint8_t {
    None = 0,
    NotTexture2DOrHeap = 1,
    RtDsUavOrMsaa = 2,
    SrgbFormat = 3,
    TypelessFormat = 4,
    UncompressedOrHdr = 5,
    TooFewMips = 6,
    ArrayOrCube = 7,
    TooSmallOrUnaligned = 8,
    FormatDisabledOrOther = 9,
};

constexpr const char* pbr_reject_reason_label(PbrRejectReason r) noexcept {
    switch (r) {
    case PbrRejectReason::None:                 return "ok";
    case PbrRejectReason::NotTexture2DOrHeap:   return "no 2D/heap";
    case PbrRejectReason::RtDsUavOrMsaa:        return "flags (RTV/DSV/UAV/MSAA)";
    case PbrRejectReason::SrgbFormat:           return "formato (sRGB)";
    case PbrRejectReason::TypelessFormat:       return "typeless";
    case PbrRejectReason::UncompressedOrHdr:    return "formato (UI/HDR)";
    case PbrRejectReason::TooFewMips:           return "pocos mips";
    case PbrRejectReason::ArrayOrCube:          return "flags (Array/Cube)";
    case PbrRejectReason::TooSmallOrUnaligned:  return "dim < umbral";
    case PbrRejectReason::FormatDisabledOrOther:return "formato (otro/desact.)";
    default:                                    return "otro";
    }
}

constexpr const char* dxgi_format_short_name(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
    case DXGI_FORMAT_BC1_TYPELESS:      return "BC1_TYPELESS";
    case DXGI_FORMAT_BC1_UNORM:         return "BC1_UNORM";
    case DXGI_FORMAT_BC1_UNORM_SRGB:    return "BC1_UNORM_SRGB";
    case DXGI_FORMAT_BC2_TYPELESS:      return "BC2_TYPELESS";
    case DXGI_FORMAT_BC2_UNORM:         return "BC2_UNORM";
    case DXGI_FORMAT_BC2_UNORM_SRGB:    return "BC2_UNORM_SRGB";
    case DXGI_FORMAT_BC3_TYPELESS:      return "BC3_TYPELESS";
    case DXGI_FORMAT_BC3_UNORM:         return "BC3_UNORM";
    case DXGI_FORMAT_BC3_UNORM_SRGB:    return "BC3_UNORM_SRGB";
    case DXGI_FORMAT_BC4_TYPELESS:      return "BC4_TYPELESS";
    case DXGI_FORMAT_BC4_UNORM:         return "BC4_UNORM";
    case DXGI_FORMAT_BC4_SNORM:         return "BC4_SNORM";
    case DXGI_FORMAT_BC5_TYPELESS:      return "BC5_TYPELESS";
    case DXGI_FORMAT_BC5_UNORM:         return "BC5_UNORM";
    case DXGI_FORMAT_BC5_SNORM:         return "BC5_SNORM";
    case DXGI_FORMAT_BC6H_TYPELESS:     return "BC6H_TYPELESS";
    case DXGI_FORMAT_BC6H_UF16:         return "BC6H_UF16";
    case DXGI_FORMAT_BC6H_SF16:         return "BC6H_SF16";
    case DXGI_FORMAT_BC7_TYPELESS:      return "BC7_TYPELESS";
    case DXGI_FORMAT_BC7_UNORM:         return "BC7_UNORM";
    case DXGI_FORMAT_BC7_UNORM_SRGB:    return "BC7_UNORM_SRGB";
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: return "RGBA8_TYPELESS";
    case DXGI_FORMAT_R8G8B8A8_UNORM:    return "RGBA8_UNORM";
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:return "RGBA8_SRGB";
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: return "BGRA8_TYPELESS";
    case DXGI_FORMAT_B8G8R8A8_UNORM:    return "BGRA8_UNORM";
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:return "BGRA8_SRGB";
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: return "BGRX8_TYPELESS";
    case DXGI_FORMAT_B8G8R8X8_UNORM:    return "BGRX8_UNORM";
    case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:return "BGRX8_SRGB";
    case DXGI_FORMAT_R10G10B10A2_UNORM: return "RGB10A2_UNORM";
    case DXGI_FORMAT_R11G11B10_FLOAT:   return "R11G11B10_F";
    case DXGI_FORMAT_R16G16B16A16_FLOAT:return "RGBA16_FLOAT";
    case DXGI_FORMAT_R16G16B16A16_UNORM:return "RGBA16_UNORM";
    case DXGI_FORMAT_R32G32B32A32_FLOAT:return "RGBA32_FLOAT";
    case DXGI_FORMAT_R16G16_FLOAT:      return "RG16_FLOAT";
    case DXGI_FORMAT_R32G32_FLOAT:      return "RG32_FLOAT";
    case DXGI_FORMAT_R32_FLOAT:         return "R32_FLOAT";
    case DXGI_FORMAT_R16_FLOAT:         return "R16_FLOAT";
    case DXGI_FORMAT_R16_UNORM:         return "R16_UNORM";
    case DXGI_FORMAT_R16_UINT:          return "R16_UINT";
    case DXGI_FORMAT_R8_UNORM:          return "R8_UNORM";
    case DXGI_FORMAT_R8_UINT:           return "R8_UINT";
    case DXGI_FORMAT_R8G8_UNORM:        return "RG8_UNORM";
    case DXGI_FORMAT_D32_FLOAT:         return "D32_FLOAT";
    case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:return "D32_S8";
    case DXGI_FORMAT_D24_UNORM_S8_UINT: return "D24_S8";
    default:                            return nullptr;
    }
}

struct PbrEvaluation {
    PbrCandidateResult result = PbrCandidateResult::SkippedOther;
    PbrFormatBucket bucket = PbrFormatBucket::None;
    uint64_t mip0_bytes_saved = 0;
    PbrRejectReason reason = PbrRejectReason::None;
    uint8_t mip_shift = 0;
};

// Unified stateless predicate shared identically between on_create_resource and
// experimental GetResourceAllocationInfo (0/1/2/3) hooks.
constexpr PbrEvaluation evaluate_pbr_trim_candidate(
    const TextureCandidateDesc& desc,
    const PbrConfigSnapshot& cfg) noexcept
{
    if (!desc.is_texture_2d || !desc.is_gpu_only_standard_layout) {
        return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::NotTexture2DOrHeap};
    }
    if (desc.sample_count != 1u || desc.has_rt_ds_uav_flags) {
        return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::RtDsUavOrMsaa};
    }

    // Strict protection for sRGB color textures, ambiguous typeless color, and UI/HUD textures
    if (is_srgb_dxgi_format(desc.dxgi_format)) {
        return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::SrgbFormat};
    }
    if (is_ambiguous_typeless_color_dxgi_format(desc.dxgi_format)) {
        return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::TypelessFormat};
    }
    if (is_uncompressed_ui_or_hdr_dxgi_format(desc.dxgi_format)) {
        return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::UncompressedOrHdr};
    }

    // Textures without a mipmap chain (< 4 mips) are typically UI/HUD/fonts/splash screens
    if (desc.mip_levels < 4u) {
        return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::TooFewMips};
    }

    // By default restrict to simple 2D textures (depth_or_layers == 1 and non-cubemap)
    if (!cfg.trim_arrays_and_cubemaps) {
        if (desc.depth_or_layers != 1u || desc.is_cube_compatible) {
            return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::ArrayOrCube};
        }
    } else if (desc.depth_or_layers == 0u) {
        return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::ArrayOrCube};
    }

    // Global resolution ceiling: target_max_dim = min_trim_dimension >> 1 (e.g. 4096->2048, 2048->1024)
    const uint32_t target_max_dim = (cfg.min_trim_dimension >> 1u) > 0u ? (cfg.min_trim_dimension >> 1u) : 1024u;
    uint8_t shift = 0u;
    while (shift < 3u &&
           ((desc.width >> shift) > target_max_dim || (desc.height >> shift) > target_max_dim))
    {
        const uint8_t next_shift = static_cast<uint8_t>(shift + 1u);
        if (desc.mip_levels < static_cast<uint16_t>(next_shift + 4u)) {
            break;
        }
        const uint32_t next_w = desc.width >> next_shift;
        const uint32_t next_h = desc.height >> next_shift;
        if (next_w < 4u || next_h < 4u || (next_w % 4u) != 0u || (next_h % 4u) != 0u) {
            break;
        }
        shift = next_shift;
    }
    if (shift == 0u) {
        return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::TooSmallOrUnaligned, 0};
    }

    PbrFormatBucket bucket = PbrFormatBucket::None;
    if (is_bc5_normal_dxgi_format(desc.dxgi_format)) {
        if (!cfg.trim_bc5_normals) {
            return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::FormatDisabledOrOther};
        }
        bucket = PbrFormatBucket::Bc5Normal;
    } else if (is_bc4_linear_dxgi_format(desc.dxgi_format)) {
        if (!cfg.trim_bc4_roughness) {
            return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::FormatDisabledOrOther};
        }
        bucket = PbrFormatBucket::Bc4Linear;
    } else if (is_optional_linear_orm_dxgi_format(desc.dxgi_format)) {
        // Only allow non-typeless BC7_UNORM / BC1_UNORM when explicitly enabled AND full mip chain (>= 10 mips)
        if (!cfg.trim_linear_bc7_bc1_orm) {
            return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::FormatDisabledOrOther};
        }
        if (desc.mip_levels < 10u) {
            return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::TooFewMips};
        }
        bucket = PbrFormatBucket::OptionalLinearOrm;
    } else if (is_optional_bc3_linear_dxgi_format(desc.dxgi_format)) {
        // Only allow non-typeless BC3_UNORM (DXT5nm / linear materials) when explicitly enabled AND >= 10 mips
        if (!cfg.trim_linear_bc3_dxt5nm) {
            return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::FormatDisabledOrOther};
        }
        if (desc.mip_levels < 10u) {
            return {PbrCandidateResult::ProtectedSrgbOrUi, PbrFormatBucket::None, 0, PbrRejectReason::TooFewMips};
        }
        bucket = PbrFormatBucket::OptionalBc3Linear;
    } else {
        return {PbrCandidateResult::SkippedOther, PbrFormatBucket::None, 0, PbrRejectReason::FormatDisabledOrOther};
    }

    uint64_t per_slice_saved = 0u;
    for (uint8_t m = 0u; m < shift; ++m) {
        per_slice_saved += compute_texture2d_mip_bytes(desc.dxgi_format, desc.width, desc.height, m);
    }
    const uint64_t saved = per_slice_saved * desc.depth_or_layers;
    return {PbrCandidateResult::TrimEligible, bucket, saved, PbrRejectReason::None, shift};
}

// Pure SRV mip range remapping helper (correctly preserves UINT32_MAX "all remaining mips").
// Returns true if either first_level or levels was modified.
constexpr bool remap_trimmed_srv_mip_range(
    uint32_t& first_level,
    uint32_t& levels,
    uint16_t orig_levels,
    uint16_t new_levels,
    uint8_t mip_shift) noexcept
{
    if (new_levels == 0u || mip_shift == 0u) {
        return false;
    }

    const uint32_t in_first = first_level;
    const uint32_t in_levels = levels;

    if (in_levels == UINT32_MAX) {
        if (in_first == 0u) {
            // Bound from top mip to end: D3D12 resolves UINT32_MAX to new_levels natively
            return false;
        }
        const uint32_t shifted = (in_first > mip_shift) ? (in_first - mip_shift) : 0u;
        const uint32_t clamped_first = std::min<uint32_t>(shifted, static_cast<uint32_t>(new_levels - 1u));
        first_level = clamped_first;
        // Keep levels == UINT32_MAX
        return (first_level != in_first);
    }

    if (in_levels == 0u) {
        return false;
    }

    const uint64_t raw_end = static_cast<uint64_t>(in_first) + static_cast<uint64_t>(in_levels);
    const uint32_t orig_end = static_cast<uint32_t>(std::min<uint64_t>(raw_end, static_cast<uint64_t>(orig_levels)));

    uint32_t out_first = 0u;
    uint32_t out_levels = 1u;

    if (orig_end <= mip_shift) {
        // Engine requested a view strictly covering the trimmed Mip 0 -> bind new top mip (2K)
        out_first = 0u;
        out_levels = 1u;
    } else {
        const uint32_t shifted_first = (in_first > mip_shift) ? (in_first - mip_shift) : 0u;
        out_first = std::min<uint32_t>(shifted_first, static_cast<uint32_t>(new_levels - 1u));
        const uint32_t shifted_end = std::min<uint32_t>(orig_end - mip_shift, static_cast<uint32_t>(new_levels));
        out_levels = (shifted_end > out_first) ? (shifted_end - out_first) : 1u;
    }

    first_level = out_first;
    levels = out_levels;
    return (first_level != in_first) || (levels != in_levels);
}

enum class SubresourceRemapAction : uint8_t {
    KeepUnchanged = 0,
    DropMip0 = 1,
    Remap = 2,
};

struct LegacySubresourceRemapResult {
    SubresourceRemapAction action = SubresourceRemapAction::KeepUnchanged;
    uint32_t new_subresource = 0;
};

// Pure helper for per-subresource ResourceBarrier & CopyTextureRegion subresource remapping.
constexpr LegacySubresourceRemapResult remap_legacy_subresource(
    uint32_t orig_subresource,
    uint16_t orig_levels,
    uint16_t new_levels,
    uint16_t array_layers,
    uint8_t mip_shift) noexcept
{
    if (orig_subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES || orig_levels == 0u || new_levels == 0u) {
        return {SubresourceRemapAction::KeepUnchanged, orig_subresource};
    }

    const uint32_t orig_mip = orig_subresource % orig_levels;
    const uint32_t slice = orig_subresource / orig_levels;
    if (slice >= array_layers) {
        return {SubresourceRemapAction::KeepUnchanged, orig_subresource};
    }

    if (orig_mip < mip_shift) {
        return {SubresourceRemapAction::DropMip0, 0u};
    }

    const uint32_t new_mip = std::min<uint32_t>(orig_mip - mip_shift, static_cast<uint32_t>(new_levels - 1u));
    const uint32_t new_sub = new_mip + slice * new_levels;
    return {SubresourceRemapAction::Remap, new_sub};
}

// Pure helper for ID3D12GraphicsCommandList7::Barrier D3D12_TEXTURE_BARRIER subresource range remapping.
constexpr SubresourceRemapAction remap_enhanced_subresource_range(
    D3D12_BARRIER_SUBRESOURCE_RANGE& range,
    uint16_t orig_levels,
    uint16_t new_levels,
    uint16_t array_layers,
    uint8_t mip_shift) noexcept
{
    if (orig_levels == 0u || new_levels == 0u || mip_shift == 0u) {
        return SubresourceRemapAction::KeepUnchanged;
    }

    if (range.NumMipLevels == 0u) {
        // Legacy subresource index encoding in Enhanced Barriers
        if (range.IndexOrFirstMipLevel == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
            return SubresourceRemapAction::KeepUnchanged;
        }
        const auto res = remap_legacy_subresource(
            range.IndexOrFirstMipLevel, orig_levels, new_levels, array_layers, mip_shift);
        if (res.action == SubresourceRemapAction::Remap) {
            range.IndexOrFirstMipLevel = res.new_subresource;
        }
        return res.action;
    }

    // Explicit mip range [IndexOrFirstMipLevel, IndexOrFirstMipLevel + NumMipLevels)
    const uint32_t first = range.IndexOrFirstMipLevel;
    const uint64_t raw_end = static_cast<uint64_t>(first) + static_cast<uint64_t>(range.NumMipLevels);
    const uint32_t orig_end = static_cast<uint32_t>(std::min<uint64_t>(raw_end, static_cast<uint64_t>(orig_levels)));

    if (orig_end <= mip_shift) {
        return SubresourceRemapAction::DropMip0;
    }

    const uint32_t new_first = (first > mip_shift) ? (first - mip_shift) : 0u;
    const uint32_t new_end = std::min<uint32_t>(orig_end - mip_shift, static_cast<uint32_t>(new_levels));
    if (new_end <= new_first) {
        return SubresourceRemapAction::DropMip0;
    }

    range.IndexOrFirstMipLevel = new_first;
    range.NumMipLevels = new_end - new_first;
    return SubresourceRemapAction::Remap;
}

// Pure helper for ID3D12GraphicsCommandList::DiscardResource D3D12_DISCARD_REGION subresource range remapping.
constexpr SubresourceRemapAction remap_discard_subresource_range(
    uint32_t& first_sub,
    uint32_t& num_subs,
    uint16_t orig_levels,
    uint16_t new_levels,
    uint16_t array_layers,
    uint8_t mip_shift) noexcept
{
    if (num_subs == 0u || orig_levels == 0u || new_levels == 0u || array_layers == 0u || mip_shift == 0u) {
        return SubresourceRemapAction::KeepUnchanged;
    }

    if (array_layers == 1u) {
        const uint64_t raw_end = static_cast<uint64_t>(first_sub) + static_cast<uint64_t>(num_subs);
        const uint32_t orig_end = static_cast<uint32_t>(std::min<uint64_t>(raw_end, static_cast<uint64_t>(orig_levels)));
        if (orig_end <= mip_shift) {
            return SubresourceRemapAction::DropMip0;
        }
        const uint32_t out_first = (first_sub > mip_shift) ? (first_sub - mip_shift) : 0u;
        if (out_first >= new_levels) {
            return SubresourceRemapAction::DropMip0;
        }
        const uint32_t out_end = std::min<uint32_t>(orig_end - mip_shift, static_cast<uint32_t>(new_levels));
        if (out_end <= out_first) {
            return SubresourceRemapAction::DropMip0;
        }
        const uint32_t out_num = out_end - out_first;
        if (out_first == first_sub && out_num == num_subs) {
            return SubresourceRemapAction::KeepUnchanged;
        }
        first_sub = out_first;
        num_subs = out_num;
        return SubresourceRemapAction::Remap;
    }

    const uint32_t total_new = static_cast<uint32_t>(new_levels) * array_layers;
    if (first_sub == 0u && num_subs >= total_new) {
        if (num_subs == total_new) {
            return SubresourceRemapAction::KeepUnchanged;
        }
        num_subs = total_new;
        return SubresourceRemapAction::Remap;
    }

    const uint32_t out_first = std::min<uint32_t>(first_sub, total_new - 1u);
    const uint32_t out_num = std::min<uint32_t>(num_subs, total_new - out_first);
    if (out_num == 0u) {
        return SubresourceRemapAction::DropMip0;
    }
    if (out_first == first_sub && out_num == num_subs) {
        return SubresourceRemapAction::KeepUnchanged;
    }
    first_sub = out_first;
    num_subs = out_num;
    return SubresourceRemapAction::Remap;
}

} // namespace vram_shield
