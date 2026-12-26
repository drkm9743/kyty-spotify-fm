// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// volume.exe GAME_PID FILE: while the station plays, Spotify is turned down to nothing in Windows' mixer, because the game
// plays its music. If the game closes or crashes then, this gives Spotify the volume that is written in FILE. That is all
// it does; it ends with the game.
#include "sessions.inl"

#include <shellapi.h>
#include <stdlib.h>

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
	int       n    = 0;
	LPWSTR*   argv = CommandLineToArgvW(GetCommandLineW(), &n);
	if (argv == nullptr || n != 3) return 1;
	const HANDLE only = CreateMutexW(nullptr, TRUE, L"SpotifyFMVolume");
	if (only == nullptr || GetLastError() == ERROR_ALREADY_EXISTS) return 0;
	if (const HANDLE game = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(_wtoi(argv[1]))); game != nullptr) {
		WaitForSingleObject(game, INFINITE);
		CloseHandle(game);
	}
	if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 1;
	for (int tries = 0; tries < 28800; tries++, Sleep(3000)) { // (Spotify closed meanwhile: Windows keeps its volume, so wait for it, a day at most)
		const HANDLE f = CreateFileW(argv[2], GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (f == INVALID_HANDLE_VALUE) return 0; // the menu did it already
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
	}
	return 0;
}
