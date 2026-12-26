// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// Our pictures inside the game, so that the game itself draws them: Spotify's logo in place of WKTT's on the radio wheel, the
// song's cover on it while the station plays, and the icon of the phone app. The game keeps its UI's pictures in one file
// (ttdb_ui.ttpf); ViceHook gives it our bytes when it reads one of them. They are laid out in memory as on the console, so
// the encoders and the order of the blocks are those of the console version.
// A picture that is already loaded keeps its look, and those of the stations are loaded from the start on, before any mod runs.
// So ours go in a few others that nobody misses, and the station's entry in the radio's list names the one that has the logo
// or the cover of now. The game loads that one when the wheel opens and drops it when it closes.
#include "common.h"
#include "spotify_fm.h"

#include "main.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <chrono>
#include <thread>

namespace Fm::Tiles {
namespace {

struct Stored { // where the file has it, as vicerpf's "texture encode --store" tells
	uint64_t key, offset;
	uint32_t stored, size;
	bool     bc3 = false; // else BC7
};
constexpr char                  kStore[] = "ttdb_ui.ttpf";
constexpr Stored                kIcon {0x7f76bafa77b67264, 419528704, 11708, 0x4000}; // app_icon_default, 128 x 128, BC7
constexpr uint64_t              kOwn = 0x1f5a153c36033d58; // radio_wktt: what the station has without us
constexpr std::array<Stored, 6> kTiles {{ // 256 x 256, not all in the same format; the first is for the logo, the others for the covers
    {0x7f1a80d21e7997e9, 418767104, 4127, 0x10000, true},
    {0x21b40d39e3b92149, 111503872, 5755, 0x10000, true},
    {0x366006d07a7a8069, 183541760, 8220, 0x10000, true},
    {0x223d3b5771bd8d77, 113046272, 19818, 0x10000},
    {0x101ee77c76a910bd, 53188096, 20361, 0x10000},
    {0x19b358cae275aeff, 87091200, 4019, 0x10000, true},
}};

// In the game's image: its pictures by key (each a list in order, 4,096 of them), and the loaded ones.
constexpr uint64_t kIndexReady = 0x929df18, kIndexLists = 0x929ff30, kIndexCounts = 0x929df20, kIndexPages = 0x929cf20, kLoaded = 0x9c3e108;

// ---- blocks

// BC7 mode 6 (one subset, RGBA 7.7.7.7 endpoints + p-bit, 4-bit indices): principal axis fit, both p-bit pairs tried.
void Block(const uint8_t px[16][4], uint8_t out[16]) {
	static constexpr int w4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
	float                mean[4] = {}, cov[4][4] = {}, axis[4] = {1, 1, 1, 0.5f}, lo = 1e9f, hi = -1e9f;
	for (int i = 0; i < 16; i++) {
		for (int c = 0; c < 4; c++) mean[c] += static_cast<float>(px[i][c]) / 16.0f;
	}
	for (int i = 0; i < 16; i++) {
		for (int a = 0; a < 4; a++) {
			for (int b = 0; b < 4; b++) cov[a][b] += (static_cast<float>(px[i][a]) - mean[a]) * (static_cast<float>(px[i][b]) - mean[b]);
		}
	}
	for (int it = 0; it < 8; it++) {
		float n[4] = {}, sum = 0;
		for (int a = 0; a < 4; a++) {
			for (int b = 0; b < 4; b++) n[a] += cov[a][b] * axis[b];
			sum += n[a] * n[a];
		}
		if (sum < 1e-9f) break;
		for (int a = 0; a < 4; a++) axis[a] = n[a] / std::sqrt(sum);
	}
	for (int i = 0; i < 16; i++) {
		float t = 0;
		for (int c = 0; c < 4; c++) t += (static_cast<float>(px[i][c]) - mean[c]) * axis[c];
		lo = std::min(lo, t);
		hi = std::max(hi, t);
	}
	int best = INT32_MAX;
	for (int pair = 0; pair < 4; pair++) {
		int e[2][4], q[2][4], p[2] = {pair & 1, pair >> 1}, idx[16], err = 0;
		for (int c = 0; c < 4; c++) {
			for (int k = 0; k < 2; k++) {
				const float f = std::clamp(mean[c] + axis[c] * (k == 0 ? lo : hi), 0.0f, 255.0f);
				q[k][c]       = std::clamp(static_cast<int>(std::lround((f - static_cast<float>(p[k])) / 2.0f)), 0, 127);
				e[k][c]       = q[k][c] << 1 | p[k];
			}
		}
		for (int i = 0; i < 16; i++) {
			int bd = INT32_MAX;
			for (int j = 0; j < 16; j++) {
				int d = 0;
				for (int c = 0; c < 4; c++) {
					const int t = (((64 - w4[j]) * e[0][c] + w4[j] * e[1][c] + 32) >> 6) - px[i][c];
					d += t * t;
				}
				if (d < bd) bd = d, idx[i] = j;
			}
			err += bd;
		}
		if (err >= best) continue;
		best = err;
		if ((idx[0] & 8) != 0) { // the first index has its top bit clear: swap the ends
			std::swap(q[0], q[1]);
			std::swap(p[0], p[1]);
			for (int& v: idx) v = 15 - v;
		}
		uint64_t   half[2] = {};
		int        bit     = 0;
		const auto put     = [&](int v, int n) {
            for (int b = 0; b < n; b++, bit++) half[bit >> 6] |= static_cast<uint64_t>(v >> b & 1) << (bit & 63);
		};
		put(1 << 6, 7);
		for (int c = 0; c < 4; c++) put(q[0][c], 7), put(q[1][c], 7);
		put(p[0], 1), put(p[1], 1), put(idx[0], 3);
		for (int i = 1; i < 16; i++) put(idx[i], 4);
		std::memcpy(out, half, 16);
	}
}

// BC3, opaque: the alpha is all 255, the colours are two ends (5.6.5) and two between; the ends are the farthest along the main axis.
void Block3(const uint8_t px[16][4], uint8_t out[16]) {
	float mean[3] = {}, cov[3][3] = {}, axis[3] = {1, 1, 1}, lo = 1e9f, hi = -1e9f;
	for (int i = 0; i < 16; i++) {
		for (int c = 0; c < 3; c++) mean[c] += static_cast<float>(px[i][c]) / 16.0f;
	}
	for (int i = 0; i < 16; i++) {
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) cov[a][b] += (static_cast<float>(px[i][a]) - mean[a]) * (static_cast<float>(px[i][b]) - mean[b]);
		}
	}
	for (int it = 0; it < 8; it++) {
		float n[3] = {}, sum = 0;
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) n[a] += cov[a][b] * axis[b];
			sum += n[a] * n[a];
		}
		if (sum < 1e-9f) break;
		for (int a = 0; a < 3; a++) axis[a] = n[a] / std::sqrt(sum);
	}
	for (int i = 0; i < 16; i++) {
		float t = 0;
		for (int c = 0; c < 3; c++) t += (static_cast<float>(px[i][c]) - mean[c]) * axis[c];
		lo = std::min(lo, t);
		hi = std::max(hi, t);
	}
	const auto end = [&](float t) {
		const auto q = [&](int c, int most) { return static_cast<int>(std::lround(std::clamp(mean[c] + axis[c] * t, 0.0f, 255.0f) * static_cast<float>(most) / 255.0f)); };
		return static_cast<uint16_t>(q(0, 31) << 11 | q(1, 63) << 5 | q(2, 31));
	};
	uint16_t e[2] = {end(hi), end(lo)};
	if (e[0] < e[1]) std::swap(e[0], e[1]);
	int color[4][3];
	for (int k = 0; k < 2; k++) {
		const int r = e[k] >> 11, g = e[k] >> 5 & 63, b = e[k] & 31;
		color[k][0] = r << 3 | r >> 2, color[k][1] = g << 2 | g >> 4, color[k][2] = b << 3 | b >> 2;
	}
	for (int c = 0; c < 3; c++) color[2][c] = (2 * color[0][c] + color[1][c]) / 3, color[3][c] = (color[0][c] + 2 * color[1][c]) / 3;
	uint32_t bits = 0;
	for (int i = 0; i < 16; i++) {
		int bd = INT32_MAX, at = 0;
		for (int j = 0; j < 4; j++) {
			int d = 0;
			for (int c = 0; c < 3; c++) d += (color[j][c] - px[i][c]) * (color[j][c] - px[i][c]);
			if (d < bd) bd = d, at = j;
		}
		bits |= static_cast<uint32_t>(at) << (i * 2);
	}
	std::memset(out, 0, 16);
	out[0] = out[1] = 255;
	std::memcpy(out + 8, e, 4);
	std::memcpy(out + 12, &bits, 4);
}

