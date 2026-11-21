#pragma once

#include "config.hpp"

#include <atomic>
#include <map>
#include <mutex>
#include <thread>

struct sd_bus;

namespace plainroot::plugins::desktop {

struct LayoutChanges {
  std::filesystem::path config;
  std::map<std::string, BoundsPercent> widgets;
};

class EditSession final {
 public:
  EditSession(std::filesystem::path config, std::filesystem::path destination,
              std::vector<Widget> widgets);
  ~EditSession();
  bool enabled() const { return enabled_.load(); }
  void set_enabled(bool enabled);
  bool widgets_enabled() const { return widgets_enabled_; }
  void set_widgets_enabled(bool enabled);
  bool shutdown_requested() const { return shutdown_requested_; }
  void request_shutdown() { shutdown_requested_ = true; }
  LayoutChanges take_changes();

 private:
  void save(const std::string& id, BoundsPercent bounds);

  std::mutex mutex_;
  std::filesystem::path config_, destination_;
  std::string revision_;
  std::vector<Widget> widgets_;
  std::map<std::string, BoundsPercent> modified_;
  std::atomic<bool> enabled_{false};
  bool widgets_enabled_ = true;
  bool shutdown_requested_ = false;
  std::jthread editor_;
};

/* An absent session bus still permits a normal, read-only widget session. */
sd_bus* register_edit_session(EditSession& session);

}
