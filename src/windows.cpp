// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// On Linux this was playerctl, a null sink of PulseAudio and speaker.sh. Here:
//   the Spotify app  the song and the buttons through Windows' media controls (what the keyboard's media keys use); its
//                    sound through the process loopback of Windows 10 2004 and newer, with Spotify turned down meanwhile
//   the speaker      Soloist, set up once by speaker.cmd, run while the game runs; its sound by the same way
#include "common.h"
#include "spotify_fm.h"

#ifdef _WIN32

#include "sessions.inl"

#include <audioclient.h>
#include <winhttp.h>
#include <winstring.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <filesystem>
#include <fstream>
#include <thread>

namespace Fm::Os {
namespace {

using Sessions::Com;

std::atomic<bool>        g_stop {false};
std::vector<std::thread> g_threads;
std::filesystem::path    g_folder;
std::mutex               g_name_lock;
std::string              g_name = "GTA VI"; // the speaker's
std::mutex               g_problem_lock;
std::string              g_problem;
std::atomic<DWORD>       g_soloist {0}; // its process, while it runs

void Say(const char* what) {
	const std::scoped_lock lock(g_problem_lock);
	if (g_problem == what) return;
	g_problem = what;
	if (*what != 0) Log("Spotify FM: %s", what);
}

void Rest(int ms) { // a wait that ends with the plugin
	for (; ms > 0 && !g_stop; ms -= 50) Sleep(static_cast<DWORD>(std::min(ms, 50)));
}

template <class F>
F Get(const wchar_t* dll, const char* name) {
	const HMODULE m = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	return m == nullptr ? nullptr : reinterpret_cast<F>(reinterpret_cast<void*>(GetProcAddress(m, name)));
}

// ---- Windows' media controls. There are no headers for them here, so the methods go by their place in the interface
// (Windows SDK 10.0.17763, windows.media.control.h; 0 to 2 are IUnknown's, 3 to 5 IInspectable's).

template <class... A>
HRESULT Method(void* object, int place, A... args) {
	using F = HRESULT(STDMETHODCALLTYPE*)(void*, A...);
	return reinterpret_cast<F>((*static_cast<void***>(object))[place])(object, args...);
}

const GUID kManagerStatics {0x2050c4ee, 0x11a0, 0x57de, {0xae, 0xd7, 0xc9, 0x7c, 0x70, 0x33, 0x82, 0x45}};
const GUID kAsyncInfo {0x00000036, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
const GUID kStream {0x0000000c, 0x0000, 0x0000, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};

struct Media {
	decltype(&WindowsCreateString)       create  = nullptr;
	decltype(&WindowsDeleteString)       erase   = nullptr;
	decltype(&WindowsGetStringRawBuffer) buffer  = nullptr;
	HRESULT(WINAPI* factory)(HSTRING, REFIID, void**) = nullptr;
	HRESULT(WINAPI* stream)(IUnknown*, REFIID, void**) = nullptr;
	Com<IUnknown>                        manager;

	bool Start() {
		if (manager) return true;
		create  = Get<decltype(create)>(L"combase.dll", "WindowsCreateString");
		erase   = Get<decltype(erase)>(L"combase.dll", "WindowsDeleteString");
		buffer  = Get<decltype(buffer)>(L"combase.dll", "WindowsGetStringRawBuffer");
		factory = Get<decltype(factory)>(L"combase.dll", "RoGetActivationFactory");
		stream  = Get<decltype(stream)>(L"shcore.dll", "CreateStreamOverRandomAccessStream");
		if (create == nullptr || erase == nullptr || buffer == nullptr || factory == nullptr) return false;
		constexpr wchar_t kName[] = L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
		HSTRING           name    = nullptr;
		Com<IUnknown>     statics, asked;
		create(kName, static_cast<UINT32>(std::size(kName) - 1), &name);
		const HRESULT got = factory(name, kManagerStatics, statics.Any());
		erase(name);
		if (FAILED(got) || FAILED(Method(statics.p, 6, asked.Any()))) return false;
		return Wait(asked.p, 5000) && SUCCEEDED(Method(asked.p, 8, manager.Any())) && manager;
	}

	static bool Wait(IUnknown* asked, int ms) { // until it is done
		Com<IUnknown> info;
		if (asked == nullptr || FAILED(asked->QueryInterface(kAsyncInfo, info.Any()))) return false;
		for (; ms > 0 && !g_stop; ms -= 5) {
			int status = 0; // 0 started, 1 completed
			if (FAILED(Method(info.p, 7, &status)) || status > 1) return false;
			if (status == 1) return true;
			Sleep(5);
		}
		return false;
	}

	std::string Text(void* object, int place) const {
		HSTRING s = nullptr;
		if (FAILED(Method(object, place, &s)) || s == nullptr) return {};
		UINT32         n = 0;
		const wchar_t* w = buffer(s, &n);
		std::string    out(static_cast<size_t>(n) * 3 + 1, 0);
		out.resize(static_cast<size_t>(std::max(WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(n), out.data(), static_cast<int>(out.size()), nullptr, nullptr), 0)));
		erase(s);
		return out;
	}

	bool Session(Com<IUnknown>* out) { // Spotify's
		Com<IUnknown> list;
		UINT32        n = 0;
		if (!Start() || FAILED(Method(manager.p, 7, list.Any())) || !list || FAILED(Method(list.p, 7, &n))) return false;
		for (UINT32 i = 0; i < n; i++) {
			if (FAILED(Method(list.p, 6, i, out->Any())) || !*out) continue;
			std::string who = Text(out->p, 6);
			for (char& c: who) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
			if (who.find("spotify") != std::string::npos) return true;
		}
		out->Off();
		return false;
	}

	template <class... A>
	bool Order(IUnknown* session, int place, A... args) { // one of the session's Try...Async
		Com<IUnknown> asked;
		unsigned char done = 0;
		return SUCCEEDED(Method(session, place, args..., asked.Any())) && Wait(asked.p, 2000) && SUCCEEDED(Method(asked.p, 8, &done)) && done != 0;
	}

	std::vector<uint8_t> Picture(IUnknown* properties) {
		std::vector<uint8_t> out;
		Com<IUnknown>        reference, asked, opened;
		Com<IStream>         s;
		if (stream == nullptr || FAILED(Method(properties, 15, reference.Any())) || !reference || FAILED(Method(reference.p, 6, asked.Any())) || !Wait(asked.p, 3000) ||
		    FAILED(Method(asked.p, 8, opened.Any())) || !opened || FAILED(stream(opened.p, kStream, s.Any()))) {
			return out;
		}
		std::vector<uint8_t> part(65536);
		for (ULONG got = 0; out.size() < (8u << 20u) && SUCCEEDED(s->Read(part.data(), static_cast<ULONG>(part.size()), &got)) && got != 0; got = 0) {
			out.insert(out.end(), part.begin(), part.begin() + got);
		}
		return out;
	}
};

template <class T>
T Reference(IUnknown* info, int place, T none) { // a value that may not be there
	Com<IUnknown> r;
	T             v = none;
	return SUCCEEDED(Method(info, place, r.Any())) && r && SUCCEEDED(Method(r.p, 6, &v)) ? v : none;
}

// What the Spotify app plays, into g_track and g_player.
void ReadApp(Media& media, IUnknown* session) {
	static std::string   song;
	static int64_t       cover_at = 0;
	static int           cover_tries = 0;
	static size_t        cover_was = 0;
	Com<IUnknown>        asked, properties, info, time;
	if (FAILED(Method(session, 7, asked.Any())) || !Media::Wait(asked.p, 2000) || FAILED(Method(asked.p, 8, properties.Any())) || !properties) return;
	Track  t;
	Player p;
	t.title  = media.Text(properties.p, 6);
	t.artist = media.Text(properties.p, 9);
	if (t.artist.empty()) t.artist = media.Text(properties.p, 7); // (a podcast's show)
	t.artist = AmpersandArtists(t.artist);
	if (SUCCEEDED(Method(session, 9, info.Any())) && info) {
		int status = 0;
		Method(info.p, 7, &status);
		t.playing        = status == 4;
		const int repeat = Reference<int>(info.p, 9, 0);
		p.repeat         = repeat == 1 ? "track" : repeat == 2 ? "context" : "off";
		p.shuffle        = Reference<unsigned char>(info.p, 11, 0) != 0;
	}
	if (SUCCEEDED(Method(session, 8, time.Any())) && time) {
		int64_t  start = 0, end = 0, at = 0, when = 0; // of 100 ns; WHEN since 1601
		FILETIME now {};
		Method(time.p, 6, &start), Method(time.p, 7, &end), Method(time.p, 10, &at), Method(time.p, 11, &when);
		GetSystemTimeAsFileTime(&now);
		const int64_t old = ((static_cast<int64_t>(now.dwHighDateTime) << 32) + now.dwLowDateTime - when) / 10000;
		p.duration_ms     = std::max<int64_t>((end - start) / 10000, 0);
		p.position_ms     = std::max<int64_t>((at - start) / 10000, 0);
		p.at_ms           = NowMs() - (t.playing && when != 0 && old > 0 && old < 3600000 ? old : 0);
	}
	const std::string now_song = t.title + '\n' + t.artist;
	t.id                       = now_song;
	{
		const std::scoped_lock lock(g_track_lock);
		g_track  = t;
		g_player = p;
	}
	if (now_song != song) { // the picture comes a moment after the name: until then it is still the one before
		song        = now_song;
		cover_at    = NowMs() + 250;
		cover_tries = 5;
		if (t.title.empty()) NoCover();
	}
	if (cover_tries > 0 && NowMs() >= cover_at && !t.title.empty()) {
		cover_tries--;
		cover_at           = NowMs() + 700;
		const auto   file  = media.Picture(properties.p);
		const size_t is    = std::hash<std::string_view> {}({reinterpret_cast<const char*>(file.data()), file.size()});
		const bool   again = file.empty() || (is == cover_was && cover_tries > 1); // (two songs of one album have the same)
		if (!again && SetCover(file.data(), file.size(), song, true)) {
			cover_was   = is;
			cover_tries = 0;
		}
	}
}

struct FindWindowOf {
	std::vector<DWORD> ids;
	HWND               found = nullptr;
};
BOOL CALLBACK EachWindow(HWND w, LPARAM p) {
	auto* f  = reinterpret_cast<FindWindowOf*>(p);
	DWORD id = 0;
	GetWindowThreadProcessId(w, &id);
	wchar_t kind[64] = {};
	GetClassNameW(w, kind, 63);
	if (std::find(f->ids.begin(), f->ids.end(), id) == f->ids.end() || wcsncmp(kind, L"Chrome_WidgetWin", 16) != 0 || GetWindowTextLengthW(w) == 0) return TRUE;
	f->found = w;
	return FALSE;
}

// Spotify opened small, where its own installer or the Store puts it. Once a minute at most.
bool OpenApp() {
	static int64_t next = 0;
	if (NowMs() < next) return true;
	next = NowMs() + 60000;
	for (const auto& [base, rest]: {std::pair {L"APPDATA", L"\\Spotify\\Spotify.exe"}, std::pair {L"LOCALAPPDATA", L"\\Microsoft\\WindowsApps\\Spotify.exe"}}) {
		wchar_t      root[MAX_PATH] = {};
		const DWORD  n              = GetEnvironmentVariableW(base, root, MAX_PATH);
		const std::wstring file     = std::wstring(root) + rest;
		if (n == 0 || n >= MAX_PATH || GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
		std::wstring        line = L"\"" + file + L"\" --minimized";
		STARTUPINFOW        si {};
		PROCESS_INFORMATION pi {};
		si.cb          = sizeof(si);
		si.dwFlags     = STARTF_USESHOWWINDOW;
		si.wShowWindow = SW_SHOWMINNOACTIVE;
		if (!CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) continue;
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
		Log("Spotify FM: the Spotify app was closed: opened");
		return true;
	}
	return false;
}

int64_t g_play_until = 0; // a play that found no Spotify: tried again until then

void AppOrder(Media& media, const std::vector<std::string>& a) {
	const std::string  &what = a[0], one = a.size() > 1 ? a[1] : std::string();
	if (what == "volume") {
		g_app_volume = std::clamp(std::atoi(one.c_str()), 0, 100);
		std::ofstream(g_folder / "phone-volume.txt") << g_app_volume.load(); // (for the next game)
		return;
	}
	if (what == "queue" || what == "activate") return;
	if (what == "pause") g_play_until = 0;
	Com<IUnknown> session;
	if (!media.Session(&session)) { // it has not played yet since it was opened, or it is closed
		const int command = what == "play" ? 46 : what == "pause" ? 47 : what == "toggle" ? 14 : what == "next" ? 11 : what == "prev" ? 12 : 0; // APPCOMMAND_MEDIA_*
		FindWindowOf f;
		f.ids = Sessions::Processes(L"Spotify.exe", nullptr);
		if (!f.ids.empty()) EnumWindows(EachWindow, reinterpret_cast<LPARAM>(&f));
		if (f.found != nullptr && command != 0) PostMessageW(f.found, WM_APPCOMMAND, reinterpret_cast<WPARAM>(f.found), static_cast<LPARAM>(command) << 16);
		if (what != "play" && what != "toggle") return;
		if (f.ids.empty() && !OpenApp()) {
			Say("Spotify is not open on this PC");
			return;
		}
		if (g_play_until == 0) g_play_until = NowMs() + 40000;
		return;
	}
	bool ok = true;
	if (what == "play") ok = media.Order(session.p, 10);
	else if (what == "pause") ok = media.Order(session.p, 11);
	else if (what == "toggle") ok = media.Order(session.p, 20);
	else if (what == "next") ok = media.Order(session.p, 16);
	else if (what == "prev") ok = media.Order(session.p, 17);
	else if (what == "seek") ok = media.Order(session.p, 24, static_cast<int64_t>(std::strtoll(one.c_str(), nullptr, 10)) * 10000);
	else if (what == "shuffle") ok = media.Order(session.p, 23, static_cast<unsigned char>(one == "on"));
	else if (what == "repeat") ok = media.Order(session.p, 21, one == "track" ? 1 : one == "context" ? 2 : 0);
	if (what == "play" && ok) g_play_until = 0;
	if (!ok) Log("Spotify FM: the app did not take \"%s\"", what.c_str());
}

// ---- programs of ours: Soloist and its ctl

HANDLE Job() { // what is in it ends with the game
	static const HANDLE job = [] {
		const HANDLE                         j = CreateJobObjectW(nullptr, nullptr);
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION l {};
		l.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		SetInformationJobObject(j, JobObjectExtendedLimitInformation, &l, sizeof(l));
		return j;
	}();
	return job;
}

struct Program {
	HANDLE process = nullptr, out = nullptr;
	DWORD  id = 0;
	~Program() { Close(); }
	void Close() {
		if (out != nullptr) CloseHandle(out);
		if (process != nullptr) CloseHandle(process);
		process = out = nullptr;
	}
	bool Run(std::wstring line) { // hidden; what it writes comes through OUT
		SECURITY_ATTRIBUTES sa {sizeof(sa), nullptr, TRUE};
		HANDLE              in = nullptr;
		if (!CreatePipe(&out, &in, &sa, 1 << 16)) return false;
		SetHandleInformation(out, HANDLE_FLAG_INHERIT, 0);
		const HANDLE        nothing = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
		// only these two go to it: the game's own handles stay with the game
		STARTUPINFOEXW      si {};
		PROCESS_INFORMATION pi {};
		HANDLE              give[2] = {in, nothing};
		SIZE_T              size    = 0;
		InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
		std::vector<uint8_t> room(size);
		si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(room.data());
		InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &size);
		UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, give, sizeof(give), nullptr, nullptr);
		si.StartupInfo.cb         = sizeof(si);
		si.StartupInfo.dwFlags    = STARTF_USESTDHANDLES;
		si.StartupInfo.hStdInput  = nothing;
		si.StartupInfo.hStdOutput = in;
		si.StartupInfo.hStdError  = in;
		const BOOL ok = CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr, &si.StartupInfo, &pi);
		DeleteProcThreadAttributeList(si.lpAttributeList);
		CloseHandle(in);
		CloseHandle(nothing);
		if (!ok) return false;
		AssignProcessToJobObject(Job(), pi.hProcess);
		ResumeThread(pi.hThread);
		CloseHandle(pi.hThread);
		process = pi.hProcess;
		id      = pi.dwProcessId;
		return true;
	}
	// What there is to read, without waiting. False: it has closed its end.
	bool Read(std::string* text) const {
		DWORD there = 0;
		if (!PeekNamedPipe(out, nullptr, 0, nullptr, &there, nullptr)) return false;
		if (there == 0) return true;
		const size_t was = text->size();
		DWORD        got = 0;
		text->resize(was + there);
		const BOOL ok = ReadFile(out, text->data() + was, there, &got, nullptr);
		text->resize(was + got);
		return ok != FALSE;
	}
	bool Ended(DWORD* code) const { return WaitForSingleObject(process, 0) == WAIT_OBJECT_0 && GetExitCodeProcess(process, code); }
};

