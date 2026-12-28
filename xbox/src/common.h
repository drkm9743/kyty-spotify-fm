// What every part of the plugin uses.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>

__attribute__((format(printf, 1, 2))) void Log(const char* format, ...); // a line of ViceHook.log
void*                        Module();        // this plugin (its HMODULE)
const std::filesystem::path& Folder();        // SpotifyFM, beside the plugin
bool                         SpanishSystem(); // the phone app speaks Spanish on a Spanish Windows

// Paths as UTF-8 text and back.
inline std::string Utf8(const std::filesystem::path& p) {
	const auto t = p.u8string();
	return {reinterpret_cast<const char*>(t.data()), t.size()};
}

// settings.txt, as the settings.local of the console version. Read again when it changes.
struct Settings {
	bool        mod = true, phone = true, cover = true, speaker = false;
	float       gain = 1.0f;
	std::string name = "SPOTIFY", speaker_name = "GTA VI";
};
const Settings& Set();          // script thread
Settings        ParseSettings(const std::string& text);
