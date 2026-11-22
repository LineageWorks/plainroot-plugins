#pragma once

#include "config.hpp"

#include <sys/socket.h>
#include <unistd.h>

namespace plainroot::plugins::desktop {

/* Private channel between the supervisor and matching worker binaries. Each
 * packet sent to the worker is a complete normalized rectangle. The worker
 * reports when its surface is ready so the editor can stay above it. */
inline constexpr int worker_placement_fd = STDIN_FILENO;
inline constexpr const char* worker_placement_flag = "--receive-placement";

inline void report_widget_surface_ready(int fd) {
  constexpr char ready = 1;
  if (fd >= 0) (void)send(fd, &ready, sizeof(ready), MSG_NOSIGNAL);
}

inline bool widget_surface_became_ready(int fd) {
  char ready = 0;
  return fd >= 0 && recv(fd, &ready, sizeof(ready), MSG_DONTWAIT) == sizeof(ready) && ready == 1;
}

inline std::optional<BoundsPercent> receive_placement(int fd) {
  std::optional<BoundsPercent> latest;
  if (fd >= 0) {
    BoundsPercent next;
    while (recv(fd, &next, sizeof(next), MSG_DONTWAIT | MSG_TRUNC) == static_cast<ssize_t>(sizeof(next)))
      latest = next;
  }
  return latest;
}

}
