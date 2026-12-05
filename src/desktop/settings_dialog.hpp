#pragma once

#include "editor.hpp"
#include "geocoding.hpp"

#include <plainroot/audio/audio.h>
#include <plainroot/ui/widgets.h>
#include <plainroot/toolkit/toolkit.h>

#include <array>
#include <memory>
#include <string_view>

namespace plainroot::plugins::desktop {

class SettingsDialog final {
 public:
  ~SettingsDialog();
  bool open() const { return root_ != nullptr; }
  void show(plainroot_ui_context* context, plainroot_toolkit_window* window,
            const Widget& widget, ConfigureWidget save,
            std::atomic<bool>& dialog_or_restack);
  void dismiss();

 private:
  struct Field {
    plainroot_ui_widget* group = nullptr;
    plainroot_ui_widget* input = nullptr;
  };
  struct AudioSourceOption {
    std::optional<VisualizerSource> source;
    plainroot_ui_widget* item;
    std::string label;
  };

  bool build(const Widget& widget);
  bool add_field(plainroot_ui_widget* form, size_t index, std::string_view name,
                 std::string_view value, uint32_t limit, bool ltr,
                 std::string_view hint = {}, plainroot_ui_value_changed_fn changed = nullptr);
  bool choice(plainroot_ui_widget* form, size_t index, std::string_view label,
              std::initializer_list<std::string_view> items, size_t selected,
              plainroot_ui_value_changed_fn changed = nullptr);
  bool add_clock_format(plainroot_ui_widget* form, const Widget& widget);
  bool add_visualizer_fields(plainroot_ui_widget* form, const VisualizerOptions& options, bool player);
  bool add_audio_source(std::optional<VisualizerSource> source, std::string_view name);
  void discover_audio_sources();
  void append_audio_sources(const plainroot_audio_source_list* sources);
  void select_audio_source(plainroot_ui_widget* item);
  void update_visualizer_fields();
  void update_player_background();
  bool add_location_field(plainroot_ui_widget* form, const Widget& widget);
  void location_changed();
  void show_places(Geocoding::Results results);
  void select_place(const WeatherPlace& place);
  void show_coordinates();
  void submit();
  bool read(Widget& widget);
  void show_error(std::string_view message);
  void reset();

  plainroot_toolkit_window* window_ = nullptr;
  plainroot_ui_context* context_ = nullptr;
  plainroot_ui_widget* root_ = nullptr;
  plainroot_ui_widget* error_ = nullptr;
  plainroot_ui_widget* initial_focus_ = nullptr;
  std::array<Field, 13> fields_{};
  plainroot_ui_widget* source_menu_ = nullptr;
  std::vector<AudioSourceOption> audio_sources_;
  size_t selected_source_ = 0;
  std::shared_ptr<SettingsDialog*> discovery_;
  Geocoding geocoding_;
  unsigned search_timer_{};
  std::array<plainroot_ui_widget*, Geocoding::max_results> suggestions_{};
  std::vector<WeatherPlace> places_;
  plainroot_ui_widget* location_status_ = nullptr;
  std::string selected_label_;
  std::optional<Widget> widget_;
  ConfigureWidget save_;
  std::atomic<bool>* dialog_or_restack_ = nullptr;
};

}
