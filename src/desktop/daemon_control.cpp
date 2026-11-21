#include "daemon_control.hpp"

#include "../edit_protocol.h"
#include "localization.hpp"

#include <systemd/sd-bus.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <memory>
#include <poll.h>
#include <signal.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/socket.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace plainroot::plugins::desktop {
namespace {
using namespace std::chrono_literals;
using Bus = std::unique_ptr<sd_bus, decltype(&sd_bus_unref)>;
using Message = std::unique_ptr<sd_bus_message, decltype(&sd_bus_message_unref)>;

class Fd final {
 public:
  explicit Fd(int fd) : fd_(fd) {}
  ~Fd() { close(); }
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  int get() const { return fd_; }
  void close() {
    if (fd_ >= 0) ::close(std::exchange(fd_, -1));
  }

 private:
  int fd_;
};

Bus open_bus() {
  sd_bus* bus = nullptr;
  if (sd_bus_open_user(&bus) < 0)
    throw std::runtime_error(tr("Cannot connect to the session bus."));
  sd_bus_set_method_call_timeout(bus, 5'000'000);
  return Bus(bus, sd_bus_unref);
}

std::string name_owner(sd_bus* bus, const char* name) {
  sd_bus_message* raw = nullptr;
  sd_bus_error error = SD_BUS_ERROR_NULL;
  const int result = sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
      "org.freedesktop.DBus", "GetNameOwner", &error, &raw, "s", name);
  const Message reply(raw, sd_bus_message_unref);
  const bool absent = sd_bus_error_has_name(&error, SD_BUS_ERROR_NAME_HAS_NO_OWNER);
  sd_bus_error_free(&error);
  if (absent) return {};
  const char* owner = nullptr;
  if (result < 0 || sd_bus_message_read(reply.get(), "s", &owner) <= 0)
    throw std::runtime_error(tr("Cannot determine whether the widget host is running."));
  return owner;
}

std::filesystem::path log_path() {
  const auto* runtime = std::getenv("XDG_RUNTIME_DIR");
  if (!runtime || !std::filesystem::path(runtime).is_absolute())
    throw std::runtime_error(tr("Set XDG_RUNTIME_DIR to run the widget host in the background."));
  return std::filesystem::path(runtime) / "plainroot-pluginsd.log";
}

void prepare_stdio(const Fd& input, const Fd& log) {
  if (setsid() < 0 || dup2(input.get(), STDIN_FILENO) < 0 ||
      dup2(log.get(), STDOUT_FILENO) < 0 || dup2(log.get(), STDERR_FILENO) < 0)
    throw std::system_error(errno, std::generic_category(), tr("Cannot detach the widget host."));
}

// Use descriptors above stderr so redirection also works with closed stdio.
int open_daemon_file(const std::filesystem::path& path, int flags) {
  const Fd file(open(path.c_str(), flags | O_CLOEXEC, 0600));
  if (file.get() < 0) throw std::system_error(errno, std::generic_category(), path.string());
  const int fd = fcntl(file.get(), F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
  if (fd < 0) throw std::system_error(errno, std::generic_category(), path.string());
  return fd;
}

bool send_ready_byte(int fd) {
  const char ready = 1;
  ssize_t count;
  do { count = send(fd, &ready, 1, MSG_NOSIGNAL); } while (count < 0 && errno == EINTR);
  return count == 1;
}

bool receive_ready_byte(int fd) {
  char ready = 0;
  ssize_t count;
  do { count = recv(fd, &ready, 1, 0); } while (count < 0 && errno == EINTR);
  return count == 1 && ready == 1;
}
}

int run_detached(const std::function<int(const Ready&)>& run) {
  const auto path = log_path();
  Fd input(open_daemon_file("/dev/null", O_RDONLY));
  Fd log(open_daemon_file(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_NONBLOCK));
  int descriptors[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, descriptors) < 0)
    throw std::system_error(errno, std::generic_category(), tr("Cannot detach the widget host."));
  Fd launcher(descriptors[0]);
  Fd daemon(fcntl(descriptors[1], F_DUPFD_CLOEXEC, STDERR_FILENO + 1));
  const int duplicate_error = errno;
  close(descriptors[1]);
  if (daemon.get() < 0)
    throw std::system_error(duplicate_error, std::generic_category(), tr("Cannot detach the widget host."));

  const pid_t child = fork();
  if (child < 0) throw std::system_error(errno, std::generic_category(), tr("Cannot detach the widget host."));
  if (child == 0) {
    launcher.close();
    try {
      prepare_stdio(input, log);
      input.close();
      log.close();
      const int result = run([&] {
        // Wait for the launcher to accept startup before spawning any widgets.
        if (!send_ready_byte(daemon.get()) || !receive_ready_byte(daemon.get()))
          throw std::runtime_error(tr("Cannot report widget host startup."));
        daemon.close();
      });
      _exit(result);
    } catch (const std::exception& error) {
      std::fprintf(stderr, "plainroot-pluginsd: %s\n", error.what());
      _exit(1);
    }
  }

  daemon.close();
  input.close();
  log.close();
  pollfd notifier{launcher.get(), POLLIN, 0};
  int state;
  do { state = poll(&notifier, 1, 10000); } while (state < 0 && errno == EINTR);
  if (state > 0 && (notifier.revents & POLLIN) != 0 &&
      receive_ready_byte(launcher.get()) && send_ready_byte(launcher.get())) return 0;
  launcher.close();
  if (state <= 0) (void)kill(child, SIGKILL);
  while (waitpid(child, nullptr, 0) < 0 && errno == EINTR) {}
  std::fputs("plainroot-pluginsd: ", stderr);
  std::fprintf(stderr, tr("Unable to start the widget host in the background. Log: %s\n"), path.c_str());
  return 1;
}

int daemon_status() {
  const auto bus = open_bus();
  const bool running = !name_owner(bus.get(), PLAINROOT_PLUGINS_BUS_NAME).empty();
  std::puts(running ? tr("plainroot-pluginsd is running.") : tr("plainroot-pluginsd is not running."));
  return running ? 0 : 3;
}

int stop_daemon() {
  const auto bus = open_bus();
  const auto owner = name_owner(bus.get(), PLAINROOT_PLUGINS_BUS_NAME);
  if (owner.empty()) {
    std::puts(tr("plainroot-pluginsd is not running."));
    return 0;
  }

  const int request = sd_bus_call_method(bus.get(), owner.c_str(), PLAINROOT_PLUGINS_BUS_PATH,
      PLAINROOT_PLUGINS_BUS_INTERFACE, PLAINROOT_PLUGINS_SHUTDOWN, nullptr, nullptr, "");
  if (request < 0 && !name_owner(bus.get(), owner.c_str()).empty())
    throw std::runtime_error(tr("The widget host did not accept the stop request."));
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  do {
    if (name_owner(bus.get(), owner.c_str()).empty()) {
      std::puts(tr("plainroot-pluginsd stopped."));
      return 0;
    }
    std::this_thread::sleep_for(50ms);
  } while (std::chrono::steady_clock::now() < deadline);
  throw std::runtime_error(tr("The widget host did not stop in time."));
}
}
