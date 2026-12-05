#include "config.hpp"
#include "daemon_control.hpp"
#include "edit_session.hpp"
#include "localization.hpp"
#include "placement_channel.hpp"
#include "service.hpp"
#include "weather_service.hpp"
#include "widget.hpp"

#include <plainroot/canvas_lua/canvas.h>
#include <plainroot/plugins/client.h>
#include <plainroot/wayland/wayland.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <limits>
#include <memory>
#include <poll.h>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <thread>
#include <utility>
#include <vector>

extern char** environ;

namespace {
using namespace plainroot::plugins::desktop;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

volatile std::sig_atomic_t stopping = 0;
volatile std::sig_atomic_t supervisor_fd = -1;

void supervisor_signal(int signal) {
  const int saved_errno = errno;
  if (signal != SIGCHLD) stopping = 1;
  if (supervisor_fd >= 0) {
    const std::uint64_t value = 1;
    (void)write(supervisor_fd, &value, sizeof(value));
  }
  errno = saved_errno;
}

struct SupervisorNotification {
  SupervisorNotification() { supervisor_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); }
  ~SupervisorNotification() {
    const int fd = supervisor_fd;
    supervisor_fd = -1;
    if (fd >= 0) close(fd);
  }
};

const char* usage() {
  return tr("Usage: plainroot-pluginsd --run [--headless] [--config FILE]\n"
            "       plainroot-pluginsd --add-weather\n"
            "       plainroot-pluginsd --status | --stop\n"
            "       plainroot-pluginsd --check [--config FILE]");
}

void check(const Widget& widget) {
  if (widget.kind != Kind::visualizer) {
    check_widget(widget);
    return;
  }
  const auto bindings = evaluate_service(widget.service_script, {{"bar_count", widget.visualizer.bar_count}});
  if (bindings.at("bar_count") != std::to_string(widget.visualizer.bar_count))
    throw std::runtime_error("visualizer service returned an invalid bar count");
  plainroot_canvas_lua_options_v1 options{};
  options.struct_size = sizeof(options);
  std::unique_ptr<plainroot_canvas_lua_view, decltype(&plainroot_canvas_lua_view_destroy)>
      view(plainroot_canvas_lua_view_create_v1(&options), plainroot_canvas_lua_view_destroy);
  std::array<char, 512> error{};
  if (!view || plainroot_canvas_lua_view_load_v1(view.get(), widget.widget_script.c_str(),
      error.data(), error.size()) != PLAINROOT_CANVAS_LUA_RESULT_OK)
    throw std::runtime_error(error[0] ? error.data() : "unable to load visualizer widget");
}

struct Child {
  Child(std::string program, const Widget& widget)
      : executable(std::move(program)), id(widget.id), output(widget.output),
        forecast_key(widget.kind == Kind::weather ? forecast_url(widget) : "") {}
  explicit Child(std::string program)
      : executable(std::move(program)), id("clock"), output("default"), clock_package(true) {}

  std::string executable;
  std::string id;
  std::string output;
  std::string forecast_key;
  bool clock_package = false;
  pid_t pid = 0;
  Clock::time_point retry{};
  std::chrono::seconds retry_delay = 3s;
  bool restarting = false;
  int placement = -1;
  WidgetUpdate pending{};
  std::string pending_layout;
  std::optional<ForecastSnapshot> queued_forecast;
  std::size_t watch_index = 0;
};

void close_placement(Child& child) {
  if (child.placement >= 0) close(std::exchange(child.placement, -1));
  child.pending = {};
  child.pending_layout.clear();
  child.queued_forecast.reset();
}

int spawn(Child& child, const std::string& config) {
  int channel[2];
  if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, channel) < 0)
    return errno;
  char* args[]{child.executable.data(), const_cast<char*>("--config"),
               const_cast<char*>(config.c_str()),
               const_cast<char*>(child.clock_package ? "--clock-worker" : "--worker"),
               child.clock_package ? const_cast<char*>(worker_placement_flag) : child.id.data(),
               child.clock_package ? nullptr : const_cast<char*>(worker_placement_flag), nullptr};
  posix_spawn_file_actions_t actions;
  int error = posix_spawn_file_actions_init(&actions);
  pid_t pid{};
  if (error == 0) {
    error = posix_spawn_file_actions_adddup2(&actions, channel[1], worker_placement_fd);
    if (error == 0)
      error = posix_spawn(&pid, child.executable.c_str(), &actions, nullptr, args, environ);
    posix_spawn_file_actions_destroy(&actions);
  }
  close(channel[1]);
  if (error == 0) {
    child.pid = pid;
    child.placement = channel[0];
  } else close(channel[0]);
  return error;
}

