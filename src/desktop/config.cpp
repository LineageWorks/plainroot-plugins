#include "config.hpp"
#include <plainroot/plugins/client.h>

#include <plainroot/config/config.hpp>
#include <plainroot/core/filesystem.hpp>
#include <plainroot/core/filesystem_atomic_writer.hpp>
#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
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
  plainroot_plugins_widget_v1 type;
};
constexpr Package packages[]{
    {"org.plainroot.clock", "clock", "clock", Kind::clock, PLAINROOT_PLUGINS_WIDGET_CLOCK},
    {"org.plainroot.weather", "weather", "forecast", Kind::weather, PLAINROOT_PLUGINS_WIDGET_WEATHER},
    {"org.plainroot.sound-visualizer", "sound-visualizer", "bars", Kind::visualizer, PLAINROOT_PLUGINS_WIDGET_VISUALIZER},
    {"org.plainroot.player", "player", "player", Kind::player, PLAINROOT_PLUGINS_WIDGET_PLAYER},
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

std::string field(const json_t* node, const char* key, size_t limit = 128) {
  auto* value = json_object_get(node, key);
  const char* string = json_string_value(value);
  if (string == nullptr || json_string_length(value) == 0 ||
      json_string_length(value) > limit ||
      std::string_view(string).size() != json_string_length(value))
    throw std::runtime_error(std::string("invalid string field: ") + key);
  return string;
}

int integer(const json_t* node, const char* key, int minimum, int maximum) {
  auto* value = json_object_get(node, key);
  const auto number = json_integer_value(value);
  if (!json_is_integer(value) || number < minimum || number > maximum)
    throw std::runtime_error(std::string("invalid integer field: ") + key);
  return static_cast<int>(number);
}

double coordinate(const json_t* node, const char* key, double limit) {
  auto* value = json_object_get(node, key);
  const double number = json_number_value(value);
  if (!json_is_number(value) || !std::isfinite(number) || std::abs(number) > limit)
    throw std::runtime_error(std::string("invalid coordinate: ") + key);
  return number;
}

double percent(json_t* node, const char* key, double minimum) {
  const double value = coordinate(node, key, 100.0);
  if (value < minimum) throw std::runtime_error(std::string("invalid bounds percentage: ") + key);
  return value;
}

using Json = std::unique_ptr<json_t, decltype(&json_decref)>;
Json parse_layout(std::string_view content) {
  json_error_t error{};
  Json root(json_loadb(content.data(), content.size(), JSON_REJECT_DUPLICATES, &error), json_decref);
  if (!root) throw std::runtime_error(error.text);
  return root;
}

fs::path resource(const fs::path& package, std::string_view filename, std::string_view suffix) {
  const fs::path relative(filename);
  if (relative.has_parent_path() || !filename.ends_with(suffix) ||
      filename.size() <= suffix.size())
    throw std::runtime_error("invalid plugin resource filename");
  const auto resolved = fs::canonical(package / relative);
  if (resolved.parent_path() != fs::canonical(package) || !fs::is_regular_file(resolved))
    throw std::runtime_error("plugin resource escapes its package");
  return resolved;
}

bool valid_package_id(std::string_view id) {
  return std::ranges::count(id, '.') >= 2 && id.front() != '.' && id.back() != '.' &&
      id.find("..") == id.npos &&
      id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.") == id.npos;
}

std::vector<fs::path> external_package_roots() {
  std::vector<fs::path> roots;
  const auto absolute_env = [](const char* key) {
    const auto* value = std::getenv(key);
    const fs::path path = value ? value : "";
    return path.is_absolute() ? path : fs::path{};
  };
  auto user_data = absolute_env("XDG_DATA_HOME");
  if (user_data.empty()) {
    const auto home = absolute_env("HOME");
    if (!home.empty()) user_data = home / ".local/share";
  }
  if (!user_data.empty()) roots.push_back(user_data / "plainroot/plugins/packages");

  const auto* value = std::getenv("XDG_DATA_DIRS");
  std::string_view paths = value && *value ? value : "/usr/local/share:/usr/share";
  while (!paths.empty()) {
    const auto split = paths.find(':');
    const fs::path directory(paths.substr(0, split));
    if (directory.is_absolute()) roots.push_back(directory / "plainroot-plugins/packages");
    if (split == paths.npos) break;
    paths.remove_prefix(split + 1);
  }
  roots.push_back(package_root());
  return roots;
}

fs::path external_package(std::string_view id) {
  if (!valid_package_id(id)) throw std::runtime_error("invalid plugin package ID: " + std::string(id));
  for (const auto& root : external_package_roots()) {
    const auto candidate = root / id;
    std::error_code error;
    const auto status = fs::symlink_status(candidate, error);
    if (error || !fs::exists(status)) continue;
    if (!fs::is_directory(status))
      throw std::runtime_error("invalid plugin package directory: " + candidate.string());
    return candidate;
  }
  throw std::runtime_error("plugin package is not installed: " + std::string(id));
}

void load_manifest(const fs::path& package, std::string_view id, std::string_view widget_name,
                   bool external, Widget& widget) {
  plainroot::config::Document document;
  std::string error;
  const auto manifest = resource(package, "plugin.lua", ".lua");
  if (!plainroot::config::Document::load_lua(manifest.string(), &document, &error))
    throw std::runtime_error(error);
  const auto root = document.root();
  int64_t version{};
  if (!root.get("api_version").integer(&version) || version != 1 || root.get("id").string() != id ||
      (external && root.get("runtime").string() != "clock"))
    throw std::runtime_error("invalid plugin manifest: " + manifest.string());
  const auto view = root.get("widgets").get(widget_name);
  if (view.type() != PLAINROOT_CONFIG_VALUE_OBJECT)
    throw std::runtime_error("unknown plugin widget: " + std::string(id) + "/" + std::string(widget_name));
  widget.package = manifest.parent_path();
  if (!external && id == "org.plainroot.player") {
    if (view.get("runtime").string() != "native")
      throw std::runtime_error("invalid native Player manifest: " + manifest.string());
    return;
  }
  const auto service_name = view.get("service").string();
  const auto service = root.get("services").get(service_name);
  if (service_name.empty() || service.type() != PLAINROOT_CONFIG_VALUE_OBJECT)
    throw std::runtime_error("unknown plugin service: " + std::string(id) + "/" + std::string(service_name));
  widget.widget_script = resource(package, view.get("script").string(), ".widget.lua");
  widget.service_script = resource(package, service.get("script").string(), ".service.lua");
}
}

