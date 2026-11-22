#pragma once

#include <chrono>
#include <string>
#include <vector>

#include <glib.h>

struct wl_display;

namespace plainroot::wayland {

class OverlayEventWait {
 public:
  bool wait(wl_display* display, int audio_fd, int placement_fd, int stop_fd,
            std::chrono::steady_clock::time_point deadline, bool& stop,
            std::string* error);

 private:
  std::vector<GPollFD> descriptors_;
};

}  // namespace plainroot::wayland
