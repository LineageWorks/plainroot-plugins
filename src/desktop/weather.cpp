#include "weather.hpp"
#include "localization.hpp"

#include <jansson.h>
#include <unicode/datefmt.h>
#include <unicode/numberformatter.h>
#include <unicode/timezone.h>
#include <unicode/ulocdata.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <memory>
#include <tuple>

namespace plainroot::plugins::desktop {
namespace {
double number(const json_t* value, double low, double high, double missing) {
  const double n = json_number_value(value);
  return json_is_number(value) && n >= low && n <= high ? n : missing;
}

int code(const json_t* value) {
  return json_is_integer(value) ? static_cast<int>(number(value, 0, 99, -1)) : -1;
}

int64_t timestamp(const json_t* value) {
  const auto t = json_integer_value(value);
  return t > 0 && t < 253402300800LL ? t : 0;
}

const char* condition(int c) {
  switch (c) {
    case 0: return tr("Clear");
    case 1: case 2: return tr("Partly cloudy");
    case 3: return tr("Overcast");
    case 45: case 48: return tr("Fog");
    case 56: case 57: case 66: case 67: return tr("Freezing rain");
    case 51: case 53: case 55: case 61: case 63: case 65:
    case 80: case 81: case 82: return tr("Rain");
    case 71: case 73: case 75: case 77: case 85: case 86: return tr("Snow");
    case 95: case 96: case 99: return tr("Thunderstorms");
    default: return tr("Unknown conditions");
  }
}

ForecastDay decode_day(const json_t* daily, size_t i) {
  const auto value = [&](const char* key) { return json_array_get(json_object_get(daily, key), i); };
  const double low = number(value("temperature_2m_min"), -150, 150, -999);
  const double high = number(value("temperature_2m_max"), -150, 150, -999);
  return {low, high, number(value("precipitation_probability_max"), 0, 100, -1), low != -999 && high != -999};
}

template<class... Args>
std::string message(const char* pattern, const Args&... args) {
  const bool rtl = plainroot_i18n_get_layout_direction_for_tag_v1(plainroot_i18n_language_tag_v1()) ==
                   PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
  // Isolate each formatted measurement or timestamp from its translated sentence.
  const auto isolate = [rtl](const std::string& value) {
    return rtl ? std::string("\u2068") + value + "\u2069" : value;
  };
  return std::apply([pattern](const auto&... values) {
    const int size = std::snprintf(nullptr, 0, pattern, values.c_str()...);
    if (size < 0) return std::string{};
    std::string result(size, '\0');
    std::snprintf(result.data(), result.size() + 1, pattern, values.c_str()...);
    return result;
  }, std::make_tuple(isolate(args)...));
}
}

std::string_view weather_icon(int c, bool night, double wind) {
  switch (c) {
    case 0: return wind >= 50 ? "windy" : night ? "clear-night" : "clear";
    case 1: case 2: return night ? "few-clouds-night" : "few-clouds";
    case 3: return "overcast";
    case 45: case 48: return "fog";
    case 56: case 57: case 66: case 67: return "freezing-rain";
    case 51: case 61: return "light-rain";
    case 53: case 55: case 80: return "showers-scattered";
    case 63: case 81: return "showers";
    case 65: case 82: return "heavy-rain";
    case 71: case 73: case 75: case 77: case 85: case 86: return "snow";
    case 95: case 96: case 99: return "storm";
    default: return {};
  }
}

std::string_view weather_scene(const ForecastSnapshot& f) {
  const auto icon = weather_icon(f.weather_code, f.day == 0);
  if (!f.available || icon.empty()) return "cloudy";
  if (icon == "storm") return "thunderstorm";
  if (icon.ends_with("rain") || icon.starts_with("showers")) return "rain";
  if (icon == "snow") return "snow";
  if (icon == "fog") return "fog";
  if (icon == "overcast") return "cloudy";
  if (f.observed && f.sunrise && std::abs(f.observed - f.sunrise) <= 1800) return "sunrise";
  if (f.observed && f.sunset && std::abs(f.observed - f.sunset) <= 1800) return "sunset";
  if (icon.starts_with("few-clouds")) return "partly-cloudy";
  return f.day == 0 ? "clear-night" : "clear-day";
}

std::string forecast_url(const Widget& widget) {
  const auto coordinate = [](double v) { return std::abs(v) < 0.000005 ? 0.0 : v; };
  return std::format(
      "https://api.open-meteo.com/v1/forecast?latitude={:.5f}&longitude={:.5f}"
      "&timezone=auto&timeformat=unixtime&forecast_days=2"
      "&current=temperature_2m,weather_code,is_day,apparent_temperature,relative_humidity_2m,wind_speed_10m"
      "&hourly=temperature_2m,weather_code,is_day"
      "&daily=temperature_2m_min,temperature_2m_max,precipitation_probability_max,sunrise,sunset",
      coordinate(widget.latitude), coordinate(widget.longitude));
}

ForecastSnapshot decode_forecast(std::string_view body, bool stale) {
  if (body.empty() || body.size() > max_forecast_response_bytes) return {};
  std::unique_ptr<json_t, decltype(&json_decref)> data(
      json_loadb(body.data(), body.size(), JSON_REJECT_DUPLICATES, nullptr), json_decref);
  const auto* current = json_object_get(data.get(), "current");
  const auto field = [current](const char* key) { return json_object_get(current, key); };
  ForecastSnapshot f;
  f.temperature = number(field("temperature_2m"), -200, 200, -999);
  if (f.temperature == -999) return {};
  f.available = true;
  f.stale = stale;
  f.weather_code = code(field("weather_code"));
  f.day = static_cast<int>(number(field("is_day"), 0, 1, -1));
  f.feels_like = number(field("apparent_temperature"), -200, 200, -999);
  f.humidity = number(field("relative_humidity_2m"), 0, 100, -1);
  f.wind = number(field("wind_speed_10m"), 0, 600, -1);
  f.observed = timestamp(field("time"));
  const auto* zone = json_string_value(json_object_get(data.get(), "timezone"));
  if (zone && std::strlen(zone) < f.timezone.size()) std::strcpy(f.timezone.data(), zone);
  const auto* daily = json_object_get(data.get(), "daily");
  f.today = decode_day(daily, 0);
  f.tomorrow = decode_day(daily, 1);
  f.sunrise = timestamp(json_array_get(json_object_get(daily, "sunrise"), 0));
  f.sunset = timestamp(json_array_get(json_object_get(daily, "sunset"), 0));
  const auto* hourly = json_object_get(data.get(), "hourly");
  auto* times = json_object_get(hourly, "time");
  size_t next = 0;
  for (size_t i = 0; f.observed && i < json_array_size(times) && next < f.hours.size(); ++i) {
    const auto t = timestamp(json_array_get(times, i));
    if (t <= f.observed) continue;
    const auto at = [&](const char* key) { return json_array_get(json_object_get(hourly, key), i); };
    const auto temp = number(at("temperature_2m"), -200, 200, -999);
    if (temp != -999) f.hours[next++] = {t, temp, code(at("weather_code")), json_integer_value(at("is_day")) == 0};
  }
  return f;
}

Inputs weather_input(const Widget& widget, const ForecastSnapshot& f) {
  const auto* lang = plainroot_i18n_language_tag_v1();
  const auto locale = icu::Locale::createCanonical(lang ? lang : "en");
  UErrorCode error = U_ZERO_ERROR;
  const auto system = ulocdata_getMeasurementSystem(locale.getName(), &error);
  const auto& units = widget.weather_units;
  const bool fahrenheit = units.temperature == 2 || (!units.temperature && system == UMS_US);
  const auto measure = [&](double value, const icu::MeasureUnit& unit, UNumberUnitWidth width) {
    UErrorCode status = U_ZERO_ERROR;
    auto formatted = icu::number::NumberFormatter::withLocale(locale)
        .unit(unit).unitWidth(width).precision(icu::number::Precision::integer())
        .formatDouble(value, status).toString(status);
    std::string result;
    return U_SUCCESS(status) ? formatted.toUTF8String(result) : std::string("—");
  };
  const auto percentage = [&](double value) {
    return measure(value, icu::MeasureUnit::getPercent(), UNUM_UNIT_WIDTH_SHORT);
  };
  const auto temp = [&](double c) {
    return measure(fahrenheit ? c * 1.8 + 32 : c, icu::MeasureUnit::getGenericTemperature(), UNUM_UNIT_WIDTH_NARROW);
  };
  const auto wind_unit = units.wind ? units.wind : (system == UMS_SI ? 1 : 2);
  const auto speed_unit = wind_unit == 2 ? icu::MeasureUnit::getMilePerHour() :
                          wind_unit == 3 ? icu::MeasureUnit::getMeterPerSecond() : icu::MeasureUnit::getKilometerPerHour();
  const auto daily = [&](const char* pattern, const char* with_rain, const ForecastDay& d) {
    const auto low = d.available ? temp(d.low) : "—", high = d.available ? temp(d.high) : "—";
    return d.available && d.rain >= 0 ? message(with_rain, low, high, percentage(d.rain)) : message(pattern, low, high);
  };
  const char* clock = units.time == 1 ? "hm" : units.time == 2 ? "Hm" : "jm";
  const auto time = [&](int64_t t, bool date = false) -> std::string {
    if (!t || !f.timezone.front()) return "—";
    UErrorCode status = U_ZERO_ERROR;
    std::unique_ptr<icu::DateFormat> formatter(icu::DateFormat::createInstanceForSkeleton(
        (date ? std::string("Md") + clock : std::string(clock)).c_str(), locale, status));
    if (U_FAILURE(status) || !formatter) return "—";
    formatter->adoptTimeZone(icu::TimeZone::createTimeZone(f.timezone.data()));
    icu::UnicodeString formatted;
    formatter->format(t * 1000.0, formatted);
    std::string utf8;
    return formatted.toUTF8String(utf8);
  };
  Inputs input{{"location", widget.location == "Nazareth, Israel" ? tr("Nazareth, Israel") : widget.location},
      {"temperature_display", f.available ? measure(fahrenheit ? f.temperature * 1.8 + 32 : f.temperature,
          fahrenheit ? icu::MeasureUnit::getFahrenheit() : icu::MeasureUnit::getCelsius(), UNUM_UNIT_WIDTH_SHORT) : "—"},
      {"summary", !f.available ? tr("Offline") : f.stale ? tr("Cached") : ""},
      {"short_temp", f.available ? temp(f.temperature) : "—"},
      {"condition", f.available ? condition(f.weather_code) : tr("Weather unavailable")},
      {"today", daily(tr("Today  %s / %s"), tr("Today  %s / %s · %s rain"), f.today)},
      {"tomorrow", daily(tr("Tomorrow  %s / %s"), tr("Tomorrow  %s / %s · %s rain"), f.tomorrow)},
      {"feels", message(tr("Feels like %s"), f.feels_like == -999 ? std::string("—") : temp(f.feels_like))},
      {"humidity", message(tr("Humidity %s"), f.humidity < 0 ? std::string("—") : percentage(f.humidity))},
      {"wind", message(tr("Wind %s"), f.wind < 0 ? std::string("—") :
          measure(f.wind * (wind_unit == 2 ? 0.621371 : wind_unit == 3 ? 1 / 3.6 : 1), speed_unit, UNUM_UNIT_WIDTH_SHORT))},
      {"status", f.stale ? tr("Cached forecast") : ""}, {"updated", f.fetched ? message(tr("Updated %s"), time(f.fetched, true)) : ""}};
  if (f.available) input["temperature"] = f.temperature;
  for (size_t i = 0; i < f.hours.size(); ++i) {
    const auto& hour = f.hours[i];
    const auto suffix = std::to_string(i + 1);
    input["hour" + suffix] = time(hour.time);
    input["temp" + suffix] = hour.time ? temp(hour.temperature) : "—";
  }
  return input;
}
}
