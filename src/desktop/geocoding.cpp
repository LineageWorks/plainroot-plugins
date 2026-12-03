#include "geocoding.hpp"
#include "localization.hpp"

#include <glib-unix.h>
#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <utility>

namespace plainroot::plugins::desktop {
namespace {
constexpr size_t max_bytes = 65536;

void append_part(std::string& label, const char* part) {
  if (part && *part) label.append(", ").append(part);
}

Geocoding::Results decode(const plainroot_net_event_v1& event, bool single) {
  if (event.outcome != PLAINROOT_NET_OUTCOME_OK || event.http_status != 200 ||
      !event.data || event.data_size > max_bytes) return {};
  std::unique_ptr<json_t, decltype(&json_decref)> root(json_loadb(
      reinterpret_cast<const char*>(event.data), event.data_size, JSON_REJECT_DUPLICATES, nullptr), json_decref);
  if (!json_is_object(root.get()) || json_is_true(json_object_get(root.get(), "error"))) return {};
  std::vector<WeatherPlace> places;
  auto* results = json_object_get(root.get(), "results");
  if (!single && results && !json_is_array(results)) return {};
  const size_t count = single ? 1 : std::min(Geocoding::max_results, json_array_size(results));
  for (size_t i = 0; i < count; ++i) {
    auto* entry = single ? root.get() : json_array_get(results, i);
    const auto id = json_integer_value(json_object_get(entry, "id"));
    const auto* name = json_string_value(json_object_get(entry, "name"));
    auto* lat = json_object_get(entry, "latitude");
    auto* lon = json_object_get(entry, "longitude");
    if (id <= 0 || id > std::numeric_limits<int>::max() || !name || !*name ||
        !json_is_number(lat) || std::abs(json_number_value(lat)) > 90 ||
        !json_is_number(lon) || std::abs(json_number_value(lon)) > 180) continue;
    WeatherPlace place{static_cast<int>(id), name, name, json_number_value(lat), json_number_value(lon)};
    const auto* region = json_string_value(json_object_get(entry, "admin1"));
    const auto* country = json_string_value(json_object_get(entry, "country"));
    if (region && region != place.label && (!country || std::string_view(region) != country))
      append_part(place.suggestion, region);
    if (country && country != place.label) {
      append_part(place.label, country);
      append_part(place.suggestion, country);
    }
    if (place.suggestion.size() <= max_location_bytes) places.push_back(std::move(place));
  }
  return places;
}
}

Geocoding::Geocoding(std::string base) : base_(std::move(base)) {}
Geocoding::~Geocoding() {
  if (watch_) g_source_remove(watch_);
}

void Geocoding::cancel() {
  if (active_) plainroot_net_client_cancel_v1(client_.get(), std::exchange(active_, 0));
  done_ = {};
}

void Geocoding::search(std::string_view query, Callback done) {
  const std::unique_ptr<char, decltype(&g_free)> escaped(
      g_uri_escape_string(std::string(query).c_str(), nullptr, false), g_free);
  request(std::format("search?count={}&name={}", max_results, escaped.get()), false, std::move(done));
}

void Geocoding::resolve(const Widget& widget, std::function<void(const WeatherPlace&)> done) {
  const auto match = [id = widget.location_id, lat = widget.latitude, lon = widget.longitude,
                      done = std::move(done)](Results results) {
    if (!results) return;
    for (const auto& place : *results) {
      const bool same_coordinates = std::abs(place.latitude - lat) < 0.001 && std::abs(place.longitude - lon) < 0.001;
      if (id ? place.id == id : same_coordinates) {
        done(place);
        return;
      }
    }
  };
  if (widget.location_id) request("get?id=" + std::to_string(widget.location_id), true, match);
  else search(widget.location.substr(0, widget.location.find(',')), match);
}

void Geocoding::request(std::string path, bool single, Callback done) {
  cancel();
  if (!client_) {
    plainroot_net_client_options_v1 options{};
    options.struct_size = sizeof(options);
    options.maximum_response_bytes = max_bytes;
    plainroot_net_client* raw = nullptr;
    if (plainroot_net_client_create_v1(&options, &raw) != PLAINROOT_NET_OK) {
      done({});
      return;
    }
    client_.reset(raw);
    watch_ = g_unix_fd_add(plainroot_net_client_notification_fd_v1(raw), G_IO_IN,
        [](int, GIOCondition, void* data) -> gboolean {
          static_cast<Geocoding*>(data)->dispatch();
          return G_SOURCE_CONTINUE;
        }, this);
  }
  const auto* tag = plainroot_i18n_language_tag_v1();
  std::string language = tag ? tag : "en";
  language = language.substr(0, language.find_first_of("-_"));
  const auto url = base_ + path + "&language=" + language;
  plainroot_net_request_options_v1 options{};
  options.struct_size = sizeof(options);
  options.method = "GET";
  options.url = url.c_str();
  options.connect_timeout_ms = 3000;
  options.total_timeout_ms = 6000;
  options.redirect_policy = PLAINROOT_NET_REDIRECT_NONE;
  if (plainroot_net_client_submit_v1(client_.get(), &options, &active_) != PLAINROOT_NET_OK) {
    done({});
    return;
  }
  single_ = single;
  done_ = std::move(done);
}

void Geocoding::dispatch() {
  struct Completion {
    Geocoding& self;
    Callback done;
    Results results;
  } completion{*this, {}, {}};
  size_t count = 0;
  (void)plainroot_net_client_dispatch_v1(client_.get(), 0, [](const plainroot_net_event_v1* event, void* data) {
    auto& c = *static_cast<Completion*>(data);
    if (event->kind == PLAINROOT_NET_EVENT_COMPLETE && event->request_id == c.self.active_) {
      c.self.active_ = 0;
      c.done = std::move(c.self.done_);
      try {
        c.results = decode(*event, c.self.single_);
      } catch (const std::bad_alloc&) {
        c.results.reset();
      }
    }
    return PLAINROOT_NET_STREAM_CONTINUE;
  }, &completion, &count);
  if (completion.done) completion.done(std::move(completion.results));
}
}
