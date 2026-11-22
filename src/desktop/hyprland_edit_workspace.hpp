#pragma once

#include "config.hpp"

#include <chrono>
#include <string_view>
#include <sys/types.h>

namespace plainroot::plugins::desktop {

/* Optional isolation for the Hyprland instance serving our Wayland session. */
class HyprlandEditWorkspace final {
 public:
  explicit HyprlandEditWorkspace(int display_fd);
  ~HyprlandEditWorkspace();
  void enter(const std::vector<Widget>& widgets, const std::string& output = {});
  void leave() noexcept;
  bool renew();

 private:
  std::string request(std::string_view command) const;
  std::filesystem::path socket_;
  pid_t compositor_pid_ = 0;
  std::string state_, submap_;
  std::chrono::steady_clock::time_point next_renewal_{};
};

}
