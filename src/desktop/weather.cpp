#include "weather.hpp"
#include "localization.hpp"

#include <plainroot/net/net.h>
#include <jansson.h>
#include <sqlite3.h>

#include <chrono>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <poll.h>
#include <stdexcept>

namespace plainroot::plugins::desktop {
namespace {
using namespace std::chrono_literals;
constexpr auto refresh_interval = 15min;
constexpr auto retry_interval = 2min;
constexpr size_t max_response_bytes = 128 * 1024;

struct Response {
  std::string body;
  bool done = false;
};

plainroot_net_stream_action_v1 received(const plainroot_net_event_v1* event, void* data) {
  if (event->kind == PLAINROOT_NET_EVENT_COMPLETE) {
    auto& response = *static_cast<Response*>(data);
    response.done = true;
    if (event->outcome == PLAINROOT_NET_OUTCOME_OK && event->http_status == 200 &&
        event->data_size > 0 && event->data_size <= max_response_bytes) {
      try {
        response.body.assign(reinterpret_cast<const char*>(event->data), event->data_size);
      } catch (...) {
        response.body.clear();
      }
    }
  }
  return PLAINROOT_NET_STREAM_CONTINUE;
}

std::string fetch(const std::string& url, std::stop_token stop) {
  plainroot_net_client* client = nullptr;
  if (plainroot_net_client_create_v1(nullptr, &client) != PLAINROOT_NET_OK) return {};
  const std::unique_ptr<plainroot_net_client, decltype(&plainroot_net_client_release_v1)>
      owner(client, plainroot_net_client_release_v1);
  plainroot_net_request_options_v1 options{};
  options.struct_size = sizeof(options);
  options.method = "GET";
  options.url = url.c_str();
  options.maximum_response_bytes = max_response_bytes;
  options.connect_timeout_ms = 5000;
  options.total_timeout_ms = 12000;
  options.redirect_policy = PLAINROOT_NET_REDIRECT_NONE;
  uint64_t request_id{};
  if (plainroot_net_client_submit_v1(client, &options, &request_id) != PLAINROOT_NET_OK)
    return {};
  Response response;
  pollfd fd{plainroot_net_client_notification_fd_v1(client), POLLIN, 0};
  while (!stop.stop_requested() && !response.done) {
    const auto ready = poll(&fd, 1, 200);
    if (ready > 0 && (fd.revents & POLLIN) != 0) {
      size_t dispatched = 0;
      if (plainroot_net_client_dispatch_v1(client, 0, received, &response, &dispatched) != PLAINROOT_NET_OK)
        break;
    } else if ((ready < 0 && errno != EINTR) || (fd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
      break;
    }
  }
  return response.body;
}

class Cache final {
 public:
  Cache() {
    namespace fs = std::filesystem;
    fs::path base;
    if (const auto* xdg = std::getenv("XDG_CACHE_HOME"); xdg && fs::path(xdg).is_absolute())
      base = xdg;
    else if (const auto* home = std::getenv("HOME"); home && fs::path(home).is_absolute())
      base = fs::path(home) / ".cache";
    if (base.empty()) return;
    const auto directory = base / "plainroot/plugins/weather";
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) return;
    sqlite3* db = nullptr;
    const auto result = sqlite3_open_v2((directory / "forecast.sqlite3").c_str(), &db,
                                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    db_.reset(db);
    if (result != SQLITE_OK) { db_.reset(); return; }
    sqlite3_busy_timeout(db_.get(), 500);
    if (sqlite3_exec(db_.get(),
        "CREATE TABLE IF NOT EXISTS forecast (url TEXT PRIMARY KEY, body TEXT NOT NULL, fetched INTEGER NOT NULL)",
        nullptr, nullptr, nullptr) != SQLITE_OK) db_.reset();
  }

  std::pair<std::string, std::time_t> read(const std::string& url) const {
    const auto stmt = prepare("SELECT body,fetched FROM forecast WHERE url=?");
    if (!stmt || sqlite3_bind_text(stmt.get(), 1, url.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_ROW) return {};
    const auto bytes = sqlite3_column_bytes(stmt.get(), 0);
    const auto* body = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    if (!body || bytes <= 0 || static_cast<size_t>(bytes) > max_response_bytes) return {};
    return {std::string(body, bytes), static_cast<std::time_t>(sqlite3_column_int64(stmt.get(), 1))};
  }

  void write(const std::string& url, const std::string& body) const {
    const auto stmt = prepare(
        "INSERT INTO forecast(url,body,fetched) VALUES(?,?,?) ON CONFLICT(url) "
        "DO UPDATE SET body=excluded.body,fetched=excluded.fetched");
    if (stmt && sqlite3_bind_text(stmt.get(), 1, url.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(stmt.get(), 2, body.data(), static_cast<int>(body.size()), SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(stmt.get(), 3, std::time(nullptr)) == SQLITE_OK)
      (void)sqlite3_step(stmt.get());
  }

 private:
  using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
  Statement prepare(const char* sql) const {
    sqlite3_stmt* stmt = nullptr;
    if (db_) (void)sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr);
    return Statement(stmt, sqlite3_finalize);
  }
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
};

const char* condition(int code) {
  if (code == 0) return tr("Clear");
  if (code >= 1 && code <= 3) return tr("Cloudy");
  if (code == 45 || code == 48) return tr("Fog");
  if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82)) return tr("Rain");
  if ((code >= 71 && code <= 77) || (code >= 85 && code <= 86)) return tr("Snow");
  if (code >= 95 && code <= 99) return tr("Thunderstorms");
  return tr("Unknown conditions");
}

std::string daily_line(const char* pattern, const json_t* daily, size_t index) {
  auto value = [&](const char* name) {
    return json_array_get(json_object_get(daily, name), index);
  };
  const auto* low = value("temperature_2m_min");
  const auto* high = value("temperature_2m_max");
  const auto* chance = value("precipitation_probability_max");
  if (!json_is_number(low) || !json_is_number(high)) return {};
  char line[256]{};
  const auto min = json_number_value(low);
  const auto max = json_number_value(high);
  if (std::abs(min) > 200 || std::abs(max) > 200) return {};
  std::snprintf(line, sizeof(line), pattern, min, max);
  const auto probability = json_number_value(chance);
  if (json_is_number(chance) && probability >= 0 && probability <= 100) {
    char rain[64]{};
    std::snprintf(rain, sizeof(rain), tr(" · %.0f%% rain"), probability);
    return std::string(line) + rain;
  }
  return line;
}
}

std::string forecast_url(const Widget& widget) {
  return std::format(
      "https://api.open-meteo.com/v1/forecast?latitude={:.5f}&longitude={:.5f}"
      "&timezone=auto&forecast_days=2&current=temperature_2m,weather_code"
      "&daily=temperature_2m_min,temperature_2m_max,precipitation_probability_max",
      widget.latitude, widget.longitude);
}

Inputs weather_input(const Widget& widget, std::string_view forecast, bool stale) {
  Inputs input{{"location", widget.location == "Nazareth, Israel"
                                ? tr("Nazareth, Israel") : widget.location},
               {"status", tr("Weather unavailable")}};
  if (forecast.empty() || forecast.size() > max_response_bytes) return input;
  std::unique_ptr<json_t, decltype(&json_decref)> data(
      json_loadb(forecast.data(), forecast.size(), JSON_REJECT_DUPLICATES, nullptr), json_decref);
  const auto* current = json_object_get(data.get(), "current");
  const auto* temperature = json_object_get(current, "temperature_2m");
  if (!json_is_number(temperature) || std::abs(json_number_value(temperature)) > 200)
    return input;
  const auto* code = json_object_get(current, "weather_code");
  const auto number = json_integer_value(code);
  input["temperature"] = json_number_value(temperature);
  input["condition"] = condition(json_is_integer(code) && number >= 0 && number <= 99
                                   ? static_cast<int>(number) : -1);
  const auto* daily = json_object_get(data.get(), "daily");
  input["today"] = daily_line(tr("Today %.0f° to %.0f°"), daily, 0);
  input["tomorrow"] = daily_line(tr("Tomorrow %.0f° to %.0f°"), daily, 1);
  input["status"] = stale ? tr("Cached forecast") : "";
  return input;
}

void run_weather(const Widget& widget, std::stop_token stop,
                 const std::function<void(Bindings)>& publish) {
  Cache cache;
  const auto url = forecast_url(widget);
  std::mutex mutex;
  std::condition_variable_any wait;
  std::string cached;
  auto delay = 0s;
  while (!stop.stop_requested()) {
    if (delay > 0s) {
      std::unique_lock lock(mutex);
      wait.wait_for(lock, stop, delay, [] { return false; });
      if (stop.stop_requested()) break;
    }
    // Other widgets or a previous run may have refreshed the same forecast.
    auto [latest, fetched] = cache.read(url);
    const auto age = std::chrono::seconds(std::time(nullptr) - fetched);
    const bool fresh = age >= 0s && age < refresh_interval;
    auto saved = weather_input(widget, latest, !fresh);
    if (saved.contains("temperature")) {
      cached = std::move(latest);
      publish(evaluate_service(widget.service_script, saved));
      if (fresh) {
        delay = refresh_interval - age;
        continue;
      }
    }
    auto body = fetch(url, stop);
    if (stop.stop_requested()) break;
    auto current = weather_input(widget, body, false);
    if (current.contains("temperature")) {
      cache.write(url, body);
      cached = std::move(body);
      delay = refresh_interval;
    } else {
      current = weather_input(widget, cached, true);
      delay = retry_interval;
    }
    publish(evaluate_service(widget.service_script, current));
  }
}
}
