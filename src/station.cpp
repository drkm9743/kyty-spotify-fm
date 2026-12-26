// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// The station on the game's radio. The console version takes the place of WKTT; here it is a station the game has but hides ("Thrillbilly Mud Club
// Radio"), shown last on the wheel as SPOTIFY: no station of the game is lost. The game plays it like any other (the car's
// speakers, the fades, the radio's volume); a hook on its wave players puts Spotify's music in place of its songs, and the
// text labels of those songs show Spotify's. The addresses are those of build 1.0.2.1, checked before use.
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

constexpr uint32_t kHost = 0xfd094486; // the station: its hash, and the label of its name
constexpr std::array<uint32_t, 18> kTitles = {0x9b0c45a6, 0xf2241fb2, 0xf588243a, 0xceb4879e, 0x82732c2a, 0x78849147, 0x634e66f2, 0xd377332b, 0x337d6d4e,
                                              0xc06d978c, 0x2019d4a7, 0xfa937b93, 0x8a0a1dee, 0x5094c646, 0x1882e3b3, 0xeb4eef41, 0xab1b1501, 0x9851c6bc};
constexpr std::array<uint32_t, 21> kArtists = {0x64cbd8f6, 0xf274a057, 0xfdb8349e, 0x9578152a, 0xe7be76d3, 0xe87f70d3, 0xdbf7d83b, 0x97bcbb3b, 0xc5691133, 0x681ae6e4, 0xe936e6ea,
                                               0x4979195d, 0xb37a708a, 0x89dfb8d7, 0xaf9191d2, 0xe54bfe66, 0x5b0574d3, 0x3ddb886e, 0xd8109827, 0x004530ec, 0x6f08f427};

// In the game's image
constexpr uint64_t kManager = 0xab5cdf8; // -> the radio manager
constexpr uint64_t kCount   = 0x4c08390; // mov rax, [kManager]; mov eax, [rax + 0x964]; ret
constexpr uint64_t kMixer   = 0xa923120; // -> +0x28: the sound buffers, 256 floats each
constexpr uint64_t kPlayer  = 0x34eb0;   // a wave player's GenerateFrame
constexpr std::array<uint8_t, 27> kPlayerCode = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xec, 0x78, 0x01, 0x00, 0x00, 0x48, 0x8d, 0xac, 0x24, 0x80, 0x00, 0x00, 0x00};
// The manager: stations +0x40, how many +0x840, on the wheel +0x964, the list changed +0x978, those who follow the wheel +0xd70
// (+0x14 how many, +0x18 their addresses). A station: sound id +8, its data +0x360. The data: flags +1 (bits 4-5: hidden),
// hash +8, order +0xc. A wave player: its buffers +8, sound id +0x34, channels +0x78.
constexpr uint64_t kStations = 0x40, kStationCount = 0x840, kChanged = 0x978, kFollowers = 0xd70, kSoundId = 8, kData = 0x360;

uint64_t          g_image = 0;
int               g_hook = 0;
bool              g_refused = false; // not this build
std::atomic<int>  g_sound {-1};      // the station's sound id
std::atomic<uint32_t> g_ours {0}, g_all {0}; // blocks made for it, and by any wave player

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

bool Install() {
	if (g_hook > 0) return true;
	if (g_refused) return false;
	g_image = reinterpret_cast<uint64_t>(getGameImage(nullptr));
	std::array<uint8_t, 14> code {};
	const uint64_t          to = kCount + 7 + static_cast<uint64_t>(static_cast<int64_t>(At<int32_t>(g_image + kCount + 3)));
	const bool there = Read(g_image + kCount, code.data(), code.size()) && code[0] == 0x48 && code[1] == 0x8b && code[2] == 0x05 && to == kManager && code[7] == 0x8b && code[8] == 0x80 &&
	                   code[9] == 0x64 && code[10] == 0x09 && code[13] == 0xc3;
	if (there) {
		g_hook = hookInstall(static_cast<HMODULE>(Module()), reinterpret_cast<void*>(g_image + kPlayer), reinterpret_cast<void*>(&GenerateHook), reinterpret_cast<void**>(&g_generate), kPlayerCode.data(),
		                     static_cast<int>(kPlayerCode.size()));
	}
	g_refused = g_hook <= 0;
	if (g_refused) Log("Spotify FM: the radio of this version of the game is not known (%s)", there ? "its sound" : "its list");
	return !g_refused;
}

// ---- the station

struct Station {
	uint64_t manager = 0, station = 0, data = 0;
	uint32_t flags = 0, order = 0; // the game's own
	uint64_t of = 0;               // the data they are of
	int      place = -1;           // in the manager's list
};
Station     g_station;
std::string g_said_name, g_said_title, g_said_artist;
bool        g_labels = false;

