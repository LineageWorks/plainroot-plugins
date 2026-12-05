#include "settings_dialog.hpp"

#include "localization.hpp"

#include <plainroot/ui/theme.h>

#include <gio/gio.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <format>
#include <utility>

namespace plainroot::plugins::desktop {
namespace {
bool add(plainroot_ui_widget* parent, plainroot_ui_widget* child) {
  if (child == nullptr) return false;
  if (parent != nullptr && plainroot_ui_widget_add_child_v1(parent, child) == PLAINROOT_UI_RESULT_OK)
    return true;
  (void)plainroot_ui_widget_destroy_subtree_v1(child);
  return false;
}

const char* title(Kind kind) {
  switch (kind) {
    case Kind::clock: return tr("Clock settings");
    case Kind::player: return tr("Player settings");
    case Kind::weather: return tr("Weather settings");
    case Kind::visualizer: return tr("Sound visualizer settings");
  }
  return tr("Widget settings");
}

std::string_view text(plainroot_ui_widget* field) {
  const char* bytes = nullptr;
  uint32_t length = 0;
  if (plainroot_ui_text_field_get_text_v1(field, &bytes, &length) != PLAINROOT_UI_RESULT_OK ||
      length == 0) return {};
  return {bytes, length};
}

std::optional<size_t> selection(plainroot_ui_widget* input) {
  int32_t value = 0;
  uint32_t selected = 0;
  if (plainroot_ui_dropdown_get_value_v1(input, &value, &selected) != PLAINROOT_UI_RESULT_OK ||
      !selected || value < 0) return std::nullopt;
  return static_cast<size_t>(value);
}

bool uses_density(VisualizerView view) {
  return view == VisualizerView::bars || view == VisualizerView::spectrum_waves;
}

bool uses_stroke(VisualizerView view) {
  return view == VisualizerView::wave_line || view == VisualizerView::spectrum_waves;
}

constexpr size_t view_field = 0;
constexpr size_t source_field = 1;
constexpr size_t density_field = 2;
constexpr size_t gain_field = 3;
constexpr size_t accent_field = 4;
constexpr size_t stroke_field = 5;
constexpr size_t opacity_field = 6;

template <class Number>
std::optional<Number> number(std::string_view value) {
  std::string normalized;
  for (auto* p = value.data(); !value.empty() && p < value.data() + value.size(); p = g_utf8_next_char(p)) {
    const auto character = g_utf8_get_char(p);
    const int digit = g_unichar_digit_value(character);
    if (digit >= 0) normalized += static_cast<char>('0' + digit);
    else if (character == '.' || character == ',' || character == 0x066b) normalized += '.';
    else if (character == '-' || character == 0x2212) normalized += '-';
    else if (character == '+' || character == 'e' || character == 'E') normalized += static_cast<char>(character);
    else return std::nullopt;
  }
  Number result{};
  const auto* end = normalized.data() + normalized.size();
  const auto* begin = normalized.data() + (normalized.starts_with("+") ? 1 : 0);
  const auto [last, error] = std::from_chars(begin, end, result);
  if (error != std::errc{} || last != end) return std::nullopt;
  return result;
}
}

SettingsDialog::~SettingsDialog() {
  if (open()) (void)plainroot_ui_context_dismiss_modal_immediately_v1(context_);
  if (root_) reset();
}

void SettingsDialog::show(plainroot_ui_context* context, plainroot_toolkit_window* window,
                          const Widget& widget, ConfigureWidget save,
                          std::atomic<bool>& dialog_or_restack) {
  if (dialog_or_restack.exchange(true)) return;
  dialog_or_restack_ = &dialog_or_restack;
  context_ = context;
  window_ = window;
  try {
    widget_ = widget;
    save_ = std::move(save);
    plainroot_ui_modal_options_v1 options{sizeof(options), 1, 0, 400, 0};
    if (build(widget)) {
      if (widget.kind == Kind::visualizer || widget.kind == Kind::player) discover_audio_sources();
      if (plainroot_ui_context_show_modal_v1(context_, root_, &options,
          [](void* data, uint32_t) { static_cast<SettingsDialog*>(data)->reset(); }, this) ==
              PLAINROOT_UI_RESULT_OK) {
        (void)plainroot_ui_widget_accessibility_perform_action_v1(
            initial_focus_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
        if (widget.kind == Kind::weather)
          geocoding_.resolve(widget, [this](const WeatherPlace& place) {
            widget_->location_id = place.id;
            if (place.label == selected_label_) return;
            selected_label_ = widget_->location = place.label;
            (void)plainroot_ui_widget_set_text_v1(fields_[0].input, selected_label_.data(), selected_label_.size());
            plainroot_toolkit_window_request_redraw(window_);
          });
        return;
      }
    }
    std::fprintf(stderr, "plainroot-pluginsd: %s\n", tr("Could not open widget settings"));
  } catch (const std::exception& error) {
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", tr("Could not open widget settings"), error.what());
  }
  reset();
}

bool SettingsDialog::build(const Widget& widget) {
  root_ = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 16, 0);
  if (root_ == nullptr) return false;
  const std::string_view name = title(widget.kind);
  auto* heading = plainroot_ui_label_create_v1(context_, name.data(), name.size(),
                                               PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0);
  if (!add(root_, heading) || plainroot_ui_label_set_typography_v1(
      heading, PLAINROOT_UI_LABEL_HEADLINE_SMALL) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(root_, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK)
    return false;

  auto* parent = root_;
  if (widget.kind != Kind::clock || widget.clock_appearance) {
    const float height = widget.kind == Kind::weather ? 276 : 364;
    parent = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, height, 1);
    if (!add(root_, parent)) return false;
  }
  auto* form = plainroot_ui_box_create_v1(context_, PLAINROOT_UI_AXIS_VERTICAL, 12, 0);
  if (!add(parent, form)) return false;
  switch (widget.kind) {
    case Kind::clock:
      if (!add_clock_format(form, widget)) return false;
      break;
    case Kind::weather:
      if (!add_location_field(form, widget)) return false;
      break;
    case Kind::player:
      if (!choice(form, 7, tr("Player background"), {tr("System"), tr("Transparent"), tr("Solid"),
                   tr("Blurred cover"), tr("Cover accent")}, static_cast<size_t>(widget.player.background),
                  [](void* data, plainroot_ui_widget*) { static_cast<SettingsDialog*>(data)->update_player_background(); }) ||
          !add_field(form, 8, tr("Background color"), widget.player.background_color, 7, true,
                     tr("#RRGGBB or blank for theme color.")) ||
          !choice(form, 9, tr("Visualizer placement"), {tr("Off"), tr("Inline"), tr("Below metadata"),
                   tr("Expanded")}, widget.player.visualizer) ||
          !add_field(form, 10, tr("Spectrum sample count"), std::to_string(widget.player.sample_count), 4, true,
                     tr("Enter a whole number from 2 to 2048.")) ||
          !add_field(form, 11, tr("Visualizer width (px)"), std::to_string(widget.player.visualizer_width), 4, true,
                     tr("Use 0 for automatic sizing.")) ||
          !add_field(form, 12, tr("Visualizer height (px)"), std::to_string(widget.player.visualizer_height), 3, true,
                     tr("Use 0 for automatic sizing."))) return false;
      update_player_background();
      [[fallthrough]];
    case Kind::visualizer:
      if (!add_visualizer_fields(form, widget.visualizer, widget.kind == Kind::player)) return false;
      break;
  }

  error_ = plainroot_ui_label_create_v1(context_, "", 0, PLAINROOT_UI_COLOR_ERROR_V3, 0);
  if (!add(root_, error_) ||
      plainroot_ui_label_set_typography_v1(error_, PLAINROOT_UI_LABEL_BODY_SMALL) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_visible_v1(error_, 0) != PLAINROOT_UI_RESULT_OK)
    return false;

  auto* end = plainroot_ui_alignment_create_v1(context_, PLAINROOT_UI_ALIGN_END, PLAINROOT_UI_ALIGN_CENTER, 0);
  if (!add(root_, end)) return false;
  auto* actions = plainroot_ui_wrap_create_v1(context_, 8, 0, 0);
  if (!add(end, actions)) return false;
  const std::string_view cancel_text = tr("Cancel");
  auto* cancel = plainroot_ui_button_create_v1(context_, cancel_text.data(), cancel_text.size(), 0,
      [](void* data, plainroot_ui_widget*) { static_cast<SettingsDialog*>(data)->dismiss(); }, this);
  if (!add(actions, cancel) ||
      plainroot_ui_button_set_style_v1(cancel, PLAINROOT_UI_BUTTON_STYLE_TEXT) != PLAINROOT_UI_RESULT_OK)
    return false;
  const std::string_view save_text = tr("Save");
  return add(actions, plainroot_ui_button_create_v1(context_, save_text.data(), save_text.size(), 0,
      [](void* data, plainroot_ui_widget*) { static_cast<SettingsDialog*>(data)->submit(); }, this));
}

bool SettingsDialog::add_field(plainroot_ui_widget* form, size_t index, std::string_view name,
                               std::string_view value, uint32_t limit, bool ltr,
                               std::string_view hint, plainroot_ui_value_changed_fn changed) {
  auto* group = plainroot_ui_form_field_create_v1(context_, name.data(), name.size(),
                                                 hint.data(), hint.size(), 4, 0);
  if (!add(form, group)) return false;
  auto* input = plainroot_ui_text_field_create_v1(context_, value.data(), value.size(), nullptr, 0,
                                                  limit, 0, changed, this);
  if (!add(group, input) ||
      plainroot_ui_widget_set_accessible_name_v1(input, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK ||
      (ltr && plainroot_ui_widget_set_text_direction_v1(input, PLAINROOT_UI_TEXT_LTR) != PLAINROOT_UI_RESULT_OK))
    return false;
  fields_[index] = {group, input};
  if (index == 0) initial_focus_ = input;
  return true;
}

bool SettingsDialog::choice(plainroot_ui_widget* form, size_t index, std::string_view label,
                            std::initializer_list<std::string_view> items, size_t selected,
                            plainroot_ui_value_changed_fn changed) {
  auto* group = plainroot_ui_form_field_create_v1(context_, label.data(), label.size(), nullptr, 0, 4, 0);
  if (!add(form, group)) return false;
  auto* input = plainroot_ui_dropdown_create_v1(context_, label.data(), label.size(), 0, changed, this);
  if (!add(group, input) || plainroot_ui_widget_set_accessible_name_v1(input, label.data(), label.size()) !=
      PLAINROOT_UI_RESULT_OK) return false;
  int value = 0;
  for (const auto item : items)
    if (!add(input, plainroot_ui_list_box_option_create_v1(context_, item.data(), item.size(), value++, 0))) return false;
  fields_[index] = {group, input};
  return plainroot_ui_dropdown_set_value_v1(input, selected) == PLAINROOT_UI_RESULT_OK;
}

bool SettingsDialog::add_location_field(plainroot_ui_widget* form, const Widget& widget) {
  selected_label_ = widget.location;
  if (!add_field(form, 0, tr("Location"), selected_label_, max_location_bytes, false, tr("Search Open-Meteo by city or postal code."),
      [](void* data, plainroot_ui_widget*) { static_cast<SettingsDialog*>(data)->location_changed(); }))
    return false;
  for (auto& row : suggestions_) {
    row = plainroot_ui_button_create_v1(context_, "", 0, 0, [](void* data, plainroot_ui_widget* button) {
      auto& dialog = *static_cast<SettingsDialog*>(data);
      const auto index = std::find(dialog.suggestions_.begin(), dialog.suggestions_.end(), button) -
                         dialog.suggestions_.begin();
      if (static_cast<size_t>(index) < dialog.places_.size()) dialog.select_place(dialog.places_[index]);
    }, this);
    if (!add(form, row) ||
        plainroot_ui_button_set_style_v1(row, PLAINROOT_UI_BUTTON_STYLE_TEXT) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_button_set_text_alignment_v1(row, PLAINROOT_UI_ALIGN_START) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_visible_v1(row, 0) != PLAINROOT_UI_RESULT_OK) return false;
  }
  location_status_ = plainroot_ui_label_create_v1(context_, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_VARIANT_V3, 0);
  if (!add(form, location_status_)) return false;
  show_coordinates();
  const auto automatic = tr("Use locale default");
  return choice(form, 1, tr("Temperature unit"), {automatic, "°C", "°F"}, widget.weather_units.temperature) &&
      choice(form, 2, tr("Wind speed unit"), {automatic, tr("km/h"), tr("mph"), tr("m/s")}, widget.weather_units.wind) &&
      choice(form, 3, tr("Time format"), {automatic, tr("12-hour"), tr("24-hour")}, widget.weather_units.time) &&
      choice(form, 4, tr("Weather animation"), {tr("Off"), tr("Economy (15 fps)"), tr("On (30 fps)")}, widget.weather_animation);
}

void SettingsDialog::show_coordinates() {
  const auto coordinate = [](double value) {
    char buffer[64];
    size_t length = 0;
    if (plainroot_i18n_format_number_for_tag_v1(nullptr, value, 1, 0, 5, 0, buffer, sizeof(buffer),
                                               &length) == PLAINROOT_I18N_RESULT_OK)
      return std::string(buffer, length);
    return std::format("{:.5f}", value);
  };
  const std::unique_ptr<char, decltype(&g_free)> label(g_strdup_printf(tr("Coordinates: %s, %s"),
      coordinate(widget_->latitude).c_str(), coordinate(widget_->longitude).c_str()), g_free);
  (void)plainroot_ui_widget_set_text_v1(location_status_, label.get(), std::char_traits<char>::length(label.get()));
}

void SettingsDialog::location_changed() {
  if (search_timer_) g_source_remove(std::exchange(search_timer_, 0));
  geocoding_.cancel();
  places_.clear();
  for (auto* row : suggestions_) (void)plainroot_ui_widget_set_visible_v1(row, 0);
  (void)plainroot_ui_form_field_set_error_v1(fields_[0].group, "", 0);
  const auto query = text(fields_[0].input);
  if (query == selected_label_) {
    show_coordinates();
    return;
  }
  const bool searchable = g_utf8_strlen(query.empty() ? "" : query.data(), query.size()) >= 2;
  const std::string_view status = searchable ? tr("Searching…") : tr("Enter at least two characters.");
  (void)plainroot_ui_widget_set_text_v1(location_status_, status.data(), status.size());
  if (!searchable) return;
  search_timer_ = g_timeout_add(250, [](void* data) {
    auto& dialog = *static_cast<SettingsDialog*>(data);
    dialog.search_timer_ = 0;
    dialog.geocoding_.search(text(dialog.fields_[0].input), [&dialog](Geocoding::Results results) {
      dialog.show_places(std::move(results));
    });
    return G_SOURCE_REMOVE;
  }, this);
}

void SettingsDialog::show_places(Geocoding::Results results) {
  const std::string_view status = !results ? tr("Location search unavailable.") :
      results->empty() ? tr("No matching locations.") : "";
  (void)plainroot_ui_widget_set_text_v1(location_status_, status.data(), status.size());
  if (results) places_ = std::move(*results);
  for (size_t i = 0; i < places_.size(); ++i) {
    auto* row = suggestions_[i];
    const auto& label = places_[i].suggestion;
    (void)plainroot_ui_widget_set_text_v1(row, label.data(), label.size());
    (void)plainroot_ui_widget_set_visible_v1(row, 1);
  }
  plainroot_toolkit_window_request_redraw(window_);
}

void SettingsDialog::select_place(const WeatherPlace& place) {
  selected_label_ = widget_->location = place.label;
  widget_->location_id = place.id;
  widget_->latitude = place.latitude;
  widget_->longitude = place.longitude;
  (void)plainroot_ui_widget_set_text_v1(fields_[0].input, selected_label_.data(), selected_label_.size());
  (void)plainroot_ui_widget_accessibility_perform_action_v1(fields_[0].input, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
  location_changed();
}

bool SettingsDialog::add_visualizer_fields(plainroot_ui_widget* form, const VisualizerOptions& options, bool player) {
  const auto dropdown = [&](size_t index, std::string_view name, plainroot_ui_value_changed_fn changed) {
    auto* group = plainroot_ui_form_field_create_v1(context_, name.data(), name.size(), nullptr, 0, 4, 0);
    if (!add(form, group)) return false;
    auto* input = plainroot_ui_dropdown_create_v1(context_, name.data(), name.size(), 0, changed, this);
    if (!add(group, input) ||
        plainroot_ui_widget_set_accessible_name_v1(input, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK)
      return false;
    fields_[index] = {group, input};
    return true;
  };
  if (!dropdown(view_field, tr("Visualizer view"), [](void* data, plainroot_ui_widget*) {
        static_cast<SettingsDialog*>(data)->update_visualizer_fields();
      })) return false;
  const std::string_view source_label = tr("Audio source");
  auto* source_group = plainroot_ui_form_field_create_v1(context_, source_label.data(),
      source_label.size(), nullptr, 0, 4, 0);
  if (!add(form, source_group)) return false;
  auto* source_input = plainroot_ui_button_create_v1(context_, "", 0, 0,
      [](void* data, plainroot_ui_widget*) {
        (void)plainroot_ui_menu_set_open_v1(static_cast<SettingsDialog*>(data)->source_menu_, 1);
      }, this);
  if (!add(source_group, source_input) ||
      plainroot_ui_button_set_style_v1(source_input, PLAINROOT_UI_BUTTON_STYLE_OUTLINED) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_button_set_text_alignment_v1(source_input, PLAINROOT_UI_ALIGN_START) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(source_input, source_label.data(),
                                               source_label.size()) != PLAINROOT_UI_RESULT_OK)
    return false;
  fields_[source_field] = {source_group, source_input};
  source_menu_ = plainroot_ui_menu_create_v1(context_, source_input, 0);
  if (!source_menu_ || plainroot_ui_menu_set_max_height_v1(source_menu_, 280) != PLAINROOT_UI_RESULT_OK ||
      !add_field(form, density_field, tr("Bars or frequency bins"), std::to_string(options.bar_count), 4, true,
                 tr("Spectrum Waves uses 2 to 256 frequency bins.")) ||
      !add_field(form, gain_field, tr("Gain"), options.gain ? std::format("{}", *options.gain) : "", 24, true,
                 player ? tr("From 0 to 10. Leave blank for default gain.") : tr("From 0 to 10. Leave blank to use session gain.")) ||
      !add_field(form, accent_field, tr("Accent color"), options.accent_color, 7, true,
                 player ? tr("#RRGGBB or blank for theme color.") : tr("Use #RRGGBB or leave blank to use the session accent.")) ||
      !add_field(form, stroke_field, tr("Stroke width (px)"),
                 options.stroke_width ? std::format("{}", *options.stroke_width) : "", 24, true,
                 tr("1–32 px. Leave blank for automatic width.")) ||
      !add_field(form, opacity_field, tr("Opacity (%)"), std::to_string(options.opacity_percent), 3, true,
                 tr("Enter a whole number from 0 to 100."))) return false;

  const std::array<std::string_view, visualizer_views.size()> view_labels{
      tr("Bars"), tr("Wave"), tr("Wave Line"), tr("Spectrum Waves")};
  auto* view_input = fields_[view_field].input;
  for (size_t index = 0; index < view_labels.size(); ++index) {
    const auto name = view_labels[index];
    if (!add(view_input, plainroot_ui_list_box_option_create_v1(
            context_, name.data(), name.size(), static_cast<int32_t>(index), 0))) return false;
  }
  selected_source_ = options.source ? (options.source->kind == 0 ? 1 : 2) : 0;
  if (!add_audio_source(std::nullopt, player ? tr("Automatic") : tr("Session audio source")) ||
      !add_audio_source(VisualizerSource{}, tr("Default output audio"))) return false;
  if (selected_source_ == 2 && !add_audio_source(options.source, options.source->node)) return false;
  select_audio_source(audio_sources_[selected_source_].item);
  if (plainroot_ui_dropdown_set_value_v1(view_input, static_cast<int32_t>(options.view)) != PLAINROOT_UI_RESULT_OK)
    return false;
  initial_focus_ = player ? fields_[7].input : view_input;
  update_visualizer_fields();
  return true;
}

void SettingsDialog::update_player_background() {
  if (fields_[8].group)
    (void)plainroot_ui_widget_set_visible_v1(fields_[8].group,
        selection(fields_[7].input) == static_cast<size_t>(PlayerBackground::solid));
}

void SettingsDialog::update_visualizer_fields() {
  const auto view = selection(fields_[view_field].input);
  if (view) {
    (void)plainroot_ui_widget_set_visible_v1(
        fields_[density_field].group, uses_density(static_cast<VisualizerView>(*view)));
    (void)plainroot_ui_widget_set_visible_v1(
        fields_[stroke_field].group, uses_stroke(static_cast<VisualizerView>(*view)));
  }
}

bool SettingsDialog::add_audio_source(std::optional<VisualizerSource> source, std::string_view name) {
  auto* item = plainroot_ui_menu_radio_item_create_v1(context_, name.data(), name.size(),
      audio_sources_.size() == selected_source_, 0, [](void* data, plainroot_ui_widget* item) {
        static_cast<SettingsDialog*>(data)->select_audio_source(item);
      }, this);
  if (!add(source_menu_, item)) return false;
  audio_sources_.push_back({std::move(source), item, std::string(name)});
  return true;
}

void SettingsDialog::select_audio_source(plainroot_ui_widget* item) {
  const auto match = std::find_if(audio_sources_.begin(), audio_sources_.end(),
                                 [item](const auto& option) { return option.item == item; });
  if (match == audio_sources_.end()) return;
  selected_source_ = static_cast<size_t>(match - audio_sources_.begin());
  auto* source_input = fields_[source_field].input;
  (void)plainroot_ui_widget_set_text_v1(source_input, match->label.data(), match->label.size());
  (void)plainroot_ui_widget_set_accessible_description_v1(
      source_input, match->label.data(), match->label.size());
}

void SettingsDialog::discover_audio_sources() {
  // The discovery may wait for PipeWire. Only the main loop uses the dialog pointer.
  discovery_ = std::make_shared<SettingsDialog*>(this);
  using Discovery = decltype(discovery_);
  auto task_data = std::make_unique<Discovery>(discovery_);
  auto* task = g_task_new(nullptr, nullptr, [](GObject*, GAsyncResult* result, gpointer) {
    auto* task = G_TASK(result);
    auto* dialog = **static_cast<Discovery*>(g_task_get_task_data(task));
    const std::unique_ptr<plainroot_audio_source_list, decltype(&plainroot_audio_source_list_destroy_v1)>
        sources(static_cast<plainroot_audio_source_list*>(g_task_propagate_pointer(task, nullptr)),
                plainroot_audio_source_list_destroy_v1);
    if (dialog && sources) dialog->append_audio_sources(sources.get());
  }, nullptr);
  g_task_set_task_data(task, task_data.release(), [](gpointer data) {
    delete static_cast<Discovery*>(data);
  });
  g_task_run_in_thread(task, [](GTask* task, gpointer, gpointer, GCancellable*) {
    plainroot_audio_source_list* sources = nullptr;
    (void)plainroot_audio_source_list_discover_v1(&sources, nullptr, 0);
    g_task_return_pointer(task, sources, [](gpointer pointer) {
      plainroot_audio_source_list_destroy_v1(static_cast<plainroot_audio_source_list*>(pointer));
    });
  });
  g_object_unref(task);
}

void SettingsDialog::append_audio_sources(const plainroot_audio_source_list* sources) {
  const auto count = plainroot_audio_source_list_count_v1(sources);
  for (uint32_t i = 0; i < count; ++i) {
    plainroot_audio_source_info_v1 info{};
    info.struct_size = sizeof(info);
    if (plainroot_audio_source_list_get_v1(sources, i, &info) != PLAINROOT_AUDIO_RESULT_OK ||
        info.node_name == nullptr || info.display_name == nullptr ||
        std::string_view(info.node_name).size() > 255 || info.kind <= PLAINROOT_AUDIO_SOURCE_DEFAULT_OUTPUT_MONITOR ||
        static_cast<size_t>(info.kind) >= visualizer_sources.size()) continue;
    const VisualizerSource source{static_cast<size_t>(info.kind), info.node_name};
    const auto* format = info.kind == PLAINROOT_AUDIO_SOURCE_INPUT_NODE ? tr("Input: %s") : tr("Output: %s");
    const std::unique_ptr<char, decltype(&g_free)> label(g_strdup_printf(format, info.display_name), g_free);
    if (!label || !g_utf8_validate(label.get(), -1, nullptr)) continue;
    const auto existing = std::find_if(audio_sources_.begin(), audio_sources_.end(),
                                      [&source](const auto& option) { return option.source == source; });
    if (existing == audio_sources_.end()) {
      (void)add_audio_source(source, label.get());
    } else {
      existing->label = label.get();
      (void)plainroot_ui_widget_set_text_v1(existing->item, existing->label.data(), existing->label.size());
      if (existing->item == audio_sources_[selected_source_].item) select_audio_source(existing->item);
    }
  }
}

bool SettingsDialog::add_clock_format(plainroot_ui_widget* form, const Widget& widget) {
  const std::string_view label = tr("Time format");
  auto* group = plainroot_ui_form_field_create_v1(context_, label.data(), label.size(), nullptr, 0, 4, 0);
  if (!add(form, group)) return false;
  auto* options = plainroot_ui_button_group_create_v1(context_, 0, nullptr, nullptr);
  if (!add(group, options) ||
      plainroot_ui_widget_set_accessible_name_v1(options, label.data(), label.size()) != PLAINROOT_UI_RESULT_OK)
    return false;
  const std::string_view twelve = tr("12-hour");
  const std::string_view twenty_four = tr("24-hour");
  auto* twelve_option = plainroot_ui_button_group_option_create_v1(context_, twelve.data(), twelve.size(), 12, 1);
  if (!add(options, twelve_option)) return false;
  auto* twenty_four_option = plainroot_ui_button_group_option_create_v1(
      context_, twenty_four.data(), twenty_four.size(), 24, 1);
  const bool is_twelve = widget.time_format == "12h";
  if (!add(options, twenty_four_option) ||
      plainroot_ui_button_group_set_value_v1(options, is_twelve ? 12 : 24) != PLAINROOT_UI_RESULT_OK)
    return false;
  fields_[0] = {group, options};
  initial_focus_ = is_twelve ? twelve_option : twenty_four_option;
  if (!widget.clock_appearance) return true;

  const auto& clock = *widget.clock_appearance;
  const std::string_view style = tr("Clock face");
  auto* style_group = plainroot_ui_form_field_create_v1(context_, style.data(), style.size(), nullptr, 0, 4, 0);
  if (!add(form, style_group)) return false;
  auto* faces = plainroot_ui_button_group_create_v1(context_, 0, nullptr, nullptr);
  if (!add(style_group, faces) ||
      plainroot_ui_widget_set_accessible_name_v1(faces, style.data(), style.size()) != PLAINROOT_UI_RESULT_OK)
    return false;
  const std::array<std::string_view, 2> labels{tr("Digital"), tr("Analog")};
  for (size_t i = 0; i < labels.size(); ++i) {
    if (!add(faces, plainroot_ui_button_group_option_create_v1(
            context_, labels[i].data(), labels[i].size(), static_cast<int32_t>(i), 1))) return false;
  }
  fields_[1] = {style_group, faces};
  const bool added = plainroot_ui_button_group_set_value_v1(faces, clock.analog ? 1 : 0) == PLAINROOT_UI_RESULT_OK &&
      add_field(form, 2, tr("Background color"), clock.background_color, 7, true,
                tr("#RRGGBB or blank for theme color.")) &&
      add_field(form, 3, tr("Background opacity (%)"), std::to_string(clock.background_opacity_percent), 3, true,
                tr("Enter a whole number from 0 to 100.")) &&
      choice(form, 4, tr("Analog dial"), {tr("Minimal"), tr("Classic"), tr("Precision"), tr("Outline"), tr("Modern"),
          tr("Roman"), tr("Industrial"), tr("Railway"), tr("Modern ring"), tr("Minimal dots")}, clock.dial) &&
      choice(form, 5, tr("Digital digits"), {"DSEG7", tr("Outline"), tr("Solid"), tr("Seven-segment")}, clock.digits) &&
      choice(form, 6, tr("Background illustration"), {tr("None"), tr("Follow time of day"),
          tr("Sunrise"), tr("Daylight"), tr("Sunset"), tr("Night")}, clock.background);
  if (!added) return false;
  const std::string_view seconds = tr("Show seconds");
  auto* toggle = plainroot_ui_switch_create_v1(context_, seconds.data(), seconds.size(), clock.seconds, 0, nullptr, nullptr);
  fields_[7] = {nullptr, toggle};
  return add(form, toggle);
}

bool SettingsDialog::read(Widget& widget) {
  const auto validate = [&](size_t index, const char* error) {
    const std::string_view message = error ? error : "";
    (void)plainroot_ui_form_field_set_error_v1(fields_[index].group, message.data(), message.size());
    return error == nullptr;
  };

  const auto focus_invalid = [&](size_t index) {
    (void)plainroot_ui_widget_accessibility_perform_action_v1(
        fields_[index].input, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
    return false;
  };

  switch (widget.kind) {
    case Kind::clock: {
      int32_t value = 0;
      uint32_t selected = 0;
      if (plainroot_ui_button_group_get_value_v1(fields_[0].input, &value, &selected) !=
          PLAINROOT_UI_RESULT_OK || !selected) return false;
      widget.time_format = value == 12 ? "12h" : "24h";
      if (widget.clock_appearance) {
        if (plainroot_ui_button_group_get_value_v1(fields_[1].input, &value, &selected) !=
            PLAINROOT_UI_RESULT_OK || !selected) return false;
        const auto color = text(fields_[2].input);
        if (!validate(2, color.empty() || valid_rgb_color(color)
            ? nullptr : tr("Enter a color in #RRGGBB format."))) return focus_invalid(2);
        const auto opacity = number<int>(text(fields_[3].input));
        if (!validate(3, opacity && *opacity >= 0 && *opacity <= 100
            ? nullptr : tr("Enter a whole number from 0 to 100."))) return focus_invalid(3);
        const auto dial = selection(fields_[4].input), digits = selection(fields_[5].input), background = selection(fields_[6].input);
        uint32_t seconds{};
        if (!dial || !digits || !background ||
            plainroot_ui_switch_get_checked_v1(fields_[7].input, &seconds) != PLAINROOT_UI_RESULT_OK) return false;
        widget.clock_appearance = ClockAppearance{value == 1, std::string(color), *opacity, *dial, *digits, *background, seconds != 0};
      }
      return true;
    }
    case Kind::weather: {
      if (!validate(0, text(fields_[0].input) == selected_label_ ? nullptr :
          tr("Select a location from the search results."))) return focus_invalid(0);
      const auto temp = selection(fields_[1].input), wind = selection(fields_[2].input), time = selection(fields_[3].input);
      const auto animation = selection(fields_[4].input);
      if (!temp || !wind || !time || !animation || *animation >= weather_animation_modes.size()) return false;
      widget.weather_animation = *animation;
      widget.weather_units = {*temp, *wind, *time};
      return true;
    }
    case Kind::player:
    case Kind::visualizer: {
      if (widget.kind == Kind::player) {
        auto& player = widget.player;
        const auto background = selection(fields_[7].input);
        const auto placement = selection(fields_[9].input);
        if (!background || !placement) return false;
        const auto color = text(fields_[8].input);
        if (!validate(8, color.empty() || valid_rgb_color(color) ? nullptr :
            tr("Enter a color in #RRGGBB format."))) return focus_invalid(8);
        const auto samples = number<int>(text(fields_[10].input));
        const auto width = number<int>(text(fields_[11].input));
        const auto height = number<int>(text(fields_[12].input));
        if (!validate(10, samples && *samples >= 2 && *samples <= 2048 ? nullptr :
            tr("Enter a whole number from 2 to 2048."))) return focus_invalid(10);
        if (!validate(11, width && *width >= 0 && *width <= 4096 ? nullptr :
            tr("Enter a whole number from 0 to 4096."))) return focus_invalid(11);
        if (!validate(12, height && *height >= 0 && *height <= 512 ? nullptr :
            tr("Enter a whole number from 0 to 512."))) return focus_invalid(12);
        player = {static_cast<PlayerBackground>(*background), *placement, std::string(color),
                  *samples, *width, *height};
      }
      const auto view = selection(fields_[view_field].input);
      if (!view || *view >= visualizer_views.size() || selected_source_ >= audio_sources_.size()) return false;
      auto& options = widget.visualizer;
      options.view = static_cast<VisualizerView>(*view);
      if (uses_density(options.view)) {
        const auto bars = number<int>(text(fields_[density_field].input));
        if (!validate(density_field, bars && *bars >= 1 && *bars <= 1024
            ? nullptr : tr("Enter a whole number from 1 to 1024."))) return focus_invalid(density_field);
        options.bar_count = *bars;
      }
      const auto gain_text = text(fields_[gain_field].input);
      const auto gain = number<double>(gain_text);
      if (!validate(gain_field, gain_text.empty() || (gain && *gain >= 0 && *gain <= 10)
          ? nullptr : tr("Enter a gain from 0 to 10."))) return focus_invalid(gain_field);
      const auto accent = text(fields_[accent_field].input);
      if (!validate(accent_field, accent.empty() || valid_rgb_color(accent)
          ? nullptr : tr("Enter a color in #RRGGBB format."))) return focus_invalid(accent_field);
      if (uses_stroke(options.view)) {
        const auto width_text = text(fields_[stroke_field].input);
        const auto width = number<double>(width_text);
        if (!validate(stroke_field, width_text.empty() || (width && *width >= 1 && *width <= 32)
            ? nullptr : tr("1–32 px. Leave blank for automatic width."))) return focus_invalid(stroke_field);
        options.stroke_width = width;
      }
      const auto opacity = number<int>(text(fields_[opacity_field].input));
      if (!validate(opacity_field, opacity && *opacity >= 0 && *opacity <= 100
          ? nullptr : tr("Enter a whole number from 0 to 100."))) return focus_invalid(opacity_field);
      options.opacity_percent = *opacity;
      options.source = audio_sources_[selected_source_].source;
      options.gain = gain;
      options.accent_color = accent;
      return true;
    }
  }
  return false;
}

void SettingsDialog::show_error(std::string_view message) {
  (void)plainroot_ui_widget_set_text_v1(error_, message.data(), message.size());
  (void)plainroot_ui_widget_set_visible_v1(error_, !message.empty());
}

void SettingsDialog::submit() {
  try {
    show_error({});
    auto draft = *widget_;
    if (!read(draft)) return;
    save_(draft);
    dismiss();
  } catch (const std::exception& error) {
    show_error(tr("Could not save widget settings"));
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", tr("Could not save widget settings"), error.what());
  }
}

void SettingsDialog::dismiss() {
  if (open()) (void)plainroot_ui_context_dismiss_modal_v1(context_);
}

void SettingsDialog::reset() {
  if (search_timer_) g_source_remove(std::exchange(search_timer_, 0));
  geocoding_.cancel();
  places_.clear();
  suggestions_ = {};
  location_status_ = nullptr;
  if (discovery_) *std::exchange(discovery_, nullptr) = nullptr;
  if (source_menu_)
    (void)plainroot_ui_widget_destroy_subtree_v1(std::exchange(source_menu_, nullptr));
  audio_sources_.clear();
  fields_ = {};
  if (root_ != nullptr)
    (void)plainroot_ui_widget_destroy_subtree_v1(std::exchange(root_, nullptr));
  widget_.reset();
  save_ = {};
  if (auto* busy = std::exchange(dialog_or_restack_, nullptr)) *busy = false;
}
}
