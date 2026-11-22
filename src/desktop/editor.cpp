#include "editor.hpp"
#include "localization.hpp"
#include "widget.hpp"

#include <plainroot/render/canvas.hpp>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>

namespace plainroot::plugins::desktop {
namespace {
using Context = std::unique_ptr<plainroot_ui_context, decltype(&plainroot_ui_context_destroy)>;
constexpr int handle_target = 32;
constexpr int handle_size = 12;
constexpr size_t no_selection = static_cast<size_t>(-1);

struct Drag {
  Bounds origin;
  Bounds preview;
  float x, y;
  bool resizing;
};

struct Layer {
  Context context{nullptr, plainroot_ui_context_destroy};
  const SavePlacement* save = nullptr;
  int width{}, height{};
  std::vector<Widget> widgets;
  size_t selected = no_selection, hovered = no_selection;
  std::optional<Drag> drag;

  Bounds bounds(size_t index) const {
    if (index == selected && drag) return drag->preview;
    return resolve_bounds(widgets[index], width, height);
  }

  size_t hit(float x, float y) const {
    const auto contains = [&](size_t index) {
      const auto box = bounds(index);
      return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
    };
    if (selected != no_selection && contains(selected)) return selected;
    for (size_t index = widgets.size(); index > 0; --index)
      if (contains(index - 1)) return index - 1;
    return no_selection;
  }

  Bounds adjust(Bounds box, int dx, int dy, bool resize) const {
    if (resize) {
      const auto minimum = minimum_bounds(widgets[selected]);
      box.width = std::clamp(box.width + dx, std::min(minimum.width, width - box.x), width - box.x);
      box.height = std::clamp(box.height + dy, std::min(minimum.height, height - box.y), height - box.y);
    } else {
      box.x = std::clamp(box.x + dx, 0, width - box.width);
      box.y = std::clamp(box.y + dy, 0, height - box.height);
    }
    return box;
  }

  void commit(Bounds before, Bounds after) {
    if (before == after) return;
    auto& widget = widgets[selected];
    const auto geometry = edited_percent(widget, before, after, width, height);
    (*save)(widget.id, geometry);
    widget.bounds_percent = geometry;
  }

