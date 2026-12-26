// The Spotify app through Windows' media controls (windows.cpp and volume.cpp). In a namespace with Com and g_stop.
#include <winstring.h>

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

	static bool Playing(IUnknown* session) {
		Com<IUnknown> info;
		int           status = 0;
		return SUCCEEDED(Method(session, 9, info.Any())) && info && SUCCEEDED(Method(info.p, 7, &status)) && status == 4;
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

// A media key's order straight to the app's window: for a Spotify that has no session yet. False: it has no window.
inline bool Command(const std::vector<DWORD>& ids, int command) { // APPCOMMAND_MEDIA_*
	FindWindowOf f;
	f.ids = ids;
	if (!f.ids.empty()) EnumWindows(EachWindow, reinterpret_cast<LPARAM>(&f));
	return f.found != nullptr && command != 0 && PostMessageW(f.found, WM_APPCOMMAND, reinterpret_cast<WPARAM>(f.found), static_cast<LPARAM>(command) << 16) != FALSE;
}