std::wstring SpeakerFolder() { // where speaker.cmd puts it
	wchar_t     root[MAX_PATH] = {};
	const DWORD n              = GetEnvironmentVariableW(L"LOCALAPPDATA", root, MAX_PATH);
	return n == 0 || n >= MAX_PATH ? std::wstring() : std::wstring(root) + L"\\SpotifyFM";
}
bool         There(const std::wstring& file) { return GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES; }
std::wstring Soloist() { return L"\"" + SpeakerFolder() + L"\\soloist.exe\""; }
std::wstring DataDir() { return L" --data-dir \"" + SpeakerFolder() + L"\\data\""; }

std::string Output(const std::wstring& line, int ms) { // of a program that ends
	Program     p;
	std::string out;
	if (!p.Run(line)) return out;
	for (; ms > 0 && !g_stop && p.Read(&out); ms -= 10) Sleep(10);
	DWORD code = 0;
	if (!p.Ended(&code) && WaitForSingleObject(p.process, 200) != WAIT_OBJECT_0) TerminateProcess(p.process, 1);
	return out;
}

void SpeakerOrder(std::vector<std::string> a) {
	if (g_soloist == 0) return;
	if (a[0] == "toggle") {
		const std::scoped_lock lock(g_track_lock);
		a = {g_track.playing ? "pause" : "play"};
	}
	std::wstring line = Soloist() + L" ctl";
	for (const std::string& s: a) line += L" " + std::wstring(s.begin(), s.end()); // (plain words and numbers of ours)
	const std::string out = Output(line + DataDir(), 6000);
	if (a[0] == "queue") ReadQueue(out);
}

