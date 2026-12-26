// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// The plugin itself: its settings, and what other mods can ask of it. It works alone. A menu (EtherMenu has a page for it) can
// drive it through ViceHook's events: "spotify_fm_do" {"do":"station|tune|toggle|next|prev|loudness","value":N} asks, and every
// second "spotify_fm" {"on":true,"heard":false,"song":"...","problem":"..."} answers.
#include "common.h"
#include "spotify_fm.h"

#include "natives.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>

#define SPOTIFY_FM_VERSION "1.0"

static HMODULE g_module;
void*          Module() { return g_module; }

const std::filesystem::path& Folder() {
	static const std::filesystem::path folder = [] {
		std::array<wchar_t, 1024> path {};
		GetModuleFileNameW(g_module, path.data(), static_cast<DWORD>(path.size()));
		return std::filesystem::path(path.data()).parent_path() / L"SpotifyFM";
	}();
	return folder;
}

bool SpanishSystem() { return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_SPANISH; }

void Log(const char* format, ...) {
	std::array<char, 700> line {};
	va_list               args;
	va_start(args, format);
	vsnprintf(line.data(), line.size(), format, args);
	va_end(args);
	logLine(line.data());
}

// ---- settings

Settings ParseSettings(const std::string& text) {
	Settings   s;
	const auto trim = [](std::string t) {
		while (!t.empty() && (t.back() == '\r' || t.back() == ' ' || t.back() == '\t')) t.pop_back();
		size_t i = 0;
		while (i < t.size() && (t[i] == ' ' || t[i] == '\t')) i++;
		return t.substr(i);
	};
	for (size_t at = 0; at < text.size();) {
		const size_t      end  = std::min(text.find('\n', at), text.size());
		const std::string line = trim(text.substr(at, end - at));
		at                     = end + 1;
		const size_t is        = line.find('=');
		if (is == std::string::npos || line[0] == '#') continue;
		const std::string key = trim(line.substr(0, is)), value = trim(line.substr(is + 1));
		if (key == "SOURCE") s.speaker = value == "speaker";
		else if (key == "MOD") s.mod = value != "0";
		else if (key == "PHONE") s.phone = value != "0";
		else if (key == "COVER") s.cover = value != "0";
		else if (key == "NAME" && !value.empty()) s.name = value;
		else if (key == "SPEAKER_NAME" && !value.empty()) s.speaker_name = value;
		else if (key == "GAIN") {
			const double g = std::strtod(value.c_str(), nullptr);
			if (g > 0.05 && g < 8) s.gain = static_cast<float>(g);
		}
	}
	return s;
}

