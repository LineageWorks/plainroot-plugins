#include "canvas_theme.hpp"

#include <plainroot/core/filesystem.hpp>
#include <plainroot/ui/theme.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace plainroot::plugins {
namespace {

bool valid_theme_id(std::string_view id) {
  return !id.empty() && std::all_of(id.begin(), id.end(), [](char character) {
    const auto byte = static_cast<unsigned char>(character);
    return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
           (byte >= '0' && byte <= '9') || character == '-' ||
           character == '_' || character == '.' || character == ':';
  });
}

std::filesystem::path theme_path(std::string_view id) {
  if (!valid_theme_id(id)) return {};
  const char* xdg_data = std::getenv("XDG_DATA_HOME");
  std::filesystem::path data_home;
  if (xdg_data != nullptr && xdg_data[0] == '/') {
    data_home = xdg_data;
  } else {
    const char* home = std::getenv("HOME");
    if (home == nullptr || home[0] != '/') return {};
    data_home = std::filesystem::path(home) / ".local" / "share";
  }
  return data_home / "plainroot" / "appearance" / "themes" /
         (std::string(id) + ".json");
}

uint32_t selected_variant(std::string_view color_scheme) {
  if (color_scheme == "prefer-light")
    return PLAINROOT_UI_THEME_VARIANT_LIGHT;
  if (color_scheme == "prefer-dark")
    return PLAINROOT_UI_THEME_VARIANT_DARK;
  return PLAINROOT_UI_THEME_VARIANT_FOLLOW_ACTIVE;
}

bool parse_selected_theme(std::string_view id, std::string_view color_scheme,
                          plainroot_ui_theme_v5* parsed,
                          std::string* error) {
  parsed->struct_size = sizeof(*parsed);
  if (id.empty()) {
    const auto preset = color_scheme == "prefer-light"
                            ? PLAINROOT_UI_THEME_LIGHT
                            : PLAINROOT_UI_THEME_DARK;
    if (plainroot_ui_theme_default_v5(preset, parsed) ==
        PLAINROOT_UI_RESULT_OK)
      return true;
    if (error != nullptr) *error = "unable to create the built-in theme";
    return false;
  }

  const auto path = theme_path(id);
  if (path.empty()) {
    if (error != nullptr) *error = "selected theme ID is invalid";
    return false;
  }
  plainroot::core::filesystem::Buffer buffer;
  if (plainroot::core::filesystem::read_utf8(
          path.native(), buffer,
          plainroot::core::filesystem::ReadOptions{1024U * 1024U}) !=
          PLAINROOT_CORE_FS_OK ||
      buffer.bytes().empty()) {
    if (error != nullptr) *error = "unable to read the selected theme bundle";
    return false;
  }
  const auto bundle = buffer.text();
  const auto variant = selected_variant(color_scheme);
  auto result = plainroot_ui_theme_parse_bundle_json_v1(
      bundle.data(), bundle.size(), variant, parsed);
  if (result != PLAINROOT_UI_RESULT_OK &&
      variant != PLAINROOT_UI_THEME_VARIANT_FOLLOW_ACTIVE) {
    // Older or partial bundles may omit the requested scheme snapshot. Use
    // the bundle's active theme before giving up to the plugin fallback.
    parsed->struct_size = sizeof(*parsed);
    result = plainroot_ui_theme_parse_bundle_json_v1(
        bundle.data(), bundle.size(),
        PLAINROOT_UI_THEME_VARIANT_FOLLOW_ACTIVE, parsed);
  }
  if (result == PLAINROOT_UI_RESULT_OK) return true;
  if (error != nullptr)
    *error = "selected theme bundle failed semantic validation";
  return false;
}

double linear_srgb_component(float component) {
  const double bounded = std::clamp(static_cast<double>(component), 0.0, 1.0);
  return bounded <= 0.04045
             ? bounded / 12.92
             : std::pow((bounded + 0.055) / 1.055, 2.4);
}

double luminance(const float rgba[4]) {
  return 0.2126 * linear_srgb_component(rgba[0]) +
         0.7152 * linear_srgb_component(rgba[1]) +
         0.0722 * linear_srgb_component(rgba[2]);
}

bool copy_color(const plainroot_ui_theme_v5& source, uint32_t source_role,
                float output[4]) {
  return plainroot_ui_theme_color_v5(&source, source_role, output) ==
         PLAINROOT_UI_RESULT_OK;
}

bool make_canvas_theme(const plainroot_ui_theme_v5& source,
                       plainroot_plugin_canvas_theme_v1* output) {
  plainroot_plugin_canvas_theme_v1 theme{};
  theme.struct_size = sizeof(theme);
  if (!copy_color(source, PLAINROOT_UI_COLOR_SURFACE_V3,
                  theme.colors[0]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_SURFACE_CONTAINER_LOW_V3,
                  theme.colors[1]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_SURFACE_VARIANT_V3,
                  theme.colors[2]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_ON_SURFACE_V3,
                  theme.colors[3]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3,
                  theme.colors[4]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_PRIMARY_V3,
                  theme.colors[5]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_ON_PRIMARY_V3,
                  theme.colors[6]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_FOCUS,
                  theme.colors[7]) ||
      !copy_color(source, PLAINROOT_UI_COLOR_ERROR_V3,
                  theme.colors[8]))
    return false;
  if (luminance(theme.colors[0]) < 0.5)
    theme.flags |= PLAINROOT_PLUGIN_CANVAS_THEME_DARK;
  *output = theme;
  return true;
}

}  // namespace

bool load_canvas_theme(std::string_view theme_id, std::string_view color_scheme,
                       plainroot_plugin_canvas_theme_v1* theme,
                       std::string* error) {
  if (theme == nullptr) {
    if (error != nullptr) *error = "theme output is null";
    return false;
  }
  plainroot_ui_theme_v5 parsed{};
  if (!parse_selected_theme(theme_id, color_scheme, &parsed, error))
    return false;
  plainroot_plugin_canvas_theme_v1 copied{};
  if (!make_canvas_theme(parsed, &copied)) {
    if (error != nullptr) *error = "unable to copy semantic theme colors";
    return false;
  }
  *theme = copied;
  return true;
}

}  // namespace plainroot::plugins