// Where the block (x, y) is in memory: tiles of 4 KB in rows; inside one, its number has the bits of x and y in turns.
size_t Place(size_t x, size_t y, size_t across) {
	const auto b = [](size_t v, int n, int to) { return (v >> n & 1u) << to; };
	return ((y >> 4u) * across + (x >> 4u)) * 4096 + 16 * (b(y, 0, 0) | b(y, 1, 1) | b(x, 0, 2) | b(x, 1, 3) | b(y, 2, 4) | b(x, 2, 5) | b(y, 3, 6) | b(x, 3, 7));
}

} // namespace

std::vector<uint8_t> Encode(const std::vector<uint32_t>& argb, int side, bool bc3) {
	const size_t         n = static_cast<size_t>(side) / 4;
	std::vector<uint8_t> out(n * n * 16);
	for (size_t y = 0; y < n; y++) {
		for (size_t x = 0; x < n; x++) {
			uint8_t px[16][4];
			for (size_t i = 0; i < 16; i++) {
				const uint32_t c = argb[(y * 4 + i / 4) * static_cast<size_t>(side) + x * 4 + i % 4];
				px[i][0]         = static_cast<uint8_t>(c >> 16u);
				px[i][1]         = static_cast<uint8_t>(c >> 8u);
				px[i][2]         = static_cast<uint8_t>(c);
				px[i][3]         = static_cast<uint8_t>(c >> 24u);
			}
			(bc3 ? Block3 : Block)(px, &out[Place(x, y, n / 16)]);
		}
	}
	return out;
}

