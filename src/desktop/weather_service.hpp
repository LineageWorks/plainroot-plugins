#pragma once

#include "weather.hpp"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>

namespace plainroot::plugins::desktop {

class WeatherService {
 public:
  using Clock = std::chrono::steady_clock;
  using Locations = std::set<std::string, std::less<>>;

  WeatherService();
  ~WeatherService();

  void update(const Locations& subscriptions);
  std::optional<ForecastSnapshot> forecast(std::string_view url) const;
  int notification_fd() const;
  Clock::time_point next_deadline() const;

 private:
  class State;
  std::unique_ptr<State> state_;
};

void run_weather(const Widget& widget, std::stop_token stop,
                 const std::function<void(ForecastSnapshot)>& publish);

}