fs::path package_root() {
  return distributed_data() / "packages";
}

fs::path user_config() {
  fs::path home;
  if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && fs::path(xdg).is_absolute())
    home = xdg;
  else if (const auto* user = std::getenv("HOME"); user && fs::path(user).is_absolute())
    home = fs::path(user) / ".config";
  return home.empty() ? home : home / "plainroot/plugins/desktop.json";
}

static fs::path preset_config() {
  const auto data = distributed_data();
  const auto installed = data / "desktop.json";
  return fs::exists(installed) ? installed : data / "config/desktop.json";
}

std::filesystem::path default_config() {
  if (const auto config = user_config(); !config.empty() && fs::exists(config)) return config;
  return preset_config();
}

std::string read_layout(const fs::path& path) {
  plainroot::core::filesystem::Buffer buffer;
  if (plainroot::core::filesystem::read_utf8(path.string(), buffer, {65536}) != PLAINROOT_CORE_FS_OK)
    throw std::runtime_error("unable to read desktop config: " + path.string());
  return std::string(buffer.text());
}

constexpr size_t max_widgets = 16;

bool valid_rgb_color(std::string_view value) {
  return value.size() == 7 && value.front() == '#' &&
      value.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string_view::npos;
}

static size_t read_option(const json_t* node, const char* key, const auto& options) {
  const auto name = field(node, key);
  const auto match = std::find(options.begin(), options.end(), name);
  if (match == options.end()) throw std::runtime_error(std::string("invalid option: ") + key);
  return static_cast<size_t>(match - options.begin());
}

