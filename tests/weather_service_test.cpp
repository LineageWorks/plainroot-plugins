#include "desktop/weather_service.hpp"
#include "desktop/geocoding.hpp"

#include <glib.h>
#include <plainroot/i18n/i18n.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <poll.h>
#include <thread>

using namespace std::chrono_literals;
using plainroot::plugins::desktop::WeatherService;

namespace {
void require(bool condition, const char* message) {
  if (condition) return;
  std::fprintf(stderr, "%s\n", message);
  std::exit(1);
}

template <typename Check>
void until(WeatherService& service, const WeatherService::Locations& locations,
           Check check, const char* message) {
  const auto deadline = WeatherService::Clock::now() + 4s;
  do {
    service.update(locations);
    if (check()) return;
    pollfd event{service.notification_fd(), POLLIN, 0};
    (void)poll(&event, 1, 20);
  } while (WeatherService::Clock::now() < deadline);
  require(false, message);
}

void test_weather_card() {
  using namespace plainroot::plugins::desktop;
  const auto storm = decode_forecast(R"({
    "timezone":"Europe/Berlin",
    "current":{"time":1764583200,"temperature_2m":10,"is_day":0,"weather_code":95,
               "wind_speed_10m":36,"relative_humidity_2m":81,"apparent_temperature":7},
    "daily":{"sunrise":[1764583210],"sunset":[1764619210]},
    "hourly":{"time":[1764583200,1764586800,1764590400,1764594000],
              "temperature_2m":[10,11,null,12],"weather_code":[95,2,0,66],"is_day":[0,1,1,1]}
  })", true);
  require(weather_scene(storm) == "thunderstorm" && storm.hours[0].temperature == 11 &&
          storm.hours[1].code == 66 && !storm.hours[2].time, "precipitation takes priority and hours start after now");
  auto clear = storm;
  clear.weather_code = 0;
  require(weather_scene(clear) == "sunrise" && weather_icon(2, true) == "few-clouds-night" &&
          weather_icon(66, false) == "freezing-rain" && weather_icon(61, false) == "light-rain" &&
          weather_icon(82, false) == "heavy-rain", "solar transitions and night or freezing condition icons");
  clear.sunrise = 0;
  clear.weather_code = 2;
  require(weather_scene(clear) == "partly-cloudy" && weather_scene({}) == "cloudy",
          "partly cloudy and unavailable forecasts select the manifest scenes");
  Widget widget{};
  widget.weather_units = {2, 3, 2};
  const auto data = weather_input(widget, storm);
  require(std::get<std::string>(data.at("temperature_display")).find("50") != std::string::npos &&
          std::get<std::string>(data.at("wind")).find("10 m/s") != std::string::npos &&
          std::get<std::string>(data.at("temp3")) == "—", "unit overrides and missing readings");
}

void test_geocoding(const std::string& base) {
  using namespace plainroot::plugins::desktop;
  const plainroot_i18n_options_v1 locale{sizeof(locale), "C", "de-DE"};
  require(plainroot_i18n_initialize_v1(&locale, nullptr, 0) == PLAINROOT_I18N_RESULT_OK,
          "initialize the geocoding language");
  Geocoding lookup(base + "/");
  const auto dispatch_until = [](bool& done) {
    const auto deadline = WeatherService::Clock::now() + 3s;
    while (!done && WeatherService::Clock::now() < deadline) {
      g_main_context_iteration(nullptr, false);
      std::this_thread::sleep_for(5ms);
    }
    require(done, "geocoding completion timed out");
  };
  lookup.search("obsolete", [](auto) { require(false, "cancelled query replaced current matches"); });
  bool done = false;
  lookup.search("München &", [&](Geocoding::Results places) {
    require(places && places->size() == 2 && places->front().id == 10 &&
            places->back().id == 20 && places->front().label == "München, Deutschland" &&
            places->front().suggestion == "München, Bayern, Deutschland",
            "expected valid localized matches in provider order");
    done = true;
  });
  dispatch_until(done);
  Widget widget{};
  widget.location = "Munich";
  widget.latitude = 48.14;
  widget.longitude = 11.58;
  for (int id : {10, 0}) {
    widget.location_id = id;
    done = false;
    lookup.resolve(widget, [&](const WeatherPlace& place) {
      require(place.id == 10 && place.label == "München, Deutschland",
              "saved ID or legacy coordinates must identify the same city");
      done = true;
    });
    dispatch_until(done);
  }
  for (const auto query : {"empty", "failure"}) {
    done = false;
    lookup.search(query, [&](Geocoding::Results places) {
      require(std::string_view(query) == "empty" ? places && places->empty() : !places,
              "distinguish no matches from a network failure");
      done = true;
    });
    dispatch_until(done);
  }
}

}

int main(int argc, char** argv) {
  require(argc == 3, "expected a weather fixture URL and marker directory");
  const std::string address(argv[1]);
  test_geocoding(address);
  test_weather_card();
  const std::filesystem::path markers(argv[2]);
  const auto shared = address + "/shared";
  const auto stale = address + "/stale";
  const auto pending = address + "/pending";
  WeatherService service;
  const WeatherService::Locations locations{shared, shared, shared, stale, pending};

  until(service, locations, [&] {
    const auto fresh = service.forecast(shared);
    return fresh && fresh->available && !fresh->stale && fresh->temperature == 21 &&
           std::filesystem::exists(markers / "stale-started") &&
           std::filesystem::exists(markers / "pending-started");
  }, "expected a shared forecast and two concurrent requests");

  const auto cached = service.forecast(stale);
  require(cached && cached->available && cached->stale && cached->temperature == 17,
          "refresh failure must preserve the last forecast");
  const auto deadline = WeatherService::Clock::now() + 4s;
  do {
    service.update({shared, stale});
    if (std::filesystem::exists(markers / "pending-cancelled")) break;
    std::this_thread::sleep_for(20ms);
  } while (WeatherService::Clock::now() < deadline);
  require(std::filesystem::exists(markers / "pending-cancelled"),
          "removing a location's last subscriber must cancel its request");
  require(service.forecast(stale) == cached && !service.forecast(pending),
          "forecast state must be scoped to active locations");

  service.update({});
  require(service.notification_fd() < 0 && service.next_deadline() == WeatherService::Clock::time_point::max(),
          "the forecast service must sleep after the last subscriber leaves");
  service.update({shared});
  require(service.forecast(shared) && !service.forecast(shared)->stale,
          "resubscribing should reuse a fresh cached forecast");
  return 0;
}