// Finds the station and shows it on the wheel, the last one. Every second: a load makes the radio anew.
void Attach() {
	Station&       s       = g_station;
	const uint64_t manager = At<uint64_t>(g_image + kManager);
	if (manager == 0) return;
	if (manager == s.manager && s.station != 0 && At<uint64_t>(manager + kStations + 8 * static_cast<uint64_t>(s.place)) == s.station) {
		const int sound = At<uint16_t>(s.station + kSoundId);
		g_sound         = sound == 0 || sound == 0xffff ? -1 : sound; // (0xffff: what every wave player that is not a station's has)
		if (const uint32_t f = At<uint32_t>(s.data + 1); (f & 0x30u) == 0x10u) {
			Put(s.data + 1, f & ~0x30u);
			Put<uint8_t>(manager + kChanged, 1);
		}
		return;
	}
	g_sound              = -1;
	const uint32_t count = At<uint32_t>(manager + kStationCount);
	for (uint32_t i = 0; i < count && i < 256; i++) {
		const uint64_t station = At<uint64_t>(manager + kStations + 8 * static_cast<uint64_t>(i));
		const uint64_t data    = station == 0 ? 0 : At<uint64_t>(station + kData);
		if (data == 0 || At<uint32_t>(data + 8) != kHost) continue;
		const int sound = At<uint16_t>(station + kSoundId);
		if (sound == 0 || sound == 0xffff) return; // still loading
		if (s.of != data) {
			s.of    = data;
			s.flags = At<uint32_t>(data + 1);
			s.order = At<uint32_t>(data + 0xc);
		}
		s.manager = manager;
		s.station = station;
		s.data    = data;
		s.place   = static_cast<int>(i);
		uint32_t f = At<uint32_t>(data + 1) & ~0x30u;
		if ((f & 0xcu) == 4u) f &= ~0xcu;
		Put(data + 1, f);
		Put<uint32_t>(data + 0xc, 99000);
		Put<uint8_t>(manager + kChanged, 1); // the game sorts its list again
		g_sound = sound;
		Log("Spotify FM: the station is on the wheel (%u of %u, sound %d, flags %#x -> %#x)", i, count, sound, s.flags, f);
		return;
	}
	static uint64_t told = 0;
	if (count != 0 && std::exchange(told, manager) != manager) Log("Spotify FM: the station that lends its place is not among the %u of this game", count);
}

void Detach() {
	Station& s = g_station;
	g_sound    = -1;
	if (s.manager != 0 && At<uint64_t>(g_image + kManager) == s.manager && At<uint64_t>(s.manager + kStations + 8 * static_cast<uint64_t>(s.place)) == s.station) {
		const uint32_t f = At<uint32_t>(s.data + 1);
		Put(s.data + 1, (f & ~0x3cu) | (s.flags & 0x3cu));
		if (At<uint32_t>(s.data + 0xc) == 99000) Put(s.data + 0xc, s.order);
		Put<uint8_t>(s.manager + kChanged, 1);
	}
	s = {};
	if (std::exchange(g_labels, false)) {
		textLabelClear(kHost);
		for (const uint32_t k: kTitles) textLabelClear(k);
		for (const uint32_t k: kArtists) textLabelClear(k);
	}
	g_said_title.clear();
	g_said_artist.clear();
}

// The lines under the station's name: the labels of all of its songs say Spotify's.
void Texts() {
	Track       t;
	const bool  any    = ReadTrack(&t);
	std::string title  = any ? WheelField(t.title, 120) : " ";
	std::string artist = any ? GameUpper(WheelField(t.artist, 300)) : " "; // (the game writes them so)
	if (title.empty()) title = " ";
	if (artist.empty()) artist = " ";
	if (const std::string name = WheelField(Set().name, 40); !g_labels || name != g_said_name) {
		g_labels    = true;
		g_said_name = name;
		if (!textLabelSet(kHost, name.c_str())) Log("Spotify FM: ViceHook does not change the game's texts here");
	}
	if (title != g_said_title) {
		for (const uint32_t k: kTitles) textLabelSet(k, title.c_str());
		g_said_title = title;
		Log("Spotify FM: now \"%s\" / \"%s\"", title.c_str(), artist.c_str());
	}
	if (artist != g_said_artist) {
		for (const uint32_t k: kArtists) textLabelSet(k, artist.c_str());
		g_said_artist = artist;
	}
}

// The station of the player's radio (its place in the list), -1 when it is off.
int PlayerStation() {
	const int now = AUDIO::GET_PLAYER_RADIO_STATION_INDEX() & 0xff;
	return now == 0xff ? -1 : now;
}

struct Watch {
	int64_t  next = 0, second = 0, retune = 0, blocks_at = 0, levels = 0;
	uint32_t ours = 0, ours_second = 0, all_second = 0;
	int      quiet = 0;
	bool     tried = false, wants = false;
};
Watch g_watch;

