#include "overlay_event_wait.hpp"

#include <wayland-client-core.h>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <memory>

namespace plainroot::wayland {
namespace {

using Clock = std::chrono::steady_clock;

int timeout_until(Clock::time_point deadline) {
  if (deadline == Clock::time_point::max()) return -1;
  const auto duration = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
  return static_cast<int>(std::clamp<std::chrono::milliseconds::rep>(
      duration.count(), 0, std::numeric_limits<int>::max()));
}

bool failed(GPollFD descriptor) {
  return (descriptor.revents & (G_IO_ERR | G_IO_HUP | G_IO_NVAL)) != 0;
}

}  // namespace

bool OverlayEventWait::wait(wl_display* display, int audio_fd, int placement_fd,
                            int stop_fd, Clock::time_point deadline, bool& stop,
                            std::string* error) {
  auto* main_context = g_main_context_default();
  if (!g_main_context_acquire(main_context)) {
    if (error) *error = "unable to acquire overlay event context";
    return false;
  }
  const std::unique_ptr<GMainContext, decltype(&g_main_context_release)>
      context(main_context, g_main_context_release);
  int priority = 0;
  g_main_context_prepare(context.get(), &priority);
  int settings_timeout = -1;
  // GLib owns the first group of descriptors. The overlay adds its own
  // descriptors to the same poll so settings can wake an otherwise idle view.
  constexpr int extra_fds = 4;
  if (descriptors_.size() < extra_fds) descriptors_.resize(extra_fds);
  int count = 0;
  do {
    const int capacity = static_cast<int>(descriptors_.size()) - extra_fds;
    count = g_main_context_query(context.get(), priority, &settings_timeout,
                                 descriptors_.data(), capacity);
    if (count <= capacity) break;
    descriptors_.resize(count + extra_fds);
  } while (true);
  auto* wayland = descriptors_.data() + count;
  wayland[0] = {display ? wl_display_get_fd(display) : -1, G_IO_IN, 0};
  wayland[1] = {audio_fd, G_IO_IN, 0};
  wayland[2] = {placement_fd, G_IO_IN, 0};
  wayland[3] = {stop_fd, G_IO_IN, 0};

  if (display && wl_display_prepare_read(display) != 0) {
    if (wl_display_dispatch_pending(display) >= 0) return true;
    if (error) *error = "Wayland pending-event dispatch failed";
    return false;
  }
  if (display && wl_display_flush(display) < 0) {
    if (errno != EAGAIN) {
      wl_display_cancel_read(display);
      if (error) *error = "Wayland flush failed";
      return false;
    }
    wayland[0].events |= G_IO_OUT;
  }
  int timeout = timeout_until(deadline);
  if (settings_timeout >= 0 && (timeout < 0 || settings_timeout < timeout))
    timeout = settings_timeout;
  const int ready = g_poll(descriptors_.data(), count + extra_fds, timeout);
  if (ready < 0) {
    const int code = errno;
    if (display) wl_display_cancel_read(display);
    if (code == EINTR) return true;
    if (error) *error = "overlay event wait failed";
    return false;
  }
  if (display) {
    if ((wayland[0].revents & G_IO_IN) != 0 && !failed(wayland[0])) {
      if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) {
        if (error) *error = "Wayland event dispatch failed";
        return false;
      }
    } else {
      wl_display_cancel_read(display);
      if (failed(wayland[0])) {
        if (error) *error = "Wayland display connection was closed";
        return false;
      }
    }
  }
  stop = wayland[3].revents != 0 || failed(wayland[2]);
  if (!stop && g_main_context_check(context.get(), priority, descriptors_.data(), count))
    g_main_context_dispatch(context.get());
  return true;
}

}  // namespace plainroot::wayland
