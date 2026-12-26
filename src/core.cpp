// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
#include "spotify_fm.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <iterator>
#include <map>

namespace Fm {

int64_t NowMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

int64_t Snapshot::position() const {
	const int64_t at = player.position_ms + (track.playing ? NowMs() - player.at_ms : 0);
	return std::clamp<int64_t>(at, 0, std::max<int64_t>(player.duration_ms, 0));
}

std::atomic<int>  g_source {kApp};
std::atomic<bool> g_on {false}, g_heard {false}, g_direct {false}, g_speaker_active {false}, g_app_there {false};
std::atomic<int>  g_app_volume {100};
std::mutex        g_track_lock;
Track             g_track;
Player            g_player;

bool ReadTrack(Track* out) {
	const std::scoped_lock lock(g_track_lock);
	*out = g_track;
	return (g_source == kSpeaker ? g_speaker_active.load() : g_app_there.load()) && !out->title.empty();
}

Snapshot Look() {
	Snapshot s;
	s.heard  = g_heard;
	s.active = g_source == kSpeaker ? g_speaker_active.load() : g_app_there.load();
	const std::scoped_lock lock(g_track_lock);
	s.track  = g_track; // (the speaker's also while it plays elsewhere)
	s.player = g_player;
	if (g_source == kApp) s.player.volume = g_app_volume;
	return s;
}

// ---- orders

namespace {
std::mutex                            g_order_lock;
std::condition_variable               g_order_wake;
std::vector<std::vector<std::string>> g_orders;
} // namespace
std::mutex               g_queue_lock;
std::vector<std::string> g_queue;
std::atomic<int>         g_queue_gen {0};

void Ask(std::vector<std::string> order) {
	{
		const std::scoped_lock lock(g_order_lock);
		if (g_orders.size() > 8) return;
		g_orders.push_back(std::move(order));
	}
	g_order_wake.notify_one();
}

std::vector<std::string> NextOrder(int wait_ms) {
	std::unique_lock lock(g_order_lock);
	if (!g_order_wake.wait_for(lock, std::chrono::milliseconds(wait_ms), [] { return !g_orders.empty(); })) return {};
	auto out = std::move(g_orders.front());
	g_orders.erase(g_orders.begin());
	return out;
}

void ReadQueue(const std::string& out) {
	std::vector<std::string> list;
	for (size_t at = 0; at < out.size() && list.size() < 9;) {
		const size_t end  = std::min(out.find('\n', at), out.size());
		std::string  line = out.substr(at, end - at);
		at                = end + 1;
		while (!line.empty() && line.back() == '\r') line.pop_back();
		const size_t dot = line.find(". ");
		if (dot != std::string::npos && dot < 5) list.push_back(line.substr(dot + 2));
	}
	const std::scoped_lock lock(g_queue_lock);
	g_queue.swap(list);
	g_queue_gen++;
}

// ---- the music

namespace {

constexpr uint32_t    RING_FRAMES = 16384; // power of two
float                 g_ring[RING_FRAMES * 2];
std::atomic<uint32_t> g_ring_w {0}, g_ring_r {0}; // frames written / read (wrapping)
std::atomic<bool>     g_flush {false};
bool                  g_filling = true; // (the game's thread: it waits for a little music before it starts)
std::atomic<float>    g_gain {1.0f};
std::atomic<uint32_t> g_blocks {0}, g_missing {0};
std::atomic<uint64_t> g_level_sq {0}, g_level_n {0};
std::atomic<float>    g_raw_peak {0.0f};

struct Limiter {
	static constexpr int L = 240; // 5 ms at 48 kHz
	float                dl[L] = {}, dr[L] = {}, need[L];
	int                  pos   = 0;
	float                env   = 1.0f;
	Limiter() {
		std::fill(std::begin(need), std::end(need), 1.0f);
	}
	void Process(float& l, float& r, float gain) {
		constexpr float ceiling = 0.95f;
		const float     a = l * gain, b = r * gain, pk = std::max(std::fabs(a), std::fabs(b));
		// out: the sample from 5 ms ago, with the gain the window ahead of it needs
		const float ol = dl[pos], orr = dr[pos];
		dl[pos]        = a;
		dr[pos]        = b;
		need[pos]      = pk > ceiling ? ceiling / pk : 1.0f;
		pos            = (pos + 1) % L;
		float want     = 1.0f;
		for (float v: need) {
			want = std::min(want, v);
		}
		env += (want - env) * (want < env ? 0.03f : 0.00015f); // attack ~0.7 ms*... within the 5 ms; release ~150 ms
		l = std::clamp(ol * env, -1.0f, 1.0f);
		r = std::clamp(orr * env, -1.0f, 1.0f);
	}
};

} // namespace

void SetGain(float gain) { g_gain = std::clamp(gain, 0.05f, 8.0f); }
void Flush() { g_flush = true; }

void Push(const float* stereo, size_t frames, float undo) {
	static Limiter lim;
	const float    gain = g_gain.load() * undo * (g_source == kApp ? static_cast<float>(g_app_volume.load()) / 100.0f : 1.0f);
	uint32_t       w    = g_ring_w.load(std::memory_order_relaxed);
	float          peak = 0.0f;
	for (size_t k = 0; k < frames; k++, w++) {
		float l = stereo[k * 2], r = stereo[k * 2 + 1];
		if (!std::isfinite(l) || !std::isfinite(r)) l = r = 0.0f;
		peak = std::max({peak, std::fabs(l), std::fabs(r)});
		lim.Process(l, r, gain);
		const uint32_t i = (w & (RING_FRAMES - 1)) * 2;
		g_ring[i]        = l;
		g_ring[i + 1]    = r;
	}
	g_ring_w.store(w, std::memory_order_release);
	if (peak > g_raw_peak.load(std::memory_order_relaxed)) g_raw_peak.store(peak, std::memory_order_relaxed);
}

// On the game's audio thread: no locks, no memory, no log.
bool PopBlock(float (&b)[2][256]) {
	const uint32_t w = g_ring_w.load(std::memory_order_acquire);
	uint32_t       r = g_ring_r.load(std::memory_order_relaxed);
	if (g_flush.exchange(false, std::memory_order_relaxed)) r = w;
	if (w - r > 9600) r = w - 2400; // more than 200 ms behind: keep 50 ms
	if (g_filling && w - r >= 1920) g_filling = false; // (Windows gives it in pieces of 10 ms: 40 ms in hand)
	if (g_filling || w - r < 256) {
		g_filling = true;
		g_missing.fetch_add(1, std::memory_order_relaxed);
		g_ring_r.store(r, std::memory_order_release);
		return false;
	}
	double sum = 0;
	for (int k = 0; k < 256; k++, r++) {
		const uint32_t i = (r & (RING_FRAMES - 1)) * 2;
		b[0][k]          = std::clamp(g_ring[i], -1.0f, 1.0f);
		b[1][k]          = std::clamp(g_ring[i + 1], -1.0f, 1.0f);
		sum += static_cast<double>(b[0][k]) * b[0][k] + static_cast<double>(b[1][k]) * b[1][k];
	}
	if (sum > 0) {
		g_level_sq.fetch_add(static_cast<uint64_t>(sum * 1e9), std::memory_order_relaxed);
		g_level_n.fetch_add(512, std::memory_order_relaxed);
	}
	g_blocks.fetch_add(1, std::memory_order_relaxed);
	g_ring_r.store(r, std::memory_order_release);
	return true;
}

Levels TakeLevels() {
	Levels         out;
	const uint64_t n = g_level_n.exchange(0), sq = g_level_sq.exchange(0);
	if (n != 0) out.ours_db = static_cast<float>(10.0 * std::log10(static_cast<double>(sq) / 1e9 / static_cast<double>(n) + 1e-12));
	out.raw_peak = g_raw_peak.exchange(0.0f);
	out.blocks   = g_blocks.exchange(0);
	out.missing  = g_missing.exchange(0);
	return out;
}

// ---- texts

std::string WheelField(const std::string& in, size_t max) {
	std::string out;
	for (const unsigned char c: in) {
		if (c == '~') {
			out += '-';
		} else if (c < 0x20 || c == ' ') {
			if (!out.empty() && out.back() != ' ') {
				out += ' ';
			}
		} else {
			out += static_cast<char>(c);
		}
	}
	while (!out.empty() && out.back() == ' ') {
		out.pop_back();
	}
	if (out.size() > max) {
		size_t cut = max - 3;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) {
			cut--;
		}
		out = out.substr(0, cut) + "...";
	}
	return out;
}

