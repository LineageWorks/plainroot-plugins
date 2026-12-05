#include "weather_art.hpp"

#include <plainroot/image/image.h>
#include <glib.h>

#include <algorithm>
#include <cstdio>
#include <memory>

namespace plainroot::plugins::desktop {
namespace {
bool upload(plainroot_toolkit_window* window, const std::filesystem::path& path,
            plainroot_render_image_id& id, uint32_t icon_size = 0, double* aspect = nullptr) {
  plainroot_image_decode_options_v1 options{sizeof(options), icon_size, icon_size};
  plainroot_image* image = nullptr;
  char error[256]{};
  if (plainroot_image_load_file_with_options_v1(path.c_str(), &options, &image, error, sizeof(error)) ==
      PLAINROOT_IMAGE_RESULT_OK) {
    std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> owner(image, plainroot_image_destroy);
    plainroot_image_data_v1 data{};
    data.struct_size = sizeof(data);
    if (plainroot_image_get_data_v1(image, &data) == PLAINROOT_IMAGE_RESULT_OK) {
      plainroot_toolkit_image_data_v1 pixels{sizeof(pixels), data.width, data.height, data.row_stride,
                                             data.rgba, data.byte_count};
      const auto result = id ? plainroot_toolkit_window_update_image_v1(window, id, &pixels, error, sizeof(error))
          : plainroot_toolkit_window_create_image_v1(window, &pixels, &id, error, sizeof(error));
      if (result == PLAINROOT_TOOLKIT_RESULT_OK) {
        if (aspect) *aspect = static_cast<double>(data.width) / data.height;
        return true;
      }
    }
  }
  std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", path.c_str(), error);
  return false;
}
}

WeatherArt::~WeatherArt() {
  if (tick_) g_source_remove(tick_);
  plainroot_toolkit_lua_canvas_view_destroy(canvas_);
}

void WeatherArt::attach(const Widget& widget, plainroot_ui_widget* panel) {
  package_ = widget.widget_script.parent_path();
  interval_us_ = widget.weather_animation == 1 ? 66667 : widget.weather_animation == 2 ? 33334 : 0;
  data_[0].struct_size = data_[1].struct_size = sizeof(data_[0]);
  data_[0].name = "scene";
  data_[0].name_length = 5;
  data_[0].type = PLAINROOT_CANVAS_LUA_VALUE_STRING;
  data_[1].name = "aspect";
  data_[1].name_length = 6;
  data_[1].type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER;
  images_[0] = {sizeof(images_[0]), "still", 5, 0};
  images_[1] = {sizeof(images_[1]), "layers", 6, 0};
  update({});
  const auto provide_frame = [](void* data, const plainroot_ui_rect_v1*, const plainroot_ui_theme_v1* theme,
                                plainroot_canvas_lua_context_v1* ctx) {
    static_cast<WeatherArt*>(data)->frame(*theme, *ctx);
    return 1;
  };
  char error[512]{};
  if (plainroot_toolkit_lua_canvas_view_create_v1((package_ / "scene.canvas.lua").c_str(), nullptr,
          provide_frame, this, &canvas_, error, sizeof(error)) != PLAINROOT_TOOLKIT_LUA_CANVAS_RESULT_OK)
    throw std::runtime_error(error);
  if (plainroot_ui_widget_set_render_callback_v1(panel, plainroot_toolkit_lua_canvas_view_render_callback_v1,
          canvas_) != PLAINROOT_UI_RESULT_OK) throw std::runtime_error("unable to attach weather scene");
}

void WeatherArt::frame(const plainroot_ui_theme_v1& theme, plainroot_canvas_lua_context_v1& ctx) {
  animating_ = has_layers_ && forecast_.available && !theme.reduced_motion && theme.motion_scale > 0;
  ctx.data = data_.data();
  ctx.data_count = data_.size();
  ctx.images = images_.data();
  ctx.image_count = animating_ ? 2 : has_static_ ? 1 : 0;
  if (animating_) ctx.time_seconds /= theme.motion_scale;
}

void WeatherArt::schedule_frame() {
  if (!animating_ || tick_) return;
  // Arm a single deadline per compositor frame opportunity. If the compositor
  // withholds callbacks while the surface is hidden, the widget stays idle.
  const auto remaining = std::max<int64_t>(0, next_frame_us_ - g_get_monotonic_time());
  tick_ = g_timeout_add((remaining + 999) / 1000, [](void* user) -> gboolean {
    auto& art = *static_cast<WeatherArt*>(user);
    art.tick_ = 0;
    if (art.animating_) {
      art.next_frame_us_ = g_get_monotonic_time() + art.interval_us_;
      plainroot_toolkit_window_request_redraw(art.window_);
    }
    return G_SOURCE_REMOVE;
  }, this);
}

void WeatherArt::ready(plainroot_toolkit_window* window, plainroot_toolkit_lua_view* view) {
  window_ = window;
  view_ = view;
  if (interval_us_)
    plainroot_toolkit_window_set_frame_ready_callback_v1(window, [](void* data, plainroot_toolkit_window*) {
      static_cast<WeatherArt*>(data)->schedule_frame();
    }, this);
  update(forecast_);
}

void WeatherArt::resize(int width, int height) {
  if (width <= 0 || height <= 0) return;
  const double ratio = static_cast<double>(width) / height;
  profile_ = ratio >= 1.54 ? "desktop" : ratio >= 1.0 ? "tablet-landscape" :
             ratio >= .65 ? "tablet-portrait" : "mobile";
  load_scene();
}

void WeatherArt::load_scene() {
  if (!window_ || profile_.empty()) return;
  const auto scene = package_ / "scenes" / profile_ / weather_scene(forecast_);
  if (scene == loaded_scene_) return;
  loaded_scene_ = scene;
  has_static_ = upload(window_, scene / "scene.webp", images_[0].image_id, 0, &data_[1].number_value);
  // Clear day and clear night have no moving layers in the artwork release.
  std::error_code ignored;
  const auto layers = scene / "layers.png";
  has_layers_ = has_static_ && interval_us_ && std::filesystem::is_regular_file(layers, ignored) &&
                upload(window_, layers, images_[1].image_id);
}

void WeatherArt::set_icon(std::string_view resource, std::string_view name) {
  if (name.empty() && resource == "current") name = "plainroot-weather";
  plainroot_render_image_id texture = 0;
  if (!name.empty()) {
    auto [it, inserted] = textures_.try_emplace(std::string(name), 0);
    if (inserted) {
      const auto file = name == "plainroot-weather" ? "plainroot-weather.svg" :
                        "weather-" + std::string(name) + ".svg";
      upload(window_, package_ / "icons" / file, it->second, 144);
    }
    texture = it->second;
  }
  (void)plainroot_toolkit_lua_view_set_image_resource_v1(view_, resource.data(), resource.size(), texture, 144, 144);
}

void WeatherArt::update(const ForecastSnapshot& forecast) {
  forecast_ = forecast;
  const auto name = weather_scene(forecast);
  data_[0].string_value = name.data();
  data_[0].string_length = name.size();
  if (!window_) return;
  load_scene();
  set_icon("current", weather_icon(forecast.weather_code, forecast.day == 0, forecast.wind));
  for (size_t i = 0; i < forecast.hours.size(); ++i) {
    const auto& hour = forecast.hours[i];
    set_icon("icon" + std::to_string(i + 1), weather_icon(hour.code, hour.night));
  }
  plainroot_toolkit_window_request_redraw(window_);
}
}
