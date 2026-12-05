#pragma once

#include "config.hpp"

#include <plainroot/toolkit/toolkit.h>
#include <plainroot/toolkit_lua/canvas_view.h>

#include <ctime>

namespace plainroot::plugins::desktop {
struct ClockTime {
  std::string text;
  std::string digits;
  std::string period;
};
ClockTime localized_clock_time(const std::tm& local, bool twelve_hour, bool seconds);

class ClockArt {
 public:
  void attach(const std::filesystem::path& directory, plainroot_ui_context* context,
              plainroot_ui_widget* panel, plainroot_ui_widget* time_view);
  void ready(plainroot_toolkit_window* window);
  void configure(const ClockAppearance& appearance);
  void update(ClockTime time, int local_hour);
  void provide_frame(plainroot_canvas_lua_context_v1& frame);
  std::string_view digits() const { return segmented_ ? std::string_view(time_.digits) : ""; }
  bool shows_period() const { return segmented_ && !time_.period.empty(); }

 private:
  struct Texture {
    std::filesystem::path path;
    plainroot_render_image_id id{};
  };
  void load();
  void update_labels();
  // Palette changes only affect the tint. Reuse image IDs when the artwork changes.
  std::array<Texture, 6> textures_{};
  std::array<plainroot_canvas_lua_image_resource_v1, 6> images_{};
  unsigned count_{};
  plainroot_toolkit_window* window_{};
  plainroot_ui_widget *panel_{}, *time_view_{}, *period_box_{}, *period_label_{};
  std::filesystem::path directory_;
  ClockAppearance appearance_;
  ClockTime time_;
  int local_hour_{};
  std::string_view backdrop_{"color"};
  bool segmented_{}, segments_loaded_{};
};
}
