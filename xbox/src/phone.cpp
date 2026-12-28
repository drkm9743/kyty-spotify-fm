// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// The app "Spotify Connect" on the in-game phone: the same pictures and buttons as phone.inl on the console build. There the
// game reserved a screen for it and its icon went into the game's own list; here ViceHook adds the icon (phoneAppAdd),
// whose picture the game has from us (tiles.cpp), and draws ours on the phone (phoneScreenShow).
#include "common.h"
#include "spotify_fm.h"

#include "main.h"

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#include "stb_image.h"
#include "stb_truetype.h"
#pragma clang diagnostic pop

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <utility>
#include <fstream>
#include <iterator>
#include <thread>

namespace Fm {
namespace {

std::vector<uint8_t> ReadFile(const std::filesystem::path& file) {
	std::ifstream in(file, std::ios::binary);
	return in ? std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {}) : std::vector<uint8_t>();
}

std::mutex                     g_cover_lock;
std::shared_ptr<const Picture> g_cover;
std::atomic<int>               g_cover_gen {0};

} // namespace

// Windows gets the app's cover in a frame with Spotify's name under it (300 x 300, the cover 234 x 234 at 33, 0): only the
// cover is kept when the frame is there.
bool SetCover(const uint8_t* file, size_t size, const std::string&, bool from_app) {
	int      w = 0, h = 0, n = 0;
	uint8_t* in = size == 0 || size > (16u << 20u) ? nullptr : stbi_load_from_memory(file, static_cast<int>(size), &w, &h, &n, 3);
	if (in == nullptr) return false;
	auto       out = std::make_shared<Picture>();
	int        x0 = 0, cw = w, ch = h;
	const auto at = [&](int x, int y) { return in + (static_cast<size_t>(y) * w + x) * 3; };
	if (from_app && w == 300 && h == 300) {
		bool plain = true;
		for (int y = 6; y < 230 && plain; y += 4) {
			for (const int x: {3, 14, 26, 273, 285, 296}) {
				for (int c = 0; c < 3; c++) plain = plain && std::abs(at(x, y)[c] - at(3, 6)[c]) <= 12;
			}
		}
		if (plain) x0 = 33, cw = ch = 234;
	}
	out->w = cw;
	out->h = ch;
	out->rgb.resize(static_cast<size_t>(cw) * ch * 3);
	for (int y = 0; y < ch; y++) std::memcpy(&out->rgb[static_cast<size_t>(y) * cw * 3], at(x0, y), static_cast<size_t>(cw) * 3);
	stbi_image_free(in);
	const std::scoped_lock lock(g_cover_lock);
	g_cover = std::move(out);
	g_cover_gen++;
	return true;
}

std::shared_ptr<const Picture> GetCover(int* gen) {
	const std::scoped_lock lock(g_cover_lock);
	if (gen != nullptr) *gen = g_cover_gen;
	return g_cover;
}

void NoCover() {
	const std::scoped_lock lock(g_cover_lock);
	if (g_cover == nullptr) return;
	g_cover.reset();
	g_cover_gen++;
}

namespace Phone {
namespace {

constexpr int W = 720, H = 1280; // the picture; the phone stretches it over its glass

enum Button : uint32_t { UP = 0x1, DOWN = 0x2, LEFT = 0x4, RIGHT = 0x8, CROSS = 0x1000, CIRCLE = 0x2000, SQUARE = 0x4000, TRIANGLE = 0x8000 }; // as XInput has them
constexpr uint32_t OURS = UP | RIGHT | DOWN | LEFT | TRIANGLE | CIRCLE | CROSS | SQUARE; // the game does not see them while it is open

std::atomic<bool> g_playstation {false};
bool              Spanish() { return SpanishSystem(); }
const char*       Msg(const char* en, const char* es) { return Spanish() ? es : en; }

// ---- painting

struct Color {
	uint8_t r, g, b;
};
constexpr Color WHITE {255, 255, 255}, GREY {179, 179, 179}, GREEN {30, 215, 96}, BLACK {18, 18, 18};

struct Canvas {
	std::vector<uint8_t> px = std::vector<uint8_t>(static_cast<size_t>(W) * H * 4, 255);