void back_off(Child& child) {
  child.retry = Clock::now() + child.retry_delay;
  child.retry_delay = std::min(child.retry_delay * 2, 30s);
}

void start(Child& child, const std::string& config) {
  if (const int error = spawn(child, config); error != 0) {
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s (%d)\n", child.id.c_str(),
                 tr("Unable to start widget"), error);
    back_off(child);
  }
}

void publish_updates(Child& child, const LayoutChanges& changes,
                     bool clock_layout_changed, const WeatherService& weather) {
  if (child.placement < 0) return;
  if (child.clock_package) {
    if (clock_layout_changed) child.pending_layout = changes.config.string();
    if (child.pending_layout.empty()) return;
    const auto sent = send(child.placement, child.pending_layout.data(), child.pending_layout.size(),
                           MSG_NOSIGNAL);
    if (sent >= 0 || (errno != EINTR && errno != EAGAIN)) child.pending_layout.clear();
    return;
  }
  if (const auto update = changes.widgets.find(child.id); update != changes.widgets.end()) {
    child.pending.changes |= WidgetUpdate::placement_changed;
    child.pending.bounds = update->second;
  }
  if (const auto latest = weather.forecast(child.forecast_key);
      latest && latest != child.queued_forecast) {
    child.pending.changes |= WidgetUpdate::forecast_changed;
    child.pending.forecast = *latest;
    child.queued_forecast = latest;
  }
  if (child.pending.changes == 0) return;
  const auto sent = send(child.placement, &child.pending, sizeof(child.pending), MSG_NOSIGNAL);
  if (sent >= 0 || (errno != EINTR && errno != EAGAIN)) child.pending = {};
}

void restart_child(Child& child) {
  child.retry = Clock::now();
  child.retry_delay = 3s;
  if (child.pid > 0 && !child.restarting) {
    child.restarting = true;
    (void)kill(child.pid, SIGTERM);
  }
}

void stop_children(std::vector<Child>& children) {
  for (auto& child : children) {
    if (child.pid > 0) (void)kill(child.pid, SIGTERM);
    close_placement(child);
    child.retry = {};
    child.restarting = false;
  }
  const auto deadline = Clock::now() + 3s;
  while (Clock::now() < deadline) {
    bool live = false;
    for (auto& child : children) {
      if (child.pid <= 0) continue;
      const auto status = waitpid(child.pid, nullptr, WNOHANG);
      if (status == child.pid || (status < 0 && errno == ECHILD)) child.pid = 0;
      else live = true;
    }
    if (!live) return;
    std::this_thread::sleep_for(50ms);
  }
  for (auto& child : children) {
    if (child.pid <= 0) continue;
    (void)kill(child.pid, SIGKILL);
    while (waitpid(child.pid, nullptr, 0) < 0 && errno == EINTR) {}
    child.pid = 0;
  }
}

std::optional<bool> outputs_changed(plainroot_wayland_display* display) {
  if (!plainroot_wayland_display_dispatch(display, 0, nullptr, 0)) return std::nullopt;
  bool changed = false;
  plainroot_wayland_event_v1 event{};
  event.struct_size = sizeof(event);
  while (plainroot_wayland_display_next_event(display, &event))
    changed |= event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_ADDED ||
               event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_CHANGED ||
               event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_REMOVED;
  return changed;
}

Bounds output_bounds(plainroot_wayland_display* display, const std::string& name) {
  for (size_t i = 0; i < plainroot_wayland_display_output_count(display); ++i) {
    plainroot_wayland_output_v1 output{};
    output.struct_size = sizeof(output);
    if (plainroot_wayland_display_get_output(display, i, &output) &&
        (name == "default" || name == output.name) &&
        output.width_logical > 0 && output.height_logical > 0)
      return {0, 0, static_cast<int>(output.width_logical), static_cast<int>(output.height_logical)};
  }
  return {};
}