std::string GameUpper(const std::string& in) {
	std::string out = in;
	for (size_t i = 0; i < out.size(); i++) {
		const unsigned char c = static_cast<unsigned char>(out[i]);
		if (c == '~') { // markup such as ~n~ stays as it is
			const size_t e = out.find('~', i + 1);
			if (e != std::string::npos) {
				i = e;
				continue;
			}
		}
		if (c >= 'a' && c <= 'z') {
			out[i] = static_cast<char>(c - 32);
		} else if (c == 0xC3 && i + 1 < out.size()) { // Latin-1 lower case letters in UTF-8
			const unsigned char d = static_cast<unsigned char>(out[i + 1]);
			if (d >= 0xA0 && d <= 0xBE && d != 0xB7) {
				out[i + 1] = static_cast<char>(d - 0x20);
			}
			i++;
		}
	}
	return out;
}

std::string AmpersandArtists(std::string a) {
	if (const auto comma = a.rfind(", "); comma != std::string::npos) a = a.substr(0, comma) + " & " + a.substr(comma + 2);
	return a;
}

std::string CoverUrl(const std::string& cover) {
	const std::string host = "https://i.scdn.co/image/"; // only Spotify's own image host, only plain characters
	if (cover.size() > 200 || cover.size() <= host.size() || cover.compare(0, host.size(), host) != 0 ||
	    !std::all_of(cover.begin() + static_cast<std::ptrdiff_t>(host.size()), cover.end(), [](unsigned char c) { return std::isalnum(c) != 0; })) {
		return {};
	}
	return cover;
}

