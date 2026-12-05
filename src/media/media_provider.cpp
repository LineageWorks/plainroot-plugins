#include <plainroot/plugins/detail/media_provider.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <memory>
#include <string_view>
#include <tuple>
#include <utility>

namespace plainroot::media {
namespace {
constexpr char path[] = "/org/mpris/MediaPlayer2";
constexpr char interface[] = "org.mpris.MediaPlayer2.Player";
constexpr std::string_view prefix = "org.mpris.MediaPlayer2.";
constexpr char bus_service[] = "org.freedesktop.DBus";
constexpr char bus_path[] = "/org/freedesktop/DBus";

const char *host_bus_address() {
  const char *host = g_getenv("PLAINROOT_HOST_URI_DBUS_SESSION_BUS_ADDRESS");
  const char *display = g_getenv("WAYLAND_DISPLAY");
  const char *runtime = g_getenv("XDG_RUNTIME_DIR");
  if (!host || !*host || !display || !*display || !runtime || !*runtime ||
      g_strcmp0(host, g_getenv("DBUS_SESSION_BUS_ADDRESS")) == 0 ||
      g_strcmp0(display, g_getenv("PLAINROOT_HOST_URI_WAYLAND_DISPLAY")) != 0 ||
      g_strcmp0(runtime, g_getenv("PLAINROOT_HOST_URI_XDG_RUNTIME_DIR")) != 0)
    return nullptr;
  return host;
}


bool capability(GDBusProxy *proxy, const char *property) {
  g_autoptr(GVariant) value = g_dbus_proxy_get_cached_property(proxy, property);
  return value && g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN) && g_variant_get_boolean(value);
}

std::optional<double> read_volume(GDBusProxy *proxy) {
  g_autoptr(GVariant) value = g_dbus_proxy_get_cached_property(proxy, "Volume");
  if (!value || !g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE)) return {};
  const double volume = g_variant_get_double(value);
  return std::isfinite(volume) && volume >= 0 ? std::optional(volume) : std::nullopt;
}

MediaState read_player(GDBusProxy *proxy, const std::string &name, bool include_idle) {
  g_autoptr(GVariant) status = g_dbus_proxy_get_cached_property(proxy, "PlaybackStatus");
  if (!status || !g_variant_is_of_type(status, G_VARIANT_TYPE_STRING)) return {};
  const std::string_view value = g_variant_get_string(status, nullptr);
  const bool playing = value == "Playing";
  const bool paused = value == "Paused";
  const bool can_play = capability(proxy, "CanPlay");

  MediaState state;
  g_autoptr(GVariant) metadata = g_dbus_proxy_get_cached_property(proxy, "Metadata");
  const char *track_id = nullptr;
  if (metadata && g_variant_is_of_type(metadata, G_VARIANT_TYPE_VARDICT)) {
    const char *title = nullptr;
    if (g_variant_lookup(metadata, "xesam:title", "&s", &title)) state.title = title;
    const char *artwork_uri = nullptr;
    if (g_variant_lookup(metadata, "mpris:artUrl", "&s", &artwork_uri)) state.artwork_uri = artwork_uri;
    g_autoptr(GVariant) artists = g_variant_lookup_value(metadata, "xesam:artist", G_VARIANT_TYPE_STRING_ARRAY);
    if (artists) {
      GVariantIter iter;
      g_variant_iter_init(&iter, artists);
      const char *artist = nullptr;
      while (g_variant_iter_next(&iter, "&s", &artist)) {
        if (!*artist) continue;
        if (!state.artist.empty()) state.artist += ", ";
        state.artist += artist;
      }
    }
    g_variant_lookup(metadata, "mpris:trackid", "&o", &track_id);
    g_variant_lookup(metadata, "mpris:length", "x", &state.duration);
    if (state.duration < 0) state.duration = 0;
  }
  const bool has_track = track_id && !g_str_equal(track_id, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
  if (!include_idle && !playing && !paused && !(can_play && (has_track || !state.title.empty()))) return {};
  state.player = name;
  state.track_id = has_track ? track_id : "";
  state.playing = playing;
  state.paused = paused;
  if (capability(proxy, "CanControl")) {
    state.can_playback = playing ? capability(proxy, "CanPause") : can_play;
    state.can_previous = capability(proxy, "CanGoPrevious");
    state.can_next = capability(proxy, "CanGoNext");
    state.volume = read_volume(proxy);
    state.can_seek = has_track && state.duration > 0 && capability(proxy, "CanSeek");
    state.can_stop = playing || paused;
    g_autoptr(GVariant) shuffle = g_dbus_proxy_get_cached_property(proxy, "Shuffle");
    if (shuffle && g_variant_is_of_type(shuffle, G_VARIANT_TYPE_BOOLEAN))
      state.shuffle = g_variant_get_boolean(shuffle);
    g_autoptr(GVariant) loop = g_dbus_proxy_get_cached_property(proxy, "LoopStatus");
    if (loop && g_variant_is_of_type(loop, G_VARIANT_TYPE_STRING)) {
      const std::string_view value = g_variant_get_string(loop, nullptr);
      if (value == "None" || value == "Playlist" || value == "Track") state.loop = value;
    }
  }
  return state;
}
}  // namespace

