#pragma once

#include "config.hpp"
#include "service.hpp"

#include <cstddef>
#include <string>
#include <string_view>

namespace plainroot::plugins::desktop {

inline constexpr std::size_t max_forecast_response_bytes = 128 * 1024;

struct ForecastDay {
  double low = 0.0;
  double high = 0.0;
  double rain = -1.0;
  bool available = false;
  bool operator==(const ForecastDay&) const = default;
};

struct ForecastHour {
  int64_t time{};
  double temperature{};
  int code = -1;
  bool night = false;
  bool operator==(const ForecastHour&) const = default;
};

struct ForecastSnapshot {
  double temperature = 0.0;
  ForecastDay today;
  ForecastDay tomorrow;
  int weather_code = -1;
  bool available = false;
  bool stale = false;
  int day = -1;
  int64_t observed{}, sunrise{}, sunset{}, fetched{};
  std::array<char, 64> timezone{};
  double feels_like = -999, humidity = -1, wind = -1;
  std::array<ForecastHour, 3> hours{};
  bool operator==(const ForecastSnapshot&) const = default;
};

std::string_view weather_icon(int code, bool night, double wind = -1);
enum class WeatherScene { neutral, day, night, sunrise, sunset, cloud, rain, storm, snow, fog };
WeatherScene weather_scene(const ForecastSnapshot& forecast);
std::string forecast_url(const Widget& widget);
ForecastSnapshot decode_forecast(std::string_view body, bool stale);
Inputs weather_input(const Widget& widget, const ForecastSnapshot& forecast);
}
