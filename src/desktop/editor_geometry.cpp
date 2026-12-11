#include "editor_geometry.hpp"

#include <algorithm>
#include <cmath>

namespace plainroot::plugins::desktop {

Bounds adjust_widget_bounds(const Widget& widget, Bounds box, int width, int height,
                            int dx, int dy, bool resizing) {
  if (resizing) {
    const auto minimum = minimum_bounds(widget);
    box.width = std::clamp(box.width + dx, std::min(minimum.width, width - box.x), width - box.x);
    box.height = std::clamp(box.height + dy, std::min(minimum.height, height - box.y), height - box.y);
  } else {
    box.x = std::clamp(box.x + dx, 0, width - box.width);
    box.y = std::clamp(box.y + dy, 0, height - box.height);
  }
  return box;
}

WidgetDrag::WidgetDrag(const Widget& widget, Bounds origin, int width, int height,
                       float x, float y, bool resizing)
    : id_(widget.id), origin_(origin), width_(width), height_(height), x_(x), y_(y), resizing_(resizing) {}

bool WidgetDrag::update(std::span<const Widget> widgets, int width, int height, float x, float y) {
  const auto target = std::ranges::find(widgets, id_, &Widget::id);
  if (width != width_ || height != height_ || target == widgets.end() ||
      resolve_bounds(*target, width_, height_) != origin_) return false;

  constexpr float threshold = 6.0F;
  const float dx = x - x_, dy = y - y_;
  if (preview_ || dx * dx + dy * dy >= threshold * threshold) {
    preview_ = adjust_widget_bounds(*target, origin_, width_, height_,
                                    std::lround(dx), std::lround(dy), resizing_);
  }
  return true;
}

std::optional<Bounds> WidgetDrag::finish(std::span<const Widget> widgets, int width, int height,
                                       float x, float y) {
  if (x < 0 || x >= width || y < 0 || y >= height || !update(widgets, width, height, x, y) ||
      !preview_ || *preview_ == origin_) return std::nullopt;
  return preview_;
}

}
