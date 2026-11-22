#include "weather.hpp"
#include "localization.hpp"

#include <jansson.h>

#include <cmath>
#include <cstdio>
#include <format>
#include <memory>

namespace plainroot::plugins::desktop {
namespace {
const char* condition(int code) {
  if (code == 0) return tr("Clear");
  if (code >= 1 && code <= 3) return tr("Cloudy");
  if (code == 45 || code == 48) return tr("Fog");
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return tr("Rain");
  if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return tr("Snow");
  if (code >= 95 && code <= 99) return tr("Thunderstorms");
  return tr("Unknown conditions");
}


ForecastDay decode_day(const json_t* daily, size_t index) {
  const auto value = [&](const char* name) {
    return json_array_get(json_object_get(daily, name), index);
  };
  const auto* low = value("temperature_2m_min");
  const auto* high = value("temperature_2m_max");
  if (!json_is_number(low) || !json_is_number(high)) return {};
  const auto min = json_number_value(low);
  const auto max = json_number_value(high);
  if (std::abs(min) > 200 || std::abs(max) > 200) return {};
  const auto* chance = value("precipitation_probability_max");
  const auto probability = json_number_value(chance);
  return {min, max, json_is_number(chance) && probability >= 0 && probability <= 100
                        ? probability : -1.0, true};
}

std::string daily_line(const char* pattern, const ForecastDay& day) {
  if (!day.available) return {};
  char line[256]{};
  std::snprintf(line, sizeof(line), pattern, day.low, day.high);
  if (day.rain >= 0) {
    char rain[64]{};
    std::snprintf(rain, sizeof(rain), tr(" · %.0f%% rain"), day.rain);
    return std::string(line) + rain;
  }
  return line;
}
}

std::string forecast_url(const Widget& widget) {
  const auto coordinate = [](double value) {
    return std::abs(value) < 0.000005 ? 0.0 : value;
  };
  return std::format(
      "https://api.open-meteo.com/v1/forecast?latitude={:.5f}&longitude={:.5f}"
      "&timezone=auto&forecast_days=2&current=temperature_2m,weather_code"
      "&daily=temperature_2m_min,temperature_2m_max,precipitation_probability_max",
      coordinate(widget.latitude), coordinate(widget.longitude));
}

ForecastSnapshot decode_forecast(std::string_view body, bool stale) {
  if (body.empty() || body.size() > max_forecast_response_bytes) return {};
  std::unique_ptr<json_t, decltype(&json_decref)> data(
      json_loadb(body.data(), body.size(), JSON_REJECT_DUPLICATES, nullptr), json_decref);
  const auto* current = json_object_get(data.get(), "current");
  const auto* temperature = json_object_get(current, "temperature_2m");
  if (!json_is_number(temperature) || std::abs(json_number_value(temperature)) > 200)
    return {};
  const auto* code = json_object_get(current, "weather_code");
  const auto number = json_integer_value(code);
  const auto* daily = json_object_get(data.get(), "daily");
  return {json_number_value(temperature), decode_day(daily, 0), decode_day(daily, 1),
          json_is_integer(code) && number >= 0 && number <= 99 ? static_cast<int>(number) : -1,
          true, stale};
}

Inputs weather_input(const Widget& widget, const ForecastSnapshot& forecast) {
  Inputs input{{"location", widget.location == "Nazareth, Israel"
                                ? tr("Nazareth, Israel") : widget.location},
               {"status", tr("Weather unavailable")}};
  if (!forecast.available) return input;
  input["temperature"] = forecast.temperature;
  input["condition"] = condition(forecast.weather_code);
  input["today"] = daily_line(tr("Today %.0f° to %.0f°"), forecast.today);
  input["tomorrow"] = daily_line(tr("Tomorrow %.0f° to %.0f°"), forecast.tomorrow);
  input["status"] = forecast.stale ? tr("Cached forecast") : "";
  return input;
}
}