bool wait_for_activity(plainroot_wayland_display* display, sd_bus* bus,
                       int forecast_fd, std::vector<Child>& children,
                       Clock::time_point deadline,
                       std::vector<plainroot_wayland_poll_fd_v1>& watches) {
  using namespace std::chrono;
  watches.clear();
  watches.push_back({sizeof(watches[0]), supervisor_fd, PLAINROOT_WAYLAND_POLL_READABLE, 0});
  if (forecast_fd >= 0)
    watches.push_back({sizeof(watches[0]), forecast_fd, PLAINROOT_WAYLAND_POLL_READABLE, 0});
  if (bus) {
    const int events = sd_bus_get_events(bus);
    const int descriptor = sd_bus_get_fd(bus);
    if (events < 0 || descriptor < 0) {
      deadline = Clock::now();
    } else {
      uint32_t flags = 0;
      if (events & POLLIN) flags |= PLAINROOT_WAYLAND_POLL_READABLE;
      if (events & POLLOUT) flags |= PLAINROOT_WAYLAND_POLL_WRITABLE;
      if (events & POLLPRI) flags |= PLAINROOT_WAYLAND_POLL_PRIORITY;
      watches.push_back({sizeof(watches[0]), descriptor, flags, 0});
      std::uint64_t timeout = UINT64_MAX;
      if (sd_bus_get_timeout(bus, &timeout) >= 0 && timeout < UINT64_MAX)
        deadline = std::min(deadline, Clock::time_point(microseconds(timeout)));
    }
  }
  for (auto& child : children) {
    if (child.placement < 0) continue;
    child.watch_index = watches.size();
    uint32_t flags = PLAINROOT_WAYLAND_POLL_READABLE;
    if (child.pending.changes != 0 || !child.pending_layout.empty())
      flags |= PLAINROOT_WAYLAND_POLL_WRITABLE;
    watches.push_back({sizeof(watches[0]), child.placement, flags, 0});
  }
  const auto timeout = deadline == Clock::time_point::max() ? -1 :
      static_cast<int>(std::clamp<milliseconds::rep>(
          ceil<milliseconds>(deadline - Clock::now()).count(), 0,
          std::numeric_limits<int>::max()));
  if (!plainroot_wayland_display_dispatch_with_fds_v1(
          display, watches.data(), watches.size(), timeout, nullptr, 0))
    return false;
  for (auto& child : children) {
    if (child.placement < 0) continue;
    constexpr auto bad_channel = PLAINROOT_WAYLAND_POLL_ERROR |
        PLAINROOT_WAYLAND_POLL_HANGUP | PLAINROOT_WAYLAND_POLL_INVALID;
    if ((watches[child.watch_index].revents & bad_channel) != 0) close_placement(child);
  }
  return true;
}

