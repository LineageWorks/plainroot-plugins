#include "wayland_plugin_host.hpp"

#include <wayland-client-protocol.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <string>

namespace plainroot::plugins {

WaylandPluginHost::WaylandPluginHost(
    wayland::OverlaySurfaceManager& surfaces,
    audio::VisualizerProcessLock& visualizer_lock)
    : surfaces_(surfaces), visualizer_lock_(visualizer_lock) {
  api_.abi_version = PLAINROOT_PLUGIN_ABI_VERSION;
  api_.struct_size = sizeof(api_);
  api_.user_data = this;
  api_.output_count = output_count;
  api_.get_output = get_output;
  api_.create_surface = create_surface;
  api_.destroy_surface = destroy_surface;
  api_.get_canvas_theme = get_canvas_theme;
}

bool WaylandPluginHost::set_canvas_theme(
    const plainroot_plugin_canvas_theme_v1& theme) {
  if (theme.struct_size < sizeof(theme) ||
      (theme.flags & ~(PLAINROOT_PLUGIN_CANVAS_THEME_DARK |
                       PLAINROOT_PLUGIN_CANVAS_THEME_HIGH_CONTRAST)) != 0)
    return false;
  for (const auto& color : theme.colors)
    for (const float component : color)
      if (!std::isfinite(component) || component < 0.0F || component > 1.0F)
        return false;
  canvas_theme_ = theme;
  canvas_theme_.struct_size = sizeof(canvas_theme_);
  has_canvas_theme_ = true;
  return true;
}

void WaylandPluginHost::clear_canvas_theme() {
  has_canvas_theme_ = false;
}

int WaylandPluginHost::get_canvas_theme(
    const plainroot_plugin_host_v1* host,
    plainroot_plugin_canvas_theme_v1* theme) {
  constexpr std::size_t required_size =
      offsetof(plainroot_plugin_host_v1, get_canvas_theme) +
      sizeof(plainroot_plugin_get_canvas_theme_fn);
  if (host == nullptr || host->struct_size < required_size ||
      host->user_data == nullptr || theme == nullptr ||
      theme->struct_size < sizeof(*theme))
    return 0;
  const auto* self = static_cast<const WaylandPluginHost*>(host->user_data);
  if (!self->has_canvas_theme_) return 0;
  *theme = self->canvas_theme_;
  return 1;
}

std::uint32_t WaylandPluginHost::output_count(const plainroot_plugin_host_v1* host) {
  if (host == nullptr || host->user_data == nullptr) return 0;
  const auto* self = static_cast<const WaylandPluginHost*>(host->user_data);
  return static_cast<std::uint32_t>(self->surfaces_.outputs().outputs().size());
}

int WaylandPluginHost::get_output(const plainroot_plugin_host_v1* host,
                                  std::uint32_t index,
                                  plainroot_plugin_output_v1* output) {
  if (host == nullptr || host->user_data == nullptr || output == nullptr ||
      output->struct_size < sizeof(plainroot_plugin_output_v1))
    return 0;
  const auto* self = static_cast<const WaylandPluginHost*>(host->user_data);
  if (index >= self->surfaces_.outputs().outputs().size()) return 0;
  auto it = self->surfaces_.outputs().outputs().begin();
  std::advance(it, index);
  const auto& info = it->second;
  output->global_name = info.global_name;
  output->name = info.name.c_str();
  std::uint32_t width = info.width > 0
      ? static_cast<std::uint32_t>(info.width) : 0;
  std::uint32_t height = info.height > 0
      ? static_cast<std::uint32_t>(info.height) : 0;
  const bool quarter_turn =
      info.transform == WL_OUTPUT_TRANSFORM_90 ||
      info.transform == WL_OUTPUT_TRANSFORM_270 ||
      info.transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
      info.transform == WL_OUTPUT_TRANSFORM_FLIPPED_270;
  if (quarter_turn) std::swap(width, height);
  output->scale = std::max(info.scale, 1);
  output->width = width / static_cast<std::uint32_t>(output->scale);
  output->height = height / static_cast<std::uint32_t>(output->scale);
  return 1;
}

int WaylandPluginHost::create_surface(const plainroot_plugin_host_v1* host,
                                      const char* plugin_id,
                                      const char* view_id,
                                      std::uint32_t output_global,
                                      const plainroot_plugin_surface_options_v1* options,
                                      plainroot_plugin_surface_v1* surface) {
  if (host == nullptr || host->user_data == nullptr || surface == nullptr ||
      surface->struct_size < sizeof(plainroot_plugin_surface_v1) || options == nullptr ||
      options->struct_size < sizeof(plainroot_plugin_surface_options_v1) ||
      options->layer > PLAINROOT_PLUGIN_LAYER_OVERLAY ||
      (options->anchors & ~(PLAINROOT_PLUGIN_ANCHOR_TOP |
                            PLAINROOT_PLUGIN_ANCHOR_RIGHT |
                            PLAINROOT_PLUGIN_ANCHOR_BOTTOM |
                            PLAINROOT_PLUGIN_ANCHOR_LEFT)) != 0 ||
      options->keyboard_interactivity > 2)
    return 0;
  const bool horizontal_stretched =
      (options->anchors & (PLAINROOT_PLUGIN_ANCHOR_LEFT |
                           PLAINROOT_PLUGIN_ANCHOR_RIGHT)) ==
      (PLAINROOT_PLUGIN_ANCHOR_LEFT | PLAINROOT_PLUGIN_ANCHOR_RIGHT);
  const bool vertical_stretched =
      (options->anchors & (PLAINROOT_PLUGIN_ANCHOR_TOP |
                           PLAINROOT_PLUGIN_ANCHOR_BOTTOM)) ==
      (PLAINROOT_PLUGIN_ANCHOR_TOP | PLAINROOT_PLUGIN_ANCHOR_BOTTOM);
  if ((options->width == 0 && !horizontal_stretched) ||
      (options->height == 0 && !vertical_stretched))
    return 0;
  auto* self = static_cast<WaylandPluginHost*>(host->user_data);
  if (!self->visualizer_lock_.owns_lock()) return 0;
  surface->handle = self->surfaces_.create_plugin_surface(
      output_global, plugin_id, view_id, options->layer, options->anchors,
      options->exclusive_zone, options->keyboard_interactivity, options->width,
      options->height);
  return surface->handle != nullptr;
}

void WaylandPluginHost::destroy_surface(const plainroot_plugin_host_v1* host,
                                        plainroot_plugin_surface_v1* surface) {
  if (host == nullptr || host->user_data == nullptr || surface == nullptr) return;
  auto* self = static_cast<WaylandPluginHost*>(host->user_data);
  self->surfaces_.destroy_plugin_surface(surface->handle);
  surface->handle = nullptr;
}

}  // namespace plainroot::plugins