std::vector<uint32_t> LogoTile() { // Spotify's logo as the console's station has it
	constexpr int         N = 256, D = 200;
	std::vector<uint32_t> px(static_cast<size_t>(N) * N, 0xff121212u);
	const auto&           logo = Phone::Logo(D);
	for (size_t i = 0; i < logo.size() / 4; i++) {
		uint32_t&      to = px[((N - D) / 2 + i / D) * N + (N - D) / 2 + i % D];
		const uint32_t a = logo[i * 4 + 3], b = 255 - a;
		to = 0xff000000u | ((logo[i * 4] * a + 0x12 * b) / 255) << 16u | ((logo[i * 4 + 1] * a + 0x12 * b) / 255) << 8u | (logo[i * 4 + 2] * a + 0x12 * b) / 255;
	}
	return px;
}

std::vector<uint32_t> CoverTile(const Picture& from) { // the middle of it, 256 x 256
	constexpr int         N = 256;
	std::vector<uint32_t> px(static_cast<size_t>(N) * N);
	const int             side = std::min(from.w, from.h), left = (from.w - side) / 2, top = (from.h - side) / 2;
	for (int y = 0; y < N; y++) {
		for (int x = 0; x < N; x++) {
			const int x0 = x * side / N, x1 = std::max((x + 1) * side / N, x0 + 1), y0 = y * side / N, y1 = std::max((y + 1) * side / N, y0 + 1);
			uint32_t  sum[3] = {}, n = 0;
			for (int j = y0; j < y1; j++) {
				for (int i = x0; i < x1; i++, n++) {
					for (size_t c = 0; c < 3; c++) sum[c] += from.rgb[(static_cast<size_t>(top + j) * static_cast<size_t>(from.w) + static_cast<size_t>(left + i)) * 3 + c];
				}
			}
			px[static_cast<size_t>(y) * N + static_cast<size_t>(x)] = 0xff000000u | (sum[0] / n) << 16u | (sum[1] / n) << 8u | sum[2] / n;
		}
	}
	return px;
}