// ---- the thread of the song and the orders

void MediaThread() {
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	{
		Media media;
		if (int v = 100; std::ifstream(g_folder / "phone-volume.txt") >> v) g_app_volume = std::clamp(v, 0, 100);
		// As the launcher of the console version: a closed Spotify is opened with the game
		if (g_source == kApp && Sessions::Processes(L"Spotify.exe", nullptr).empty() && !OpenApp()) Say("Spotify is not open on this PC");
		while (!g_stop) {
			auto order = NextOrder(g_on ? 200 : 500);
			if (!g_on) {
				g_app_there = false;
				continue;
			}
			// "auto": of the station's own, not of the player's. On another device the music is left alone.
			if (order.size() > 1 && order[0] == "auto") {
				order.erase(order.begin());
				if (g_source == kSpeaker && !g_speaker_active) order.clear();
			}
			if (g_source == kSpeaker) {
				g_app_there = false;
				if (!order.empty()) SpeakerOrder(std::move(order));
				continue;
			}
			if (!order.empty()) AppOrder(media, order);
			Com<IUnknown> session;
			if (media.Session(&session)) {
				ReadApp(media, session.p);
				if (!g_app_there.exchange(true)) {
					Say("");
					Log("Spotify FM: the Spotify app answers");
				}
				if (g_play_until != 0) {
					if (NowMs() < g_play_until && media.Order(session.p, 10)) Log("Spotify FM: playing, now that it is open");
					g_play_until = 0;
				}
				continue;
			}
			if (g_app_there.exchange(false)) {
				const std::scoped_lock lock(g_track_lock);
				g_track = {};
			}
			if (!media.manager) {
				Say("Windows' media controls do not answer (Windows 10 1809 or newer)");
				Rest(5000);
			}
			if (g_play_until != 0 && NowMs() > g_play_until) {
				g_play_until = 0;
				Say("Spotify is open but plays nothing yet: start a song in it once");
			}
		}
		if (const auto last = NextOrder(0); g_source == kApp && last.size() > 1 && last[1] == "pause") AppOrder(media, {"pause"}); // (the plugin goes with the station on)
	}
	CoUninitialize();
}

