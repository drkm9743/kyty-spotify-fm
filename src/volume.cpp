// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// volume.exe GAME_PID FILE: while the game is open, Spotify is turned down to nothing in Windows' mixer, because it is heard
// through the game's radios. When the game closes or crashes, this pauses Spotify, and only once it is quiet gives it the
// volume that is written in FILE. That is all it does; it ends with the game.
#include "sessions.inl"

#include <shellapi.h>
#include <stdlib.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iterator>
#include <string>

namespace {

using Sessions::Com;
std::atomic<bool> g_stop {false};

#include "media.inl"

bool Exists(const wchar_t* file) { return GetFileAttributesW(file) != INVALID_FILE_ATTRIBUTES; }

// Paused, or not playing anyway. Up to ten seconds: better a while in silence than all of it at once.
void Pause() {
	Media media;
	const ULONGLONG end = GetTickCount64() + 10000;
	for (int tries = 0; GetTickCount64() < end; tries++, Sleep(300)) {
		const auto ids = Sessions::Processes(L"Spotify.exe", nullptr);
		if (ids.empty()) return;
		Com<IUnknown> session;
		if (!media.Session(&session)) {
			Command(ids, 47); // APPCOMMAND_MEDIA_PAUSE
			Sleep(700);
			return;
		}
		if (!Media::Playing(session.p)) return;
		media.Order(session.p, 11);
		if (tries > 0) Command(ids, 47); // (it did not take the first)
		for (int ms = 0; ms < 1000 && Media::Playing(session.p); ms += 20) Sleep(20);
		if (Media::Playing(session.p)) continue;
		Sleep(400); // (it fades out)
		return;
	}
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
	int     n    = 0;
	LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &n);
	if (argv == nullptr || n != 3) return 1;
	const HANDLE plays = CreateEventW(nullptr, TRUE, FALSE, L"SpotifyFMPlays"); // the mod sets it while Spotify is turned down; it outlives the game here
	const HANDLE leave = CreateEventW(nullptr, FALSE, FALSE, L"SpotifyFMVolumeLeave");
	const HANDLE only  = CreateMutexW(nullptr, FALSE, L"SpotifyFMVolume");
	const HANDLE game  = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(_wtoi(argv[1])));
	if (plays == nullptr || leave == nullptr || only == nullptr) return 1;
	if (WaitForSingleObject(only, 0) == WAIT_TIMEOUT) { // one of an earlier game still waits for Spotify: this one goes on for it
		SetEvent(leave);
		if (WaitForSingleObject(only, 15000) == WAIT_TIMEOUT) return 0;
	}
	ResetEvent(leave);
	if (game != nullptr) {
		WaitForSingleObject(game, INFINITE);
		CloseHandle(game);
	}
	if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
	if (WaitForSingleObject(plays, 0) == WAIT_OBJECT_0 || Exists(argv[2])) Pause();
	ResetEvent(plays);
	// (Spotify closed meanwhile: Windows keeps its volume, so wait for it, a day at most)
	for (int tries = 0; tries < 28800; tries++) {
		const HANDLE f = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (f == INVALID_HANDLE_VALUE) return 0; // the mod did it already
		char  text[32] = {};
		DWORD got      = 0;
		ReadFile(f, text, sizeof(text) - 1, &got, nullptr);
		CloseHandle(f);
		const double was = atof(text);
		const float  to  = was > 0.01 && was <= 1.0 ? static_cast<float>(was) : 1.0f;
		if (Sessions::ForEach(Sessions::Processes(L"Spotify.exe", nullptr), [to](ISimpleAudioVolume* v) { v->SetMasterVolume(to, nullptr); }) > 0) {
			DeleteFileW(argv[2]);
			return 0;
		}
		if (WaitForSingleObject(leave, 3000) == WAIT_OBJECT_0) return 0;
	}
	return 0;
}
