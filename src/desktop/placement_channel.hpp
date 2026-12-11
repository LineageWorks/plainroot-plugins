#pragma once

#include "config.hpp"
#include "weather.hpp"

#include <cerrno>
#include <climits>
#include <cstdint>
#include <sys/socket.h>
#include <type_traits>
#include <unistd.h>

namespace plainroot::plugins::desktop {

/* Private channel between the supervisor and matching worker binaries. Each
 * packet contains the latest placement, service state, or both. The worker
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

struct WidgetUpdate {
  enum : std::uint32_t { placement_changed = 1, forecast_changed = 2 };
  std::uint32_t changes = 0;
  PlacementBounds bounds{};
  ForecastSnapshot forecast{};
};
static_assert(std::is_trivially_copyable_v<WidgetUpdate>);

inline WidgetUpdate receive_widget_updates(int fd) {
  WidgetUpdate latest;
  if (fd < 0) return latest;
  for (;;) {
    WidgetUpdate next;
    const auto size = recv(fd, &next, sizeof(next), MSG_DONTWAIT | MSG_TRUNC);
    if (size < 0 && errno == EINTR) continue;
    if (size != static_cast<ssize_t>(sizeof(next))) break;
    if (next.changes & WidgetUpdate::placement_changed) latest.bounds = next.bounds;
    if (next.changes & WidgetUpdate::forecast_changed) latest.forecast = next.forecast;
    latest.changes |= next.changes;
  }
  return latest;
}

inline std::optional<PlacementBounds> receive_placement(int fd) {
  const auto update = receive_widget_updates(fd);
  if (update.changes & WidgetUpdate::placement_changed) return update.bounds;
  return std::nullopt;
}

/* Clock package workers reconcile multiple instances from the saved layout.
 * Their channel carries the path of the latest committed configuration. */
inline std::optional<std::filesystem::path> receive_clock_layout(int fd) {
  std::optional<std::filesystem::path> latest;
  char path[PATH_MAX];
  for (;;) {
    const auto size = recv(fd, path, sizeof(path), MSG_DONTWAIT | MSG_TRUNC);
    if (size < 0 && errno == EINTR) continue;
    if (size <= 0) break;
    if (size < static_cast<ssize_t>(sizeof(path))) latest.emplace(path, path + size);
  }
  return latest;
}

}
