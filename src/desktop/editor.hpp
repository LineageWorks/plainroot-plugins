#pragma once

#include "config.hpp"

#include <atomic>
#include <functional>
#include <span>
#include <stop_token>

namespace plainroot::plugins::desktop {

enum class HistoryAction { undo, redo };

struct PlacementUpdate {
  std::string id;
  PlacementBounds bounds;
};

using SavePlacement = std::function<void(const std::string&, const std::string&, BoundsPercent)>;
using ApplyPlacementHistory = std::function<std::optional<PlacementUpdate>(
    const std::string&, HistoryAction, std::span<const Widget>)>;

// Return true when no widgets remain on the desktop.
using RemoveWidget = std::function<bool(const std::string&)>;

using ConfigureWidget = std::function<void(const Widget&)>;

void run_editor(const std::vector<Widget>& widgets, const std::string& selected,
                const SavePlacement& save, const ApplyPlacementHistory& apply_history, const RemoveWidget& remove,
                const ConfigureWidget& configure, std::atomic<bool>& dialog_or_restack,
                const std::function<void()>& ready, std::stop_token stop);

}
