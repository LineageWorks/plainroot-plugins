#include "widget.hpp"
#include "clock_art.hpp"
#include "player.hpp"

#include "geocoding.hpp"
#include "localization.hpp"
#include "placement_channel.hpp"
#include "service.hpp"
#include "weather.hpp"
#include "weather_art.hpp"
#include "weather_service.hpp"

#include <plainroot/settings/client.h>
#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_lua/toolkit_lua.h>
#include <plainroot/toolkit_lua/canvas_view.h>
#include <plainroot/ui/widgets.h>
#include <plainroot/ui/style.h>
#include <gio/gio.h>
#include <glib-unix.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <sys/inotify.h>
#include <sys/timerfd.h>
#include <thread>
#include <tuple>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace plainroot::plugins::desktop {
namespace {
using namespace std::chrono_literals;
using Error = std::array<char, 512>;

const char* translate(void*, const char* text, uint32_t length, const char*,
                      uint32_t, uint32_t* translated_length) noexcept {
  try {
    thread_local std::string source;
    source.assign(text, length);
    const auto* result = tr(source.c_str());
    *translated_length = static_cast<uint32_t>(std::strlen(result));
    return result;
  } catch (...) {
    return nullptr;
  }
}

void action(void*, const char* id, uint32_t length) noexcept {
  if (std::string_view(id, length) != "weather.attribution") return;
  const auto* opener = g_getenv("PLAINROOT_HOST_URI_OPENER");
  const auto* staged = g_getenv("PLAINROOT_STAGED_PREFIX");
  std::unique_ptr<char, decltype(&g_free)> staged_opener(nullptr, g_free);
  if ((!opener || !*opener) && staged && *staged) {
    staged_opener.reset(g_build_filename(staged, "libexec", "plainroot-open-host-uri", nullptr));
    if (g_file_test(staged_opener.get(), G_FILE_TEST_IS_EXECUTABLE))
      opener = staged_opener.get();
  }
  if (!opener || !*opener) opener = "xdg-open";
  GError* error = nullptr;
  auto* process = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &error, opener,
                                  "https://open-meteo.com/", nullptr);
  if (process) {
    g_object_unref(process);
  } else {
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n",
                 tr("Unable to open the weather source"), error->message);
    g_error_free(error);
  }
}

std::tm local_time(std::time_t now) {
  std::tm result{};
  if (!localtime_r(&now, &result)) throw std::runtime_error("local time is unavailable");
  return result;
}

struct Resources {
  plainroot_ui_context* context = nullptr;
  plainroot_toolkit_lua_view* view = nullptr;
  plainroot_toolkit_application* app = nullptr;
  plainroot_toolkit_window* window = nullptr;
  int placement_fd = -1;
  plainroot_toolkit_lua_canvas_view* clock_canvas = nullptr;
  std::optional<WeatherArt> weather_art;
  std::unique_ptr<Player> player;
  ClockArt clock_art;
  bool analog = false;
  uint32_t clock_ink_role = PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  std::array<plainroot_canvas_lua_value_v1, 7> clock_data{};
  std::array<plainroot_canvas_lua_value_v1, 4> clock_ink{};

  ~Resources() {
    Error ignored{};
    if (view) plainroot_toolkit_lua_view_destroy_v1(view, ignored.data(), ignored.size());
    if (window) plainroot_toolkit_window_destroy(window);
    player.reset();
    if (app && context) plainroot_toolkit_application_unfollow_active_theme_v1(app, context);
    if (context) plainroot_ui_context_destroy(context);
    plainroot_toolkit_lua_canvas_view_destroy(clock_canvas);
  }
};

Bindings clock_state(const Widget& widget, Resources& resources, const std::tm& local) {
  Inputs inputs{{"hour", local.tm_hour}, {"minute", local.tm_min}, {"time_format", widget.time_format},
                {"am", tr("AM")}, {"pm", tr("PM")}};
  if (resources.clock_canvas) {
    const bool seconds = widget.clock_appearance->seconds;
    auto time = localized_clock_time(local, widget.time_format == "12h", seconds);
    inputs["localized_time"] = time.text;
    resources.clock_art.update(std::move(time), local.tm_hour);
    resources.clock_data[2].number_value = resources.analog ?
        local.tm_hour * 60 + local.tm_min + (seconds ? local.tm_sec / 60.0 : 0) : -1;
  }
  return evaluate_service(widget.service_script, inputs);
}

using Application = std::unique_ptr<plainroot_toolkit_application,
    decltype(&plainroot_toolkit_application_destroy)>;
using Fonts = std::unique_ptr<plainroot_toolkit_font_set,
    decltype(&plainroot_toolkit_font_set_destroy)>;

