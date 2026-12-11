#include "editor.hpp"
#include "editor_geometry.hpp"
#include "localization.hpp"
#include "settings_dialog.hpp"
#include "widget.hpp"

#include <plainroot/render/canvas.hpp>
#include <plainroot/ui/widgets.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>

namespace plainroot::plugins::desktop {
namespace {
using Context = std::unique_ptr<plainroot_ui_context, decltype(&plainroot_ui_context_destroy)>;
constexpr int handle_target = 32;
constexpr int handle_size = 12;
constexpr int action_target = 48;
constexpr int action_size = 36;
constexpr size_t no_selection = static_cast<size_t>(-1);

bool contains(Bounds box, float x, float y) {
  return x >= box.x && x < box.x + box.width && y >= box.y && y < box.y + box.height;
}

enum class Action { settings, remove };

struct ActionHit {
  size_t index = no_selection;
  Action action = Action::settings;
  bool operator==(const ActionHit&) const = default;
};

struct Placement {
  std::string id;
  Bounds before, after;
};

void log_placement_failure(const std::exception& error) {
  std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", tr("Widget placement could not be saved"), error.what());
}

struct Layer {
  Context context{nullptr, plainroot_ui_context_destroy};
  const SavePlacement* save = nullptr;
  const ApplyPlacementHistory* apply_history = nullptr;
  const RemoveWidget* remove = nullptr;
  const ConfigureWidget* configure = nullptr;
  std::atomic<bool>* dialog_or_restack = nullptr;
  SettingsDialog dialog;
  plainroot_toolkit_application* app = nullptr;
  plainroot_toolkit_window* window = nullptr;
  bool rtl = false;
  int width{}, height{};
  std::vector<Widget> widgets;
  std::string output;
  std::string selected;
  size_t hovered = no_selection;
  ActionHit action_hovered, action_pressed;
  std::optional<WidgetDrag> drag;
  std::vector<Placement> pending_placements;

  size_t index_of(const std::string& id) const {
    const auto widget = std::ranges::find(widgets, id, &Widget::id);
    return widget == widgets.end() ? no_selection : widget - widgets.begin();
  }

  void select(size_t index) {
    selected = index == no_selection ? std::string{} : widgets[index].id;
  }

  bool cancel_interaction() {
    const bool changed = drag.has_value() || !pending_placements.empty() || hovered != no_selection ||
                         action_hovered.index != no_selection || action_pressed.index != no_selection;
    drag.reset();
    pending_placements.clear();
    hovered = no_selection;
    action_hovered = action_pressed = {};
    return changed;
  }

  Bounds bounds(size_t index) const {
    if (drag && drag->id() == widgets[index].id)
      if (const auto preview = drag->preview()) return *preview;
    return resolve_bounds(widgets[index], width, height);
  }

  Bounds resize_bounds(Bounds box) const {
    const int w = std::min(handle_target, box.width / 2);
    const int h = std::min(handle_target, box.height / 2);
    return {box.x + box.width - w, box.y + box.height - h, w, h};
  }

  Bounds action_bounds(Bounds box, Action action) const {
    const int h = std::min(action_target, box.height);
    const auto resize = resize_bounds(box);
    // On short widgets, leave the resize target clear beside the buttons.
    const int available = box.y + h > resize.y ? box.width - resize.width : box.width;
    const int w = std::min(action_target, available / 2);
    const int offset = action == Action::settings ? w : 0;
    return {rtl ? box.x + offset : box.x + available - w - offset, box.y, w, h};
  }

  size_t hit(float x, float y) const {
    const auto selected_index = index_of(selected);
    if (selected_index != no_selection && contains(bounds(selected_index), x, y)) return selected_index;
    for (size_t index = widgets.size(); index > 0; --index)
      if (contains(bounds(index - 1), x, y)) return index - 1;
    return no_selection;
  }

  ActionHit hit_action(size_t index, float x, float y) const {
    if (index == no_selection) return {};
    const auto box = bounds(index);
    for (const auto action : {Action::remove, Action::settings})
      if (contains(action_bounds(box, action), x, y)) return {index, action};
    return {};
  }

