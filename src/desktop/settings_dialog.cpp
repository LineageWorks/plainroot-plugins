#include "settings_dialog.hpp"

#include "localization.hpp"

#include <plainroot/ui/theme.h>

#include <glib.h>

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
    if (build(widget) && plainroot_ui_context_show_modal_v1(context_, root_, &options,
        [](void* data, uint32_t) { static_cast<SettingsDialog*>(data)->reset(); }, this) ==
            PLAINROOT_UI_RESULT_OK) {
      (void)plainroot_ui_widget_accessibility_perform_action_v1(
          initial_focus_, PLAINROOT_UI_ACCESSIBILITY_ACTION_FOCUS);
      return;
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
  if (widget.kind == Kind::weather) {
    parent = plainroot_ui_vertical_scroll_area_create_v1(context_, 0, 276, 1);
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
      if (!add_field(form, 0, tr("Number of bars"), std::to_string(widget.bar_count), 12, true))
        return false;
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
                               std::string_view value, uint32_t limit, bool numeric) {
  auto* group = plainroot_ui_form_field_create_v1(context_, name.data(), name.size(), nullptr, 0, 4, 0);
  if (!add(form, group)) return false;
  auto* input = plainroot_ui_text_field_create_v1(context_, value.data(), value.size(), nullptr, 0,
                                                  limit, 0, nullptr, nullptr);
  if (!add(group, input) ||
      plainroot_ui_widget_set_accessible_name_v1(input, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK ||
      (numeric && plainroot_ui_widget_set_text_direction_v1(input, PLAINROOT_UI_TEXT_LTR) != PLAINROOT_UI_RESULT_OK))
    return false;
  fields_[index] = {group, input};
  if (index == 0) initial_focus_ = input;
  return true;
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
  return true;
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
      const auto bars = number<int>(text(fields_[0].input));
      if (!validate(0, bars && *bars >= 1 && *bars <= 1024
          ? nullptr : tr("Enter a whole number from 1 to 1024."))) return focus_invalid(0);
      widget.bar_count = *bars;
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
  if (root_ != nullptr)
    (void)plainroot_ui_widget_destroy_subtree_v1(std::exchange(root_, nullptr));
  widget_.reset();
  save_ = {};
  if (auto* busy = std::exchange(dialog_or_restack_, nullptr)) *busy = false;
}
}
