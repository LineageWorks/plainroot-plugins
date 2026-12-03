#include "audio/pipewire_capture.hpp"
#include "audio/visualizer_process_lock.hpp"
#include "desktop/config.hpp"
#include "desktop/placement_channel.hpp"
#include "desktop/service.hpp"
#include "graphics/vulkan_renderer.hpp"
#include "plugins/canvas_theme.hpp"
#include "plugins/plugin_loader.hpp"
#include "plugins/wayland_plugin_host.hpp"
#include "wayland/overlay_event_wait.hpp"
#include "wayland/overlay_surfaces.hpp"
#include "wayland/wayland_outputs.hpp"

#include <plainroot/audio/audio.h>
#include <plainroot/render/render.h>
#include <plainroot/settings/client.h>

#include <glib.h>
#include <wayland-client-core.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <sys/eventfd.h>
#include <string>
#include <unistd.h>
#include <tuple>
#include <utility>

extern "C" const plainroot_plugin_descriptor_v1* plainroot_plugin_query_v1();

namespace {

namespace desktop = plainroot::plugins::desktop;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

volatile std::sig_atomic_t stop_requested = 0;
volatile std::sig_atomic_t stop_notification_fd = -1;

void stop_handler(int) {
  const int saved_errno = errno;
  stop_requested = 1;
  if (stop_notification_fd >= 0) {
    const std::uint64_t value = 1;
    (void)write(stop_notification_fd, &value, sizeof(value));
  }
  errno = saved_errno;
}

class StopNotification {
 public:
  StopNotification() { stop_notification_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); }
  ~StopNotification() {
    const int fd = stop_notification_fd;
    stop_notification_fd = -1;
    if (fd >= 0) close(fd);
  }
};

struct SettingsNotifications {
  bool visualizer_changed = false;
  bool selection_changed = false;
};

struct VisualizerPreferences {
  plainroot_settings_visualizer_state_v1 state{};
  std::string output_name;
  std::string source_node_name;
  std::string accent_color;
  std::string default_output;
  std::string active_theme;
  std::string color_scheme;
};

void visualizer_state_changed(void* user_data, std::uint64_t) {
  auto* notifications = static_cast<SettingsNotifications*>(user_data);
  if (notifications != nullptr) notifications->visualizer_changed = true;
}

void selection_changed(void* user_data, plainroot_settings_key_v1 key,
                      const char*) {
  auto* notifications = static_cast<SettingsNotifications*>(user_data);
  if (notifications == nullptr) return;
  if (key == PLAINROOT_SETTINGS_KEY_ACTIVE_THEME ||
      key == PLAINROOT_SETTINGS_KEY_COLOR_SCHEME ||
      key == PLAINROOT_SETTINGS_KEY_DEFAULT_OUTPUT)
    notifications->selection_changed = true;
}

bool read_preferences(plainroot_settings_client* client,
                      VisualizerPreferences* preferences,
                      std::string* error) {
  if (client == nullptr || preferences == nullptr) {
    if (error != nullptr) *error = "settings client or output is null";
    return false;
  }
  std::array<char, 256> output_name{};
  std::array<char, 256> source_node_name{};
  std::array<char, 16> accent_color{};
  std::array<char, 512> message{};
  VisualizerPreferences result;
  result.state.struct_size = sizeof(result.state);
  if (plainroot_settings_client_get_visualizer_state_v1(
          client, &result.state, output_name.data(), output_name.size(),
          source_node_name.data(), source_node_name.size(),
          accent_color.data(), accent_color.size(), message.data(),
          message.size()) != PLAINROOT_SETTINGS_RESULT_OK) {
    if (error != nullptr) *error = message.data();
    return false;
  }
  result.output_name = output_name.data();
  result.source_node_name = source_node_name.data();
  result.accent_color = accent_color.data();
  std::array<char, 1024> active_theme{};
  std::array<char, 64> color_scheme{};
  std::array<char, 256> default_output{};
  message.fill('\0');
  if (plainroot_settings_client_get_selection_snapshot_v1(
          client, active_theme.data(), active_theme.size(),
          color_scheme.data(), color_scheme.size(), default_output.data(),
          default_output.size(), message.data(), message.size()) !=
      PLAINROOT_SETTINGS_RESULT_OK) {
    if (error != nullptr) *error = message.data();
    return false;
  }
  result.active_theme = active_theme.data();
  result.color_scheme = color_scheme.data();
  result.default_output = default_output.data();
  *preferences = std::move(result);
  return true;
}

