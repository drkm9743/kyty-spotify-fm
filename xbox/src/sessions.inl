// Spotify's volume in Windows' own mixer (windows.cpp and volume.cpp).
#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <tlhelp32.h>

#include <functional>
#include <vector>

namespace Sessions {

inline const CLSID kEnumerator {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
inline const IID   kIEnumerator {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
inline const IID   kIManager2 {0x77AA99A0, 0x1BD6, 0x484F, {0x8B, 0xC7, 0x2C, 0x65, 0x4C, 0x9A, 0x9B, 0x6F}};
inline const IID   kIControl2 {0xBFB7FF88, 0x7239, 0x4FC9, {0x8F, 0xA2, 0x07, 0xC9, 0x50, 0xBE, 0x9C, 0x6D}};
inline const IID   kIVolume {0x87CE5498, 0x68D6, 0x44E5, {0x92, 0x15, 0x6D, 0xA4, 0x7E, 0xF8, 0x83, 0xD8}};

template <class T>
struct Com { // a COM pointer
	T* p = nullptr;
	Com() = default;
	Com(const Com&) = delete;
	Com& operator=(const Com&) = delete;
	~Com() { Off(); }
	void     Off() { if (p != nullptr) p->Release(); p = nullptr; }
	T**      Out() { Off(); return &p; }
	void**   Any() { return reinterpret_cast<void**>(Out()); }
	T*       operator->() const { return p; }
	explicit operator bool() const { return p != nullptr; }
};

// The processes of a program, and in ROOT the one that started the others.
inline std::vector<DWORD> Processes(const wchar_t* name, DWORD* root) {
	std::vector<DWORD> ids, parents;
	if (root != nullptr) *root = 0;
	const HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if (all == INVALID_HANDLE_VALUE) return ids;
	PROCESSENTRY32W e {};
	e.dwSize = sizeof(e);
	for (BOOL ok = Process32FirstW(all, &e); ok; ok = Process32NextW(all, &e)) {
		if (lstrcmpiW(e.szExeFile, name) != 0) continue;
		ids.push_back(e.th32ProcessID);
		parents.push_back(e.th32ParentProcessID);
	}
	CloseHandle(all);
	for (size_t i = 0; i < ids.size() && root != nullptr && *root == 0; i++) {
		bool child = false;
		for (const DWORD id: ids) child = child || (id == parents[i] && id != ids[i]);
		if (!child) *root = ids[i];
	}
	return ids;
}

// Runs WHAT with the volume of every sound session of those processes, on every output that is there. How many.
inline int ForEach(const std::vector<DWORD>& ids, const std::function<void(ISimpleAudioVolume*)>& what) {
	int found = 0;
	if (ids.empty()) return found;
	Com<IMMDeviceEnumerator> devices;
	Com<IMMDeviceCollection> list;
	UINT                     n = 0;
	if (FAILED(CoCreateInstance(kEnumerator, nullptr, CLSCTX_ALL, kIEnumerator, devices.Any())) || FAILED(devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, list.Out())) ||
	    FAILED(list->GetCount(&n))) {
		return found;
	}
	for (UINT i = 0; i < n; i++) {
		Com<IMMDevice>               device;
		Com<IAudioSessionManager2>   manager;
		Com<IAudioSessionEnumerator> sessions;
		int                          m = 0;
		if (FAILED(list->Item(i, device.Out())) || FAILED(device->Activate(kIManager2, CLSCTX_ALL, nullptr, manager.Any())) || FAILED(manager->GetSessionEnumerator(sessions.Out())) ||
		    FAILED(sessions->GetCount(&m))) {
			continue;
		}
		for (int k = 0; k < m; k++) {
			Com<IAudioSessionControl>  control;
			Com<IAudioSessionControl2> more;
			Com<ISimpleAudioVolume>    volume;
			DWORD                      id = 0;
			if (FAILED(sessions->GetSession(k, control.Out())) || FAILED(control->QueryInterface(kIControl2, more.Any()))) continue;
			more->GetProcessId(&id); // (AUDCLNT_S_NO_SINGLE_PROCESS still tells the first)
			bool ours = false;
			for (const DWORD want: ids) ours = ours || want == id;
			if (!ours || FAILED(control->QueryInterface(kIVolume, volume.Any()))) continue;
			found++;
			what(volume.p);
		}
	}
	return found;
}

} // namespace Sessions
