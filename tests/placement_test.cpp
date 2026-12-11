#include "../src/desktop/config.hpp"
#include "../src/desktop/editor_geometry.hpp"
#include "../src/desktop/placement_channel.hpp"
#include <plainroot/plugins/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

using namespace plainroot::plugins::desktop;

namespace {
struct Temp {
  std::filesystem::path path;
  ~Temp() { std::error_code error; std::filesystem::remove_all(path, error); }
};

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void test_drag(const Widget& clock, const Widget& neighbor, int width, int height,
               const std::filesystem::path& layout) {
  std::vector<Widget> widgets{clock, neighbor};
  const auto origin = resolve_bounds(clock, width, height);
  const float x = origin.x + origin.width / 2, y = origin.y + origin.height / 2;

  WidgetDrag jitter(clock, origin, width, height, x, y, false);
  require(jitter.update(widgets, width, height, x + 4, y + 4) && !jitter.preview() &&
              !jitter.finish(widgets, width, height, x + 4, y + 4),
          "movement below six logical pixels produces no preview or placement");

  WidgetDrag move(clock, origin, width, height, x, y, false);
  require(move.update(widgets, width, height, x + 6, y) && move.preview(),
          "six logical pixels starts the preview");
  std::ranges::reverse(widgets);
  const auto after_reorder = move.finish(widgets, width, height, x + 18, y + 7);
  require(move.id() == widgets[1].id && after_reorder ==
              Bounds{origin.x + 18, origin.y + 7, origin.width, origin.height},
          "a move across reorder keeps the original widget identity");
  auto revision = read_layout(layout);
  const auto& target = find_widget(widgets, move.id());
  save_bounds(layout, layout, revision, move.id(), edited_percent(target, origin, *after_reorder, width, height));
  const auto saved = load_config(layout);
  require(resolve_bounds(find_widget(saved, clock.id), width, height) == *after_reorder &&
              resolve_bounds(find_widget(saved, neighbor.id), width, height) == resolve_bounds(neighbor, width, height),
          "saving the reordered drag only changes the pressed widget");
  require(!move.finish(widgets, width, height, -1, -1), "pointer departure cancels placement");
  require(!move.finish(widgets, width - 1, height, x + 18, y + 7), "a changed output extent cancels placement");
  auto& changed = widgets[1];
  changed.bounds_percent = to_percent({origin.x + 10, origin.y, origin.width, origin.height}, width, height);
  require(!move.finish(widgets, width, height, x + 18, y + 7), "a changed origin cancels placement");
  widgets.pop_back();
  require(!move.finish(widgets, width, height, x + 18, y + 7), "a removed target cannot move its replacement");

  widgets = {clock, neighbor};
  WidgetDrag resize(clock, origin, width, height, x, y, true);
  const auto minimum = minimum_bounds(clock);
  require(resize.finish(widgets, width, height, 0, 0) ==
              Bounds{origin.x, origin.y, minimum.width, minimum.height},
          "resizing clamps to the existing widget minimum");
  WidgetDrag edge(clock, origin, width, height, origin.x, origin.y, false);
  const auto placed = edge.finish(widgets, width, height, width - 1, height - 1);
  require(placed == Bounds{width - origin.width, height - origin.height, origin.width, origin.height},
          "moving clamps to the output edge");
}
}

