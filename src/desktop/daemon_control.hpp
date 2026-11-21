#pragma once

#include <functional>

namespace plainroot::plugins::desktop {

using Ready = std::function<void()>;

int run_detached(const std::function<int(const Ready&)>& run);
int daemon_status();
int stop_daemon();

}
