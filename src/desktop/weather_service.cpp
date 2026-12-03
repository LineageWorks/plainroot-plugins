#include "weather_service.hpp"

#include <plainroot/net/net.h>
#include <sqlite3.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <map>
#include <poll.h>
#include <stdexcept>
#include <sys/eventfd.h>
#include <unistd.h>

namespace plainroot::plugins::desktop {
namespace {
using namespace std::chrono_literals;
using Clock = WeatherService::Clock;
constexpr auto refresh_interval = 15min;
constexpr auto initial_retry = 2min;
constexpr std::size_t max_in_flight = 4;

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
    sqlite3_busy_timeout(db_.get(), 50);
    if (sqlite3_exec(db_.get(),
        "CREATE TABLE IF NOT EXISTS forecast (url TEXT PRIMARY KEY, body TEXT NOT NULL, fetched INTEGER NOT NULL)",
        nullptr, nullptr, nullptr) != SQLITE_OK) db_.reset();
    prune();
  }

  std::pair<std::string, std::time_t> read(const std::string& url) const {
    const auto stmt = prepare("SELECT body,fetched FROM forecast WHERE url=?");
    if (!stmt || sqlite3_bind_text(stmt.get(), 1, url.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(stmt.get()) != SQLITE_ROW) return {};
    const auto bytes = sqlite3_column_bytes(stmt.get(), 0);
    const auto* body = reinterpret_cast<const char*>(sqlite3_column_text(stmt.get(), 0));
    if (!body || bytes <= 0 || static_cast<size_t>(bytes) > max_forecast_response_bytes) return {};
    return {std::string(body, bytes), static_cast<std::time_t>(sqlite3_column_int64(stmt.get(), 1))};
  }

  void write(const std::string& url, const std::string& body) const {
    const auto stmt = prepare(
        "INSERT INTO forecast(url,body,fetched) VALUES(?,?,?) ON CONFLICT(url) "
        "DO UPDATE SET body=excluded.body,fetched=excluded.fetched");
    if (stmt && sqlite3_bind_text(stmt.get(), 1, url.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_text(stmt.get(), 2, body.data(), static_cast<int>(body.size()), SQLITE_TRANSIENT) == SQLITE_OK &&
        sqlite3_bind_int64(stmt.get(), 3, std::time(nullptr)) == SQLITE_OK)
      if (sqlite3_step(stmt.get()) == SQLITE_DONE) prune();
  }

 private:
  void prune() const {
    if (db_) (void)sqlite3_exec(db_.get(),
        "DELETE FROM forecast WHERE url IN (SELECT url FROM forecast "
        "ORDER BY fetched DESC, url LIMIT -1 OFFSET 64)", nullptr, nullptr, nullptr);
  }

  using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
  Statement prepare(const char* sql) const {
    sqlite3_stmt* stmt = nullptr;
    if (db_) (void)sqlite3_prepare_v2(db_.get(), sql, -1, &stmt, nullptr);
    return Statement(stmt, sqlite3_finalize);
  }
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_{nullptr, sqlite3_close};
};

}

class WeatherService::State {
 public:
  struct Location {
    std::optional<ForecastSnapshot> snapshot;
    Clock::time_point due = Clock::now();
    std::chrono::minutes retry = initial_retry;
    std::uint64_t request_id = 0;
  };

  void initialize(Location& location, const std::string& url) {
    if (!cache) cache = std::make_unique<Cache>();
    auto [body, fetched] = cache->read(url);
    bool previous_format = false;
    if (body.empty() && url.starts_with("https://api.open-meteo.com/v1/forecast?latitude=")) {
      if (const auto query = url.find("&timezone="); query != std::string::npos) {
        const auto old_key = url.substr(0, query) + "&timezone=auto&forecast_days=2&current=temperature_2m,weather_code"
            "&daily=temperature_2m_min,temperature_2m_max,precipitation_probability_max";
        std::tie(body, fetched) = cache->read(old_key);
        previous_format = true;
      }
    }
    const auto age = std::chrono::seconds(std::time(nullptr) - fetched);
    const bool fresh = !previous_format && age >= 0s && age < refresh_interval;
    const auto forecast = decode_forecast(body, !fresh);
    if (!forecast.available) return;
    location.snapshot = forecast;
    location.snapshot->fetched = fetched;
    if (fresh) location.due = Clock::now() + refresh_interval - age;
  }

  void failed(Location& location) {
    if (!location.snapshot) location.snapshot.emplace();
    if (location.snapshot->available) location.snapshot->stale = true;
    location.due = Clock::now() + location.retry;
    location.retry = std::min(location.retry * 2, refresh_interval);
  }

  bool prepare_client() {
    if (client) return true;
    plainroot_net_client_options_v1 options{};
    options.struct_size = sizeof(options);
    options.maximum_outstanding_requests = max_in_flight;
    options.maximum_response_bytes = max_forecast_response_bytes;
    options.maximum_in_flight_body_bytes = max_in_flight * max_forecast_response_bytes;
    plainroot_net_client* raw = nullptr;
    if (plainroot_net_client_create_v1(&options, &raw) != PLAINROOT_NET_OK) return false;
    client.reset(raw);
    return true;
  }