// Is the radio wheel open? Its script follows the manager while it is.
bool WheelOpen() {
	const uint64_t manager = g_station.manager;
	if (manager == 0 || At<uint64_t>(g_image + kManager) != manager) return false;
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

int g_cover_texture = -1, g_logo_texture = -1, g_cover_of = -1;

// The cover as the wheel shows it: 256 x 256.
void CoverTexture() {
	int        gen  = 0;
	const auto from = GetCover(&gen);
	if (gen == g_cover_of) return;
	g_cover_of = gen;
	if (from == nullptr) return;
	constexpr int         N = 256;
	std::vector<uint32_t> px(static_cast<size_t>(N) * N);
	const int             side = std::min(from->w, from->h);
	for (int y = 0; y < N; y++) {
		for (int x = 0; x < N; x++) {
			const int x0 = x * side / N, x1 = std::max((x + 1) * side / N, x0 + 1), y0 = y * side / N, y1 = std::max((y + 1) * side / N, y0 + 1);
			uint32_t  sum[3] = {}, n = 0;
			for (int j = y0; j < y1; j++) {
				for (int i = x0; i < x1; i++, n++) {
					for (size_t c = 0; c < 3; c++) sum[c] += from->rgb[(static_cast<size_t>(j) * static_cast<size_t>(from->w) + static_cast<size_t>(i)) * 3 + c];
				}
			}
			px[static_cast<size_t>(y) * N + static_cast<size_t>(x)] = 0xff000000u | (sum[0] / n) << 16u | (sum[1] / n) << 8u | sum[2] / n;
		}
	}
	if (g_cover_texture < 0) g_cover_texture = createTextureFromPixels(px.data(), N, N);
	else setTexturePixels(g_cover_texture, px.data(), N, N);
}

int LogoTexture() { // without a song: Spotify's logo, as the console's station had
	if (g_logo_texture >= 0) return g_logo_texture;
	constexpr int         N = 256, D = 184;
	std::vector<uint32_t> px(static_cast<size_t>(N) * N, 0xff121212u);
	const auto&           logo = Phone::Logo(D);
	for (size_t i = 0; i < logo.size() / 4; i++) {
		uint32_t&      to = px[((N - D) / 2 + i / D) * N + (N - D) / 2 + i % D];
		const uint32_t a = logo[i * 4 + 3], b = 255 - a;
		to = 0xff000000u | ((logo[i * 4] * a + 0x12 * b) / 255) << 16u | ((logo[i * 4 + 1] * a + 0x12 * b) / 255) << 8u | (logo[i * 4 + 2] * a + 0x12 * b) / 255;
	}
	return g_logo_texture = createTextureFromPixels(px.data(), N, N);
}

} // namespace

void DrawWheel(float width, float height) {
	static float seen = 0.0f; // fades with the wheel
	if (!g_on || !Set().cover || g_station.station == 0 || width <= 0 || height <= 0) return;
	const bool shows = WheelOpen() && PlayerStation() == g_station.place;
	seen             = std::clamp(seen + (shows ? 0.12f : -0.25f), 0.0f, 1.0f);
	if (seen <= 0.0f) return;
	Track     t;
	int       gen  = 0;
	const int logo = LogoTexture();
	CoverTexture();
	const int what = ReadTrack(&t) && g_cover_texture >= 0 && GetCover(&gen) != nullptr ? g_cover_texture : logo;
	// The chosen station is in the middle, at the top: its picture is a tenth of the height, 1/30 below the edge
	const float side = height * 0.1f;
	drawImage(what, 0.5f - side / width / 2, 1.0f / 30.0f, side / width, 0.1f, seen);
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
		if (g_direct.exchange(false)) Log("Spotify FM: the game plays it now");
	}
	const bool sounds = w.blocks_at != 0 && now - w.blocks_at < 600;
	const bool wants  = sounds || g_direct;
	g_heard           = wants;
	if (wants != w.wants) {
		w.wants = wants;
		Ask({"auto", wants ? "play" : "pause"});
		Log("Spotify FM: the station %s: Spotify %s", wants ? "is on" : "is off", wants ? "plays" : "pauses");
	}
	if (now < w.second) return;
	w.second = now + 1000;
	Attach();
	if (g_station.station == 0) return;
	Texts();
	const int  place = PlayerStation();
	const bool here  = place == g_station.place;
	const uint32_t all = g_all;
	const bool     runs = all - w.all_second > 50; // the game's sound goes on (not paused, not loading)
	const bool     made = ours != w.ours_second;
	w.all_second        = all;
	w.ours_second       = ours;
	if (here) {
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
			} else if (!g_direct.exchange(true)) {
				Log("Spotify FM: the game makes no sound for it: Spotify plays by itself");
			}
		}
	} else {
		w.quiet = 0;
		w.tried = false;
		if (g_direct.exchange(false)) Log("Spotify FM: the station was left");
	}
	if (now >= w.levels) {
		w.levels     = now + 60000;
		const auto l = TakeLevels();
		if (l.blocks != 0) {
			Log("Spotify FM: a minute: %u blocks, %u without music, %.1f dB (as captured, at most %.5f)", l.blocks, l.missing, static_cast<double>(l.ours_db), static_cast<double>(l.raw_peak));
		}
	}
}

bool StationOn() {
	if (!Install()) return false;
	g_on    = true;
	g_watch = {};
	return true;
}

void Tune() { radioStationTune(kHost); }

void StationOff() {
	if (!g_on) return;
	if (g_watch.wants) Ask({"auto", "pause"});
	Detach();
	g_on = g_heard = g_direct = false;
	g_watch = {};
}

} // namespace Fm
