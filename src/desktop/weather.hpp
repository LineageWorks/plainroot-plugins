#pragma once

#include "config.hpp"
#include "service.hpp"

#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace plainroot::plugins::desktop {

std::string forecast_url(const Widget& widget);
Inputs weather_input(const Widget& widget, std::string_view forecast, bool stale);
void run_weather(const Widget& widget, std::stop_token stop,
                 const std::function<void(Bindings)>& publish);
}
