#pragma once

#include "config.hpp"

#include <plainroot/toolkit/toolkit.h>

namespace plainroot::plugins::desktop {

void initialize_locale();
void check_widget(const Widget& widget);
plainroot_ui_context* create_widget_ui_context();
plainroot_toolkit_output_v1 output_for(plainroot_toolkit_application* app, const Widget& widget);
int run_widget(const Widget& widget, int placement_fd);
int run_clock_widgets(const std::vector<Widget>& widgets, int placement_fd);

}
