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
  backdrop_ = clock_background_for_hour(appearance_.background, local_hour_);
  if (window_) load();
  update_labels();
}

void ClockArt::load() {
  count_ = 0;
  segments_loaded_ = false;
  const auto layer = [&](size_t slot, std::string_view name, const std::filesystem::path& path,
                         uint32_t width, uint32_t height) {
    auto& texture = textures_[slot];
    if (texture.path != path) {
      if (!upload_widget_texture(window_, directory_ / path, texture.id, width, height)) return false;
      texture.path = path;
    }
    auto& image = images_[count_++];
    image = {sizeof(image), name.data(), static_cast<uint32_t>(name.size()), texture.id};
    return true;
  };
  if (appearance_.background_opacity_percent > 0 && backdrop_ != "color")
    layer(0, "backdrop", std::filesystem::path("backgrounds") /
          (std::string(backdrop_) + ".svg"), 640, 480);
  if (appearance_.analog) {
    const auto dir = std::filesystem::path("analog");
    const auto dial = clock_dials.at(appearance_.dial);
    layer(1, "dial", dir / (std::string(dial) + ".svg"), 1536, 384);
    layer(2, "hour", dir / "hour.svg", 384, 384);
    layer(3, "minute", dir / "minute.svg", 384, 384);
    layer(4, "cap", dir / "cap.svg", 384, 384);
    if (appearance_.seconds)
      layer(5, "second", dir / (dial == "railway" ? "railway-second.svg" : "second.svg"), 384, 384);
  } else if (appearance_.digits) {
    const auto path = std::filesystem::path("digital") / (std::string(clock_digits.at(appearance_.digits)) + ".svg");
    segments_loaded_ = layer(5, "segments", path, 1056, 200);
  }
}

void ClockArt::update(ClockTime time, int local_hour) {
  local_hour_ = local_hour;
  const auto backdrop = clock_background_for_hour(appearance_.background, local_hour_);
  if (backdrop != backdrop_) {
    backdrop_ = backdrop;
    if (window_ && appearance_.background_opacity_percent > 0) load();
  }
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

void ClockArt::provide_frame(plainroot_canvas_lua_context_v1& frame) {
  frame.images = images_.data();
  frame.image_count = count_;
}
}