static void read_settings(Widget& widget, const json_t* settings) {
  switch (widget.kind) {
    case Kind::clock:
      widget.time_format = field(settings, "time_format");
      if (widget.time_format != "24h" && widget.time_format != "12h")
        throw std::runtime_error("time_format must be 24h or 12h");
      if (widget.clock_appearance) {
        ClockAppearance appearance;
        if (auto* seconds = json_object_get(settings, "show_seconds")) {
          if (!json_is_boolean(seconds)) throw std::runtime_error("show_seconds must be a boolean");
          appearance.seconds = json_is_true(seconds);
        }
        if (json_object_get(settings, "dial")) appearance.dial = read_option(settings, "dial", clock_dials);
        if (json_object_get(settings, "digits")) appearance.digits = read_option(settings, "digits", clock_digits);
        if (json_object_get(settings, "background")) appearance.background = read_option(settings, "background", clock_backgrounds);
        if (json_object_get(settings, "clock_style")) {
          const auto style = field(settings, "clock_style");
          if (style != "digital" && style != "analog")
            throw std::runtime_error("clock_style must be digital or analog");
          appearance.analog = style == "analog";
        }
        if (json_object_get(settings, "background_color")) {
          appearance.background_color = field(settings, "background_color");
          if (!valid_rgb_color(appearance.background_color))
            throw std::runtime_error("background_color must be a #RRGGBB color");
        }
        if (json_object_get(settings, "background_opacity_percent"))
          appearance.background_opacity_percent = integer(settings, "background_opacity_percent", 0, 100);
        widget.clock_appearance = std::move(appearance);
      }
      break;
    case Kind::weather:
      if (json_object_get(settings, "animation"))
        widget.weather_animation = read_option(settings, "animation", weather_animation_modes);
      if (json_object_get(settings, "temperature_unit"))
        widget.weather_units.temperature = read_option(settings, "temperature_unit", temperature_units);
      if (json_object_get(settings, "wind_unit"))
        widget.weather_units.wind = read_option(settings, "wind_unit", wind_units);
      if (json_object_get(settings, "time_format"))
        widget.weather_units.time = read_option(settings, "time_format", weather_time_formats);
      widget.location = field(settings, "location", max_location_bytes);
      if (json_object_get(settings, "location_id"))
        widget.location_id = integer(settings, "location_id", 1, std::numeric_limits<int>::max());
      widget.latitude = coordinate(settings, "latitude", 90.0);
      widget.longitude = coordinate(settings, "longitude", 180.0);
      break;
    case Kind::player:
    case Kind::visualizer: {
      VisualizerOptions options;
      options.bar_count = widget.kind == Kind::player && !json_object_get(settings, "bar_count")
          ? 24 : integer(settings, "bar_count", 1, 1024);
      if (widget.kind == Kind::player) {
        auto& player = widget.player;
        if (json_object_get(settings, "background"))
          player.background = static_cast<PlayerBackground>(read_option(settings, "background", player_backgrounds));
        if (json_object_get(settings, "visualizer")) player.visualizer = read_option(settings, "visualizer", player_visualizers);
        if (json_object_get(settings, "sample_count")) player.sample_count = integer(settings, "sample_count", 2, 2048);
        if (json_object_get(settings, "visualizer_width")) player.visualizer_width = integer(settings, "visualizer_width", 0, 4096);
        if (json_object_get(settings, "visualizer_height")) player.visualizer_height = integer(settings, "visualizer_height", 0, 512);
        if (json_object_get(settings, "background_color")) {
          player.background_color = field(settings, "background_color");
          if (!valid_rgb_color(player.background_color))
            throw std::runtime_error("background_color must be a #RRGGBB color");
        }
      }
      if (json_object_get(settings, "view"))
        options.view = static_cast<VisualizerView>(read_option(settings, "view", visualizer_views));
      if (const auto* source = json_object_get(settings, "source")) {
        const auto kind = read_option(source, "kind", visualizer_sources);
        options.source = VisualizerSource{kind, kind == 0 ? "" : field(source, "node", 255)};
      }
      if (json_object_get(settings, "gain")) {
        const auto gain = coordinate(settings, "gain", 10.0);
        if (gain < 0.0) throw std::runtime_error("gain must be between 0 and 10");
        options.gain = gain;
      }
      if (json_object_get(settings, "stroke_width")) {
        const auto width = coordinate(settings, "stroke_width", 32.0);
        if (width < 1.0) throw std::runtime_error("stroke_width must be between 1 and 32");
        options.stroke_width = width;
      }
      if (json_object_get(settings, "opacity_percent"))
        options.opacity_percent = integer(settings, "opacity_percent", 0, 100);
      if (json_object_get(settings, "accent_color")) {
        options.accent_color = field(settings, "accent_color");
        if (!valid_rgb_color(options.accent_color))
          throw std::runtime_error("accent_color must be a #RRGGBB color");
      }
      widget.visualizer = std::move(options);
      break;
    }
  }
}

