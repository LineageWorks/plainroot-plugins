#pragma once

#include "config.hpp"

namespace plainroot::plugins::desktop {

void initialize_locale();
void check_widget(const Widget& widget);
int run_widget(const Widget& widget);

}
