#pragma once

#include "core/config.hpp"

namespace reshade::api {
struct effect_runtime;
}

namespace vram_shield {

void draw_settings_overlay(reshade::api::effect_runtime* runtime, ModConfig& cfg);
void draw_floating_hud_overlay(reshade::api::effect_runtime* runtime, ModConfig& cfg);

} // namespace vram_shield