struct MediaProvider::Pending {
  MediaProvider *provider;
  GCancellable *lifetime;
  MediaPlayerKey key;
  unsigned request;
  ~Pending() { g_object_unref(lifetime); }
  bool alive() const { return !g_cancellable_is_cancelled(lifetime); }
};

struct MediaProvider::VolumeWrite : Pending {
  double requested;
  std::string owner;
};

MediaProvider::~MediaProvider() {
  g_cancellable_cancel(lifetime_);
  for (auto &bus : buses_) {
    if (bus.subscription) g_dbus_connection_signal_unsubscribe(bus.connection, bus.subscription);
    g_clear_object(&bus.connection);
  }
  for (auto &[instance, player] : players_) {
    if (player.proxy) g_signal_handlers_disconnect_by_data(player.proxy, this);
    g_clear_object(&player.proxy);
  }
  g_clear_object(&lifetime_);
}

void MediaProvider::start() {
  g_bus_get(G_BUS_TYPE_SESSION, lifetime_, [](GObject *, GAsyncResult *result, gpointer data) {
    std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
    auto *connection = g_bus_get_finish(result, nullptr);
    if (connection && pending->alive()) pending->provider->watch_bus(0, connection);
    else g_clear_object(&connection);
  }, new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), {}, 0});
  if (const char *host = host_bus_address()) {
    constexpr auto flags = static_cast<GDBusConnectionFlags>(
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION);
    g_dbus_connection_new_for_address(host, flags, nullptr, lifetime_,
        [](GObject *, GAsyncResult *result, gpointer data) {
          std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
          auto *connection = g_dbus_connection_new_for_address_finish(result, nullptr);
          if (connection && pending->alive()) pending->provider->watch_bus(1, connection);
          else g_clear_object(&connection);
        }, new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), {}, 0});
  }
}

void MediaProvider::watch_bus(size_t index, GDBusConnection *connection) {
  auto &bus = buses_[index];
  bus.connection = connection;
  // Subscribe before listing so players that start during discovery are picked up.
  bus.subscription = g_dbus_connection_signal_subscribe(connection, bus_service, bus_service,
      "NameOwnerChanged", bus_path, "org.mpris.MediaPlayer2", G_DBUS_SIGNAL_FLAGS_MATCH_ARG0_NAMESPACE,
      [](GDBusConnection *, const gchar *, const gchar *, const gchar *, const gchar *, GVariant *parameters,
         gpointer data) {
        const auto &pending = *static_cast<Pending *>(data);
        if (!pending.alive()) return;
        const char *name, *old_owner, *new_owner;
        g_variant_get(parameters, "(&s&s&s)", &name, &old_owner, &new_owner);
        if (!*new_owner) pending.provider->disconnect({pending.key.first, name});
        else pending.provider->connect({pending.key.first, name}, true);
      }, new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), {index, {}}, 0},
      [](gpointer data) { delete static_cast<Pending *>(data); });
  g_dbus_connection_call(connection, bus_service, bus_path, bus_service, "ListNames", nullptr,
      G_VARIANT_TYPE("(as)"), G_DBUS_CALL_FLAGS_NONE, 5000, lifetime_,
      [](GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
        if (!reply || !pending->alive()) return;
        g_autoptr(GVariant) names = g_variant_get_child_value(reply, 0);
        GVariantIter iter;
        g_variant_iter_init(&iter, names);
        const char *name;
        while (g_variant_iter_next(&iter, "&s", &name))
          pending->provider->connect({pending->key.first, name});
      }, new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), {index, {}}, 0});
}