static std::vector<Widget> parse_widgets(json_t* root) {
  integer(root, "version", 1, 1);
  const auto* entries = json_object_get(root, "widgets");
  if (!json_is_array(entries) || json_array_size(entries) > max_widgets)
    throw std::runtime_error("desktop config requires a list of up to 16 widget instances");
  std::vector<Widget> widgets;
  std::set<std::string> ids;
  bool visualizer_added = false;
  bool player_added = false;
  for (size_t i = 0; i < json_array_size(entries); ++i) {
    auto* entry = json_array_get(entries, i);
    const auto plugin = field(entry, "plugin");
    const auto view = field(entry, "widget");
    const auto* package = std::ranges::find(packages, plugin, &Package::id);
    const bool external = package == std::end(packages);
    if (!external && view != package->widget)
      throw std::runtime_error("unknown built-in widget: " + plugin + "/" + view);
    Widget widget{};
    widget.kind = external ? Kind::clock : package->kind;
    if (!external && widget.kind == Kind::clock) widget.clock_appearance.emplace();
    widget.id = field(entry, "id");
    if (widget.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos ||
        !ids.insert(widget.id).second)
      throw std::runtime_error("invalid or duplicate widget ID: " + widget.id);
    widget.output = field(entry, "output");
    if (auto* bounds = json_object_get(entry, "bounds_percent")) {
      widget.bounds_percent = BoundsPercent{percent(bounds, "x", 0.0), percent(bounds, "y", 0.0),
                                           percent(bounds, "width", 0.001), percent(bounds, "height", 0.001)};
      const auto& geometry = *widget.bounds_percent;
      if (json_object_get(entry, "bounds") || geometry.x + geometry.width > 100.000001 ||
          geometry.y + geometry.height > 100.000001)
        throw std::runtime_error("widget bounds extend outside the output: " + widget.id);
    } else {
      auto* legacy = json_object_get(entry, "bounds");
      widget.legacy_bounds = {integer(legacy, "x", 0, 16384), integer(legacy, "y", 0, 16384),
                              integer(legacy, "width", 32, 16384), integer(legacy, "height", 32, 16384)};
    }
    if (widget.kind == Kind::visualizer) {
      if (visualizer_added) throw std::runtime_error("only one visualizer instance is supported");
      visualizer_added = true;
    }
    if (widget.kind == Kind::player) {
      if (player_added) throw std::runtime_error("only one Player widget is supported");
      player_added = true;
    }
    read_settings(widget, json_object_get(entry, "settings"));
    const auto path = external ? external_package(plugin) : package_root() / package->directory;
    load_manifest(path, plugin, view, external, widget);
    widgets.push_back(std::move(widget));
  }
  return widgets;
}

std::vector<Widget> load_config(const fs::path& path) {
  return parse_widgets(parse_layout(read_layout(path)).get());
}

uint32_t available_widget_types() {
  uint32_t types = 0;
  for (const auto& package : packages) {
    try {
      Widget widget{};
      load_manifest(package_root() / package.directory, package.id, package.widget, false, widget);
      types |= package.type;
    } catch (const std::exception&) {
      // A package whose manifest or scripts are missing cannot be placed.
    }
  }
  return types;
}

const Widget& find_widget(const std::vector<Widget>& widgets, const std::string& id) {
  const auto it = std::find_if(widgets.begin(), widgets.end(), [&](const auto& w) { return w.id == id; });
  if (it == widgets.end()) throw std::runtime_error("unknown widget instance: " + id);
  return *it;
}

Bounds minimum_bounds(const Widget& widget) {
  switch (widget.kind) {
    case Kind::clock: return {0, 0, 160, 96};
    case Kind::weather: return {0, 0, 96, 96};
    case Kind::player: return {0, 0, 160, 48};
    case Kind::visualizer: return {0, 0, widget.visualizer.view == VisualizerView::bars
        ? std::min(widget.visualizer.bar_count * 5, 342) : 32, 32};
  }
  return {0, 0, 32, 32};
}

