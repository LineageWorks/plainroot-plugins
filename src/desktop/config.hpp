#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace plainroot::plugins::desktop {

enum class Kind { clock, weather, visualizer, player };
enum class VisualizerView : std::size_t { bars, wave, wave_line, spectrum_waves };

inline constexpr std::array<std::string_view, 4> visualizer_views{
    "bars", "wave", "wave_line", "spectrum_waves"};
inline constexpr std::array<std::string_view, 3> visualizer_sources{
    "default", "input", "output-monitor"};

struct VisualizerSource {
  std::size_t kind{};
  std::string node;
  bool operator==(const VisualizerSource&) const = default;
};

struct VisualizerOptions {
  int bar_count{};
  VisualizerView view = VisualizerView::bars;
  std::optional<VisualizerSource> source;
  std::optional<double> gain;
  std::string accent_color;
  std::optional<double> stroke_width;
  int opacity_percent = 100;
};

bool valid_rgb_color(std::string_view value);

struct Bounds {
  int x{}, y{}, width{}, height{};
  bool operator==(const Bounds&) const = default;
};

struct BoundsPercent {
  double x{}, y{}, width{}, height{};
  bool operator==(const BoundsPercent&) const = default;
};

using PlacementBounds = std::variant<Bounds, BoundsPercent>;

inline constexpr std::array<std::string_view, 10> clock_dials{
    "minimal", "classic", "precision", "outline", "modern", "roman", "industrial", "railway", "modern-ring", "minimal-dot"};
inline constexpr std::array<std::string_view, 4> clock_digits{"dseg", "segment-outline", "segment-solid", "seven-segment"};
inline constexpr std::array<std::string_view, 6> clock_backgrounds{
    "color", "time-of-day", "sunrise", "daylight", "sunset", "night"};

constexpr std::string_view clock_background_for_hour(size_t background, int local_hour) {
  const auto selected = clock_backgrounds.at(background);
  if (selected != "time-of-day") return selected;
  if (local_hour < 5 || local_hour >= 20) return "night";
  if (local_hour < 7) return "sunrise";
  if (local_hour < 18) return "daylight";
  return "sunset";
}

struct ClockAppearance {
  bool analog = false;
  std::string background_color;
  int background_opacity_percent = 100;
  size_t dial{}, digits{}, background{};
  bool seconds{};
  bool operator==(const ClockAppearance&) const = default;
};

inline constexpr std::size_t max_location_bytes = 512;

inline constexpr std::array<std::string_view, 3> temperature_units{"locale", "celsius", "fahrenheit"};
inline constexpr std::array<std::string_view, 4> wind_units{"locale", "km/h", "mph", "m/s"};
inline constexpr std::array<std::string_view, 3> weather_time_formats{"locale", "12h", "24h"};

inline constexpr std::array<std::string_view, 3> weather_animation_modes{"off", "economy", "on"};

struct WeatherUnits {
  size_t temperature{}, wind{}, time{};
};

inline constexpr std::array<std::string_view, 5> player_backgrounds{
    "system", "transparent", "solid", "blurred-artwork", "artwork-accent"};
inline constexpr std::array<std::string_view, 4> player_visualizers{"off", "inline", "below", "expanded"};

enum class PlayerBackground : size_t { system, transparent, solid, blurred_artwork, artwork_accent };

struct PlayerOptions {
  PlayerBackground background = PlayerBackground::system;
  size_t visualizer{};
  std::string background_color;
  int sample_count = 1024;
  int visualizer_width = 0, visualizer_height = 0;
};

struct Widget {
  Kind kind;
  std::string id;
  std::string output;
  Bounds legacy_bounds;
  std::optional<BoundsPercent> bounds_percent;
  std::string time_format;
  std::optional<ClockAppearance> clock_appearance;
  std::string location;
  int location_id{};
  WeatherUnits weather_units;
  size_t weather_animation{};
  double latitude{}, longitude{};
  VisualizerOptions visualizer;
  PlayerOptions player;
  std::filesystem::path service_script, widget_script;
  std::filesystem::path package;

  PlacementBounds placement() const {
    if (bounds_percent) return *bounds_percent;
    return legacy_bounds;
  }

  void set_placement(PlacementBounds geometry) {
    if (const auto* relative = std::get_if<BoundsPercent>(&geometry)) {
      bounds_percent = *relative;
    } else {
      legacy_bounds = std::get<Bounds>(geometry);
      bounds_percent.reset();
    }
  }
};

struct WidgetAddition {
  std::string layout;
  std::vector<Widget> widgets;
  std::string id;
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
uint32_t available_widget_types();
WidgetAddition prepare_widget(const std::string& revision, uint32_t type, const std::string& output,
                              int width, int height);
std::string read_layout(const std::filesystem::path& path);
void save_layout(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::string& revision, std::string updated);
bool save_settings(const std::filesystem::path& source, const std::filesystem::path& destination,
                   std::string& revision, const Widget& widget);
void save_removal(const std::filesystem::path& source, const std::filesystem::path& destination,
                  std::string& revision, const std::string& id);
void save_bounds(const std::filesystem::path& source, const std::filesystem::path& destination,
                 std::string& revision, const std::string& id, PlacementBounds bounds);

}
