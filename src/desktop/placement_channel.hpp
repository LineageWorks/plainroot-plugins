#pragma once

#include "config.hpp"

#include <sys/socket.h>
#include <unistd.h>

namespace plainroot::plugins::desktop {

/* Private channel between the supervisor and matching worker binaries. Each
 * packet is a complete normalized rectangle, so superseded edits can coalesce. */
inline constexpr int worker_placement_fd = STDIN_FILENO;
inline constexpr const char* worker_placement_flag = "--receive-placement";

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