Bounds resolve_bounds(const Widget& widget, int width, int height) {
  auto result = widget.legacy_bounds;
  if (widget.bounds_percent) {
    const auto& b = *widget.bounds_percent;
    auto pixels = [](double value, int size) { return static_cast<int>(std::lround(value * size / 100.0)); };
    result = {pixels(b.x, width), pixels(b.y, height), pixels(b.width, width), pixels(b.height, height)};
  }
  const auto minimum = minimum_bounds(widget);
  result.width = std::clamp(result.width, std::min(minimum.width, width), width);
  result.height = std::clamp(result.height, std::min(minimum.height, height), height);
  result.x = std::clamp(result.x, 0, width - result.width);
  result.y = std::clamp(result.y, 0, height - result.height);
  return result;
}

BoundsPercent to_percent(Bounds bounds, int width, int height) {
  return {100.0 * bounds.x / width, 100.0 * bounds.y / height,
          100.0 * bounds.width / width, 100.0 * bounds.height / height};
}

BoundsPercent edited_percent(const Widget& widget, Bounds before, Bounds after, int width, int height) {
  const auto measured = to_percent(after, width, height);
  if (!widget.bounds_percent) return measured;
  const auto& saved = *widget.bounds_percent;
  auto result = measured;
  const auto preserve_axis = [](double& position, double& size, double old_position, double old_size,
                                bool same_position, bool same_size) {
    if (same_size && position + old_size <= 100.0) size = old_size;
    if (same_position && old_position + size <= 100.0) position = old_position;
  };
  preserve_axis(result.x, result.width, saved.x, saved.width, before.x == after.x, before.width == after.width);
  preserve_axis(result.y, result.height, saved.y, saved.height, before.y == after.y, before.height == after.height);
  return result;
}

static std::string serialize_layout(json_t* layout) {
  const std::unique_ptr<char, decltype(&std::free)> data(json_dumps(layout, JSON_INDENT(2)), std::free);
  if (!data) throw std::runtime_error("unable to encode desktop configuration");
  return std::string(data.get()) + '\n';
}

static void set_bounds(json_t* entry, BoundsPercent bounds) {
  if (json_object_set_new(entry, "bounds_percent", json_pack("{s:f,s:f,s:f,s:f}",
      "x", bounds.x, "y", bounds.y, "width", bounds.width, "height", bounds.height)) != 0)
    throw std::runtime_error("unable to update widget bounds");
  json_object_del(entry, "bounds");
}

WidgetAddition prepare_widget(const std::string& revision, uint32_t type, const std::string& output,
                              int width, int height) {
  const auto definition = std::find_if(std::begin(packages), std::end(packages),
                                       [type](const auto& package) { return package.type == type; });
  if (definition == std::end(packages) || output.empty() || width <= 0 || height <= 0)
    throw std::runtime_error("unknown widget type or output");
  const auto matches = [&](json_t* entry) {
    return field(entry, "plugin") == definition->id && field(entry, "widget") == definition->widget;
  };

  const auto layout = parse_layout(revision);
  auto* entries = json_object_get(layout.get(), "widgets");
  json_t* entry = nullptr;
  std::set<std::string> ids;
  const auto count = json_array_size(entries);
  for (size_t i = 0; i < count; ++i) {
    auto* item = json_array_get(entries, i);
    ids.insert(field(item, "id"));
    if ((type == PLAINROOT_PLUGINS_WIDGET_VISUALIZER || type == PLAINROOT_PLUGINS_WIDGET_PLAYER) && matches(item)) entry = item;
  }
  if (!entry) {
    if (count >= max_widgets) throw std::runtime_error("the desktop already has 16 widget instances");
    const auto preset = parse_layout(read_layout(type == PLAINROOT_PLUGINS_WIDGET_PLAYER
        ? package_root() / "player/desktop.json" : preset_config()));
    auto* defaults = json_object_get(preset.get(), "widgets");
    size_t i;
    json_t* item;
    json_array_foreach(defaults, i, item) {
      if (!matches(item)) continue;
      if (json_array_append_new(entries, json_deep_copy(item)) != 0)
        throw std::runtime_error("unable to append a desktop widget");
      entry = json_array_get(entries, count);
      break;
    }
    if (!entry) throw std::runtime_error("no defaults for this desktop widget");
    const auto base = field(entry, "id");
    auto id = base;
    for (unsigned index = 2; ids.contains(id); ++index) id = base + "-" + std::to_string(index);
    if (json_object_set_new(entry, "id", json_string(id.c_str())) != 0)
      throw std::runtime_error("unable to assign the widget instance ID");
  }

  const auto id = field(entry, "id");
  if (json_object_set_new(entry, "output", json_string(output.c_str())) != 0)
    throw std::runtime_error("unable to assign the widget output");
  auto widgets = parse_widgets(layout.get());
  auto widget = std::find_if(widgets.begin(), widgets.end(), [&](const auto& item) { return item.id == id; });
  if (widget == widgets.end()) throw std::runtime_error("unable to load the placed widget");
  auto bounds = resolve_bounds(*widget, width, height);
  bounds.x = (width - bounds.width) / 2;
  bounds.y = (height - bounds.height) / 2;
  widget->bounds_percent = to_percent(bounds, width, height);
  set_bounds(entry, *widget->bounds_percent);
  return {serialize_layout(layout.get()), std::move(widgets), id};
}