	void Dot(int x, int y, Color c, float a) {
		if (x < 0 || y < 0 || x >= W || y >= H || a <= 0.0f) {
			return;
		}
		uint8_t*    p    = &px[(static_cast<size_t>(y) * W + x) * 4];
		const float k    = std::min(a, 1.0f);
		const auto  mix  = [k](uint8_t was, uint8_t is) { return static_cast<uint8_t>(std::lround(was + (is - was) * k)); };
		p[0]             = mix(p[0], c.r);
		p[1]             = mix(p[1], c.g);
		p[2]             = mix(p[2], c.b);
	}
	// Fills where the distance function is negative, with a soft edge.
	template <typename F>
	void Shape(float x0, float y0, float x1, float y1, Color c, float a, F&& distance) {
		for (int y = static_cast<int>(y0) - 1; y <= static_cast<int>(y1) + 1; y++) {
			for (int x = static_cast<int>(x0) - 1; x <= static_cast<int>(x1) + 1; x++) {
				Dot(x, y, c, a * std::clamp(0.5f - distance(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f), 0.0f, 1.0f));
			}
		}
	}
	static float RoundDistance(float x, float y, float x0, float y0, float x1, float y1, float r) {
		const float dx = std::fabs(x - (x0 + x1) / 2) - (x1 - x0) / 2 + r, dy = std::fabs(y - (y0 + y1) / 2) - (y1 - y0) / 2 + r;
		return std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) + std::min(std::max(dx, dy), 0.0f) - r;
	}
	void Round(float x0, float y0, float x1, float y1, float r, Color c, float a = 1.0f) {
		if (x1 > x0) {
			Shape(x0, y0, x1, y1, c, a, [=](float x, float y) { return RoundDistance(x, y, x0, y0, x1, y1, r); });
		}
	}
	void Circle(float cx, float cy, float r, Color c, float a = 1.0f) {
		Shape(cx - r, cy - r, cx + r, cy + r, c, a, [=](float x, float y) { return std::hypot(x - cx, y - cy) - r; });
	}
	void Ring(float cx, float cy, float r, float w, Color c) {
		Shape(cx - r - w, cy - r - w, cx + r + w, cy + r + w, c, 1.0f, [=](float x, float y) { return std::fabs(std::hypot(x - cx, y - cy) - r) - w / 2; });
	}
	void Line(float ax, float ay, float bx, float by, float w, Color c) {
		Shape(std::min(ax, bx) - w, std::min(ay, by) - w, std::max(ax, bx) + w, std::max(ay, by) + w, c, 1.0f, [=](float x, float y) {
			const float t = std::clamp(((x - ax) * (bx - ax) + (y - ay) * (by - ay)) / ((bx - ax) * (bx - ax) + (by - ay) * (by - ay)), 0.0f, 1.0f);
			return std::hypot(x - ax - t * (bx - ax), y - ay - t * (by - ay)) - w / 2;
		});
	}
	void Triangle(float ax, float ay, float bx, float by, float cx, float cy, Color c) { // clockwise on the screen
		const auto side = [](float x, float y, float x0, float y0, float x1, float y1) {
			return -((x1 - x0) * (y - y0) - (y1 - y0) * (x - x0)) / std::hypot(x1 - x0, y1 - y0);
		};
		Shape(std::min({ax, bx, cx}), std::min({ay, by, cy}), std::max({ax, bx, cx}), std::max({ay, by, cy}), c, 1.0f, [=](float x, float y) {
			return std::max({side(x, y, ax, ay, bx, by), side(x, y, bx, by, cx, cy), side(x, y, cx, cy, ax, ay)});
		});
	}
};
struct Font {
	std::vector<uint8_t> data;
	stbtt_fontinfo       info {};
	bool                 ok = false;
	explicit Font(std::initializer_list<std::filesystem::path> files) {
		for (const auto& name: files) {
			data         = ReadFile(name);
			const int at = data.size() > 64 ? stbtt_GetFontOffsetForIndex(data.data(), 0) : -1;
			if (at >= 0 && stbtt_InitFont(&info, data.data(), at) != 0) {
				ok = true;
				return;
			}
		}
		data.clear();
	}
};

enum Face { REGULAR, BOLD, TITLE };

const Font& FontFor(Face face, uint32_t c, int* glyph) {
	// Spotify's own letters when letters.py took them from the installed app; else Noto.
	static const std::filesystem::path own = Folder() / "letters";
#ifdef _WIN32
	static const std::filesystem::path all = [] {
		wchar_t     at[MAX_PATH] = {};
		const UINT  n            = GetWindowsDirectoryW(at, MAX_PATH);
		return std::filesystem::path(n == 0 ? L"C:\\Windows" : at) / "Fonts";
	}();
	static const Font regular {Folder() / "fonts" / "NotoSans-Regular.ttf", all / "segoeui.ttf", all / "arial.ttf"}, heavy {Folder() / "fonts" / "NotoSans-Bold.ttf", all / "segoeuib.ttf", all / "arialbd.ttf"};
	static const auto more = [] { return std::array<std::filesystem::path, 4> {all / "msgothic.ttc", all / "YuGothR.ttc", all / "msyh.ttc", all / "malgun.ttf"}; }();
#else
	static const Font regular {Folder() / "fonts" / "NotoSans-Regular.ttf"}, heavy {Folder() / "fonts" / "NotoSans-Bold.ttf"};
	static const std::array<std::filesystem::path, 0> more;
#endif
	static const Font mine[3] {Font {own / "regular.ttf"}, Font {own / "bold.ttf"}, Font {own / "title.ttf"}};
	*glyph = mine[face].ok ? stbtt_FindGlyphIndex(&mine[face].info, static_cast<int>(c)) : 0;
	if (*glyph != 0) return mine[face];
	const Font& main = face != REGULAR && heavy.ok ? heavy : regular;
	*glyph           = main.ok ? stbtt_FindGlyphIndex(&main.info, static_cast<int>(c)) : 0;
	if (*glyph == 0 && c >= 0x1100) { // Japanese, Chinese, Korean: loaded only when a song needs it
		static std::vector<std::unique_ptr<Font>> others;
		for (size_t i = 0; i < more.size(); i++) {
			if (others.size() <= i) others.push_back(std::make_unique<Font>(std::initializer_list<std::filesystem::path> {more[i]}));
			*glyph = others[i]->ok ? stbtt_FindGlyphIndex(&others[i]->info, static_cast<int>(c)) : 0;
			if (*glyph != 0) return *others[i];
		}
	}
	return main;
}

std::vector<uint32_t> Letters(const std::string& s) { // UTF-8
	std::vector<uint32_t> out;
	for (size_t i = 0; i < s.size();) {
		const auto     b = static_cast<unsigned char>(s[i]);
		const int      n = b < 0x80 ? 1 : b >= 0xF0 ? 4 : b >= 0xE0 ? 3 : b >= 0xC0 ? 2 : 1;
		uint32_t       c = n == 1 ? b : b & (0xFFu >> (n + 1));
		for (int k = 1; k < n && i + k < s.size(); k++) {
			c = c << 6 | (static_cast<unsigned char>(s[i + k]) & 0x3F);
		}
		i += static_cast<size_t>(n);
		out.push_back(n == 1 && b >= 0x80 ? '?' : c);
	}
	return out;
}

float Advance(Face bold, uint32_t c, float size) {
	int         g    = 0;
	const Font& f    = FontFor(bold, c, &g);
	int         step = 0, left = 0;
	if (f.ok) {
		stbtt_GetGlyphHMetrics(&f.info, g, &step, &left);
	}
	return f.ok ? static_cast<float>(step) * stbtt_ScaleForMappingEmToPixels(&f.info, size) : 0.0f;
}

enum class Align { Left, Center, Right };

// y is the text's base line. Text that does not fit ends in "…".
void Text(Canvas& cv, float x, float y, float width, const std::string& s, float size, Face bold, Color color, Align align = Align::Left) {
	std::vector<uint32_t> t     = Letters(s);
	float                 total = 0;
	for (const uint32_t c: t) {
		total += Advance(bold, c, size);
	}
	if (total > width) {
		const float dots = Advance(bold, 0x2026, size);
		while (!t.empty() && total + dots > width) {
			total -= Advance(bold, t.back(), size);
			t.pop_back();
		}
		while (!t.empty() && t.back() == ' ') {
			total -= Advance(bold, ' ', size);
			t.pop_back();
		}
		t.push_back(0x2026);
		total += dots;
	}
	x += align == Align::Left ? 0.0f : align == Align::Center ? (width - total) / 2 : width - total;
	std::vector<uint8_t> bits;
	for (const uint32_t c: t) {
		int         g = 0;
		const Font& f = FontFor(bold, c, &g);
		if (!f.ok) {
			return;
		}
		const float k = stbtt_ScaleForMappingEmToPixels(&f.info, size), whole = std::floor(x);
		int         x0 = 0, y0 = 0, x1 = 0, y1 = 0;
		stbtt_GetGlyphBitmapBoxSubpixel(&f.info, g, k, k, x - whole, 0, &x0, &y0, &x1, &y1);
		const int w = x1 - x0, h = y1 - y0;
		if (w > 0 && h > 0 && w < 400 && h < 400) {
			bits.assign(static_cast<size_t>(w) * h, 0);
			stbtt_MakeGlyphBitmapSubpixel(&f.info, bits.data(), w, h, w, k, k, x - whole, 0, g);
			for (int j = 0; j < h; j++) {
				for (int i = 0; i < w; i++) {
					cv.Dot(static_cast<int>(whole) + x0 + i, static_cast<int>(std::lround(y)) + y0 + j, color, bits[static_cast<size_t>(j) * w + i] / 255.0f);
				}
			}
		}
		x += Advance(bold, c, size);
	}
}
struct Cover {
	std::vector<uint8_t> px; // SIZE x SIZE, RGB
	Color                tint {83, 83, 83};
	int                  stamp = -1;
	static constexpr int SIZE = 632;

