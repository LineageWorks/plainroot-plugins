#pragma once

#include "config.hpp"

#include <atomic>
#include <mutex>
#include <set>
#include <thread>

struct sd_bus;

namespace plainroot::plugins::desktop {

struct LayoutChanges {
  std::filesystem::path config;
  std::set<std::string> widgets;
};

class EditSession final {
 public:
  EditSession(std::filesystem::path config, std::filesystem::path destination,
              std::vector<Widget> widgets);
  ~EditSession();
  bool enabled() const { return enabled_.load(); }
  void set_enabled(bool enabled);
  LayoutChanges take_changes();

 private:
  void save(const std::string& id, BoundsPercent bounds);

  std::mutex mutex_;
  std::filesystem::path config_, destination_;
  std::string revision_;
  std::vector<Widget> widgets_;
  std::set<std::string> modified_;
  std::atomic<bool> enabled_{false};
  std::jthread editor_;
};

/* An absent session bus still permits a normal, read-only widget session. */
sd_bus* register_edit_session(EditSession& session);

}