void save_layout(const fs::path& source, const fs::path& destination, std::string& revision,
                 std::string updated) {
  const bool creating = source != destination;
  if (destination.empty() || read_layout(source) != revision || (creating && fs::exists(destination)))
    throw std::runtime_error("desktop configuration changed outside edit mode");
  namespace filesystem = plainroot::core::filesystem;
  filesystem::AtomicWriter writer;
  filesystem::WriteOptions write_options;
  write_options.file_mode = 0600;
  write_options.flags = PLAINROOT_CORE_FS_WRITE_CREATE_PARENTS | PLAINROOT_CORE_FS_WRITE_PRESERVE_PERMISSIONS;
  if (creating) write_options.flags |= PLAINROOT_CORE_FS_WRITE_NO_REPLACE;
  if (writer.open(destination.string(), write_options) != PLAINROOT_CORE_FS_OK ||
      writer.write(updated) != PLAINROOT_CORE_FS_OK || writer.commit() != PLAINROOT_CORE_FS_OK)
    throw std::runtime_error("unable to save desktop configuration: " + destination.string());
  revision = std::move(updated);
}

bool save_settings(const fs::path& source, const fs::path& destination,
                   std::string& revision, const Widget& widget) {
  const auto root = parse_layout(revision);
  auto* entries = json_object_get(root.get(), "widgets");
  size_t index;
  json_t* entry;
  json_array_foreach(entries, index, entry) {
    if (field(entry, "id") != widget.id) continue;
    auto* settings = json_object_get(entry, "settings");
    const Json previous(json_deep_copy(settings), json_decref);
    Json values(nullptr, json_decref);
    const auto set = [&](const char* key, json_t* value) {
      if (json_object_set_new(values.get(), key, value) != 0)
        throw std::runtime_error("unable to write widget settings");
    };
    switch (widget.kind) {
      case Kind::clock:
        values.reset(json_pack("{s:s}", "time_format", widget.time_format.c_str()));
        if (values && widget.clock_appearance) {
          const auto& clock = *widget.clock_appearance;
          for (const char* key : {"clock_style", "background_color", "background_opacity_percent", "show_seconds"})
            json_object_del(settings, key);
          for (const auto& [key, value] : {std::pair{"dial", clock_dials.at(clock.dial)},
                  {"digits", clock_digits.at(clock.digits)}, {"background", clock_backgrounds.at(clock.background)}}) {
            if (value == "minimal" || value == "dseg" || value == "color") json_object_del(settings, key);
            else set(key, json_string(value.data()));
          }
          if (clock.seconds) set("show_seconds", json_true());
          if (clock.analog) set("clock_style", json_string("analog"));
          if (!clock.background_color.empty()) set("background_color", json_string(clock.background_color.c_str()));
          if (clock.background_opacity_percent != 100)
            set("background_opacity_percent", json_integer(clock.background_opacity_percent));
        }
        break;
      case Kind::weather:
        values.reset(json_pack("{s:s%,s:f,s:f}", "location", widget.location.data(),
                              widget.location.size(), "latitude", widget.latitude,
                              "longitude", widget.longitude));
        for (const auto& [key, value] : {std::pair{"temperature_unit", temperature_units.at(widget.weather_units.temperature)},
             {"wind_unit", wind_units.at(widget.weather_units.wind)}, {"time_format", weather_time_formats.at(widget.weather_units.time)}}) {
          if (value == "locale") json_object_del(settings, key);
          else set(key, json_string(value.data()));
        }
        if (widget.weather_animation) set("animation", json_string(weather_animation_modes.at(widget.weather_animation).data()));
        else json_object_del(settings, "animation");
        if (widget.location_id) set("location_id", json_integer(widget.location_id));
        else json_object_del(settings, "location_id");
        break;
      case Kind::player:
      case Kind::visualizer: {
        const auto& visualizer = widget.visualizer;
        values.reset(json_pack("{s:i}", "bar_count", visualizer.bar_count));
        if (!values) break;
        if (widget.kind == Kind::player) {
          const auto& player = widget.player;
          set("background", json_string(player_backgrounds.at(static_cast<size_t>(player.background)).data()));
          set("visualizer", json_string(player_visualizers.at(player.visualizer).data()));
          set("sample_count", json_integer(player.sample_count));
          set("visualizer_width", json_integer(player.visualizer_width));
          set("visualizer_height", json_integer(player.visualizer_height));
          if (player.background_color.empty()) json_object_del(settings, "background_color");
          else set("background_color", json_string(player.background_color.c_str()));
        }
        for (const char* key : {"view", "source", "gain", "accent_color", "stroke_width", "opacity_percent"})
          json_object_del(settings, key);
        if (visualizer.view != VisualizerView::bars)
          set("view", json_string(visualizer_views.at(static_cast<size_t>(visualizer.view)).data()));
        if (visualizer.source) {
          const auto kind = visualizer_sources.at(visualizer.source->kind);
          set("source", visualizer.source->kind == 0 ? json_pack("{s:s}", "kind", kind.data()) :
              json_pack("{s:s,s:s}", "kind", kind.data(), "node", visualizer.source->node.c_str()));
        }
        if (visualizer.stroke_width) set("stroke_width", json_real(*visualizer.stroke_width));
        if (visualizer.opacity_percent != 100) set("opacity_percent", json_integer(visualizer.opacity_percent));
        if (visualizer.gain) set("gain", json_real(*visualizer.gain));
        if (!visualizer.accent_color.empty())
          set("accent_color", json_string(visualizer.accent_color.c_str()));
        break;
      }
    }
    if (!previous || !values || json_object_update(settings, values.get()) != 0)
      throw std::runtime_error("unable to write widget settings");
    auto validated = widget;
    read_settings(validated, settings);
    if (json_equal(previous.get(), settings)) return false;
    save_layout(source, destination, revision, serialize_layout(root.get()));
    return true;
  }
  throw std::runtime_error("unknown widget instance: " + widget.id);
}