	bool Load() { // when it is new
		int gen = 0;
		const auto from = GetCover(&gen);
		if (gen == stamp) return false;
		stamp = gen;
		if (from == nullptr) {
			px.clear();
			tint = {83, 83, 83};
			return true;
		}
		const uint8_t* in = from->rgb.data();
		const int      w = from->w, side = std::min(w, from->h);
		px.assign(static_cast<size_t>(SIZE) * SIZE * 3, 0);
		for (int y = 0; y < SIZE; y++) {
			for (int x = 0; x < SIZE; x++) {
				const float fx = std::clamp((static_cast<float>(x) + 0.5f) * static_cast<float>(side) / SIZE - 0.5f, 0.0f, static_cast<float>(side - 1));
				const float fy = std::clamp((static_cast<float>(y) + 0.5f) * static_cast<float>(side) / SIZE - 0.5f, 0.0f, static_cast<float>(side - 1));
				const int   x0 = static_cast<int>(fx), y0 = static_cast<int>(fy), x1 = std::min(x0 + 1, side - 1), y1 = std::min(y0 + 1, side - 1);
				const float ax = fx - static_cast<float>(x0), ay = fy - static_cast<float>(y0);
				for (int c = 0; c < 3; c++) {
					const auto at = [&](int i, int j) { return static_cast<float>(in[(static_cast<size_t>(j) * w + i) * 3 + c]); };
					px[(static_cast<size_t>(y) * SIZE + x) * 3 + c] = static_cast<uint8_t>(std::lround((at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) + (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay));
				}
			}
		}
		Tint();
		return true;
	}
	// The colour of the cover that Spotify would pick for the background: frequent, but vivid before grey.
	void Tint() {
		struct Bin {
			double n = 0, r = 0, g = 0, b = 0;
		};
		std::vector<Bin> bins(4096);
		for (size_t i = 0; i + 2 < px.size(); i += 3 * 7) {
			Bin& b = bins[static_cast<size_t>(px[i] >> 4) << 8 | static_cast<size_t>(px[i + 1] >> 4) << 4 | static_cast<size_t>(px[i + 2] >> 4)];
			b.n++, b.r += px[i], b.g += px[i + 1], b.b += px[i + 2];
		}
		double best = -1, r = 83, g = 83, b = 83;
		for (const Bin& q: bins) {
			if (q.n == 0) {
				continue;
			}
			const double hi = std::max({q.r, q.g, q.b}) / q.n, lo = std::min({q.r, q.g, q.b}) / q.n;
			const double vivid = (hi - lo) / 255, score = std::pow(q.n, 0.6) * (0.08 + vivid) * (hi < 40 ? 0.15 : 1.0);
			if (score > best) {
				best = score, r = q.r / q.n, g = q.g / q.n, b = q.b / q.n;
			}
		}
		const double light = 0.2126 * r + 0.7152 * g + 0.0722 * b, k = std::clamp(92.0 / std::max(light, 1.0), 0.35, 1.5); // white text reads on it
		tint = {static_cast<uint8_t>(std::min(r * k, 235.0)), static_cast<uint8_t>(std::min(g * k, 235.0)), static_cast<uint8_t>(std::min(b * k, 235.0))};
	}
};

enum Row { SHUFFLE, PREV, PLAY, NEXT, REPEAT, BUTTONS };

struct Ui {
	int         selected = PLAY;
	bool        queue    = false;
	int64_t     volume_until = 0; // the volume shows for a moment after a change
	int         held = -1;        // PREV or NEXT with the button down: let go soon it changes the song, later it moves through it
	int64_t     held_at = 0, held_from = 0; // since when, and where the song was
	int64_t     moved_to = -1, moved_at = 0; // the place asked for, shown until Spotify tells it
	std::string song;             // both are about this one
	Cover       cover;
	Canvas      still; // the background and the cover, which change only with the song
	std::string still_for;
};

std::string Clock(int64_t ms) {
	char b[32];
	std::snprintf(b, sizeof(b), "%lld:%02lld", static_cast<long long>(ms / 60000), static_cast<long long>(ms / 1000 % 60));
	return b;
}

void Fill(Canvas& cv, Color top, Color low, float until) {
	for (int y = 0; y < H; y++) {
		const float k = std::clamp(static_cast<float>(y) / until, 0.0f, 1.0f), e = k * k * (3 - 2 * k);
		for (int x = 0; x < W; x++) {
			// a little noise: without it the dark steps of the gradient show as bands
			const float noise = static_cast<float>((static_cast<uint32_t>(x) * 1973u + static_cast<uint32_t>(y) * 9277u + (static_cast<uint32_t>(x) * static_cast<uint32_t>(y)) * 26699u) % 256u) / 256.0f;
			const auto  mix = [&](uint8_t a, uint8_t b) { return static_cast<uint8_t>(static_cast<float>(a) + (static_cast<float>(b) - static_cast<float>(a)) * e + noise); };
			uint8_t*    p   = &cv.px[(static_cast<size_t>(y) * W + x) * 4];
			p[0] = mix(top.r, low.r), p[1] = mix(top.g, low.g), p[2] = mix(top.b, low.b), p[3] = 255;
		}
	}
}

void PaintCover(Canvas& cv, const Cover& cover, int left, int top, int size, float round) {
	for (int y = 0; y < size; y++) {
		for (int x = 0; x < size; x++) {
			const float    d = Canvas::RoundDistance(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f, 0, 0, static_cast<float>(size), static_cast<float>(size), round);
			const int      n = std::max(1, Cover::SIZE / size);
			int            sum[3] = {};
			for (int j = 0; j < n; j++) {
				for (int i = 0; i < n; i++) {
					const uint8_t* p = &cover.px[(static_cast<size_t>(std::min(y * Cover::SIZE / size + j, Cover::SIZE - 1)) * Cover::SIZE + std::min(x * Cover::SIZE / size + i, Cover::SIZE - 1)) * 3];
					sum[0] += p[0], sum[1] += p[1], sum[2] += p[2];
				}
			}
			cv.Dot(left + x, top + y, {static_cast<uint8_t>(sum[0] / n / n), static_cast<uint8_t>(sum[1] / n / n), static_cast<uint8_t>(sum[2] / n / n)}, std::clamp(0.5f - d, 0.0f, 1.0f));
		}
	}
}

// A device that plays: Spotify Connect's speaker.
void PaintDevice(Canvas& cv, float x, float y, Color c) {
	cv.Round(x - 12, y - 18, x + 12, y + 18, 5, c);
	cv.Round(x - 8.5f, y - 14.5f, x + 8.5f, y + 14.5f, 2.5f, BLACK);
	cv.Circle(x, y + 5, 6.5f, c);
	cv.Circle(x, y + 5, 3.2f, BLACK);
	cv.Circle(x, y - 8, 2.6f, c);
}

void PaintButton(Canvas& cv, int which, float x, float y, const Snapshot& s, bool selected) {
	if (which == PLAY) {
		if (selected) {
			cv.Ring(x, y, 71, 5, WHITE);
		}
		cv.Circle(x, y, 60, WHITE);
		if (s.track.playing) {
			cv.Round(x - 20, y - 24, x - 6, y + 24, 2.5f, {0, 0, 0});
			cv.Round(x + 6, y - 24, x + 20, y + 24, 2.5f, {0, 0, 0});
		} else {
			cv.Triangle(x - 15, y - 26, x + 28, y, x - 15, y + 26, {0, 0, 0});
		}
		return;
	}
	if (selected) {
		cv.Circle(x, y, 50, WHITE, 0.14f);
		cv.Ring(x, y, 50, 4, WHITE);
	}
	if (which == PREV || which == NEXT) {
		const float d = which == NEXT ? 1.0f : -1.0f;
		if (which == NEXT) {
			cv.Triangle(x - 21, y - 24, x + 16, y, x - 21, y + 24, WHITE);
		} else {
			cv.Triangle(x + 21, y - 24, x + 21, y + 24, x - 16, y, WHITE);
		}
		cv.Round(x + d * 18.5f - 3.5f, y - 24, x + d * 18.5f + 3.5f, y + 24, 2, WHITE);
		return;
	}
	const bool      on = which == SHUFFLE ? s.player.shuffle : s.player.repeat != "off" && !s.player.repeat.empty();
	const Color     c  = on ? GREEN : WHITE;
	constexpr float T  = 4.2f; // the lines' width
	if (which == SHUFFLE) {
		cv.Line(x - 21, y + 12, x - 12, y + 12, T, c);
		cv.Line(x - 12, y + 12, x + 7, y - 12, T, c);
		cv.Line(x + 7, y - 12, x + 19, y - 12, T, c);
		cv.Line(x + 13, y - 19, x + 20, y - 12, T, c);
		cv.Line(x + 13, y - 5, x + 20, y - 12, T, c);
		cv.Line(x - 21, y - 12, x - 12, y - 12, T, c);
		cv.Line(x - 12, y - 12, x - 7, y - 6, T, c);
		cv.Line(x + 2, y + 6, x + 7, y + 12, T, c);
		cv.Line(x + 7, y + 12, x + 19, y + 12, T, c);
		cv.Line(x + 13, y + 5, x + 20, y + 12, T, c);
		cv.Line(x + 13, y + 19, x + 20, y + 12, T, c);
	} else {
		cv.Line(x - 21, y + 7, x - 21, y - 5, T, c);
		cv.Line(x - 21, y - 5, x - 15, y - 11, T, c);
		cv.Line(x - 15, y - 11, x + 15, y - 11, T, c);
		cv.Line(x + 15, y - 11, x + 21, y - 5, T, c);
		cv.Line(x + 21, y - 5, x + 21, y + 5, T, c);
		cv.Line(x + 21, y + 5, x + 15, y + 11, T, c);
		cv.Line(x + 15, y + 11, x - 3, y + 11, T, c);
		cv.Line(x + 4, y + 4, x - 3, y + 11, T, c);
		cv.Line(x + 4, y + 18, x - 3, y + 11, T, c);
		if (s.player.repeat == "track") {
			cv.Circle(x + 19, y - 15, 12.5f, GREEN);
			Text(cv, x + 7, y - 8.5f, 24, "1", 19, BOLD, {0, 0, 0}, Align::Center);
		}
	}
	if (on) {
		cv.Circle(x, y + 31, 3.6f, GREEN);
	}
}

// Where it plays, at the bottom left, as Spotify shows the device in use.
void PaintPlace(Canvas& cv, const Snapshot& s, float y) {
	const bool  here = s.active && s.heard;
	const Color c    = s.active ? GREEN : WHITE;
	PaintDevice(cv, 62, y - 8, c);
	const char* text = s.track.title.empty() && !s.active && g_source == kApp ? Msg("Open Spotify on this PC", "Abre Spotify en este PC")
	                   : !s.active ? Msg("Press play to hear it here", "Pulsa play para oírla aquí")
	                   : here    ? "GTA VI"
	                             : Msg("GTA VI: tune in to the Spotify station", "GTA VI: pon la emisora de Spotify");
	Text(cv, 90, y, 500, text, 24, BOLD, c);
}

void PaintVolume(Canvas& cv, const Snapshot& s) {
	cv.Round(44, 40, W - 44, 144, 16, {40, 40, 40});
	PaintDevice(cv, 88, 92, GREEN);
	Text(cv, 122, 86, 400, "GTA VI", 26, BOLD, WHITE);
	Text(cv, W - 172, 86, 96, std::to_string(s.player.volume), 26, REGULAR, GREY, Align::Right);
	cv.Round(122, 106, W - 76, 113, 3.5f, WHITE, 0.3f);
	cv.Round(122, 106, 122 + std::max(7.0f, static_cast<float>(W - 198) * static_cast<float>(std::clamp(s.player.volume, 0, 100)) / 100.0f), 113, 3.5f, WHITE);
}

void PaintQueue(Canvas& cv, Ui& ui, const Snapshot& s) {
	Fill(cv, BLACK, BLACK, 1);
	Text(cv, 0, 96, W, Msg("Queue", "Cola"), 30, BOLD, WHITE, Align::Center);
	std::vector<std::string> list;
	{
		std::lock_guard lk(g_queue_lock);
		list = g_queue;
	}
	Text(cv, 44, 186, W - 88, Msg("Now playing", "Reproduciendo ahora"), 30, TITLE, WHITE);
	if (!ui.cover.px.empty()) {
		PaintCover(cv, ui.cover, 44, 212, 92, 6);
	}
	Text(cv, 160, 252, W - 204, s.track.title, 31, REGULAR, GREEN);
	Text(cv, 160, 290, W - 204, s.track.artist, 26, REGULAR, GREY);
	const std::string from = s.player.context.empty() ? Msg("Next up", "A continuación") : std::string(Msg("Next from: ", "A continuación de: ")) + s.player.context;
	Text(cv, 44, 380, W - 88, list.empty() ? Msg("Nothing else in the queue", "No hay más canciones en la cola") : from, 30, TITLE, WHITE);
	float y = 446;
	for (size_t i = 0; i < list.size() && i < 8; i++, y += 96) {
		const size_t cut = list[i].rfind(" - ");
		Text(cv, 44, y, W - 88, list[i].substr(0, cut), 31, REGULAR, WHITE);
		if (cut != std::string::npos) {
			Text(cv, 44, y + 37, W - 88, list[i].substr(cut + 3), 26, REGULAR, GREY);
		}
	}
	Text(cv, 0, H - 46, W, g_playstation ? Msg("Triangle: back to the song", "Triángulo: volver a la canción") : Msg("Y: back to the song", "Y: volver a la canción"), 23, REGULAR, GREY, Align::Center);
}

void PaintSong(Canvas& cv, Ui& ui, const Snapshot& s) {
	constexpr float   L = 44, R = W - 44;
	const bool        song  = !s.track.title.empty();
	const std::string still = std::to_string(ui.cover.stamp) + s.track.title + '\n' + s.track.artist + '\n' + s.player.context;
	if (still != ui.still_for) {
		ui.still_for = still;
		Canvas&     b = ui.still;
		const Color t = song ? ui.cover.tint : Color {83, 83, 83};
		Fill(b, t, {static_cast<uint8_t>(12 + t.r / 9), static_cast<uint8_t>(12 + t.g / 9), static_cast<uint8_t>(12 + t.b / 9)}, 1180);
		b.Line(L + 4, 82, L + 18, 96, 4.5f, WHITE); // the arrow that puts the player away
		b.Line(L + 32, 82, L + 18, 96, 4.5f, WHITE);
		for (int i = -1; i <= 1; i++) {
			b.Circle(R - 18 + static_cast<float>(i) * 13, 88, 3.6f, WHITE);
		}
		Text(b, 110, 78, W - 220, s.player.context.empty() ? Msg("NOW PLAYING ON", "REPRODUCIENDO EN") : Msg("PLAYING FROM", "REPRODUCIENDO DESDE"), 19, REGULAR, WHITE, Align::Center);
		Text(b, 110, 108, W - 220, s.player.context.empty() ? "Spotify Connect" : s.player.context, 25, BOLD, WHITE, Align::Center);
		constexpr int CX = (W - Cover::SIZE) / 2, CY = 156;
		for (int i = 24; i > 0; i -= 2) { // its shadow
			b.Round(CX - static_cast<float>(i), CY + 14 - static_cast<float>(i), CX + Cover::SIZE + static_cast<float>(i), CY + Cover::SIZE + 14 + static_cast<float>(i), 14 + static_cast<float>(i), {0, 0, 0}, 0.028f);
		}
		if (song && !ui.cover.px.empty()) {
			PaintCover(b, ui.cover, CX, CY, Cover::SIZE, 14);
		} else {
			b.Round(CX, CY, CX + Cover::SIZE, CY + Cover::SIZE, 14, {40, 40, 40});
			b.Circle(W / 2.0f - 44, CY + 386, 42, {127, 127, 127}); // a note
			b.Round(W / 2.0f - 16, CY + 220, W / 2.0f - 2, CY + 388, 3, {127, 127, 127});
			b.Line(W / 2.0f - 9, CY + 230, W / 2.0f + 70, CY + 262, 26, {127, 127, 127});
		}
		Text(b, L, 872, R - L, song ? s.track.title : Msg("Nothing is playing", "No suena nada"), 44, TITLE, WHITE);
		Text(b, L, 918, R - L, song ? s.track.artist : Msg("Pick a song in Spotify", "Elige una canción en Spotify"), 30, REGULAR, {200, 200, 200});
	}
	cv.px = ui.still.px;
	// where the song is
	const int64_t at   = s.position();
	const float   part = s.player.duration_ms > 0 ? static_cast<float>(at) / static_cast<float>(s.player.duration_ms) : 0.0f, x = L + (R - L) * part;
	cv.Round(L, 961, R, 968, 3.5f, WHITE, 0.28f);
	cv.Round(L, 961, std::max(x, L + 7), 968, 3.5f, WHITE);
	cv.Circle(x, 964.5f, 10.5f, WHITE);
	Text(cv, L, 1003, 200, Clock(at), 21, REGULAR, {200, 200, 200});
	Text(cv, R - 200, 1003, 200, Clock(s.player.duration_ms), 21, REGULAR, {200, 200, 200}, Align::Right);
	constexpr std::array<float, BUTTONS> places {70, 208, 360, 512, 650};
	for (int i = 0; i < BUTTONS; i++) {
		PaintButton(cv, i, places[static_cast<size_t>(i)], 1088, s, ui.selected == i);
	}
	PaintPlace(cv, s, 1218);
	if (g_source == kSpeaker) { // the queue, and the button that opens it
		cv.Triangle(R - 74, 1218, R - 62, 1198, R - 50, 1218, WHITE);
		cv.Triangle(R - 68, 1214.5f, R - 62, 1204.5f, R - 56, 1214.5f, {static_cast<uint8_t>(12 + ui.cover.tint.r / 9), static_cast<uint8_t>(12 + ui.cover.tint.g / 9), static_cast<uint8_t>(12 + ui.cover.tint.b / 9)});
		cv.Round(R - 34, 1194, R, 1206, 3, WHITE);
		cv.Round(R - 34, 1211, R, 1215, 2, WHITE);
		cv.Round(R - 34, 1220, R, 1224, 2, WHITE);
	}
}
// The logo's disc, size x size, RGBA: without the background around it, and with its own colour under the clear pixels too
// (a dark one would show as a border). Empty if there is no logo.
std::vector<uint8_t> RoundLogo(int size) {
	std::vector<uint8_t> out;
	int                  w = 0, h = 0, n = 0;
	const auto           file = ReadFile(Folder() / "spotify-logo.png");
	uint8_t*             in = file.empty() ? nullptr : stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &w, &h, &n, 3);
	if (in == nullptr) {
		return out;
	}
	const auto at     = [&](int x, int y) { return in + (static_cast<size_t>(std::clamp(y, 0, h - 1)) * w + std::clamp(x, 0, w - 1)) * 3; };
	int        margin = 0; // up to the disc, on the middle row
	for (const uint8_t* back = at(0, 0); margin < w / 4; margin++) {
		const uint8_t* p = at(margin, h / 2);
		if (std::abs(p[0] - back[0]) + std::abs(p[1] - back[1]) + std::abs(p[2] - back[2]) > 90) {
			break;
		}
	}
	margin = margin == w / 4 ? 0 : margin;
	const float   half = 0.5f - (static_cast<float>(margin) + 3.0f) / static_cast<float>(w); // the disc's radius, less its soft edge
	constexpr int SUB  = 8;
	out.resize(static_cast<size_t>(size) * size * 4);
	for (int y = 0; y < size; y++) {
		for (int x = 0; x < size; x++) {
			float sum[3] = {}, in_disc = 0;
			for (int k = 0; k < SUB * SUB; k++) {
				const float    u = (static_cast<float>(x) + (static_cast<float>(k % SUB) + 0.5f) / SUB) / static_cast<float>(size) * 2 - 1; // -1 to 1
				const float    v = (static_cast<float>(y) + (static_cast<float>(k / SUB) + 0.5f) / SUB) / static_cast<float>(size) * 2 - 1;
				const float    r = std::sqrt(u * u + v * v), in_r = r > 1 ? 1 / r : 1; // outside, the colour of the edge
				const uint8_t* p = at(static_cast<int>((0.5f + u * in_r * half) * static_cast<float>(w)), static_cast<int>((0.5f + v * in_r * half) * static_cast<float>(h)));
				for (int c = 0; c < 3; c++) {
					sum[c] += p[c];
				}
				in_disc += r <= 1 ? 1.0f : 0.0f;
			}
			uint8_t* q = &out[(static_cast<size_t>(y) * size + x) * 4];
			for (int c = 0; c < 3; c++) {
				q[c] = static_cast<uint8_t>(std::lround(sum[c] / (SUB * SUB)));
			}
			q[3] = static_cast<uint8_t>(std::lround(in_disc * 255 / (SUB * SUB)));
		}
	}
	stbi_image_free(in);
	return out;
}
// What shows while the app "loads", as in the game's own apps: the logo alone.
void PaintSplash(Canvas& cv) {
	constexpr int                     SIZE = 208, LEFT = (W - SIZE) / 2, TOP = (H - SIZE) / 2;
	static const std::vector<uint8_t> logo = RoundLogo(SIZE);
	Fill(cv, BLACK, BLACK, 1);
	for (size_t i = 0; i < logo.size() / 4; i++) {
		uint8_t* to = &cv.px[((TOP + i / SIZE) * W + LEFT + i % SIZE) * 4];
		for (size_t c = 0; c < 3; c++) {
			to[c] = static_cast<uint8_t>((logo[i * 4 + c] * logo[i * 4 + 3] + to[c] * (255 - logo[i * 4 + 3])) / 255);
		}
	}
}

void Paint(Canvas& cv, Ui& ui, const Snapshot& s) {
	ui.cover.Load();
	if (ui.queue) {
		PaintQueue(cv, ui, s);
	} else {
		PaintSong(cv, ui, s);
	}
	if (NowMs() < ui.volume_until) {
		PaintVolume(cv, s);
	}
}
// ---- the thread that paints and answers the buttons

// PREV and NEXT held: through the song at 15 times its speed, twice that after two seconds.
constexpr int64_t HOLD_MS = 400;

int64_t HeldPlace(const Ui& ui, const Snapshot& s, int64_t now) {
	const int64_t t    = std::max<int64_t>(now - ui.held_at - HOLD_MS, 0);
	const int64_t gone = t * 15 + std::max<int64_t>(t - 2000, 0) * 15;
	return std::clamp<int64_t>(ui.held_from + (ui.held == NEXT ? gone : -gone), 0, std::max<int64_t>(s.player.duration_ms - 1500, 0));
}

void LetGo(int64_t at, Ui& ui, const Snapshot& s) {
	if (ui.held < 0) {
		return;
	}
	if (at - ui.held_at < HOLD_MS || s.player.duration_ms <= 0) {
		Ask({ui.held == NEXT ? "next" : "prev"});
		ui.moved_to = -1; // back may start the same song again
	} else {
		ui.moved_to = HeldPlace(ui, s, at);
		ui.moved_at = NowMs();
		Ask({"seek", std::to_string(ui.moved_to)});
	}
	ui.held = -1;
}

// What is playing, with the place in the song the player is moving to.
Snapshot LookFor(Ui& ui) {
	Snapshot s = Look();
	if (const std::string song = s.track.id + '\n' + s.track.title; song != ui.song) { // another one
		ui.song = song;
		ui.held = -1, ui.moved_to = -1;
	}
	const int64_t now = NowMs();
	if (ui.held >= 0 && now - ui.held_at >= HOLD_MS && s.player.duration_ms > 0) {
		s.player.position_ms = HeldPlace(ui, s, now);
		s.player.at_ms       = now;
	} else if (ui.moved_to >= 0 && now - ui.moved_at < 1500) {
		s.player.position_ms = ui.moved_to;
		s.player.at_ms       = ui.moved_at;
	}
	return s;
}

void Press(uint32_t button, int64_t at, Ui& ui, const Snapshot& s) {
	const bool spk = g_source == kSpeaker;
	if (ui.held >= 0 && button != UP && button != DOWN) {
		return;
	}
	if (button == TRIANGLE && spk) { // Windows does not tell the queue of the app
		ui.queue = !ui.queue;
		if (ui.queue) {
			Ask({"queue", "9"});
		}
		return;
	}
	if (ui.queue && button != UP && button != DOWN) {
		return;
	}
	if (button == LEFT || button == RIGHT) {
		ui.selected = std::clamp(ui.selected + (button == RIGHT ? 1 : -1), 0, BUTTONS - 1);
	} else if (button == UP || button == DOWN) {
		const int v     = std::clamp(s.player.volume + (button == UP ? 5 : -5), 0, 100);
		ui.volume_until = NowMs() + 2000;
		if (spk) {
			std::lock_guard lk(g_track_lock);
			g_player.volume = v; // at once; Spotify confirms it later
		} else {
			g_app_volume = v;
		}
		Ask({"volume", std::to_string(v)});
	} else if (button == CROSS) {
		switch (ui.selected) {
			case PREV:
			case NEXT: // see LetGo
				ui.held      = ui.selected;
				ui.held_at   = at;
				ui.held_from = s.position();
				break;
			case PLAY:
				if (spk && !s.active) {
					Ask({"activate"});
					Ask({"play"});
				} else {
					Ask({s.track.playing ? "pause" : "play"});
				}
				break;
			case SHUFFLE: Ask({"shuffle", s.player.shuffle ? "off" : "on"}); break;
			case REPEAT: {
				const std::string& r = s.player.repeat;
				Ask({"repeat", r == "context" ? "track" : r == "track" ? "off" : "context"});
				break;
			}
			default: break;
		}
	}
}

struct Input {
	uint32_t button;
	int64_t  at;
	bool     down;
};
std::mutex              g_input_lock;
std::condition_variable g_input_wake;
std::vector<Input>      g_input;
std::atomic<bool>       g_stop {false};
std::atomic<bool>       g_shown {false};   // the app is on the phone
std::atomic<int64_t>    g_shown_at {0};    // since when
std::atomic<int>        g_front {-1};      // which of the two pictures is the newest whole one; -1: none since it was opened
std::atomic<int>        g_front_gen {0};
std::array<int, 2>      g_pages {-1, -1};  // their textures: one shows while the other is painted
std::array<int, 3>      g_home {-1, -1, -1}; // the icon, the icon in focus, its name
std::atomic<bool>       g_home_ready {false};
std::thread             g_thread;
constexpr int64_t       SPLASH_MS = 1000; // the game's own apps pretend to load too

// The picture as ViceHook takes it: BGRA with the colour multiplied by its alpha.
void Pixels(const uint8_t* rgba, size_t n, std::vector<uint32_t>* out) {
	out->resize(n);
	for (size_t i = 0; i < n; i++) {
		const uint8_t* p = rgba + i * 4;
		const auto     a = static_cast<uint32_t>(p[3]);
		(*out)[i]        = a << 24u | (p[0] * a / 255) << 16u | (p[1] * a / 255) << 8u | (p[2] * a / 255);
	}
}

// What of a W x H canvas is not KEY, w x h from its corner, with soft alpha: painted twice, over black and over white.
template <class F>
int Cutout(int w, int h, F&& paint) {
	Canvas black, white;
	std::fill(black.px.begin(), black.px.end(), 0);
	paint(black);
	paint(white);
	std::vector<uint32_t> px(static_cast<size_t>(w) * h);
	for (int y = 0; y < h; y++) {
		for (int x = 0; x < w; x++) {
			const uint8_t *b = &black.px[(static_cast<size_t>(y) * W + x) * 4], *q = &white.px[(static_cast<size_t>(y) * W + x) * 4];
			const int      a = std::clamp(255 - (q[1] - b[1]), 0, 255); // (over black: the colour times its alpha already)
			px[static_cast<size_t>(y) * w + x] = static_cast<uint32_t>(a) << 24u | static_cast<uint32_t>(std::min<int>(b[0], a)) << 16u | static_cast<uint32_t>(std::min<int>(b[1], a)) << 8u | static_cast<uint32_t>(std::min<int>(b[2], a));
		}
	}
	return createTextureFromPixels(px.data(), w, h);
}

constexpr int ICON = 200, NAME_W = 496, NAME_H = 132; // twice as big as they show

void PaintHome() {
	const auto disc = [](Canvas& cv, bool focus) {
		const float   r    = focus ? 88.0f : 82.0f;
		const auto    logo = Logo(static_cast<int>(r) * 2);
		const int     at   = ICON / 2 - static_cast<int>(r);
		if (focus) cv.Circle(ICON / 2.0f, ICON / 2.0f, 97, WHITE);
		cv.Circle(ICON / 2.0f, ICON / 2.0f, r, GREEN);
		for (size_t i = 0; i < logo.size() / 4; i++) {
			const int side = static_cast<int>(r) * 2;
			cv.Dot(at + static_cast<int>(i) % side, at + static_cast<int>(i) / side, {logo[i * 4], logo[i * 4 + 1], logo[i * 4 + 2]}, static_cast<float>(logo[i * 4 + 3]) / 255.0f);
		}
	};
	g_home[0] = Cutout(ICON, ICON, [&](Canvas& cv) { disc(cv, false); });
	g_home[1] = Cutout(ICON, ICON, [&](Canvas& cv) { disc(cv, true); });
	g_home[2] = Cutout(NAME_W, NAME_H, [&](Canvas& cv) {
		cv.Round(2, 2, NAME_W - 2, NAME_H - 2, NAME_H / 2.0f - 2, {40, 40, 43}, 0.92f);
		Text(cv, 0, 80, NAME_W, "Spotify Connect", 50, REGULAR, WHITE, Align::Center);
	});
	g_home_ready = true;
}

void PaintThread() {
	Ui                    ui;
	Canvas                cv;
	std::vector<uint32_t> px;
	std::string           drawn, queue_for;
	bool                  was = false;
	PaintHome();
	while (!g_stop) {
		std::vector<Input> in;
		{
			std::unique_lock lock(g_input_lock);
			const int64_t    left = g_shown_at + SPLASH_MS - NowMs();
			const int        wait = !g_shown ? 250 : left > 0 ? static_cast<int>(std::min<int64_t>(left, 150)) : ui.held >= 0 ? 50 : 150;
			g_input_wake.wait_for(lock, std::chrono::milliseconds(wait), [&] { return g_stop || !g_input.empty() || g_shown != was; });
			in.swap(g_input);
		}
		if (!g_shown) {
			was     = false;
			g_front = -1;
			continue;
		}
		if (!std::exchange(was, true)) {
			drawn.clear();
			ui.queue    = false;
			ui.selected = PLAY;
			ui.held     = -1;
		}
		const bool splash = NowMs() < g_shown_at + SPLASH_MS;
		if (splash) in.clear();
		Snapshot s = LookFor(ui);
		for (const Input& i: in) {
			if (i.down) Press(i.button, i.at, ui, s);
			else LetGo(i.at, ui, s);
			s = LookFor(ui);
		}
		if (ui.queue && queue_for != s.track.id) {
			queue_for = s.track.id;
			Ask({"queue", "9"});
		}
		int cover = 0;
		GetCover(&cover);
		const std::string now = splash ? std::string("splash") : s.track.title + '\n' + s.track.artist + '\n' + s.player.repeat + '\n' +
		                        std::to_string(ui.queue ? -g_queue_gen.load() : s.position() / 1000) + '/' + std::to_string(s.player.duration_ms) + '/' +
		                        std::to_string(s.player.volume) + '/' + std::to_string(ui.selected) + (ui.queue ? 'q' : 's') + (s.track.playing ? 'p' : '-') +
		                        (s.player.shuffle ? 'x' : '-') + (s.active ? 'a' : '-') + (s.heard ? 'h' : '-') + std::to_string(cover) + (NowMs() < ui.volume_until ? 'v' : '-') + s.player.context;
		if (now == drawn) {
			if (splash) ui.cover.Load(); // ready for what comes next
			continue;
		}
		if (splash) PaintSplash(cv);
		else Paint(cv, ui, s);
		Pixels(cv.px.data(), static_cast<size_t>(W) * H, &px);
		const int back = g_front == 0 ? 1 : 0;
		int&      page = g_pages[static_cast<size_t>(back)];
		if (page < 0) page = createTextureFromPixels(px.data(), W, H);
		else setTexturePixels(page, px.data(), W, H);
		drawn   = now;
		g_front = back;
		g_front_gen++;
	}
}

// ---- on the phone (the script's thread)

const uint32_t     APP_ID      = 0x5C0771F0;            // as on the console
constexpr uint64_t ICON_KEY    = 0x7F76BAFA77B67264ull; // app_icon_default: a placeholder no app shows; tiles.cpp makes it ours
constexpr uint32_t DO_EXIT     = 0xDE4D21CB;
bool               g_added     = false;
bool               g_want      = false; // PHONE of the settings
bool               g_was_open  = false; // the phone
bool               g_at_home   = false;
int                g_home_was  = -1;    // phoneHomeGeneration when it was put away
int                g_said_home = -1;
int64_t            g_open_since = 0;
int                g_app_layer = 0, g_home_layer = 0, g_up = 0;
std::string        g_home_as;           // what the home layer shows
uint32_t           g_last = 0, g_held = 0, g_repeat = 0;
int64_t            g_repeat_at = 0;
std::atomic<uint32_t> g_keys {0};       // the keyboard's, as buttons

void OnSelect(const char*, const char* json, void*) {
	const auto number = [json](const char* key) -> uint32_t {
		const char* at = std::strstr(json, key);
		return at == nullptr ? 0 : static_cast<uint32_t>(std::strtoul(at + std::strlen(key), nullptr, 10));
	};
	const uint32_t app = number("\"focused\":"), item = number("\"item\":");
	const bool     home = std::strstr(json, "\"home\":true") != nullptr;
	static int     said = 0;
	if (said++ < 20) Log("Spotify FM: phone: item %08x, app %08x%s", item, app, home ? ", at home" : "");
	if (item == DO_EXIT) {
		g_at_home = true;
	} else if (home && app == APP_ID && g_added) {
		if (!g_shown.exchange(true)) {
			g_shown_at = NowMs();
			VhPad pad {};
			getPadState(&pad);
			g_last = g_held = (pad.buttons & OURS) | g_keys; // the button that chose it is not for the app
			Log("Spotify FM: phone: the app is open");
			g_input_wake.notify_all();
		}
	} else if (home) { // another app opens over the home screen
		g_at_home = false;
	}
}

void Close() {
	if (g_shown.exchange(false)) Log("Spotify FM: phone: the app is closed");
	const std::scoped_lock lock(g_input_lock);
	g_input.clear();
}

// The buttons: what goes to the app, and all of it kept from the game while it is open (and until it is let go).
void Buttons(bool menu) {
	VhPad pad {};
	getPadState(&pad);
	const uint32_t b = (pad.buttons & OURS) | g_keys, pressed = b & ~g_last, let_go = g_last & ~b & CROSS;
	const int64_t  now = NowMs();
	g_last = b;
	g_held &= b;
	if (menu) return;
	if (g_shown) {
		uint32_t send = pressed;
		if (const uint32_t arrow = b & (UP | DOWN | LEFT | RIGHT); arrow == 0 || arrow != g_repeat) {
			g_repeat    = arrow;
			g_repeat_at = now + 400;
		} else if (now >= g_repeat_at) {
			send |= arrow;
			g_repeat_at = now + 120;
		}
		g_held |= b;
		if ((pressed & CIRCLE) != 0) {
			Close();
		} else if ((send | let_go) != 0) {
			{
				const std::scoped_lock lock(g_input_lock);
				if (let_go != 0) g_input.push_back({CROSS, now, false});
				for (uint32_t k = 1; k <= TRIANGLE; k <<= 1u) {
					if ((send & k) != 0 && g_input.size() < 16) g_input.push_back({k, now, true});
				}
			}
			g_input_wake.notify_all();
		}
	}
	const uint32_t hide = g_shown ? OURS : g_held;
	if (hide == 0) return;
	holdGamePad(static_cast<HMODULE>(Module()), "Spotify FM", hide);
	for (const auto& [key, button]: {std::pair {VK_UP, UP}, std::pair {VK_DOWN, DOWN}, std::pair {VK_LEFT, LEFT}, std::pair {VK_RIGHT, RIGHT}, std::pair {VK_RETURN, CROSS}, std::pair {VK_SPACE, CROSS},
	                                 std::pair {VK_BACK, CIRCLE}, std::pair {VK_ESCAPE, CIRCLE}, std::pair {VK_TAB, TRIANGLE}}) {
		if ((hide & button) != 0) blockGameKey(key);
	}
}

// Our icon is the one after the game's own: four in a row, the rows 117 of the screen's 1,024 pixels apart (measured on
// the console's pictures). From the seventeenth on the home screen scrolls, and its place is not known.
bool IconPlace(float* x, float* y) {
	const int n = phoneHomeApps(nullptr, 0);
	if (n <= 0 || n >= 16) return false;
	*x = 0.191f + 0.206f * static_cast<float>(n % 4);
	*y = 0.355f + 0.1143f * static_cast<float>(n / 4);
	return true;
}

// Over the home screen: the name of our app while it is the chosen one (the game knows none for it), and the icon only if the
// game cannot have our picture.
int HomeLayer() {
	float      x = 0, y = 0;
	const bool focus = phoneFocusedApp() == APP_ID, placed = !Tiles::PhoneIcon() && IconPlace(&x, &y);
	if (!placed && !focus) return 0;
	char as[64];
	std::snprintf(as, sizeof(as), "%d %d %.3f %.3f", focus ? 1 : 0, placed ? 1 : 0, static_cast<double>(x), static_cast<double>(y));
	if (g_home_as != as || g_home_layer == 0) {
		const int layer = layerBegin(g_home_layer);
		if (layer <= 0) return 0;
		constexpr float w = ICON / 2.0f / 512.0f, h = ICON / 2.0f / 1024.0f, nw = NAME_W / 2.0f / 512.0f, nh = NAME_H / 2.0f / 1024.0f;
		if (placed) drawImage(g_home[focus ? 1 : 0], x - w / 2, y - h / 2, w, h, 1.0f);
		if (focus) drawImage(g_home[2], 0.5f - nw / 2, 0.859f - nh / 2, nw, nh, 1.0f);
		layerEnd();
		g_home_layer = layer;
		g_home_as    = as;
	}
	return g_home_layer;
}

int AppLayer() {
	static int gen = -1;
	const int  front = g_front, is = g_front_gen;
	if (front < 0) return g_app_layer != 0 && g_up == g_app_layer ? g_app_layer : 0;
	if (gen != is || g_app_layer == 0) {
		const int layer = layerBegin(g_app_layer);
		if (layer <= 0) return 0;
		drawImage(g_pages[static_cast<size_t>(front)], 0.0f, 0.0f, 1.0f, 1.0f, 1.0f);
		layerEnd();
		g_app_layer = layer;
		gen         = is;
	}
	return g_app_layer;
}

} // namespace

