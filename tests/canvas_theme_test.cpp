#include "../src/plugins/canvas_theme.hpp"

#include <plainroot/ui/theme.h>

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace {

std::string snapshot(float component) {
  std::ostringstream json;
  json << R"({"schema_version":1,"font_size":16,"line_height":1.4,"spacing":8,"control_radius":8,"focus_width":2,"motion_scale":1,"reduced_motion":false,"spacing_scale":[0,4,8,12,16,24,32,48],"colors":[)";
  for (uint32_t role = 0; role < PLAINROOT_UI_COLOR_ROLE_COUNT_V3; ++role) {
    if (role != 0) json << ',';
    json << '[' << component << ',' << component << ',' << component
         << ",1]";
  }
  json << "]}";
  return json.str();
}

bool near(float left, float right) {
  return std::abs(left - right) < 0.001F;
}

}  // namespace

int main() {
  auto root = std::filesystem::path{};
  const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
  for (int attempt = 0; attempt < 100; ++attempt) {
    const auto candidate = std::filesystem::temp_directory_path() /
        ("plainroot-wallpaperd-canvas-theme-test-" +
         std::to_string(nonce + attempt));
    std::error_code error;
    if (std::filesystem::create_directory(candidate, error)) {
      root = candidate;
      break;
    }
    assert(!error);
  }
  assert(!root.empty());
  const auto theme_directory = root / "plainroot" / "appearance" / "themes";
  std::filesystem::create_directories(theme_directory);
  const auto active = snapshot(0.4F);
  const auto light = snapshot(0.8F);
  const auto dark = snapshot(0.1F);
  const auto bundle_path = theme_directory / "generated:wallpaper:test.json";
  std::ofstream bundle(bundle_path);
  bundle << "{\"ui_theme\":" << active
         << ",\"ui_theme_light\":" << light
         << ",\"ui_theme_dark\":" << dark << "}";
  bundle.close();
  assert(bundle.good());
  assert(setenv("XDG_DATA_HOME", root.c_str(), 1) == 0);

  plainroot_plugin_canvas_theme_v1 theme{};
  std::string error;
  assert(plainroot::plugins::load_canvas_theme(
      "generated:wallpaper:test", "prefer-light", &theme, &error));
  assert((theme.flags & PLAINROOT_PLUGIN_CANVAS_THEME_DARK) == 0);
  assert(near(theme.colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT][0], 0.8F));
  assert(near(theme.colors[PLAINROOT_PLUGIN_CANVAS_THEME_CANVAS][0], 0.8F));

  assert(plainroot::plugins::load_canvas_theme(
      "generated:wallpaper:test", "prefer-dark", &theme, &error));
  assert((theme.flags & PLAINROOT_PLUGIN_CANVAS_THEME_DARK) != 0);
  assert(near(theme.colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT][0], 0.1F));

  assert(plainroot::plugins::load_canvas_theme("", "prefer-light", &theme,
                                               &error));
  assert((theme.flags & PLAINROOT_PLUGIN_CANVAS_THEME_DARK) == 0);
  assert(plainroot::plugins::load_canvas_theme("", "prefer-dark", &theme,
                                               &error));
  assert((theme.flags & PLAINROOT_PLUGIN_CANVAS_THEME_DARK) != 0);

  std::ofstream partial_bundle(bundle_path, std::ios::trunc);
  partial_bundle << "{\"ui_theme\":" << active << "}";
  partial_bundle.close();
  assert(partial_bundle.good());
  assert(plainroot::plugins::load_canvas_theme(
      "generated:wallpaper:test", "prefer-dark", &theme, &error));
  assert(near(theme.colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT][0], 0.4F));

  std::ofstream invalid_bundle(bundle_path, std::ios::trunc);
  invalid_bundle << "{\"ui_theme\":false}";
  invalid_bundle.close();
  assert(invalid_bundle.good());

  const auto previous = theme;
  assert(!plainroot::plugins::load_canvas_theme(
      "generated:wallpaper:test", "prefer-dark", &theme, &error));
  assert(theme.flags == previous.flags);
  assert(near(theme.colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT][0],
              previous.colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT][0]));
  assert(!plainroot::plugins::load_canvas_theme(
      "../outside", "prefer-dark", &theme, &error));

  std::filesystem::remove_all(root);
  return 0;
}
