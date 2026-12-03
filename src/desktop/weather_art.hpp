#pragma once

#include "weather.hpp"

#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_lua/canvas_view.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>

namespace plainroot::plugins::desktop {

// The window owns the uploaded textures and releases them with its renderer.
class WeatherArt {
 public:
  ~WeatherArt();
  void attach(const Widget& widget, plainroot_ui_widget* panel);
  void ready(plainroot_toolkit_window* window, plainroot_toolkit_lua_view* view);
  void update(const ForecastSnapshot& forecast);

 private:
  void set_icon(std::string_view resource, std::string_view icon);
  std::filesystem::path icons_;
  plainroot_toolkit_lua_canvas_view* canvas_{};
  plainroot_canvas_lua_value_v1 scene_{};
  plainroot_toolkit_window* window_{};
  plainroot_toolkit_lua_view* view_{};
  std::map<std::string, plainroot_render_image_id, std::less<>> textures_;
  ForecastSnapshot forecast_;
};

}