const std::vector<uint8_t>& Logo(int size) {
	static std::mutex                                                 lock;
	static std::vector<std::pair<int, std::unique_ptr<std::vector<uint8_t>>>> made;
	const std::scoped_lock                                            held(lock);
	for (const auto& [s, px]: made) {
		if (s == size) return *px;
	}
	made.emplace_back(size, std::make_unique<std::vector<uint8_t>>(RoundLogo(size)));
	return *made.back().second;
}

bool Open() { return g_shown; }

bool Key(uint32_t vk, bool down, bool repeated) {
	const uint32_t button = vk == VK_UP ? UP : vk == VK_DOWN ? DOWN : vk == VK_LEFT ? LEFT : vk == VK_RIGHT ? RIGHT : vk == VK_RETURN || vk == VK_SPACE ? CROSS
	                        : vk == VK_BACK || vk == VK_ESCAPE ? CIRCLE : vk == VK_TAB ? TRIANGLE : 0;
	if (button == 0) return false;
	if (!down) {
		g_keys &= ~button;
		return false; // (whoever had it pressed lets it go too)
	}
	if (!repeated) g_keys |= button;
	return g_shown;
}

void Start() {
	if (g_thread.joinable()) return;
	g_stop   = false;
	phoneScreenOpen(); // (the first call of these makes ViceHook start looking)
	phoneFocusedApp();
	g_home_was = phoneHomeGeneration();
	eventSubscribe(static_cast<HMODULE>(Module()), "phone_select", OnSelect, nullptr);
	g_thread = std::thread(PaintThread);
}

