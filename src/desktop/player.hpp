#pragma once

#include "config.hpp"
#include "../audio/pipewire_capture.hpp"
#include "../plugins/sound_visualizer_embed.h"

#include <plainroot/plugins/detail/media_provider.hpp>
#include <plainroot/render/canvas.hpp>
#include <plainroot/toolkit/toolkit.h>

namespace plainroot::plugins::desktop {

class Player final {
 public:
  explicit Player(const Widget& widget);
  ~Player();
  void attach(plainroot_ui_context* context, plainroot_ui_widget* panel);
  void ready(plainroot_toolkit_window* window);
  void resize(int width, int height);

 private:
  struct Control {
    Player* player{};
    media::MediaAction action{};
    plainroot_ui_widget* widget{};
  };
  void sync();
  void sync_sources();
  void sync_artwork();
  void sync_visualizer(bool visible);
  void set_seek(double fraction);
  void redraw();
  void visualizer_frame();
  int paint_background(const plainroot_ui_rect_v1&, const plainroot_ui_theme_v1&,
                       plainroot_render_command_list_v2*);
  int paint_control(const Control&, const plainroot_ui_rect_v1&, const plainroot_ui_theme_v1&,
                    plainroot_render_command_list_v2*);
  int paint_visualizer(const plainroot_ui_rect_v1&, const plainroot_ui_theme_v1&,
                       plainroot_render_command_list_v2*);
  render::Color background_color(const plainroot_ui_theme_v1&) const;
  render::Color accent(const plainroot_ui_theme_v1&) const;
  uint32_t solid_foreground_role() const;
  void apply_solid_foreground(uint32_t role);

  PlayerOptions options_;
  VisualizerOptions visualizer_options_;
  std::filesystem::path package_;
  media::MediaProvider media_;
  plainroot_ui_context* context_{};
  plainroot_toolkit_window* window_{};
  plainroot_ui_widget *header_{}, *vertical_controls_{}, *metadata_{}, *art_{}, *large_art_{}, *title_{}, *artist_{}, *status_{};
  plainroot_ui_widget *transport_{}, *seek_row_{}, *seek_{}, *elapsed_{}, *total_{}, *extra_{}, *volume_{}, *source_{}, *source_menu_{}, *visualizer_{};
  std::array<Control, 7> controls_{};
  std::array<plainroot_render_image_id, 10> icons_{};
  std::vector<plainroot_ui_widget*> source_rows_;
  std::map<media::MediaPlayerKey, std::string> sources_;
  std::optional<media::MediaPlayerKey> selected_;
  plainroot_render_image_id placeholder_{}, artwork_{}, blurred_{};
  std::string artwork_uri_;
  GCancellable* artwork_cancel_{};
  std::optional<render::Color> solid_color_, artwork_color_;
  std::array<render::Color, 2> artwork_extrema_{};
  bool blurred_ready_{};
  std::optional<uint32_t> solid_foreground_;
  unsigned foreground_idle_{};
  int width_{160}, height_{48};
  bool updating_{}, stacked_{}, motion_allowed_ = true, frame_allowed_ = true, audio_pending_{};
  unsigned position_timer_{}, seek_timer_{}, activity_{};
  std::string seek_track_;
  media::MediaPlayerKey seek_player_;
  audio::PipeWireCapture capture_;
  audio::AudioSnapshot audio_;
  void* spectrum_view_{};
  const plainroot_ui_theme_v1* render_theme_{};
  plainroot_plugin_host_v1 visualizer_host_{};
};

}