bool parse_accent(const std::string& value, float* color) {
  if (color == nullptr || value.empty()) return false;
  if (value.size() != 7 || value[0] != '#') return false;
  for (std::size_t channel = 0; channel < 3; ++channel) {
    const auto digit = [](char character) -> int {
      if (character >= '0' && character <= '9') return character - '0';
      if (character >= 'a' && character <= 'f') return character - 'a' + 10;
      if (character >= 'A' && character <= 'F') return character - 'A' + 10;
      return -1;
    };
    const int high = digit(value[1 + channel * 2]);
    const int low = digit(value[2 + channel * 2]);
    if (high < 0 || low < 0) return false;
    color[channel] = static_cast<float>(high * 16 + low) / 255.0F;
  }
  return true;
}

const char* view_name(std::uint32_t view) {
  return view < desktop::visualizer_views.size() ? desktop::visualizer_views[view].data() : nullptr;
}

bool make_plugin_settings(const VisualizerPreferences& preferences,
                          std::map<std::string, std::string>* settings,
                          std::string* selected_output,
                          std::string* error) {
  if (settings == nullptr || selected_output == nullptr) return false;
  const char* view = view_name(preferences.state.view);
  if (view == nullptr) {
    if (error != nullptr) *error = "Settingsd selected an unsupported visualizer view";
    return false;
  }
  *selected_output = preferences.output_name.empty()
                        ? preferences.default_output
                        : preferences.output_name;
  if (selected_output->empty()) {
    if (error != nullptr)
      *error = "no output is selected for the audio visualizer";
    return false;
  }
  settings->clear();
  (*settings)["output"] = *selected_output;
  (*settings)["view"] = view;
  const auto bar_count = preferences.state.view == PLAINROOT_SETTINGS_VISUALIZER_VIEW_SPECTRUM_WAVES
      ? std::max(2U, preferences.state.bar_count) : preferences.state.bar_count;
  (*settings)["bar_count"] = std::to_string(bar_count);
  (*settings)["gain"] = std::to_string(preferences.state.gain);
  if (!preferences.accent_color.empty()) {
    float color[3]{};
    if (!parse_accent(preferences.accent_color, color)) {
      if (error != nullptr) *error = "Settingsd returned an invalid accent color";
      return false;
    }
    (*settings)["color_r"] = std::to_string(color[0]);
    (*settings)["color_g"] = std::to_string(color[1]);
    (*settings)["color_b"] = std::to_string(color[2]);
  }
  return true;
}

bool read_canvas_theme(plainroot_settings_client* client,
                       const VisualizerPreferences& preferences,
                       plainroot_plugin_canvas_theme_v1* theme) {
  if (client == nullptr || theme == nullptr) return false;
  std::string error;
  return plainroot::plugins::load_canvas_theme(
             preferences.active_theme, preferences.color_scheme, theme,
             &error) &&
         theme->struct_size >= sizeof(*theme);
}

void set_placement_settings(const desktop::Widget& widget, const plainroot::wayland::OutputInfo& output,
                            std::map<std::string, std::string>& settings) {
  const bool rotated = (output.transform & 1) != 0;
  const int scale = std::max(output.scale, 1);
  const int width = std::max(1, (rotated ? output.height : output.width) / scale);
  const int height = std::max(1, (rotated ? output.width : output.height) / scale);
  const auto bounds = desktop::resolve_bounds(widget, width, height);
  settings["width"] = std::to_string(bounds.width);
  settings["height"] = std::to_string(bounds.height);
  settings["x"] = std::to_string(bounds.x);
  settings["y"] = std::to_string(bounds.y);
}

