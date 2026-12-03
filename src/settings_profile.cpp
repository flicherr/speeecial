#include "settings_profile.hpp"
#include <algorithm>
#include <charconv>
#include <type_traits>
#include <utility>

namespace snow
{
namespace
{
template <class Visitor>
void visit_fields(SettingsProfile &profile, Visitor visitor)
{
	const auto field = [&](std::string_view name, auto &value) {
		int number = static_cast<int>(value);
		visitor(name, number);
		value = static_cast<std::remove_reference_t<decltype(value)>>(number);
	};
	auto &s = profile.settings;
	field("Density", s.density);
	field("Wind", s.wind);
	field("FPS", s.fps);
	field("FlakeSize", s.flake_size);
	field("Height", s.height);
	field("Layer", s.layer);
	field("Theme", s.theme);
	field("Language", s.language);
	field("Windows", s.windows);
	field("Collapse", s.collapse);
	field("Shake", s.shake);
	field("Cursor", s.cursor);
	field("ShowCapture", s.show_capture);
	field("Accumulate", s.accumulate);
	field("Melt", s.melt);
	field("PauseFullscreen", s.pause_fullscreen);
	field("PauseBattery", s.pause_battery);
	field("Autostart", profile.autostart);
	field("AutomaticUpdates", profile.automatic_updates);
}

std::string_view trim(std::string_view text)
{
	const auto first = text.find_first_not_of(" \t\r");
	if (first == std::string_view::npos) {
		return {};
	}
	return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}
}

std::string serialize_settings_profile(const SettingsProfile &profile)
{
	std::string text = "[speeecial]\nProfileVersion=1\n";
	auto copy = profile;
	visit_fields(copy, [&](std::string_view name, int &value) {
		text.append(name);
		text += '=';
		text += std::to_string(value);
		text += '\n';
	});
	return text;
}

std::optional<SettingsProfile> parse_settings_profile(std::string_view text)
{
	if (text.size() > max_settings_profile_bytes) {
		return std::nullopt;
	}
	if (text.starts_with("\xef\xbb\xbf")) {
		text.remove_prefix(3);
	}
	std::vector<std::pair<std::string_view, int>> fields;
	fields.reserve(20);
	bool section = false;
	while (!text.empty()) {
		const auto end = text.find('\n');
		const auto line = trim(text.substr(0, end));
		text = end == std::string_view::npos ? std::string_view{}
		                                     : text.substr(end + 1);
		if (line.empty() || line.front() == ';' || line.front() == '#') {
			continue;
		}
		if (!section && line == "[speeecial]") {
			section = true;
			continue;
		}
		const auto equal = line.find('=');
		if (!section || equal == std::string_view::npos ||
		    fields.size() == 20) {
			return std::nullopt;
		}
		const auto name = trim(line.substr(0, equal));
		const auto number = trim(line.substr(equal + 1));
		if (number.empty()) {
			return std::nullopt;
		}
		int value = 0;
		const auto parsed = std::from_chars(
			number.data(), number.data() + number.size(), value);
		if (name.empty() || parsed.ec != std::errc{} ||
		    parsed.ptr != number.data() + number.size() ||
		    std::any_of(fields.begin(), fields.end(), [&](const auto &field) {
				return field.first == name;
			})) {
			return std::nullopt;
		}
		fields.emplace_back(name, value);
	}
	if (fields.size() != 20) {
		return std::nullopt;
	}
	const auto find = [&](std::string_view name) {
		return std::find_if(
			fields.begin(), fields.end(),
			[&](const auto &field) { return field.first == name; });
	};
	const auto version = find("ProfileVersion");
	if (version == fields.end() || version->second != 1) {
		return std::nullopt;
	}
	SettingsProfile profile;
	bool valid = true;
	visit_fields(profile, [&](std::string_view name, int &value) {
		const auto found = find(name);
		if (found == fields.end()) {
			valid = false;
		} else {
			value = found->second;
		}
	});
	profile.settings.normalize();
	visit_fields(profile, [&](std::string_view name, int &value) {
		const auto found = find(name);
		valid = valid && found != fields.end() && value == found->second;
	});
	return valid ? std::optional{profile} : std::nullopt;
}
}