  void commit(Widget& widget, Bounds before, Bounds after) {
    if (before == after) return;
    const auto geometry = edited_percent(widget, before, after, width, height);
    (*save)(output, widget.id, geometry);
    widget.bounds_percent = geometry;
  }

  bool restore_placement(HistoryAction action) {
    if (dialog.open() || drag || !pending_placements.empty() || action_pressed.index != no_selection)
      return false;
    const auto restored = (*apply_history)(output, action, widgets);
    if (!restored) return false;
    const auto index = index_of(restored->id);
    widgets[index].set_placement(restored->bounds);
    select(index);
    return true;
  }

  void queue_placement(const WidgetDrag& current, Bounds after) {
    pending_placements.push_back({current.id(), current.origin(), after});
    if (pending_placements.size() != 1) return;
    // The compositor can send a release immediately before focus leaves.
    // Apply the placement after this batch so cancellation takes precedence.
    const auto queued = plainroot_toolkit_application_post_v1(app,
        [](void* data) {
          auto& layer = *static_cast<Layer*>(data);
          for (const auto& placement : std::exchange(layer.pending_placements, {})) {
            const auto index = layer.index_of(placement.id);
            if (index == no_selection) continue;
            auto& widget = layer.widgets[index];
            if (resolve_bounds(widget, layer.width, layer.height) != placement.before) continue;
            try {
              layer.commit(widget, placement.before, placement.after);
            } catch (const std::exception& error) {
              log_placement_failure(error);
            }
          }
        }, this, nullptr);
    if (queued != PLAINROOT_TOOLKIT_RESULT_OK) {
      pending_placements.clear();
      throw std::runtime_error("unable to queue widget placement");
    }
  }

  void configure_at(size_t index) {
    if (dialog.open()) return;
    select(index);
    dialog.show(context.get(), window, widgets[index], [this](const Widget& settings) {
      const auto index = index_of(settings.id);
      if (index == no_selection) return;
      auto draft = settings;
      (*configure)(draft);
      widgets[index] = std::move(draft);
    }, *dialog_or_restack);
  }

  void remove_at(size_t index) {
    const bool removed_selection = selected == widgets[index].id;
    bool empty = false;
    try {
      empty = (*remove)(widgets[index].id);
    } catch (const std::exception& error) {
      std::fprintf(stderr, "plainroot-pluginsd: %s: %s\n", tr("Widget could not be removed"), error.what());
      return;
    }
    widgets.erase(widgets.begin() + index);
    if (removed_selection) select(widgets.empty() ? no_selection : std::min(index, widgets.size() - 1));
    cancel_interaction();
    if (empty) plainroot_toolkit_application_quit(app);
  }