  bool keyboard(const plainroot_ui_event_v1& event) {
    if (event.key == PLAINROOT_UI_KEY_TAB) {
      if (drag || widgets.empty()) return false;
      const auto count = widgets.size();
      const bool backwards = (event.modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0;
      selected = selected == no_selection ? (backwards ? count - 1 : 0) :
          (selected + (backwards ? count - 1 : 1)) % count;
      return true;
    }
    if (selected == no_selection || drag || width == 0 || height == 0) return false;
    constexpr int step = 8;
    int dx = 0, dy = 0;
    switch (event.key) {
      case PLAINROOT_UI_KEY_LEFT: dx = -step; break;
      case PLAINROOT_UI_KEY_RIGHT: dx = step; break;
      case PLAINROOT_UI_KEY_UP: dy = -step; break;
      case PLAINROOT_UI_KEY_DOWN: dy = step; break;
      default: return false;
    }
    const auto before = bounds(selected);
    commit(before, adjust(before, dx, dy, (event.modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0));
    return true;
  }

  bool input(const plainroot_ui_event_v1& event) {
    switch (event.type) {
      case PLAINROOT_UI_EVENT_KEY_DOWN: return keyboard(event);
      case PLAINROOT_UI_EVENT_FOCUS_LOST:
        drag.reset();
        hovered = no_selection;
        return true;
      case PLAINROOT_UI_EVENT_POINTER_DOWN: {
        if (width <= 0 || height <= 0) return false;
        selected = hit(event.x, event.y);
        if (selected == no_selection) return true;
        const auto box = bounds(selected);
        drag = Drag{box, box, event.x, event.y,
            event.x >= box.x + box.width - handle_target &&
            event.y >= box.y + box.height - handle_target};
        return true;
      }
      case PLAINROOT_UI_EVENT_POINTER_MOVE:
        if (drag) {
          drag->preview = adjust(drag->origin, std::lround(event.x - drag->x),
              std::lround(event.y - drag->y), drag->resizing);
          return true;
        }
        if (const auto next = hit(event.x, event.y); next != hovered) {
          hovered = next;
          return true;
        }
        return false;
      case PLAINROOT_UI_EVENT_POINTER_UP: {
        if (!drag) return false;
        const auto current = *drag;
        drag.reset();
        commit(current.origin, adjust(current.origin, std::lround(event.x - current.x),
            std::lround(event.y - current.y), current.resizing));
        return true;
      }
      default: return false;
    }
  }
};

plainroot_ui_result_v1 on_input(void* data, plainroot_ui_widget*, const plainroot_ui_event_v1* event,
                                 uint8_t* handled) noexcept {
  try {
    *handled = static_cast<Layer*>(data)->input(*event) ? PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT :
                                                       PLAINROOT_UI_EVENT_UNHANDLED;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", tr("Widget placement could not be saved"), error.what());
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT;
  }
  return PLAINROOT_UI_RESULT_OK;
}

int draw(void* data, const plainroot_ui_rect_v1* area, const plainroot_ui_theme_v1* theme,
         plainroot_render_command_list_v2* commands) noexcept {
  auto& layer = *static_cast<Layer*>(data);
  const auto width = static_cast<int>(area->width), height = static_cast<int>(area->height);
  if (width <= 0 || height <= 0) return 1;
  if (layer.width != width || layer.height != height) {
    layer.width = width;
    layer.height = height;
    layer.drag.reset();
  }
  using namespace plainroot::render;
  Canvas2D canvas(commands, {area->x, area->y, area->width, area->height});
  const auto role_color = [&](uint32_t role) {
    const auto* rgba = theme->colors[role];
    return Color{rgba[0], rgba[1], rgba[2], rgba[3]};
  };
  const auto outline = [&](Bounds box, double border, Color color) {
    const double x = box.x + area->x, y = box.y + area->y;
    canvas.fill_rect({x, y, box.width * 1.0, border}, color);
    canvas.fill_rect({x, y + box.height - border, box.width * 1.0, border}, color);
    canvas.fill_rect({x, y, border, box.height * 1.0}, color);
    canvas.fill_rect({x + box.width - border, y, border, box.height * 1.0}, color);
  };
  const auto paint = [&](size_t index) {
    const auto box = layer.bounds(index);
    const bool active = index == layer.selected || index == layer.hovered;
    const auto ink = role_color(active ? PLAINROOT_UI_COLOR_FOCUS : PLAINROOT_UI_COLOR_ACCENT);
    const auto background = role_color(PLAINROOT_UI_COLOR_SURFACE);
    if (layer.drag && index == layer.selected) {
      auto preview = ink;
      preview.alpha *= 0.14F;
      canvas.fill_rect({box.x + area->x, box.y + area->y, box.width * 1.0, box.height * 1.0}, preview);
    }
    outline(box, std::min({static_cast<double>(active ? 5 : 4), box.width * 0.5, box.height * 0.5}), background);
    outline(box, std::min({static_cast<double>(active ? 3 : 2), box.width * 0.5, box.height * 0.5}), ink);
    const double handle = std::min({handle_size, box.width, box.height}) * 1.0;
    canvas.fill_rect({area->x + box.x + box.width - handle, area->y + box.y + box.height - handle,
                      handle, handle}, ink, 3);
  };
  for (size_t i = 0; i < layer.widgets.size(); ++i)
    if (i != layer.selected) paint(i);
  if (layer.selected != no_selection) paint(layer.selected);
  return canvas.ok();
}

void quit(void* data) { plainroot_toolkit_application_quit(static_cast<plainroot_toolkit_application*>(data)); }

void escape(void* data, plainroot_toolkit_application* app, plainroot_toolkit_window* window, const char*) {
  auto& layer = *static_cast<Layer*>(data);
  if (layer.drag) {
    layer.drag.reset();
    plainroot_toolkit_window_request_redraw(window);
  } else {
    plainroot_toolkit_application_quit(app);
  }
}
}

void run_editor(const std::vector<Widget>& widgets, const std::string& selected,
                const SavePlacement& save,
                const std::function<void()>& ready, std::stop_token stop) {
  std::array<char, 512> error{};
  std::vector<std::unique_ptr<Layer>> layers;
  plainroot_toolkit_application_options_v1 options{};
  options.struct_size = sizeof(options);
  std::unique_ptr<plainroot_toolkit_application, decltype(&plainroot_toolkit_application_destroy)>
      app(plainroot_toolkit_application_create_v1(&options, error.data(), error.size()),
          plainroot_toolkit_application_destroy);
  if (!app) throw std::runtime_error(error.data());

  for (size_t index = 0; index < plainroot_toolkit_application_output_count_v1(app.get()); ++index) {
    plainroot_toolkit_output_v1 output{};
    output.struct_size = sizeof(output);
    if (plainroot_toolkit_application_get_output_v1(app.get(), index, &output) != PLAINROOT_TOOLKIT_RESULT_OK)
      continue;
    auto layer = std::make_unique<Layer>();
    for (const auto& widget : widgets)
      if (output_for(app.get(), widget).output_id == output.output_id) layer->widgets.push_back(widget);
    if (layer->widgets.empty()) continue;
    const auto initial = std::find_if(layer->widgets.begin(), layer->widgets.end(),
                                     [&](const auto& widget) { return widget.id == selected; });
    if (initial != layer->widgets.end()) layer->selected = initial - layer->widgets.begin();
    layer->save = &save;
    layer->context.reset(create_widget_ui_context());
    auto* root = plainroot_ui_box_create_v1(layer->context.get(), PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
    const auto* name = tr("Desktop widget edit mode");
    if (!root || plainroot_ui_context_set_root_v1(layer->context.get(), root) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessible_name_v1(root, name, std::strlen(name)) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_render_callback_v1(root, draw, layer.get()) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_input_callbacks_v1(root, on_input, nullptr, nullptr, layer.get()) != PLAINROOT_UI_RESULT_OK)
      throw std::runtime_error("unable to initialize the widget editor controls");

    auto& saved = *layers.emplace_back(std::move(layer));
    plainroot_toolkit_layer_window_options_v1 surface{};
    surface.struct_size = sizeof(surface);
    surface.output_id = output.output_id;
    surface.namespace_name = "org.plainroot.Plugins.edit-mode";
    surface.layer = PLAINROOT_TOOLKIT_LAYER_BOTTOM;
    surface.anchors = PLAINROOT_TOOLKIT_LAYER_ANCHOR_TOP | PLAINROOT_TOOLKIT_LAYER_ANCHOR_BOTTOM |
                      PLAINROOT_TOOLKIT_LAYER_ANCHOR_LEFT | PLAINROOT_TOOLKIT_LAYER_ANCHOR_RIGHT;
    surface.exclusive_zone = -1;
    surface.keyboard_interactivity = PLAINROOT_TOOLKIT_LAYER_KEYBOARD_ON_DEMAND;
    surface.ui_context = saved.context.get();
    surface.transparent = 1;
    plainroot_toolkit_window* window = nullptr;
    if (plainroot_toolkit_window_create_layer_v1(app.get(), &surface, nullptr, nullptr, &window,
          error.data(), error.size()) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error(error.data());
    const plainroot_toolkit_shortcut_v1 shortcut{sizeof(shortcut), "leave-widget-edit", nullptr,
        PLAINROOT_TOOLKIT_KEY_ESCAPE, 0, 0, escape, &saved};
    if (plainroot_toolkit_window_set_shortcuts_v1(window, &shortcut, 1) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to register the widget editor shortcut");
  }
  if (layers.empty()) throw std::runtime_error("no configured widget outputs are available");
  std::stop_callback teardown(stop, [&] {
    (void)plainroot_toolkit_application_post_v1(app.get(), quit, app.get(), nullptr);
  });
  ready();
  if (!stop.stop_requested() && plainroot_toolkit_application_run_v1(app.get(), error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
}
}