void Show(bool on) { g_want = on; }

void Frame(bool menu) {
	g_playstation = getPadKind() == VH_PAD_PLAYSTATION;
	if (g_want != g_added) { // (from the next time the phone opens)
		if (g_want) {
			g_added = phoneAppAdd(APP_ID, ICON_KEY) != FALSE;
			if (!g_added) {
				Log("Spotify FM: phone: ViceHook cannot add an app here");
				g_want = false;
			}
		} else {
			phoneAppRemove(APP_ID);
			g_added = false;
			Close();
		}
	}
	const bool open = (g_added || g_shown) && phoneScreenOpen();
	const int  home = phoneHomeGeneration();
	if (open && !g_was_open) g_at_home = false;
	if (open && home != g_home_was) { // the home screen was made: it is what shows
		g_home_was = home;
		if (!g_shown) g_at_home = true;
	}
	g_was_open = open;
	static uint32_t was_on = 0;
	if (const uint32_t on = open ? phoneFocusedApp() : 0; on != was_on) { // the player moves among the icons
		if (was_on != 0 && on != 0 && !g_shown) g_at_home = true;
		was_on = on;
	}
	static int told = 0;
	if (open && told < 3 && home != g_said_home && phoneAppShown(APP_ID) > 0 && Tiles::PhoneIcon()) {
		if (g_open_since == 0) g_open_since = NowMs();
		if (NowMs() - g_open_since > 1500) {
			told++;
			g_said_home = home;
			Log("Spotify FM: phone: the game read our icon %d times", Tiles::PhoneIconReads());
		}
	}
	if (!open) {
		g_open_since = 0;
		g_at_home = false;
		if (g_shown) Close();
	}
	Buttons(menu);
	int up = 0;
	if (open && g_added && g_shown) up = AppLayer();
	else if (open && g_added && g_at_home && g_home_ready && phoneAppShown(APP_ID) > 0 && phoneCall(nullptr) != 1) up = HomeLayer();
	if (up != g_up) phoneScreenShow(up);
	g_up = up;
}

void Unload() {
	g_stop = true;
	g_input_wake.notify_all();
	if (g_thread.joinable()) g_thread.join();
	phoneScreenShow(0);
	if (g_added) phoneAppRemove(APP_ID);
	g_added = false;
}

} // namespace Phone
} // namespace Fm