// ---- the speaker's events

namespace {

// Just enough JSON for them.
struct Json {
	std::string                 str; // strings, and numbers/true/false/null as written
	std::map<std::string, Json> obj;
	std::vector<Json>           arr;
	const Json&                 operator[](const char* k) const {
		static const Json none;
		const auto        it = obj.find(k);
		return it == obj.end() ? none : it->second;
	}
};

bool ParseJson(const char*& p, Json* out, int depth = 0) {
	const auto ws = [&p] {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
			p++;
		}
	};
	const auto string = [&p](std::string* s) {
		const auto hex4 = [&p](unsigned* v) {
			char h[5] = {};
			for (int i = 0; i < 4; i++) {
				if (std::isxdigit(static_cast<unsigned char>(p[1])) == 0) {
					return false;
				}
				h[i] = *++p;
			}
			*v = static_cast<unsigned>(std::strtoul(h, nullptr, 16));
			return true;
		};
		for (p++; *p != '"'; p++) {
			if (*p == '\0') {
				return false;
			}
			if (*p != '\\') {
				*s += *p;
				continue;
			}
			p++;
			unsigned c = 0;
			switch (*p) {
				case 'n': *s += '\n'; break;
				case 't': *s += '\t'; break;
				case 'r': case 'b': case 'f': break;
				case 'u': {
					if (!hex4(&c)) {
						return false;
					}
					unsigned lo = 0;
					if (c >= 0xD800 && c < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
						p += 2;
						if (!hex4(&lo)) {
							return false;
						}
						c = 0x10000 + ((c - 0xD800) << 10) + ((lo - 0xDC00) & 0x3FF);
					}
					if (c < 0x80) {
						*s += static_cast<char>(c);
					} else if (c < 0x800) {
						*s += {static_cast<char>(0xC0 | (c >> 6)), static_cast<char>(0x80 | (c & 63))};
					} else if (c < 0x10000) {
						*s += {static_cast<char>(0xE0 | (c >> 12)), static_cast<char>(0x80 | ((c >> 6) & 63)), static_cast<char>(0x80 | (c & 63))};
					} else {
						*s += {static_cast<char>(0xF0 | ((c >> 18) & 7)), static_cast<char>(0x80 | ((c >> 12) & 63)),
						       static_cast<char>(0x80 | ((c >> 6) & 63)), static_cast<char>(0x80 | (c & 63))};
					}
					break;
				}
				case '\0': return false;
				default: *s += *p;
			}
		}
		p++;
		return true;
	};
	ws();
	if (depth > 40) {
		return false;
	}
	if (*p == '"') {
		return string(&out->str);
	}
	if (*p == '{' || *p == '[') {
		const bool map = *p == '{';
		const char end = map ? '}' : ']';
		p++;
		ws();
		if (*p == end) {
			p++;
			return true;
		}
		for (;;) {
			Json        v;
			std::string k;
			if (map) {
				ws();
				if (*p != '"' || !string(&k)) {
					return false;
				}
				ws();
				if (*p++ != ':') {
					return false;
				}
			}
			if (!ParseJson(p, &v, depth + 1)) {
				return false;
			}
			if (map) {
				out->obj[k] = std::move(v);
			} else {
				out->arr.push_back(std::move(v));
			}
			ws();
			if (*p == ',') {
				p++;
				continue;
			}
			return *p++ == end;
		}
	}
	while (*p != '\0' && std::strchr(",]} \t\r\n", *p) == nullptr) {
		out->str += *p++;
	}
	return !out->str.empty();
}

