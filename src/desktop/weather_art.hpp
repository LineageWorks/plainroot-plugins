#pragma once

#include "weather.hpp"

#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_lua/canvas_view.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>

#include <map>

namespace plainroot::plugins::desktop {

// Texture IDs are local to the window and are released with its renderer.
class WeatherArt {
 public:
  ~WeatherArt();
  void attach(const Widget& widget, plainroot_ui_widget* panel);
  void ready(plainroot_toolkit_window* window, plainroot_toolkit_lua_view* view);
  void resize(int width, int height);
  void update(const ForecastSnapshot& forecast);

 private:
  void set_icon(std::string_view resource, std::string_view icon);
  void load_scene();
  void schedule_frame();
  void frame(const plainroot_ui_theme_v1& theme, plainroot_canvas_lua_context_v1& ctx);
  std::filesystem::path package_;
  std::string_view profile_;
  std::filesystem::path loaded_scene_;
  unsigned interval_us_{};
  int64_t next_frame_us_{};
  bool animating_{};
  unsigned tick_{};
  plainroot_toolkit_lua_canvas_view* canvas_{};
  std::array<plainroot_canvas_lua_value_v1, 2> data_{};
  std::array<plainroot_canvas_lua_image_resource_v1, 2> images_{};
  bool has_static_{}, has_layers_{};
  plainroot_toolkit_window* window_{};
  plainroot_toolkit_lua_view* view_{};
  std::map<std::string, plainroot_render_image_id, std::less<>> textures_;
  ForecastSnapshot forecast_;
};
}