class OverlayRuntime final {
 public:
  explicit OverlayRuntime(plainroot::audio::VisualizerProcessLock& lock,
                          bool debug)
      : surfaces_(outputs_), plugin_host_(surfaces_, lock), debug_(debug) {
    outputs_.set_debug(debug_);
  }

  bool initialize(plainroot_settings_client* settings_client,
                  const VisualizerPreferences& preferences,
                  const desktop::Widget* preset,
                  std::string* error) {
    if (!outputs_.initialize(error)) return false;
    target_output_ = preferences.output_name.empty()
                         ? preferences.default_output
                         : preferences.output_name;
    if (preset != nullptr && preset->output == "default") {
      const plainroot::wayland::OutputInfo* first = nullptr;
      for (const auto& [id, output] : outputs_.outputs()) {
        (void)id;
        if (output.ready && (!first ||
            std::tie(output.x, output.y, output.global_name) <
                std::tie(first->x, first->y, first->global_name)))
          first = &output;
      }
      target_output_ = first ? first->name : "";
    }
    if (target_output_.empty()) {
      waiting_for_output_ = true;
      output_revision_ = outputs_.revision();
      return true;
    }
    auto selected = preferences;
    selected.output_name = target_output_;
    if (!make_plugin_settings(selected, &plugin_settings_, &target_output_,
                              error)) {
      return false;
    }
    const auto output = std::find_if(
        outputs_.outputs().begin(), outputs_.outputs().end(),
        [this](const auto& entry) {
          return entry.second.name == target_output_ && entry.second.ready;
        });
    if (output == outputs_.outputs().end()) {
      waiting_for_output_ = true;
      output_revision_ = outputs_.revision();
      return true;
    }
    if (preset != nullptr) {
      if (preset->visualizer.view == desktop::VisualizerView::bars)
        plugin_settings_["view"] = preset->widget_script.string();
      if (preset->visualizer.stroke_width)
        plugin_settings_["stroke_width"] = std::to_string(*preset->visualizer.stroke_width);
      plugin_settings_["opacity"] = std::to_string(preset->visualizer.opacity_percent / 100.0);
      set_placement_settings(*preset, output->second, plugin_settings_);
    }
    const auto& view = plugin_settings_.at("view");
    uses_waveform_ = view == "wave" || view == "wave_line";

    plainroot_plugin_canvas_theme_v1 theme{};
    theme.struct_size = sizeof(theme);
    if (read_canvas_theme(settings_client, preferences, &theme))
      (void)plugin_host_.set_canvas_theme(theme);

    plugin_runtime_ = plainroot::plugins::PluginRuntime::prepare_builtin(
        plainroot_plugin_query_v1(), plugin_settings_, plugin_host_.api(),
        error);
    if (plugin_runtime_ == nullptr) return false;
    if (!surfaces_.sync_plugin_surfaces(error)) return false;

    capture_ = std::make_unique<plainroot::audio::PipeWireCapture>();
    capture_->set_debug(debug_);
    const auto spectrum_bins = uses_waveform_ ? 0u : plainroot::audio::PipeWireCapture::default_spectrum_bins;
    if (!capture_->configure_source(preferences.state.source_kind,
                                    preferences.source_node_name.c_str(), error) ||
        !capture_->configure_spectrum(spectrum_bins, 1, 0.35, 50, 10000, error))
      return false;
    capture_started_ = capture_->start(error);
    if (!capture_started_) {
      if (preset == nullptr) return false;
      if (error != nullptr) error->clear();
      next_capture_retry_ = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    }

    renderer_ = std::make_unique<plainroot::graphics::VulkanRenderer>(
        surfaces_);
    if (!renderer_->initialize(error)) return false;
    waiting_for_output_ = false;
    output_revision_ = outputs_.revision();
    return true;
  }

  wl_display* display() const { return outputs_.display(); }

  int audio_fd() const {
    return capture_started_ && surfaces_.ready_for_plugin_frame() ? capture_->activity_fd() : -1;
  }