int supervise(const std::vector<Widget>& widgets, const std::filesystem::path& config,
              const std::filesystem::path& destination, const Ready& ready = {}) {
  const SupervisorNotification notification;
  if (supervisor_fd < 0)
    throw std::runtime_error("unable to create widget supervisor notification");
  struct sigaction handler{};
  handler.sa_handler = supervisor_signal;
  sigemptyset(&handler.sa_mask);
  handler.sa_flags = SA_NOCLDSTOP;
  if (sigaction(SIGTERM, &handler, nullptr) < 0 ||
      sigaction(SIGINT, &handler, nullptr) < 0 ||
      sigaction(SIGCHLD, &handler, nullptr) < 0)
    throw std::runtime_error("unable to install process signal handlers");

  const auto executable = std::filesystem::read_symlink("/proc/self/exe");
  const auto overlay = executable.parent_path() / "plainroot-audio-visualizer-overlay";
  const auto program = [&](const Widget& widget) {
    return (widget.kind == Kind::visualizer ? overlay : executable).string();
  };
  std::vector<Child> children;
  children.reserve(widgets.size());
  std::set<std::string> clocks;
  for (const auto& widget : widgets) {
    if (widget.kind == Kind::clock) clocks.insert(widget.id);
    else children.emplace_back(program(widget), widget);
  }
  if (!clocks.empty()) children.emplace_back(executable.string());

  plainroot_wayland_display_options_v1 output_options{};
  output_options.struct_size = sizeof(output_options);
  plainroot_wayland_display* monitor = nullptr;
  if (!plainroot_wayland_display_create(&output_options, &monitor, nullptr, 0))
    throw std::runtime_error(tr("Cannot connect to the Wayland display."));
  std::unique_ptr<plainroot_wayland_display, decltype(&plainroot_wayland_display_destroy)>
      outputs(monitor, plainroot_wayland_display_destroy);
  if (!outputs_changed(outputs.get()).has_value())
    throw std::runtime_error(tr("Cannot connect to the Wayland display."));
  EditSession edit(config, destination, widgets, [&](const auto& name) {
    return output_bounds(outputs.get(), name);
  }, plainroot_wayland_display_file_descriptor(outputs.get()), supervisor_fd);
  std::unique_ptr<sd_bus, decltype(&sd_bus_unref)> bus(register_edit_session(edit), sd_bus_unref);
  if (ready && !bus) throw std::runtime_error(tr("Cannot connect to the session bus."));
  if (ready) ready();
  bool widgets_running = true;
  bool restack_pending = false;
  WeatherService weather;
  std::vector<plainroot_wayland_poll_fd_v1> watches;
  int result = 0;
  while (!stopping) {
    eventfd_t discarded{};
    (void)eventfd_read(supervisor_fd, &discarded);
    const auto reflow = outputs_changed(outputs.get());
    if (!reflow.has_value()) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", tr("The Wayland display connection closed."));
      result = 1;
      break;
    }
    if (*reflow && edit.enabled()) edit.set_enabled(false);
    edit.maintain_workspace();
    bool bus_pending = false;
    for (int i = 0; bus && i < 16; ++i) {
      const int status = sd_bus_process(bus.get(), nullptr);
      if (status < 0) {
        edit.set_enabled(false);
        bus.reset();
      }
      bus_pending = status > 0;
      if (status <= 0) break;
    }
    if (stopping || edit.shutdown_requested()) break;
    if (ready && !bus) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", tr("Cannot connect to the session bus."));
      result = 1;
      break;
    }
    auto changes = edit.take_changes();
    bool clock_layout_changed = false;
    if (!changes.removed.empty()) {
      for (const auto& id : changes.removed) clock_layout_changed |= clocks.erase(id) != 0;
      const auto removed_begin = std::stable_partition(children.begin(), children.end(),
          [&](const Child& child) {
            return child.clock_package ? !clocks.empty() : !changes.removed.contains(child.id);
          });
      std::vector<Child> removed(std::make_move_iterator(removed_begin),
                                 std::make_move_iterator(children.end()));
      children.erase(removed_begin, children.end());
      stop_children(removed);
    }
    for (const auto& [id, widget] : changes.placed) {
      if (widget.kind == Kind::clock) {
        if (clocks.empty()) children.emplace_back(executable.string());
        clocks.insert(id);
        clock_layout_changed = true;
        continue;
      }
      auto child = std::find_if(children.begin(), children.end(),
                                [&](const auto& item) { return !item.clock_package && item.id == id; });
      if (child == children.end()) {
        children.emplace_back(program(widget), widget);
      } else {
        changes.widgets.try_emplace(widget.id, *widget.bounds_percent);
        if (child->output != widget.output) {
          child->output = widget.output;
          restart_child(*child);
        }
      }
    }
    if (!clock_layout_changed) {
      clock_layout_changed = std::ranges::any_of(clocks, [&](const auto& id) {
        return changes.widgets.contains(id) || changes.reconfigured.contains(id);
      });
    }
    if (!edit.widgets_enabled()) {
      weather.update({});
      if (widgets_running) stop_children(children);
      widgets_running = false;
      const auto deadline = bus_pending ? Clock::now() : Clock::time_point::max();
      if (!wait_for_activity(outputs.get(), bus.get(), -1, children, deadline, watches)) {
        result = 1;
        break;
      }
      continue;
    }
    widgets_running = true;
    const auto active_config = changes.config.string();
    bool new_surface = false;
    auto deadline = bus_pending ? Clock::now() : Clock::time_point::max();
    WeatherService::Locations subscriptions;
    for (auto& child : children) {
      if (!child.clock_package) {
        if (const auto updated = changes.reconfigured.find(child.id);
            updated != changes.reconfigured.end()) {
          if (!child.forecast_key.empty()) child.forecast_key = forecast_url(updated->second);
          restart_child(child);
        } else if (*reflow) restart_child(child);
      }
      if (child.pid > 0) {
        while (widget_surface_became_ready(child.placement)) {
          new_surface = true;
          child.retry_delay = 3s;
        }
        int exit_status = 0;
        const auto waited = waitpid(child.pid, &exit_status, WNOHANG);
        if (waited == child.pid || (waited < 0 && errno == ECHILD)) {
          if (waited == child.pid && !child.restarting && WIFSIGNALED(exit_status)) {
            std::fprintf(stderr, "plainroot-pluginsd: %s: worker terminated by signal %d\n",
                         child.id.c_str(), WTERMSIG(exit_status));
          } else if (waited == child.pid && !child.restarting && WIFEXITED(exit_status) &&
                     WEXITSTATUS(exit_status) != 0) {
            std::fprintf(stderr, "plainroot-pluginsd: %s: worker exited with status %d\n",
                         child.id.c_str(), WEXITSTATUS(exit_status));
          }
          child.pid = 0;
          close_placement(child);
          if (!child.restarting) back_off(child);
          child.restarting = false;
        }
      }
      if (output_bounds(outputs.get(), child.output).width <= 0) continue;
      if (!child.forecast_key.empty()) subscriptions.insert(child.forecast_key);
      if (child.pid == 0 && !stopping) {
        if (Clock::now() >= child.retry) start(child, active_config);
        if (child.pid == 0) deadline = std::min(deadline, child.retry);
      }
    }
    weather.update(subscriptions);
    deadline = std::min(deadline, weather.next_deadline());
    for (auto& child : children)
      if (child.pid > 0 && !child.restarting)
        publish_updates(child, changes, clock_layout_changed, weather);
    restack_pending |= new_surface;
    if (restack_pending) {
      try { restack_pending = !edit.restack_editor(); }
      catch (const std::exception& ex) {
        restack_pending = false;
        std::fprintf(stderr, "plainroot-pluginsd: %s\n", ex.what());
      }
    }
    if (edit.enabled() || restack_pending)
      deadline = std::min(deadline, Clock::now() + 100ms);
    if (!wait_for_activity(outputs.get(), bus.get(), weather.notification_fd(),
                           children, deadline, watches)) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", tr("The Wayland display connection closed."));
      result = 1;
      break;
    }
  }
  edit.set_enabled(false);
  weather.update({});
  stop_children(children);
  return result;
}