// ---- Spotify's volume while the game plays its music

constexpr float kLow = 0.001f; // -60 dB: nobody hears it, and the captured sound keeps all its detail (32-bit float)

struct Volume {
	bool    low = false;
	int64_t next = 0, since = 0;

	static std::filesystem::path File() { return g_folder / "spotify-volume.txt"; }

	// Watches over it if the game closes with Spotify turned down.
	static void Guard() {
		static bool done = false;
		if (std::exchange(done, true)) return;
		const std::wstring  exe = (g_folder / "volume.exe").wstring();
		std::wstring        line = L"\"" + exe + L"\" " + std::to_wstring(GetCurrentProcessId()) + L" \"" + File().wstring() + L"\"";
		STARTUPINFOW        si {};
		PROCESS_INFORMATION pi {};
		si.cb = sizeof(si);
		if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_BREAKAWAY_FROM_JOB, nullptr, nullptr, &si, &pi) &&
		    !CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
			Log("Spotify FM: volume.exe did not start (%lu): if the game closes while the station plays, Spotify stays low until the next time", GetLastError());
			return;
		}
		CloseHandle(pi.hThread);
		CloseHandle(pi.hProcess);
	}

	// Down, and kept down: it has a new session when it starts to play, or somebody moves the slider. True when it is.
	bool Down(const std::vector<DWORD>& ids, bool app) {
		if (NowMs() < next) return low;
		float     was    = 0.0f;
		bool      moved  = false;
		const int found = Sessions::ForEach(ids, [&](ISimpleAudioVolume* v) {
			float now = 1.0f;
			v->GetMasterVolume(&now);
			if (std::fabs(now - kLow) < kLow * 0.1f) return;
			was   = std::max(was, now);
			moved = true;
		});
		if (std::error_code none; app && found > 0 && !std::filesystem::exists(File(), none)) { // first the file, so that it is never lost
			std::ofstream(File()) << (was > 0.01f ? was : 1.0f);
			Guard();
		}
		if (moved) {
			Sessions::ForEach(ids, [](ISimpleAudioVolume* v) { v->SetMasterVolume(kLow, nullptr); });
			since = NowMs();
		}
		low  = found > 0;
		next = NowMs() + (low ? 400 : 25);
		return low;
	}
	[[nodiscard]] bool Settled() const { return low && NowMs() - since > 300; }

	void Back() { // the app's own volume again, if there is one to give back
		low = false;
		next = 0;
		std::error_code none;
		if (!std::filesystem::exists(File(), none)) return;
		float was = 1.0f;
		std::ifstream(File()) >> was;
		if (!(was > 0.01f && was <= 1.0f)) was = 1.0f;
		if (Sessions::ForEach(Sessions::Processes(L"Spotify.exe", nullptr), [was](ISimpleAudioVolume* v) { v->SetMasterVolume(was, nullptr); }) > 0) {
			std::filesystem::remove(File(), none);
		} else {
			Guard(); // (closed meanwhile: volume.exe waits for it)
		}
	}
};

