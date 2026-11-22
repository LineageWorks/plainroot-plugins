#include "hyprland_edit_workspace.hpp"

#include "localization.hpp"

#include <plainroot/plugins/client.h>
#include <jansson.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <tuple>
#include <unistd.h>

namespace plainroot::plugins::desktop {
namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Json = std::unique_ptr<json_t, decltype(&json_decref)>;

struct Socket {
  int fd;
  ~Socket() { if (fd >= 0) close(fd); }
};

pid_t peer(int fd) {
  struct ucred credentials{};
  socklen_t length = sizeof(credentials);
  return fd >= 0 &&
      getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) == 0 &&
      credentials.uid == getuid() ? credentials.pid : 0;
}

bool wait_for(int fd, short events, Clock::time_point deadline) {
  while (Clock::now() < deadline) {
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    pollfd pending{fd, events, 0};
    const auto ready = poll(&pending, 1, std::max(0L, remaining.count()));
    if (ready > 0) return (pending.revents & (events | POLLHUP)) != 0;
    if (ready == 0 || errno != EINTR) break;
  }
  return false;
}

std::string_view text(const json_t* value) {
  const auto* bytes = json_string_value(value);
  return bytes ? std::string_view(bytes, json_string_length(value)) : std::string_view{};
}

std::string_view name(const json_t* object) {
  return text(json_object_get(object, "name"));
}

std::string lua_string(std::string_view value) {
  std::string literal = "\"";
  for (const unsigned char byte : value) {
    if (byte == '"' || byte == '\\') {
      literal += '\\';
      literal += static_cast<char>(byte);
    } else if (byte < 32) {
      char escape[5]{};
      std::snprintf(escape, sizeof(escape), "\\%03u", static_cast<unsigned>(byte));
      literal += escape;
    } else {
      literal += static_cast<char>(byte);
    }
  }
  literal += '"';
  return literal;
}

std::string workspace_selector(const json_t* workspace) {
  const auto id = json_integer_value(json_object_get(workspace, "id"));
  if (id > 0) return std::to_string(id);
  const auto label = name(workspace);
  return label.empty() ? std::string{} : "name:" + std::string(label);
}

const char* restore_lua = R"lua(
local function monitor(name)
  for _, m in ipairs(hl.get_monitors()) do
    if m.name == name then return m end
  end
end
local function workspace_name(workspace)
  return workspace and workspace.name or ""
end
local function restore(s, restore_submap)
  if s.subscription then s.subscription:remove() end
  if restore_submap then
    local r = hl.dispatch(hl.dsp.submap(s.previous_submap))
    if not r.ok then hl.dispatch(hl.dsp.submap("reset")) end
  end
  if s.binding then s.binding:remove() end
  local target = monitor(s.output)
  if target then
    local owns_workspace = workspace_name(target.active_special_workspace) == "special:" .. s.special or
        workspace_name(target.active_workspace) == s.base
    if owns_workspace or s.entered then
      local active = hl.get_active_monitor()
      if not active or active.name ~= target.name then hl.dispatch(hl.dsp.focus({monitor=target})) end
      if workspace_name(target.active_special_workspace) == "special:" .. s.special then
        hl.dispatch(hl.dsp.workspace.toggle_special(s.special))
      end
      if workspace_name(target.active_workspace) ~= s.previous_name then
        hl.dispatch(hl.dsp.focus({workspace=s.previous}))
      end
      if s.previous_special ~= "" and
          workspace_name(target.active_special_workspace) ~= s.previous_special then
        hl.dispatch(hl.dsp.focus({workspace=s.previous_special}))
      end
    end
  end
  local focused = monitor(s.previous_output)
  local active = hl.get_active_monitor()
  if focused and (not active or active.name ~= focused.name) then
    hl.dispatch(hl.dsp.focus({monitor=focused}))
  end
end
)lua";

// The compositor owns the timeout so a crashed daemon cannot leave the submap locked.
const char* enter_lua = R"lua(
local global = _G.plainroot_widget_edit_workspace
if not global then
  global = {}
  _G.plainroot_widget_edit_workspace = global
end
local function dispatch(action)
  local result = hl.dispatch(action)
  assert(result.ok, result.error)
