#pragma once

#include "plugin_api.h"

#include <string>
#include <string_view>

namespace plainroot::plugins {

/* Resolve the selected generated theme bundle and copy its validated semantic
 * roles into the Canvas plugin ABI palette. Empty theme IDs use the built-in
 * UI palette for the selected color scheme. */
bool load_canvas_theme(std::string_view theme_id, std::string_view color_scheme,
                       plainroot_plugin_canvas_theme_v1* theme,
                       std::string* error);

}  // namespace plainroot::plugins