namespace {

std::vector<uint32_t> IconTile() { // a disc that fills it, as the game's own app icons
	constexpr int         N = 128;
	const auto&           logo = Phone::Logo(N);
	std::vector<uint32_t> px(static_cast<size_t>(N) * N, 0x001ed760u);
	for (size_t i = 0; i < std::min(px.size(), logo.size() / 4); i++) {
		px[i] = static_cast<uint32_t>(logo[i * 4 + 3]) << 24u | static_cast<uint32_t>(logo[i * 4]) << 16u | static_cast<uint32_t>(logo[i * 4 + 1]) << 8u | logo[i * 4 + 2];
	}
	return px;
}

struct Tile {
	int      swap = 0;     // ViceHook's, 0: the game's own picture
	int      shows = -1;   // 0 the logo, else the cover's number
	bool     stale = false; // it was loaded when it got this: the game may still have the one before
	uint64_t used = 0;
};

std::thread                    g_thread;
std::atomic<bool>              g_stop {false};
std::atomic<int>               g_icon {0}, g_logo {0}; // the swaps of the two that never change
std::mutex                     g_lock; // for the two below
std::vector<uint8_t>           g_cover, g_cover3; // BC7 and BC3
int                            g_cover_is = 0;
std::array<Tile, kTiles.size()> g_tiles;
size_t                         g_now = 0; // the one the station names
uint64_t                       g_row = 0, g_turn = 0;
int64_t                        g_open_at = 0;
bool                           g_told = false;

template <class T>
T At(uint64_t address) {
	T v {};
	if (address >= 0x10000 && address < 0x7fffffffffffull) memRead(reinterpret_cast<const void*>(address), &v, sizeof(v));
	return v;
}
template <class T>
bool Put(uint64_t address, T v) { return address >= 0x10000 && address < 0x7fffffffffffull && memWrite(reinterpret_cast<void*>(address), &v, sizeof(v)) != FALSE; }

// The logo and the icon at the start, and then every new cover as the game stores it.
void Work() {
	const auto logo = Encode(LogoTile(), 256, kTiles[0].bc3), icon = Encode(IconTile(), 128, false);
	g_logo          = textureSwapAdd(kStore, kTiles[0].offset, kTiles[0].stored, kTiles[0].size, logo.data());
	g_icon          = textureSwapAdd(kStore, kIcon.offset, kIcon.stored, kIcon.size, icon.data());
	Log("Spotify FM: pictures: the wheel's %s, the phone's %s", g_logo > 0 ? "ready" : "not taken", g_icon > 0 ? "ready" : "not taken");
	for (int was = 0; !g_stop; std::this_thread::sleep_for(std::chrono::milliseconds(50))) {
		int        gen  = 0;
		const auto from = GetCover(&gen);
		if (gen == was) continue;
		was = gen;
		if (from == nullptr || from->w < 4 || from->h < 4) continue;
		const auto             tile  = CoverTile(*from);
		auto                   bytes = Encode(tile, 256, false), bytes3 = Encode(tile, 256, true);
		const std::scoped_lock lock(g_lock);
		g_cover    = std::move(bytes);
		g_cover3   = std::move(bytes3);
		g_cover_is = gen;
	}
}

} // namespace

bool Loaded(uint64_t image, uint64_t key) { // does the game hold that picture now?
	if (At<uint8_t>(image + kIndexReady) == 0) return false;
	const uint64_t list  = At<uint64_t>(image + kIndexLists + (key & 0xfffu) * 8);
	const uint32_t count = At<uint16_t>(image + kIndexCounts + (key & 0xfffu) * 2);
	for (uint32_t i = 0; list != 0 && i < count; i++) {
		const uint64_t v = At<uint64_t>(list + i * 8ull);
		if ((v & 0x1ffffffffffull) != key >> 23u) continue;
		const uint64_t page = At<uint64_t>(At<uint64_t>(image + kIndexPages + (v >> 41u & 0xffu) * 8));
		const uint16_t slot = page == 0 ? 0 : At<uint16_t>(page + (v >> 49u) * 8 + 6);
		return slot != 0 && At<uint64_t>(At<uint64_t>(image + kLoaded) + slot * 16ull) != 0;
	}
	return false;
}

void Start() {
	if (g_thread.joinable()) return;
	g_stop   = false;
	g_thread = std::thread(Work);
}

bool PhoneIcon() { return g_icon > 0; }
int  PhoneIconReads() { return g_icon > 0 ? textureSwapReads(g_icon) : -1; }

