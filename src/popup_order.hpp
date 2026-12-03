#pragma once

#include "core.hpp"

namespace snow
{
struct PopupStackEntry {
	std::uintptr_t window{};
	Rect bounds;
	bool popup = false;
};

// Entries follow LIVE front-to-back order, excluding our overlays, hidden or
// minimized windows and the desktop. Applications and taskbars have
// popup=false: they fence anchors so the monitor-sized snow layer stays above
// their content.
inline std::uintptr_t popup_anchor(std::span<const PopupStackEntry> stack,
                                   Rect monitor) noexcept
{
	std::uintptr_t anchor = 0;
	for (const auto &w : stack) {
		if (!w.bounds.valid() || !w.bounds.intersects(monitor)) {
			continue;
		}
		if (!w.popup) {
			break;
		}
		anchor = w.window;
	}
	return anchor;
}
}
