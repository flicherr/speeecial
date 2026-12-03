#pragma once

#include "core.hpp"
#include <optional>
#include <string>
#include <string_view>

namespace snow
{
struct SettingsProfile {
	Settings settings;
	bool autostart = false;
	bool automatic_updates = true;
};

inline constexpr std::size_t max_settings_profile_bytes = 64 * 1024;

std::string serialize_settings_profile(const SettingsProfile &profile);
std::optional<SettingsProfile> parse_settings_profile(std::string_view text);
}