end
local function keep_workspace(s)
  local target = monitor(s.output)
  assert(target, "widget editor output disappeared")
  local active = hl.get_active_monitor()
  if not active or active.name ~= target.name then dispatch(hl.dsp.focus({monitor=target})) end
  if workspace_name(target.active_workspace) ~= s.base then
    dispatch(hl.dsp.focus({workspace="name:" .. s.base}))
  end
  if workspace_name(target.active_special_workspace) ~= "special:" .. s.special then
    dispatch(hl.dsp.focus({workspace="special:" .. s.special}))
  end
  if not s.owns_submap then dispatch(hl.dsp.submap(s.special)) end
end
function global.release()
  local active = global.active
  global.active = nil
  global.timer:set_enabled(false)
  if active then restore(active, active.owns_submap) end
end
if not global.timer then
  global.timer = hl.timer(function()
    local active = global.active
    if not active then return end
    active.remaining = active.remaining - 1
    if active.remaining <= 0 or not pcall(keep_workspace, active) then global.release() end
  end, {timeout=100, type="repeat"})
end
assert(not global.active, "widget edit workspace already owned")
global.active = state
state.remaining = 50
global.timer:set_enabled(true)
local ok, reason = pcall(function()
  state.subscription = hl.on("keybinds.submap", function(name)
    state.owns_submap = name == state.special
  end)
  hl.define_submap(state.special, function()
    state.binding = hl.bind("catchall", hl.dsp.no_op(), {non_consuming=true})
  end)
  keep_workspace(state)
  state.entered = true
end)
if not ok then
  global.release()
  error(reason)
end
)lua";

bool ok(std::string_view response) {
  return response == "ok" || response == "ok\n";
}
}

