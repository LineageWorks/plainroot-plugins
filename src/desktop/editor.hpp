#pragma once

#include "config.hpp"

#include <functional>
#include <stop_token>

namespace plainroot::plugins::desktop {

using SavePlacement = std::function<void(const std::string&, BoundsPercent)>;

void run_editor(const std::vector<Widget>& widgets, const std::string& selected,
                const SavePlacement& save,
                const std::function<void()>& ready, std::stop_token stop);

}