// One event into g_track.
void SpeakerEvent(const Json& e) {
	const std::string& type = e["type"].str;
	std::lock_guard    lk(g_track_lock);
	// The track is followed also while it plays on another device: moving it here may not send it again.
	if (e["is_active"].str == "false" || e["logged_in"].str == "false") {
		g_speaker_active = false;
	} else if (e["is_active"].str == "true") {
		g_speaker_active = true;
	}
	if (type == "playback_state" || type == "playback_changed") {
		g_track.playing = e["status"].str == "playing" || e["status"].str == "buffering";
	}
	const auto number = [](const Json& j, int64_t none) { return j.str.empty() || std::strchr("-0123456789", j.str[0]) == nullptr ? none : std::strtoll(j.str.c_str(), nullptr, 10); };
	if (const Json& at = e["position"]; !at["position_ms"].str.empty()) {
		g_player.position_ms = number(at["position_ms"], 0);
		g_player.at_ms       = NowMs();
		const int64_t wall = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		const int64_t old  = wall - number(at["timestamp_ms"], 0);
		if (g_track.playing && old > 0 && old < 3600000) { // it says when it was there
			g_player.at_ms -= old;
		}
	}
	g_player.volume = static_cast<int>(number(e["volume"], g_player.volume));
	if (const Json& o = e["options"]; !o["repeat"].str.empty()) {
		g_player.repeat  = o["repeat"].str;
		g_player.shuffle = o["shuffle"].str == "true";
	}
	if (const std::string& from = e["context"]["decorations"]["identity"]["name"].str; type == "playback_state" || !from.empty()) {
		g_player.context = from;
	}
	if (type != "playback_state" && type != "track_changed") {
		return;
	}
	g_player.duration_ms = number(e["item"]["decorations"]["playback"]["duration_ms"], 0);
	if (type == "track_changed" && e["position"]["position_ms"].str.empty()) {
		g_player.position_ms = 0;
		g_player.at_ms       = NowMs();
	}
	const Json& d   = e["item"]["decorations"];
	g_track.id      = e["item"]["uri"].str;
	g_track.title   = d["identity"]["name"].str;
	g_track.artist  = {};
	const auto& who = d["creators"].arr;
	for (size_t i = 0; i < who.size(); i++) {
		g_track.artist += (i == 0 ? "" : i + 1 == who.size() ? " & " : ", ") + who[i]["entity"]["decorations"]["identity"]["name"].str;
	}
	if (who.empty()) { // a podcast episode: its show
		g_track.artist = d["parent"]["entity"]["decorations"]["identity"]["name"].str;
	}
	const auto* covers = &d["visual_identity"]["cover"].arr;
	if (covers->empty()) {
		covers = &d["parent"]["entity"]["decorations"]["visual_identity"]["cover"].arr;
	}
	g_track.cover = {};
	for (const Json& c: *covers) {
		if (g_track.cover.empty() || c["size"].str == "large") {
			g_track.cover = c["url"].str;
		}
	}
}

} // namespace

void SpeakerLine(const std::string& line) { // "<ms> <json>"
	const char* p = std::strchr(line.c_str(), '{');
	Json        e;
	if (p != nullptr && ParseJson(p, &e)) SpeakerEvent(e);
}

} // namespace Fm
