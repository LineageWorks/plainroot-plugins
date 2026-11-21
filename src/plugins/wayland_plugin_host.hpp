#pragma once

#include "plugin_api.h"

#include "../wayland/wayland_outputs.hpp"
#include "../wayland/overlay_surfaces.hpp"
#include "../audio/visualizer_process_lock.hpp"

#include <cstdint>

namespace plainroot::plugins {

class WaylandPluginHost final {
 public:
  WaylandPluginHost(wayland::OverlaySurfaceManager& surfaces,
                    audio::VisualizerProcessLock& visualizer_lock);

  const plainroot_plugin_host_v1* api() const { return &api_; }
  bool set_canvas_theme(const plainroot_plugin_canvas_theme_v1& theme);
  void clear_canvas_theme();

 private:
  static std::uint32_t output_count(const plainroot_plugin_host_v1* host);
  static int get_output(const plainroot_plugin_host_v1* host, std::uint32_t index,
                        plainroot_plugin_output_v1* output);
  static int create_surface(const plainroot_plugin_host_v1* host,
                            const char* plugin_id, const char* view_id,
                            std::uint32_t output_global,
                            const plainroot_plugin_surface_options_v1* options,
                            plainroot_plugin_surface_v1* surface);
  static void destroy_surface(const plainroot_plugin_host_v1* host,
                              plainroot_plugin_surface_v1* surface);
  static int get_canvas_theme(const plainroot_plugin_host_v1* host,
                              plainroot_plugin_canvas_theme_v1* theme);

  wayland::OverlaySurfaceManager& surfaces_;
  audio::VisualizerProcessLock& visualizer_lock_;
  plainroot_plugin_host_v1 api_{};
  plainroot_plugin_canvas_theme_v1 canvas_theme_{};
  bool has_canvas_theme_ = false;
};

}  // namespace plainroot::plugins
