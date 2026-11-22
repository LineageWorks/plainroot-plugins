#pragma once

#include "config.hpp"

#include <atomic>
#include <functional>
#include <stop_token>

namespace plainroot::plugins::desktop {

using SavePlacement = std::function<void(const std::string&, BoundsPercent)>;

// Return true when no widgets remain on the desktop.
using RemoveWidget = std::function<bool(const std::string&)>;

using ConfigureWidget = std::function<void(const Widget&)>;

void run_editor(const std::vector<Widget>& widgets, const std::string& selected,
                const SavePlacement& save, const RemoveWidget& remove,
                const ConfigureWidget& configure, std::atomic<bool>& dialog_or_restack,
                const std::function<void()>& ready, std::stop_token stop);

}