  Clock::time_point next_deadline() const {
    if (!capture_) return Clock::time_point::max();
    if (!capture_started_) return next_capture_retry_;
    if (!surfaces_.ready_for_plugin_frame()) return Clock::time_point::max();
    if (capture_->activity_fd() < 0) return Clock::now() + 16ms;
    if (fading_since_) return next_fade_frame_;
    return last_audio_.has_value() ? *last_audio_ + audio_timeout : Clock::time_point::max();
  }

  bool update_placement(const desktop::Widget& widget, std::string* error) {
    if (!plugin_runtime_) return true;
    const auto output = std::find_if(outputs_.outputs().begin(), outputs_.outputs().end(),
        [this](const auto& entry) { return entry.second.name == target_output_ && entry.second.ready; });
    if (output == outputs_.outputs().end()) return true;
    auto settings = plugin_settings_;
    set_placement_settings(widget, output->second, settings);
    if (settings == plugin_settings_) return true;
    if (!plugin_runtime_->reconfigure_builtin(settings, error)) return false;
    plugin_settings_ = std::move(settings);
    dirty_ = true;
    return true;
  }

  bool render_frame(std::string* error) {
    const auto now = Clock::now();
    if (capture_ && !capture_started_ && now >= next_capture_retry_) {
      std::string ignored;
      capture_started_ = capture_->start(&ignored);
      next_capture_retry_ = now + 3s;
    }
    if (renderer_ == nullptr || plugin_runtime_ == nullptr || capture_ == nullptr ||
        !surfaces_.ready_for_plugin_frame())
      return true;
    surface_ready_ |= presented_;
    const int fd = audio_fd();
    if (fd >= 0) {
      eventfd_t discarded{};
      (void)eventfd_read(fd, &discarded);
    }
    const auto metadata = capture_->metadata();
    const bool active = metadata.is_streaming && !metadata.is_silent;
    if (!metadata.is_streaming) audio_sequence_ = metadata.sequence;
    if (active && metadata.sequence != audio_sequence_ && capture_->read(snapshot_, uses_waveform_)) {
      audio_sequence_ = metadata.sequence;
      last_audio_ = now;
      fading_since_.reset();
      dirty_ = true;
    } else if (last_audio_ && !fading_since_ &&
               (!active || now >= *last_audio_ + audio_timeout)) {
      fading_since_ = now;
      next_fade_frame_ = now;
    }
    if (fading_since_ && now >= next_fade_frame_) {
      const auto elapsed = now - *fading_since_;
      if (elapsed >= fade_duration) {
        last_audio_.reset();
        fading_since_.reset();
        snapshot_.spectrum.clear();
        std::fill(snapshot_.waveform.begin(), snapshot_.waveform.end(), 0.0F);
      } else {
        const double fraction = std::chrono::duration<double>(fade_duration - elapsed).count() /
                                std::chrono::duration<double>(fade_duration).count();
        const auto scale = fraction / last_fade_fraction_;
        for (auto& value : snapshot_.spectrum) value *= scale;
        for (auto& value : snapshot_.waveform) value *= static_cast<float>(scale);
        last_fade_fraction_ = fraction;
        next_fade_frame_ = now + 16ms;
      }
      dirty_ = true;
    }
    if (!fading_since_) last_fade_fraction_ = 1.0;
    if (!dirty_) return true;
    if (uses_waveform_ && snapshot_.waveform.empty())
      snapshot_.waveform.resize(PLAINROOT_AUDIO_WAVEFORM_FRAMES, 0.0F);
    double audio_level = 0.0;
    for (const auto value : snapshot_.spectrum)
      if (std::isfinite(value)) audio_level = std::max(audio_level, value);
    const auto timestamp = static_cast<std::uint64_t>(std::chrono::duration_cast<
        std::chrono::nanoseconds>(now.time_since_epoch()).count());
    plainroot_plugin_frame_v1 frame{
        sizeof(plainroot_plugin_frame_v1), timestamp, audio_level,
        snapshot_.spectrum.data(),
        static_cast<std::uint32_t>(snapshot_.spectrum.size()),
        snapshot_.spectrum_channels, snapshot_.waveform.data(),
        static_cast<std::uint32_t>(snapshot_.waveform.size())};
    if (!plugin_runtime_->update(frame, error)) return false;
    plainroot::render::CommandListV2 commands;
    if (!plugin_runtime_->render(frame, &commands, error) ||
        !renderer_->update_commands(commands, error) ||
        !surfaces_.request_plugin_frame_callbacks() ||
        !renderer_->render_frame(error)) {
      if (error != nullptr && error->empty())
        *error = "unable to schedule or present an overlay frame";
      return false;
    }
    presented_ = true;
    dirty_ = false;
    return true;
  }