// The station's entry in the radio's list: hash, name, picture (24 bytes each).
void Wheel(uint64_t image, uint64_t manager, uint32_t station, bool open, int want, int64_t now) {
	const uint64_t rows  = At<uint64_t>(manager + 8);
	const uint32_t count = At<uint16_t>(manager + 0x10);
	if (g_row == 0 || g_row < rows || g_row >= rows + count * 24ull || At<uint32_t>(g_row) != station) {
		g_row = 0;
		for (uint32_t i = 0; rows != 0 && i < count && g_row == 0; i++) {
			if (At<uint32_t>(rows + i * 24ull) == station) g_row = rows + i * 24ull;
		}
		if (g_row == 0) return;
	}
	g_tiles[0].swap  = g_logo;
	g_tiles[0].shows = g_logo > 0 ? 0 : -1;
	if (open) { // it keeps the pictures it has: the next time it opens
		if (g_open_at == 0) g_open_at = now;
		if (!g_told && now - g_open_at > 1500 && g_tiles[g_now].swap > 0) {
			g_told = true;
			Log("Spotify FM: pictures: the game read the wheel's %d times", textureSwapReads(g_tiles[g_now].swap));
		}
		return;
	}
	g_open_at = 0;
	size_t to = 0;
	if (want != 0) {
		to = kTiles.size();
		for (size_t i = 1; i < kTiles.size(); i++) {
			if (g_tiles[i].swap > 0 && g_tiles[i].shows == want) to = i;
		}
		if (to == kTiles.size()) {
			const std::scoped_lock lock(g_lock);
			if (g_cover_is != want) return; // (a moment more)
			bool free = false; // the first that is not loaded; if all are, the one not used for longest
			for (size_t i = 1; i < kTiles.size(); i++) {
				if (i == g_now) continue;
				const bool is = !Loaded(image, kTiles[i].key);
				if (to == kTiles.size() || (is && !free) || (!is && !free && g_tiles[i].used < g_tiles[to].used)) to = i, free = is;
			}
			Tile& t = g_tiles[to];
			if (t.swap > 0) textureSwapRemove(t.swap);
			t       = {};
			t.swap  = textureSwapAdd(kStore, kTiles[to].offset, kTiles[to].stored, kTiles[to].size, (kTiles[to].bc3 ? g_cover3 : g_cover).data());
			t.shows = t.swap > 0 ? want : -1;
			t.stale = !free;
			if (t.swap <= 0) return;
		}
	}
	if (to == 0 && g_logo <= 0) return;
	if (At<uint64_t>(g_row + 8) == kTiles[to].key && g_now == to) return;
	if (!Put(g_row + 8, kTiles[to].key)) return;
	g_now             = to;
	g_tiles[to].used  = ++g_turn;
	if (to != 0) g_told = false;
	Put<uint8_t>(manager + 0x978, 1); // the list changed
	for (size_t i = 1; i < kTiles.size(); i++) { // the others are the game's again
		if (i == to || g_tiles[i].swap <= 0) continue;
		textureSwapRemove(g_tiles[i].swap);
		g_tiles[i].swap  = 0;
		g_tiles[i].shows = -1;
	}
}

bool Shown(int want, int64_t now) {
	const Tile& t = g_tiles[g_now];
	if (t.swap <= 0 || t.shows != want) return false;
	return textureSwapReads(t.swap) > 0 || (!t.stale && now - g_open_at < 1500); // (a moment to read it, as the wheel opens)
}

void Leave(uint32_t station) { // the station's own picture again
	if (g_row != 0 && At<uint32_t>(g_row) == station) Put(g_row + 8, kOwn);
	g_row = 0;
	g_now = 0;
}

void Stop() {
	g_stop = true;
	if (g_thread.joinable()) g_thread.join();
	g_tiles[0].swap = 0;
	for (Tile& t: g_tiles) {
		if (t.swap > 0) textureSwapRemove(t.swap);
		t = {};
	}
	if (const int id = g_logo.exchange(0); id > 0) textureSwapRemove(id);
	if (const int id = g_icon.exchange(0); id > 0) textureSwapRemove(id);
}

} // namespace Fm::Tiles
