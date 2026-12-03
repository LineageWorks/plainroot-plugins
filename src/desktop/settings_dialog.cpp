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

void SettingsDialog::show(plainroot_ui_context* context, const Widget& widget, ConfigureWidget save,
                          std::atomic<bool>& dialog_or_restack) {
  if (dialog_or_restack.exchange(true)) return;
  dialog_or_restack_ = &dialog_or_restack;
  context_ = context;
  try {
    widget_ = widget;
    save_ = std::move(save);
    plainroot_ui_modal_options_v1 options{sizeof(options), 1, 0, 400, 0};
    if (build(widget)) {
      if (widget.kind == Kind::visualizer) discover_audio_sources();
      if (plainroot_ui_context_show_modal_v1(context_, root_, &options,
          [](void* data, uint32_t) { static_cast<SettingsDialog*>(data)->reset(); }, this) ==
              PLAINROOT_UI_RESULT_OK) {
        (void)plainroot_ui_widget_accessibility_perform_action_v1(
            initial_focus_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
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
      if (!add_field(form, 0, tr("Location name"), widget.location, 128, false) ||
          !add_field(form, 1, tr("Latitude"), std::format("{}", widget.latitude), 32, true) ||
          !add_field(form, 2, tr("Longitude"), std::format("{}", widget.longitude), 32, true))
        return false;
      break;
    case Kind::visualizer:
      if (!add_visualizer_fields(form, widget.visualizer)) return false;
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
                               std::string_view hint) {
  auto* group = plainroot_ui_form_field_create_v1(context_, name.data(), name.size(),
                                                 hint.data(), hint.size(), 4, 0);
  if (!add(form, group)) return false;
  auto* input = plainroot_ui_text_field_create_v1(context_, value.data(), value.size(), nullptr, 0,
                                                  limit, 0, nullptr, nullptr);
  if (!add(group, input) ||
      plainroot_ui_widget_set_accessible_name_v1(input, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK ||
      (ltr && plainroot_ui_widget_set_text_direction_v1(input, PLAINROOT_UI_TEXT_LTR) != PLAINROOT_UI_RESULT_OK))
    return false;
  fields_[index] = {group, input};
  if (index == 0) initial_focus_ = input;
  return true;
}

bool SettingsDialog::add_visualizer_fields(plainroot_ui_widget* form, const VisualizerOptions& options) {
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
                 tr("From 0 to 10. Leave blank to use session gain.")) ||
      !add_field(form, accent_field, tr("Accent color"), options.accent_color, 7, true,
                 tr("Use #RRGGBB or leave blank to use the session accent.")) ||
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
  if (!add_audio_source(std::nullopt, tr("Session audio source")) ||
      !add_audio_source(VisualizerSource{}, tr("Default output audio"))) return false;
  if (selected_source_ == 2 && !add_audio_source(options.source, options.source->node)) return false;
  select_audio_source(audio_sources_[selected_source_].item);
  if (plainroot_ui_dropdown_set_value_v1(view_input, static_cast<int32_t>(options.view)) != PLAINROOT_UI_RESULT_OK)
    return false;
  initial_focus_ = view_input;
  update_visualizer_fields();
  return true;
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
  return plainroot_ui_button_group_set_value_v1(faces, clock.analog ? 1 : 0) == PLAINROOT_UI_RESULT_OK &&
      add_field(form, 2, tr("Background color"), clock.background_color, 7, true,
                tr("#RRGGBB or blank for theme color.")) &&
      add_field(form, 3, tr("Background opacity (%)"), std::to_string(clock.background_opacity_percent), 3, true,
                tr("Enter a whole number from 0 to 100."));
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
        widget.clock_appearance = ClockAppearance{value == 1, std::string(color), *opacity};
      }
      return true;
    }
    case Kind::weather: {
      const auto name = text(fields_[0].input);
      const auto latitude = number<double>(text(fields_[1].input));
      const auto longitude = number<double>(text(fields_[2].input));
      const bool has_name = validate(0, name.find_first_not_of(" \t\r\n") == std::string_view::npos
          ? tr("Enter a location name.") : nullptr);
      const bool has_latitude = validate(1, latitude && std::abs(*latitude) <= 90
          ? nullptr : tr("Enter a latitude from −90 to 90."));
      const bool has_longitude = validate(2, longitude && std::abs(*longitude) <= 180
          ? nullptr : tr("Enter a longitude from −180 to 180."));
      if (!has_name) return focus_invalid(0);
      if (!has_latitude) return focus_invalid(1);
      if (!has_longitude) return focus_invalid(2);
      widget.location = name;
      widget.latitude = *latitude;
      widget.longitude = *longitude;
      return true;
    }
    case Kind::visualizer: {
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
