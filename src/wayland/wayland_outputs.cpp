#include "wayland_outputs.hpp"

#include <wayland-client-protocol.h>
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>

namespace plainroot::wayland {

struct OutputManager::OutputState {
  OutputManager* manager = nullptr;
  std::uint32_t global_name = 0;
  wl_output* object = nullptr;
};

namespace {

constexpr std::uint32_t kOutputVersion = 4;

}  // namespace

OutputManager::OutputManager() = default;

OutputManager::~OutputManager() {
  states_.clear();
  outputs_.clear();
  if (layer_shell_ != nullptr) {
    zwlr_layer_shell_v1_destroy(layer_shell_);
    layer_shell_ = nullptr;
  }
  if (compositor_ != nullptr) {
    wl_compositor_destroy(compositor_);
    compositor_ = nullptr;
  }
  if (registry_ != nullptr) {
    wl_registry_destroy(registry_);
    registry_ = nullptr;
  }
  if (display_ != nullptr) {
    wl_display_disconnect(display_);
    display_ = nullptr;
  }
}

wl_output* OutputManager::output_object(std::uint32_t global_name) const {
  const auto it = states_.find(global_name);
  return it == states_.end() ? nullptr : it->second->object;
}

bool OutputManager::initialize(std::string* error) {
  display_ = wl_display_connect(nullptr);
  if (display_ == nullptr) {
    if (error != nullptr) {
      *error = "unable to connect to the Wayland display: " +
               std::string(std::strerror(errno));
    }
    return false;
  }

  registry_ = wl_display_get_registry(display_);
  static const wl_registry_listener registry_listener = {
      registry_global,
      registry_global_remove,
  };
  if (registry_ == nullptr ||
      wl_registry_add_listener(registry_, &registry_listener, this) != 0) {
    if (error != nullptr) *error = "unable to register the Wayland registry listener";
    return false;
  }

  // The first roundtrip receives the registry globals. Output objects are
  // bound from those callbacks, so a second roundtrip is required to receive
  // their initial geometry, mode, scale, and name events.
  if (!roundtrip(error)) return false;
  return roundtrip(error);
}

bool OutputManager::roundtrip(std::string* error) {
  if (display_ == nullptr || wl_display_roundtrip(display_) < 0) {
    if (error != nullptr) {
      *error = "Wayland registry roundtrip failed: " +
               std::string(std::strerror(errno));
    }
    return false;
  }
  return true;
}

void OutputManager::registry_global(void* data, wl_registry* registry,
                                    std::uint32_t name, const char* interface,
                                    std::uint32_t version) {
  auto* manager = static_cast<OutputManager*>(data);
  if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
    manager->compositor_ = static_cast<wl_compositor*>(wl_registry_bind(
        registry, name, &wl_compositor_interface, std::min(version, 6u)));
    return;
  }
  if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
    manager->layer_shell_ = static_cast<zwlr_layer_shell_v1*>(wl_registry_bind(
        registry, name, &zwlr_layer_shell_v1_interface, std::min(version, 4u)));
    return;
  }
  if (std::strcmp(interface, wl_output_interface.name) != 0) return;

  static const wl_output_listener output_listener = {
      output_geometry,
      output_mode,
      output_done,
      output_scale,
      output_name,
      output_description,
  };

  auto state = std::make_unique<OutputState>();
  state->manager = manager;
  state->global_name = name;
  state->object = static_cast<wl_output*>(wl_registry_bind(
      registry, name, &wl_output_interface, std::min(version, kOutputVersion)));
  if (state->object == nullptr) return;

  wl_output_add_listener(state->object, &output_listener, state.get());
  manager->states_.emplace(name, std::move(state));
  manager->outputs_[name].global_name = name;
  ++manager->revision_;
  if (manager->debug_)
    std::fprintf(stderr, "plainroot-audio-visualizer-overlay: debug: output global added: %u\n",
                 name);
}

void OutputManager::registry_global_remove(void* data, wl_registry*,
                                           std::uint32_t name) {
  static_cast<OutputManager*>(data)->remove_output(name);
}

void OutputManager::remove_output(std::uint32_t name) {
  if (states_.find(name) == states_.end()) return;
  if (debug_)
    std::fprintf(stderr, "plainroot-audio-visualizer-overlay: debug: output global removed: %u\n",
                 name);
  states_.erase(name);
  outputs_.erase(name);
  ++revision_;
}

void OutputManager::output_geometry(void* data, wl_output*, std::int32_t x,
                                    std::int32_t y, std::int32_t,
                                    std::int32_t, std::int32_t,
                                    const char* make, const char* model,
                                    std::int32_t transform) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  const bool changed = info.x != x || info.y != y || info.make != (make != nullptr ? make : "") ||
                       info.model != (model != nullptr ? model : "") ||
                       info.transform != transform;
  info.x = x;
  info.y = y;
  info.make = make != nullptr ? make : "";
  info.model = model != nullptr ? model : "";
  info.transform = transform;
  if (changed) ++state->manager->revision_;
}

void OutputManager::output_mode(void* data, wl_output*, std::uint32_t flags,
                                std::int32_t width, std::int32_t height,
                                std::int32_t refresh) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  const bool current = (flags & WL_OUTPUT_MODE_CURRENT) != 0;
  const bool changed = info.width != width || info.height != height ||
                       info.refresh_millihertz != refresh ||
                       info.current_mode != current;
  info.width = width;
  info.height = height;
  info.refresh_millihertz = refresh;
  info.current_mode = current;
  if (changed) ++state->manager->revision_;
}

void OutputManager::output_done(void* data, wl_output*) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  if (!info.ready) {
    info.ready = true;
    ++state->manager->revision_;
  }
}

void OutputManager::output_scale(void* data, wl_output*, std::int32_t factor) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  const auto scale = factor > 0 ? factor : 1;
  if (info.scale != scale) ++state->manager->revision_;
  info.scale = scale;
}

void OutputManager::output_name(void* data, wl_output*, const char* name) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  const std::string value = name != nullptr ? name : "";
  if (info.name != value) ++state->manager->revision_;
  info.name = value;
}

void OutputManager::output_description(void* data, wl_output*,
                                       const char* description) {
  auto* state = static_cast<OutputState*>(data);
  auto& info = state->manager->outputs_[state->global_name];
  const std::string value = description != nullptr ? description : "";
  if (info.description != value) ++state->manager->revision_;
  info.description = value;
}

}  // namespace plainroot::wayland