void MediaProvider::connect(MediaPlayerKey key, bool opened) {
  if (!key.second.starts_with(prefix) || key.second.size() == prefix.size()
      || key.second == "org.mpris.MediaPlayer2.playerctld") return;
  if (const auto existing = players_.find(key); existing != players_.end()) {
    if (opened) {
      existing->second.opened = ++open_sequence_;
      refresh();
    }
    return;
  }
  const auto request = ++connection_request_;
  auto name = key.second.substr(prefix.size());
  if (const auto instance = name.find('.'); instance != std::string::npos) name.resize(instance);
  players_.emplace(key, Player{.name = std::move(name), .request = request,
                              .opened = opened ? ++open_sequence_ : 0, .desired_volume = {}});
  constexpr auto flags = static_cast<GDBusProxyFlags>(
      G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_GET_INVALIDATED_PROPERTIES);
  auto *pending = new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), std::move(key), request};
  g_dbus_proxy_new(buses_[pending->key.first].connection, flags, nullptr, pending->key.second.c_str(),
      path, interface, lifetime_, [](GObject *, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        auto *proxy = g_dbus_proxy_new_finish(result, nullptr);
        if (pending->alive()) {
          auto &self = *pending->provider;
          const auto entry = self.players_.find(pending->key);
          if (entry != self.players_.end() && entry->second.request == pending->request && proxy) {
            entry->second.proxy = proxy;
            g_signal_connect(proxy, "g-properties-changed", G_CALLBACK(+[](GDBusProxy *, GVariant *,
                const gchar *const *, gpointer data) { static_cast<MediaProvider *>(data)->refresh(); }), &self);
            g_signal_connect(proxy, "notify::g-name-owner", G_CALLBACK(+[](GObject *, GParamSpec *,
                gpointer data) { static_cast<MediaProvider *>(data)->refresh(); }), &self);
            self.refresh();
            return;
          }
        }
        g_clear_object(&proxy);
      }, pending);
}

void MediaProvider::disconnect(const MediaPlayerKey &key) {
  auto entry = players_.find(key);
  if (entry == players_.end()) return;
  if (entry->second.proxy) g_signal_handlers_disconnect_by_data(entry->second.proxy, this);
  GDBusProxy *proxy = entry->second.proxy;
  players_.erase(entry);
  refresh();
  g_clear_object(&proxy);
}

void MediaProvider::refresh() {
  std::optional<MediaState> latest;
  std::tuple<bool, bool, bool, unsigned, size_t, uint64_t> latest_order{};
  std::map<MediaPlayerKey, std::string> sources;
  for (auto &[key, player] : players_) {
    if (!player.proxy) continue;
    g_autofree char *owner = g_dbus_proxy_get_name_owner(player.proxy);
    if (!owner) continue;
    auto state = read_player(player.proxy, player.name, prefer_playing_);
    if (state.player.empty()) continue;
    if (state.volume) {
      if (player.desired_volume) state.volume = player.desired_volume;
      else if (*state.volume > 0) player.restore_volume = *state.volume;
    }
    // ListNames has no launch timestamps. For previously open players, prefer
    // the host bus and order its unique names by connection number.
    const std::string_view unique_name(owner);
    const auto dot = unique_name.rfind('.');
    uint64_t connection_number = 0;
    if (dot != std::string_view::npos)
      std::from_chars(unique_name.data() + dot + 1, unique_name.data() + unique_name.size(), connection_number);
    if (prefer_playing_) sources.emplace(key, player.name);
    const auto order = std::tuple{selected_ == key, prefer_playing_ && state.playing,
        prefer_playing_ && (state.paused || !state.track_id.empty() || !state.title.empty()),
        player.opened, key.first, connection_number};
    if (!latest || order > latest_order) {
      state.key = key;
      state.failed = player.failed;
      latest = std::move(state);
      latest_order = order;
    }
  }
  const bool same_track = latest && state_ && latest->key == state_->key && latest->track_id == state_->track_id;
  if (same_track) latest->position = state_->position;
  if (selected_ && !sources.contains(*selected_)) selected_.reset();
  if (latest == state_ && sources == sources_) return;
  sources_ = std::move(sources);
  state_ = std::move(latest);
  changed_(data_);
  if (prefer_playing_ && !same_track) refresh_position();
}