  bool needs_rebuild() const {
    const auto current_output_revision = outputs_.revision();
    if (current_output_revision != output_revision_) {
      if (debug_)
        std::fprintf(stderr,
                     "plainroot-audio-visualizer-overlay: output topology changed (%llu -> %llu)\n",
                     static_cast<unsigned long long>(output_revision_),
                     static_cast<unsigned long long>(current_output_revision));
      return true;
    }
    if (renderer_ != nullptr && renderer_->needs_recreate())
      return true;
    for (const auto& [handle, info] : surfaces_.plugin_surfaces()) {
      (void)handle;
      if (info.closed) return true;
    }
    return false;
  }

  bool waiting_for_output() const { return waiting_for_output_; }
  bool surface_ready() const { return surface_ready_; }

 private:
  plainroot::wayland::OutputManager outputs_;
  plainroot::wayland::OverlaySurfaceManager surfaces_;
  plainroot::plugins::WaylandPluginHost plugin_host_;
  std::map<std::string, std::string> plugin_settings_;
  std::string target_output_;
  std::unique_ptr<plainroot::plugins::PluginRuntime> plugin_runtime_;
  std::unique_ptr<plainroot::audio::PipeWireCapture> capture_;
  std::unique_ptr<plainroot::graphics::VulkanRenderer> renderer_;
  plainroot::audio::AudioSnapshot snapshot_;
  std::uint64_t output_revision_ = 0;
  std::uint64_t audio_sequence_ = 0;
  static constexpr auto audio_timeout = 250ms;
  static constexpr auto fade_duration = 200ms;
  Clock::time_point next_capture_retry_{};
  Clock::time_point next_fade_frame_{};
  std::optional<Clock::time_point> last_audio_;
  std::optional<Clock::time_point> fading_since_;
  double last_fade_fraction_ = 1.0;
  bool uses_waveform_ = false;
  bool capture_started_ = false;
  bool waiting_for_output_ = false;
  bool presented_ = false;
  bool surface_ready_ = false;
  bool dirty_ = true;
  bool debug_ = false;
};

}  // namespace

