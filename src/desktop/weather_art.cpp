#include "weather_art.hpp"

#include <plainroot/image/image.h>

#include <cstdio>
#include <memory>

namespace plainroot::plugins::desktop {
WeatherArt::~WeatherArt() { plainroot_toolkit_lua_canvas_view_destroy(canvas_); }

void WeatherArt::attach(const Widget& widget, plainroot_ui_widget* panel) {
  const auto dir = widget.widget_script.parent_path();
  icons_ = dir / "icons";
  scene_.struct_size = sizeof(scene_);
  scene_.name = "scene";
  scene_.name_length = 5;
  scene_.type = PLAINROOT_CANVAS_LUA_VALUE_STRING;
  update({});
  const auto frame = [](void* data, const plainroot_ui_rect_v1*, const plainroot_ui_theme_v1*,
                        plainroot_canvas_lua_context_v1* ctx) {
    ctx->data = &static_cast<WeatherArt*>(data)->scene_;
    ctx->data_count = 1;
    return 1;
  };
  char error[512]{};
  if (plainroot_toolkit_lua_canvas_view_create_v1((dir / "scene.canvas.lua").c_str(), nullptr, frame,
          this, &canvas_, error, sizeof(error)) != PLAINROOT_TOOLKIT_LUA_CANVAS_RESULT_OK)
    throw std::runtime_error(error);
  if (plainroot_ui_widget_set_render_callback_v1(panel, plainroot_toolkit_lua_canvas_view_render_callback_v1,
          canvas_) != PLAINROOT_UI_RESULT_OK) throw std::runtime_error("unable to attach weather scene");
}

void WeatherArt::ready(plainroot_toolkit_window* window, plainroot_toolkit_lua_view* view) {
  window_ = window;
  view_ = view;
  update(forecast_);
}

void WeatherArt::set_icon(std::string_view resource, std::string_view name) {
  // Empty hourly slots have no condition. Current uses the app icon while waiting.
  if (name.empty() && resource == "current") name = "plainroot-weather";
  plainroot_render_image_id texture = 0;
  if (!name.empty()) {
    auto [it, inserted] = textures_.try_emplace(std::string(name), 0);
    if (inserted) {
      const auto path = icons_ / (name == "plainroot-weather" ? "plainroot-weather.svg" :
                                  "weather-" + std::string(name) + ".svg");
      plainroot_image_decode_options_v1 size{sizeof(size), 144, 144};
      plainroot_image* image = nullptr;
      char error[256]{};
      if (plainroot_image_load_file_with_options_v1(path.c_str(), &size, &image, error, sizeof(error)) ==
          PLAINROOT_IMAGE_RESULT_OK) {
        std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> owner(image, plainroot_image_destroy);
        plainroot_image_data_v1 data{};
        data.struct_size = sizeof(data);
        if (plainroot_image_get_data_v1(image, &data) == PLAINROOT_IMAGE_RESULT_OK) {
          plainroot_toolkit_image_data_v1 pixels{sizeof(pixels), data.width, data.height, data.row_stride,
                                                data.rgba, data.byte_count};
          (void)plainroot_toolkit_window_create_image_v1(window_, &pixels, &it->second, error, sizeof(error));
        }
      }
      if (!it->second) std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", path.c_str(), error);
    }
    texture = it->second;
  }
  (void)plainroot_toolkit_lua_view_set_image_resource_v1(view_, resource.data(), resource.size(), texture, 144, 144);
}

void WeatherArt::update(const ForecastSnapshot& forecast) {
  forecast_ = forecast;
  constexpr std::array<std::string_view, 10> names{
      "neutral", "day", "night", "sunrise", "sunset", "cloud", "rain", "storm", "snow", "fog"};
  const auto name = names.at(static_cast<size_t>(weather_scene(forecast)));
  scene_.string_value = name.data();
  scene_.string_length = name.size();
  if (!window_) return;
  set_icon("current", weather_icon(forecast.weather_code, forecast.day == 0, forecast.wind));
  for (size_t i = 0; i < forecast.hours.size(); ++i) {
    const auto& hour = forecast.hours[i];
    set_icon("icon" + std::to_string(i + 1), weather_icon(hour.code, hour.night));
  }
  plainroot_toolkit_window_request_redraw(window_);
}
}
