#include "settings.hpp"
#include "win_util.hpp"
#include <fstream>
#include <iostream>

namespace
{
using namespace snow;
namespace fs = std::filesystem;

void require(bool condition, const char *message)
{
	if (!condition) {
		throw std::runtime_error(message);
	}
}

struct TemporaryDirectory {
	fs::path value =
		fs::temp_directory_path() /
		(L"speeecial-settings-" + std::to_wstring(GetCurrentProcessId()) +
	     L"-" + std::to_wstring(GetTickCount64()));

	TemporaryDirectory()
	{
		require(fs::create_directory(value),
		        "Create isolated profile test directory");
	}

	~TemporaryDirectory()
	{
		std::error_code error;
		fs::remove_all(value, error);
	}
};

template <class Action> void require_failure(Action action, const char *message)
{
	bool failed = false;
	try {
		action();
	} catch (const std::exception &) {
		failed = true;
	}
	require(failed, message);
}

void profiles_on_disk()
{
	TemporaryDirectory directory;
	const auto file = directory.value / L"сохранённые настройки.ini";
	SettingsProfile original;
	original.settings.fps = 144;
	original.settings.theme = Theme::light;
	original.autostart = true;
	original.automatic_updates = false;
	SettingsStore::save_profile(file, original);
	auto loaded = SettingsStore::load_profile(file);
	require(loaded && serialize_settings_profile(*loaded) ==
	                      serialize_settings_profile(original),
	        "Unicode paths must preserve all profile fields");
	SettingsProfile replacement;
	replacement.settings.language = Language::english;
	replacement.settings.flake_size = 3;
	SettingsStore::save_profile(file, replacement);
	loaded = SettingsStore::load_profile(file);
	require(loaded && serialize_settings_profile(*loaded) ==
	                      serialize_settings_profile(replacement),
	        "Export must replace an existing backup completely");
	UniqueHandle lock(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ,
	                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
	                              nullptr));
	check_win(lock.get() != INVALID_HANDLE_VALUE,
	          "Lock existing settings backup");
	require_failure([&] { SettingsStore::save_profile(file, original); },
	                "Replacing a locked backup must report failure");
	lock.reset();
	loaded = SettingsStore::load_profile(file);
	require(loaded && serialize_settings_profile(*loaded) ==
	                      serialize_settings_profile(replacement),
	        "Failed replacement must preserve the previous backup");
	std::size_t files = 0;
	for (const auto &entry : fs::directory_iterator(directory.value)) {
		require(entry.path() == file, "Failed export left a temporary file");
		++files;
	}
	require(files == 1, "The existing backup must remain present");
	require_failure(
		[&] {
			SettingsStore::save_profile(
				directory.value / L"missing" / L"file.ini", original);
		},
		"An inaccessible destination must report an export error");
	require_failure(
		[&] { SettingsStore::load_profile(directory.value / L"missing.ini"); },
		"An unreadable profile must report a load error");
	{
		std::ofstream corrupt(file, std::ios::binary | std::ios::trunc);
		corrupt << "[speeecial]\nFPS=30\n";
	}
	require(!SettingsStore::load_profile(file),
	        "Incomplete profiles must be rejected before they are applied");
}
}

int main()
{
	try {
		profiles_on_disk();
		std::cout << "PASS profile files, Unicode paths, replacement, locked "
					 "backups and temporary file cleanup\n";
		return 0;
	} catch (const std::exception &error) {
		std::cerr << "FAIL " << error.what() << '\n';
		return 1;
	}
}