  bool keyboard(const plainroot_ui_event_v1& event) {
    const auto selected_index = index_of(selected);
    if (event.key == PLAINROOT_UI_KEY_TAB) {
      if (drag || widgets.empty()) return false;
      const auto count = widgets.size();
      const bool backwards = (event.modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0;
      select(selected_index == no_selection ? (backwards ? count - 1 : 0) :
             (selected_index + (backwards ? count - 1 : 1)) % count);
      return true;
    }
    if (selected_index == no_selection || drag || width == 0 || height == 0) return false;
    constexpr int step = 8;
    int dx = 0, dy = 0;
    switch (event.key) {
      case PLAINROOT_UI_KEY_LEFT: dx = -step; break;
      case PLAINROOT_UI_KEY_RIGHT: dx = step; break;
      case PLAINROOT_UI_KEY_UP: dy = -step; break;
      case PLAINROOT_UI_KEY_DOWN: dy = step; break;
      default: return false;
    }
    const auto before = bounds(selected_index);
    auto& widget = widgets[selected_index];
    commit(widget, before, adjust_widget_bounds(widget, before, width, height, dx, dy,
                                               (event.modifiers & PLAINROOT_UI_MODIFIER_SHIFT) != 0));
    return true;
  }

  bool input(const plainroot_ui_event_v1& event) {
    switch (event.type) {
      case PLAINROOT_UI_EVENT_KEY_DOWN: return keyboard(event);
      case PLAINROOT_UI_EVENT_FOCUS_LOST: return cancel_interaction();
      case PLAINROOT_UI_EVENT_POINTER_DOWN: {
        if (width <= 0 || height <= 0) return false;
        drag.reset();
        const auto index = hit(event.x, event.y);
        action_pressed = hit_action(index, event.x, event.y);
        if (action_pressed.index != no_selection) {
          hovered = index;
          action_hovered = action_pressed;
          return true;
        }
        select(index);
        if (index == no_selection) return true;
        const auto box = bounds(index);
        drag.emplace(widgets[index], box, width, height, event.x, event.y,
                     contains(resize_bounds(box), event.x, event.y));
        return true;
      }
      case PLAINROOT_UI_EVENT_POINTER_MOVE: {
        if (drag) {
          if (!drag->update(widgets, width, height, event.x, event.y)) drag.reset();
          return true;
        }
        const auto next = hit(event.x, event.y);
        const auto next_button = hit_action(next, event.x, event.y);
        const bool changed = hovered != next || action_hovered != next_button;
        hovered = next;
        action_hovered = next_button;
        return changed;
      }
      case PLAINROOT_UI_EVENT_POINTER_UP: {
        if (const auto pressed = std::exchange(action_pressed, {}); pressed.index != no_selection) {
          action_hovered = hit_action(hit(event.x, event.y), event.x, event.y);
          if (action_hovered == pressed) {
            if (pressed.action == Action::settings) configure_at(pressed.index);
            else remove_at(pressed.index);
          }
          return true;
        }
        auto current = std::exchange(drag, std::nullopt);
        if (!current) return false;
        if (const auto after = current->finish(widgets, width, height, event.x, event.y))
          queue_placement(*current, *after);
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
    log_placement_failure(error);
    *handled = PLAINROOT_UI_EVENT_HANDLED_NO_DEFAULT;
  }
  return PLAINROOT_UI_RESULT_OK;
}

// Google's filled Material Icons "settings_applications" artwork, adapted from
// the 24 px SVG. The icon is licensed under Apache 2.0.
// https://github.com/google/material-design-icons
bool draw_settings_applications(plainroot::render::Canvas2D& canvas, double x, double y,
                                double size, plainroot::render::Color ink) noexcept {
  using namespace plainroot::render;
  const auto p = [x, y, scale = size / 24](double px, double py) {
    return Point{x + (px - 12) * scale, y + (py - 12) * scale};
  };
  try {
    Path icon;
    icon
        .move_to(p(12, 10))
        .cubic_to(p(10.9, 10), p(10, 10.9), p(10, 12))
        .cubic_to(p(10, 13.1), p(10.9, 14), p(12, 14))
        .cubic_to(p(13.1, 14), p(14, 13.1), p(14, 12))
        .cubic_to(p(14, 10.9), p(13.1, 10), p(12, 10))
        .close()
        .move_to(p(19, 3))
        .line_to(p(5, 3))
        .cubic_to(p(3.89, 3), p(3, 3.9), p(3, 5))
        .line_to(p(3, 19))
        .cubic_to(p(3, 20.1), p(3.89, 21), p(5, 21))
        .line_to(p(19, 21))
        .cubic_to(p(20.11, 21), p(21, 20.1), p(21, 19))
        .line_to(p(21, 5))
        .cubic_to(p(21, 3.9), p(20.11, 3), p(19, 3))
        .close()
        .move_to(p(17.25, 12))
        .cubic_to(p(17.25, 12.23), p(17.23, 12.46), p(17.2, 12.68))
        .line_to(p(18.68, 13.84))
        .cubic_to(p(18.81, 13.95), p(18.85, 14.14), p(18.76, 14.29))
        .line_to(p(17.36, 16.71))
        .cubic_to(p(17.27, 16.86), p(17.09, 16.92), p(16.93, 16.86))
        .line_to(p(15.19, 16.16))
        .cubic_to(p(14.83, 16.44), p(14.43, 16.67), p(14.01, 16.85))
        .line_to(p(13.75, 18.7))
        .cubic_to(p(13.72, 18.87), p(13.57, 19), p(13.4, 19))
        .line_to(p(10.6, 19))
        .cubic_to(p(10.43, 19), p(10.28, 18.87), p(10.25, 18.71))
        .line_to(p(9.99, 16.86))
        .cubic_to(p(9.56, 16.68), p(9.17, 16.45), p(8.81, 16.17))
        .line_to(p(7.07, 16.87))
        .cubic_to(p(6.91, 16.93), p(6.73, 16.87), p(6.64, 16.72))
        .line_to(p(5.24, 14.3))
        .cubic_to(p(5.15, 14.15), p(5.19, 13.96), p(5.32, 13.85))
        .line_to(p(6.8, 12.69))
        .cubic_to(p(6.77, 12.46), p(6.75, 12.23), p(6.75, 12))
        .cubic_to(p(6.75, 11.77), p(6.77, 11.54), p(6.8, 11.32))
        .line_to(p(5.32, 10.16))
        .cubic_to(p(5.19, 10.05), p(5.15, 9.86), p(5.24, 9.71))
        .line_to(p(6.64, 7.29))
        .cubic_to(p(6.73, 7.14), p(6.91, 7.08), p(7.07, 7.14))
        .line_to(p(8.81, 7.84))
        .cubic_to(p(9.17, 7.56), p(9.57, 7.33), p(9.99, 7.15))
        .line_to(p(10.25, 5.3))
        .cubic_to(p(10.28, 5.13), p(10.43, 5), p(10.6, 5))
        .line_to(p(13.4, 5))
        .cubic_to(p(13.57, 5), p(13.72, 5.13), p(13.75, 5.29))
        .line_to(p(14.01, 7.14))
        .cubic_to(p(14.44, 7.32), p(14.83, 7.55), p(15.19, 7.83))
        .line_to(p(16.93, 7.13))
        .cubic_to(p(17.09, 7.07), p(17.27, 7.13), p(17.36, 7.28))
        .line_to(p(18.76, 9.7))
        .cubic_to(p(18.85, 9.85), p(18.81, 10.04), p(18.68, 10.15))
        .line_to(p(17.2, 11.31))
        .cubic_to(p(17.23, 11.54), p(17.25, 11.77), p(17.25, 12))
        .close();
    return canvas.fill_path(icon, ink, PathFillRule::even_odd);
  } catch (const std::bad_alloc&) {
    return false;
  }
}

int draw(void* data, const plainroot_ui_rect_v1* area, const plainroot_ui_theme_v1* theme,
         plainroot_render_command_list_v2* commands) noexcept {
  auto& layer = *static_cast<Layer*>(data);
  const auto width = static_cast<int>(area->width), height = static_cast<int>(area->height);
  if (width <= 0 || height <= 0) return 1;
  if (layer.width != width || layer.height != height) {
    layer.width = width;
    layer.height = height;
    layer.cancel_interaction();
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
  const auto semantic_color = [&](uint32_t role) {
    float rgba[4]{};
    (void)plainroot_ui_context_theme_color_v5(layer.context.get(), role, rgba);
    return Color{rgba[0], rgba[1], rgba[2], rgba[3]};
  };
  const auto remove_fill = semantic_color(PLAINROOT_UI_COLOR_ERROR_CONTAINER_V3);
  const auto remove_ink = semantic_color(PLAINROOT_UI_COLOR_ON_ERROR_CONTAINER_V3);
  const auto settings_fill = semantic_color(PLAINROOT_UI_COLOR_SECONDARY_CONTAINER_V3);
  const auto settings_ink = semantic_color(PLAINROOT_UI_COLOR_ON_SECONDARY_CONTAINER_V3);
  bool icons_ok = true;
  const auto paint_action = [&](size_t index, Bounds box, Action action) {
    const auto target = layer.action_bounds(box, action);
    const double size = std::min({action_size, target.width, target.height}) * 1.0;
    if (size < 4) return;
    const double x = area->x + target.x + target.width / 2.0;
    const double y = area->y + target.y + target.height / 2.0;
    const Rect button{x - size / 2, y - size / 2, size, size};
    const bool remove = action == Action::remove;
    const auto ink = remove ? remove_ink : settings_ink;
    canvas.fill_ellipse(button, remove ? remove_fill : settings_fill);
    const ActionHit hit{index, action};
    if (hit == layer.action_hovered) {
      auto state = ink;
      state.alpha *= hit == layer.action_pressed ? 0.12F : 0.08F;
      canvas.fill_ellipse(button, state);
    }
    if (remove) {
      const double d = size / 6;
      canvas.stroke_line({x - d, y - d}, {x + d, y + d}, ink, 2);
      canvas.stroke_line({x + d, y - d}, {x - d, y + d}, ink, 2);
    } else {
      icons_ok &= draw_settings_applications(canvas, x, y, size * (2.0 / 3.0), ink);
    }
  };
  const auto selected = layer.index_of(layer.selected);
  const auto paint = [&](size_t index) {
    const auto box = layer.bounds(index);
    const bool active = index == selected;
    const bool hovered = index == layer.hovered;
    const auto ink = role_color(active ? PLAINROOT_UI_COLOR_FOCUS : PLAINROOT_UI_COLOR_ACCENT);
    const auto background = role_color(PLAINROOT_UI_COLOR_SURFACE);
    if (layer.drag && layer.drag->id() == layer.widgets[index].id && layer.drag->preview()) {
      auto preview = ink;
      preview.alpha *= 0.14F;
      canvas.fill_rect({box.x + area->x, box.y + area->y, box.width * 1.0, box.height * 1.0}, preview);
    }
    outline(box, std::min({static_cast<double>(active || hovered ? 5 : 4), box.width * 0.5, box.height * 0.5}), background);
    outline(box, std::min({static_cast<double>(active ? 3 : 2), box.width * 0.5, box.height * 0.5}), ink);
    const double handle = std::min({handle_size, box.width, box.height}) * 1.0;
    canvas.fill_rect({area->x + box.x + box.width - handle, area->y + box.y + box.height - handle,
                      handle, handle}, ink, 3);
    paint_action(index, box, Action::settings);
    paint_action(index, box, Action::remove);
  };
  for (size_t i = 0; i < layer.widgets.size(); ++i)
    if (i != selected) paint(i);
  if (selected != no_selection) paint(selected);
  return icons_ok && canvas.ok();
}

void quit(void* data) { plainroot_toolkit_application_quit(static_cast<plainroot_toolkit_application*>(data)); }

void remove_selected(void* data, plainroot_toolkit_application*, plainroot_toolkit_window*, const char*) {
  auto& layer = *static_cast<Layer*>(data);
  const auto selected = layer.index_of(layer.selected);
  if (!layer.dialog.open() && selected != no_selection && !layer.drag &&
      layer.action_pressed.index == no_selection) layer.remove_at(selected);
}

void configure_selected(void* data, plainroot_toolkit_application*, plainroot_toolkit_window*, const char*) {
  auto& layer = *static_cast<Layer*>(data);
  const auto selected = layer.index_of(layer.selected);
  if (selected != no_selection && !layer.drag && layer.action_pressed.index == no_selection)
    layer.configure_at(selected);
}

template <HistoryAction Action>
void placement_history(void* data, plainroot_toolkit_application*, plainroot_toolkit_window* window, const char*) {
  auto& layer = *static_cast<Layer*>(data);
  try {
    if (layer.restore_placement(Action)) plainroot_toolkit_window_request_redraw(window);
  } catch (const std::exception& error) {
    log_placement_failure(error);
  }
}

void input_presence(void* data, plainroot_toolkit_window* window, uint32_t present) {
  auto& layer = *static_cast<Layer*>(data);
  if (!present && layer.cancel_interaction()) plainroot_toolkit_window_request_redraw(window);
}

void outputs_changed(void* data, plainroot_toolkit_application*) {
  const auto& layers = *static_cast<const std::vector<std::unique_ptr<Layer>>*>(data);
  for (const auto& layer : layers)
    if (layer->cancel_interaction()) plainroot_toolkit_window_request_redraw(layer->window);
}

void escape(void* data, plainroot_toolkit_application* app, plainroot_toolkit_window* window, const char*) {
  auto& layer = *static_cast<Layer*>(data);
  if (layer.dialog.open()) {
    layer.dialog.dismiss();
    plainroot_toolkit_window_request_redraw(window);
  } else if (layer.drag || !layer.pending_placements.empty() || layer.action_pressed.index != no_selection) {
    layer.cancel_interaction();
    plainroot_toolkit_window_request_redraw(window);
  } else {
    plainroot_toolkit_application_quit(app);
  }
}
}

void run_editor(const std::vector<Widget>& widgets, const std::string& selected,
                const SavePlacement& save, const ApplyPlacementHistory& apply_history, const RemoveWidget& remove,
                const ConfigureWidget& configure, std::atomic<bool>& dialog_or_restack,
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
    layer->select(layer->index_of(selected));
    layer->save = &save;
    layer->apply_history = &apply_history;
    layer->output = output.name[0] ? output.name : std::to_string(output.output_id);
    layer->remove = &remove;
    layer->configure = &configure;
    layer->dialog_or_restack = &dialog_or_restack;
    layer->app = app.get();
    layer->rtl = plainroot_i18n_get_layout_direction_v1() == PLAINROOT_I18N_LAYOUT_DIRECTION_RTL;
    layer->context.reset(create_widget_ui_context());
    auto* root = plainroot_ui_box_create_v1(layer->context.get(), PLAINROOT_UI_AXIS_VERTICAL, 0.0F, 1.0F);
    const auto* name = tr("Desktop widget edit mode");
    const auto* shortcut_hint = tr("Select a widget. Press F2 to open its settings or Delete to remove it. "
                                   "Use Ctrl+Z to undo a move or resize and Ctrl+Shift+Z to redo it.");
    if (!root || plainroot_ui_context_set_root_v1(layer->context.get(), root) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessible_name_v1(root, name, std::strlen(name)) != PLAINROOT_UI_RESULT_OK ||
        plainroot_ui_widget_set_accessible_description_v1(root, shortcut_hint,
            std::strlen(shortcut_hint)) != PLAINROOT_UI_RESULT_OK ||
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
    auto& window = saved.window;
    if (plainroot_toolkit_window_create_layer_v1(app.get(), &surface, nullptr, nullptr, &window,
          error.data(), error.size()) != PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error(error.data());
    if (plainroot_toolkit_window_set_keyboard_focus_callback_v1(window, input_presence, &saved) !=
            PLAINROOT_TOOLKIT_RESULT_OK ||
        plainroot_toolkit_window_set_pointer_presence_callback_v1(window, input_presence, &saved) !=
            PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to observe widget editor focus");
    const plainroot_toolkit_shortcut_v1 shortcuts[]{
        {sizeof(plainroot_toolkit_shortcut_v1), "leave-widget-edit", nullptr,
         PLAINROOT_TOOLKIT_KEY_ESCAPE, 0, 0, escape, &saved},
        {sizeof(plainroot_toolkit_shortcut_v1), "remove-widget", tr("Remove widget"),
         PLAINROOT_TOOLKIT_KEY_DELETE, 0, 0, remove_selected, &saved},
        {sizeof(plainroot_toolkit_shortcut_v1), "configure-widget", tr("Widget settings"),
         PLAINROOT_TOOLKIT_KEY_F2, 0, 0, configure_selected, &saved},
        {sizeof(plainroot_toolkit_shortcut_v1), "undo-widget-placement", tr("Undo widget placement"),
         'z', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL, 0, placement_history<HistoryAction::undo>, &saved},
        {sizeof(plainroot_toolkit_shortcut_v1), "redo-widget-placement", tr("Redo widget placement"),
         'z', PLAINROOT_TOOLKIT_SHORTCUT_CONTROL | PLAINROOT_TOOLKIT_SHORTCUT_SHIFT, 0,
         placement_history<HistoryAction::redo>, &saved},
    };
    if (plainroot_toolkit_window_set_shortcuts_v1(window, shortcuts, std::size(shortcuts)) !=
        PLAINROOT_TOOLKIT_RESULT_OK)
      throw std::runtime_error("unable to register the widget editor shortcuts");
  }
  if (layers.empty()) throw std::runtime_error("no configured widget outputs are available");
  if (plainroot_toolkit_application_set_outputs_changed_callback_v1(app.get(), outputs_changed, &layers) !=
      PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error("unable to observe widget editor outputs");
  std::stop_callback teardown(stop, [&] {
    (void)plainroot_toolkit_application_post_v1(app.get(), quit, app.get(), nullptr);
  });
  ready();
  if (!stop.stop_requested() && plainroot_toolkit_application_run_v1(app.get(), error.data(), error.size()) !=
      PLAINROOT_TOOLKIT_RESULT_OK) throw std::runtime_error(error.data());
}
}