void MediaProvider::activate(MediaPlayerKey key, MediaAction action) {
  const auto entry = players_.find(key);
  if (entry == players_.end() || !state_ || state_->key != key) return;
  const auto &state = state_;
  auto &player = entry->second;
  if (action == MediaAction::mute) {
    if (state->volume) set_volume(key, *state->volume > 0 ? 0 : player.restore_volume);
    return;
  }
  g_autofree char *owner = g_dbus_proxy_get_name_owner(player.proxy);
  if (!owner) return;
  const char *method = nullptr;
  const char *destination = interface;
  GVariant *parameters = nullptr;
  switch (action) {
    case MediaAction::previous:
      if (state->can_previous) method = "Previous";
      break;
    case MediaAction::playback:
      if (state->can_playback) method = state->playing ? "Pause" : "Play";
      break;
    case MediaAction::next:
      if (state->can_next) method = "Next";
      break;
    case MediaAction::stop:
      if (state->can_stop) method = "Stop";
      break;
    case MediaAction::shuffle:
      if (state->shuffle.has_value())
        parameters = g_variant_new("(ssv)", interface, "Shuffle", g_variant_new_boolean(!*state->shuffle));
      break;
    case MediaAction::repeat:
      if (!state->loop.empty())
        parameters = g_variant_new("(ssv)", interface, "LoopStatus", g_variant_new_string(
            state->loop == "None" ? "Playlist" : state->loop == "Playlist" ? "Track" : "None"));
      break;
    case MediaAction::mute: break;
  }
  if (parameters) {
    destination = "org.freedesktop.DBus.Properties";
    method = "Set";
  }
  if (!method) return;
  player.failed = false;
  refresh();
  player.playback_request = ++playback_request_;
  g_dbus_connection_call(g_dbus_proxy_get_connection(player.proxy), owner, path, destination, method, parameters,
      G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, 5000, lifetime_,
      [](GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Pending> pending(static_cast<Pending *>(data));
        g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
        if (!pending->alive() || reply) return;
        auto &self = *pending->provider;
        auto entry = self.players_.find(pending->key);
        if (entry == self.players_.end() || entry->second.playback_request != pending->request) return;
        entry->second.failed = true;
        self.refresh();
      }, new Pending{this, G_CANCELLABLE(g_object_ref(lifetime_)), key, player.playback_request});
}

void MediaProvider::select(std::optional<MediaPlayerKey> key) {
  if (key && !sources_.contains(*key)) return;
  selected_ = std::move(key);
  refresh();
}

void MediaProvider::seek(const MediaPlayerKey &key, int64_t position) {
  if (!state_ || state_->key != key || !state_->can_seek) return;
  const auto entry = players_.find(key);
  if (entry == players_.end() || !entry->second.proxy) return;
  auto *proxy = entry->second.proxy;
  g_autofree char *owner = g_dbus_proxy_get_name_owner(proxy);
  if (!owner) return;
  position = std::clamp(position, int64_t{0}, state_->duration - 1);
  g_dbus_connection_call(g_dbus_proxy_get_connection(proxy), owner, path, interface, "SetPosition",
      g_variant_new("(ox)", state_->track_id.c_str(), position), G_VARIANT_TYPE_UNIT,
      G_DBUS_CALL_FLAGS_NONE, 5000, lifetime_, nullptr, nullptr);
  state_->position = position;
}

