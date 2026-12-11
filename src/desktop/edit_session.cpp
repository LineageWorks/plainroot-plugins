#include "edit_session.hpp"

#include "localization.hpp"
#include "../edit_protocol.h"

#include <systemd/sd-bus.h>

#include <algorithm>
#include <bit>
#include <cerrno>
#include <cstdio>
#include <future>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <sys/eventfd.h>
#include <utility>

namespace plainroot::plugins::desktop {

EditSession::EditSession(std::filesystem::path config, std::filesystem::path destination,
                         std::vector<Widget> widgets, OutputBounds output_bounds, int display_fd,
                         int notification_fd)
    : config_(std::move(config)), destination_(std::move(destination)),
      revision_(read_layout(config_)), widgets_(std::move(widgets)),
      output_bounds_(std::move(output_bounds)), widget_types_(available_widget_types()),
      notification_fd_(notification_fd),
      workspace_(display_fd) {}

EditSession::~EditSession() = default;

void EditSession::notify_supervisor() const {
  while (eventfd_write(notification_fd_, 1) < 0 && errno == EINTR) {}
}

void EditSession::stop_editor() {
  if (!editor_.joinable()) return;
  editor_.request_stop();
  editor_.join();
}

void EditSession::set_enabled(bool enabled) {
  if (enabled && enabled_) return;
  stop_editor();
  workspace_.leave();
  placement_history_.clear();
  if (!enabled) return;
  if (!widgets_enabled_) throw std::runtime_error("desktop widgets are disabled");
  if (destination_.empty()) throw std::runtime_error("no user configuration directory is available");
  if (read_layout(config_) != revision_ || (config_ != destination_ && std::filesystem::exists(destination_)))
    throw std::runtime_error("desktop configuration changed; restart the widget host to load it");
  selected_.clear();
  workspace_.enter(widgets_);
  try {
    start_editor(widgets_);
  } catch (...) {
    workspace_.leave();
    throw;
  }
}

void EditSession::start_editor(const std::vector<Widget>& widgets, const std::string& selected) {
  std::promise<void> startup;
  auto ready = startup.get_future();
  editor_ = std::jthread([this, snapshot = widgets, selected, startup = std::move(startup)](std::stop_token stop) mutable {
    bool started = false;
    try {
      run_editor(snapshot, selected, [this](const auto& output, const auto& id, auto bounds) {
                   save(output, id, bounds);
                 },
                 [this](const auto& output, auto action, auto widgets) {
                   return apply_history(output, action, widgets);
                 },
                 [this](const auto& id) { return remove(id); },
                 [this](const auto& widget) { configure(widget); }, dialog_or_restack_, [&] {
        started = true;
        enabled_ = true;
        startup.set_value();
      }, stop);
    } catch (const std::exception& error) {
      if (!started) startup.set_exception(std::current_exception());
      else std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
    }
    enabled_ = false;
    notify_supervisor();
  });
  ready.get();
}

void EditSession::place_widget(uint32_t type, const std::string& output) {
  if (!std::has_single_bit(type) || (widget_types_ & type) == 0)
    throw std::runtime_error("the requested widget is unavailable");
  const auto bounds = output_bounds_(output);
  if (bounds.width <= 0 || bounds.height <= 0)
    throw std::runtime_error("the requested output is unavailable");
  const bool was_editing = enabled();
  stop_editor();
  if (!was_editing) {
    workspace_.leave();
    placement_history_.clear();
  }
  try {
    std::lock_guard lock(mutex_);
    auto next = prepare_widget(revision_, type, output, bounds.width, bounds.height);
    const auto& placed = find_widget(next.widgets, next.id);
    auto saved_path = destination_;
    auto pending = placed_;
    pending.insert_or_assign(placed.id, placed);
    // Keep editor saves blocked until the new layout has been committed.
    workspace_.enter(next.widgets, output);
    start_editor(next.widgets, next.id);
    save_layout(config_, destination_, revision_, std::move(next.layout));
    config_.swap(saved_path);
    widgets_.swap(next.widgets);
    modified_.erase(placed.id);
    placed_.swap(pending);
    selected_.swap(next.id);
    widgets_enabled_ = true;
  } catch (...) {
    stop_editor();
    if (was_editing) {
      try { start_editor(widgets_, selected_); }
      catch (const std::exception& ex) { std::fprintf(stderr, "plainroot-pluginsd: %s\n", ex.what()); }
    }
    if (!enabled()) workspace_.leave();
    throw;
  }
}

bool EditSession::restack_editor() {
  if (!enabled()) return true;
  if (dialog_or_restack_.exchange(true)) return false;
  try {
    stop_editor();
    start_editor(widgets_, selected_);
  } catch (...) {
    workspace_.leave();
    dialog_or_restack_ = false;
    throw;
  }
  dialog_or_restack_ = false;
  return true;
}

void EditSession::maintain_workspace() {
  if (!enabled()) workspace_.leave();
  else if (!workspace_.renew()) set_enabled(false);
}

void EditSession::set_widgets_enabled(bool enabled) {
  if (!enabled) set_enabled(false);
  widgets_enabled_ = enabled;
}

void EditSession::persist_placement(Widget& widget, PlacementBounds bounds) {
  auto saved_path = destination_;
  auto pending = modified_;
  pending.insert_or_assign(widget.id, bounds);
  save_bounds(config_, destination_, revision_, widget.id, bounds);
  config_.swap(saved_path);
  widget.set_placement(bounds);
  modified_.swap(pending);
  notify_supervisor();
}

void EditSession::save(const std::string& output, const std::string& id, BoundsPercent bounds) {
  std::lock_guard lock(mutex_);
  auto widget = std::ranges::find(widgets_, id, &Widget::id);
  if (widget == widgets_.end()) throw std::runtime_error("unknown widget instance: " + id);
  const auto before = widget->placement();
  if (before == PlacementBounds{bounds}) return;
  auto& history = placement_history_[output];
  std::list<PlacementChange> committed;
  committed.emplace_back(id, before, bounds);
  persist_placement(*widget, bounds);
  history.redo.clear();
  history.undo.splice(history.undo.end(), committed);
}

std::optional<PlacementUpdate> EditSession::apply_history(const std::string& output, HistoryAction action,
                                                         std::span<const Widget> visible_widgets) {
  std::lock_guard lock(mutex_);
  const auto scope = placement_history_.find(output);
  if (scope == placement_history_.end()) return std::nullopt;
  auto& history = scope->second;
  const bool undo = action == HistoryAction::undo;
  auto& from = undo ? history.undo : history.redo;
  auto& to = undo ? history.redo : history.undo;
  // An output change can relocate a widget whose configured output is "default".
  while (!from.empty() && std::ranges::find(visible_widgets, from.back().id, &Widget::id) == visible_widgets.end())
    from.pop_back();
  if (from.empty()) return std::nullopt;
  const auto& change = from.back();
  const auto widget = std::ranges::find(widgets_, change.id, &Widget::id);
  const auto& expected = undo ? change.after : change.before;
  if (widget == widgets_.end() || widget->placement() != expected)
    throw std::runtime_error("widget placement changed since the history entry was saved");
  PlacementUpdate update{change.id, undo ? change.before : change.after};
  persist_placement(*widget, update.bounds);
  to.splice(to.end(), from, std::prev(from.end()));
  return update;
}

bool EditSession::remove(const std::string& id) {
  std::lock_guard lock(mutex_);
  const auto widget = std::find_if(widgets_.begin(), widgets_.end(),
                                   [&](const auto& item) { return item.id == id; });
  if (widget == widgets_.end()) throw std::runtime_error("unknown widget instance: " + id);
  auto saved_path = destination_;
  auto pending = removed_;
  pending.insert(id);
  save_removal(config_, destination_, revision_, id);
  config_.swap(saved_path);
  widgets_.erase(widget);
  removed_.swap(pending);
  placed_.erase(id);
  modified_.erase(id);
  reconfigured_.erase(id);
  const auto removed_widget = [&](const auto& change) { return change.id == id; };
  for (auto& [output, history] : placement_history_) {
    history.undo.remove_if(removed_widget);
    history.redo.remove_if(removed_widget);
  }
  if (selected_ == id) selected_.clear();
  notify_supervisor();
  return widgets_.empty();
}

void EditSession::configure(const Widget& settings) {
  std::lock_guard lock(mutex_);
  auto widget = std::find_if(widgets_.begin(), widgets_.end(),
                             [&](const auto& item) { return item.id == settings.id; });
  if (widget == widgets_.end() || widget->kind != settings.kind)
    throw std::runtime_error("unknown widget instance: " + settings.id);
  auto updated = *widget;
  updated.time_format = settings.time_format;
  updated.clock_appearance = settings.clock_appearance;
  updated.weather_units = settings.weather_units;
  updated.weather_animation = settings.weather_animation;
  updated.location = settings.location;
  updated.location_id = settings.location_id;
  updated.latitude = settings.latitude;
  updated.longitude = settings.longitude;
  updated.visualizer = settings.visualizer;
  updated.player = settings.player;
  auto saved_path = destination_;
  auto pending = reconfigured_;
  auto selected = widget->id;
  pending.insert_or_assign(selected, updated);
  if (!save_settings(config_, destination_, revision_, updated)) return;
  config_.swap(saved_path);
  *widget = std::move(updated);
  reconfigured_.swap(pending);
  selected_.swap(selected);
  notify_supervisor();
}

LayoutChanges EditSession::take_changes() {
  std::lock_guard lock(mutex_);
  return {config_, std::exchange(modified_, {}),
          std::exchange(placed_, {}), std::exchange(removed_, {}),
          std::exchange(reconfigured_, {})};
}

namespace {
int shutdown(sd_bus_message* message, void* data, sd_bus_error*) {
  const int result = sd_bus_reply_method_return(message, "");
  if (result >= 0) static_cast<EditSession*>(data)->request_shutdown();
  return result;
}

template <auto Get>
int get_switch(sd_bus_message* message, void* data, sd_bus_error*) {
  return sd_bus_reply_method_return(message, "b", (static_cast<EditSession*>(data)->*Get)());
}

template <auto Set>
int set_switch(sd_bus_message* message, void* data, sd_bus_error* error) {
  int enabled = 0;
  const int result = sd_bus_message_read(message, "b", &enabled);
  if (result <= 0) return result < 0 ? result : -EINVAL;
  try {
    (static_cast<EditSession*>(data)->*Set)(enabled);
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "plainroot-pluginsd: %s\n", ex.what());
    return sd_bus_error_setf(error, SD_BUS_ERROR_FAILED, "%s", ex.what());
  }
  return sd_bus_reply_method_return(message, "");
}

int get_widget_types(sd_bus_message* message, void* data, sd_bus_error*) {
  return sd_bus_reply_method_return(message, "u", static_cast<EditSession*>(data)->widget_types());
}

int add_widget(sd_bus_message* message, void* data, sd_bus_error* error) {
  uint32_t type = 0;
  const char* output = nullptr;
  const int status = sd_bus_message_read(message, "us", &type, &output);
  if (status <= 0) return status < 0 ? status : -EINVAL;
  try {
    static_cast<EditSession*>(data)->place_widget(type, output);
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "plainroot-pluginsd: %s\n", ex.what());
    return sd_bus_error_setf(error, SD_BUS_ERROR_FAILED, "%s", ex.what());
  }
  return sd_bus_reply_method_return(message, "");
}

const sd_bus_vtable vtable[]{
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_GET_EDIT_MODE, "", "b", get_switch<&EditSession::enabled>, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_SET_EDIT_MODE, "b", "", set_switch<&EditSession::set_enabled>, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_GET_WIDGETS_ENABLED, "", "b", get_switch<&EditSession::widgets_enabled>, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_SET_WIDGETS_ENABLED, "b", "", set_switch<&EditSession::set_widgets_enabled>, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_GET_WIDGET_TYPES, "", "u", get_widget_types, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_ADD_WIDGET, "us", "", add_widget, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD(PLAINROOT_PLUGINS_SHUTDOWN, "", "", shutdown, SD_BUS_VTABLE_UNPRIVILEGED),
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
  const int acquired = sd_bus_request_name(bus.get(), PLAINROOT_PLUGINS_BUS_NAME, 0);
  if (acquired == -EEXIST) throw std::runtime_error(tr("plainroot-pluginsd is already running."));
  if (acquired < 0) throw std::runtime_error("unable to acquire the widget host's session name");
  return bus.release();
}
}