Application create_application(std::uint32_t flags = 0) {
  Error error{};
  plainroot_toolkit_application_options_v1 options{};
  options.struct_size = sizeof(options);
  options.flags = flags;
  Application app(plainroot_toolkit_application_create_v1(&options, error.data(), error.size()),
                  plainroot_toolkit_application_destroy);
  if (!app) throw std::runtime_error(error.data());
  return app;
}

Fonts resolve_widget_fonts(const Widget* widget = nullptr) {
  const auto face = widget && widget->clock_appearance
      ? widget->widget_script.parent_path() / "DSEG7Classic-Regular.ttf" : std::filesystem::path{};
  plainroot_toolkit_font_resolver_options_v1 resolver{};
  resolver.struct_size = sizeof(resolver);
  resolver.font_file_utf8 = face.empty() ? nullptr : face.c_str();
  if (widget && (widget->kind == Kind::weather || widget->kind == Kind::player)) resolver.family_utf8 = "Noto Sans";
  resolver.language = plainroot_i18n_language_tag_v1();
  Fonts fonts(plainroot_toolkit_font_set_create_v1(&resolver), plainroot_toolkit_font_set_destroy);
  if (!fonts) throw std::runtime_error("unable to resolve widget fonts");
  return fonts;
}

plainroot_ui_context* make_widget_ui_context(const plainroot_toolkit_font_set* fonts) {
  const auto* lang = plainroot_i18n_language_tag_v1();
  plainroot_ui_theme_v3 theme{};
  theme.struct_size = sizeof(theme);
  if (plainroot_ui_theme_default_v3(PLAINROOT_UI_THEME_DARK, &theme) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to initialize widget theme");

  plainroot_ui_context_options_v5 options{};
  options.struct_size = sizeof(options);
  options.base.struct_size = sizeof(options.base);
  options.base.theme = &theme;
  options.base.base.struct_size = sizeof(options.base.base);
  options.base.base.theme = &theme.base;
  options.base.base.base.struct_size = sizeof(options.base.base.base);
  auto& base = options.base.base.base.base;
  base.struct_size = sizeof(base);
  base.language = lang;
  base.text_direction = plainroot_i18n_get_layout_direction_for_tag_v1(lang) ==
      PLAINROOT_I18N_LAYOUT_DIRECTION_RTL ? PLAINROOT_UI_TEXT_RTL : PLAINROOT_UI_TEXT_LTR;
  auto* context = plainroot_toolkit_ui_context_create_with_fonts_v1(fonts, &options);
  if (!context) throw std::runtime_error("unable to create widget UI");
  return context;
}

void set_clock_appearance(Resources& resources, const ClockAppearance& appearance) {
  resources.analog = appearance.analog;
  const int rgb = appearance.background_color.empty() ? -1 :
      std::stoi(appearance.background_color.substr(1), nullptr, 16);
  resources.clock_data[0].number_value = rgb;
  resources.clock_ink_role = PLAINROOT_UI_COLOR_ON_SURFACE_V3;
  if (rgb >= 0) {
    const auto linear = [rgb](int shift) {
      const double channel = ((rgb >> shift) & 255) / 255.0;
      return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
    };
    const double luminance = 0.2126 * linear(16) + 0.7152 * linear(8) + 0.0722 * linear(0);
    resources.clock_ink_role = luminance < 0.179 ? PLAINROOT_UI_COLOR_PRIMARY_FIXED_V3 : PLAINROOT_UI_COLOR_SCRIM_V3;
  }
  plainroot_ui_style_rule_v1 ink{};
  ink.struct_size = sizeof(ink);
  ink.widget_role = PLAINROOT_UI_WIDGET_LABEL;
  ink.declarations = {sizeof(ink.declarations), PLAINROOT_UI_STYLE_TEXT_COLOR_ROLE, resources.clock_ink_role, 0};
  if (plainroot_ui_context_set_style_rules_v1(resources.context, &ink, 1) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to style clock digits");
  resources.clock_data[1].number_value = appearance.background_opacity_percent / 100.0;
  resources.clock_data[6].boolean_value = clock_dials.at(appearance.dial) == "outline";
  resources.clock_art.configure(appearance);
}

void attach_clock_canvas(const Widget& widget, Resources& resources, plainroot_ui_widget* panel) {
  resources.clock_art.attach(widget.widget_script.parent_path(), resources.context, panel,
                             plainroot_toolkit_lua_view_get_root_v1(resources.view));
  constexpr std::array<std::string_view, 7> keys{"rgb", "opacity", "minutes", "ink", "digits", "period", "outline"};
  for (size_t i = 0; i < keys.size(); ++i) {
    auto& field = resources.clock_data[i];
    field.struct_size = sizeof(field);
    field.type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER;
    field.name = keys[i].data();
    field.name_length = keys[i].size();
  }
  resources.clock_data[4].type = PLAINROOT_CANVAS_LUA_VALUE_STRING;
  resources.clock_data[6].type = PLAINROOT_CANVAS_LUA_VALUE_BOOLEAN;
  resources.clock_data[3].type = PLAINROOT_CANVAS_LUA_VALUE_ARRAY;
  resources.clock_data[3].children = resources.clock_ink.data();
  resources.clock_data[3].child_count = resources.clock_ink.size();
  for (auto& channel : resources.clock_ink) {
    channel.struct_size = sizeof(channel);
    channel.type = PLAINROOT_CANVAS_LUA_VALUE_NUMBER;
  }
  const auto provide_frame = [](void* data, const plainroot_ui_rect_v1*, const plainroot_ui_theme_v1*,
                                plainroot_canvas_lua_context_v1* frame) {
    auto& clock = *static_cast<Resources*>(data);
    float rgba[4]{};
    if (plainroot_ui_context_theme_color_v5(clock.context, clock.clock_ink_role, rgba) != PLAINROOT_UI_RESULT_OK)
      return 0;
    for (size_t i = 0; i < clock.clock_ink.size(); ++i) clock.clock_ink[i].number_value = rgba[i];
    const auto& digits = clock.clock_art.digits();
    clock.clock_data[4].string_value = digits.data();
    clock.clock_data[4].string_length = digits.size();
    clock.clock_data[5].number_value = clock.clock_art.shows_period() ? 1 : 0;
    clock.clock_art.provide_frame(*frame);
    frame->data = clock.clock_data.data();
    frame->data_count = clock.clock_data.size();
    return 1;
  };
  Error error{};
  const auto script = widget.widget_script.parent_path() / "face.canvas.lua";
  if (plainroot_toolkit_lua_canvas_view_create_v1(script.c_str(), nullptr, provide_frame, &resources,
          &resources.clock_canvas, error.data(), error.size()) != PLAINROOT_TOOLKIT_LUA_CANVAS_RESULT_OK)
    throw std::runtime_error(error.data());
  if (plainroot_ui_widget_set_render_callback_v1(panel, plainroot_toolkit_lua_canvas_view_render_callback_v1,
          resources.clock_canvas) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to attach clock canvas");
  set_clock_appearance(resources, *widget.clock_appearance);
}

void build_view(const Widget& widget, Resources& resources,
                const plainroot_toolkit_font_set* fonts = nullptr) {
  Fonts resolved(nullptr, plainroot_toolkit_font_set_destroy);
  if (!fonts) {
    resolved = resolve_widget_fonts(&widget);
    fonts = resolved.get();
  }
  resources.context = make_widget_ui_context(fonts);
  auto* panel = plainroot_ui_box_create_v1(resources.context, PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
  if (!panel || plainroot_ui_context_set_root_v1(resources.context, panel) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to attach widget root");
  if (widget.kind == Kind::player) {
    if (resources.app)
      (void)plainroot_toolkit_application_follow_theme_target_v1(
          resources.app, resources.context, "org.plainroot.player", nullptr, 0);
    resources.player = std::make_unique<Player>(widget);
    resources.player->attach(resources.context, panel);
    return;
  }
  plainroot_toolkit_lua_view_options_v1 view_options{};
  view_options.struct_size = sizeof(view_options);
  view_options.translate = translate;
  if (widget.kind == Kind::weather) view_options.action = action;
  Error error{};
  if (plainroot_toolkit_lua_view_create_v1(resources.context, panel, widget.widget_script.c_str(),
                                         &view_options, &resources.view, error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_LUA_RESULT_OK)
    throw std::runtime_error(error.data());
  if (widget.kind == Kind::weather) {
    if (resources.app)
      (void)plainroot_toolkit_application_follow_active_theme_v1(resources.app, resources.context, nullptr, 0);
    resources.weather_art.emplace().attach(widget, panel);
  }
  if (widget.clock_appearance) {
    if (resources.app)
      (void)plainroot_toolkit_application_follow_theme_target_v1(
          resources.app, resources.context, "org.plainroot.clock", nullptr, 0);
    attach_clock_canvas(widget, resources, panel);
  }
}

}

plainroot_ui_context* create_widget_ui_context() {
  const auto fonts = resolve_widget_fonts();
  return make_widget_ui_context(fonts.get());
}

plainroot_toolkit_output_v1 output_for(plainroot_toolkit_application* app,
                                      const Widget& widget) {
  plainroot_toolkit_output_v1 chosen{};
  for (size_t i = 0; i < plainroot_toolkit_application_output_count_v1(app); ++i) {
    plainroot_toolkit_output_v1 output{};
    output.struct_size = sizeof(output);
    if (plainroot_toolkit_application_get_output_v1(app, i, &output) != PLAINROOT_TOOLKIT_RESULT_OK ||
        output.width_logical == 0 || output.height_logical == 0)
      continue;
    if (widget.output == output.name) return output;
    if (widget.output == "default" &&
        (chosen.struct_size == 0 ||
         std::tie(output.x, output.y, output.output_id) <
         std::tie(chosen.x, chosen.y, chosen.output_id)))
      chosen = output;
  }
  return chosen;
}

namespace {
void apply(plainroot_toolkit_lua_view* view, const Bindings& bindings) {
  Error error{};
  for (const auto& [key, value] : bindings) {
    if (plainroot_toolkit_lua_view_set_string_v1(view, key.data(), static_cast<uint32_t>(key.size()),
        value.data(), static_cast<uint32_t>(value.size()), error.data(), error.size()) !=
        PLAINROOT_TOOLKIT_LUA_RESULT_OK)
      throw std::runtime_error(error.data());
  }
}

void update_bindings(Resources& resources, Bindings& previous, Bindings bindings) {
  if (bindings == previous) return;
  apply(resources.view, bindings);
  previous = std::move(bindings);
  plainroot_toolkit_window_request_redraw(resources.window);
}

bool set_widget_bounds(Resources& resources, Bounds& previous, Bounds bounds) {
  if (bounds == previous) return true;
  const int32_t margins[]{bounds.y, 0, 0, bounds.x};
  if (plainroot_toolkit_layer_window_set_bounds_v1(resources.window,
          bounds.width, bounds.height, margins) != PLAINROOT_TOOLKIT_RESULT_OK)
    return false;
  previous = bounds;
  return true;
}

struct Watch {
  GSource* source = nullptr;

  ~Watch() {
    if (!source) return;
    g_source_destroy(source);
    g_source_unref(source);
  }

  void attach(int fd, GUnixFDSourceFunc callback, void* data) {
    source = g_unix_fd_source_new(fd, static_cast<GIOCondition>(G_IO_IN | G_IO_HUP | G_IO_ERR));
    g_source_set_callback(source, G_SOURCE_FUNC(callback), data, nullptr);
    g_source_attach(source, g_main_context_default());
  }
};

Bindings weather_bindings(const Widget& widget, const std::optional<ForecastSnapshot>& forecast) {
  auto inputs = weather_input(widget, forecast.value_or(ForecastSnapshot{}));
  if (!forecast) {
    inputs["condition"] = tr("Loading forecast…");
    inputs["summary"] = tr("Loading…");
  }
  return evaluate_service(widget.service_script, inputs);
}

struct PlacementWatch {
  Resources& resources;
  Widget widget;
  int width;
  int height;
  Bounds bounds;
  Bindings forecast_bindings;
  Watch channel;
  std::optional<ForecastSnapshot> forecast;

  void refresh_weather() {
    resources.weather_art->update(forecast.value_or(ForecastSnapshot{}));
    auto bindings = weather_bindings(widget, forecast);
    const auto description = bindings.at("location") + " · " + bindings.at("temperature") + " · " + bindings.at("condition");
    (void)plainroot_ui_widget_set_accessible_description_v1(plainroot_toolkit_lua_view_get_root_v1(resources.view),
                                                           description.data(), description.size());
    update_bindings(resources, forecast_bindings, std::move(bindings));
  }

  void update(const WidgetUpdate& update) {
    if (update.changes & WidgetUpdate::placement_changed) {
      widget.bounds_percent = update.bounds;
      const auto next = resolve_bounds(widget, width, height);
      (void)set_widget_bounds(resources, bounds, next);
    }
    if (widget.kind == Kind::weather && (update.changes & WidgetUpdate::forecast_changed)) {
      forecast = update.forecast;
      refresh_weather();
    }
  }

  static gboolean ready(int fd, GIOCondition flags, void* data) noexcept {
    auto& watch = *static_cast<PlacementWatch*>(data);
    if ((flags & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)) != 0) {
      plainroot_toolkit_application_quit(watch.resources.app);
      return G_SOURCE_REMOVE;
    }
    if (flags & G_IO_IN) {
      try {
        watch.update(receive_widget_updates(fd));
      } catch (const std::exception& error) {
        std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", watch.widget.id.c_str(), error.what());
        plainroot_toolkit_application_quit(watch.resources.app);
        return G_SOURCE_REMOVE;
      }
    }
    return G_SOURCE_CONTINUE;
  }
};

struct ClockWatch {
  plainroot_toolkit_application* app;
  std::function<bool(const std::tm&)> update;
  int timer_fd = -1;
  int timezone_fd = -1;
  Watch timer, timezone;

  ~ClockWatch() {
    if (timezone_fd >= 0) close(timezone_fd);
    if (timer_fd >= 0) close(timer_fd);
  }

  void refresh() {
    tzset();
    const auto now = std::time(nullptr);
    const auto local = local_time(now);
    const bool seconds = update(local);
    itimerspec next{};
    next.it_value.tv_sec = now + (seconds ? 1 : std::max(1, 60 - local.tm_sec));
    if (timerfd_settime(timer_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET,
                        &next, nullptr) != 0)
      throw std::runtime_error("unable to schedule the next clock update");
  }

  gboolean refresh_or_quit() noexcept {
    try {
      refresh();
      return G_SOURCE_CONTINUE;
    } catch (const std::exception& error) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
      plainroot_toolkit_application_quit(app);
      return G_SOURCE_REMOVE;
    }
  }

  static gboolean minute_ready(int fd, GIOCondition flags, void* data) noexcept {
    auto& watch = *static_cast<ClockWatch*>(data);
    std::uint64_t elapsed{};
    const auto bytes = read(fd, &elapsed, sizeof(elapsed));
    if (bytes == sizeof(elapsed) || (bytes < 0 && errno == ECANCELED))
      return watch.refresh_or_quit();
    if (flags & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) {
      plainroot_toolkit_application_quit(watch.app);
      return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
  }

  static gboolean timezone_ready(int fd, GIOCondition flags, void* data) noexcept {
    auto& watch = *static_cast<ClockWatch*>(data);
    if (flags & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) return G_SOURCE_REMOVE;
    alignas(inotify_event) std::array<char, 4096> events{};
    bool changed = false;
    const auto bytes = read(fd, events.data(), events.size());
    for (ssize_t offset = 0; offset + static_cast<ssize_t>(sizeof(inotify_event)) <= bytes;) {
      const auto& event = *reinterpret_cast<const inotify_event*>(events.data() + offset);
      changed |= event.mask & IN_Q_OVERFLOW;
      if (event.len > 0 && std::string_view(event.name) == "localtime") changed = true;
      offset += sizeof(event) + event.len;
    }
    return changed ? watch.refresh_or_quit() : G_SOURCE_CONTINUE;
  }

  void start() {
    timer_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (timer_fd < 0) throw std::runtime_error("unable to create a clock timer");
    refresh();
    timer.attach(timer_fd, minute_ready, this);
    timezone_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (timezone_fd >= 0 && inotify_add_watch(timezone_fd, "/etc",
            IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE | IN_DELETE) >= 0)
      timezone.attach(timezone_fd, timezone_ready, this);
  }
};

void run_weather_updates(PlacementWatch& placement, const Widget& widget, std::stop_token stop) {
  struct Update {
    PlacementWatch& placement;
    ForecastSnapshot forecast;
  };
  const auto publish = [&placement](ForecastSnapshot forecast) {
    auto update = std::make_unique<Update>(Update{placement, forecast});
    if (plainroot_toolkit_application_post_v1(placement.resources.app, [](void* data) {
      auto& update = *static_cast<Update*>(data);
      try {
        update.placement.forecast = update.forecast;
        update.placement.refresh_weather();
      } catch (const std::exception& error) {
        std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
        plainroot_toolkit_application_quit(update.placement.resources.app);
      }
    }, update.get(), [](void* data) { delete static_cast<Update*>(data); }) == PLAINROOT_TOOLKIT_RESULT_OK)
      (void)update.release();
  };
  try {
    run_weather(widget, stop, publish);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", widget.id.c_str(), e.what());
  }
}

void create_surface(const Widget& widget, Resources& resources,
                    const plainroot_toolkit_output_v1& output, Bounds bounds) {
  Error error{};
  const std::string surface = "org.plainroot.Plugins." + widget.id;
  plainroot_toolkit_layer_window_options_v1 options{};
  options.struct_size = sizeof(options);
  options.output_id = output.output_id;
  options.namespace_name = surface.c_str();
  options.layer = PLAINROOT_TOOLKIT_LAYER_BOTTOM;
  options.anchors = PLAINROOT_TOOLKIT_LAYER_ANCHOR_TOP | PLAINROOT_TOOLKIT_LAYER_ANCHOR_LEFT;
  options.exclusive_zone = -1;
  options.width = bounds.width;
  options.height = bounds.height;
  options.margins[0] = bounds.y;
  options.margins[3] = bounds.x;
  options.ui_context = resources.context;
  if (widget.clock_appearance || resources.weather_art || resources.player) {
    options.transparent = 1;
  } else {
    options.clear_color[0] = 0.09F;
    options.clear_color[1] = 0.09F;
    options.clear_color[2] = 0.11F;
    options.clear_color[3] = 1.0F;
  }
  options.keyboard_interactivity = (widget.kind == Kind::weather || widget.kind == Kind::player)
      ? PLAINROOT_TOOLKIT_LAYER_KEYBOARD_ON_DEMAND : PLAINROOT_TOOLKIT_LAYER_KEYBOARD_NONE;
  if (plainroot_toolkit_window_create_layer_v1(resources.app, &options, nullptr, nullptr,
       &resources.window, error.data(), error.size()) != PLAINROOT_TOOLKIT_RESULT_OK)
    throw std::runtime_error(error.data());

  if (widget.clock_appearance && plainroot_toolkit_window_set_ready_callback_v1(resources.window,
      [](void* data, plainroot_toolkit_window* window) { static_cast<ClockArt*>(data)->ready(window); },
      &resources.clock_art) != PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error("unable to attach clock artwork");
  if (resources.weather_art) {
    if (plainroot_toolkit_window_set_resize_callback_v1(resources.window, [](void* data, plainroot_toolkit_window*,
            const plainroot_toolkit_window_state_v1* state, const plainroot_ui_rect_v1*) {
          static_cast<WeatherArt*>(data)->resize(state->width, state->height);
        }, &*resources.weather_art) != PLAINROOT_TOOLKIT_RESULT_OK ||
        plainroot_toolkit_window_set_ready_callback_v1(resources.window, [](void* data, plainroot_toolkit_window* window) {
          auto& r = *static_cast<Resources*>(data);
          r.weather_art->ready(window, r.view);
        }, &resources) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to attach weather artwork");
  }
  if (resources.player) {
    resources.player->resize(bounds.width, bounds.height);
    if (plainroot_toolkit_window_set_resize_callback_v1(resources.window, [](void* data, plainroot_toolkit_window*,
            const plainroot_toolkit_window_state_v1* state, const plainroot_ui_rect_v1*) {
          static_cast<Player*>(data)->resize(state->width, state->height);
        }, resources.player.get()) != PLAINROOT_TOOLKIT_RESULT_OK ||
        plainroot_toolkit_window_set_ready_callback_v1(resources.window, [](void* data, plainroot_toolkit_window* window) {
          static_cast<Player*>(data)->ready(window);
        }, resources.player.get()) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to attach Player controls");
  }
  if (resources.placement_fd >= 0 && plainroot_toolkit_window_set_first_frame_callback_v1(
          resources.window, [](void* data, plainroot_toolkit_window*) {
            report_widget_surface_ready(*static_cast<int*>(data));
          }, &resources.placement_fd) != PLAINROOT_TOOLKIT_RESULT_OK)
    throw std::runtime_error("unable to observe widget surface readiness");
}

Bindings initial_state(const Widget& widget, Resources& resources) {
  if (widget.kind == Kind::clock) return clock_state(widget, resources, local_time(std::time(nullptr)));
  if (widget.kind == Kind::player) return {};
  return weather_bindings(widget, std::nullopt);
}

struct ClockWindow {
  Resources resources;
  Widget widget;
  Bounds bounds;
  std::uint64_t output_id = 0;
  Bindings bindings;
};

class ClockWindows {
 public:
  ClockWindows(plainroot_toolkit_application* app, int channel, std::vector<Widget> layout)
      : app_(app), channel_(channel), layout_(std::move(layout)) {}
  ~ClockWindows() { if (retire_source_ != 0) g_source_remove(retire_source_); }

  void start(ClockWatch& timer) {
    timer_ = &timer;
    reconcile();
    if (channel_ >= 0) layout_watch_.attach(channel_, layout_ready, this);
    if (plainroot_toolkit_application_set_outputs_changed_callback_v1(app_,
            [](void* data, plainroot_toolkit_application*) {
              static_cast<ClockWindows*>(data)->reconcile();
            }, this) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to watch clock outputs");
  }

  bool refresh(const std::tm& local) {
    const int minute = local.tm_hour * 60 + local.tm_min;
    bool tick_seconds = false;
    for (auto& [id, entry] : windows_) {
      (void)id;
      const bool seconds = entry->widget.clock_appearance && entry->widget.clock_appearance->seconds;
      tick_seconds |= seconds;
      if (!seconds && minute == last_minute_) continue;
      update_bindings(entry->resources, entry->bindings, clock_state(entry->widget, entry->resources, local));
    }
    last_minute_ = minute;
    return tick_seconds;
  }

 private:
  void reconcile() {
    for (auto it = windows_.begin(); it != windows_.end();) {
      const auto next = std::ranges::find_if(layout_, [&](const Widget& widget) {
        return widget.kind == Kind::clock && widget.id == it->first;
      });
      const auto output = next == layout_.end() ? plainroot_toolkit_output_v1{} : output_for(app_, *next);
      if (!output.struct_size || output.output_id != it->second->output_id ||
          next->widget_script != it->second->widget.widget_script) {
        retire(std::move(it->second));
        it = windows_.erase(it);
      } else {
        ++it;
      }
    }
    const auto local = local_time(std::time(nullptr));
    for (const auto& widget : layout_) {
      if (widget.kind != Kind::clock) continue;
      const auto output = output_for(app_, widget);
      if (!output.struct_size) continue;
      const auto bounds = resolve_bounds(widget, output.width_logical, output.height_logical);
      if (const auto found = windows_.find(widget.id); found != windows_.end()) {
        auto& entry = *found->second;
        (void)set_widget_bounds(entry.resources, entry.bounds, bounds);
        const bool appearance_changed = widget.clock_appearance != entry.widget.clock_appearance;
        if (appearance_changed && widget.clock_appearance) {
          set_clock_appearance(entry.resources, *widget.clock_appearance);
          plainroot_toolkit_window_request_redraw(entry.resources.window);
        }
        if (appearance_changed || widget.time_format != entry.widget.time_format ||
            widget.service_script != entry.widget.service_script)
          update_bindings(entry.resources, entry.bindings, clock_state(widget, entry.resources, local));
        entry.widget = widget;
        continue;
      }
      auto& fonts = widget.clock_appearance ? digital_fonts_ : fonts_;
      if (!fonts) fonts = resolve_widget_fonts(&widget);
      auto entry = std::make_unique<ClockWindow>();
      entry->widget = widget;
      entry->output_id = output.output_id;
      entry->bounds = bounds;
      entry->resources.app = app_;
      entry->resources.placement_fd = channel_;
      build_view(widget, entry->resources, fonts.get());
      entry->bindings = clock_state(widget, entry->resources, local);
      apply(entry->resources.view, entry->bindings);
      create_surface(widget, entry->resources, output, bounds);
      windows_.emplace(widget.id, std::move(entry));
    }
    if (windows_.empty()) {
      fonts_.reset();
      digital_fonts_.reset();
    }
    if (timer_->timer_fd >= 0) timer_->refresh();
  }

  void retire(std::unique_ptr<ClockWindow> entry) {
    if (plainroot_toolkit_window_destroy(entry->resources.window) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to retire clock window");
    entry->resources.window = nullptr;
    // Toolkit can defer window destruction until this event dispatch ends.
    // Keep the view and its context alive through that destruction.
    retired_.push_back(std::move(entry));
    if (retire_source_ == 0)
      retire_source_ = g_idle_add_full(G_PRIORITY_DEFAULT, [](void* data) -> gboolean {
        auto& clocks = *static_cast<ClockWindows*>(data);
        clocks.retired_.clear();
#if defined(__GLIBC__)
        // Return the free pages left in this long-lived worker by renderer teardown.
        (void)malloc_trim(0);
#endif
        clocks.retire_source_ = 0;
        return G_SOURCE_REMOVE;
      }, this, nullptr);
  }

  static gboolean layout_ready(int fd, GIOCondition flags, void* data) noexcept {
    auto& clocks = *static_cast<ClockWindows*>(data);
    if (flags & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) {
      plainroot_toolkit_application_quit(clocks.app_);
      return G_SOURCE_REMOVE;
    }
    try {
      if (const auto config = receive_clock_layout(fd)) {
        clocks.layout_ = load_config(*config);
        clocks.reconcile();
      }
    } catch (const std::exception& error) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
      plainroot_toolkit_application_quit(clocks.app_);
      return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
  }

  plainroot_toolkit_application* app_;
  int channel_;
  std::vector<Widget> layout_;
  Fonts digital_fonts_{nullptr, plainroot_toolkit_font_set_destroy};
  Fonts fonts_{nullptr, plainroot_toolkit_font_set_destroy};
  std::map<std::string, std::unique_ptr<ClockWindow>> windows_;
  std::vector<std::unique_ptr<ClockWindow>> retired_;
  ClockWatch* timer_{};
  int last_minute_ = -1;
  Watch layout_watch_;
  guint retire_source_ = 0;
};
}

void initialize_locale() {
  plainroot_i18n_options_v1 options{};
  options.struct_size = sizeof(options);
  Error error{};
  if (plainroot_i18n_initialize_v1(&options, error.data(), error.size()) != PLAINROOT_I18N_RESULT_OK ||
      plainroot_i18n_bind_domain_v1(domain, nullptr, error.data(), error.size()) != PLAINROOT_I18N_RESULT_OK)
    throw std::runtime_error(error.data());
}

void check_widget(const Widget& widget) {
  if (widget.kind == Kind::visualizer) return;
  Resources resources;
  build_view(widget, resources);
  const auto configured = resolve_bounds(widget, 1366, 768);
  const auto minimum = minimum_bounds(widget);
  std::vector<Bounds> sizes{configured, minimum};
  if (widget.kind == Kind::weather)
    sizes.insert(sizes.end(), {{0, 0, 240, 120}, {0, 0, 320, 240}, {0, 0, 480, 200}, {0, 0, 480, 360}});
  if (widget.kind == Kind::player)
    sizes.insert(sizes.end(), {{0, 0, 240, 56}, {0, 0, 320, 72}, {0, 0, 480, 136}, {0, 0, 640, 240}, {0, 0, 240, 320}});
  const auto check_layout = [&](const Bindings& bindings) {
    if (resources.view) apply(resources.view, bindings);
    for (const auto geometry : sizes) {
      if (resources.player) resources.player->resize(geometry.width, geometry.height);
      const plainroot_ui_rect_v1 bounds{sizeof(plainroot_ui_rect_v1), 0, 0,
                                      static_cast<float>(geometry.width), static_cast<float>(geometry.height)};
      if (plainroot_ui_context_layout_v1(resources.context, &bounds) != PLAINROOT_UI_RESULT_OK)
        throw std::runtime_error("widget content does not fit its configured bounds: " + widget.id);
    }
  };
  check_layout(initial_state(widget, resources));
  if (widget.kind == Kind::weather) {
    constexpr std::string_view sample = R"({
      "current": {"temperature_2m": 17, "weather_code": 95},
      "daily": {
        "temperature_2m_min": [11, 10],
        "temperature_2m_max": [18, 21],
        "precipitation_probability_max": [100, 90]
      }
    })";
    const auto forecast = weather_input(widget, decode_forecast(sample, true));
    if (!forecast.contains("temperature")) throw std::runtime_error("unable to read sample forecast");
    check_layout(evaluate_service(widget.service_script, forecast));
  }
}

int run_widget(const Widget& widget, int placement_fd) {
  if (widget.kind == Kind::visualizer) throw std::runtime_error("visualizer requires its overlay worker");
  auto application = create_application();
  Resources resources;
  resources.app = application.get();
  build_view(widget, resources);
  auto initial = initial_state(widget, resources);
  if (resources.view) apply(resources.view, initial);

  const auto output = output_for(resources.app, widget);
  if (!output.struct_size) throw std::runtime_error("widget output is unavailable: " + widget.output);
  const auto bounds = resolve_bounds(widget, output.width_logical, output.height_logical);
  resources.placement_fd = placement_fd;
  create_surface(widget, resources, output, bounds);
  Error error{};
  PlacementWatch placement{resources, widget, static_cast<int>(output.width_logical),
                           static_cast<int>(output.height_logical), bounds,
                           widget.kind == Kind::weather ? initial : Bindings{}, {}, {}};
  Geocoding geocoding;
  if (widget.kind == Kind::weather) {
    geocoding.resolve(widget, [&placement](const WeatherPlace& place) {
      try {
        placement.widget.location = place.label;
        placement.refresh_weather();
      } catch (const std::exception& error) {
        std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
        plainroot_toolkit_application_quit(placement.resources.app);
      }
    });
  }
  if (placement_fd >= 0)
    placement.channel.attach(placement_fd, PlacementWatch::ready, &placement);
  ClockWatch clock{resources.app, [&](const auto& local) {
    update_bindings(resources, initial, clock_state(widget, resources, local));
    return widget.clock_appearance && widget.clock_appearance->seconds;
  }, -1, -1, {}, {}};
  std::jthread updates;
  if (widget.kind == Kind::clock) clock.start();
  else if (widget.kind == Kind::weather && placement_fd < 0)
    updates = std::jthread([&](std::stop_token stop) { run_weather_updates(placement, widget, stop); });
  const auto result = plainroot_toolkit_application_run_v1(resources.app, error.data(), error.size());
  if (result != PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
  return 0;
}

int run_clock_widgets(const std::vector<Widget>& widgets, int placement_fd) {
  auto application = create_application(PLAINROOT_TOOLKIT_APPLICATION_KEEP_ALIVE);
  ClockWindows clocks(application.get(), placement_fd, widgets);
  ClockWatch timer{application.get(), [&clocks](const auto& local) { return clocks.refresh(local); },
                   -1, -1, {}, {}};
  clocks.start(timer);
  timer.start();
  Error error{};
  const auto result = plainroot_toolkit_application_run_v1(application.get(), error.data(), error.size());
  if (result != PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
  return 0;
}
}