  void submit(const std::string& url, Location& location) {
    if (!prepare_client()) {
      failed(location);
      return;
    }
    plainroot_net_request_options_v1 request{};
    request.struct_size = sizeof(request);
    request.method = "GET";
    request.url = url.c_str();
    request.connect_timeout_ms = 5000;
    request.total_timeout_ms = 12000;
    request.redirect_policy = PLAINROOT_NET_REDIRECT_NONE;
    const auto result = plainroot_net_client_submit_v1(client.get(), &request, &location.request_id);
    if (result == PLAINROOT_NET_QUEUE_FULL)
      location.due = Clock::now() + 1s;
    else if (result != PLAINROOT_NET_OK)
      failed(location);
  }

  static plainroot_net_stream_action_v1 received(const plainroot_net_event_v1* event,
                                                  void* data) noexcept {
    auto& service = *static_cast<State*>(data);
    if (event->kind != PLAINROOT_NET_EVENT_COMPLETE) return PLAINROOT_NET_STREAM_CONTINUE;
    for (auto& [url, location] : service.locations) {
      if (location.request_id != event->request_id) continue;
      location.request_id = 0;
      try {
        if (event->outcome == PLAINROOT_NET_OUTCOME_OK && event->http_status == 200 &&
            event->data != nullptr && event->data_size <= max_forecast_response_bytes) {
          const std::string body(reinterpret_cast<const char*>(event->data), event->data_size);
          const auto forecast = decode_forecast(body, false);
          if (forecast.available) {
            service.cache->write(url, body);
            location.snapshot = forecast;
            location.snapshot->fetched = std::time(nullptr);
            location.due = Clock::now() + refresh_interval;
            location.retry = initial_retry;
            break;
          }
        }
      } catch (...) {
        // A failed refresh leaves the last usable forecast available.
      }
      service.failed(location);
      break;
    }
    return PLAINROOT_NET_STREAM_CONTINUE;
  }

  auto in_flight() const {
    return static_cast<std::size_t>(std::ranges::count_if(locations,
        [](const auto& entry) { return entry.second.request_id != 0; }));
  }

  std::map<std::string, Location, std::less<>> locations;
  std::unique_ptr<Cache> cache;
  std::unique_ptr<plainroot_net_client, decltype(&plainroot_net_client_release_v1)>
      client{nullptr, plainroot_net_client_release_v1};
};

WeatherService::WeatherService() : state_(std::make_unique<State>()) {}
WeatherService::~WeatherService() = default;

void WeatherService::update(const Locations& subscriptions) {
  auto& state = *state_;
  for (auto it = state.locations.begin(); it != state.locations.end();) {
    if (subscriptions.contains(it->first)) {
      ++it;
    } else {
      if (it->second.request_id != 0)
        plainroot_net_client_cancel_v1(state.client.get(), it->second.request_id);
      it = state.locations.erase(it);
    }
  }
  if (subscriptions.empty()) {
    state.client.reset();
    state.cache.reset();
    return;
  }
  for (const auto& url : subscriptions) {
    auto [it, inserted] = state.locations.try_emplace(url);
    if (inserted) state.initialize(it->second, url);
  }
  if (state.client) {
    std::size_t dispatched = 0;
    (void)plainroot_net_client_dispatch_v1(state.client.get(), 0, State::received,
                                          &state, &dispatched);
  }
  auto pending = state.in_flight();
  for (auto& [url, location] : state.locations) {
    if (pending >= max_in_flight) break;
    if (location.request_id == 0 && location.due <= Clock::now()) {
      state.submit(url, location);
      if (location.request_id != 0) ++pending;
    }
  }
}

std::optional<ForecastSnapshot> WeatherService::forecast(std::string_view url) const {
  const auto found = state_->locations.find(url);
  return found == state_->locations.end() ? std::nullopt : found->second.snapshot;
}

int WeatherService::notification_fd() const {
  return plainroot_net_client_notification_fd_v1(state_->client.get());
}

Clock::time_point WeatherService::next_deadline() const {
  auto next = Clock::time_point::max();
  if (state_->in_flight() < max_in_flight)
    for (const auto& [url, location] : state_->locations) {
      (void)url;
      if (location.request_id == 0) next = std::min(next, location.due);
    }
  return next;
}

void run_weather(const Widget& widget, std::stop_token stop,
                 const std::function<void(ForecastSnapshot)>& publish) {
  const auto close_fd = [](int* fd) { if (*fd >= 0) close(*fd); };
  int stop_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  const std::unique_ptr<int, decltype(close_fd)> owner(&stop_fd, close_fd);
  if (stop_fd < 0) throw std::runtime_error("unable to wait for forecast updates");
  const std::stop_callback wake(stop, [stop_fd] { (void)eventfd_write(stop_fd, 1); });
  const auto url = forecast_url(widget);
  const WeatherService::Locations subscriptions{url};
  WeatherService service;
  std::optional<ForecastSnapshot> previous;
  while (!stop.stop_requested()) {
    service.update(subscriptions);
    if (const auto next = service.forecast(url); next && next != previous) {
      publish(*next);
      previous = next;
    }
    const auto due = service.next_deadline();
    const auto timeout = due == Clock::time_point::max() ? -1 : static_cast<int>(std::max(
        0ms, std::chrono::ceil<std::chrono::milliseconds>(due - Clock::now())).count());
    pollfd fds[]{{stop_fd, POLLIN, 0}, {service.notification_fd(), POLLIN, 0}};
    if (poll(fds, 2, timeout) < 0 && errno != EINTR) break;
  }
}

}
