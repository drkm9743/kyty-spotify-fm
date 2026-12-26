// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// The station on the game's radio, in the place of WKTT (the talk radio) as in the console version: its name, its picture on the
// wheel (tiles.cpp) and what it plays are Spotify's. The game plays it like any other (the car's speakers, the fades, the
// radio's volume); a hook on its wave players puts Spotify's music in place of its shows, and the song's name goes where
// theirs were. The addresses are those of build 1.0.2.1, checked before use.
#include "common.h"
#include "spotify_fm.h"

#include "main.h"
#include "natives.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <utility>

namespace Fm {
namespace {

constexpr uint32_t kHost = 0x8aa15692; // the station, radio_wktt: its hash, and the label of its name
// The labels of its two shows, for the lines under its name on the wheel: the artist's and the title's.
struct Lines {
	uint32_t artist, title;
};
constexpr std::array<Lines, 2> kLines {{{0x65ef30ee, 0xe43aab83}, {0x75224c64, 0x4b907935}}};

// In the game's image
constexpr uint64_t kManager = 0xab5cdf8; // -> the radio manager
constexpr uint64_t kCount   = 0x4c08390; // mov rax, [kManager]; mov eax, [rax + 0x964]; ret
constexpr uint64_t kMixer   = 0xa923120; // -> +0x28: the sound buffers, 256 floats each
constexpr uint64_t kPlayer  = 0x34eb0;   // a wave player's GenerateFrame
constexpr std::array<uint8_t, 27> kPlayerCode = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x78, 0x01, 0x00, 0x00, 0x48, 0x8d, 0xac, 0x24, 0x80, 0x00, 0x00, 0x00};
constexpr uint64_t kTitle   = 0x4c0bbd0; // (radio) -> the label of the title it plays, 0: none
constexpr uint64_t kArtist  = 0x4c0bd00; // and of the artist
constexpr std::array<uint8_t, 27> kLineCode = {0x56, 0x48, 0x83, 0xec, 0x50, 0x48, 0x8b, 0x01, 0x48, 0x8b, 0x49, 0x08, 0x48, 0x89, 0x44, 0x24, 0x28, 0x48, 0x89, 0x4c, 0x24, 0x30, 0x48, 0x85, 0xc0, 0x74, 0x74};
constexpr uint64_t kRadioOf = 0x4fd4560; // (the manager) -> the radio the player has: the car's, the headphones', the one at home
constexpr std::array<uint8_t, 14> kRadioCode = {0x56, 0x48, 0x83, 0xec, 0x20, 0x48, 0x89, 0xce, 0x8b, 0x89, 0xa0, 0x0f, 0x00, 0x00};
// The manager: stations +0x40, how many +0x840, on the wheel +0x964, the list changed +0x978, those who follow the wheel +0xd70
// (+0x14 how many, +0x18 their addresses). A station: sound id +8, its data +0x360. The data: hash +8. A wave player: its
// buffers +8, sound id +0x34, channels +0x78. A radio: its station +0x1c0 (kept while it is off), on +0x200 (1; 2: off),
// which the game copies to +0x3d7 (0x24323a8). (+0x3d8 is something else: it can be 0 with the radio on.)
constexpr uint64_t kStations = 0x40, kStationCount = 0x840, kFollowers = 0xd70, kSoundId = 8, kData = 0x360;

uint64_t          g_image = 0;
int               g_hook = 0;
bool              g_refused = false; // not this build
bool              g_radio_known = false;
std::atomic<int>  g_sound {-1};      // the station's sound id
std::atomic<uint32_t> g_ours {0}, g_all {0}; // blocks made for it, and by any wave player
std::atomic<int>  g_channels {0};    // of its wave
std::atomic<bool> g_mine {false};    // the player's radio is on, and on it
std::atomic<uint32_t> g_song {0};    // counts the songs; 0: none

bool Read(uint64_t address, void* out, size_t size) { return address >= 0x10000 && address < 0x7fffffffffffull && memRead(reinterpret_cast<const void*>(address), out, size) != FALSE; }

template <class T>
T At(uint64_t address) {
	T v {};
	Read(address, &v, sizeof(v));
	return v;
}
template <class T>
void Put(uint64_t address, T v) {
	if (address >= 0x10000 && address < 0x7fffffffffffull) memWrite(reinterpret_cast<void*>(address), &v, sizeof(v));
}

// ---- on the game's audio thread: no locks, no memory, no log

using Generate = uint64_t(__attribute__((ms_abi))*)(uint64_t, uint64_t, uint64_t, uint64_t);
Generate             g_generate = nullptr;
std::atomic<uint64_t> g_owner {0};
std::atomic<int64_t>  g_owner_at {0}; // ns

uint64_t __attribute__((ms_abi)) GenerateHook(uint64_t self, uint64_t a, uint64_t b, uint64_t c) {
	const uint64_t r = g_generate(self, a, b, c);
	g_all.fetch_add(1, std::memory_order_relaxed);
	const int sound = g_sound.load(std::memory_order_relaxed);
	if (sound < 0 || self == 0 || *reinterpret_cast<const volatile uint16_t*>(self + 0x34) != sound) return r;
	const uint64_t mixer = *reinterpret_cast<const volatile uint64_t*>(g_image + kMixer);
	const uint64_t pool  = mixer == 0 ? 0 : *reinterpret_cast<const volatile uint64_t*>(mixer + 0x28);
	const auto     n     = *reinterpret_cast<const volatile uint16_t*>(self + 0x78);
	if (pool == 0 || n == 0 || n > 16) return r;
	g_ours.fetch_add(1, std::memory_order_relaxed);
	g_channels.store(n, std::memory_order_relaxed);
	// One wave player of the station plays the music; the others are silent (copies would add up). Another one takes over
	// after 20 ms without a call.
	float          block[2][256];
	bool           have = false;
	const int64_t  now = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
	const uint64_t owner = g_owner.load(std::memory_order_relaxed);
	if (owner == self || now - g_owner_at.load(std::memory_order_relaxed) > 20000000) {
		g_owner.store(self, std::memory_order_relaxed);
		g_owner_at.store(now, std::memory_order_relaxed);
		have = PopBlock(block);
	}
	for (uint16_t i = 0; i < n; i++) {
		const auto id = *reinterpret_cast<const volatile uint16_t*>(self + 8 + i * 2u);
		if (id == 0xffff) continue;
		auto* out = reinterpret_cast<float*>(pool + (static_cast<uint64_t>(id) << 10u));
		if (!have) {
			std::memset(out, 0, 0x400);
		} else if (n == 2) {
			std::memcpy(out, block[i], 0x400);
		} else {
			for (int k = 0; k < 256; k++) out[k] = 0.5f * (block[0][k] + block[1][k]);
		}
	}
	return r;
}

// ---- the song's name, for whoever asks the game what a radio plays (its wheel does)

using LineOf = uint32_t(__attribute__((ms_abi))*)(uint64_t, uint64_t, uint64_t, uint64_t);
LineOf g_title = nullptr, g_artist = nullptr;

// The game writes the lines again only when their labels are new to it: two songs in a row have different ones.
uint32_t Line(uint32_t given, bool artist) {
	if (!g_on) return given;
	const bool ours = std::any_of(kLines.begin(), kLines.end(), [given](const Lines& l) { return given == l.artist || given == l.title; });
	if (!ours && (given != 0 || !g_mine)) return given; // (0: WKTT's own ads have no lines)
	const uint32_t song = g_song;
	if (song == 0) return 0;
	const Lines& l = kLines[song & 1u];
	return artist ? l.artist : l.title;
}
uint32_t __attribute__((ms_abi)) TitleHook(uint64_t radio, uint64_t b, uint64_t c, uint64_t d) { return Line(g_title(radio, b, c, d), false); }
uint32_t __attribute__((ms_abi)) ArtistHook(uint64_t radio, uint64_t b, uint64_t c, uint64_t d) { return Line(g_artist(radio, b, c, d), true); }

int Hook(uint64_t at, void* to, void** was, const uint8_t* code, size_t size) {
	return hookInstall(static_cast<HMODULE>(Module()), reinterpret_cast<void*>(g_image + at), to, was, code, static_cast<int>(size));
}

bool Install() {
	if (g_hook > 0) return true;
	if (g_refused) return false;
	g_image = reinterpret_cast<uint64_t>(getGameImage(nullptr));
	std::array<uint8_t, 14> code {};
	const uint64_t          to = kCount + 7 + static_cast<uint64_t>(static_cast<int64_t>(At<int32_t>(g_image + kCount + 3)));
	const bool there = Read(g_image + kCount, code.data(), code.size()) && code[0] == 0x48 && code[1] == 0x8b && code[2] == 0x05 && to == kManager && code[7] == 0x8b && code[8] == 0x80 &&
	                   code[9] == 0x64 && code[10] == 0x09 && code[13] == 0xc3;
	if (there) {
		g_hook = Hook(kPlayer, reinterpret_cast<void*>(&GenerateHook), reinterpret_cast<void**>(&g_generate), kPlayerCode.data(), kPlayerCode.size());
	}
	g_refused = g_hook <= 0;
	if (g_refused) Log("Spotify FM: the radio of this version of the game is not known (%s)", there ? "its sound" : "its list");
	if (!g_refused) {
		const int title  = Hook(kTitle, reinterpret_cast<void*>(&TitleHook), reinterpret_cast<void**>(&g_title), kLineCode.data(), kLineCode.size());
		const int artist = Hook(kArtist, reinterpret_cast<void*>(&ArtistHook), reinterpret_cast<void**>(&g_artist), kLineCode.data(), kLineCode.size());
		if (title <= 0 || artist <= 0) Log("Spotify FM: the song's name cannot be shown on the wheel in this version of the game");
		std::array<uint8_t, kRadioCode.size()> radio {};
		g_radio_known = Read(g_image + kRadioOf, radio.data(), radio.size()) && radio == kRadioCode;
		if (!g_radio_known) Log("Spotify FM: whether the radio is on is not known in this version of the game");
	}
	return !g_refused;
}

// ---- the station

struct Station {
	uint64_t manager = 0, station = 0;
	int      place = -1; // in the manager's list
};
Station     g_station;
std::string g_said_name, g_said_title, g_said_artist;
bool        g_labels = false;

uint64_t Manager() { return At<uint64_t>(g_image + kManager); }
bool     There() { return g_station.station != 0 && Manager() == g_station.manager && At<uint64_t>(g_station.manager + kStations + 8 * static_cast<uint64_t>(g_station.place)) == g_station.station; }

// Finds the station. Every second: a load makes the radio anew.
void Attach() {
	Station& s = g_station;
	if (There()) {
		const int sound = At<uint16_t>(s.station + kSoundId);
		g_sound         = sound == 0 || sound == 0xffff ? -1 : sound; // (0xffff: what every wave player that is not a station's has)
		return;
	}
	s       = {};
	g_sound = -1;
	const uint64_t manager = Manager();
	if (manager == 0) return;
	const uint32_t count = At<uint32_t>(manager + kStationCount);
	for (uint32_t i = 0; i < count && i < 256; i++) {
		const uint64_t station = At<uint64_t>(manager + kStations + 8 * static_cast<uint64_t>(i));
		const uint64_t data    = station == 0 ? 0 : At<uint64_t>(station + kData);
		if (data == 0 || At<uint32_t>(data + 8) != kHost) continue;
		const int sound = At<uint16_t>(station + kSoundId);
		if (sound == 0 || sound == 0xffff) return; // still loading
		s       = {manager, station, static_cast<int>(i)};
		g_sound = sound;
		Log("Spotify FM: the station is there (%u of %u, sound %d)", i, count, sound);
		return;
	}
	static uint64_t told = 0;
	if (count != 0 && std::exchange(told, manager) != manager) Log("Spotify FM: WKTT is not among the %u stations of this game", count);
}

void Detach() {
	g_sound = -1;
	g_mine  = false;
	g_song  = 0;
	if (There()) Tiles::Leave(kHost);
	g_station = {};
	if (std::exchange(g_labels, false)) {
		textLabelClear(kHost);
		for (const Lines& l: kLines) textLabelClear(l.artist), textLabelClear(l.title);
	}
	g_said_title.clear();
	g_said_artist.clear();
}

// The station's name and the lines under it.
void Texts() {
	Track       t;
	const bool  any    = ReadTrack(&t);
	std::string title  = any ? WheelField(t.title, 120) : "";
	std::string artist = any ? GameUpper(WheelField(t.artist, 300)) : ""; // (the game writes them so)
	if (const std::string name = WheelField(Set().name, 40); !g_labels || name != g_said_name) {
		g_labels    = true;
		g_said_name = name;
		if (!textLabelSet(kHost, name.c_str())) Log("Spotify FM: ViceHook does not change the game's texts here");
	}
	if (title == g_said_title && artist == g_said_artist) return;
	g_said_title  = title;
	g_said_artist = artist;
	if (title.empty() && artist.empty()) {
		g_song = 0;
		return;
	}
	for (const Lines& l: kLines) {
		textLabelSet(l.title, title.empty() ? " " : title.c_str());
		textLabelSet(l.artist, artist.empty() ? " " : artist.c_str());
	}
	static uint32_t songs = 0;
	g_song = ++songs == 0 ? ++songs : songs;
	Log("Spotify FM: now \"%s\" / \"%s\"", title.c_str(), artist.c_str());
}

// The player's radio: the station it is set to (its place in the list, -1: none), and whether it is on. The game keeps the
// station while the radio is off.
struct Radio {
	int  place = -1;
	bool on    = false;
};
Radio PlayerRadio() {
	Radio     r;
	const int now = AUDIO::GET_PLAYER_RADIO_STATION_INDEX() & 0xff;
	r.place       = now == 0xff ? -1 : now;
	const uint64_t manager = Manager();
	if (r.place < 0 || manager == 0) return r;
	if (!g_radio_known) {
		r.on = true;
		return r;
	}
	using Of             = uint64_t(__attribute__((ms_abi))*)(uint64_t);
	const uint64_t radio = reinterpret_cast<Of>(g_image + kRadioOf)(manager);
	r.on                 = radio != 0 && At<uint32_t>(radio + 0x200) == 1 && At<uint8_t>(radio + 0x3d7) == 1;
	return r;
}

struct Watch {
	int64_t  next = 0, second = 0, retune = 0, blocks_at = 0, levels = 0;
	uint32_t ours = 0, ours_second = 0, all_second = 0;
	int      quiet = 0;
	bool     tried = false, wants = false;
	int      same = 0;       // how long it wants something else than it does
	int64_t  wheel_at = 0;   // when the wheel was last open
	bool     wheel = false, here = false; // it is open; the player's radio is set to the station
};
Watch g_watch;

// Is the radio wheel open? Its script follows the manager while it is.
bool WheelOpen() {
	const uint64_t manager = g_station.manager;
	if (!There()) return false;
	const uint32_t n    = At<uint32_t>(manager + kFollowers + 0x14);
	const uint64_t list = At<uint64_t>(manager + kFollowers + 0x18);
	if (n == 0 || n > 64 || list == 0) return false;
	static std::array<uint64_t, 8> seen {};
	bool open = false;
	for (uint32_t i = 0; i < n; i++) {
		const uint64_t one = At<uint64_t>(list + 8 * static_cast<uint64_t>(i));
		if (one == 0) continue;
		const int32_t  kind = At<int32_t>(one + 8);
		const uint64_t key  = At<uint64_t>(one) - g_image + (static_cast<uint64_t>(static_cast<uint32_t>(kind)) << 32u);
		if (std::find(seen.begin(), seen.end(), key) == seen.end()) { // (to know them, if the cover does not come up)
			if (const auto free = std::find(seen.begin(), seen.end(), 0); free != seen.end()) {
				*free = key;
				Log("Spotify FM: the radio is followed by %#llx, kind %d", static_cast<unsigned long long>(key & 0xffffffffu), kind);
			}
		}
		open = open || kind == 1;
	}
	return open;
}

// Which picture the wheel should have: the cover's number while the station plays a song, 0 (Spotify's logo) else.
int WantedPicture() {
	Track t;
	int   gen = 0;
	return Set().cover && g_heard && ReadTrack(&t) && t.playing && GetCover(&gen) != nullptr ? gen : 0;
}

int  g_cover_texture = -1, g_logo_texture = -1, g_cover_of = 0;

int Texture(int want) { // the same pictures, to paint
	if (want == 0) {
		if (g_logo_texture < 0) g_logo_texture = createTextureFromPixels(Tiles::LogoTile().data(), 256, 256);
		return g_logo_texture;
	}
	if (want != g_cover_of) {
		int        gen  = 0;
		const auto from = GetCover(&gen);
		if (from == nullptr) return Texture(0);
		const auto px = Tiles::CoverTile(*from);
		if (g_cover_texture < 0) g_cover_texture = createTextureFromPixels(px.data(), 256, 256);
		else setTexturePixels(g_cover_texture, px.data(), 256, 256);
		g_cover_of = gen;
	}
	return g_cover_texture;
}

} // namespace

