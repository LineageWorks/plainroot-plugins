#include "config.hpp"

#include <plainroot/config/config.hpp>
#include <plainroot/core/filesystem.hpp>
#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>

namespace plainroot::plugins::desktop {
namespace fs = std::filesystem;
namespace {
struct Package {
  const char* id;
  const char* directory;
  const char* widget;
  Kind kind;
};
constexpr Package packages[]{
    {"org.plainroot.clock", "clock", "clock", Kind::clock},
    {"org.plainroot.weather", "weather", "forecast", Kind::weather},
    {"org.plainroot.sound-visualizer", "sound-visualizer", "bars", Kind::visualizer},
};

fs::path distributed_data() {
  std::error_code error;
  const auto binary = fs::read_symlink("/proc/self/exe", error);
  const fs::path data_dir(PLAINROOT_PLUGIN_DATA_DIR);
  if (!error && !data_dir.is_absolute()) {
    const auto adjacent = binary.parent_path().parent_path() / data_dir;
    if (fs::is_directory(adjacent / "packages")) return adjacent;
  }
  const auto source = fs::path(PLAINROOT_PLUGIN_SOURCE_DIR);
  if (!error && binary.string().starts_with((source.parent_path() / "build").string() + "/"))
    return source;
  if (fs::is_directory(fs::path(PLAINROOT_PLUGIN_INSTALL_DIR) / "packages"))
    return PLAINROOT_PLUGIN_INSTALL_DIR;
  return source;
}

std::string field(json_t* node, const char* key) {
  auto* value = json_object_get(node, key);
  const char* string = json_string_value(value);
  if (string == nullptr || json_string_length(value) == 0 ||
      json_string_length(value) > 128 ||
      std::string_view(string).size() != json_string_length(value))
    throw std::runtime_error(std::string("invalid string field: ") + key);
  return string;
}

int integer(json_t* node, const char* key, int minimum, int maximum) {
  auto* value = json_object_get(node, key);
  const auto number = json_integer_value(value);
  if (!json_is_integer(value) || number < minimum || number > maximum)
    throw std::runtime_error(std::string("invalid integer field: ") + key);
  return static_cast<int>(number);
}

double coordinate(json_t* node, const char* key, double limit) {
  auto* value = json_object_get(node, key);
  const double number = json_number_value(value);
  if (!json_is_number(value) || !std::isfinite(number) || std::abs(number) > limit)
    throw std::runtime_error(std::string("invalid coordinate: ") + key);
  return number;
}

fs::path resource(const fs::path& package, std::string_view filename, std::string_view suffix) {
  const fs::path relative(filename);
  if (relative.has_parent_path() || !filename.ends_with(suffix) ||
      filename.size() <= suffix.size())
    throw std::runtime_error("invalid widget or service filename");
  const auto resolved = fs::canonical(package / relative);
  if (resolved.parent_path() != fs::canonical(package) || !fs::is_regular_file(resolved))
    throw std::runtime_error("plugin resource escapes its package");
  return resolved;
}

void load_manifest(const Package& definition, Widget& widget) {
  const auto package = package_root() / definition.directory;
  plainroot::config::Document document;
  std::string error;
  if (!plainroot::config::Document::load_lua((package / "plugin.lua").string(), &document, &error))
    throw std::runtime_error(error);
  const auto root = document.root();
  int64_t version{};
  if (!root.get("api_version").integer(&version) || version != 1 ||
      root.get("id").string() != definition.id)
    throw std::runtime_error("invalid plugin manifest: " + package.string());
  const auto view = root.get("widgets").get(definition.widget);
  const auto service = root.get("services").get(view.get("service").string());
  widget.widget_script = resource(package, view.get("script").string(), ".widget.lua");
  widget.service_script = resource(package, service.get("script").string(), ".service.lua");
}
}

fs::path package_root() {
  return distributed_data() / "packages";
}

fs::path default_config() {
  fs::path home;
  if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && fs::path(xdg).is_absolute())
    home = xdg;
  else if (const auto* user = std::getenv("HOME"); user && fs::path(user).is_absolute())
    home = fs::path(user) / ".config";
  if (!home.empty()) {
    const auto config = home / "plainroot/plugins/desktop.json";
    if (fs::exists(config)) return config;
  }
  const auto data = distributed_data();
  const auto installed = data / "desktop.json";
  return fs::exists(installed) ? installed : data / "config/desktop.json";
}

std::vector<Widget> load_config(const fs::path& path) {
  plainroot::core::filesystem::Buffer buffer;
  if (plainroot::core::filesystem::read_utf8(path.string(), buffer, {65536}) != PLAINROOT_CORE_FS_OK)
    throw std::runtime_error("unable to read desktop config: " + path.string());
  json_error_t error{};
  std::unique_ptr<json_t, decltype(&json_decref)> root(
      json_loadb(buffer.text().data(), buffer.text().size(), JSON_REJECT_DUPLICATES, &error), json_decref);
  if (!root) throw std::runtime_error(error.text);
  integer(root.get(), "version", 1, 1);
  const auto* entries = json_object_get(root.get(), "widgets");
  if (!json_is_array(entries) || json_array_size(entries) == 0 || json_array_size(entries) > 16)
    throw std::runtime_error("desktop config requires 1–16 widget instances");
  std::vector<Widget> widgets;
  std::set<std::string> ids;
  bool visualizer_added = false;
  for (size_t i = 0; i < json_array_size(entries); ++i) {
    auto* entry = json_array_get(entries, i);
    const auto plugin = field(entry, "plugin");
    const auto view = field(entry, "widget");
    const auto* package = std::find_if(std::begin(packages), std::end(packages), [&](const auto& p) {
      return plugin == p.id && view == p.widget;
    });
    if (package == std::end(packages)) throw std::runtime_error("unknown built-in widget: " + plugin + "/" + view);
    Widget widget{};
    widget.kind = package->kind;
    widget.id = field(entry, "id");
    if (widget.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos ||
        !ids.insert(widget.id).second)
      throw std::runtime_error("invalid or duplicate widget ID: " + widget.id);
    widget.output = field(entry, "output");
    auto* bounds = json_object_get(entry, "bounds");
    widget.x = integer(bounds, "x", 0, 16384);
    widget.y = integer(bounds, "y", 0, 16384);
    widget.width = integer(bounds, "width", 32, 16384);
    widget.height = integer(bounds, "height", 32, 16384);
    auto* settings = json_object_get(entry, "settings");
    switch (widget.kind) {
      case Kind::clock:
        widget.time_format = field(settings, "time_format");
        if (widget.time_format != "24h" && widget.time_format != "12h")
          throw std::runtime_error("time_format must be 24h or 12h");
        break;
      case Kind::weather:
        widget.location = field(settings, "location");
        widget.latitude = coordinate(settings, "latitude", 90.0);
        widget.longitude = coordinate(settings, "longitude", 180.0);
        break;
      case Kind::visualizer:
        if (visualizer_added) throw std::runtime_error("only one visualizer instance is supported");
        visualizer_added = true;
        widget.bar_count = integer(settings, "bar_count", 1, 1024);
        break;
    }
    load_manifest(*package, widget);
    widgets.push_back(std::move(widget));
  }
  return widgets;
}

const Widget& find_widget(const std::vector<Widget>& widgets, const std::string& id) {
  const auto it = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) { return w.id == id; });
  if (it == widgets.end()) throw std::runtime_error("unknown widget instance: " + id);
  return *it;
}
}
