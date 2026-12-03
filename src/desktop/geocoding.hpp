#pragma once

#include "config.hpp"

#include <plainroot/net/net.h>

#include <functional>
#include <memory>

namespace plainroot::plugins::desktop {

struct WeatherPlace {
  int id{};
  std::string label, suggestion;
  double latitude{}, longitude{};
};

// Delivers the latest request on the toolkit's GLib main context.
class Geocoding {
 public:
  static constexpr size_t max_results = 5;
  using Results = std::optional<std::vector<WeatherPlace>>;
  using Callback = std::function<void(Results)>;
  explicit Geocoding(std::string base = "https://geocoding-api.open-meteo.com/v1/");
  ~Geocoding();
  void search(std::string_view query, Callback done);
  void resolve(const Widget& widget, std::function<void(const WeatherPlace&)> done);
  void cancel();

 private:
  void request(std::string path, bool single, Callback done);
  void dispatch();
  std::string base_;
  std::unique_ptr<plainroot_net_client, decltype(&plainroot_net_client_release_v1)>
      client_{nullptr, plainroot_net_client_release_v1};
  unsigned watch_{};
  uint64_t active_{};
  bool single_{};
  Callback done_;
};

}
