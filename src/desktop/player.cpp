#include "player.hpp"

#include "localization.hpp"
#include "widget_texture.hpp"

#include <plainroot/plugins/detail/media_artwork.hpp>
#include <plainroot/ui/style.h>

#include <glib-unix.h>
#include <sys/eventfd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>

namespace plainroot::plugins::desktop {
namespace {
using media::MediaAction;
using render::Canvas2D;
using render::Color;

constexpr std::array actions{MediaAction::previous, MediaAction::playback, MediaAction::next,
    MediaAction::stop, MediaAction::shuffle, MediaAction::repeat, MediaAction::mute};
constexpr std::array icon_names{"previous", "play", "next", "stop", "shuffle", "repeat",
                                "volume", "pause", "repeat-one", "mute"};

const char* action_label(MediaAction action, const media::MediaState* state) {
  switch (action) {
    case MediaAction::previous: return tr("Previous");
    case MediaAction::playback: return state && state->playing ? tr("Pause") : tr("Play");
    case MediaAction::next: return tr("Next");
    case MediaAction::stop: return tr("Stop");
    case MediaAction::shuffle: return state && state->shuffle.value_or(false) ? tr("Turn shuffle off") : tr("Shuffle");
    case MediaAction::repeat:
      if (state && state->loop == "Track") return tr("Turn repeat off");
      if (state && state->loop == "Playlist") return tr("Repeat track");
      return tr("Repeat");
    case MediaAction::mute: return state && state->volume == 0 ? tr("Unmute") : tr("Mute");
  }
  return "";
}

void add(plainroot_ui_widget* parent, plainroot_ui_widget* child) {
  if (!child || plainroot_ui_widget_add_child_v1(parent, child) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to build the Player view");
}
void text(plainroot_ui_widget* label, std::string_view value) {
  (void)plainroot_ui_widget_set_text_v1(label, value.data(), value.size());
}
void name(plainroot_ui_widget* widget, std::string_view value) {
  (void)plainroot_ui_widget_set_accessible_name_v1(widget, value.data(), value.size());
}
void show(plainroot_ui_widget* widget, bool visible) {
  (void)plainroot_ui_widget_set_visible_v1(widget, visible);
}
Color color(const plainroot_ui_theme_v1& theme, unsigned role) {
  const auto* c = theme.colors[role];
  return {c[0], c[1], c[2], c[3]};
}
Color color(plainroot_ui_context* context, uint32_t role) {
  float rgba[4]{};
  (void)plainroot_ui_context_theme_color_v5(context, role, rgba);
  return {rgba[0], rgba[1], rgba[2], rgba[3]};
}
Color rgb(const std::string& value) {
  const auto packed = std::stoul(value.substr(1), nullptr, 16);
  return {((packed >> 16) & 255) / 255.0F, ((packed >> 8) & 255) / 255.0F,
          (packed & 255) / 255.0F, 1};
}
double luminance(Color c) {
  const auto linear = [](double channel) {
    return channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
  };
  return .2126 * linear(c.red) + .7152 * linear(c.green) + .0722 * linear(c.blue);
}
double contrast(Color first, Color second) {
  const auto [low, high] = std::minmax({luminance(first), luminance(second)});
  return (high + .05) / (low + .05);
}
Color mix(Color base, Color tint, float weight) {
  return {std::lerp(base.red, tint.red, weight), std::lerp(base.green, tint.green, weight),
          std::lerp(base.blue, tint.blue, weight), 1};
}

// A uniform tint or an image blended over a surface must keep the full range
// of background luminances on the readable side of each foreground color.
float background_weight(Color base, const std::array<Color, 2>& extrema,
                        const plainroot_ui_theme_v1& theme, float maximum) {
  const auto readable = [&](float weight) {
    const double low = luminance(mix(base, extrema[0], weight));
    const double high = luminance(mix(base, extrema[1], weight));
    for (unsigned role : {PLAINROOT_UI_COLOR_TEXT_PRIMARY, PLAINROOT_UI_COLOR_TEXT_SECONDARY}) {
      const auto foreground = color(theme, role);
      const double ink = luminance(foreground);
      const double target = std::min(4.5, contrast(base, foreground));
      const double nearest = std::clamp(ink, low, high);
      const auto [darker, lighter] = std::minmax(ink, nearest);
      if ((lighter + .05) / (darker + .05) < target) return false;
    }
    return true;
  };
  if (readable(maximum)) return maximum;
  float lower = 0, upper = maximum;
  for (int iteration = 0; iteration < 8; ++iteration) {
    const float weight = (lower + upper) / 2;
    if (readable(weight)) lower = weight;
    else upper = weight;
  }
  return lower;
}

bool upload(plainroot_toolkit_window* window, plainroot_render_image_id& texture,
            const plainroot_toolkit_image_data_v1& data) {
  const auto result = texture == 0
      ? plainroot_toolkit_window_create_image_v1(window, &data, &texture, nullptr, 0)
      : plainroot_toolkit_window_update_image_v1(window, texture, &data, nullptr, 0);
  return result == PLAINROOT_TOOLKIT_RESULT_OK;
}
std::string duration(int64_t micros) {
  const auto number = [](int64_t value, unsigned digits) {
    char buffer[64]{};
    size_t size{};
    (void)plainroot_i18n_format_number_for_tag_v1(nullptr, value, digits, 0, 0, 0,
                                                  buffer, sizeof(buffer), &size);
    return std::string(buffer, size);
  };
  const auto seconds = micros / 1'000'000;
  if (seconds >= 3600)
    return number(seconds/3600, 1) + ":" + number(seconds/60%60, 2) + ":" + number(seconds%60, 2);
  return number(seconds/60, 1) + ":" + number(seconds%60, 2);
}
}  // namespace

Player::Player(const Widget& widget)
    : options_(widget.player), visualizer_options_(widget.visualizer),
      package_(widget.package),
      media_([](void* data) { static_cast<Player*>(data)->sync(); }, this, true) {
  if (options_.background == PlayerBackground::solid && !options_.background_color.empty())
    solid_color_ = rgb(options_.background_color);
}

Player::~Player() {
  if (foreground_idle_) g_source_remove(foreground_idle_);
  if (position_timer_) g_source_remove(position_timer_);
  if (seek_timer_) g_source_remove(seek_timer_);
  if (activity_) g_source_remove(activity_);
  if (artwork_cancel_) g_cancellable_cancel(artwork_cancel_);
  g_clear_object(&artwork_cancel_);
  plainroot_sound_visualizer_destroy(spectrum_view_);
}

void Player::attach(plainroot_ui_context* context, plainroot_ui_widget* panel) {
  context_ = context;
  if (solid_color_) apply_solid_foreground(solid_foreground_role());
  auto* padding = plainroot_ui_padding_create_v1(context, 4, 3, 4, 3, 1);
  auto* column = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_VERTICAL, 2, 1);
  header_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_HORIZONTAL, 4, 0);
  vertical_controls_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_HORIZONTAL, 0, 0);
  metadata_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
  transport_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_HORIZONTAL, 0, 0);
  seek_row_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_HORIZONTAL, 4, 0);
  extra_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_HORIZONTAL, 1, 0);
  art_ = plainroot_ui_image_create_v2(context, 0, 1, 1, 52, 52, PLAINROOT_UI_IMAGE_FIT_COVER, nullptr, 0, true, 0);
  large_art_ = plainroot_ui_image_create_v2(context, 0, 1, 1, 112, 112, PLAINROOT_UI_IMAGE_FIT_CONTAIN,
                                            nullptr, 0, true, 0);
  const auto label = [&](unsigned typography, unsigned role) {
    auto* item = plainroot_ui_label_create_v1(context, "", 0, role, 0);
    (void)plainroot_ui_label_set_typography_v1(item, typography);
    return item;
  };
  title_ = label(PLAINROOT_UI_LABEL_TITLE_MEDIUM, PLAINROOT_UI_COLOR_ON_SURFACE_V3);
  artist_ = label(PLAINROOT_UI_LABEL_BODY_SMALL, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  status_ = label(PLAINROOT_UI_LABEL_BODY_SMALL, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  elapsed_ = label(PLAINROOT_UI_LABEL_BODY_SMALL, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  auto* separator = label(PLAINROOT_UI_LABEL_BODY_SMALL, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  total_ = label(PLAINROOT_UI_LABEL_BODY_SMALL, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3);
  add(panel, padding);
  add(padding, column);
  add(column, large_art_);
  add(column, header_);
  add(header_, art_);
  add(header_, metadata_);
  add(metadata_, title_);
  add(metadata_, artist_);
  add(metadata_, status_);
  if (options_.visualizer == 1) {
    visualizer_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
    add(header_, visualizer_);
  }
  add(header_, transport_);
  add(column, vertical_controls_);
  show(vertical_controls_, false);
  add(column, seek_row_);
  add(column, extra_);
  if (options_.visualizer > 1) {
    visualizer_ = plainroot_ui_box_create_v1(context, PLAINROOT_UI_AXIS_VERTICAL, 0, 1);
    add(column, visualizer_);
  }
  name(panel, tr("Player"));

  for (size_t i = 0; i < controls_.size(); ++i) {
    auto& control = controls_[i];
    control = {this, actions[i], nullptr};
    control.widget = plainroot_ui_button_create_v1(context, "", 0, 0, [](void* data, plainroot_ui_widget*) {
      auto& button = *static_cast<Control*>(data);
      if (const auto& state = button.player->media_.state())
        button.player->media_.activate(state->key, button.action);
    }, &control);
    add(i < 3 ? transport_ : extra_, control.widget);
    (void)plainroot_ui_widget_set_minimum_size_v1(control.widget, 40, 40);
    (void)plainroot_ui_button_set_style_v1(control.widget, PLAINROOT_UI_BUTTON_STYLE_TEXT);
    (void)plainroot_ui_widget_set_render_callback_v1(control.widget, [](void* data,
        const plainroot_ui_rect_v1* bounds, const plainroot_ui_theme_v1* theme,
        plainroot_render_command_list_v2* commands) {
      const auto& button = *static_cast<Control*>(data);
      return button.player->paint_control(button, *bounds, *theme, commands);
    }, &control);
  }

  const std::string_view seek_name = tr("Seek");
  seek_ = plainroot_ui_slider_create_v1(context, "", 0, 0, 1, .01, 0, 1,
      [](void* data, plainroot_ui_widget* slider) {
        double value{};
        if (plainroot_ui_slider_get_value_v1(slider, &value) == PLAINROOT_UI_RESULT_OK)
          static_cast<Player*>(data)->set_seek(value);
      }, this);
  add(seek_row_, seek_);
  name(seek_, seek_name);
  add(seek_row_, elapsed_);
  add(seek_row_, separator);
  add(seek_row_, total_);
  text(separator, "/");
  (void)plainroot_ui_widget_set_text_direction_v1(seek_row_, PLAINROOT_UI_TEXT_LTR);
  const std::string_view volume_name = tr("Volume");
  volume_ = plainroot_ui_slider_create_v1(context, "", 0, 0, 1, .05, 0, 1,
      [](void* data, plainroot_ui_widget* slider) {
        auto& self = *static_cast<Player*>(data);
        double value{};
        if (!self.updating_ && self.media_.state() &&
            plainroot_ui_slider_get_value_v1(slider, &value) == PLAINROOT_UI_RESULT_OK)
          self.media_.set_volume(self.media_.state()->key, value);
      }, this);
  add(extra_, volume_);
  name(volume_, volume_name);
  const std::string_view source_name = tr("Media source");
  source_ = plainroot_ui_button_create_v1(context, "", 0, 0,
      [](void* data, plainroot_ui_widget*) {
        auto& self = *static_cast<Player*>(data);
        (void)plainroot_ui_menu_set_open_v1(self.source_menu_, 1);
        self.redraw();
      }, this);
  add(column, source_);
  (void)plainroot_ui_button_set_style_v1(source_, PLAINROOT_UI_BUTTON_STYLE_OUTLINED);
  (void)plainroot_ui_button_set_text_alignment_v1(source_, PLAINROOT_UI_ALIGN_START);
  source_menu_ = plainroot_ui_menu_create_v1(context, source_, 0);
  if (!source_menu_) throw std::runtime_error("unable to build the media source menu");
  (void)plainroot_ui_menu_set_max_height_v1(source_menu_, 220);
  name(source_, source_name);
  (void)plainroot_ui_widget_set_render_callback_v1(panel, [](void* data, const plainroot_ui_rect_v1* bounds,
      const plainroot_ui_theme_v1* theme, plainroot_render_command_list_v2* commands) {
    return static_cast<Player*>(data)->paint_background(*bounds, *theme, commands);
  }, this);
  if (visualizer_) {
    const auto source = visualizer_options_.source;
    const std::string_view scope = !source || source->kind == 0 ? tr("Sound visualizer · Default output mix") :
         source->kind == 1 ? tr("Sound visualizer · Audio input") : tr("Sound visualizer · Selected output mix");
    name(visualizer_, scope);
    (void)plainroot_ui_widget_set_tooltip_v1(visualizer_, scope.data(), scope.size());
    (void)plainroot_ui_widget_set_render_callback_v1(visualizer_, [](void* data, const plainroot_ui_rect_v1* bounds,
        const plainroot_ui_theme_v1* theme, plainroot_render_command_list_v2* commands) {
      return static_cast<Player*>(data)->paint_visualizer(*bounds, *theme, commands);
    }, this);
  }
  sync();
}

void Player::ready(plainroot_toolkit_window* window) {
  window_ = window;
  for (size_t i = 0; i < icons_.size(); ++i)
    upload_widget_texture(window_, package_ / "icons/symbolic" /
                          (std::string(icon_names[i]) + ".svg"), icons_[i], 64, 64);
  upload_widget_texture(window_, package_ / "placeholders/album.svg", placeholder_, 144, 144);
  (void)plainroot_ui_image_set_resource_v1(art_, placeholder_, 144, 144);
  (void)plainroot_ui_image_set_resource_v1(large_art_, placeholder_, 144, 144);
  if (visualizer_) {
    const auto view = visualizer_views.at(static_cast<size_t>(visualizer_options_.view));
    const int minimum_bars = visualizer_options_.view == VisualizerView::spectrum_waves ? 2 : 1;
    const std::string bars = std::to_string(std::max(minimum_bars, visualizer_options_.bar_count));
    const std::string gain = std::to_string(visualizer_options_.gain.value_or(1.0));
    const std::string opacity = std::to_string(visualizer_options_.opacity_percent / 100.0);
    const std::string stroke = std::to_string(visualizer_options_.stroke_width.value_or(1.0));
    const std::array<plainroot_plugin_setting_v1, 5> settings{{
      {sizeof(plainroot_plugin_setting_v1), "view", view.data()},
      {sizeof(plainroot_plugin_setting_v1), "bar_count", bars.c_str()},
      {sizeof(plainroot_plugin_setting_v1), "gain", gain.c_str()},
      {sizeof(plainroot_plugin_setting_v1), "opacity", opacity.c_str()},
      {sizeof(plainroot_plugin_setting_v1), "stroke_width", stroke.c_str()}}};
    spectrum_view_ = plainroot_sound_visualizer_create(settings.data(), settings.size() - !visualizer_options_.stroke_width);
    (void)plainroot_toolkit_window_set_frame_ready_callback_v1(window,
        [](void* data, plainroot_toolkit_window*) {
          auto& self = *static_cast<Player*>(data);
          self.frame_allowed_ = true;
          self.visualizer_frame();
        }, this);
    visualizer_host_.struct_size = sizeof(visualizer_host_);
    visualizer_host_.user_data = this;
    visualizer_host_.get_canvas_theme = [](const plainroot_plugin_host_v1* host, plainroot_plugin_canvas_theme_v1* theme) {
      const auto& self = *static_cast<Player*>(host->user_data);
      for (size_t role = 0; role < PLAINROOT_PLUGIN_CANVAS_THEME_COLOR_COUNT; ++role)
        std::copy_n(self.render_theme_->colors[role], 4, theme->colors[role]);
      const auto tint = self.visualizer_options_.accent_color.empty() ? self.accent(*self.render_theme_) :
                        rgb(self.visualizer_options_.accent_color);
      auto* out = theme->colors[PLAINROOT_PLUGIN_CANVAS_THEME_ACCENT];
      out[0] = tint.red; out[1] = tint.green; out[2] = tint.blue; out[3] = tint.alpha;
      return 1;
    };
  }
  media_.start();
  position_timer_ = g_timeout_add(1000, [](void* data) -> gboolean {
    auto& self = *static_cast<Player*>(data);
    if (self.height_ >= 92 && !self.seek_timer_) self.media_.refresh_position();
    return G_SOURCE_CONTINUE;
  }, this);
  sync();
}

void Player::resize(int width, int height) {
  width_ = width;
  height_ = height;
  const bool stacked = width_ < 320 && height_ >= 192;
  if (stacked != stacked_) {
    auto* previous = stacked_ ? vertical_controls_ : header_;
    auto* next = stacked ? vertical_controls_ : header_;
    if (plainroot_ui_widget_remove_child_v1(previous, transport_) == PLAINROOT_UI_RESULT_OK &&
        plainroot_ui_widget_add_child_v1(next, transport_) == PLAINROOT_UI_RESULT_OK) stacked_ = stacked;
  }
  show(vertical_controls_, stacked_);
  (void)plainroot_ui_widget_set_flex_v1(header_, height_ < 92 ? 1 : 0);
  sync();
}

void Player::sync_sources() {
  const auto& sources = media_.sources();
  if (sources_ == sources) return;
  for (auto* row : source_rows_) (void)plainroot_ui_widget_destroy_subtree_v1(row);
  source_rows_.clear();
  sources_ = sources;
  if (selected_ && !sources_.contains(*selected_)) selected_.reset();
  const auto option = [&](std::string_view label, const std::optional<media::MediaPlayerKey>& key) {
    auto* row = plainroot_ui_menu_radio_item_create_v1(context_, label.data(), label.size(), selected_ == key,
        0, [](void* data, plainroot_ui_widget* clicked) {
          auto& self = *static_cast<Player*>(data);
          const auto found = std::ranges::find(self.source_rows_, clicked);
          if (found == self.source_rows_.end()) return;
          const auto index = found - self.source_rows_.begin();
          self.selected_ = index == 0 ? std::optional<media::MediaPlayerKey>{} :
                           std::next(self.sources_.begin(), index - 1)->first;
          self.media_.select(self.selected_);
          self.sync();
        }, this);
    if (row && plainroot_ui_widget_add_child_v1(source_menu_, row) == PLAINROOT_UI_RESULT_OK)
      source_rows_.push_back(row);
  };
  option(tr("Automatic"), {});
  for (const auto& [key, label] : sources_) option(label, key);
}

void Player::sync() {
  if (!source_) return;
  updating_ = true;
  sync_sources();
  const auto source_description = selected_ ? sources_.at(*selected_) : tr("Automatic");
  text(source_, source_description);
  const auto& state = media_.state();
  const bool compact = width_ < 240 || height_ < 60;
  const bool details = (width_ >= 300 && height_ >= 100) || stacked_;
  const bool portrait_art = state && stacked_ && width_ >= 220 && height_ >= 232;
  const bool advanced = (width_ >= 320 && height_ >= 208) ||
                        (stacked_ && width_ >= 200 && height_ >= (portrait_art ? 362 : 252));
  const bool has_art = !portrait_art && width_ >= 240 && (stacked_ || (width_ >= 320 && height_ >= 72));
  const bool has_sources = state && sources_.size() > 1 && height_ >= (stacked_ ? 320 : 272);
  const bool seeking = height_ >= (portrait_art ? 282 : 108) && state && state->duration > 0;
  show(art_, has_art);
  show(large_art_, portrait_art);
  show(metadata_, !compact || !state);
  show(artist_, details && state && !state->artist.empty());
  show(status_, details && state.has_value());
  show(extra_, advanced && state.has_value());
  if (!has_sources) (void)plainroot_ui_menu_set_open_v1(source_menu_, 0);
  show(source_, has_sources);
  show(seek_row_, seeking);
  (void)plainroot_ui_widget_set_enabled_v1(seek_, seeking && state->can_seek);
  if (state) {
    text(title_, state->title.empty() ? state->player : state->title);
    text(artist_, state->artist);
    const char* status = state->playing ? tr("Now playing") : state->paused ? tr("Paused") : tr("Stopped");
    if (state->failed) status = tr("Could not control playback.");
    else if (state->playing && state->duration <= 0) status = tr("Unknown duration");
    text(status_, status);
    if (seeking) {
      if (!seek_timer_) (void)plainroot_ui_slider_set_value_v1(
          seek_, static_cast<double>(state->position.value_or(0)) / state->duration);
      text(elapsed_, duration(state->position.value_or(0)));
      text(total_, duration(state->duration));
    }
    if (state->volume) (void)plainroot_ui_slider_set_value_v1(volume_, *state->volume);
  } else {
    text(title_, tr("No active player"));
  }
  show(volume_, advanced && width_ >= 320 && state && state->volume.has_value());
  for (size_t i = 0; i < controls_.size(); ++i) {
    auto& button = controls_[i];
    const bool available = state && (i == 0 ? state->can_previous : i == 1 ? state->can_playback :
        i == 2 ? state->can_next : i == 3 ? state->can_stop : i == 4 ? state->shuffle.has_value() :
        i == 5 ? !state->loop.empty() : state->volume.has_value());
    show(button.widget, available);
    const std::string_view label = action_label(button.action, state ? &*state : nullptr);
    name(button.widget, label);
    (void)plainroot_ui_widget_set_tooltip_v1(button.widget, label.data(), label.size());
  }
  updating_ = false;
  sync_artwork();
  const int header_height = details && state ? 64 : has_art ? 54 : 42;
  const int reserved = header_height + 8 + (portrait_art ? 114 : 0) + (stacked_ ? 42 : 0) +
      (seeking ? 68 : 0) + (advanced && state ? 68 : 0) + (has_sources ? 56 : 0);
  const int available = std::max(0, height_ - reserved);
  const int requested_height = options_.visualizer_height ? options_.visualizer_height : 42;
  if (visualizer_)
    (void)plainroot_ui_widget_set_minimum_size_v1(visualizer_, 0,
        options_.visualizer == 1 ? 26 : std::min(available, requested_height));
  sync_visualizer(visualizer_ && state && state->playing &&
                  (options_.visualizer == 1 ? width_ >= 390 : available >= 24));
  redraw();
}

void Player::set_seek(double fraction) {
  if (updating_ || !media_.state() || !media_.state()->can_seek) return;
  seek_track_ = media_.state()->track_id;
  seek_player_ = media_.state()->key;
  if (seek_timer_) g_source_remove(seek_timer_);
  text(elapsed_, duration(static_cast<int64_t>(fraction * media_.state()->duration)));
  seek_timer_ = g_timeout_add(140, [](void* data) -> gboolean {
    auto& self = *static_cast<Player*>(data);
    self.seek_timer_ = 0;
    const auto& state = self.media_.state();
    double fraction{};
    if (state && state->key == self.seek_player_ && state->track_id == self.seek_track_ &&
        plainroot_ui_slider_get_value_v1(self.seek_, &fraction) ==
        PLAINROOT_UI_RESULT_OK)
      self.media_.seek(state->key, static_cast<int64_t>(fraction * state->duration));
    return G_SOURCE_REMOVE;
  }, this);
}

void Player::sync_artwork() {
  if (!window_) return;
  const auto& state = media_.state();
  const auto uri = state ? state->artwork_uri : "";
  if (uri == artwork_uri_) return;
  if (artwork_cancel_) g_cancellable_cancel(artwork_cancel_);
  g_clear_object(&artwork_cancel_);
  artwork_uri_ = uri;
  artwork_color_.reset();
  blurred_ready_ = false;
  (void)plainroot_ui_image_set_resource_v1(art_, placeholder_, 144, 144);
  (void)plainroot_ui_image_set_resource_v1(large_art_, placeholder_, 144, 144);
  if (uri.empty()) return;
  artwork_cancel_ = g_cancellable_new();
  media::load_media_artwork(uri.c_str(), artwork_cancel_, [](GObject*, GAsyncResult* result, void* data) {
    auto* task = G_TASK(result);
    if (g_cancellable_is_cancelled(g_task_get_cancellable(task))) return;
    auto& self = *static_cast<Player*>(data);
    std::unique_ptr<plainroot_image, decltype(&plainroot_image_destroy)> image(
        static_cast<plainroot_image*>(g_task_propagate_pointer(task, nullptr)), plainroot_image_destroy);
    plainroot_image_data_v1 pixels{};
    pixels.struct_size = sizeof(pixels);
    if (!image || plainroot_image_get_data_v1(image.get(), &pixels) != PLAINROOT_IMAGE_RESULT_OK) return;
    const plainroot_toolkit_image_data_v1 original{sizeof(original), pixels.width, pixels.height,
        pixels.row_stride, pixels.rgba, pixels.byte_count};
    if (!upload(self.window_, self.artwork_, original)) return;
    (void)plainroot_ui_image_set_resource_v1(self.art_, self.artwork_, pixels.width, pixels.height);
    (void)plainroot_ui_image_set_resource_v1(self.large_art_, self.artwork_, pixels.width, pixels.height);

    if (self.options_.background != PlayerBackground::blurred_artwork &&
        self.options_.background != PlayerBackground::artwork_accent) {
      self.redraw();
      return;
    }

    // Average small tiles before scaling up through the renderer's linear sampler.
    std::array<uint8_t, 8 * 8 * 4> softened{};
    std::array<unsigned, 3> total{}, minimum{255, 255, 255}, maximum{};
    unsigned total_count = 0;
    for (unsigned y = 0; y < 8; ++y) for (unsigned x = 0; x < 8; ++x) {
      std::array<unsigned, 3> sum{};
      unsigned count = 0;
      for (unsigned sample_y = 0; sample_y < 4; ++sample_y)
        for (unsigned sample_x = 0; sample_x < 4; ++sample_x) {
          const auto row = (y*4+sample_y)*pixels.height/32;
          const auto col = (x*4+sample_x)*pixels.width/32;
          const auto* sample = pixels.rgba + row*pixels.row_stride + col*4;
          if (sample[3] < 128) continue;
          for (size_t c = 0; c < sum.size(); ++c) sum[c] += sample[c];
          ++count;
        }
      auto* texel = softened.data() + (y*8+x)*4;
      if (!count) continue;
      for (size_t c = 0; c < sum.size(); ++c) {
        const unsigned component = sum[c] / count;
        texel[c] = component;
        total[c] += sum[c];
        minimum[c] = std::min(minimum[c], component);
        maximum[c] = std::max(maximum[c], component);
      }
      total_count += count;
      texel[3] = 255;
    }
    if (total_count) {
      const auto normalized = [](const auto& channels, float scale) {
        return Color{channels[0]/scale, channels[1]/scale, channels[2]/scale, 1};
      };
      self.artwork_color_ = normalized(total, total_count * 255.0F);
      self.artwork_extrema_ = {normalized(minimum, 255), normalized(maximum, 255)};
      const plainroot_toolkit_image_data_v1 backdrop{sizeof(backdrop), 8, 8, 32, softened.data(), softened.size()};
      if (self.options_.background == PlayerBackground::blurred_artwork)
        self.blurred_ready_ = upload(self.window_, self.blurred_, backdrop);
    }
    self.redraw();
  }, this);
}

uint32_t Player::solid_foreground_role() const {
  constexpr std::array roles{PLAINROOT_UI_COLOR_ON_SURFACE_V3, PLAINROOT_UI_COLOR_SCRIM_V3,
                             PLAINROOT_UI_COLOR_PRIMARY_FIXED_V3, PLAINROOT_UI_COLOR_INVERSE_ON_SURFACE_V3};
  uint32_t best = roles.front();
  double best_contrast = 0;
  for (const auto role : roles) {
    const double ratio = contrast(*solid_color_, color(context_, role));
    if (ratio >= 4.5) return role;
    if (ratio > best_contrast) {
      best_contrast = ratio;
      best = role;
    }
  }
  return best;
}

void Player::apply_solid_foreground(uint32_t role) {
  plainroot_ui_style_rule_v1 rule{};
  rule.struct_size = sizeof(rule);
  rule.widget_role = PLAINROOT_UI_WIDGET_LABEL;
  rule.declarations = {sizeof(rule.declarations), PLAINROOT_UI_STYLE_TEXT_COLOR_ROLE, role, 0};
  if (plainroot_ui_context_set_style_rules_v1(context_, &rule, 1) == PLAINROOT_UI_RESULT_OK) {
    solid_foreground_ = role;
    redraw();
  }
}

Color Player::background_color(const plainroot_ui_theme_v1& theme) const {
  const auto surface = color(theme, PLAINROOT_UI_COLOR_CANVAS);
  switch (options_.background) {
    case PlayerBackground::solid:
      return solid_color_.value_or(color(context_, PLAINROOT_UI_COLOR_SURFACE_CONTAINER_HIGH_V3));
    case PlayerBackground::blurred_artwork:
      if (blurred_ready_) return surface;
      break;
    case PlayerBackground::artwork_accent:
      break;
    default:
      return surface;
  }
  // Keep distinct theme surfaces when a player has no usable cover art.
  const bool cover_accent = options_.background == PlayerBackground::artwork_accent;
  const auto tint = cover_accent ? artwork_color_.value_or(color(context_, PLAINROOT_UI_COLOR_PRIMARY_CONTAINER_V3))
                                 : color(context_, PLAINROOT_UI_COLOR_SECONDARY_CONTAINER_V3);
  return mix(surface, tint, background_weight(surface, {tint, tint}, theme, cover_accent && artwork_color_ ? .66F : 1));
}

Color Player::accent(const plainroot_ui_theme_v1& theme) const {
  const auto surface = background_color(theme);
  const auto ink = color(context_, solid_foreground_.value_or(PLAINROOT_UI_COLOR_ON_SURFACE_V3));
  const auto primary = color(theme, PLAINROOT_UI_COLOR_ACCENT);
  if (options_.background == PlayerBackground::artwork_accent && artwork_color_ &&
      contrast(*artwork_color_, surface) >= 3.0) return *artwork_color_;
  return contrast(primary, surface) >= 3.0 ? primary : ink;
}

int Player::paint_background(const plainroot_ui_rect_v1& bounds, const plainroot_ui_theme_v1& theme,
                             plainroot_render_command_list_v2* commands) {
  if (options_.background == PlayerBackground::transparent) return 1;
  if (solid_color_ && !foreground_idle_ && solid_foreground_ != solid_foreground_role()) {
    // Theme changes can affect the available foreground roles. Update the
    // stylesheet after the current render callback has finished.
    foreground_idle_ = g_idle_add([](void* data) -> gboolean {
      auto& player = *static_cast<Player*>(data);
      player.foreground_idle_ = 0;
      player.apply_solid_foreground(player.solid_foreground_role());
      return G_SOURCE_REMOVE;
    }, this);
  }
  const render::Rect area{bounds.x, bounds.y, bounds.width, bounds.height};
  Canvas2D canvas(commands, area);
  const auto surface = background_color(theme);
  canvas.fill_rect(area, surface, blurred_ready_ ? 0 : theme.control_radius);
  if (blurred_ready_) {
    const float weight = background_weight(surface, artwork_extrema_, theme, .8F);
    canvas.draw_image(blurred_, area, {1, 1, 1, weight});
  }
  return canvas.finish();
}

int Player::paint_control(const Control& control, const plainroot_ui_rect_v1& bounds,
                          const plainroot_ui_theme_v1& theme, plainroot_render_command_list_v2* commands) {
  const auto& state = media_.state();
  auto index = static_cast<size_t>(&control - controls_.data());
  const bool shuffle = control.action == MediaAction::shuffle && state && state->shuffle.value_or(false);
  const bool repeat = control.action == MediaAction::repeat && state && state->loop != "None";
  if (control.action == MediaAction::playback && state && state->playing) index = 7;
  if (repeat && state->loop == "Track") index = 8;
  if (control.action == MediaAction::mute && state && state->volume == 0) index = 9;
  if (!icons_[index]) return 1;
  Canvas2D canvas(commands, {bounds.x,bounds.y,bounds.width,bounds.height});
  const auto tint = control.action == MediaAction::playback || shuffle || repeat
      ? accent(theme) : color(context_, solid_foreground_.value_or(PLAINROOT_UI_COLOR_ON_SURFACE_V3));
  canvas.draw_image(icons_[index], {bounds.x + (bounds.width-22)/2, bounds.y + (bounds.height-22)/2, 22, 22}, tint);
  return canvas.finish();
}

void Player::sync_visualizer(bool visible) {
  if (!visualizer_) return;
  show(visualizer_, visible && spectrum_view_);
  if (!visible || !spectrum_view_) {
    if (activity_) g_source_remove(std::exchange(activity_, 0));
    capture_.stop();
    audio_pending_ = false;
    return;
  }
  if (activity_) return;
  const bool waveform = visualizer_options_.view == VisualizerView::wave ||
                        visualizer_options_.view == VisualizerView::wave_line;
  std::string error;
  capture_.configure_spectrum(waveform ? 0 : options_.sample_count, 1, .35, 50, 10000, &error);
  if (const auto& source = visualizer_options_.source)
    capture_.configure_source(source->kind, source->node.c_str(), &error);
  if (!capture_.start(&error) || capture_.activity_fd() < 0) {
    capture_.stop();
    show(visualizer_, false);
    return;
  }
  activity_ = g_unix_fd_add(capture_.activity_fd(), G_IO_IN, [](int fd, GIOCondition, void* data) -> gboolean {
    eventfd_t activity;
    (void)eventfd_read(fd, &activity);
    auto& self = *static_cast<Player*>(data);
    self.audio_pending_ = true;
    self.visualizer_frame();
    return G_SOURCE_CONTINUE;
  }, this);
}

void Player::visualizer_frame() {
  if (!audio_pending_ || !frame_allowed_ || !motion_allowed_) return;
  audio_pending_ = false;
  frame_allowed_ = false;
  redraw();
}

int Player::paint_visualizer(const plainroot_ui_rect_v1& bounds, const plainroot_ui_theme_v1& theme,
                             plainroot_render_command_list_v2* commands) {
  motion_allowed_ = !theme.reduced_motion && theme.motion_scale > 0;
  if (!spectrum_view_ || !motion_allowed_) return 1;
  const auto snapshot = capture_.metadata();
  if (!snapshot.is_streaming || snapshot.is_silent || !capture_.read(audio_, true)) return 1;
  const plainroot_plugin_frame_v1 frame{sizeof(frame), snapshot.timestamp_ns, 0, audio_.spectrum.data(),
      static_cast<uint32_t>(audio_.spectrum.size()), audio_.spectrum_channels, audio_.waveform.data(),
      static_cast<uint32_t>(audio_.waveform.size())};
  const float width = options_.visualizer_width ? std::min(bounds.width, float(options_.visualizer_width)) : bounds.width;
  const float preferred_height = options_.visualizer_height ? options_.visualizer_height :
                                 options_.visualizer == 2 ? 42 : bounds.height;
  const float height = std::min(bounds.height, preferred_height);
  if (width <= 0 || height <= 0) return 1;
  render_theme_ = &theme;
  return plainroot_sound_visualizer_render(spectrum_view_, &frame, &visualizer_host_,
      bounds.x+(bounds.width-width)/2, bounds.y+(bounds.height-height)/2, width, height, commands);
}

void Player::redraw() {
  if (window_) plainroot_toolkit_window_request_redraw(window_);
}
}