void save_removal(const fs::path& source, const fs::path& destination, std::string& revision,
                  const std::string& id) {
  const auto root = parse_layout(revision);
  auto* entries = json_object_get(root.get(), "widgets");
  size_t index;
  json_t* entry;
  json_array_foreach(entries, index, entry) {
    if (field(entry, "id") != id) continue;
    if (json_array_remove(entries, index) != 0)
      throw std::runtime_error("unable to remove the desktop widget");
    save_layout(source, destination, revision, serialize_layout(root.get()));
    return;
  }
  throw std::runtime_error("unknown widget instance: " + id);
}

void save_bounds(const fs::path& source, const fs::path& destination, std::string& revision,
                 const std::string& id, PlacementBounds bounds) {
  const auto root = parse_layout(revision);
  auto* entries = json_object_get(root.get(), "widgets");
  size_t index;
  json_t* entry;
  json_array_foreach(entries, index, entry) {
    if (field(entry, "id") != id) continue;
    if (const auto* relative = std::get_if<BoundsPercent>(&bounds)) {
      set_bounds(entry, *relative);
    } else {
      const auto& absolute = std::get<Bounds>(bounds);
      if (json_object_set_new(entry, "bounds", json_pack("{s:i,s:i,s:i,s:i}",
          "x", absolute.x, "y", absolute.y, "width", absolute.width, "height", absolute.height)) != 0)
        throw std::runtime_error("unable to restore widget bounds");
      json_object_del(entry, "bounds_percent");
    }
    save_layout(source, destination, revision, serialize_layout(root.get()));
    return;
  }
  throw std::runtime_error("unknown widget instance: " + id);
}
}