HyprlandEditWorkspace::HyprlandEditWorkspace(int display_fd) {
  const auto* runtime = std::getenv("XDG_RUNTIME_DIR");
  const auto* instance = std::getenv("HYPRLAND_INSTANCE_SIGNATURE");
  if (!runtime || runtime[0] != '/' || !instance || !*instance ||
      std::string_view(instance).find_first_not_of(
          "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string_view::npos)
    return;
  compositor_pid_ = peer(display_fd);
  if (compositor_pid_ > 0)
    socket_ = std::filesystem::path(runtime) / "hypr" / instance / ".socket.sock";
}

HyprlandEditWorkspace::~HyprlandEditWorkspace() { leave(); }

std::string HyprlandEditWorkspace::request(std::string_view command) const {
  if (socket_.empty()) return {};
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (socket_.native().size() >= sizeof(address.sun_path)) return {};
  std::memcpy(address.sun_path, socket_.c_str(), socket_.native().size() + 1);
  const Socket socket{::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)};
  if (socket.fd < 0) return {};
  const auto deadline = Clock::now() + 350ms;
  if (connect(socket.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 &&
      (errno != EINPROGRESS || !wait_for(socket.fd, POLLOUT, deadline))) return {};
  // Staged and nested Wayland sessions can inherit the host's Hyprland signature.
  if (peer(socket.fd) != compositor_pid_) return {};
  while (!command.empty() && wait_for(socket.fd, POLLOUT, deadline)) {
    const auto sent = send(socket.fd, command.data(), command.size(), MSG_NOSIGNAL);
    if (sent > 0) command.remove_prefix(static_cast<size_t>(sent));
    else if (sent == 0 || (errno != EINTR && errno != EAGAIN)) return {};
  }
  if (!command.empty()) return {};
  shutdown(socket.fd, SHUT_WR);
  std::array<char, 4096> buffer{};
  std::string reply;
  while (wait_for(socket.fd, POLLIN, deadline)) {
    const auto got = recv(socket.fd, buffer.data(), buffer.size(), 0);
    if (got == 0) return reply;
    if (got > 0) {
      if (reply.size() + got > 256 * 1024) return {};
      reply.append(buffer.data(), static_cast<size_t>(got));
    } else if (errno != EINTR && errno != EAGAIN) return {};
  }
  return {};
}

void HyprlandEditWorkspace::enter(const std::vector<Widget>& widgets, const std::string& output) {
  if (!state_.empty() || socket_.empty()) return;
  const auto response = request("j/monitors");
  const Json monitors(json_loadb(response.data(), response.size(), 0, nullptr), json_decref);
  if (!json_is_array(monitors.get())) return;
  const auto submap_response = request("j/submap");
  const Json submap(json_loadb(submap_response.data(), submap_response.size(), JSON_DECODE_ANY, nullptr),
                    json_decref);
  if (!json_is_string(submap.get()) ||
      !ok(request("/eval assert(hl.timer and hl.define_submap and hl.dsp.workspace.toggle_special)"))) return;

  const json_t* focused = nullptr;
  const json_t* first = nullptr;
  const json_t* target = nullptr;
  const auto position = [](const json_t* monitor) {
    return std::tuple{json_integer_value(json_object_get(monitor, "x")),
                      json_integer_value(json_object_get(monitor, "y")),
                      json_integer_value(json_object_get(monitor, "id"))};
  };
  size_t index;
  json_t* item;
  json_array_foreach(monitors.get(), index, item) {
    if (name(item).empty() || json_is_true(json_object_get(item, "disabled"))) continue;
    if (!first || position(item) < position(first)) first = item;
    if (json_is_true(json_object_get(item, "focused"))) focused = item;
    if (name(item) == output) target = item;
  }
  if (!focused) focused = first;
  if (!focused) return;
  if (!target) {
    const auto has_widget = [&](const json_t* monitor) {
      return std::any_of(widgets.begin(), widgets.end(), [&](const Widget& widget) {
        return widget.output == name(monitor) || (widget.output == "default" && monitor == first);
      });
    };
    if (has_widget(focused)) target = focused;
    else json_array_foreach(monitors.get(), index, item) {
      if (!json_is_true(json_object_get(item, "disabled")) && has_widget(item)) {
        target = item;
        break;
      }
    }
  }
  if (!target) return;
  const auto* previous = json_object_get(target, "activeWorkspace");
  const auto selector = workspace_selector(previous);
  if (selector.empty()) return;

  submap_ = PLAINROOT_PLUGINS_EDIT_WORKSPACE_PREFIX + std::to_string(getpid()) + "-" +
      std::to_string(Clock::now().time_since_epoch().count());
  state_ = "{output=" + lua_string(name(target)) + ",previous_output=" + lua_string(name(focused)) +
      ",previous_name=" + lua_string(name(previous)) + ",previous=" + lua_string(selector) +
      ",previous_special=" + lua_string(name(json_object_get(target, "specialWorkspace"))) +
      ",previous_submap=" + lua_string(text(submap.get()) == "default" ? "reset" : text(submap.get())) +
      ",special=" + lua_string(submap_) + ",base=" + lua_string(submap_ + "-base") + "}";
  const auto started = request("/eval local state=" + state_ + "\n" + restore_lua + enter_lua);
  if (!ok(started)) {
    leave();
    if (!started.empty()) std::fprintf(stderr, "plainroot-pluginsd: Hyprland: %s\n", started.c_str());
    throw std::runtime_error(tr("Could not open the widget edit workspace."));
  }
  next_renewal_ = Clock::now() + 750ms;
}

void HyprlandEditWorkspace::leave() noexcept {
  if (state_.empty()) return;
  try {
    const auto state = "local state=" + state_ + "\n";
    const auto current = request("j/submap");
    const auto owned = current == lua_string(submap_) + "\n" || current == lua_string(submap_);
    (void)request("/eval " + state + restore_lua + R"lua(
local global = _G.plainroot_widget_edit_workspace
if global and global.active and global.active.special == state.special then
  global.release()
else
  restore(state, )lua" + (owned ? "true" : "false") + R"lua()
end
)lua");
  } catch (...) {
    // The compositor lease also restores the workspace if IPC has disappeared.
  }
  state_.clear();
  submap_.clear();
}

bool HyprlandEditWorkspace::renew() {
  if (state_.empty() || Clock::now() < next_renewal_) return true;
  next_renewal_ = Clock::now() + 750ms;
  return ok(request("/eval local s = _G.plainroot_widget_edit_workspace;"
      " assert(s and s.active and s.active.special == " + lua_string(submap_) +
      "); s.active.remaining = 50"));
}
}
