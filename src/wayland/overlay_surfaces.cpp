#include "overlay_surfaces.hpp"

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <wayland-client-protocol.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace plainroot::wayland {

struct OverlaySurfaceManager::PluginSurfaceState {
  OverlaySurfaceManager* manager = nullptr;
  std::uint32_t output_global_name = 0;
  wl_surface* surface = nullptr;
  zwlr_layer_surface_v1* layer_surface = nullptr;
  wl_callback* frame_callback = nullptr;
  std::string plugin_id;
  std::string view_id;
};

OverlaySurfaceManager::OverlaySurfaceManager(OutputManager& outputs)
    : outputs_(outputs) {}

OverlaySurfaceManager::~OverlaySurfaceManager() {
  while (!plugin_surfaces_.empty())
    destroy_plugin_surface(plugin_surfaces_.begin()->first);
}

void* OverlaySurfaceManager::create_plugin_surface(
    std::uint32_t output_global_name, const char* plugin_id, const char* view_id,
    std::uint32_t layer, std::uint32_t anchors, std::int32_t exclusive_zone,
    std::uint32_t keyboard_interactivity, std::uint32_t width,
    std::uint32_t height) {
  if (outputs_.output_object(output_global_name) == nullptr ||
      plugin_id == nullptr || view_id == nullptr)
    return nullptr;
  static const zwlr_layer_surface_v1_listener listener = {
      plugin_surface_configure,
      plugin_surface_closed,
  };
  auto state = std::make_unique<PluginSurfaceState>();
  state->manager = this;
  state->output_global_name = output_global_name;
  state->plugin_id = plugin_id;
  state->view_id = view_id;
  state->surface = wl_compositor_create_surface(outputs_.compositor());
  if (state->surface == nullptr) return nullptr;
  zwlr_layer_shell_v1_layer layer_role = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
  if (layer == 0) layer_role = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
  else if (layer == 1) layer_role = ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
  else if (layer == 3) layer_role = ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
  state->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
      outputs_.layer_shell(), state->surface,
      outputs_.output_object(output_global_name), layer_role,
      state->view_id.c_str());
  if (state->layer_surface == nullptr) {
    wl_surface_destroy(state->surface);
    return nullptr;
  }
  zwlr_layer_surface_v1_add_listener(state->layer_surface, &listener, state.get());
  zwlr_layer_surface_v1_set_anchor(state->layer_surface, anchors);
  zwlr_layer_surface_v1_set_size(state->layer_surface, width, height);
  zwlr_layer_surface_v1_set_exclusive_zone(state->layer_surface, exclusive_zone);
  const auto keyboard = keyboard_interactivity == 2
                            ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_ON_DEMAND
                            : keyboard_interactivity == 1
                                  ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                                  : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
  zwlr_layer_surface_v1_set_keyboard_interactivity(
      state->layer_surface, keyboard);
  if (plugin_id != nullptr && std::strcmp(plugin_id, "sound-visualizer") == 0) {
    wl_region* input_region = wl_compositor_create_region(outputs_.compositor());
    if (input_region == nullptr) {
      zwlr_layer_surface_v1_destroy(state->layer_surface);
      wl_surface_destroy(state->surface);
      return nullptr;
    }
    wl_surface_set_input_region(state->surface, input_region);
    wl_region_destroy(input_region);
  }
  wl_surface_commit(state->surface);
  void* handle = state.get();
  plugin_surfaces_.emplace(handle, std::move(state));
  plugin_surfaces_info_[handle] = {
      handle, plugin_id, output_global_name,
      plugin_surfaces_.at(handle)->surface, 0, 0, false, false};
  ++revision_;
  if (debug_)
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: debug: plugin surface created: %s/%s "
                 "on output %u (handle %p)\n",
                 plugin_id, view_id, output_global_name, handle);
  return handle;
}

