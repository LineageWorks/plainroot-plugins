/**
 * @file
 * @brief Widget-host implementation types for media player state and playback commands.
 *
 * This detail header supports the widget host's media implementation.
 */

#pragma once

#include <gio/gio.h>

#include <array>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace plainroot::media {

enum class MediaAction { previous, playback, next, mute, stop, shuffle, repeat };
using MediaPlayerKey = std::pair<size_t, std::string>;

struct MediaState {
  MediaPlayerKey key;
  std::string title;
  std::string artist;
  std::string artwork_uri;
  std::string player;
  std::string track_id;
  int64_t duration{};
  std::optional<int64_t> position;
  bool playing = false;
  bool paused = false;
  bool can_seek = false;
  bool can_stop = false;
  std::optional<bool> shuffle;
  std::string loop;
  bool can_playback = false;
  bool can_previous = false;
  bool can_next = false;
  std::optional<double> volume;
  bool failed = false;
  bool operator==(const MediaState &) const = default;
};

class MediaProvider final {
 public:
  using Changed = void (*)(void *);
  MediaProvider(Changed changed, void *data, bool prefer_playing = false)
      : changed_(changed), data_(data), prefer_playing_(prefer_playing) {}
  ~MediaProvider();
  MediaProvider(const MediaProvider &) = delete;
  MediaProvider &operator=(const MediaProvider &) = delete;
  void start();
  void activate(MediaPlayerKey key, MediaAction action);
  void set_volume(MediaPlayerKey key, double volume);
  void select(std::optional<MediaPlayerKey> key);
  const auto &sources() const { return sources_; }
  void refresh_position();
  void seek(const MediaPlayerKey &key, int64_t position);
  const std::optional<MediaState> &state() const { return state_; }

 private:
  struct Player {
    std::string name;
    GDBusProxy *proxy = nullptr;
    unsigned request = 0;
    unsigned opened = 0;
    unsigned playback_request = 0;
    double restore_volume = 1;
    std::optional<double> desired_volume;
    bool writing_volume = false;
    bool failed = false;
  };
  struct Pending;
  struct VolumeWrite;
  struct Bus {
    GDBusConnection *connection = nullptr;
    guint subscription = 0;
  };
  void watch_bus(size_t index, GDBusConnection *connection);
  void connect(MediaPlayerKey key, bool opened = false);
  void disconnect(const MediaPlayerKey &key);
  void refresh();
  void write_volume(const MediaPlayerKey &key, Player &player);
  void finish_volume_write(const VolumeWrite &write, GVariant *confirmed_volume);

  Changed changed_;
  void *data_;
  bool prefer_playing_;
  bool reading_position_ = false;
  std::optional<MediaPlayerKey> selected_;
  std::map<MediaPlayerKey, std::string> sources_;
  GCancellable *lifetime_ = g_cancellable_new();
  std::array<Bus, 2> buses_{};
  std::map<MediaPlayerKey, Player> players_;
  unsigned connection_request_ = 0;
  unsigned playback_request_ = 0;
  unsigned open_sequence_ = 0;
  std::optional<MediaState> state_;
};

}  // namespace plainroot::media
