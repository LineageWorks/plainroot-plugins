#pragma once

#include "config.hpp"

#include <span>

namespace plainroot::plugins::desktop {

Bounds adjust_widget_bounds(const Widget& widget, Bounds box, int width, int height,
                            int dx, int dy, bool resizing);

class WidgetDrag {
 public:
  WidgetDrag(const Widget& widget, Bounds origin, int width, int height,
             float x, float y, bool resizing);

  const std::string& id() const { return id_; }
  Bounds origin() const { return origin_; }
  std::optional<Bounds> preview() const { return preview_; }
  bool update(std::span<const Widget> widgets, int width, int height, float x, float y);
  std::optional<Bounds> finish(std::span<const Widget> widgets, int width, int height,
                               float x, float y);

 private:
  std::string id_;
  Bounds origin_;
  std::optional<Bounds> preview_;
  int width_, height_;
  float x_, y_;
  bool resizing_;
};

}
