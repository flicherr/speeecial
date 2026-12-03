#pragma once

#include "core.hpp"
#include "settings_profile.hpp"
#include <filesystem>
#include <string>

namespace snow
{
class SettingsStore {
  public:
	SettingsStore();
	Settings load() const;
	void save(const Settings &settings) const;
	void log(const std::string &message) const noexcept;
	static std::optional<SettingsProfile>
	load_profile(const std::filesystem::path &file);
	static void save_profile(const std::filesystem::path &file,
	                         const SettingsProfile &profile);

	const std::filesystem::path &directory() const noexcept
	{
		return directory_;
	}

	static bool autostart();
	static void set_autostart(bool enabled);

  private:
	std::filesystem::path directory_;
};
}