namespace {

Settings g_set;
int      g_menu_db = 0;    // a menu's, over GAIN
bool     g_menu_on = true; // a menu may turn the station off
bool     g_known   = true; // this version of the game
bool     g_new     = true; // nobody was told of it yet

const char kDefault[] = "# Spotify FM. Changes count at once, while you play. / Los cambios valen al momento, con el juego abierto.\r\n"
                        "# Where the music comes from / De donde sale la musica:\r\n"
                        "#   app      the Spotify app on this PC / la app de Spotify de este PC\r\n"
                        "#   speaker  \"GTA VI\" as a Spotify speaker (run speaker.cmd first) / como altavoz de Spotify (abre antes speaker.cmd)\r\n"
                        "SOURCE=app\r\n"
                        "# Louder or softer than Spotify itself: 1.0 is the same / Mas fuerte o mas flojo que Spotify: 1.0 es igual\r\n"
                        "GAIN=1.0\r\n"
                        "# The station's name on the wheel / El nombre de la emisora en la rueda\r\n"
                        "NAME=SPOTIFY\r\n"
                        "# The cover on the wheel, and the app on the in-game phone (0: no) / La portada en la rueda y la app del movil (0: no)\r\n"
                        "COVER=1\r\n"
                        "PHONE=1\r\n"
                        "# The speaker's name in Spotify, at the next start / El nombre del altavoz en Spotify, al volver a entrar\r\n"
                        "SPEAKER_NAME=GTA VI\r\n"
                        "# 0: the mod does nothing / el mod no hace nada\r\n"
                        "MOD=1\r\n";

void Apply() {
	Fm::SetGain(g_set.gain * std::pow(10.0f, static_cast<float>(g_menu_db) / 20.0f));
	Fm::Os::SpeakerName(g_set.speaker_name);
	const int source = g_set.speaker ? Fm::kSpeaker : Fm::kApp;
	if (Fm::g_source.exchange(source) != source) {
		const std::scoped_lock lock(Fm::g_track_lock);
		Fm::g_track  = {};
		Fm::g_player = {};
		Fm::NoCover();
	}
	const bool on = g_set.mod && g_menu_on && g_known;
	if (on && !Fm::g_on) {
		if (Fm::StationOn()) {
			Fm::Os::Start();
			Fm::Phone::Start();
		} else {
			g_known = false;
			showNotification("Spotify FM: this version of the game is not known");
		}
	} else if (!on && Fm::g_on) {
		Fm::StationOff();
	}
	Fm::Phone::Show(Fm::g_on && g_set.phone);
}

void ReadSettings() {
	static std::filesystem::file_time_type was {};
	static bool                            first = true;
	const auto                             file  = Folder() / "settings.txt";
	std::error_code                        error;
	auto                                   now = std::filesystem::last_write_time(file, error);
	if (error && first) {
		std::ofstream(file, std::ios::binary) << kDefault;
		now = std::filesystem::last_write_time(file, error);
	}
	if (error) {
		if (std::exchange(first, false)) Apply(); // (a folder that cannot be written: as it comes)
		return;
	}
	if (!std::exchange(first, false) && now == was) return;
	was = now;
	std::ifstream in(file, std::ios::binary);
	g_set = ParseSettings(std::string(std::istreambuf_iterator<char>(in), {}));
	Apply();
	Log("Spotify FM: settings: the music from %s, gain %.2f, phone %d, cover %d%s", g_set.speaker ? "the speaker" : "the app", static_cast<double>(g_set.gain), g_set.phone ? 1 : 0,
	    g_set.cover ? 1 : 0, g_set.mod ? "" : ", off");
}

// ---- other mods

std::string Quoted(const std::string& text) {
	std::string out = "\"";
	for (const char c: text) {
		if (c == '"' || c == '\\') out += '\\';
		out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
	}
	return out + "\"";
}

void Tell() {
	Fm::Track         t;
	const bool        any     = Fm::ReadTrack(&t);
	const std::string song    = any ? t.title + (t.artist.empty() ? "" : " - " + t.artist) : "";
	const std::string problem = !g_set.mod ? "Spotify FM is off: MOD=0 in its settings.txt" : !g_known ? "another version of the game: its radio is not known" : Fm::g_on ? Fm::Os::Problem() : "";
	eventEmit("spotify_fm", (std::string("{\"on\":") + (Fm::g_on ? "true" : "false") + ",\"heard\":" + (Fm::g_heard ? "true" : "false") + ",\"song\":" + Quoted(song) + ",\"problem\":" + Quoted(problem) + (std::exchange(g_new, false) ? ",\"new\":true}" : "}")).c_str());
}

void OnAsked(const char*, const char* json, void*) {
	const auto  has   = [json](const char* what) { return std::strstr(json, (std::string("\"do\":\"") + what + "\"").c_str()) != nullptr; };
	const char* at    = std::strstr(json, "\"value\":");
	const long  value = at == nullptr ? 0 : std::strtol(at + 8, nullptr, 10);
	if (!g_set.mod) return;
	if (has("station")) {
		g_menu_on = value != 0;
		Apply();
	} else if (has("loudness")) {
		g_menu_db = static_cast<int>(std::clamp(value, 0l, 12l));
		Apply();
	} else if (Fm::g_on) {
		if (has("tune")) Fm::Tune();
		else if (has("toggle")) Fm::Ask({"toggle"});
		else if (has("next") || has("prev")) {
			Fm::Flush();
			Fm::Ask({has("next") ? "next" : "prev"});
		}
	}
	Tell();
}

// ---- the script

void Window(float* w, float* h) { // the game's, for the shape of the cover
	static float     width = 1920, height = 1080;
	static ULONGLONG next = 0;
	if (const ULONGLONG now = GetTickCount64(); now >= next) {
		next      = now + 500;
		HWND  top = GetForegroundWindow();
		RECT  r {};
		DWORD id = 0;
		if (top != nullptr) GetWindowThreadProcessId(top, &id);
		if (top != nullptr && id == GetCurrentProcessId() && GetClientRect(top, &r) != FALSE && r.right > 300 && r.bottom > 200) {
			width  = static_cast<float>(r.right);
			height = static_cast<float>(r.bottom);
		}
	}
	*w = width;
	*h = height;
}

void Main() {
	int64_t look = 0, tell = 0;
	eventSubscribe(g_module, "spotify_fm_do", OnAsked, nullptr);
	Log("Spotify FM: " SPOTIFY_FM_VERSION);
	for (;;) {
		const int64_t now = Fm::NowMs();
		if (now >= look) {
			look = now + 1000;
			ReadSettings();
		}
		if (g_set.mod || Fm::g_on) {
			float w = 0, h = 0;
			Window(&w, &h);
			Fm::Phone::Frame((gameState(nullptr) & VH_STATE_MENU) != 0);
			Fm::RadioFrame(now);
			Fm::DrawWheel(w, h);
		}
		if (now >= tell) {
			tell = now + 1000;
			Tell();
		}
		scriptWait(0);
	}
}

void OnKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL was_down, BOOL up) { Fm::Phone::Key(key, up == FALSE, was_down != FALSE); }

void OnUnload() {
	Fm::StationOff();
	Fm::Phone::Unload();
	Fm::Os::Stop();
}

} // namespace

const Settings& Set() { return g_set; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
	if (reason == DLL_PROCESS_ATTACH) {
		g_module = module;
		DisableThreadLibraryCalls(module);
		scriptRegister(module, Main);
		keyboardHandlerRegister(OnKey);
		unloadHandlerRegister(module, OnUnload);
	} else if (reason == DLL_PROCESS_DETACH) {
		keyboardHandlerUnregister(OnKey);
		scriptUnregister(module);
	}
	return TRUE;
}