// ---- the sound of one program and what it started

struct LoopbackParams { // AUDIOCLIENT_ACTIVATION_PARAMS
	int   type = 1; // process loopback
	DWORD process = 0;
	int   mode = 0; // with what it started
};

struct Completed final: IActivateAudioInterfaceCompletionHandler, IAgileObject {
	std::atomic<ULONG> refs {1};
	HANDLE             event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	~Completed() { CloseHandle(event); }
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
		static const IID kHandler {0x41D949AB, 0x9862, 0x444A, {0x80, 0xF6, 0xC2, 0x61, 0x33, 0x4D, 0xA5, 0xEB}};
		static const IID kAgile {0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
		static const IID kUnknown {0, 0, 0, {0xC0, 0, 0, 0, 0, 0, 0, 0x46}};
		if (memcmp(&id, &kHandler, sizeof(id)) == 0 || memcmp(&id, &kUnknown, sizeof(id)) == 0) *out = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
		else if (memcmp(&id, &kAgile, sizeof(id)) == 0) *out = static_cast<IAgileObject*>(this);
		else return *out = nullptr, E_NOINTERFACE;
		AddRef();
		return S_OK;
	}
	ULONG STDMETHODCALLTYPE   AddRef() override { return ++refs; }
	ULONG STDMETHODCALLTYPE   Release() override {
        const ULONG n = --refs;
        if (n == 0) delete this;
        return n;
	}
	HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation*) override {
		SetEvent(event);
		return S_OK;
	}
};