enum class Mode { run, check, status, stop };

std::optional<Mode> command(std::string_view argument) {
  if (argument == "--run") return Mode::run;
  if (argument == "--check") return Mode::check;
  if (argument == "--status") return Mode::status;
  if (argument == "--stop") return Mode::stop;
  return std::nullopt;
}

int invalid_usage() {
  std::fprintf(stderr, "%s\n", usage());
  return 2;
}
}

int main(int argc, char** argv) {
  try {
    initialize_locale();
    if (argc == 2 && std::string_view(argv[1]) == "--add-weather") {
      if (plainroot_plugins_add_widget_v1(PLAINROOT_PLUGINS_WIDGET_WEATHER, "default") == PLAINROOT_PLUGINS_EDIT_OK)
        return 0;
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", tr("Unable to start widget"));
      return 1;
    }
    std::optional<Mode> mode;
    bool headless = false;
    bool clock_worker = false;
    std::filesystem::path config;
    std::string worker;
    int placement = -1;
    for (int i = 1; i < argc; ++i) {
      const std::string_view argument(argv[i]);
      if (argument == "--help") { std::puts(usage()); return 0; }
      if (argument == "--config" && i + 1 < argc) config = argv[++i];
      else if (argument == "--worker" && i + 1 < argc) worker = argv[++i];
      else if (argument == "--clock-worker") clock_worker = true;
      else if (argument == "--headless") headless = true;
      else if (argument == worker_placement_flag) placement = worker_placement_fd;
      else if (const auto requested = command(argument); requested && !mode) mode = requested;
      else return invalid_usage();
    }
    if (mode == Mode::status || mode == Mode::stop) {
      if (argc != 2) return invalid_usage();
      return mode == Mode::status ? daemon_status() : stop_daemon();
    }
    const bool worker_mode = clock_worker || !worker.empty();
    if ((headless && (mode == Mode::check || worker_mode)) ||
        (placement >= 0 && !worker_mode) || (worker_mode && mode) ||
        (clock_worker && !worker.empty()))
      return invalid_usage();
    const bool use_default = config.empty();
    if (use_default) config = default_config();
    config = std::filesystem::absolute(config);
    const auto widgets = load_config(config);
    if (clock_worker) return run_clock_widgets(widgets, placement);
    if (mode == Mode::check) {
      for (const auto& widget : widgets) {
        check(widget);
        std::printf("%s %s", widget.id.c_str(), widget.output.c_str());
        if (widget.bounds_percent) {
          const auto b = *widget.bounds_percent;
          std::printf(" %.2f%%,%.2f%% %.2f%%x%.2f%%", b.x, b.y, b.width, b.height);
        } else {
          const auto b = widget.legacy_bounds;
          std::printf(" %d,%d %dx%d", b.x, b.y, b.width, b.height);
        }
        switch (widget.kind) {
          case Kind::player: break;
          case Kind::clock: std::printf(" %s", widget.time_format.c_str()); break;
          case Kind::weather: std::printf(" %s", widget.location.c_str()); break;
          case Kind::visualizer: std::printf(" %d", widget.visualizer.bar_count); break;
        }
        std::puts("");
      }
      return 0;
    }
    if (!worker.empty()) return run_widget(find_widget(widgets, worker), placement);
    const auto destination = use_default ? user_config() : config;
    if (headless)
      return run_detached([&](const Ready& ready) { return supervise(widgets, config, destination, ready); });
    return supervise(widgets, config, destination);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
    return 1;
  }
}
