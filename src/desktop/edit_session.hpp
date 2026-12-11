#pragma once

#include "editor.hpp"
#include "hyprland_edit_workspace.hpp"

#include <atomic>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <set>
#include <thread>

struct sd_bus;

namespace plainroot::plugins::desktop {

struct LayoutChanges {
  std::filesystem::path config;
  std::map<std::string, PlacementBounds> widgets;
  std::map<std::string, Widget> placed;
  std::set<std::string> removed;
  std::map<std::string, Widget> reconfigured;
};

class EditSession final {
 public:
  using OutputBounds = std::function<Bounds(const std::string&)>;

  EditSession(std::filesystem::path config, std::filesystem::path destination,
              std::vector<Widget> widgets, OutputBounds output_bounds, int display_fd,
              int notification_fd);
  ~EditSession();
  bool enabled() const { return enabled_.load(); }
  void set_enabled(bool enabled);
  bool widgets_enabled() const { return widgets_enabled_; }
  void set_widgets_enabled(bool enabled);
  bool shutdown_requested() const { return shutdown_requested_; }
  void request_shutdown() { shutdown_requested_ = true; }
  LayoutChanges take_changes();
  uint32_t widget_types() const { return widget_types_; }
  void place_widget(uint32_t type, const std::string& output);
  bool restack_editor();
  void maintain_workspace();

 private:
  void stop_editor();
  void start_editor(const std::vector<Widget>& widgets, const std::string& selected = {});
  bool remove(const std::string& id);
  void configure(const Widget& settings);
  void save(const std::string& output, const std::string& id, BoundsPercent bounds);
  std::optional<PlacementUpdate> apply_history(const std::string& output, HistoryAction action,
                                               std::span<const Widget> visible_widgets);
  void persist_placement(Widget& widget, PlacementBounds bounds);
  void notify_supervisor() const;

  struct PlacementChange {
    std::string id;
    PlacementBounds before, after;
  };

  struct PlacementHistory {
    std::list<PlacementChange> undo, redo;
  };

  std::mutex mutex_;
  std::filesystem::path config_, destination_;
  std::string revision_;
  std::vector<Widget> widgets_;
  std::string selected_;
  OutputBounds output_bounds_;
  const uint32_t widget_types_;
  const int notification_fd_;
  std::map<std::string, Widget> placed_;
  std::set<std::string> removed_;
  std::map<std::string, Widget> reconfigured_;
  std::atomic<bool> dialog_or_restack_{false};
  std::map<std::string, PlacementBounds> modified_;
  std::map<std::string, PlacementHistory> placement_history_;
  std::atomic<bool> enabled_{false};
  bool widgets_enabled_ = true;
  bool shutdown_requested_ = false;
  HyprlandEditWorkspace workspace_;
  std::jthread editor_;
};

/* An absent session bus still permits a normal, read-only widget session. */
sd_bus* register_edit_session(EditSession& session);

}
