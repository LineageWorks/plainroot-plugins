#include "config.hpp"
#include "edit_session.hpp"
#include "localization.hpp"
#include "service.hpp"
#include "widget.hpp"

#include <plainroot/canvas_lua/canvas.h>
#include <plainroot/wayland/wayland.h>
#include <systemd/sd-bus.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/wait.h>
#include <thread>
#include <vector>

extern char** environ;

namespace {
using namespace plainroot::plugins::desktop;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

volatile std::sig_atomic_t stopping = 0;
void stop(int) { stopping = 1; }

const char* usage() {
  return tr("Usage: plainroot-plugins [--config FILE] [--check]");
}

void check(const Widget& widget) {
  if (widget.kind != Kind::visualizer) {
    check_widget(widget);
    return;
  }
  const auto bindings = evaluate_service(widget.service_script, {{"bar_count", widget.bar_count}});
  if (bindings.at("bar_count") != std::to_string(widget.bar_count))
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
  std::string executable;
  std::string id;
  pid_t pid = 0;
  Clock::time_point retry{};
  bool restarting = false;
};

void start(Child& child, const std::string& config, const std::string& mode) {
  char* args[]{child.executable.data(), const_cast<char*>("--config"),
               const_cast<char*>(config.c_str()), const_cast<char*>(mode.c_str()),
               child.id.data(), nullptr};
  pid_t pid{};
  const int error = posix_spawn(&pid, child.executable.c_str(), nullptr, nullptr, args, environ);
  if (error == 0) {
    child.pid = pid;
  } else {
    std::fprintf(stderr, "plainroot-plugins: %s: %s (%d)\n", child.id.c_str(),
                 tr("Unable to start widget"), error);
    child.retry = Clock::now() + 3s;
  }
}

void stop_children(std::vector<Child>& children) {
  for (const auto& child : children)
    if (child.pid > 0) (void)kill(child.pid, SIGTERM);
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
  for (const auto& child : children) {
    if (child.pid <= 0) continue;
    (void)kill(child.pid, SIGKILL);
    while (waitpid(child.pid, nullptr, 0) < 0 && errno == EINTR) {}
  }
}

bool outputs_changed(plainroot_wayland_display* display) {
  if (!display || !plainroot_wayland_display_dispatch(display, 0, nullptr, 0)) return false;
  bool changed = false;
  plainroot_wayland_event_v1 event{};
  event.struct_size = sizeof(event);
  while (plainroot_wayland_display_next_event(display, &event))
    changed |= event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_ADDED ||
               event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_CHANGED ||
               event.type == PLAINROOT_WAYLAND_EVENT_OUTPUT_REMOVED;
  return changed;
}

int supervise(const std::vector<Widget>& widgets, const std::filesystem::path& config,
              const std::filesystem::path& destination) {
  struct sigaction handler{};
  handler.sa_handler = stop;
  sigemptyset(&handler.sa_mask);
  if (sigaction(SIGTERM, &handler, nullptr) < 0 || sigaction(SIGINT, &handler, nullptr) < 0)
    throw std::runtime_error("unable to install process signal handlers");

  const auto executable = std::filesystem::read_symlink("/proc/self/exe");
  const auto overlay = executable.parent_path() / "plainroot-audio-visualizer-overlay";
  std::vector<Child> children;
  children.reserve(widgets.size());
  for (const auto& widget : widgets)
    children.push_back({(widget.kind == Kind::visualizer ? overlay : executable).string(), widget.id});

  EditSession edit(config, destination, widgets);
  std::unique_ptr<sd_bus, decltype(&sd_bus_unref)> bus(register_edit_session(edit), sd_bus_unref);
  plainroot_wayland_display_options_v1 output_options{};
  output_options.struct_size = sizeof(output_options);
  plainroot_wayland_display* monitor = nullptr;
  (void)plainroot_wayland_display_create(&output_options, &monitor, nullptr, 0);
  std::unique_ptr<plainroot_wayland_display, decltype(&plainroot_wayland_display_destroy)>
      outputs(monitor, plainroot_wayland_display_destroy);
  (void)outputs_changed(outputs.get());
  const std::string worker_option{"--worker"};
  while (!stopping) {
    for (int i = 0; bus && i < 16; ++i) {
      const int status = sd_bus_process(bus.get(), nullptr);
      if (status < 0) {
        edit.set_enabled(false);
        bus.reset();
      }
      if (status <= 0) break;
    }
    const auto changes = edit.take_changes();
    const auto active_config = changes.config.string();
    const bool reflow = outputs_changed(outputs.get());
    if (reflow && edit.enabled()) {
      edit.set_enabled(false);
      try { edit.set_enabled(true); }
      catch (const std::exception& error) { std::fprintf(stderr, "plainroot-plugins: %s\n", error.what()); }
    }
    for (auto& child : children) {
      if (reflow || changes.widgets.contains(child.id)) {
        child.retry = Clock::now();
        if (child.pid > 0 && !child.restarting) {
          child.restarting = true;
          (void)kill(child.pid, SIGTERM);
        }
      }
      if (child.pid > 0) {
        const auto status = waitpid(child.pid, nullptr, WNOHANG);
        if (status == child.pid || (status < 0 && errno == ECHILD)) {
          child.pid = 0;
          if (!child.restarting) child.retry = Clock::now() + 3s;
          child.restarting = false;
        }
      }
      if (child.pid == 0 && !stopping && Clock::now() >= child.retry)
        start(child, active_config, worker_option);
    }
    std::this_thread::sleep_for(100ms);
  }
  edit.set_enabled(false);
  stop_children(children);
  return 0;
}
}

int main(int argc, char** argv) {
  try {
    initialize_locale();
    bool validate = false;
    std::filesystem::path config;
    std::string worker;
    for (int i = 1; i < argc; ++i) {
      const std::string_view argument(argv[i]);
      if (argument == "--help") { std::puts(usage()); return 0; }
      if (argument == "--config" && i + 1 < argc) config = argv[++i];
      else if (argument == "--worker" && i + 1 < argc) worker = argv[++i];
      else if (argument == "--check") validate = true;
      else { std::fprintf(stderr, "%s\n", usage()); return 2; }
    }
    const bool use_default = config.empty();
    if (use_default) config = default_config();
    config = std::filesystem::absolute(config);
    const auto widgets = load_config(config);
    if (validate) {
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
          case Kind::clock: std::printf(" %s", widget.time_format.c_str()); break;
          case Kind::weather: std::printf(" %s", widget.location.c_str()); break;
          case Kind::visualizer: std::printf(" %d", widget.bar_count); break;
        }
        std::puts("");
      }
      return 0;
    }
    if (!worker.empty()) return run_widget(find_widget(widgets, worker));
    return supervise(widgets, config, use_default ? user_config() : config);
  } catch (const std::exception& error) {
    std::fprintf(stderr, "plainroot-plugins: %s\n", error.what());
    return 1;
  }
}