// The game draws the station's picture itself (tiles.cpp). Only while the wheel is open on the station with an older one (the
// song changed under it, or the station was only now chosen), the one of now is painted over it until the wheel closes.
void DrawWheel(float width, float height) {
	static float seen = 0.0f; // fades with the wheel
	static int   what = 0;
	if (!g_on || width <= 0 || height <= 0) return;
	const bool open = g_watch.wheel && WheelOpen();
	const bool here = open && g_watch.here;
	if (here) what = WantedPicture();
	const bool shows = here && !Tiles::Shown(what, NowMs());
	seen             = std::clamp(seen + (shows ? 0.12f : -0.25f), 0.0f, 1.0f);
	if (seen <= 0.0f) return;
	// The chosen station is in the middle, at the top: its picture is a tenth of the height, 1/30 below the edge
	const float side = height * 0.1f;
	drawImage(Texture(what), 0.5f - side / width / 2, 1.0f / 30.0f, side / width, 0.1f, seen);
}

void RadioFrame(int64_t now) {
	Watch& w = g_watch;
	if (!g_on) return;
	if (now < w.next) return;
	w.next = now + 100;
	// Is the station heard? Its wave player makes blocks (the car's radio, the one at home, somebody else's).
	const uint32_t ours = g_ours;
	if (ours != w.ours) {
		w.ours      = ours;
		w.blocks_at = now;
	}
	const bool  sounds = w.blocks_at != 0 && now - w.blocks_at < 600;
	const Radio radio  = PlayerRadio();
	w.here             = There() && radio.place == g_station.place;
	const bool mine    = w.here && radio.on;
	g_mine             = mine;
	w.wheel            = WheelOpen();
	if (w.wheel) w.wheel_at = now;
	// It plays when the player's radio is on and on the station; the engine may be off, as with the game's own. On foot also one that was just set to it with the wheel (at home),
	// for as long as it sounds. Not because a car that passes or a shop has it on.
	const bool foot  = PED::IS_PED_IN_ANY_VEHICLE(PLAYER::PLAYER_PED_ID(), FALSE, FALSE, FALSE) == FALSE;
	const bool home  = foot && sounds && (w.wants || (w.wheel_at != 0 && now - w.wheel_at < 5000));
	const bool turns = w.wants && w.wheel && w.here; // (the game may hush it while the wheel is open)
	const bool wants = (mine && sounds) || home || turns;
	w.same           = wants == w.wants ? 0 : w.same + 1;
	if (w.same >= (wants ? 4 : 2)) { // (getting in, the car's radio is on for an instant)
		w.same  = 0;
		w.wants = wants;
		g_heard = wants;
		Ask({"auto", wants ? "play" : "pause"});
		Log("Spotify FM: the station %s: Spotify %s", wants ? "is on" : "is off", wants ? "plays" : "pauses");
	}
	if (There()) Tiles::Wheel(g_image, g_station.manager, kHost, w.wheel || now - w.wheel_at < 500, WantedPicture(), now);
	if (now < w.second) return;
	w.second = now + 1000;
	Attach();
	if (g_station.station == 0) return;
	Texts();
	const uint32_t all = g_all;
	const bool     runs = all - w.all_second > 50; // the game's sound goes on (not paused, not loading)
	const bool     made = ours != w.ours_second;
	w.all_second        = all;
	w.ours_second       = ours;
	if (mine) {
		if (made || !runs) {
			w.quiet = 0;
			if (made) w.tried = false;
		} else if (++w.quiet >= 5 && now >= w.retune) {
			w.quiet  = 0;
			w.retune = now + 5000;
			if (!w.tried) { // its stream died, as after a load
				w.tried = true;
				Log("Spotify FM: the station makes no sound while the game does: tuned in again");
				radioStationTune(kHost);
			}
		}
	} else {
		w.quiet = 0;
		w.tried = false;
	}
	if (now >= w.levels) {
		w.levels     = now + 60000;
		const auto l = TakeLevels();
		if (l.blocks != 0) {
			Log("Spotify FM: a minute: %u blocks, %u without music, %.1f dB (as captured, at most %.5f), %d channels", l.blocks, l.missing, static_cast<double>(l.ours_db), static_cast<double>(l.raw_peak), g_channels.load());
		}
	}
}

bool StationOn() {
	if (!Install()) return false;
	g_on    = true;
	g_watch = {};
	Tiles::Start();
	return true;
}

void Tune() { radioStationTune(kHost); }

void StationOff() {
	if (!g_on) return;
	Ask({"auto", "pause"}); // (it gets its own volume back)
	Detach();
	Tiles::Stop();
	g_on = g_heard = false;
	g_watch = {};
}

} // namespace Fm