void OverlaySurfaceManager::destroy_plugin_surface(void* handle) {
  const auto it = plugin_surfaces_.find(handle);
  if (it == plugin_surfaces_.end()) return;
  auto& state = it->second;
  if (debug_)
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: debug: plugin surface destroyed: "
                 "%s/%s (handle %p)\n",
                 state->plugin_id.c_str(), state->view_id.c_str(), handle);
  if (state->layer_surface != nullptr)
    zwlr_layer_surface_v1_destroy(state->layer_surface);
  if (state->frame_callback != nullptr)
    wl_callback_destroy(state->frame_callback);
  if (state->surface != nullptr) wl_surface_destroy(state->surface);
  plugin_surfaces_info_.erase(handle);
  plugin_surfaces_.erase(it);
  ++revision_;
}

bool OverlaySurfaceManager::sync_plugin_surfaces(std::string* error) {
  if (wl_display_roundtrip(outputs_.display()) < 0) {
    if (error != nullptr)
      *error = "plugin surface configure roundtrip failed: " +
               std::string(std::strerror(errno));
    return false;
  }
  return true;
}

bool OverlaySurfaceManager::request_plugin_frame_callbacks() {
  static const wl_callback_listener listener = {plugin_frame_done};
  for (auto& [handle, state] : plugin_surfaces_) {
    const auto found = plugin_surfaces_info_.find(handle);
    if (found == plugin_surfaces_info_.end() || found->second.closed ||
        !found->second.configured || state->frame_callback != nullptr)
      continue;
    state->frame_callback = wl_surface_frame(state->surface);
    if (state->frame_callback == nullptr) return false;
    wl_callback_add_listener(state->frame_callback, &listener, state.get());
    found->second.frame_ready = false;
  }
  return true;
}

bool OverlaySurfaceManager::ready_for_plugin_frame() const {
  bool found_surface = false;
  for (const auto& [handle, info] : plugin_surfaces_info_) {
    (void)handle;
    if (info.closed || !info.configured) continue;
    found_surface = true;
    if (!info.frame_ready) return false;
  }
  return found_surface;
}

void OverlaySurfaceManager::plugin_frame_done(
    void* data, wl_callback* callback, std::uint32_t callback_data) {
  (void)callback_data;
  auto* state = static_cast<PluginSurfaceState*>(data);
  if (state->frame_callback == callback) state->frame_callback = nullptr;
  wl_callback_destroy(callback);
  const auto found = state->manager->plugin_surfaces_info_.find(state);
  if (found != state->manager->plugin_surfaces_info_.end())
    found->second.frame_ready = true;
}

void OverlaySurfaceManager::plugin_surface_configure(
    void* data, zwlr_layer_surface_v1* surface, std::uint32_t serial,
    std::uint32_t width, std::uint32_t height) {
  auto* state = static_cast<PluginSurfaceState*>(data);
  zwlr_layer_surface_v1_ack_configure(surface, serial);
  auto& info = state->manager->plugin_surfaces_info_[state];
  const bool changed = !info.configured || info.width != width ||
                       info.height != height;
  info.width = width;
  info.height = height;
  info.configured = true;
  info.frame_ready = true;
  if (changed) ++state->manager->revision_;
  if (state->manager->debug_)
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: debug: plugin surface configured: "
                 "%s/%s at %ux%u (handle %p)\n",
                 state->plugin_id.c_str(), state->view_id.c_str(), width,
                 height, static_cast<void*>(state));
  wl_surface_commit(state->surface);
}

void OverlaySurfaceManager::plugin_surface_closed(
    void* data, zwlr_layer_surface_v1*) {
  auto* state = static_cast<PluginSurfaceState*>(data);
  if (state->manager->debug_)
    std::fprintf(stderr,
                 "plainroot-audio-visualizer-overlay: debug: plugin surface closed: "
                 "%s/%s (handle %p)\n",
                 state->plugin_id.c_str(), state->view_id.c_str(),
                 static_cast<void*>(state));
  state->manager->plugin_surfaces_info_[state].closed = true;
  ++state->manager->revision_;
}

}  // namespace plainroot::wayland