struct Capture {
	Com<IAudioClient>        client;
	Com<IAudioCaptureClient> reader;
	HANDLE                   event = nullptr;
	DWORD                    process = 0;
	~Capture() { Close(); }

	void Close() {
		if (client) client->Stop();
		reader.Off();
		client.Off();
		if (event != nullptr) CloseHandle(event);
		event   = nullptr;
		process = 0;
	}
	HRESULT Open(DWORD id) {
		Close();
		using Activate = HRESULT(WINAPI*)(LPCWSTR, REFIID, PROPVARIANT*, IActivateAudioInterfaceCompletionHandler*, IActivateAudioInterfaceAsyncOperation**);
		static const auto activate = Get<Activate>(L"mmdevapi.dll", "ActivateAudioInterfaceAsync");
		static const IID  kClient {0x1CB9AD4C, 0xDBFA, 0x4c32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
		static const IID  kReader {0xC8ADBD64, 0xE71E, 0x48a0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
		if (activate == nullptr) return E_NOTIMPL;
		LoopbackParams params;
		params.process = id;
		PROPVARIANT v {};
		v.vt             = VT_BLOB;
		v.blob.cbSize    = sizeof(params);
		v.blob.pBlobData = reinterpret_cast<BYTE*>(&params);
		Com<Completed>                              done;
		Com<IActivateAudioInterfaceAsyncOperation> asked;
		done.p      = new Completed;
		HRESULT hr  = activate(L"VAD\\Process_Loopback", kClient, &v, done.p, asked.Out());
		if (FAILED(hr)) return hr;
		if (WaitForSingleObject(done->event, 4000) != WAIT_OBJECT_0) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
		Com<IUnknown> made;
		HRESULT       result = E_FAIL;
		if (FAILED(hr = asked->GetActivateResult(&result, made.Out())) || FAILED(hr = result)) return hr;
		if (FAILED(hr = made->QueryInterface(kClient, client.Any()))) return hr;
		WAVEFORMATEX f {};
		f.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
		f.nChannels       = 2;
		f.nSamplesPerSec  = 48000;
		f.wBitsPerSample  = 32;
		f.nBlockAlign     = 8;
		f.nAvgBytesPerSec = 384000;
		event             = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		constexpr DWORD kFlags = AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK | 0x80000000u /* AUTOCONVERTPCM */ | 0x08000000u /* SRC_DEFAULT_QUALITY */;
		if (FAILED(hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, kFlags, 200000, 0, &f, nullptr)) || FAILED(hr = client->SetEventHandle(event)) ||
		    FAILED(hr = client->GetService(kReader, reader.Any())) || FAILED(hr = client->Start())) {
			Close();
			return hr;
		}
		process = id;
		return S_OK;
	}
	// Every piece there is, to WHAT(samples, frames); null samples are silence. False: the sound device went.
	template <class F>
	bool Read(F&& what) {
		WaitForSingleObject(event, 50);
		for (;;) {
			UINT32 next = 0, n = 0;
			DWORD  flags = 0;
			BYTE*  data  = nullptr;
			if (FAILED(reader->GetNextPacketSize(&next))) return false;
			if (next == 0) return true;
			if (FAILED(reader->GetBuffer(&data, &n, &flags, nullptr, nullptr))) return false;
			what((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 ? nullptr : reinterpret_cast<const float*>(data), n);
			reader->ReleaseBuffer(n);
		}
	}
};

void SoundThread() {
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	{
		Volume             volume;
		Capture            capture;
		std::vector<float> quiet(960 * 2);
		std::vector<DWORD> ids;
		DWORD              root = 0;
		int64_t            look = 0, retry = 0, left_at = 0, opened = 0;
		bool               before = false; // the capture comes before the volume: nothing to undo
		volume.Back();                     // (a game that ended badly)
		while (!g_stop) {
			const bool speaker = g_source == kSpeaker;
			const bool takes   = g_on && !g_direct && (speaker || g_heard);
			if (!g_on) {
				capture.Close();
				volume.Back();
				Rest(200);
				continue;
			}
			if (const int64_t now = NowMs(); now >= look || takes != (left_at == 0)) {
				look = now + 1000;
				if (speaker) {
					root = g_soloist;
					ids  = Sessions::Processes(L"soloist.exe", nullptr);
				} else {
					ids = Sessions::Processes(L"Spotify.exe", &root);
				}
			}
			// Spotify gets its volume back once it has stopped (or goes on by itself), not while it still plays the station's song.
			if (takes) {
				if (left_at != 0) Flush();
				left_at = 0;
				volume.Down(ids, !speaker);
			} else if (volume.low) {
				if (left_at == 0) left_at = NowMs();
				bool playing = false;
				{
					const std::scoped_lock lock(g_track_lock);
					playing = g_track.playing;
				}
				if ((!playing && NowMs() - left_at > 400) || NowMs() - left_at > 1500) volume.Back();
			} else {
				left_at = 1;
			}
			if (root == 0) {
				capture.Close();
				Rest(takes ? 100 : 300);
				continue;
			}
			if (capture.process != root) {
				if (NowMs() < retry) {
					Rest(50);
					continue;
				}
				if (const HRESULT hr = capture.Open(root); FAILED(hr)) {
					Log("Spotify FM: the sound of process %lu cannot be taken: %#lx", root, static_cast<unsigned long>(hr));
					Say("Windows does not give Spotify's sound (Windows 10 2004 or newer)");
					retry = NowMs() + 5000;
					continue;
				}
				opened = NowMs();
				Log("Spotify FM: taking the sound of process %lu", root);
			}
			const bool ready = takes && volume.Settled();
			const bool ok    = capture.Read([&](const float* data, UINT32 n) {
				if (!takes) return;
				if (data == nullptr || !ready) {
					if (n * 2 > quiet.size()) quiet.resize(static_cast<size_t>(n) * 2);
					Push(quiet.data(), n, 1.0f);
					return;
				}
				float peak = 0.0f;
				for (UINT32 i = 0; i < n * 2; i++) peak = std::max(peak, std::fabs(data[i]));
				if (!before && peak > kLow * 4.0f) { // louder than anything can be after a volume of 0.001
					before = true;
					Log("Spotify FM: this Windows gives the sound before the volume (peak %.3f)", static_cast<double>(peak));
				}
				Push(data, n, before ? 1.0f : 1.0f / kLow);
			});
			if (!ok) {
				capture.Close(); // the headphones came out, another output was chosen...
				retry = NowMs() + (NowMs() - opened < 3000 ? 2000 : 100);
			}
		}
		volume.Back();
	}
	CoUninitialize();
}

// ---- the speaker: Soloist while the game runs, and what it tells

std::wstring SpeakerNow() {
	const std::scoped_lock lock(g_name_lock);
	std::wstring           out(g_name.size() + 1, 0);
	out.resize(static_cast<size_t>(std::max(MultiByteToWideChar(CP_UTF8, 0, g_name.data(), static_cast<int>(g_name.size()), out.data(), static_cast<int>(out.size())), 0)));
	std::erase_if(out, [](wchar_t c) { return c == L'"' || c == L'\\' || c < 32; }); // (it goes between quotes)
	return out.empty() ? L"GTA VI" : out;
}

void Update() { // speaker.cmd gets the newest one: each build works for 90 days
	static int64_t next = 0;
	if (NowMs() < next) return;
	next = NowMs() + 600000;
	Log("Spotify FM: getting a newer Soloist");
	Output(L"cmd.exe /c \"\"" + (g_folder / "speaker.cmd").wstring() + L"\" update\"", 180000);
}

int SoloistAge() { // of its build, in days
	const std::string text = Output(Soloist() + L" --version", 5000);
	const auto        at   = text.find(" build ");
	const int64_t     then = at == std::string::npos ? 0 : std::strtoll(text.c_str() + at + 7, nullptr, 10);
	const int64_t     now  = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	return then <= 0 ? 0 : static_cast<int>((now - then) / 86400);
}

void SpeakerThread() {
	bool aged = false;
	while (!g_stop) {
		if (!g_on || g_source != kSpeaker) {
			Rest(300);
			continue;
		}
		if (!SpeakerReady()) {
			Say("The speaker is not set up yet: run speaker.cmd, in the folder mods\\SpotifyFM");
			Rest(2000);
			continue;
		}
		if (!std::exchange(aged, true) && SoloistAge() > 60) Update();
		Program player, trace;
		if (!player.Run(Soloist() + L" -n \"" + SpeakerNow() + L"\"" + DataDir() + L" --cache-dir \"" + SpeakerFolder() + L"\\cache\" --cache-size 1024 --ws 127.0.0.1:0 --initial-volume 100")) {
			Say("Soloist does not start");
			Rest(5000);
			continue;
		}
		Say("");
		g_soloist = player.id;
		Log("Spotify FM: the speaker is on");
		std::string said, events;
		int64_t     trace_at = NowMs() + 2000;
		DWORD       code = 0;
		while (!g_stop && g_on && g_source == kSpeaker && !player.Ended(&code)) {
			player.Read(&said);
			if (said.size() > 8192) said.erase(0, said.size() - 2048);
			if (trace.process == nullptr) {
				if (NowMs() >= trace_at) trace.Run(Soloist() + L" ctl trace" + DataDir());
			} else if (!trace.Read(&events)) {
				trace.Close();
				trace_at         = NowMs() + 2000;
				g_speaker_active = false;
				const std::scoped_lock lock(g_track_lock);
				g_track = {};
			}
			for (size_t end = 0; (end = events.find('\n')) != std::string::npos; events.erase(0, end + 1)) SpeakerLine(events.substr(0, end));
			Sleep(20);
		}
		g_soloist        = 0;
		g_speaker_active = false;
		if (trace.process != nullptr) TerminateProcess(trace.process, 0);
		if (WaitForSingleObject(player.process, 0) != WAIT_OBJECT_0) {
			TerminateProcess(player.process, 0);
		} else {
			while (!said.empty() && (said.back() == '\n' || said.back() == '\r')) said.pop_back();
			Log("Spotify FM: Soloist ended (%lu): %s", code, said.substr(said.size() > 200 ? said.size() - 200 : 0).c_str());
			if (code == 10) Update();
			Rest(3000);
		}
		const std::scoped_lock lock(g_track_lock);
		g_track = {};
	}
}

// The speaker's covers come as addresses.
void CoverThread() {
	std::string last;
	int64_t     retry = 0;
	while (!g_stop) {
		Rest(400);
		if (!g_on || g_source != kSpeaker) {
			last.clear();
			continue;
		}
		Track t;
		{
			const std::scoped_lock lock(g_track_lock);
			t = g_track;
		}
		const std::string url = CoverUrl(t.cover);
		if (url == last || NowMs() < retry) continue;
		if (url.empty()) {
			last.clear();
			NoCover();
			continue;
		}
		const std::string  path = url.substr(url.find("/image/"));
		std::vector<uint8_t> file;
		const HINTERNET    web  = WinHttpOpen(L"SpotifyFM", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0);
		if (web != nullptr) WinHttpSetTimeouts(web, 4000, 4000, 4000, 6000);
		const HINTERNET    host = web == nullptr ? nullptr : WinHttpConnect(web, L"i.scdn.co", INTERNET_DEFAULT_HTTPS_PORT, 0);
		const HINTERNET    ask  = host == nullptr ? nullptr : WinHttpOpenRequest(host, L"GET", std::wstring(path.begin(), path.end()).c_str(), nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE);
		DWORD              status = 0, size = sizeof(status);
		if (ask != nullptr && WinHttpSendRequest(ask, nullptr, 0, nullptr, 0, 0, 0) && WinHttpReceiveResponse(ask, nullptr) &&
		    WinHttpQueryHeaders(ask, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr) && status == 200) {
			for (DWORD there = 0; WinHttpQueryDataAvailable(ask, &there) && there != 0 && file.size() < (8u << 20u);) {
				const size_t was = file.size();
				DWORD        got = 0;
				file.resize(was + there);
				if (!WinHttpReadData(ask, file.data() + was, there, &got)) got = 0;
				file.resize(was + got);
				if (got == 0) break;
			}
		}
		for (const HINTERNET h: {ask, host, web}) {
			if (h != nullptr) WinHttpCloseHandle(h);
		}
		if (SetCover(file.data(), file.size(), url, false)) last = url;
		else retry = NowMs() + 5000;
	}
}

} // namespace

bool SpeakerReady() {
	const std::wstring at = SpeakerFolder();
	return !at.empty() && There(at + L"\\soloist.exe") && There(at + L"\\paired");
}

std::string Problem() {
	const std::scoped_lock lock(g_problem_lock);
	return g_problem;
}

void SpeakerName(const std::string& name) {
	const std::scoped_lock lock(g_name_lock);
	g_name = name;
}

void Start() {
	if (!g_threads.empty()) return;
	g_folder = Folder();
	g_stop   = false;
	g_threads.emplace_back(MediaThread);
	g_threads.emplace_back(SoundThread);
	g_threads.emplace_back(SpeakerThread);
	g_threads.emplace_back(CoverThread);
}

void Stop() {
	g_stop = true;
	for (auto& t: g_threads) t.join();
	g_threads.clear();
}

} // namespace Fm::Os

#else // the test bench on Linux: no Spotify there

namespace Fm::Os {
void        Start() {}
void        SpeakerName(const std::string&) {}
void        Stop() {}
bool        SpeakerReady() { return false; }
std::string Problem() { return {}; }
} // namespace Fm::Os

#endif
