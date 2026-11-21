#include "edit_session.hpp"

#include "editor.hpp"
#include "../edit_protocol.h"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <future>
#include <memory>
#include <stdexcept>
#include <utility>

namespace plainroot::plugins::desktop {

EditSession::EditSession(std::filesystem::path config, std::filesystem::path destination,
                         std::vector<Widget> widgets)
    : config_(std::move(config)), destination_(std::move(destination)),
      revision_(read_layout(config_)), widgets_(std::move(widgets)) {}

EditSession::~EditSession() = default;

void EditSession::set_enabled(bool enabled) {
  if (enabled && enabled_) return;
  if (editor_.joinable()) {
    editor_.request_stop();
    editor_.join();
  }
  if (!enabled) return;
  if (destination_.empty()) throw std::runtime_error("no user configuration directory is available");
  if (read_layout(config_) != revision_ || (config_ != destination_ && std::filesystem::exists(destination_)))
    throw std::runtime_error("desktop configuration changed; restart the widget host to load it");
  std::promise<void> startup;
  auto ready = startup.get_future();
  editor_ = std::jthread([this, snapshot = widgets_, startup = std::move(startup)](std::stop_token stop) mutable {
    bool started = false;
    try {
      run_editor(snapshot, [this](const auto& id, auto bounds) { save(id, bounds); }, [&] {
        started = true;
        enabled_ = true;
        startup.set_value();
      }, stop);
    } catch (const std::exception& error) {
      if (!started) startup.set_exception(std::current_exception());
      else std::fprintf(stderr, "plainroot-plugins: %s\n", error.what());
    }
    enabled_ = false;
  });
  ready.get();
}

void EditSession::save(const std::string& id, BoundsPercent bounds) {
  std::lock_guard lock(mutex_);
  auto widget = std::find_if(widgets_.begin(), widgets_.end(), [&](const auto& item) { return item.id == id; });
  if (widget == widgets_.end()) throw std::runtime_error("unknown widget instance: " + id);
  save_bounds(config_, destination_, revision_, id, bounds);
  config_ = destination_;
  widget->bounds_percent = bounds;
  modified_.insert(id);
}

LayoutChanges EditSession::take_changes() {
  std::lock_guard lock(mutex_);
  return {config_, std::exchange(modified_, {})};
}

namespace {
int get_mode(sd_bus_message* message, void* data, sd_bus_error*) {
  return sd_bus_reply_method_return(message, "b", static_cast<EditSession*>(data)->enabled());
}

int set_mode(sd_bus_message* message, void* data, sd_bus_error* error) {
  int enabled = 0;
  const int result = sd_bus_message_read(message, "b", &enabled);
  if (result <= 0) return result < 0 ? result : -EINVAL;
  try {
    static_cast<EditSession*>(data)->set_enabled(enabled);
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "plainroot-plugins: %s\n", ex.what());
    return sd_bus_error_setf(error, SD_BUS_ERROR_FAILED, "%s", ex.what());
  }
  return sd_bus_reply_method_return(message, "");
}

const sd_bus_vtable vtable[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_GET_EDIT_MODE, "", "b", get_mode, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_SET_EDIT_MODE, "b", "", set_mode, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};
}

sd_bus* register_edit_session(EditSession& session) {
  sd_bus* raw = nullptr;
  if (sd_bus_open_user(&raw) < 0) return nullptr;
  std::unique_ptr<sd_bus, decltype(&sd_bus_unref)> bus(raw, sd_bus_unref);
  const auto status = sd_bus_add_object_vtable(bus.get(), nullptr, PLAINROOT_PLUGINS_BUS_PATH,
      PLAINROOT_PLUGINS_BUS_INTERFACE, vtable, &session);
  if (status < 0) throw std::runtime_error("unable to register widget edit mode");
  if (sd_bus_request_name(bus.get(), PLAINROOT_PLUGINS_BUS_NAME, 0) < 0)
    throw std::runtime_error("unable to acquire the widget host's session name");
  return bus.release();
}
}