void MediaProvider::refresh_position() {
  if (reading_position_ || !state_ || state_->duration <= 0) return;
  const auto entry = players_.find(state_->key);
  if (entry == players_.end() || !entry->second.proxy) return;
  auto *proxy = entry->second.proxy;
  g_autofree char *owner = g_dbus_proxy_get_name_owner(proxy);
  if (!owner) return;
  using Request = std::pair<Pending, std::string>;
  reading_position_ = true;
  g_dbus_connection_call(g_dbus_proxy_get_connection(proxy), owner, path,
      "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", interface, "Position"),
      G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1200, lifetime_,
      [](GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<Request> request(static_cast<Request *>(data));
        const auto &pending = request->first;
        g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
        if (!pending.alive()) return;
        auto &self = *pending.provider;
        self.reading_position_ = false;
        auto &state = self.state_;
        if (!reply || !state || state->key != pending.key || state->track_id != request->second) return;
        const auto found = self.players_.find(pending.key);
        if (found == self.players_.end() || found->second.request != pending.request) return;
        g_autoptr(GVariant) value = nullptr;
        g_variant_get(reply, "(v)", &value);
        if (!value || !g_variant_is_of_type(value, G_VARIANT_TYPE_INT64)) return;
        const auto position = std::clamp(g_variant_get_int64(value), int64_t{0}, state->duration);
        if (state->position != position) {
          state->position = position;
          self.changed_(self.data_);
        }
      }, new Request(std::piecewise_construct,
          std::forward_as_tuple(this, G_CANCELLABLE(g_object_ref(lifetime_)), state_->key, entry->second.request),
          std::forward_as_tuple(state_->track_id)));
}

void MediaProvider::set_volume(MediaPlayerKey key, double volume) {
  const auto entry = players_.find(key);
  if (entry == players_.end() || !state_ || state_->key != key || !state_->volume || !std::isfinite(volume))
    return;
  const auto &state = state_;
  auto &player = entry->second;
  volume = std::max(0.0, volume);
  if (volume == *state->volume) return;
  if (*state->volume > 0) player.restore_volume = *state->volume;
  player.desired_volume = volume;
  player.failed = false;
  refresh();
  if (!player.writing_volume) write_volume(key, player);
}

void MediaProvider::write_volume(const MediaPlayerKey &key, Player &player) {
  g_autofree char *owner = g_dbus_proxy_get_name_owner(player.proxy);
  if (!owner) {
    player.desired_volume.reset();
    refresh();
    return;
  }
  player.writing_volume = true;
  const double requested = *player.desired_volume;
  g_dbus_connection_call(g_dbus_proxy_get_connection(player.proxy), owner, path,
      "org.freedesktop.DBus.Properties", "Set",
      g_variant_new("(ssv)", interface, "Volume", g_variant_new_double(requested)),
      G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, 5000, lifetime_,
      [](GObject *source, GAsyncResult *result, gpointer data) {
        std::unique_ptr<VolumeWrite> write(static_cast<VolumeWrite *>(data));
        g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
        if (!write->alive()) return;
        if (!reply) {
          write->provider->finish_volume_write(*write, nullptr);
          return;
        }
        // Some players apply the new volume without emitting PropertiesChanged.
        g_dbus_connection_call(G_DBUS_CONNECTION(source), write->owner.c_str(), path,
            "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", interface, "Volume"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 5000, write->lifetime,
            [](GObject *source, GAsyncResult *result, gpointer data) {
              std::unique_ptr<VolumeWrite> write(static_cast<VolumeWrite *>(data));
              g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, nullptr);
              g_autoptr(GVariant) volume = nullptr;
              if (reply) g_variant_get(reply, "(v)", &volume);
              if (write->alive()) write->provider->finish_volume_write(*write, volume);
            }, write.get());
        write.release();
      }, new VolumeWrite{{this, G_CANCELLABLE(g_object_ref(lifetime_)), key, player.request}, requested, owner});
}

void MediaProvider::finish_volume_write(const VolumeWrite &write, GVariant *confirmed_volume) {
  const auto entry = players_.find(write.key);
  if (entry == players_.end() || entry->second.request != write.request) return;
  auto &player = entry->second;
  player.writing_volume = false;
  g_autofree char *owner = g_dbus_proxy_get_name_owner(player.proxy);
  const bool same_owner = owner && write.owner == owner;
  const bool confirmed = same_owner && confirmed_volume &&
      g_variant_is_of_type(confirmed_volume, G_VARIANT_TYPE_DOUBLE) &&
      std::isfinite(g_variant_get_double(confirmed_volume)) && g_variant_get_double(confirmed_volume) >= 0;
  if (confirmed) {
    g_dbus_proxy_set_cached_property(player.proxy, "Volume", confirmed_volume);
    if (player.desired_volume != write.requested) {
      write_volume(write.key, player);
      return;
    }
  }
  player.failed = same_owner && (!confirmed ||
      std::abs(g_variant_get_double(confirmed_volume) - write.requested) > 0.01);
  player.desired_volume.reset();
  refresh();
}
}  // namespace plainroot::media
