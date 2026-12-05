#include "clock_art.hpp"
#include "localization.hpp"
#include "widget_texture.hpp"

#include <unicode/datefmt.h>
#include <unicode/uchar.h>
#include <unicode/timezone.h>
#include <memory>

namespace plainroot::plugins::desktop {
ClockTime localized_clock_time(const std::tm& local, bool twelve_hour, bool seconds) {
  // The worker initializes its locale once at startup.
  static thread_local std::array<std::unique_ptr<icu::DateFormat>, 4> formats;
  const unsigned index = (twelve_hour ? 2 : 0) + seconds;
  auto& formatter = formats[index];
  if (!formatter) {
    constexpr std::array skeletons{"HHmm", "HHmmss", "hm", "hms"};
    UErrorCode error = U_ZERO_ERROR;
    const auto locale = icu::Locale::createCanonical(plainroot_i18n_language_tag_v1());
    formatter.reset(icu::DateFormat::createInstanceForSkeleton(skeletons[index], locale, error));
    if (!formatter || U_FAILURE(error)) throw std::runtime_error("unable to format the local clock");
    // local already includes the session's current time zone and DST adjustment.
    formatter->setTimeZone(*icu::TimeZone::getGMT());
  }
  auto wall_time = local;
  icu::UnicodeString text;
  icu::FieldPosition period(UDAT_AM_PM_FIELD);
  formatter->format(static_cast<UDate>(timegm(&wall_time)) * 1000, text, period);
  ClockTime result;
  text.toUTF8String(result.text);
  if (period.getEndIndex() > period.getBeginIndex()) {
    text.tempSubStringBetween(period.getBeginIndex(), period.getEndIndex()).toUTF8String(result.period);
    text.removeBetween(period.getBeginIndex(), period.getEndIndex());
  }
  // Preserve localized digits, separators and direction marks in the native label.
  int32_t start = 0, end = text.length();
  while (start < end && u_isUWhiteSpace(text.charAt(start))) ++start;
  while (end > start && u_isUWhiteSpace(text.charAt(end - 1))) --end;
  text.tempSubStringBetween(start, end).toUTF8String(result.digits);
  if (result.digits.find_first_not_of("0123456789:") != std::string::npos) result.digits.clear();
  return result;
}

void ClockArt::attach(const std::filesystem::path& directory, plainroot_ui_context* context,
                      plainroot_ui_widget* panel, plainroot_ui_widget* time_view) {
  directory_ = directory / "art";
  panel_ = panel;
  time_view_ = time_view;
  period_box_ = plainroot_ui_alignment_create_v1(context, PLAINROOT_UI_ALIGN_CENTER, PLAINROOT_UI_ALIGN_END, 1);
  period_label_ = plainroot_ui_label_create_v1(context, "", 0, PLAINROOT_UI_COLOR_ON_SURFACE_V3, 0);
  if (!period_box_ || !period_label_ ||
      plainroot_ui_widget_add_child_v1(period_box_, period_label_) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_add_child_v1(panel_, period_box_) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to attach the clock day period");
}

void ClockArt::ready(plainroot_toolkit_window* window) {
  window_ = window;
  load();
  update_labels();
}

void ClockArt::configure(const ClockAppearance& appearance) {
  appearance_ = appearance;
  if (window_) load();
  update_labels();
}

void ClockArt::load() {
  segments_loaded_ = appearance_.digits != 0 && !appearance_.analog;
  for (unsigned theme = 0; theme < 2; ++theme) {
    const auto variant = theme ? "dark" : "light";
    auto& count = counts_[theme];
    count = 0;
    const auto layer = [&](size_t slot, std::string_view name, const std::filesystem::path& path,
                           uint32_t width, uint32_t height) {
      // Both themes share the same illustration and the original seven-segment strip.
      auto& texture = textures_[0][slot].path == path ? textures_[0][slot] : textures_[theme][slot];
      if (texture.path != path) {
        if (!upload_widget_texture(window_, directory_ / path, texture.id, width, height)) return false;
        texture.path = path;
      }
      auto& image = images_[theme][count++];
      image = {sizeof(image), name.data(), static_cast<uint32_t>(name.size()), texture.id};
      return true;
    };
    if (appearance_.background)
      layer(0, "backdrop", std::filesystem::path("backgrounds") /
            (std::string(clock_backgrounds.at(appearance_.background)) + ".svg"), 640, 480);
    if (appearance_.analog) {
      const auto dir = std::filesystem::path("analog") / variant;
      layer(1, "dial", dir / (std::string(clock_dials.at(appearance_.dial)) + ".svg"), 384, 384);
      layer(2, "hour", dir / "hour.svg", 384, 384);
      layer(3, "minute", dir / "minute.svg", 384, 384);
      if (appearance_.seconds)
        layer(5, "second", dir / (clock_dials.at(appearance_.dial) == "railway" ? "railway-second.svg" : "second.svg"), 384, 384);
      layer(4, "cap", dir / "cap.svg", 384, 384);
    } else if (appearance_.digits) {
      auto dir = std::filesystem::path("digital");
      const auto style = clock_digits.at(appearance_.digits);
      if (style != "seven-segment") dir /= variant;
      const auto name = style == "seven-segment" ? "neon" : "segments";
      if (!layer(5, name, dir / (std::string(style) + ".svg"), 1056, 200)) segments_loaded_ = false;
    }
  }
}

void ClockArt::update(ClockTime time) {
  time_ = std::move(time);
  update_labels();
}

void ClockArt::update_labels() {
  segmented_ = segments_loaded_ && !time_.digits.empty();
  const bool graphic = appearance_.analog || segmented_;
  const std::string_view name = graphic ? std::string_view(time_.text) : "";
  if (plainroot_ui_widget_set_visible_v1(time_view_, !graphic) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_visible_v1(period_box_, shows_period()) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_text_v1(period_label_, time_.period.data(), time_.period.size()) != PLAINROOT_UI_RESULT_OK ||
      plainroot_ui_widget_set_accessible_name_v1(panel_, name.data(), name.size()) != PLAINROOT_UI_RESULT_OK)
    throw std::runtime_error("unable to display the local time");
}

void ClockArt::provide_frame(plainroot_canvas_lua_context_v1& frame, bool dark) {
  frame.images = images_[dark].data();
  frame.image_count = counts_[dark];
}
}