int main(int argc, char** argv) {
  if (argc != 2) return 1;
  char name[] = "/tmp/plainroot-widget-placement.XXXXXX";
  if (!mkdtemp(name)) return 1;
  const Temp temporary{name};
  try {
    const auto preset = load_config(argv[1]);
    const auto clock = find_widget(preset, "clock");
    const auto neighbor = find_widget(preset, "weather");
    const auto landscape = temporary.path / "landscape.json";
    const auto portrait = temporary.path / "portrait.json";
    std::filesystem::copy_file(argv[1], landscape);
    std::filesystem::copy_file(argv[1], portrait);
    test_drag(clock, neighbor, 1366, 768, landscape);
    test_drag(clock, neighbor, 768, 1024, portrait);
    const auto laptop = resolve_bounds(clock, 1366, 768);
    require(laptop == Bounds{24, 24, 204, 100}, "preset resolves to its reference placement");
    auto phone = resolve_bounds(clock, 390, 844);
    require(phone.width == minimum_bounds(clock).width, "small output respects the widget minimum");
    auto moved = phone;
    moved.x += 50;
    const auto geometry = edited_percent(clock, phone, moved, 390, 844);
    require(geometry.width == clock.bounds_percent->width, "moving preserves the requested percentage width");
    require(geometry.height == clock.bounds_percent->height, "moving preserves the requested percentage height");

    const auto catalog = available_widget_types();
    require(catalog == (PLAINROOT_PLUGINS_WIDGET_CLOCK | PLAINROOT_PLUGINS_WIDGET_WEATHER |
                        PLAINROOT_PLUGINS_WIDGET_VISUALIZER | PLAINROOT_PLUGINS_WIDGET_PLAYER), "the catalog reports the installed packages");
    const auto from_empty = prepare_widget(R"({"version":1,"widgets":[]})",
        PLAINROOT_PLUGINS_WIDGET_CLOCK, "DP-2", 390, 844);
    require(from_empty.widgets.size() == 1 && from_empty.id == "clock", "a blank desktop accepts a widget");
    const auto player = prepare_widget(from_empty.layout, PLAINROOT_PLUGINS_WIDGET_PLAYER, "DP-2", 768, 1024);
    const auto& media = find_widget(player.widgets, "player");
    require(media.kind == Kind::player && media.player.visualizer == 0 &&
            media.visualizer.bar_count == 24, "the optional Player has its own preset");
    const auto added = prepare_widget(from_empty.layout, PLAINROOT_PLUGINS_WIDGET_CLOCK, "eDP-1", 390, 844);
    const auto& second = find_widget(added.widgets, added.id);
    const auto center = resolve_bounds(second, 390, 844);
    require(added.widgets.size() == 2 && added.id == "clock-2" && second.output == "eDP-1" &&
            second.time_format == "24h" && second.clock_appearance &&
            clock_backgrounds.at(second.clock_appearance->background) == "time-of-day" && 2 * center.x + center.width == 390 &&
            2 * center.y + center.height >= 843, "adding a second clock centers it at its minimum size");
    const auto original = read_layout(argv[1]);
    const auto weather = prepare_widget(original, PLAINROOT_PLUGINS_WIDGET_WEATHER, "DP-2", 768, 1024);
    require(weather.id == "weather-2" &&
            find_widget(weather.widgets, weather.id).location == find_widget(preset, "weather").location,
            "placing Weather inherits the bundled forecast settings");
    const auto moved_viz = prepare_widget(original, PLAINROOT_PLUGINS_WIDGET_VISUALIZER, "DP-2", 1366, 768);
    const auto& viz = find_widget(moved_viz.widgets, moved_viz.id);
    require(moved_viz.id == "visualizer" && moved_viz.widgets.size() == preset.size() &&
            viz.output == "DP-2" && viz.visualizer.bar_count == 24, "placing the singleton keeps its ID and settings");
    require(viz.visualizer.view == VisualizerView::bars && !viz.visualizer.gain && !viz.visualizer.source &&
            viz.visualizer.accent_color.empty(), "older settings keep Bars and inherit session values");

    auto settings_revision = original;
    const auto configured = temporary.path / "settings/desktop.json";
    auto clock_settings = clock;
    const auto automatic = clock_settings.clock_appearance.value().background;
    require(clock_background_for_hour(automatic, 4) == "night" &&
            clock_background_for_hour(automatic, 5) == "sunrise" &&
            clock_background_for_hour(automatic, 7) == "daylight" &&
            clock_background_for_hour(automatic, 18) == "sunset" &&
            clock_background_for_hour(automatic, 20) == "night", "the preset clock follows the local hour");
    clock_settings.time_format = "12h";
    clock_settings.clock_appearance = ClockAppearance{true, "#4571BA", 0, 7, 2, automatic, true};
    require(save_settings(argv[1], configured, settings_revision, clock_settings),
            "editing the preset creates the user's layout");
    require(!save_settings(configured, configured, settings_revision, clock_settings),
            "saving unchanged settings does not rewrite the layout");
    auto forecast = find_widget(preset, "weather");
    require(forecast.weather_animation == 0, "weather motion defaults off");
    forecast.weather_animation = 1;
    forecast.location = "Test location";
    forecast.location_id = 2147714;
    forecast.weather_units = {2, 3, 1};
    forecast.latitude = -33.8688;
    forecast.longitude = 151.2093;
    require(save_settings(configured, configured, settings_revision, forecast), "save weather settings");
    auto bars = find_widget(preset, "visualizer");
    bars.visualizer = {32, VisualizerView::spectrum_waves, VisualizerSource{2, "fixture.output"}, 0.0, "#AAbbCC", 3.5, 0};
    require(save_settings(configured, configured, settings_revision, bars), "save visualizer settings");
    const auto settings = load_config(configured);
    require(find_widget(settings, "clock").clock_appearance == clock_settings.clock_appearance &&
            find_widget(settings, "clock").time_format == "12h" &&
            resolve_bounds(find_widget(settings, "clock"), 1366, 768) == laptop,
            "new clock format preserves placement");
    const auto saved_forecast = find_widget(settings, "weather");
    require(saved_forecast.location == forecast.location && saved_forecast.latitude == forecast.latitude &&
            saved_forecast.longitude == forecast.longitude && saved_forecast.location_id == forecast.location_id &&
            saved_forecast.weather_units.temperature == 2 && saved_forecast.weather_units.wind == 3 &&
            saved_forecast.weather_units.time == 1 && saved_forecast.weather_animation == 1,
            "weather place ID and coordinates round-trip together");
    forecast.location_id = 0;
    forecast.weather_animation = 0;
    require(save_settings(configured, configured, settings_revision, forecast), "save a legacy weather location");
    const auto legacy_weather = find_widget(load_config(configured), "weather");
    require(legacy_weather.weather_animation == 0 && legacy_weather.location_id == 0 && legacy_weather.location == forecast.location &&
            legacy_weather.latitude == forecast.latitude && legacy_weather.longitude == forecast.longitude,
            "weather layouts without place IDs retain their name and coordinates");
    const auto& styled = find_widget(settings, "visualizer").visualizer;
    require(styled.bar_count == 32 && styled.view == bars.visualizer.view && styled.source == bars.visualizer.source &&
            styled.gain == 0.0 && styled.stroke_width == 3.5 && styled.opacity_percent == 0 &&
            styled.accent_color == "#AAbbCC", "visualizer settings round-trip");
    bars.visualizer = {};
    bars.visualizer.bar_count = 32;
    require(save_settings(configured, configured, settings_revision, bars), "clear visualizer overrides");
    const auto reset = load_config(configured);
    const auto& inherited = find_widget(reset, "visualizer").visualizer;
    require(inherited.view == VisualizerView::bars && !inherited.source && !inherited.gain &&
            !inherited.stroke_width && inherited.opacity_percent == 100 && inherited.accent_color.empty(), "cleared overrides inherit session values");
    bars.visualizer.bar_count = 1025;
    try {
      (void)save_settings(configured, configured, settings_revision, bars);
      throw std::logic_error("invalid settings were saved");
    } catch (const std::runtime_error&) {
      require(read_layout(configured) == settings_revision, "invalid settings leave the file untouched");
    }

    const auto legacy = temporary.path / "legacy.json";
    std::ofstream(legacy) << R"({"version":1,"widgets":[{"id":"old-clock",
      "plugin":"org.plainroot.clock","widget":"clock","output":"default",
      "bounds":{"x":20,"y":10,"width":200,"height":100},"settings":{"time_format":"12h"}}]})";
    const auto old = load_config(legacy).front();
    require(!old.bounds_percent && resolve_bounds(old, 1000, 500) == Bounds{20, 10, 200, 100},
            "existing pixel-based configurations load");
    require(old.clock_appearance == ClockAppearance{}, "legacy clock defaults to digital and theme background");
    auto revision = read_layout(legacy);
    const auto destination = temporary.path / "config/desktop.json";
    save_bounds(legacy, destination, revision, old.id, to_percent({40, 30, 220, 110}, 1000, 500));
    const auto migrated = load_config(destination).front();
    require(!load_config(legacy).front().bounds_percent, "user overlay saves without editing the original preset");
    require(migrated.time_format == "12h" && migrated.bounds_percent &&
            resolve_bounds(migrated, 1000, 500) == Bounds{40, 30, 220, 110}, "save preserves settings and round-trips geometry");
    require(resolve_bounds(migrated, 2000, 1000) == Bounds{80, 60, 440, 220}, "saved percentages scale to a different output");
    save_bounds(destination, destination, revision, old.id, old.placement());
    const auto restored = load_config(destination).front();
    require(restored.placement() == old.placement() && restored.time_format == old.time_format &&
            resolve_bounds(restored, 2000, 1000) == old.legacy_bounds,
            "restoring placement recovers pixel bounds without changing settings");
    save_bounds(destination, destination, revision, old.id, migrated.placement());
    require(load_config(destination).front().placement() == migrated.placement(),
            "redo recovers the exact percentage placement");

    int channel[2];
    require(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel) == 0, "create a worker placement channel");
    for (const auto bounds : {migrated.placement(), old.placement()}) {
      const WidgetUpdate update{WidgetUpdate::placement_changed, bounds, {}};
      require(send(channel[0], &update, sizeof(update), 0) == sizeof(update), "write worker placement");
    }
    require(receive_placement(channel[1]) == old.placement(), "worker gets the latest placement in pixel form");
    close(channel[1]);
    close(channel[0]);

    std::ofstream(destination, std::ios::app) << '\n';
    try {
      save_bounds(destination, destination, revision, old.id, geometry);
      throw std::logic_error("external edit was overwritten");
    } catch (const std::runtime_error&) {
      require(read_layout(destination) == revision + '\n', "save preserves an externally changed config");
    }
    auto remaining_revision = read_layout(destination);
    save_removal(destination, destination, remaining_revision, old.id);
    require(load_config(destination).empty(), "removing the last widget leaves a reloadable layout");
    const auto recovered = prepare_widget(remaining_revision, PLAINROOT_PLUGINS_WIDGET_CLOCK,
                                          "eDP-1", 390, 844);
    require(recovered.widgets.size() == 1, "a removed widget type remains available for placement");
  } catch (const std::exception& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
  return 0;
}
