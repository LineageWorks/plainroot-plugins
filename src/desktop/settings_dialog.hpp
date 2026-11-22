#pragma once

#include "editor.hpp"

#include <plainroot/ui/widgets.h>

#include <array>
#include <string_view>

namespace plainroot::plugins::desktop {

class SettingsDialog final {
 public:
  ~SettingsDialog();
  bool open() const { return root_ != nullptr; }
  void show(plainroot_ui_context* context, const Widget& widget, ConfigureWidget save,
            std::atomic<bool>& dialog_or_restack);
  void dismiss();

 private:
  struct Field {
    plainroot_ui_widget* group = nullptr;
    plainroot_ui_widget* input = nullptr;
  };

  bool build(const Widget& widget);
  bool add_field(plainroot_ui_widget* form, size_t index, std::string_view name,
                 std::string_view value, uint32_t limit, bool numeric);
  bool add_clock_format(plainroot_ui_widget* form, const Widget& widget);
  void submit();
  bool read(Widget& widget);
  void show_error(std::string_view message);
  void reset();

  plainroot_ui_context* context_ = nullptr;
  plainroot_ui_widget* root_ = nullptr;
  plainroot_ui_widget* error_ = nullptr;
  plainroot_ui_widget* initial_focus_ = nullptr;
  std::array<Field, 3> fields_{};
  std::optional<Widget> widget_;
  ConfigureWidget save_;
  std::atomic<bool>* dialog_or_restack_ = nullptr;
};

}
