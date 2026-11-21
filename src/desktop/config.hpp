#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace plainroot::plugins::desktop {

enum class Kind { clock, weather, visualizer };

struct Bounds {
  int x{}, y{}, width{}, height{};
  bool operator==(const Bounds&) const = default;
};

struct BoundsPercent {
  double x{}, y{}, width{}, height{};
};

struct Widget {
  Kind kind;
  std::string id;
  std::string output;
  Bounds legacy_bounds;
  std::optional<BoundsPercent> bounds_percent;
  std::string time_format;
  std::string location;
  double latitude{}, longitude{};
  int bar_count{};
  std::filesystem::path service_script, widget_script;
};

std::filesystem::path default_config();
std::filesystem::path user_config();
std::filesystem::path package_root();
std::vector<Widget> load_config(const std::filesystem::path& path);
const Widget& find_widget(const std::vector<Widget>& widgets, const std::string& id);
Bounds resolve_bounds(const Widget& widget, int output_width, int output_height);
BoundsPercent to_percent(Bounds bounds, int output_width, int output_height);
BoundsPercent edited_percent(const Widget& widget, Bounds before, Bounds after,
                             int output_width, int output_height);
Bounds minimum_bounds(const Widget& widget);
std::string read_layout(const std::filesystem::path& path);
void save_bounds(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::string& revision, const std::string& id, BoundsPercent bounds);

}
