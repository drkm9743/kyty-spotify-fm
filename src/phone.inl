// The Spotify app on the in-game phone (part of spotify_fm.cpp, inside its namespace). PPSA01547 01.003.001 only.
// Its icon goes at the end of the phone's home screen (see "the icon" below). Opened, the game reserves a screen of ours
// with its own functions, we paint it in memory (no drawing calls of the game), and the phone shows it until the app closes.
namespace Phone {

constexpr int      W = 720, H = 1280;            // the picture; the phone stretches it over its 9:16 glass
constexpr int      BLOCK = 128, COLS = 6, ROWS = 10; // in memory: blocks of 128x128 pixels, 64 KB each
constexpr size_t   BLOCK_BYTES = 0x10000;
constexpr uint64_t SCREENS     = 0xBE72DE8;      // the game's table of reserved screens; its size is 8 bytes before
constexpr uint64_t PAD_PLT = 0x8EC7380, PAD_LINK = 0xA346878; // the game's link to scePadReadState

enum Button : uint32_t {
	OPTIONS = 0x8, UP = 0x10, RIGHT = 0x20, DOWN = 0x40, LEFT = 0x80, L1 = 0x400, R1 = 0x800,
	TRIANGLE = 0x1000, CIRCLE = 0x2000, CROSS = 0x4000, SQUARE = 0x8000, TOUCH = 0x100000,
};
constexpr uint32_t OURS = UP | RIGHT | DOWN | LEFT | TRIANGLE | CIRCLE | CROSS | SQUARE; // the game does not see them while it is open

bool Spanish() {
	static const bool es = [] {
		for (const char* k: {"LC_ALL", "LC_MESSAGES", "LANG"}) {
			if (const char* v = std::getenv(k); v != nullptr && *v != '\0') {
				return std::strncmp(v, "es", 2) == 0;
			}
		}
		return false;
	}();
	return es;
}
const char* Msg(const char* en, const char* es) { return Spanish() ? es : en; }

FILE* Log() {
	static FILE* f = [] {
		const char* r = std::getenv("XDG_RUNTIME_DIR");
		FILE*       o = std::fopen((std::string(r != nullptr && *r != '\0' ? r : "/tmp") + "/kyty-phone.log").c_str(), "we");
		return o != nullptr ? o : stderr;
	}();
	return f;
}
#define PHONE_LOG(...) (std::fprintf(Log(), __VA_ARGS__), std::fflush(Log()))

// ---- what the app shows and asks for

struct Snapshot {
	Track   track;
	Player  player;
	bool    active = false; // on our speaker (or the Spotify app answers)
	bool    heard  = false; // the game is tuned to the station
	int64_t position() const {
		const int64_t at = player.position_ms + (track.playing ? NowMs() - player.at_ms : 0);
		return std::clamp<int64_t>(at, 0, std::max<int64_t>(player.duration_ms, 0));
	}
};

// Commands wait for Spotify's program, so they run apart from the painting.
struct Command {
	std::vector<std::string> args;
};
std::mutex               g_cmd_lock;
std::condition_variable  g_cmd_wake;
std::vector<Command>     g_cmds;
std::mutex               g_queue_lock;
std::vector<std::string> g_queue; // "title - artists"
std::atomic<int>         g_queue_gen {0};

void Ask(std::vector<std::string> args) {
	{
		std::lock_guard lk(g_cmd_lock);
		if (g_cmds.size() > 8) {
			return;
		}
		g_cmds.push_back({std::move(args)});
	}
	g_cmd_wake.notify_one();
}

void RunCommand(const std::vector<std::string>& a) {
	std::vector<const char*> argv;
	if (Speaker() != nullptr) {
		argv = {Speaker(), "ctl"};
	} else {
		argv = {"playerctl", "-p", "spotify"};
	}
	for (const auto& s: a) {
		argv.push_back(s.c_str());
	}
	argv.push_back(nullptr);
	std::string out;
	Capture(argv.data(), &out);
	if (a[0] != "queue") {
		return;
	}
	std::vector<std::string> list;
	for (size_t at = 0; at < out.size() && list.size() < 9;) {
		const size_t end  = std::min(out.find('\n', at), out.size());
		std::string  line = out.substr(at, end - at);
		at                = end + 1;
		const size_t dot  = line.find(". ");
		if (dot != std::string::npos && dot < 5) {
			list.push_back(line.substr(dot + 2));
		}
	}
	std::lock_guard lk(g_queue_lock);
	g_queue.swap(list);
	g_queue_gen++;
}

void CommandThread() {
	for (;;) {
		Command c;
		{
			std::unique_lock lk(g_cmd_lock);
			g_cmd_wake.wait(lk, [] { return !g_cmds.empty(); });
			c = std::move(g_cmds.front());
			g_cmds.erase(g_cmds.begin());
		}
		RunCommand(c.args);
	}
}

// ---- painting

struct Color {
	uint8_t r, g, b;
};
constexpr Color WHITE {255, 255, 255}, GREY {179, 179, 179}, DIM {94, 94, 94}, GREEN {30, 215, 96}, BLACK {18, 18, 18};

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
	explicit Font(std::initializer_list<const char*> files) {
		for (const char* name: files) {
			FILE* f = std::fopen(name, "rbe");
			if (f == nullptr) {
				continue;
			}
			std::fseek(f, 0, SEEK_END);
			data.resize(static_cast<size_t>(std::max(0l, std::ftell(f))));
			std::fseek(f, 0, SEEK_SET);
			const bool read = std::fread(data.data(), 1, data.size(), f) == data.size();
			std::fclose(f);
			const int at = read && data.size() > 64 ? stbtt_GetFontOffsetForIndex(data.data(), 0) : -1;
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
	static const std::string own = [] {
		const char* h = std::getenv("HOME");
		return std::string(h != nullptr ? h : "") + "/.local/share/kyty-spotify-fm/letters/";
	}();
	static const Font mine[3] {Font {(own + "regular.ttf").c_str()}, Font {(own + "bold.ttf").c_str()}, Font {(own + "title.ttf").c_str()}};
	static const Font regular {"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
	                           "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"};
	static const Font heavy {"/usr/share/fonts/noto/NotoSans-Bold.ttf", "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
	                         "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"};
	*glyph = mine[face].ok ? stbtt_FindGlyphIndex(&mine[face].info, static_cast<int>(c)) : 0;
	if (*glyph != 0) {
		return mine[face];
	}
	const Font& main = face != REGULAR && heavy.ok ? heavy : regular;
	*glyph           = main.ok ? stbtt_FindGlyphIndex(&main.info, static_cast<int>(c)) : 0;
	if (*glyph == 0 && c >= 0x1100) { // Japanese, Chinese, Korean: loaded only when a song needs it
		static const Font cjk {"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"};
		if (cjk.ok) {
			*glyph = stbtt_FindGlyphIndex(&cjk.info, static_cast<int>(c));
			return cjk;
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
	int64_t              stamp = -1;
	static constexpr int SIZE = 632;

	bool Load() { // CoverThread's file, when it is new
		const char*       r    = std::getenv("XDG_RUNTIME_DIR");
		const std::string file = std::string(r != nullptr && *r != '\0' ? r : "/tmp") + "/kyty-spotify-cover.jpg";
		struct stat       st {};
		if (stat(file.c_str(), &st) != 0) {
			return false;
		}
		const int64_t now = static_cast<int64_t>(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
		if (now == stamp) {
			return false;
		}
		int      w = 0, h = 0, n = 0;
		uint8_t* in = stbi_load(file.c_str(), &w, &h, &n, 3);
		if (in == nullptr) {
			return false;
		}
		stamp = now;
		px.assign(static_cast<size_t>(SIZE) * SIZE * 3, 0);
		const int side = std::min(w, h);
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
		stbi_image_free(in);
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
	const char* text = !s.active ? Msg("Press play to hear it here", "Pulsa play para oírla aquí")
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
	Text(cv, 0, H - 46, W, Msg("Triangle: back to the song", "Triángulo: volver a la canción"), 23, REGULAR, GREY, Align::Center);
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
	if (Speaker() != nullptr) { // the queue, and the button that opens it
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
	const char*          file = std::getenv("KYTY_RADIO_LOGO");
	int                  w = 0, h = 0, n = 0;
	uint8_t*             in = file != nullptr ? stbi_load(file, &w, &h, &n, 3) : nullptr;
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

// ---- into the game's memory

// Where a pixel of a 128x128 block is (the console's order for screens, 4 bytes a pixel).
uint32_t PixelOffset(uint32_t x, uint32_t y) {
	return ((y << 4) & 0x070u) ^ ((y << 5) & 0xf00u) ^ ((y << 9) & 0x1000u) ^ ((y << 8) & 0x4000u) ^ ((x << 2) & 0x00cu) ^ ((x << 5) & 0x380u) ^
	       ((x << 4) & 0x400u) ^ ((x << 6) & 0x800u) ^ ((x << 9) & 0xa000u);
}

void BlockPixels(const Canvas& cv, int col, int row, uint8_t* out) {
	static const std::vector<uint32_t> order = [] {
		std::vector<uint32_t> o(static_cast<size_t>(BLOCK) * BLOCK);
		for (uint32_t y = 0; y < BLOCK; y++) {
			for (uint32_t x = 0; x < BLOCK; x++) {
				o[y * BLOCK + x] = PixelOffset(x, y);
			}
		}
		return o;
	}();
	for (int y = 0; y < BLOCK; y++) {
		const int py = std::min(row * BLOCK + y, H - 1);
		for (int x = 0; x < BLOCK; x++) {
			const int px = std::min(col * BLOCK + x, W - 1);
			std::memcpy(out + order[static_cast<size_t>(y) * BLOCK + x], &cv.px[(static_cast<size_t>(py) * W + px) * 4], 4);
		}
	}
}

std::mutex            g_screen_lock;       // held while the screen's memory is written
uint64_t              g_screen_px = 0;     // 0: there is no screen now
uint64_t              g_screen_marks = 0;  // its compression marks, a byte for every 256 of the picture; 0 if it has none
std::atomic<int>      g_screen_gen {0};    // a new one each time
constexpr size_t      MARKS = 0x6000;      // 720x1280: 2 x 3 blocks of 4 KB
std::atomic<int>      g_painted_gen {0};   // the last one that has a whole picture
std::atomic<int64_t>  g_shown_at {0};      // when the player began to see it, 0 = not yet
constexpr int64_t     SPLASH_MS = 1000;    // the game's own apps pretend to load too
std::mutex            g_input_lock;
struct Input {
	uint32_t button;
	int64_t  at;
	bool     down; // or let go (only CROSS tells it)
};
std::vector<Input>    g_input;
std::condition_variable g_input_wake;
std::atomic<bool>     g_send_all {false};  // the game may have wiped the screen after making it

// Whether the game has memory there, even if Kyty keeps it closed for now (it closes what the GPU uses, to notice changes).
bool Mapped(uint64_t addr, size_t size) {
	FILE* f = std::fopen("/proc/self/maps", "r");
	if (f == nullptr) {
		return false;
	}
	char     line[512];
	uint64_t at = addr;
	while (at < addr + size && std::fgets(line, sizeof(line), f) != nullptr) {
		unsigned long long a = 0, b = 0, inode = 0;
		char               perms[8] = {};
		if (std::sscanf(line, "%llx-%llx %7s %*x %*s %llu", &a, &b, perms, &inode) != 4 || b <= at) {
			continue;
		}
		if (a > at || (perms[0] != 'r' && inode == 0)) { // a hole, or addresses only set aside
			break;
		}
		at = b;
	}
	std::fclose(f);
	return at >= addr + size;
}

// A copy by the system fails where Kyty has closed the memory; an ordinary write is seen by Kyty, which opens it.
bool WriteGuest(uint64_t to, const uint8_t* from, size_t size) {
	if (GuestCopy(reinterpret_cast<void*>(to), from, size)) {
		return true;
	}
	if (!Mapped(to, size)) {
		return false;
	}
	std::memcpy(reinterpret_cast<void*>(to), from, size);
	return true;
}

// ---- the thread that paints and answers the buttons

Snapshot Look() {
	Snapshot s;
	s.heard  = g_heard.load();
	s.active = ReadTrack(&s.track);
	if (Speaker() != nullptr) {
		std::lock_guard lk(g_track_lock);
		s.track  = g_track; // also when it plays elsewhere
		s.player = g_player;
	} else {
		static Player  last;
		static int64_t next = 0;
		if (NowMs() >= next) {
			const char* argv[] = {"playerctl", "-p", "spotify", "metadata", "--format", "{{position}}\t{{mpris:length}}\t{{volume}}\t{{shuffle}}\t{{loop}}", nullptr};
			std::string out;
			if (Capture(argv, &out)) {
				char      shuffle[16] = {}, loop[16] = {};
				long long at = 0, length = 0;
				double    volume = 1;
				std::sscanf(out.c_str(), "%lld\t%lld\t%lf\t%15[^\t\n]\t%15[^\t\n]", &at, &length, &volume, shuffle, loop);
				last = {at / 1000, length / 1000, NowMs(), static_cast<int>(std::lround(volume * 100)), std::strcmp(shuffle, "true") == 0,
				        std::strcmp(loop, "Track") == 0 ? "track" : std::strcmp(loop, "Playlist") == 0 ? "context" : "off"};
			}
			next = NowMs() + 900;
		}
		s.player = last;
	}
	return s;
}

// PREV and NEXT held: through the song at 15 times its speed, twice that after two seconds.
constexpr int64_t HOLD_MS = 400;

int64_t HeldPlace(const Ui& ui, const Snapshot& s, int64_t now) {
	const int64_t t    = std::max<int64_t>(now - ui.held_at - HOLD_MS, 0);
	const int64_t gone = t * 15 + std::max<int64_t>(t - 2000, 0) * 15;
	return std::clamp<int64_t>(ui.held_from + (ui.held == NEXT ? gone : -gone), 0, std::max<int64_t>(s.player.duration_ms - 1500, 0));
}

void LetGo(int64_t at, Ui& ui, const Snapshot& s) {
	const bool spk = Speaker() != nullptr;
	if (ui.held < 0) {
		return;
	}
	if (at - ui.held_at < HOLD_MS || s.player.duration_ms <= 0) {
		Ask({ui.held == NEXT ? "next" : spk ? "prev" : "previous"});
		ui.moved_to = -1; // back may start the same song again
	} else {
		ui.moved_to = HeldPlace(ui, s, at);
		ui.moved_at = NowMs();
		char b[32];
		if (spk) {
			std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(ui.moved_to));
			Ask({"seek", b});
		} else { // seconds, with a point in any language
			std::snprintf(b, sizeof(b), "%lld.%03lld", static_cast<long long>(ui.moved_to / 1000), static_cast<long long>(ui.moved_to % 1000));
			Ask({"position", b});
		}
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
	const bool spk = Speaker() != nullptr;
	if (ui.held >= 0 && button != UP && button != DOWN) {
		return;
	}
	if (button == TRIANGLE && spk) { // the Spotify app for Linux does not tell its queue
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
		}
		char b[16]; // playerctl wants 0.0 to 1.0, with a point in any language
		if (spk) {
			std::snprintf(b, sizeof(b), "%d", v);
		} else {
			std::snprintf(b, sizeof(b), "%d.%02d", v / 100, v % 100);
		}
		Ask({"volume", b});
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
			case SHUFFLE: Ask({"shuffle", spk ? (s.player.shuffle ? "off" : "on") : "Toggle"}); break;
			case REPEAT: {
				const std::string& r = s.player.repeat;
				if (spk) {
					Ask({"repeat", r == "context" ? "track" : r == "track" ? "off" : "context"});
				} else {
					Ask({"loop", r == "context" ? "Track" : r == "track" ? "None" : "Playlist"});
				}
				break;
			}
			default: break;
		}
	}
}

// The graphics card reads a screen by its marks: 0 means "all black here", whatever its memory says, and FF "as it is in
// memory". The game leaves them at 0 when it makes the screen. True if they had to be written (g_screen_lock held).
bool WriteMarks() {
	static const std::vector<uint8_t> plain(MARKS, 0xFF);
	static int                        said = 0;
	std::vector<uint8_t>              now(MARKS);
	if (g_screen_marks == 0) {
		return false;
	}
	const bool read = GuestCopy(now.data(), reinterpret_cast<const void*>(g_screen_marks), MARKS);
	if (read && now == plain) {
		return false;
	}
	const bool ok = WriteGuest(g_screen_marks, plain.data(), MARKS);
	if (said++ < 40) {
		PHONE_LOG("marks %s: %d of %d were not ours%s\n", ok ? "written" : "could not be written", read ? static_cast<int>(MARKS - static_cast<size_t>(std::count(now.begin(), now.end(), 0xFF))) : -1,
		          static_cast<int>(MARKS), read ? "" : " (closed)");
	}
	return ok;
}

void PaintThread() {
	Ui                                ui;
	Canvas                            cv;
	std::vector<std::vector<uint8_t>> sent(static_cast<size_t>(COLS) * ROWS);
	std::vector<uint8_t>              block(BLOCK_BYTES);
	std::string                       drawn;
	int                               gen = 0;
	for (;;) {
		std::vector<Input> in;
		{
			std::unique_lock lk(g_input_lock);
			const auto       ready = [&] { return !g_input.empty() || g_screen_gen.load() != gen || g_send_all.load(); };
			if (gen != 0 && g_painted_gen.load() == gen) {
				const int64_t left = g_shown_at.load() + SPLASH_MS - NowMs();
				g_input_wake.wait_for(lk, std::chrono::milliseconds(left > 0 ? std::min<int64_t>(left, 150) : ui.held >= 0 ? 50 : 150), ready);
			} else {
				g_input_wake.wait(lk, ready);
			}
			in.swap(g_input);
		}
		{
			std::lock_guard lk(g_screen_lock);
			if (g_screen_px == 0) { // closed
				gen = g_screen_gen.load();
				g_painted_gen = 0;
				continue;
			}
		}
		if (const int now = g_screen_gen.load(); now != gen) { // a new screen: everything has to go to it
			gen = now;
			for (auto& b: sent) {
				b.clear();
			}
			drawn.clear();
			ui.queue    = false;
			ui.selected = PLAY;
			ui.held     = -1;
		}
		if (g_send_all.exchange(false)) {
			for (auto& b: sent) {
				b.clear();
			}
			drawn.clear();
		}
		{ // the game may wipe it by the marks
			std::lock_guard lk(g_screen_lock);
			if (g_screen_px != 0 && g_screen_gen.load() == gen && g_painted_gen.load() == gen) {
				WriteMarks();
			}
		}
		const int64_t shown  = g_shown_at.load();
		const bool    splash = shown == 0 || NowMs() < shown + SPLASH_MS;
		if (splash) {
			in.clear();
		}
		Snapshot s = LookFor(ui);
		for (const Input& i: in) {
			if (i.down) {
				Press(i.button, i.at, ui, s);
			} else {
				LetGo(i.at, ui, s);
			}
			s = LookFor(ui);
		}
		static std::string queue_for;
		if (ui.queue && queue_for != s.track.id) {
			queue_for = s.track.id;
			Ask({"queue", "9"});
		}
		struct stat       st {};
		const char*       r    = std::getenv("XDG_RUNTIME_DIR");
		const std::string file = std::string(r != nullptr && *r != '\0' ? r : "/tmp") + "/kyty-spotify-cover.jpg";
		stat(file.c_str(), &st);
		const std::string now = splash ? std::string("splash") : s.track.title + '\n' + s.track.artist + '\n' + s.player.repeat + '\n' +
		                        std::to_string(ui.queue ? -g_queue_gen.load() : s.position() / 1000) + '/' + std::to_string(s.player.duration_ms) + '/' +
		                        std::to_string(s.player.volume) + '/' + std::to_string(ui.selected) + (ui.queue ? 'q' : 's') + (s.track.playing ? 'p' : '-') +
		                        (s.player.shuffle ? 'x' : '-') + (s.active ? 'a' : '-') + (s.heard ? 'h' : '-') + std::to_string(st.st_mtim.tv_nsec) + (NowMs() < ui.volume_until ? 'v' : '-') + s.player.context;
		if (now == drawn) {
			if (splash) {
				ui.cover.Load(); // ready for what comes next
			}
			continue;
		}
		const int64_t t0 = NowMs();
		if (splash) {
			PaintSplash(cv);
		} else {
			Paint(cv, ui, s);
		}
		bool ok = true;
		int  changed = 0;
		for (int i = 0; i < COLS * ROWS && ok; i++) {
			BlockPixels(cv, i % COLS, i / COLS, block.data());
			auto& was = sent[static_cast<size_t>(i)];
			if (was == block) {
				continue;
			}
			std::lock_guard lk(g_screen_lock);
			ok = g_screen_px != 0 && g_screen_gen.load() == gen && WriteGuest(g_screen_px + static_cast<uint64_t>(i) * BLOCK_BYTES, block.data(), block.size());
			if (ok) {
				was = block;
				changed++;
			}
		}
		if (!ok) {
			static int said = 0;
			if (said++ < 5) {
				PHONE_LOG("the screen's memory could not be written (block %d)\n", changed);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			continue;
		}
		{
			std::lock_guard lk(g_screen_lock);
			if (g_screen_px != 0 && g_screen_gen.load() == gen) {
				WriteMarks();
			}
		}
		drawn = now;
		if (g_painted_gen.exchange(gen) != gen) {
			PHONE_LOG("first picture: %d blocks in %lld ms\n", changed, static_cast<long long>(NowMs() - t0));
		}
	}
}

// ---- the game's own functions, on its own thread

struct Function {
	const char* name;
	uint64_t    start, number_at, number; // its number is written in its code
};
constexpr Function PLAYER {"player", 0x6B98EB0, 0x6B98F2E, 0x6471F11FF69D8A77};
constexpr Function PHONE_MODEL {"phone model", 0x6B320A0, 0x6B32178, 0xC9C4698B309482AE};
constexpr Function RIGHT_HAND {"right hand", 0x6A90320, 0x6A9036A, 0x562E4C2A72A20A2F};
constexpr Function LEFT_HAND {"left hand", 0x6A8FA10, 0x6A8FA5A, 0xECDA45FE2912BC38};
constexpr Function MODEL {"model", 0x6A7D970, 0x6A7DA22, 0x6DEF2C9A2589560C};
constexpr Function RESERVE {"reserve a screen", 0x6AA3C00, 0x6AA4246, 0x1C97BB4B57671734};
constexpr Function RELEASE {"release a screen", 0x6AA5880, 0x6AA6069, 0xB349B42239365CDF};
constexpr Function SET_SCREEN {"set the screen", 0x6AACA70, 0x6AACB2C, 0x8322B5196D98C143};
constexpr Function GET_SCREEN {"get the screen", 0x6AACB50, 0x6AACBF3, 0x05DB53CE80F94EE6};

using Results = std::array<uint64_t, 4>;
using Entity  = std::array<uint64_t, 2>;

bool Known(const Function& f) {
	uint32_t head = 0;
	uint64_t number = 0;
	return Peek(g_base + f.start, &head) && head == 0xE5894855 && Peek(g_base + f.number_at, &number) && number == f.number;
}

Results Call(const Function& f, std::initializer_list<uint64_t> args) {
	struct Context {
		uint64_t* args;
		uint64_t* results;
		uint32_t  count, zero;
	};
	std::array<uint64_t, 16> a {};
	std::copy(args.begin(), args.end(), a.begin());
	Results r {};
	Context c {a.data(), r.data(), static_cast<uint32_t>(args.size()), 0};
	reinterpret_cast<void(KYTY_SYSV_ABI*)(Context*)>(g_base + f.start)(&c);
	return r;
}

int ScreenOf(const Entity& e) { return static_cast<int>(Call(GET_SCREEN, {e[0], e[1], 0})[0]); }

bool InHand(Entity* out) {
	const Results me = Call(PLAYER, {0});
	if (me[0] == 0) {
		return false;
	}
	const uint64_t model = Call(PHONE_MODEL, {me[0], me[1]})[0];
	if (model == 0) {
		return false;
	}
	for (const Function* hand: {&RIGHT_HAND, &LEFT_HAND}) {
		const Results held = Call(*hand, {me[0], me[1]});
		if (held[0] != 0 && Call(MODEL, {held[0], held[1]})[0] == model) {
			*out = {held[0], held[1]};
			return true;
		}
	}
	return false;
}

// The memory of a reserved screen. PENDING: the game makes its picture in a later frame. BAD: not laid out as we paint it.
constexpr uint64_t PENDING = 0, BAD = 1;

uint64_t ScreenPixels(int id) {
	uint32_t size  = 0;
	uint64_t table = 0;
	if (!Peek(g_base + SCREENS - 8, &size) || !Peek(g_base + SCREENS, &table) || size == 0 || size > 0x10000 || (size & (size - 1)) != 0 || table == 0) {
		PHONE_LOG("no table of screens\n");
		return BAD;
	}
	uint32_t h = static_cast<uint32_t>(id);
	h          = (h ^ (h >> 16)) * 0x85EBCA6B;
	h          = (h ^ (h >> 13)) * 0xC2B2AE35;
	h ^= h >> 16;
	uint64_t record = 0;
	for (uint32_t n = 0, b = (h >> 7) & (size - 1); n < size && record == 0; n++, b = (b + 1) & (size - 1)) {
		const uint64_t          bucket = table + b * 0x890ull;
		std::array<uint8_t, 16> tags {};
		if (!Peek(bucket, &tags)) {
			return BAD;
		}
		bool open = false;
		for (uint32_t i = 0; i < 16 && record == 0; i++) {
			int key = 0;
			if (tags[i] == (h & 0x7F) && Peek(bucket + 0x10 + i * 0x88ull, &key) && key == id) {
				record = bucket + 0x18 + i * 0x88ull;
			}
			open = open || (tags[i] & 0x80) != 0;
		}
		if (open) {
			break;
		}
	}
	uint64_t                texture = 0, memory = 0, about = 0;
	std::array<uint32_t, 8> d {};
	if (record == 0 || !Peek(record + 0x40, &texture) || !Peek(record + 0x48, &memory) || texture == 0) {
		return PENDING;
	}
	if (!Peek(texture + 0x78, &about) || about == 0 || !Peek(about, &d)) {
		PHONE_LOG("screen %d: its picture says nothing (0x%llx)\n", id, static_cast<unsigned long long>(texture));
		return BAD;
	}
	const uint64_t base   = ((static_cast<uint64_t>(d[1] & 0xFF) << 32) | d[0]) << 8;
	const uint32_t format = (d[1] >> 20) & 0x1FF, order = (d[3] >> 20) & 0x1F;
	const uint32_t width = (((d[2] & 0xFFF) << 2) | (d[1] >> 30)) + 1, height = ((d[2] >> 14) & 0x3FFF) + 1;
	PHONE_LOG("screen %d: %ux%u, format %u, order %u, at 0x%llx (record says 0x%llx) [%08x %08x %08x %08x %08x %08x %08x %08x]\n", id, width, height, format, order,
	          static_cast<unsigned long long>(base), static_cast<unsigned long long>(memory), d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
	if (width != W || height != H || order != 27 || base == 0 || (base & 0xFFFF) != 0) {
		return BAD;
	}
	if (!Mapped(base, static_cast<size_t>(COLS) * ROWS * BLOCK_BYTES)) { // all of it has to be there
		PHONE_LOG("screen %d: not all of its memory is there\n", id);
		return BAD;
	}
	g_screen_marks = 0;
	if ((d[6] >> 21 & 1) != 0) {
		const uint64_t          marks = ((static_cast<uint64_t>(d[7]) << 8) | (d[6] >> 24)) << 8, end = base + static_cast<uint64_t>(COLS) * ROWS * BLOCK_BYTES;
		std::array<uint8_t, 16> now {};
		if (marks < end || marks - end > 0x1000000 || (marks & 0xFFF) != 0 || !Mapped(marks, MARKS)) {
			PHONE_LOG("screen %d: its compression marks are not where expected (0x%llx)\n", id, static_cast<unsigned long long>(marks));
			return BAD;
		}
		const bool read = Peek(marks, &now);
		PHONE_LOG("compression marks at 0x%llx: %02x %02x %02x %02x%s\n", static_cast<unsigned long long>(marks), now[0], now[1], now[2], now[3], read ? "" : " (closed)");
		g_screen_marks = marks;
	}
	return base;
}

enum class State { Closed, Reserving, Painting, Shown, Leaving };

struct App {
	State   state = State::Closed;
	Entity  phone {};
	int     screen = 0, before = 0; // ours, and the phone's own
	int64_t since = 0, next = 0;
	int     again = 0; // whole pictures sent since it is shown
};
App                  g_app;
bool                 g_off = false;       // something was not as expected: the app stays closed for this game
std::atomic<int64_t> g_want_open {0};     // the icon was pressed (when)

void Leave(const char* why, int64_t now) {
	App& a = g_app;
	if (a.state == State::Shown) {
		Entity e {};
		if (InHand(&e) && e == a.phone) { // the game always tells the phone's own screen, so it is not asked
			Call(SET_SCREEN, {e[0], e[1], 0, static_cast<uint64_t>(static_cast<int64_t>(a.before))});
		}
	}
	a.state = State::Leaving;
	a.since = now;
	PHONE_LOG("closed: %s\n", why);
}

bool Open(int64_t now) {
	App&   a = g_app;
	Entity e {};
	if (!InHand(&e)) {
		return false;
	}
	const int before = ScreenOf(e);
	if (before <= 0) {
		PHONE_LOG("the phone has no screen yet (%d)\n", before);
		return false;
	}
	const int id = static_cast<int>(Call(RESERVE, {W, H, 28, 0})[0]);
	if (id <= 0 || id == before) {
		PHONE_LOG("no screen for us (%d)\n", id);
		return false;
	}
	PHONE_LOG("opening: the phone's own screen is %d, ours %d\n", before, id);
	a = {State::Reserving, e, id, before, now, 0, 0};
	return true;
}

void Step(int64_t now) {
	App& a = g_app;
	switch (a.state) {
		case State::Closed: break;
		case State::Reserving: { // the game makes it in its next frame
			const uint64_t px = ScreenPixels(a.screen);
			if (px > BAD) {
				PHONE_LOG("the screen is ready after %lld ms\n", static_cast<long long>(now - a.since));
				{
					std::lock_guard lk(g_screen_lock);
					g_shown_at  = 0;
					g_screen_px = px;
					g_screen_gen++;
				}
				g_input_wake.notify_one();
				a.state = State::Painting;
				a.since = now;
			} else if (px == BAD) {
				g_off = true;
				Leave("the screen is not as expected: the app stays off", now);
			} else if (now - a.since > 3000) {
				Leave("the game did not make the screen", now);
			}
			break;
		}
		case State::Painting:
			if (g_painted_gen.load() == g_screen_gen.load()) {
				Entity e {};
				if (!InHand(&e) || e != a.phone) {
					Leave("the phone was put away", now);
					break;
				}
				Call(SET_SCREEN, {e[0], e[1], 0, static_cast<uint64_t>(a.screen)});
				PHONE_LOG("on the phone\n");
				g_shown_at = now;
				a.state = State::Shown;
				a.since = now;
				a.next  = now + 100;
			} else if (now - a.since > 3000) {
				Leave("the picture did not come", now);
			}
			break;
		case State::Shown: {
			if (now < a.next) {
				break;
			}
			a.next = now + 100;
			Entity e {};
			if (!InHand(&e) || e != a.phone) {
				Leave("the phone was put away", now);
				break;
			}
			if (a.again < 3 && now - a.since > 250 + a.again * 700) {
				a.again++;
				g_send_all = true;
				g_input_wake.notify_one();
			}
			break;
		}
		case State::Leaving: { // frames on their way may still use it
			std::unique_lock lk(g_screen_lock, std::try_to_lock);
			if (!lk) {
				break;
			}
			g_screen_px = 0;
			if (now - a.since >= 500) {
				Call(RELEASE, {static_cast<uint64_t>(a.screen)});
				a = {};
			}
			break;
		}
	}
}

// What the game may see of the buttons.
uint32_t Buttons(uint32_t b) {
	static uint32_t last = 0, held = 0; // held: pressed for us, hidden until released
	static uint32_t repeat = 0;
	static int64_t  repeat_at = 0;
	const uint32_t  pressed = b & ~last, let_go = last & ~b & CROSS;
	const int64_t   now     = NowMs();
	last                    = b;
	held &= b;
	Step(now);
	App& a = g_app;
	if (a.state == State::Closed || a.state == State::Leaving) {
		if (const int64_t asked = g_want_open.load(); asked != 0 && a.state == State::Closed) {
			if (g_off || now - asked > 1500 || Open(now)) { // the phone may take a moment to reach the hand
				g_want_open = 0;
				held |= b & OURS;
			}
		}
		return b & ~held;
	}
	uint32_t send = pressed & OURS;
	if (const uint32_t arrow = b & (UP | DOWN | LEFT | RIGHT); arrow == 0 || arrow != repeat) {
		repeat    = arrow;
		repeat_at = now + 400;
	} else if (now >= repeat_at) {
		send |= arrow;
		repeat_at = now + 120;
	}
	held |= b & OURS;
	if ((pressed & CIRCLE) != 0) {
		Leave("with the button", now);
	} else if ((send | let_go) != 0) {
		{
			std::lock_guard lk(g_input_lock);
			if (let_go != 0) {
				g_input.push_back({CROSS, now, false});
			}
			for (uint32_t k = 1; k != 0 && k <= TOUCH; k <<= 1) {
				if ((send & k) != 0 && g_input.size() < 16) {
					g_input.push_back({k, now, true});
				}
			}
		}
		g_input_wake.notify_one();
	}
	return b & ~held;
}

// ---- the icon
// The phone's home screen is an object of the game's scripts, registered under a name. Its list of apps is filled each
// time the phone opens. The script asks for that screen's events every frame: after it, on its own thread and with the
// list complete, our app is added as the script adds its own: a wrapper object, the app's object, and the same notices.

constexpr Function FIELD_CHANGED {"field changed", 0x6C7B990, 0x6C7BA04, 0x635B9DBEC306DF1D};
constexpr Function ARRAY_APPENDED {"array appended", 0x6C7CC60, 0x6C7CD30, 0xBDA2D65CB47B15BE};
constexpr Function EVENT_PENDING {"event pending", 0x6C71EF0, 0x6C72081, 0x9C0D08DD9812A586};
constexpr Function EVENT_PEEK {"event peek", 0x6C71D90, 0x6C71EDE, 0x0D8086C86FDC8EFC};

constexpr uint64_t NEW_OBJECT = 0xDD99D0, FROM_HANDLE = 0xDDF570;            // (class, 0) -> object; ({.. +0x30 handle}) -> object
constexpr uint64_t BINDINGS = 0xC283300;                                     // u32 buckets; +8 their address
constexpr uint64_t HEAP_YOUNG = 0xE6E1AD0, HEAP_OLD = 0xE6E1B40, HEAP_CARDS = 0xE6E1B50; // the scripts' memory
constexpr uint32_t HOME_NAME = 0x5AF9E133, HOME_CLASS = 0x910D6A0F, WRAPPER_CLASS = 0x3300F2B0, APP_CLASS = 0x5E564F80;
constexpr uint32_t PHONE_EVENTS = 0xC44A10D7, EV_FOCUS = 0x984750E7, EV_FOCUS_LOST = 0xDA4D50F6, EV_SELECT = 0xB841988C;
constexpr uint32_t DO_LAUNCH = 0xE15DE0A1, DO_EXIT = 0xDE4D21CB;
constexpr uint32_t APP_ID   = 0x5C0771F0;
constexpr uint64_t ICON_KEY = 0x7F76BAFA77B67264; // app_icon_default: a placeholder no app shows, its picture becomes our logo

template <typename T>
void Put(uint64_t at, T v) {
	*reinterpret_cast<volatile T*>(at) = v;
}

// A reference written into an object: the collector is told when an old object points to a young one.
void PutReference(uint64_t at, uint64_t object) {
	Put(at, object);
	const uint64_t young = *reinterpret_cast<const uint64_t*>(g_base + HEAP_YOUNG), old = *reinterpret_cast<const uint64_t*>(g_base + HEAP_OLD);
	if (object >= young && object - young <= 0x1FFFFF && at >= old && at - old < 0x1000000) {
		Put<uint8_t>(*reinterpret_cast<const uint64_t*>(g_base + HEAP_CARDS) + ((at - old) >> 9), 1);
	}
}

uint32_t ClassOf(uint64_t object, uint64_t* klass = nullptr) {
	uint64_t c = 0;
	uint32_t t = 0;
	if (object == 0 || (object & 7) != 0 || !Peek(object, &c) || c == 0 || !Peek(c + 0x18, &t)) {
		return 0;
	}
	if (klass != nullptr) {
		*klass = c;
	}
	return t;
}

// The home screen's fields (its object + 8), 0 while there is none. The collector moves objects: asked again each time.
uint64_t Home() {
	uint32_t size  = 0;
	uint64_t table = 0;
	if (!Peek(g_base + BINDINGS, &size) || !Peek(g_base + BINDINGS + 8, &table) || table == 0 || size == 0 || size > 0x1000) {
		return 0;
	}
	static uint64_t last = 0; // where it was
	const auto      read = [](uint64_t entry) -> uint64_t {
		uint32_t key = 0, handle = 0;
		uint64_t binding = 0;
		if (!Peek(entry, &key) || key != HOME_NAME || !Peek(entry + 8, &binding) || binding == 0 || !Peek(binding + 0x4C0, &handle) || handle == 0) {
			return 0;
		}
		std::array<uint32_t, 16> holder {};
		holder[0x30 / 4]      = handle;
		const uint64_t object = reinterpret_cast<uint64_t(KYTY_SYSV_ABI*)(const uint32_t*)>(g_base + FROM_HANDLE)(holder.data());
		return ClassOf(object) == HOME_CLASS ? object + 8 : 0;
	};
	if (last >= table && last < table + size * 0x190ull) {
		if (const uint64_t home = read(last); home != 0) {
			return home;
		}
	}
	last = 0;
	for (uint32_t b = 0; b < size; b++) {
		std::array<uint8_t, 0x190> bucket;
		if (!Peek(table + b * 0x190ull, &bucket)) {
			return 0;
		}
		for (uint32_t i = 0; i < 16; i++) {
			uint32_t key = 0;
			std::memcpy(&key, &bucket[0x10 + i * 24], 4);
			if ((bucket[i] & 0x80) == 0 && key == HOME_NAME) {
				last = table + b * 0x190ull + 0x10 + i * 24;
				return read(last);
			}
		}
	}
	return 0;
}

struct Tile {
	uint32_t id = 0, label = 0;
	uint64_t icon = 0;
};
struct Grid {
	uint64_t          list = 0, storage = 0;
	uint32_t          count = 0, changes = 0, length = 0, room = 0;
	uint64_t          wrapper_class = 0, app_class = 0, model = 0, word = 0; // of an app with an icon
	std::vector<Tile> tiles;
};

bool ReadGrid(uint64_t field, Grid* g) {
	*g = {};
	if (!Peek(field, &g->list) || g->list == 0 || (g->list & 7) != 0 || !Peek(g->list + 8, &g->storage) || g->storage == 0 || (g->storage & 7) != 0 ||
	    !Peek(g->list + 0x10, &g->count) || !Peek(g->list + 0x14, &g->changes) || !Peek(g->storage + 8, &g->length) || !Peek(g->storage + 0xC, &g->room) ||
	    g->count == 0 || g->count > g->room || g->room > 64 || g->length < g->count || g->length > 64) {
		return false;
	}
	for (uint32_t i = 0; i < g->count; i++) {
		uint64_t wrapper = 0, app = 0, wc = 0, ac = 0, word = 0;
		uint32_t wf = 0, af = 0;
		Tile     t;
		if (!Peek(g->storage + 0x28 + i * 8ull, &wrapper) || ClassOf(wrapper, &wc) != WRAPPER_CLASS || !Peek(wrapper + 8, &app) || ClassOf(app, &ac) != APP_CLASS ||
		    !Peek(wrapper + 0x10, &word) || !Peek(app + 8, &t.id) || !Peek(app + 0xC, &t.label) || !Peek(app + 0x10, &t.icon) || !Peek(wc + 0x6C, &wf) || !Peek(ac + 0x6C, &af)) {
			return false;
		}
		g->tiles.push_back(t);
		if (t.icon != 0 && t.id != APP_ID && (wf & 0x405C) == 0 && (af & 0x405C) == 0) {
			g->wrapper_class = wc, g->app_class = ac, g->model = app, g->word = word;
		}
	}
	return true;
}

int g_grid_at = 0; // where the list is in the home screen's fields

bool FindGrid(uint64_t home, Grid* g) {
	if (g_grid_at != 0) {
		return ReadGrid(home + static_cast<uint64_t>(g_grid_at), g);
	}
	for (const int at: {0x28, 0x30, 0x20, 0x38}) {
		if (ReadGrid(home + static_cast<uint64_t>(at), g) && g->model != 0) {
			g_grid_at = at;
			PHONE_LOG("home screen: %u apps, room for %u, list at +0x%x\n", g->count, g->room, at);
			for (const Tile& t: g->tiles) {
				PHONE_LOG("  app 0x%08x, name 0x%08x, icon 0x%016llx\n", t.id, t.label, static_cast<unsigned long long>(t.icon));
			}
			return true;
		}
	}
	return false;
}

uint64_t NewObject(uint64_t klass) { return reinterpret_cast<uint64_t(KYTY_SYSV_ABI*)(uint64_t, uint64_t)>(g_base + NEW_OBJECT)(klass, 0); }

// What went wrong, or nullptr. Each new object can move all the others, so everything is read again after it.
const char* AddIcon() {
	uint64_t home = Home();
	Grid     g;
	if (home == 0 || !FindGrid(home, &g) || g.model == 0) {
		return "no list";
	}
	if (g.count >= g.room) {
		return "the home screen is full";
	}
	const uint32_t at      = g.count;
	const uint64_t wrapper = NewObject(g.wrapper_class);
	home                   = Home();
	if (wrapper == 0 || home == 0 || !FindGrid(home, &g) || g.count != at || at >= g.room) {
		return "the list changed (1)";
	}
	PutReference(g.storage + 0x28 + at * 8ull, wrapper); // past the end of the list: the game does not see it yet
	if (g.length < at + 1) {
		Put<uint32_t>(g.storage + 8, at + 1);
	}
	const uint64_t app = NewObject(g.app_class);
	home               = Home();
	uint64_t mine      = 0;
	if (app == 0 || home == 0 || !FindGrid(home, &g) || g.count != at || g.model == 0 || !Peek(g.storage + 0x28 + at * 8ull, &mine) || ClassOf(mine) != WRAPPER_CLASS) {
		return "the list changed (2)";
	}
	uint16_t size = 0;
	Peek(g.app_class + 0x70, &size);
	if (size < 0x13 || size > 0x100) {
		return "an app's object has another size";
	}
	std::memcpy(reinterpret_cast<void*>(app + 8), reinterpret_cast<const void*>(g.model + 8), std::min<size_t>(size, 0x20));
	Put<uint32_t>(app + 8, APP_ID);
	Put<uint32_t>(app + 0xC, APP_NAME_HASH);
	Put<uint64_t>(app + 0x10, ICON_KEY);
	Put<uint8_t>(app + 0x18, 0); // no red dot
	Put<uint8_t>(app + 0x19, 1); // it can be opened
	Put<uint8_t>(app + 0x1A, 0);
	PutReference(mine + 8, app);
	Put<uint64_t>(mine + 0x10, g.word);
	for (const uint64_t field: {app + 8, app + 0x10, app + 0x18, app + 0xC}) {
		Call(FIELD_CHANGED, {field});
	}
	home         = Home();
	uint64_t app2 = 0;
	uint32_t id   = 0;
	if (home == 0 || !FindGrid(home, &g) || g.count != at || !Peek(g.storage + 0x28 + at * 8ull, &mine) || ClassOf(mine) != WRAPPER_CLASS || !Peek(mine + 8, &app2) ||
	    ClassOf(app2) != APP_CLASS || !Peek(app2 + 8, &id) || id != APP_ID) {
		return "the list changed (3)";
	}
	Put<uint32_t>(g.list + 0x10, at + 1);
	Put<uint32_t>(g.list + 0x14, g.changes + 1);
	Call(ARRAY_APPENDED, {home + static_cast<uint64_t>(g_grid_at)});
	PHONE_LOG("icon added in place %u of %u\n", at + 1, g.room);
	return nullptr;
}

// The logo for the icon: 128x128, BC7.
const std::vector<uint8_t>& Logo() {
	static const std::vector<uint8_t> out = [] {
		constexpr int              N = 128;
		std::vector<uint8_t>       o;
		const std::vector<uint8_t> px = RoundLogo(N);
		if (px.empty()) {
			PHONE_LOG("no logo for the icon\n");
			return o;
		}
		o.assign(0x4000, 0);
		for (int by = 0; by < 32; by++) {
			for (int bx = 0; bx < 32; bx++) {
				uint8_t block[16][4];
				for (int i = 0; i < 16; i++) {
					std::memcpy(block[i], &px[((static_cast<size_t>(by) * 4 + i / 4) * N + bx * 4 + i % 4) * 4], 4);
				}
				EncodeBc7Mode6(block, o.data() + static_cast<size_t>(by / 16 * 2 + bx / 16) * 0x1000 + IconBlockOffset(bx % 16, by % 16));
			}
		}
		return o;
	}();
	return out;
}

// The picture of a key, when the game has it loaded (the tables of UpdateIcon).
uint64_t LoadedPicture(uint64_t key) {
	uint64_t bucket = 0, row = 0, slots = 0, tex = 0, vt = 0;
	uint16_t count = 0, idx = 0;
	if (!Peek(g_base + RVA_ICON_BUCKETS + (key & 0xFFF) * 8, &bucket) || !Peek(g_base + RVA_ICON_COUNTS + (key & 0xFFF) * 2, &count) || bucket == 0) {
		return 0;
	}
	for (uint32_t i = 0; i < count && i < 4096 && row == 0; i++) {
		uint64_t v = 0, pp = 0, page = 0;
		if (Peek(bucket + i * 8ull, &v) && (v & ((1ull << 41) - 1)) == (key >> 23) && Peek(g_base + RVA_ICON_PAGES + ((v >> 41) & 0xFF) * 8, &pp) && pp != 0 &&
		    Peek(pp, &page) && page != 0) {
			row = page + (v >> 49) * 8;
		}
	}
	const bool ok = row != 0 && Peek(row + 6, &idx) && idx != 0 && Peek(g_base + RVA_ICON_SLOTS, &slots) && slots != 0 && Peek(slots + idx * 16ull, &tex) && tex != 0 &&
	                Peek(tex, &vt) && vt == g_base + RVA_ICON_TEX_VT;
	return ok ? tex : 0;
}

void PaintIcon() {
	static uint64_t odd = 0, said = 0;
	const uint64_t  tex = LoadedPicture(ICON_KEY);
	if (tex == 0 || Logo().empty()) {
		return;
	}
	uint32_t blocks = 0, bytes = 0; // blocks of 4x4 pixels, and what one takes
	uint16_t each = 0;
	uint64_t px = 0;
	Peek(tex + 8, &blocks), Peek(tex + 0xC, &each), Peek(tex + 0x54, &bytes), Peek(tex + 0x18, &px);
	std::array<uint8_t, 16> first {};
	if (blocks != 32 * 32 || each != 16 || bytes != 0x4000 || px == 0 || !Peek(px, &first)) {
		if (tex != odd && said++ < 40) { // the game is still loading it (it does so again now and then): the next time
			PHONE_LOG("the icon's picture is not ready: %u blocks of %u, %u bytes, at 0x%llx\n", blocks, each, bytes, static_cast<unsigned long long>(px));
		}
		odd = tex;
		return;
	}
	// The first block is transparent in both: one of the middle tells them apart.
	constexpr size_t MIDDLE = 0x3000;
	if (Peek(px + MIDDLE, &first) && std::memcmp(first.data(), Logo().data() + MIDDLE, 16) != 0) {
		const bool ok = WriteGuest(px, Logo().data(), Logo().size());
		odd = 0;
		if (said++ < 40) {
			PHONE_LOG("icon's picture %s (0x%llx)\n", ok ? "painted" : "could not be painted", static_cast<unsigned long long>(px));
		}
	}
}

bool     g_focused = false; // our icon is the one selected
uint32_t g_names[2] = {};    // the names shown before
uint8_t  g_name_on  = 0;     // whether they were visible
int      g_name_at  = 0;     // where the selected app's name is in the home screen's fields
constexpr uint64_t NAME_VISIBLE = 0x4C; // from the name

void ShowName(uint64_t home, uint32_t name, uint32_t narrated, uint8_t visible) {
	const uint64_t at = home + static_cast<uint64_t>(g_name_at);
	Put<uint32_t>(at, name);
	Put<uint32_t>(at + 4, narrated);
	Put<uint8_t>(at + NAME_VISIBLE, visible);
	for (const uint64_t field: {at, at + 4, at + NAME_VISIBLE}) {
		Call(FIELD_CHANGED, {field});
	}
}

void Unfocus(uint64_t home) {
	if (g_focused && g_name_at != 0) {
		ShowName(home, g_names[0], g_names[1], g_name_on);
	}
	g_focused = false;
}

// An event of the home screen, before the script looks at it: u32 type, place, what. Ours are emptied.
void HomeEvent(uint64_t event) {
	const uint64_t          home = Home();
	std::array<uint32_t, 3> e {};
	uint8_t                 inputs = 0;
	if (home == 0 || g_grid_at == 0 || !Peek(event, &e)) {
		return;
	}
	static uint32_t said = 0;
	if (said++ < 40) {
		PHONE_LOG("event 0x%08x, place %u, 0x%08x\n", e[0], e[1], e[2]);
	}
	if (!Peek(home + static_cast<uint64_t>(g_grid_at) + 0x18, &inputs) || inputs != 1 || e[2] == DO_EXIT) {
		Unfocus(home);
		return;
	}
	if (e[0] == EV_SELECT && e[2] == DO_LAUNCH) {
		if (g_focused) {
			Put<uint32_t>(event, 0);
			if (g_want_open.exchange(NowMs()) == 0) {
				PHONE_LOG("opened from its icon\n");
			}
		}
		return;
	}
	if (e[0] == EV_FOCUS_LOST && e[2] == APP_ID) {
		Unfocus(home);
	} else if (e[0] == EV_FOCUS && e[2] != APP_ID) {
		Unfocus(home);
	} else if (e[0] == EV_FOCUS) {
		if (!g_focused) {
			const auto at = static_cast<uint64_t>(g_grid_at + 0x1C);
			Grid       g;
			uint32_t   name = 0, narrated = 0;
			const bool read = Peek(home + at, &name) && Peek(home + at + 4, &narrated) && Peek(home + at + NAME_VISIBLE, &g_name_on) && g_name_on <= 1 && ReadGrid(home + static_cast<uint64_t>(g_grid_at), &g);
			// It has to be an app's name, or none yet
			g_name_at = read && (name == 0 || name == APP_NAME_HASH || std::any_of(g.tiles.begin(), g.tiles.end(), [&](const Tile& t) { return t.label == name; })) ? static_cast<int>(at) : 0;
			PHONE_LOG("selected; the name shown was 0x%08x, 0x%08x (%u)%s\n", name, narrated, g_name_on, g_name_at != 0 ? "" : ": not an app's, left as it is");
			g_names[0] = name, g_names[1] = narrated;
			g_focused  = true;
			if (g_name_at != 0) {
				ShowName(home, APP_NAME_HASH, APP_NAME_HASH, 1);
			}
		}
		Put<uint32_t>(event, 0);
	}
}

void HomeTick() {
	static uint32_t last_count = 0, failed = 0;
	static std::array<uint64_t, 4> seen {}; // the list with our icon in it, as it was
	static int64_t  seen_at = 0;
	const uint64_t  home    = Home();
	Grid            g;
	std::array<uint64_t, 4> is {};
	if (const int64_t now = NowMs(); home != 0 && g_grid_at != 0 && seen_at + 100 > now && Peek(home + static_cast<uint64_t>(g_grid_at), &is[0]) && Peek(is[0] + 8, &is[1]) &&
	                                 Peek(is[0] + 0x10, &is[2]) && Peek(is[1] + 0x28 + (static_cast<uint32_t>(is[2]) - 1) * 8ull, &is[3]) && is == seen) {
		return; // nothing changed
	}
	if (home == 0 || failed >= 3 || !FindGrid(home, &g)) {
		last_count = 0;
		g_focused  = g_focused && home != 0;
		return;
	}
	if (std::any_of(g.tiles.begin(), g.tiles.end(), [](const Tile& t) { return t.id == APP_ID; })) {
		PaintIcon();
		seen    = {g.list, g.storage, static_cast<uint64_t>(g.changes) << 32 | g.count, 0};
		seen_at = Peek(g.storage + 0x28 + (g.count - 1) * 8ull, &seen[3]) ? NowMs() : 0;
		return;
	}
	g_focused = false;
	if (std::exchange(last_count, g.count) != g.count) { // it may still be filling
		return;
	}
	if (const char* why = AddIcon(); why != nullptr) {
		failed++;
		PHONE_LOG("icon not added: %s (%u of %u)\n", why, g.count, g.room);
	}
}

uint64_t g_pending_was = 0, g_peek_was = 0;

// ctx = {u64* arguments, u64* results, u32 how many, 0}
void KYTY_SYSV_ABI PendingHook(uint64_t* ctx) {
	const bool     asks  = static_cast<int32_t>(ctx[2]) < 0; // for the function's number only
	const uint32_t whose = asks ? 0 : *reinterpret_cast<const uint32_t*>(ctx[0]);
	reinterpret_cast<NativeFn>(g_pending_was)(ctx);
	if (whose == PHONE_EVENTS) {
		HomeTick();
	}
}

void KYTY_SYSV_ABI PeekHook(uint64_t* ctx) {
	const bool     asks  = static_cast<int32_t>(ctx[2]) < 0;
	const uint32_t whose = asks ? 0 : *reinterpret_cast<const uint32_t*>(ctx[0]);
	const uint64_t event = asks ? 0 : reinterpret_cast<const uint64_t*>(ctx[0])[1];
	reinterpret_cast<NativeFn>(g_peek_was)(ctx);
	if (whose != PHONE_EVENTS) {
		return;
	}
	if (event != 0 && static_cast<uint32_t>(*reinterpret_cast<const uint64_t*>(ctx[1])) == 1) {
		HomeEvent(event);
	}
	HomeTick();
}

bool HookHome() {
	uint32_t a = 0, b = 0;
	if (!Peek(g_base + NEW_OBJECT, &a) || a != 0xE5894855 || !Peek(g_base + FROM_HANDLE, &b) || b != 0xE5894855) {
		return false;
	}
	static const std::string name = "Spotify Connect";
	g_app_name.str                = name.c_str();
	g_app_name.vtable             = g_base + RVA_TEXT_VT;
	Logo(); // ready before it is needed
	static const uint8_t pending[15] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x83, 0x7F, 0x10, 0x00};
	static const uint8_t peek[18]    = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x50, 0x83, 0x7F, 0x10, 0x00};
	return HookFunction(EVENT_PEEK.start, peek, 18, 18, reinterpret_cast<uint64_t>(&PeekHook), &g_peek_was) &&
	       HookFunction(EVENT_PENDING.start, pending, 15, 15, reinterpret_cast<uint64_t>(&PendingHook), &g_pending_was);
}


using PadRead = int(KYTY_SYSV_ABI*)(int, uint32_t*); // the buttons come first in the pad's data
std::atomic<PadRead> g_pad_read {nullptr};

KYTY_SYSV_ABI int PadHook(int handle, uint32_t* data) {
	const int r = g_pad_read.load(std::memory_order_acquire)(handle, data);
	static std::mutex       one;
	const std::unique_lock  lock(one, std::try_to_lock);
	static std::atomic<int> first {-1}; // the first player's pad only
	int                     none = -1;
	if (r != 0 || data == nullptr || !lock || (!first.compare_exchange_strong(none, handle) && none != handle)) {
		return r;
	}
	*data = Buttons(*data);
	return r;
}

// Other programs may be linked there too (EtherMenu): each calls the one before.
void Start() {
	constexpr std::array<uint8_t, 16> plt {0xFF, 0x25, 0xF2, 0xF4, 0x47, 0x01, 0x68, 0xEB, 0x00, 0x00, 0x00, 0xE9, 0x30, 0xF1, 0xFF, 0xFF};
	if (const char* v = std::getenv("KYTY_RADIO_PHONE"); v != nullptr && std::strcmp(v, "0") == 0) {
		return;
	}
	std::array<uint8_t, 16> now {};
	bool                    ok = Peek(g_base + PAD_PLT, &now) && now == plt;
	for (const Function* f: {&PLAYER, &PHONE_MODEL, &RIGHT_HAND, &LEFT_HAND, &MODEL, &RESERVE, &RELEASE, &SET_SCREEN, &GET_SCREEN, &FIELD_CHANGED, &ARRAY_APPENDED, &EVENT_PENDING, &EVENT_PEEK}) {
		if (!Known(*f)) {
			PHONE_LOG("not in this version: %s\n", f->name);
			ok = false;
		}
	}
	if (!ok) {
		PHONE_LOG("the phone app stays off\n");
		return;
	}
	std::this_thread::sleep_for(std::chrono::seconds(4)); // let the others link first
	std::thread(PaintThread).detach();
	std::thread(CommandThread).detach();
	auto* const slot = reinterpret_cast<uint64_t*>(g_base + PAD_LINK);
	const auto  hook = reinterpret_cast<uint64_t>(&PadHook);
	uint64_t    link = 0;
	for (bool placed = false; !placed; std::this_thread::sleep_for(std::chrono::milliseconds(200))) {
		link = __atomic_load_n(slot, __ATOMIC_SEQ_CST);
		if (link < 0x10000000000) {
			continue; // Kyty has not linked it yet
		}
		g_pad_read.store(reinterpret_cast<PadRead>(link), std::memory_order_release);
		placed = __atomic_compare_exchange_n(slot, &link, hook, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	}
	PHONE_LOG(HookHome() ? "ready: the icon goes on the phone's home screen\n" : "the home screen could not be hooked: no icon\n");
	for (;; std::this_thread::sleep_for(std::chrono::seconds(1))) { // Kyty may link the game again
		uint64_t was = link;
		__atomic_compare_exchange_n(slot, &was, hook, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
	}
}

} // namespace Phone
