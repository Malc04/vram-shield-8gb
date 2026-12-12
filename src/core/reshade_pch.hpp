#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

// ReShade v6.8.0 requires ImTextureID to be 64-bit (matches reshade::api::resource_view)
// and <imgui.h> MUST be included before <reshade.hpp> in every translation unit that
// registers the add-on or draws ImGui widgets so imgui_function_table_instance() is populated.
#ifndef ImTextureID
#define ImTextureID ImU64
#endif

#include <imgui.h>
#include <reshade.hpp>