int main(int argc, char** argv) {
  bool debug = false;
  int placement_fd = -1;
  std::string config_path, widget_id;
  for (int index = 1; index < argc; ++index) {
    if (std::strcmp(argv[index], "--debug") == 0) {
      debug = true;
    } else if (std::strcmp(argv[index], "--config") == 0 && index + 1 < argc) {
      config_path = argv[++index];
    } else if (std::strcmp(argv[index], "--worker") == 0 && index + 1 < argc) {
      widget_id = argv[++index];
    } else if (std::strcmp(argv[index], desktop::worker_placement_flag) == 0) {
      placement_fd = desktop::worker_placement_fd;
    } else if (std::strcmp(argv[index], "--help") == 0) {
      std::puts("Usage: plainroot-audio-visualizer-overlay [--debug]");
      return 0;
    } else {
      std::fprintf(stderr,
                   "plainroot-audio-visualizer-overlay: unknown argument: %s\n",
                   argv[index]);
      return 2;
    }
  }
  std::optional<desktop::Widget> preset;
  try {
    if (!config_path.empty() || !widget_id.empty()) {
      if (config_path.empty() || widget_id.empty()) {
        std::fputs("plainroot-audio-visualizer-overlay: preset requires a config and widget ID\n", stderr);
        return 2;
      }
      const auto widgets = desktop::load_config(config_path);
      preset = desktop::find_widget(widgets, widget_id);
      if (preset->kind != desktop::Kind::visualizer) return 2;
      const auto state = desktop::evaluate_service(preset->service_script, {{"bar_count", preset->visualizer.bar_count}});
      if (state.at("bar_count") != std::to_string(preset->visualizer.bar_count)) return 2;
    }
  } catch (const std::exception& error) {
    std::fprintf(stderr, "plainroot-audio-visualizer-overlay: %s\n", error.what());
    return 1;
  }
  const StopNotification stop_notification;
  if (stop_notification_fd < 0) {
    std::fputs("plainroot-audio-visualizer-overlay: unable to create signal notification\n", stderr);
    return 1;
  }
  struct sigaction action {};
  action.sa_handler = stop_handler;
  sigemptyset(&action.sa_mask);
  if (sigaction(SIGINT, &action, nullptr) != 0 ||
      sigaction(SIGTERM, &action, nullptr) != 0) {
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: unable to install signal handlers\n");
    return 1;
  }

  std::array<char, 512> message{};
  std::unique_ptr<plainroot_settings_client,
                  decltype(&plainroot_settings_client_destroy)>
      settings_client(
          plainroot_settings_client_create_v1(message.data(), message.size()),
          plainroot_settings_client_destroy);
  if (settings_client == nullptr && !preset) {
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: Settingsd is unavailable: %s\n",
                 message.data());
    return 1;
  }
  SettingsNotifications notifications;
  if (settings_client && (plainroot_settings_client_subscribe_visualizer_state_changes_v1(
          settings_client.get(), visualizer_state_changed, &notifications) !=
          PLAINROOT_SETTINGS_RESULT_OK ||
      plainroot_settings_client_subscribe_changes_v1(
          settings_client.get(), selection_changed, &notifications) !=
          PLAINROOT_SETTINGS_RESULT_OK) && !preset) {
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: unable to subscribe to Settingsd changes\n");
    return 1;
  }

  plainroot::audio::VisualizerProcessLock visualizer_lock;
  plainroot::wayland::OverlayEventWait events;
  std::unique_ptr<OverlayRuntime> runtime;
  VisualizerPreferences preferences;
  bool have_preferences = false;
  bool refresh_preferences = true;
  bool retry_lock = false;
  bool active_logged = false;
  bool surface_reported = false;
  auto next_settings_retry = std::chrono::steady_clock::now();
  auto next_runtime_retry = std::chrono::steady_clock::now();
  auto next_lock_retry = std::chrono::steady_clock::now();
  std::string last_wait_message;
  const auto report_wait = [&last_wait_message](const std::string& current) {
    if (current == last_wait_message) return;
    last_wait_message = current;
    std::fprintf(stderr, "plainroot-audio-visualizer-overlay: %s\n",
                 current.c_str());
  };

  while (stop_requested == 0) {
    if (settings_client) plainroot_settings_client_dispatch_v1(settings_client.get());
    const auto now = std::chrono::steady_clock::now();
    if (preset) {
      if (const auto placement = desktop::receive_placement(placement_fd)) {
        preset->bounds_percent = placement;
        std::string error;
        if (runtime && !runtime->update_placement(*preset, &error))
          std::fprintf(stderr, "plainroot-audio-visualizer-overlay: unable to update placement: %s\n", error.c_str());
      }
    }
    if (notifications.visualizer_changed || notifications.selection_changed) {
      notifications.visualizer_changed = false;
      notifications.selection_changed = false;
      refresh_preferences = true;
      next_settings_retry = now;
    }
    if (refresh_preferences && now >= next_settings_retry) {
      VisualizerPreferences updated;
      std::string error;
      if (!read_preferences(settings_client.get(), &updated, &error) && !preset) {
        report_wait("unable to refresh preferences: " + error);
        next_settings_retry = now + std::chrono::seconds(1);
      } else {
        if (preset) {
          const auto& options = preset->visualizer;
          updated.state.enabled = 1;
          updated.state.bar_count = static_cast<uint32_t>(options.bar_count);
          updated.state.view = static_cast<uint32_t>(options.view);
          updated.state.gain = options.gain.value_or(updated.state.struct_size ? updated.state.gain : 1.0);
          if (options.source) {
            updated.state.source_kind = static_cast<uint32_t>(options.source->kind);
            updated.source_node_name = options.source->node;
          }
          if (!options.accent_color.empty()) updated.accent_color = options.accent_color;
          updated.output_name = preset->output;
        }
        refresh_preferences = false;
        runtime.reset();
        preferences = std::move(updated);
        have_preferences = true;
        active_logged = false;
        if (preferences.state.enabled == 0) {
          visualizer_lock.release();
          retry_lock = false;
          last_wait_message.clear();
        } else {
          retry_lock = true;
          next_lock_retry = now;
        }
      }
    }

    if (have_preferences && preferences.state.enabled != 0 && runtime != nullptr &&
        runtime->needs_rebuild()) {
      runtime.reset();
      retry_lock = true;
      active_logged = false;
      next_runtime_retry = now;
    }

    if (have_preferences && preferences.state.enabled != 0 && runtime == nullptr &&
        now >= next_runtime_retry && retry_lock && now >= next_lock_retry) {
      std::string lock_error;
      const auto lock_result = visualizer_lock.acquire(&lock_error);
      if (lock_result == plainroot::audio::VisualizerLockResult::held_by_other_process) {
        report_wait("waiting for another visualizer process to release the overlay");
        next_lock_retry = now + std::chrono::seconds(1);
      } else if (lock_result == plainroot::audio::VisualizerLockResult::unavailable) {
        report_wait("visualizer ownership is unavailable: " + lock_error);
        next_lock_retry = now + std::chrono::seconds(2);
      } else {
        auto candidate = std::make_unique<OverlayRuntime>(visualizer_lock,
                                                          debug);
        std::string runtime_error;
        if (!candidate->initialize(settings_client.get(), preferences, preset ? &*preset : nullptr,
                                   &runtime_error)) {
          report_wait("unable to start visualizer overlay: " + runtime_error);
          next_runtime_retry = now + std::chrono::seconds(2);
        } else {
          if (candidate->waiting_for_output())
            report_wait("waiting for the selected output to connect");
          else
            last_wait_message.clear();
          runtime = std::move(candidate);
          retry_lock = false;
        }
      }
    }

    if (runtime != nullptr) {
      std::string runtime_error;
      if (!runtime->render_frame(&runtime_error)) {
        report_wait("rendering failed: " + runtime_error);
        runtime.reset();
        retry_lock = true;
        active_logged = false;
        next_runtime_retry = std::chrono::steady_clock::now() +
                             std::chrono::seconds(2);
      } else if (debug && !active_logged) {
        active_logged = true;
        std::fprintf(stderr,
                     "plainroot-audio-visualizer-overlay: active on %s\n",
                     preferences.output_name.empty()
                         ? preferences.default_output.c_str()
                         : preferences.output_name.c_str());
      }
    }

    if (placement_fd >= 0 && !surface_reported && runtime != nullptr && runtime->surface_ready()) {
      desktop::report_widget_surface_ready(placement_fd);
      surface_reported = true;
    }

    auto deadline = runtime ? runtime->next_deadline() : Clock::time_point::max();
    if (refresh_preferences)
      deadline = std::min(deadline, next_settings_retry);
    if (!runtime && retry_lock)
      deadline = std::min(deadline, std::max(next_runtime_retry, next_lock_retry));
    bool stop = false;
    std::string dispatch_error;
    if (!events.wait(runtime ? runtime->display() : nullptr,
                     runtime ? runtime->audio_fd() : -1,
                     placement_fd, stop_notification_fd, deadline, stop,
                     &dispatch_error)) {
      report_wait(dispatch_error);
      if (!runtime) return 1;
      runtime.reset();
      retry_lock = true;
      active_logged = false;
      next_runtime_retry = Clock::now() + 2s;
    }
    if (stop) break;
  }
  return 0;
}
