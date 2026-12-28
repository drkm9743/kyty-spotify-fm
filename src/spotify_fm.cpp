// Spotify FM for GTA VI (PPSA38500 01.002.001, PPSA01547 01.003.001) on KytyPS5-Native, as a library: LD_PRELOAD=spotify-fm.so on a stock
// kyty_emulator. Game addresses from the public notes of radio305-ps5 (docs/gta6-radio-re.md).
//   KYTY_RADIO_MOD=0       : off      KYTY_RADIO_MOD=watch : only logs the tuned station
//   KYTY_RADIO_LOGO=<image>: the station's icon when there is no song
// Log: $XDG_RUNTIME_DIR/kyty-radio.log
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC

#include "stb_image.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"

#define KYTY_SYSV_ABI __attribute__((sysv_abi))

#include <sched.h>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <iterator>
#include <map>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <sys/stat.h>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#if defined(__linux__)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

// The environment for the programs we start (playerctl, curl...): without LD_PRELOAD, they do not need this library.
char** ChildEnv() {
	static std::vector<char*>* env = [] {
		auto* v = new std::vector<char*>;
		for (char** e = environ; *e != nullptr; e++) {
			if (std::strncmp(*e, "LD_PRELOAD=", 11) != 0) {
				v->push_back(strdup(*e));
			}
		}
		v->push_back(nullptr);
		return v;
	}();
	return env->data();
}

// Module-relative addresses (radio305-ps5 docs/gta6-radio-re.md). The values written here are PPSA38500 01.002.001's;
// UseVersion0103() puts PPSA01547 01.003.001's in their place. Structures and hooked code are the same in both.
uint64_t RVA_RADIO_MGR   = 0xDCEC6C0; // global pointer to the radio manager
constexpr uint64_t MGR_TUNED       = 0xF68;     // station object pointer
constexpr uint64_t MGR_RADIO_ON    = 0x1008;    // "radio on" flag (per notes)
constexpr uint64_t ST_SOUND_ID     = 0x8;       // u16
constexpr uint64_t ST_ASSET        = 0x368;     // asset pointer
constexpr uint64_t ASSET_NAME_HASH = 0x8;       // u32
constexpr uint64_t ASSET_WHEEL_POS = 0xC;       // u32 (wheel order x1000)
constexpr uint64_t MGR_STATIONS    = 0x40;      // station pointer array
constexpr uint64_t MGR_STATION_CNT = 0x840;     // u32 (141)
constexpr uint64_t MGR_WHEEL_CNT   = 0x964;     // u32 (stations on the wheel)
constexpr uint64_t MGR_CALLBACKS   = 0xD78;     // the wheel's script registers a callback here while open
uint64_t RVA_CALLBACK_VT = 0xA2EE5A8; // that callback's vtable; kind 1 = radio wheel
uint64_t RVA_TEXT_VT     = 0xA3B7D20; // text object {vtable, const char*}

uint64_t g_base = 0;
uint64_t g_size = 0;

// Wave player (one per playing station stream) and the mixer's buffer pool.
uint64_t RVA_WAVE_VTABLE   = 0xA395598; // wave player vtable (RELRO); slot 0 = GenerateFrame
uint64_t RVA_GENERATEFRAME = 0x6049F0;
uint64_t RVA_MIXER         = 0xDD42B98; // global pointer to the mixer
constexpr uint64_t MIXER_POOL        = 0x28;      // float buffers, 0x400 bytes (256 floats) each
constexpr uint64_t WP_BUF_IDS        = 0x8;       // u16[channels], 0xFFFF = none
constexpr uint64_t WP_SOUND_ID       = 0x34;      // u16, the station's sound id
constexpr uint64_t WP_CHANNELS       = 0x78;      // u16
constexpr uint64_t WP_LENGTH         = 0xD8;      // u32, samples

std::atomic<bool> g_started {false};
bool              g_mode_spotify = false;
std::atomic<bool> g_st_active {false}, g_st_open {false}, g_st_on {false};
std::atomic<bool> g_heard {false}; // the station is really playing: its wave player makes blocks
std::atomic<int>  g_st_tuned {-1}, g_st_target {-1}, g_st_count {0};
std::atomic<int64_t> g_open_at_ms {0};
std::atomic<uint64_t> g_name_obj {0}; // the replaced station's name text object (found by the scan)
std::atomic<uint64_t> g_show_obj {0}; // the talk show's line under the wheel

int64_t NowMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
std::atomic<bool>     g_hooked {false};
std::atomic<uint32_t> g_target {33};   // WKTT
std::atomic<uint64_t> g_silenced {0};  // blocks silenced (diagnostics)

// The club The Vault has several rooms. In some the music is a station, with songs of its own, that is not on the wheel;
// in another it is one DJ set of 2 h 47 min, in three tracks that play together. Spotify takes the place of all of them;
// while Spotify has nothing to play, the club keeps its own music. KYTY_RADIO_CLUB=0: off.
constexpr uint32_t    CLUB_STATIONS[]  = {0xAE41BFEE, 0x131E8287, 0x8F9989F8}; // names
constexpr int         CLUB_SET         = 3;          // the DJ set, after the stations
constexpr int         CLUB_SOURCES     = 4;
constexpr uint32_t    CLUB_SET_LENGTH  = 0x1CB0D940; // in samples; nothing else in the game is that long
constexpr float       CLUB_SET_GAIN    = 0.5f;       // the game plays it 6 dB louder than the stations
constexpr uint32_t    NO_SOUND_ID      = 0xFFFF;     // every sound that is not a station; stations too, while the game loads
std::atomic<uint32_t> g_club[CLUB_SET] = {NO_SOUND_ID, NO_SOUND_ID, NO_SOUND_ID}; // their sound ids
std::atomic<bool>     g_club_on {false};
std::atomic<uint32_t> g_club_heard {0};   // bit = source: which ones made a block since the last look
std::atomic<uint32_t> g_long_id {0}, g_long_length {0}; // another long piece the game plays: for the log
std::atomic<uint64_t> g_club_blocks {0};  // blocks its wave players made
std::atomic<bool>     g_club_ours {false}; // Spotify has something to play in it
std::atomic<int64_t>  g_sound_ms {-1000000}; // when Spotify last made a sound

// Another mod may play something of its own in the club (kyty_club_guest). It is asked for each block of 256 frames, 48 kHz
// stereo, only while the club is heard, on the game's audio thread: it must not wait for anything. It returns how loud the
// rest (Spotify or the club's own music) stays, 0 to 1. At 0 Spotify is paused.
using ClubGuest = float (*)(float* left, float* right);
std::atomic<ClubGuest> g_guest {nullptr};
std::atomic<bool>      g_guest_alone {false};
uint64_t              g_orig_generate = 0;

using GenerateFn = uint64_t KYTY_SYSV_ABI (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);


// ---- Spotify's audio into the game (KYTY_RADIO_INJECT, default on): Spotify plays into a null sink
// "kyty_spotify" (its stream is moved there; the sink goes away, and the stream back, when the game ends);
// parec reads its monitor as 48 kHz float stereo into a ring the audio thread takes 256-frame blocks from.
std::atomic<bool>     g_inject {false};
std::atomic<uint64_t> g_owner {0};
std::atomic<int64_t>  g_owner_ns {0};
constexpr uint32_t    RING_FRAMES = 16384; // power of two
float                 g_ring[RING_FRAMES * 2];
std::atomic<uint32_t> g_ring_w {0}, g_ring_r {0}; // frames written / read (wrapping)
std::atomic<uint32_t> g_underruns {0};

std::atomic<float>    g_gain {1.0f};         // Spotify's level into the game (KYTY_RADIO_GAIN, live file kyty-radio-gain.txt)
std::atomic<uint64_t> g_lvl_ours_sq {0}, g_lvl_ours_n {0};   // mean square x 1e9 / samples: injected
std::atomic<uint64_t> g_lvl_game_sq {0}, g_lvl_game_n {0};   // ... and the other stations' blocks

void Meter(const float* x, int n, std::atomic<uint64_t>& sq, std::atomic<uint64_t>& cnt) {
	double a = 0;
	for (int k = 0; k < n; k++) {
		a += static_cast<double>(x[k]) * x[k];
	}
	if (a > 0) { // silent blocks (paused, far away) do not count
		sq.fetch_add(static_cast<uint64_t>(a * 1e9), std::memory_order_relaxed);
		cnt.fetch_add(static_cast<uint64_t>(n), std::memory_order_relaxed);
	}
}

// Gain with a soft limit above 0.9 (no hard clipping when raised).
inline float Shape(float x, float g) {
	const float y = x * g, m = std::fabs(y);
	if (m <= 0.9f) {
		return y;
	}
	return std::copysign(0.9f + 0.1f * std::tanh((m - 0.9f) / 0.1f), y);
}

bool PopBlock(float (&b)[2][256]) {
	const uint32_t w = g_ring_w.load(std::memory_order_acquire);
	uint32_t       r = g_ring_r.load(std::memory_order_relaxed);
	if (w - r > 9600) { // more than 200 ms behind: keep 50 ms
		r = w - 2400;
	}
	if (w - r < 256) {
		g_underruns.fetch_add(1, std::memory_order_relaxed);
		return false;
	}
	for (int k = 0; k < 256; k++, r++) {
		const uint32_t i = (r & (RING_FRAMES - 1)) * 2;
		b[0][k]          = std::clamp(g_ring[i], -1.0f, 1.0f);
		b[1][k]          = std::clamp(g_ring[i + 1], -1.0f, 1.0f);
	}
	Meter(b[0], 256, g_lvl_ours_sq, g_lvl_ours_n);
	Meter(b[1], 256, g_lvl_ours_sq, g_lvl_ours_n);
	g_ring_r.store(r, std::memory_order_release);
	return true;
}

// One block of Spotify's audio for every player that needs it: the club and a car radio may play at once and have to
// carry the same sound. A player that already had the current block starts the next one.
// The club mixes like a DJ: over the end of a song comes a short piece, much quieter, and then the next song, so for
// seconds two or three players sound together (they come in that order, each ready some seconds before it sounds).
// Spotify goes from song to song: it stays with one until that one ends, and then takes the newest.
struct Share { // at the start and at the end of the block
	float mix[2] = {}; // how much of the club's sound is Spotify
	float part[2] = {1, 1}; // how much of Spotify this player carries
	float rest[2] = {1, 1}; // the level of everything but the guest
	bool  guest   = false;
};
struct Shared {
	std::atomic_flag busy = ATOMIC_FLAG_INIT; // held for less than a microsecond
	uint32_t         no   = 1;
	uint32_t         born = 0;
	int64_t          at   = 0;
	struct Player {
		uint64_t self    = 0;
		uint32_t no      = 0; // the last block it had
		uint32_t born    = 0;
		int      source  = -1; // of the club; -1 = the radio
		float    level   = 0;  // of its own sound, over the last half second
		bool     started = false; // it has made a sound: before that the game only has it ready
		uint32_t first = 0, last = 0; // the blocks of its first sound and its latest one
		bool     helps   = false;
		float    part[2] = {};
	} had[24];
	uint64_t lead[CLUB_SOURCES] = {}; // the player that carries Spotify in each room of the club
	float block[2][256] = {};
	bool  have          = false;
	float mix[2]        = {};
	float guest[2][256] = {};
	bool  has_guest     = false;
	float rest[2]       = {1, 1};
};
Shared g_shared;

// At each new block: how much of Spotify each player of one room carries.
void ShareOut(Shared& s, int source, uint32_t before) {
	Shared::Player *lead = nullptr, *newest = nullptr, *sounding = nullptr, *loudest = nullptr;
	for (auto& h: s.had) {
		if (h.source == source && h.no == before) {
			lead     = h.self == s.lead[source] ? &h : lead;
			newest   = newest == nullptr || h.born > newest->born ? &h : newest; // the newest, and the newest that has begun
			sounding = h.started && (sounding == nullptr || h.born > sounding->born) ? &h : sounding;
			loudest  = loudest == nullptr || h.level > loudest->level ? &h : loudest;
		}
	}
	if (source == CLUB_SET) { // the music is in one of the tracks; the other two are almost silent
		lead = lead == nullptr || loudest->level > 4 * lead->level ? loudest : lead;
	} else if (lead == nullptr || (lead->started && before - lead->last > 20 && newest->born > lead->born)) { // it ended (0.1 s quiet)
		lead = newest;
	} else if (sounding != nullptr && sounding->born > lead->born && (!lead->started || before - lead->first < 4700)) {
		lead = sounding; // what it had was the short piece (less than 25 s old), and now comes the song
	}
	s.lead[source] = lead != nullptr ? lead->self : 0;
	float rest     = 0;
	for (auto& h: s.had) {
		if (h.source != source) {
			continue;
		}
		h.part[0] = h.part[1];
		if (&h == lead) {
			continue;
		}
		const bool here = h.no == before;
		if (here && source != CLUB_SET && lead != nullptr && !lead->started && h.started && before - h.last <= 20) { // until the next song begins
			h.helps   = h.helps || h.part[0] == 0;
			h.part[1] = 1;
		} else {
			h.part[1] = here ? std::max(0.0f, h.part[0] - 1 / 37.0f) : 0.0f; // 0.2 s
		}
		rest += h.helps ? 0.0f : h.part[1];
		h.helps = h.helps && h.part[1] > 0;
	}
	if (lead != nullptr) {
		lead->helps   = false;
		lead->part[1] = std::max(0.0f, 1 - rest);
	}
}

// At each new block: the guest's piece, if the club is heard (a car radio alone also takes blocks).
void AskGuest(Shared& s, bool club) {
	const ClubGuest guest = g_guest.load(std::memory_order_acquire);
	s.has_guest           = guest != nullptr && club;
	s.rest[0]             = s.rest[1];
	s.rest[1]             = 1;
	if (s.has_guest) {
		std::memset(s.guest, 0, sizeof(s.guest));
		const float rest = guest(s.guest[0], s.guest[1]);
		s.rest[1]        = rest >= 0 && rest <= 1 ? rest : 1.0f;
	}
	if (club) {
		g_guest_alone.store(s.has_guest && s.rest[1] == 0, std::memory_order_relaxed);
	}
}

bool TakeBlock(uint64_t self, int64_t now_ns, int source, float level, float (&b)[2][256], float (&guest)[2][256], Share* share) {
	Shared& s = g_shared;
	while (s.busy.test_and_set(std::memory_order_acquire)) {
		__builtin_ia32_pause();
	}
	Shared::Player* mine = &s.had[0];
	for (auto& h: s.had) {
		if (h.self == self) {
			mine = &h;
			break;
		}
		if (static_cast<int32_t>(h.no - mine->no) < 0) { // else, the place of the one that has been away the longest
			mine = &h;
		}
	}
	if (mine->self != self || mine->source != source || s.no - mine->no > 100) { // new, or back after half a second
		*mine      = {};
		mine->self   = self;
		mine->no     = s.no - 1;
		mine->born   = ++s.born;
		mine->source = source;
	}
	if (mine->no == s.no || now_ns - s.at > 20000000) {
		const uint32_t before = s.no++;
		s.at     = now_ns;
		s.have   = PopBlock(s.block);
		s.mix[0] = s.mix[1];
		s.mix[1] = std::clamp(s.mix[1] + (g_club_ours.load(std::memory_order_relaxed) ? 0.025f : -0.025f), 0.0f, 1.0f); // 0.2 s
		for (int k = 0; k < CLUB_SOURCES; k++) {
			ShareOut(s, k, before);
		}
		AskGuest(s, source >= 0 || std::any_of(std::begin(s.had), std::end(s.had), [&](const auto& h) { return h.source >= 0 && before - h.no <= 2; }));
	}
	mine->no = s.no;
	mine->level += (level - mine->level) * 0.01f;
	if (level > 0) {
		mine->first   = mine->started ? mine->first : s.no;
		mine->last    = s.no;
		mine->started = true;
	}
	if (source >= 0) {
		const bool alone = std::none_of(std::begin(s.had), std::end(s.had), [&](const auto& h) {
			return &h != mine && h.source == source && s.no - h.no <= 1;
		});
		if (alone && mine->part[1] == 0) { // the first one in: all of it from the start
			mine->part[0] = mine->part[1] = 1;
		}
		*share = {{s.mix[0], s.mix[1]}, {mine->part[0], mine->part[1]}, {s.rest[0], s.rest[1]}, s.has_guest};
		if (s.has_guest) {
			std::memcpy(guest, s.guest, sizeof(guest));
		}
	}
	const bool have = s.have;
	if (have) {
		std::memcpy(b, s.block, sizeof(b));
	}
	s.busy.clear(std::memory_order_release);
	return have;
}

// Look-ahead peak limiter (stereo-linked): the gain goes down smoothly over the 5 ms before a peak and back up
// over ~150 ms, so loud bass is never clipped (clipping is what sounded "crunchy").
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

// KYTY_RADIO_SPEAKER=<speaker.sh>: the music comes from a Spotify Connect speaker of our own instead of the Spotify app.
const char* Speaker() {
	static const char* path = [] {
		const char* v = std::getenv("KYTY_RADIO_SPEAKER");
		return v != nullptr && *v != '\0' ? v : nullptr;
	}();
	return path;
}
std::atomic<bool> g_speaker_active {false}; // Spotify is playing on it (and not on another device)

void InjectThread(FILE* log) {
	// Sink + mover + cleanup, in a shell that outlives nothing: it ends (and unloads the sink) with the game.
	const std::string sh =
	    "P=" + std::to_string(getpid()) +
	    "; export LC_ALL=C; pactl list short sinks | grep -q kyty_spotify || "
	    "M=$(pactl load-module module-null-sink sink_name=kyty_spotify rate=48000 channels=2 "
	    "sink_properties=device.description=Kyty-Spotify); "
	    "while kill -0 $P 2>/dev/null; do "
	    "[ -z \"$KYTY_RADIO_SPEAKER\" ] && "
	    "for i in $(pactl list sink-inputs | awk '/^Sink Input #/{id=substr($3,2)} /application.name = \"Spotify\"/{print id}'); do "
	    "pactl move-sink-input $i kyty_spotify 2>/dev/null; done; sleep 2; done; "
	    "[ -n \"$M\" ] && pactl unload-module $M";
	pid_t pid = 0;
	{
		const char* argv[] = {"setsid", "sh", "-c", sh.c_str(), nullptr};
		posix_spawnp(&pid, "setsid", nullptr, nullptr, const_cast<char* const*>(argv), ChildEnv());
	}
	std::fprintf(log, "[Inject] Spotify routed into the game (sink kyty_spotify)\n");
	std::fflush(log);
	std::vector<float> buf(512 * 2);
	static Limiter     lim;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		FILE* p = popen("parec -d kyty_spotify.monitor --format=float32le --rate=48000 --channels=2 --raw "
		                "--latency-msec=10 2>/dev/null",
		                "r");
		if (p == nullptr) {
			continue;
		}
		size_t got = 0;
		while ((got = std::fread(buf.data(), sizeof(float) * 2, 512, p)) > 0) {
			uint32_t w = g_ring_w.load(std::memory_order_relaxed);
			const float gain = g_gain.load(std::memory_order_relaxed);
			float       peak = 0;
			for (size_t k = 0; k < got; k++, w++) {
				float l = buf[k * 2], r = buf[k * 2 + 1];
				peak = std::max({peak, std::fabs(l), std::fabs(r)});
				lim.Process(l, r, gain);
				const uint32_t i = (w & (RING_FRAMES - 1)) * 2;
				g_ring[i]        = l;
				g_ring[i + 1]    = r;
			}
			g_ring_w.store(w, std::memory_order_release);
			if (peak > 1e-4f) {
				g_sound_ms = NowMs();
			}
		}
		pclose(p);
	}
}

// Which of the club's musics a player belongs to; -1 = none.
int ClubSource(uint64_t self, uint32_t sound_id) {
	if (sound_id == NO_SOUND_ID || sound_id == 0 || sound_id == g_target.load(std::memory_order_relaxed) || !g_club_on.load(std::memory_order_relaxed)) {
		return -1;
	}
	for (int i = 0; i < CLUB_SET; i++) {
		if (sound_id == g_club[i].load(std::memory_order_relaxed)) {
			return i;
		}
	}
	const auto length = *reinterpret_cast<const volatile uint32_t*>(self + WP_LENGTH);
	if (length == CLUB_SET_LENGTH) {
		return CLUB_SET;
	}
	if (length > 48000u * 1200) {
		g_long_id.store(sound_id, std::memory_order_relaxed);
		g_long_length.store(length, std::memory_order_relaxed);
	}
	return -1;
}

// Runs on the game's audio thread: no allocation, no logging, no lock held for more than a moment.
uint64_t KYTY_SYSV_ABI GenerateFrameHook(uint64_t self, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5) {
	const uint64_t r = reinterpret_cast<GenerateFn>(g_orig_generate)(self, a1, a2, a3, a4, a5);
	if (self == 0) {
		return r;
	}
	const auto sound_id = *reinterpret_cast<const volatile uint16_t*>(self + WP_SOUND_ID);
	const int  source   = g_inject.load(std::memory_order_relaxed) ? ClubSource(self, sound_id) : -1;
	const bool club     = source >= 0;
	if (sound_id != g_target.load(std::memory_order_relaxed) && !club) {
		if (g_inject.load(std::memory_order_relaxed)) { // the other stations' level, to match ours to it
			const uint64_t mx = *reinterpret_cast<const volatile uint64_t*>(g_base + RVA_MIXER);
			const uint64_t pl = mx != 0 ? *reinterpret_cast<const volatile uint64_t*>(mx + MIXER_POOL) : 0;
			const auto     nc = *reinterpret_cast<const volatile uint16_t*>(self + WP_CHANNELS);
			for (uint16_t i = 0; pl != 0 && i < nc && i < 2; i++) {
				const auto id = *reinterpret_cast<const volatile uint16_t*>(self + WP_BUF_IDS + i * 2u);
				if (id != 0xFFFF) {
					Meter(reinterpret_cast<const float*>(pl + (static_cast<uint64_t>(id) << 10u)), 256, g_lvl_game_sq, g_lvl_game_n);
				}
			}
		}
		return r;
	}
	const uint64_t mixer = *reinterpret_cast<const volatile uint64_t*>(g_base + RVA_MIXER);
	if (mixer == 0) {
		return r;
	}
	const uint64_t pool = *reinterpret_cast<const volatile uint64_t*>(mixer + MIXER_POOL);
	const auto     n    = *reinterpret_cast<const volatile uint16_t*>(self + WP_CHANNELS);
	if (pool == 0 || n == 0 || n > 16) {
		return r;
	}
	// With injection, one wave player of the station (the owner) plays Spotify's audio; the others are silent
	// (copies of one station would add up). Ownership passes on after 20 ms without a call.
	float block[2][256], guest[2][256];
	Share share;
	bool  have = false;
	if (g_inject.load(std::memory_order_relaxed)) {
		struct timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		const int64_t  now_ns = static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
		const uint64_t owner  = g_owner.load(std::memory_order_relaxed);
		if (club) {
			const auto id  = *reinterpret_cast<const volatile uint16_t*>(self + WP_BUF_IDS);
			const auto own = reinterpret_cast<const float*>(pool + (static_cast<uint64_t>(id) << 10u));
			float      level = 0; // 0 = silent
			for (int k = 0; id != 0xFFFF && k < 256; k++) {
				level += std::fabs(own[k]) > 1e-5f ? own[k] * own[k] : 0.0f;
			}
			have = TakeBlock(self, now_ns, source, level / 256, block, guest, &share);
			g_club_blocks.fetch_add(1, std::memory_order_relaxed);
			g_club_heard.fetch_or(1u << source, std::memory_order_relaxed);
			if (share.mix[0] == 0 && share.mix[1] == 0 && !share.guest && share.rest[0] == 1) { // the club's own music
				return r;
			}
		} else if (owner == self || now_ns - g_owner_ns.load(std::memory_order_relaxed) > 20000000) {
			g_owner.store(self, std::memory_order_relaxed);
			g_owner_ns.store(now_ns, std::memory_order_relaxed);
			have = TakeBlock(self, now_ns, -1, 0, block, guest, &share);
		}
	}
	for (uint16_t i = 0; i < n; i++) {
		const auto id = *reinterpret_cast<const volatile uint16_t*>(self + WP_BUF_IDS + i * 2u);
		if (id == 0xFFFF) {
			continue;
		}
		auto* out = reinterpret_cast<float*>(pool + (static_cast<uint64_t>(id) << 10u));
		if (club) {
			for (int k = 0; k < 256; k++) {
				const float t    = static_cast<float>(k) / 256.0f;
				const float m    = share.mix[0] + (share.mix[1] - share.mix[0]) * t;
				const float part = share.part[0] + (share.part[1] - share.part[0]) * t;
				const float ours = !have ? 0.0f : n == 2 ? block[i][k] : 0.5f * (block[0][k] + block[1][k]);
				const float gain = source == CLUB_SET ? CLUB_SET_GAIN : 1.0f;
				out[k]           = out[k] * (1 - m) + ours * m * part * gain;
				if (share.guest || share.rest[0] != 1) {
					const float theirs = !share.guest ? 0.0f : n == 2 ? guest[i][k] : 0.5f * (guest[0][k] + guest[1][k]);
					out[k]             = Shape(out[k] * (share.rest[0] + (share.rest[1] - share.rest[0]) * t) + theirs * part * gain, 1.0f);
				}
			}
		} else if (!have) {
			std::memset(out, 0, 0x400);
		} else if (n == 2) {
			std::memcpy(out, block[i], 0x400);
		} else {
			for (int k = 0; k < 256; k++) {
				out[k] = 0.5f * (block[0][k] + block[1][k]);
			}
		}
	}
	if (!club) {
		g_silenced.fetch_add(1, std::memory_order_relaxed);
	}
	return r;
}

// Readable mappings of this process, from /proc/self/maps (refreshed when an address is not found,
// at most once a second). A hint only: what it lists may be gone already, see GuestCopy.
struct Region {
	uint64_t start, end;
};
std::vector<Region> g_regions;
std::mutex          g_regions_lock; // the watcher and the text scan both read the map
std::chrono::steady_clock::time_point g_regions_at {};

void RefreshRegions() {
	g_regions.clear();
	FILE* f = std::fopen("/proc/self/maps", "r");
	if (f == nullptr) {
		return;
	}
	char line[512];
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		unsigned long long a = 0, b = 0;
		char               perms[8] = {};
		if (std::sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && perms[0] == 'r') {
			g_regions.push_back({a, b});
		}
	}
	std::fclose(f);
	g_regions_at = std::chrono::steady_clock::now();
}

bool Readable(uint64_t addr, size_t size) {
	std::scoped_lock guard(g_regions_lock);
	for (int pass = 0; pass < 2; pass++) {
		for (const auto& r: g_regions) {
			if (addr >= r.start && addr + size <= r.end) {
				return true;
			}
		}
		if (pass == 0 && std::chrono::steady_clock::now() - g_regions_at > std::chrono::seconds(1)) {
			RefreshRegions();
		} else {
			break;
		}
	}
	return false;
}

// Copies guest memory through a pipe: an unmapped address gives EFAULT instead of a crash, and unlike
// process_vm_readv it works on memory shared with the GPU (the kernel faults it in, it does not pin it).
struct SafeCopy {
	int fd[2] = {-1, -1};
	SafeCopy() {
		if (pipe2(fd, O_CLOEXEC | O_NONBLOCK) == 0) {
			fcntl(fd[1], F_SETPIPE_SZ, 1 << 20);
		}
	}
	~SafeCopy() {
		for (int f: fd) {
			if (f >= 0) {
				close(f);
			}
		}
	}
	// Up to 1 MiB, from one address to another; false if any of it is not mapped.
	bool Copy(void* to, const void* from, size_t n) {
		if (fd[0] < 0) {
			return false;
		}
		const ssize_t w = write(fd[1], from, n);
		if (w <= 0) {
			return false;
		}
		size_t got = 0;
		while (got < static_cast<size_t>(w)) {
			const ssize_t r = read(fd[0], static_cast<char*>(to) + got, static_cast<size_t>(w) - got);
			if (r <= 0) {
				break;
			}
			got += static_cast<size_t>(r);
		}
		for (size_t left = static_cast<size_t>(w) - got; left > 0;) { // nothing may stay behind in the pipe
			char          rest[4096];
			const ssize_t r = read(fd[0], rest, std::min(left, sizeof(rest)));
			if (r <= 0) {
				break;
			}
			left -= static_cast<size_t>(r);
		}
		return got == n;
	}
	bool Read(uint64_t addr, void* out, size_t n) { return Copy(out, reinterpret_cast<const void*>(addr), n); }
};

// The game can free memory at any moment (it does while loading), so nothing is read or written on the word of
// an earlier look at the map.
bool GuestCopy(void* to, const void* from, size_t n) {
	static SafeCopy   copy;
	static std::mutex lock;
	std::scoped_lock  guard(lock);
	return copy.Copy(to, from, n);
}

int g_peek_fail = 0;

// Reads guest memory without faulting: an invalid address returns false.
template <typename T>
bool Peek(uint64_t addr, T* out) {
#if defined(__linux__)
	if (addr < 0x10000) {
		g_peek_fail++;
		return false;
	}
	iovec local {out, sizeof(T)};
	iovec remote {reinterpret_cast<void*>(addr), sizeof(T)};
	if (process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(sizeof(T))) {
		return true;
	}
	if (GuestCopy(out, reinterpret_cast<const void*>(addr), sizeof(T))) {
		return true;
	}
	g_peek_fail++;
	return false;
#else
	(void)addr;
	(void)out;
	return false;
#endif
}

FILE* OpenLog() {
	const char* r    = std::getenv("XDG_RUNTIME_DIR");
	std::string path = std::string(r != nullptr && *r != '\0' ? r : "/tmp") + "/kyty-radio.log";
	return std::fopen(path.c_str(), "a");
}

bool Writable(uint64_t addr) {
	FILE* f = std::fopen("/proc/self/maps", "r");
	if (f == nullptr) {
		return false;
	}
	char line[512];
	bool w = false;
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		unsigned long long a = 0, b = 0;
		char               perms[8] = {};
		if (std::sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && addr >= a && addr + 8 <= b) {
			w = perms[1] == 'w';
			break;
		}
	}
	std::fclose(f);
	return w;
}

// Swaps vtable slot 0 once it holds the expected GenerateFrame (the version check).
bool TryInstallHook(FILE* log) {
	const uint64_t slot     = g_base + RVA_WAVE_VTABLE;
	const uint64_t expected = g_base + RVA_GENERATEFRAME;
	uint64_t       cur      = 0;
	if (!Peek(slot, &cur)) {
		return false;
	}
	if (cur != expected) {
		static bool said = false;
		if (!said) {
			std::fprintf(log, "[Radio] vtable slot 0 = 0x%llx, expected 0x%llx: not hooking (other game version?)\n",
			             static_cast<unsigned long long>(cur), static_cast<unsigned long long>(expected));
			std::fflush(log);
			said = true;
		}
		return false;
	}
	if (!Writable(slot)) {
		const uint64_t page = slot & ~0xFFFull;
		if (mprotect(reinterpret_cast<void*>(page), 0x2000, PROT_READ | PROT_WRITE) != 0) {
			std::fprintf(log, "[Radio] vtable not writable (errno %d): not hooking\n", errno);
			std::fflush(log);
			return false;
		}
	}
	g_orig_generate = cur;
	__atomic_store_n(reinterpret_cast<uint64_t*>(slot), reinterpret_cast<uint64_t>(&GenerateFrameHook), __ATOMIC_SEQ_CST);
	g_hooked = true;
	std::fprintf(log, "[Radio] GenerateFrame hooked: station %u is muted\n", g_target.load());
	if (const char* e = std::getenv("KYTY_RADIO_INJECT"); e == nullptr || std::strcmp(e, "0") != 0) {
		g_inject = true;
		if (const char* g = std::getenv("KYTY_RADIO_GAIN"); g != nullptr && std::atof(g) > 0) {
			g_gain = static_cast<float>(std::atof(g));
		}
		std::thread(InjectThread, log).detach();
	}
	std::fflush(log);
	return true;
}

void Playerctl(const char* verb) {
#if defined(__linux__)
	const char* speaker = Speaker();
	if (speaker != nullptr && !g_speaker_active.load()) {
		return; // the music plays on another device: leave it there
	}
	const char* app[] = {"playerctl", "-p", "spotify", verb, nullptr};
	const char* spk[] = {speaker, "ctl", verb, nullptr};
	const char** argv = speaker != nullptr ? spk : app;
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
	pid_t pid = 0;
	if (posix_spawnp(&pid, argv[0], &fa, nullptr, const_cast<char* const*>(argv), ChildEnv()) == 0) {
		int st = 0;
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
		}
	}
	posix_spawn_file_actions_destroy(&fa);
#else
	(void)verb;
#endif
}

struct Tuned {
	uint64_t mgr = 0, station = 0, asset = 0;
	uint16_t sound_id = 0xFFFF;
	uint32_t hash = 0, wheel = 0xFFFFFFFF;
	uint8_t  radio_on = 0xFF;
	bool operator==(const Tuned& o) const {
		return mgr == o.mgr && station == o.station && sound_id == o.sound_id && hash == o.hash && radio_on == o.radio_on;
	}
};

Tuned ReadTuned() {
	Tuned t;
	if (!Peek(g_base + RVA_RADIO_MGR, &t.mgr) || t.mgr == 0) {
		return t;
	}
	Peek(t.mgr + MGR_RADIO_ON, &t.radio_on);
	if (!Peek(t.mgr + MGR_TUNED, &t.station) || t.station == 0) {
		return t;
	}
	Peek(t.station + ST_SOUND_ID, &t.sound_id);
	if (Peek(t.station + ST_ASSET, &t.asset) && t.asset != 0) {
		Peek(t.asset + ASSET_NAME_HASH, &t.hash);
		Peek(t.asset + ASSET_WHEEL_POS, &t.wheel);
	}
	return t;
}

// The callback list: tries the layouts the notes allow ({cap,count,entries} at +0xD78+0x10, or behind a
// pointer at +0xD78) and entries inline or as pointers. Logs which one matched, once.
int g_cb_layout = -1;
bool WheelOpen(uint64_t mgr, FILE* log) {
	const uint64_t vt = g_base + RVA_CALLBACK_VT;
	for (int layout = 0; layout < 4; layout++) {
		if (g_cb_layout >= 0 && layout != g_cb_layout) {
			continue;
		}
		uint64_t list = 0;
		if (layout < 2) {
			list = mgr + MGR_CALLBACKS + 0x10;
		} else {
			uint64_t p = 0;
			if (!Peek(mgr + MGR_CALLBACKS, &p) || p == 0) {
				continue;
			}
			list = p + 0x10;
		}
		uint32_t count = 0;
		uint64_t entries = 0;
		if (!Peek(list + 4, &count) || !Peek(list + 8, &entries) || entries == 0 || count > 64) {
			continue;
		}
		for (uint32_t i = 0; i < count; i++) {
			uint64_t e = 0;
			if ((layout & 1) == 0) {
				if (!Peek(entries + i * 8ull, &e) || e == 0) {
					continue;
				}
			} else {
				e = entries + i * 0x20ull;
			}
			uint64_t v = 0;
			int32_t  kind = 0;
			if (Peek(e, &v) && v == vt && Peek(e + 8, &kind) && kind == 1) {
				if (g_cb_layout < 0) {
					g_cb_layout = layout;
					std::fprintf(log, "[Radio] wheel callback found (layout %d)\n", layout);
					std::fflush(log);
				}
				return true;
			}
		}
	}
	return false;
}

// The thread inherits Kyty's own three CPUs, which are full in the city: run on any CPU, only when it is idle.
void RunInBackground() {
	cpu_set_t all;
	CPU_ZERO(&all);
	for (long i = 0, n = sysconf(_SC_NPROCESSORS_CONF); i < n && i < CPU_SETSIZE; i++) {
		CPU_SET(i, &all);
	}
	sched_setaffinity(0, sizeof(all), &all);
	const sched_param p {};
	pthread_setschedparam(pthread_self(), SCHED_IDLE, &p);
}

// One-off, read-only: finds text objects {text vtable, char*} in guest memory and logs those whose string
// mentions the given words, and hash-table slots {u32 hash, u32, u64 object} for the station's name hash.
void ScanTexts(FILE* log, uint32_t name_hash) {
	const uint64_t vt = g_base + RVA_TEXT_VT;
	FILE*          m  = std::fopen("/proc/self/maps", "r");
	if (m == nullptr) {
		return;
	}
	struct R {
		uint64_t a, b;
	};
	std::vector<R> rs;
	char           line[512];
	while (std::fgets(line, sizeof(line), m) != nullptr) {
		unsigned long long a = 0, b = 0;
		char               perms[8] = {};
		if (std::sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && perms[0] == 'r' && perms[1] == 'w' &&
		    a >= 0x100000000ull && b <= 0x7E0000000000ull && std::strstr(line, ".so") == nullptr &&
		    std::strstr(line, "[") == nullptr) {
			rs.push_back({a, b});
		}
	}
	std::fclose(m);
	SafeCopy               rd;
	std::vector<uint64_t>  buf((1u << 20) / 8);
	const auto             t0      = std::chrono::steady_clock::now();
	uint64_t               scanned = 0, skipped = 0;
	int                    objects = 0, printed = 0;
	const char*            words[] = {"NSLV", "Brick", "BRICK", "OPINI", "WKTT"};
	auto read_str = [&rd](uint64_t p, char* out, size_t cap) {
		out[0] = 0;
		for (size_t i = 0; i + 1 < cap; i++) {
			if (!rd.Read(p + i, &out[i], 1) || out[i] == 0) {
				out[i] = 0;
				return;
			}
		}
		out[cap - 1] = 0;
	};
	for (const auto& r: rs) {
		for (uint64_t p = r.a; p < r.b; p += (1u << 20)) {
			const size_t n = static_cast<size_t>(std::min<uint64_t>(1u << 20, r.b - p));
			if (!rd.Read(p, buf.data(), n)) {
				skipped += n;
				continue;
			}
			scanned += n;
			for (size_t i = 0; i + 1 < n / 8; i++) {
				const uint64_t q = buf[i];
				if (q == vt) {
					objects++;
					char str[96];
					read_str(buf[i + 1], str, sizeof(str));
					if (std::strcmp(str, "La opini\xc3\xb3n de Brick") == 0) {
						g_show_obj = p + i * 8;
					}
					for (const char* wd: words) {
						if (std::strstr(str, wd) != nullptr && printed < 80) {
							std::fprintf(log, "[Radio] text object 0x%llx -> \"%s\"\n", static_cast<unsigned long long>(p + i * 8), str);
							printed++;
							break;
						}
					}
				} else if (static_cast<uint32_t>(q) == name_hash && printed < 80) {
					uint64_t ovt = 0;
					if (rd.Read(buf[i + 1], &ovt, 8) && ovt == vt) {
						uint64_t sp = 0;
						char     str[96] = {};
						if (rd.Read(buf[i + 1] + 8, &sp, 8)) {
							read_str(sp, str, sizeof(str));
						}
						g_name_obj = buf[i + 1];
						std::fprintf(log, "[Radio] name-hash slot 0x%llx -> object 0x%llx \"%s\"\n",
						             static_cast<unsigned long long>(p + i * 8), static_cast<unsigned long long>(buf[i + 1]), str);
						printed++;
					}
				}
			}
		}
	}
	std::fprintf(log, "[Radio] text scan: %zu regions, %llu MiB read, %llu MiB unreadable, %d text objects, %.1f s\n",
	             rs.size(), static_cast<unsigned long long>(scanned >> 20), static_cast<unsigned long long>(skipped >> 20),
	             objects, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
	std::fflush(log);
}

bool CaptureBig(const char* const* argv, std::string* out, size_t cap, int timeout_ms = 7000);

// Runs argv (no shell) and returns its stdout (at most 4 KiB, 1 s).
bool Capture(const char* const* argv, std::string* out) {
	return CaptureBig(argv, out, 4096, 1000);
}

bool CaptureBig(const char* const* argv, std::string* out, size_t cap, int timeout_ms) {
	int fds[2];
	if (pipe2(fds, O_CLOEXEC) != 0) {
		return false;
	}
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
	posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
	pid_t pid = 0;
	const int rc = posix_spawnp(&pid, argv[0], &fa, nullptr, const_cast<char* const*>(argv), ChildEnv());
	posix_spawn_file_actions_destroy(&fa);
	close(fds[1]);
	if (rc != 0) {
		close(fds[0]);
		return false;
	}
	std::string data;
	char        b[1024];
	for (;;) {
		pollfd pf {fds[0], POLLIN, 0};
		if (poll(&pf, 1, timeout_ms) <= 0) {
			kill(pid, SIGKILL);
			break;
		}
		const ssize_t n = read(fds[0], b, sizeof(b));
		if (n <= 0) {
			break;
		}
		if (data.size() > cap) {
			kill(pid, SIGKILL);
			break;
		}
		data.append(b, static_cast<size_t>(n));
	}
	close(fds[0]);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
	}
	*out = std::move(data);
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

// Spotify's Linux client puts only the main artist in MPRIS. The track's public page lists them all
// (<meta name="music:musician_description" content="A, B">); fetched once per track, in the background.
std::string HtmlUnescape(const std::string& in) {
	static const std::pair<const char*, const char*> ents[] = {{"&amp;", "&"}, {"&quot;", "\""}, {"&#x27;", "'"},
	                                                           {"&#39;", "'"}, {"&lt;", "<"}, {"&gt;", ">"}};
	std::string out;
	for (size_t i = 0; i < in.size();) {
		bool hit = false;
		for (const auto& [e, r]: ents) {
			if (in.compare(i, std::strlen(e), e) == 0) {
				out += r;
				i += std::strlen(e);
				hit = true;
				break;
			}
		}
		if (!hit) {
			out += in[i++];
		}
	}
	return out;
}

std::mutex  g_artists_lock;
std::string g_artists_id, g_artists_val; // track id -> all artists ("" while fetching or on failure)
bool        g_artists_busy = false;

std::string AllArtists(const std::string& trackid, FILE* log) {
	const std::string prefix = "/com/spotify/track/";
	if (trackid.compare(0, prefix.size(), prefix) != 0) {
		return {};
	}
	const std::string id = trackid.substr(prefix.size());
	if (id.size() != 22 || !std::all_of(id.begin(), id.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; })) {
		return {};
	}
	std::lock_guard lk(g_artists_lock);
	if (g_artists_id == id) {
		return g_artists_val;
	}
	if (g_artists_busy) {
		return {};
	}
	g_artists_id   = id;
	g_artists_val  = {};
	g_artists_busy = true;
	std::thread([id, log] {
		const std::string url    = "https://open.spotify.com/track/" + id;
		const char*       argv[] = {"curl", "-s", "-L", "-m", "6", "--max-filesize", "4000000", "-A", "Mozilla/5.0", "-r", "0-65535",
		                            url.c_str(), nullptr};
		std::string page;
		CaptureBig(argv, &page, 256 * 1024);
		std::string val;
		const std::string key = "name=\"music:musician_description\" content=\"";
		if (const auto a = page.find(key); a != std::string::npos) {
			const auto b = page.find('"', a + key.size());
			if (b != std::string::npos) {
				val = HtmlUnescape(page.substr(a + key.size(), b - a - key.size()));
			}
		}
		std::lock_guard lk2(g_artists_lock);
		if (g_artists_id == id) {
			g_artists_val = val;
		}
		g_artists_busy = false;
		std::fprintf(log, "[Radio] artists for %s: \"%s\"\n", id.c_str(), val.c_str());
		std::fflush(log);
	}).detach();
	return {};
}

// The game's text markup starts with '~': keep it out of song names; collapse control characters and spaces;
// cut at max bytes on a UTF-8 boundary.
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

std::atomic<bool>     g_has_song {false};   // playing
std::atomic<bool>     g_has_track {false};  // playing or paused
std::atomic<int64_t>  g_label_ms {0};       // when the wheel last built our station's label
std::atomic<bool>     g_label_line {false}; // whether that label had the (small) segment line
std::atomic<int64_t>  g_copy_event_ms {0};  // when the UI may have made a new copy of the line (label, show start)
std::atomic<uint64_t> g_line_obj_for_hook {0}; // the line's text object, for the lookup hook
std::mutex            g_line_lock;
std::string           g_line_now; // the line (song~n~artists) as written to the text object
std::atomic<uint32_t> g_target_hash {0};
std::atomic<int>      g_target_index {-1};  // index in the radio list (radio_mgr+0x40)
std::atomic<int>      g_text_gen {0};       // bumped on each wheel text change

// Two buffers that are never freed: the game may still read the old one while the new one is pointed to.
char        g_text_buf[2][512];
char        g_line_buf[2][512];
int         g_text_slot = 0;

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

// The song goes in the two small lines under the name, as on the other stations (see SongTitleHook).
// Off (KYTY_RADIO_LINE=0, or the hooks could not be placed): all in the name, as in 1.0.
struct GameText { // as the game's own {vtable, string}
	uint64_t                 vtable = 0;
	std::atomic<const char*> str {""};
};
struct SongTexts {
	GameText title, artist;
	char     title_buf[512], artist_buf[512];
};
SongTexts             g_song[4];    // the last songs, in turn: the game may still be reading the one before
std::atomic<uint32_t> g_song_no {0}; // the song to show is g_song[this % 4], 0 = none
constexpr uint32_t APP_NAME_HASH = 0x5C0771F1; // the phone app's name, a text of ours (see phone.inl)
GameText          g_app_name;
std::atomic<bool> g_line_mode {false};

bool PointText(uint64_t obj, const char* str) {
	uint64_t vt = 0, cur = 0;
	if (obj == 0 || !Peek(obj, &vt) || vt != g_base + RVA_TEXT_VT || !Peek(obj + 8, &cur)) {
		return false;
	}
	if (cur != reinterpret_cast<uint64_t>(str)) {
		__atomic_store_n(reinterpret_cast<uint64_t*>(obj + 8), reinterpret_cast<uint64_t>(str), __ATOMIC_SEQ_CST);
	}
	return true;
}

// What Spotify is playing, from the app (playerctl) or from the speaker (its events, see SpeakerThread).
struct Track {
	std::string title, artist, id, cover;
	bool        playing = false;
};
// The rest of what the phone app shows (see phone.inl).
struct Player {
	int64_t     position_ms = 0, duration_ms = 0, at_ms = 0; // the position, and when it was that (NowMs)
	int         volume  = 100;
	bool        shuffle = false;
	std::string repeat  = "off"; // or context, track
	std::string context;         // the playlist or album it plays from
};
std::mutex g_track_lock;
Track      g_track;
Player     g_player;

bool ReadTrack(Track* t) {
	if (Speaker() != nullptr) {
		std::lock_guard lk(g_track_lock);
		*t = g_track;
		return g_speaker_active.load() && !t->title.empty();
	}
	const char* argv[] = {"playerctl", "-p", "spotify", "metadata", "--format",
	                      "{{xesam:title}}\t{{xesam:artist}}\t{{mpris:trackid}}\t{{status}}\t{{mpris:artUrl}}", nullptr};
	std::string out;
	if (!Capture(argv, &out)) {
		return false;
	}
	while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) {
		out.pop_back();
	}
	std::string f[5];
	size_t      at = 0;
	for (auto& v: f) {
		const auto tab = out.find('\t', at);
		v              = out.substr(at, tab == std::string::npos ? std::string::npos : tab - at);
		if (tab == std::string::npos) {
			break;
		}
		at = tab + 1;
	}
	*t = {f[0], f[1], f[2], f[4], f[3] == "Playing"};
	return true;
}

// Station name, song and artists into the station's name object ("name~n~title~n~artist"), every 0.5 s.
void UpdateTexts(FILE* log) {
	static std::string last, last_line;
	static auto        next = std::chrono::steady_clock::time_point {};
	const uint64_t     obj  = g_name_obj.load();
	static bool        was_on = false;
	// The player's radio is on, or ours plays on another one: a car they are a passenger in, a radio in the street...
	const bool on = g_st_on.load() || (g_line_mode.load() && g_heard.load());
	if (std::chrono::steady_clock::now() < next && on == was_on) {
		return;
	}
	was_on = on;
	next   = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
	Track       now;
	std::string title, artist;
	bool        playing = false;
	if (ReadTrack(&now)) {
		title   = now.title;
		artist  = now.artist;
		playing = now.playing;
		if (const std::string all = Speaker() != nullptr ? std::string() : AllArtists(now.id, log); !all.empty()) {
			artist = all;
		}
	}
	g_has_song  = !title.empty() && playing;
	g_has_track = !title.empty();
	if (!was_on) { // radio off: only the station name, no song
		title.clear();
		artist.clear();
	}
	const char* name = std::getenv("KYTY_RADIO_NAME");
	// As the game lays it out: the station name (large) in the name object; song and artists (two smaller lines)
	// in the line under it, which on this talk station holds the show's name. Without that object yet,
	// everything goes in the name object.
	const uint64_t show    = g_show_obj.load();
	std::string       sname = WheelField(name != nullptr && *name != '\0' ? name : "SPOTIFY", 40);
	{ // test hook: $XDG_RUNTIME_DIR/kyty-radio-name.txt replaces the station name while it exists
		const char*       rt = std::getenv("XDG_RUNTIME_DIR");
		const std::string f  = std::string(rt != nullptr ? rt : "/tmp") + "/kyty-radio-name.txt";
		if (FILE* t = std::fopen(f.c_str(), "rb"); t != nullptr) {
			char   b[100] = {};
			size_t n      = std::fread(b, 1, sizeof(b) - 1, t);
			std::fclose(t);
			while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r')) {
				b[--n] = 0;
			}
			sname = b;
		}
	}
	const bool        small = g_line_mode.load();
	std::string       line, by;
	if (!title.empty()) {
		line = WheelField(title, 120);
	}
	if (!artist.empty()) {
		// The game's style: "A, B, C & D", the whole list (it wraps long lines itself).
		std::string a = artist;
		if (const auto comma = a.rfind(", "); Speaker() == nullptr && comma != std::string::npos) {
			a = a.substr(0, comma) + " & " + a.substr(comma + 2);
		}
		by = WheelField(a, 300);
		line += (line.empty() ? "" : "~n~") + by;
	}
	{ // test hook: $XDG_RUNTIME_DIR/kyty-radio-line.txt replaces the line verbatim while it exists
		const char* rt = std::getenv("XDG_RUNTIME_DIR");
		const std::string f = std::string(rt != nullptr ? rt : "/tmp") + "/kyty-radio-line.txt";
		if (FILE* t = std::fopen(f.c_str(), "rb"); t != nullptr) {
			char   b[400] = {};
			size_t n      = std::fread(b, 1, sizeof(b) - 1, t);
			std::fclose(t);
			while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r')) {
				b[--n] = 0;
			}
			line = b;
		}
	}
	// Invisible padding (~s~ draws nothing): the wheel copies the line on tuning in, sized to it; the padding
	// leaves room to rewrite that copy with longer songs later.
	if (!line.empty()) {
		while (line.size() + 3 <= 300) {
			line += "~s~";
		}
	}
	// The segment line shows only while WKTT's segment has one (its show). The last label the wheel built tells:
	// with it, the song goes in that small line; without it, in the name (so it always shows).
	std::string bare = line;
	while (bare.size() >= 3 && bare.compare(bare.size() - 3, 3, "~s~") == 0) {
		bare.resize(bare.size() - 3);
	}
	// The song always goes in the name (large): the segment line shows only during WKTT's show, and the wheel
	// decides the name and that line at different moments, so splitting them showed the song twice at times.
	const std::string text = bare.empty() || small ? sname : sname + "~n~" + bare;
	line.clear(); // the show's line stays empty
	static std::string last_song;
	if (small && bare != last_song) {
		last_song = bare;
		if (title.empty()) {
			g_song_no = 0;
		} else {
			static uint32_t no = 0;
			SongTexts&      t  = g_song[++no % std::size(g_song)];
			std::snprintf(t.title_buf, sizeof(t.title_buf), "%s", WheelField(title, 120).c_str());
			std::snprintf(t.artist_buf, sizeof(t.artist_buf), "%s", GameUpper(by).c_str()); // the game writes them so
			t.title.vtable = t.artist.vtable = g_base + RVA_TEXT_VT;
			t.title.str                      = t.title_buf;
			t.artist.str                     = t.artist_buf;
			g_song_no                        = no;
		}
		std::fprintf(log, "[Radio] song lines: \"%s\"\n", bare.c_str());
		std::fflush(log);
	}
	if (text != last || line != last_line) {
		last        = text;
		last_line   = line;
		g_text_slot ^= 1;
		std::snprintf(g_text_buf[g_text_slot], sizeof(g_text_buf[0]), "%s", text.c_str());
		std::snprintf(g_line_buf[g_text_slot], sizeof(g_line_buf[0]), "%s", line.c_str());
		g_text_gen++;
		std::fprintf(log, "[Radio] wheel text: \"%s\"\n", g_text_buf[g_text_slot]);
		std::fflush(log);
	}
	{
		std::lock_guard lk(g_line_lock);
		g_line_now = show != 0 ? line : std::string();
	}
	g_line_obj_for_hook = show;
	if (obj == 0) {
		return;
	}
	if (!PointText(obj, g_text_buf[g_text_slot])) {
		std::fprintf(log, "[Radio] name object 0x%llx is no longer a text object; scanning again later\n",
		             static_cast<unsigned long long>(obj));
		std::fflush(log);
		g_name_obj = 0;
	}
	if (show != 0 && !PointText(show, g_line_buf[g_text_slot])) {
		std::fprintf(log, "[Radio] show line object 0x%llx went away\n", static_cast<unsigned long long>(show));
		std::fflush(log);
		g_show_obj = 0;
		last.clear();
	}
}

// ---- Station icon: the game's own 256x256 BC7 texture for the station, rewritten in place ----
// Chain (radio305 notes, 01.002.001): radio_mgr.ui (+0x8, count u16 at +0x10) = {u32 hash, u32 text, u64 icon key,
// u64}; icon index buckets/counts/pages; row+6 = slot index; slot = {u64 texture, .., u16 use at +0xC};
// texture = {vtable, u32 tile size 0x1000, u16 tiles 16, .., +0x18 pixels, +0x54 u32 bytes 0x10000}.
uint64_t RVA_ICON_BUCKETS = 0xE379C10;
uint64_t RVA_ICON_COUNTS  = 0xE377C00;
uint64_t RVA_ICON_PAGES   = 0xE376C00;
uint64_t RVA_ICON_SLOTS   = 0xE76F230;
uint64_t RVA_ICON_TEX_VT  = 0xA398C50;
constexpr size_t   ICON_BYTES       = 0x10000;

void ListIconSlots(FILE* log) {
	uint64_t slots = 0;
	if (!Peek(g_base + RVA_ICON_SLOTS, &slots) || slots == 0) {
		std::fprintf(log, "[Icon] slot table missing\n");
		return;
	}
	int found = 0;
	for (uint32_t i = 0; i < 4096; i++) {
		uint64_t tex = 0, vt = 0, px = 0;
		uint16_t use0 = 0, use2 = 0;
		if (!Peek(slots + (static_cast<uint64_t>(i) << 4), &tex)) {
			break;
		}
		Peek(slots + (static_cast<uint64_t>(i) << 4) + 0xC, &use0);
		Peek(slots + (static_cast<uint64_t>(i) << 4) + 0xE, &use2);
		if (tex != 0 && Peek(tex, &vt) && vt == g_base + RVA_ICON_TEX_VT) {
			Peek(tex + 0x18, &px);
			if (found < 64) {
				std::fprintf(log, "[Icon] slot %u tex 0x%llx use %u/%u px 0x%llx\n", i, static_cast<unsigned long long>(tex), use0, use2,
				             static_cast<unsigned long long>(px));
			}
			found++;
		}
	}
	std::fprintf(log, "[Icon] %d resident icon textures\n", found);
	std::fflush(log);
}

// Icon textures come in two formats: 256x256 BC7 (16 tiles, 64 KB) and 256x256 BC1 (8 tiles, 32 KB; WKTT's).
std::atomic<uint32_t> g_icon_bytes {0};

uint64_t FindIconPixels(uint64_t mgr, uint32_t hash, FILE* log, bool verbose) {
	uint64_t ui = 0;
	uint16_t n  = 0;
	if (!Peek(mgr + 0x8, &ui) || !Peek(mgr + 0x10, &n) || ui == 0) {
		return 0;
	}
	uint64_t key = 0;
	for (uint32_t i = 0; i < n && i < 256; i++) {
		uint32_t h = 0;
		if (Peek(ui + i * 0x18ull, &h) && h == hash) {
			Peek(ui + i * 0x18ull + 8, &key);
			break;
		}
	}
	if (key == 0) {
		if (verbose) {
			std::fprintf(log, "[Icon] no ui entry for 0x%08x (%u entries)\n", hash, n);
		}
		return 0;
	}
	uint64_t bucket = 0;
	uint16_t count  = 0;
	if (!Peek(g_base + RVA_ICON_BUCKETS + (key & 0xFFF) * 8, &bucket) || !Peek(g_base + RVA_ICON_COUNTS + (key & 0xFFF) * 2, &count) ||
	    bucket == 0) {
		return 0;
	}
	uint64_t row = 0;
	for (uint32_t i = 0; i < count && i < 4096; i++) {
		uint64_t v = 0;
		if (Peek(bucket + i * 8ull, &v) && (v & ((1ull << 41) - 1)) == (key >> 23)) {
			uint64_t pp = 0, page = 0; // row = [[pages + page*8]] + off
			if (Peek(g_base + RVA_ICON_PAGES + ((v >> 41) & 0xFF) * 8, &pp) && pp != 0 && Peek(pp, &page) && page != 0) {
				row = page + (v >> 49) * 8;
			}
			break;
		}
	}
	uint16_t idx = 0;
	uint64_t slots = 0, tex = 0, vt = 0, px = 0;
	uint32_t tile = 0, bytes = 0;
	uint16_t tiles = 0, use = 0;
	const bool ok = row != 0 && Peek(row + 6, &idx) && Peek(g_base + RVA_ICON_SLOTS, &slots) && slots != 0 &&
	                Peek(slots + (static_cast<uint64_t>(idx) << 4), &tex) && Peek(slots + (static_cast<uint64_t>(idx) << 4) + 0xC, &use) &&
	                tex != 0 && Peek(tex, &vt) && vt == g_base + RVA_ICON_TEX_VT && Peek(tex + 8, &tile) && tile == 0x1000 &&
	                Peek(tex + 0xC, &tiles) && Peek(tex + 0x54, &bytes) &&
	                ((tiles == 16 && bytes == 0x10000) || (tiles == 8 && bytes == 0x8000)) && Peek(tex + 0x18, &px) && px != 0 &&
	                Readable(px, bytes);
	g_icon_bytes = ok ? bytes : 0;
	static uint64_t prev_sig = 0;
	uint64_t        rowq     = 0;
	if (row != 0) {
		Peek(row, &rowq);
	}
	const uint64_t sig = key ^ (row * 31) ^ (static_cast<uint64_t>(idx) << 48) ^ (tex * 7) ^ (ok ? 1 : 0);
	if (sig != prev_sig) {
		prev_sig = sig;
		verbose  = true;
	}
	if (verbose && tex != 0) {
		uint64_t tvt = 0, tpx = 0;
		uint32_t ttile = 0, tbytes = 0;
		uint16_t ttiles = 0;
		Peek(tex, &tvt);
		Peek(tex + 8, &ttile);
		Peek(tex + 0xC, &ttiles);
		Peek(tex + 0x18, &tpx);
		Peek(tex + 0x54, &tbytes);
		std::fprintf(log, "[Icon] tex fields: vt +0x%llx tile 0x%x tiles %u px 0x%llx bytes 0x%x readable %d\n",
		             static_cast<unsigned long long>(tvt - g_base), ttile, ttiles, static_cast<unsigned long long>(tpx), tbytes,
		             tpx != 0 && Readable(tpx, tbytes != 0 ? tbytes : 1) ? 1 : 0);
	}
	if (verbose) {
		std::fprintf(log, "[Icon] row qword 0x%016llx slots 0x%llx\n", static_cast<unsigned long long>(rowq),
		             static_cast<unsigned long long>(slots));
		std::fprintf(log, "[Icon] key 0x%llx bucket %u row 0x%llx idx %u tex 0x%llx use %u -> %s px 0x%llx\n",
		             static_cast<unsigned long long>(key), count, static_cast<unsigned long long>(row), idx,
		             static_cast<unsigned long long>(tex), use, ok ? "ok" : "not resident", static_cast<unsigned long long>(px));
		std::fflush(log);
	}
	return ok ? px : 0;
}

// Byte offset of 4x4 block (bx, by) in the texture: 16 tiles of 16x16 blocks in row order; inside a tile the
// block index bits are y0 y1 x0 x1 y2 x2 y3 x3 (low to high).
size_t IconBlockOffset(int bx, int by) {
	const int tile = (by >> 4) * 4 + (bx >> 4);
	const int x = bx & 15, y = by & 15;
	const int i = ((y >> 0) & 1) << 0 | ((y >> 1) & 1) << 1 | ((x >> 0) & 1) << 2 | ((x >> 1) & 1) << 3 | ((y >> 2) & 1) << 4 |
	              ((x >> 2) & 1) << 5 | ((y >> 3) & 1) << 6 | ((x >> 3) & 1) << 7;
	return static_cast<size_t>(tile) * 4096 + static_cast<size_t>(i) * 16;
}

// BC7 mode 6 (one subset, RGBA 7.7.7.7 endpoints + p-bit, 4-bit indices): principal axis fit, both p-bit pairs tried.
void EncodeBc7Mode6(const uint8_t px[16][4], uint8_t out[16]) {
	static const int w4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
	float mean[4] = {};
	for (int i = 0; i < 16; i++) {
		for (int c = 0; c < 4; c++) {
			mean[c] += px[i][c] / 16.0f;
		}
	}
	float cov[4][4] = {};
	for (int i = 0; i < 16; i++) {
		for (int a = 0; a < 4; a++) {
			for (int b = 0; b < 4; b++) {
				cov[a][b] += (px[i][a] - mean[a]) * (px[i][b] - mean[b]);
			}
		}
	}
	float axis[4] = {1, 1, 1, 0};
	for (int it = 0; it < 8; it++) {
		float nx[4] = {};
		for (int a = 0; a < 4; a++) {
			for (int b = 0; b < 4; b++) {
				nx[a] += cov[a][b] * axis[b];
			}
		}
		const float len = std::sqrt(nx[0] * nx[0] + nx[1] * nx[1] + nx[2] * nx[2] + nx[3] * nx[3]);
		if (len < 1e-6f) {
			break;
		}
		for (int a = 0; a < 4; a++) {
			axis[a] = nx[a] / len;
		}
	}
	float lo = 1e9f, hi = -1e9f;
	for (int i = 0; i < 16; i++) {
		float t = 0;
		for (int c = 0; c < 4; c++) {
			t += (px[i][c] - mean[c]) * axis[c];
		}
		lo = std::min(lo, t);
		hi = std::max(hi, t);
	}
	int best_err = INT32_MAX;
	for (int p0 = 0; p0 < 2; p0++) {
		for (int p1 = 0; p1 < 2; p1++) {
			int e[2][4], q[2][4];
			for (int c = 0; c < 4; c++) {
				const float f[2] = {mean[c] + axis[c] * lo, mean[c] + axis[c] * hi};
				for (int k = 0; k < 2; k++) {
					const int p = k == 0 ? p0 : p1;
					int       v = static_cast<int>(std::lround((std::clamp(f[k], 0.0f, 255.0f) - p) / 2.0f));
					v           = std::clamp(v, 0, 127);
					q[k][c]     = v;
					e[k][c]     = (v << 1) | p;
				}
			}
			int pal[16][4];
			for (int j = 0; j < 16; j++) {
				for (int c = 0; c < 4; c++) {
					pal[j][c] = ((64 - w4[j]) * e[0][c] + w4[j] * e[1][c] + 32) >> 6;
				}
			}
			int idx[16], err = 0;
			for (int i = 0; i < 16; i++) {
				int bj = 0, bd = INT32_MAX;
				for (int j = 0; j < 16; j++) {
					int d = 0;
					for (int c = 0; c < 4; c++) {
						const int t = pal[j][c] - px[i][c];
						d += t * t;
					}
					if (d < bd) {
						bd = d;
						bj = j;
					}
				}
				idx[i] = bj;
				err += bd;
			}
			if (err >= best_err) {
				continue;
			}
			best_err = err;
			int pp[2] = {p0, p1};
			if (idx[0] & 8) { // the anchor index must have its top bit clear: swap the endpoints
				std::swap(q[0], q[1]);
				std::swap(pp[0], pp[1]);
				for (int& v: idx) {
					v = 15 - v;
				}
			}
			uint64_t lo64 = 0, hi64 = 0;
			int      bit  = 0;
			auto     put  = [&](uint64_t v, int nbits) {
                for (int b = 0; b < nbits; b++, bit++) {
                    const uint64_t one = (v >> b) & 1;
                    if (bit < 64) {
                        lo64 |= one << bit;
                    } else {
                        hi64 |= one << (bit - 64);
                    }
                }
			};
			put(1u << 6, 7);
			for (int c = 0; c < 4; c++) {
				put(static_cast<uint64_t>(q[0][c]), 7);
				put(static_cast<uint64_t>(q[1][c]), 7);
			}
			put(static_cast<uint64_t>(pp[0]), 1);
			put(static_cast<uint64_t>(pp[1]), 1);
			put(static_cast<uint64_t>(idx[0]), 3);
			for (int i = 1; i < 16; i++) {
				put(static_cast<uint64_t>(idx[i]), 4);
			}
			std::memcpy(out, &lo64, 8);
			std::memcpy(out + 8, &hi64, 8);
		}
	}
}


// BC1 icon (256x256, 32 KB): 8 tiles of 128x64 px (32x16 blocks of 8 bytes), 2 per row; inside a tile the block
// index bits are x0 y0 y1 x1 x2 y2 x3 y3 x4 (low to high). Found from WKTT's own icon.
size_t IconBlockOffsetBc1(int bx, int by) {
	const int tile = (by >> 4) * 2 + (bx >> 5);
	const int x = bx & 31, y = by & 15;
	const int i = ((x >> 0) & 1) << 0 | ((y >> 0) & 1) << 1 | ((y >> 1) & 1) << 2 | ((x >> 1) & 1) << 3 | ((x >> 2) & 1) << 4 |
	              ((y >> 2) & 1) << 5 | ((x >> 3) & 1) << 6 | ((y >> 3) & 1) << 7 | ((x >> 4) & 1) << 8;
	return static_cast<size_t>(tile) * 4096 + static_cast<size_t>(i) * 8;
}

// Opaque BC1 (4-colour mode): principal axis endpoints, then the best of a few endpoint pairs.
void EncodeBc1(const uint8_t px[16][4], uint8_t out[8]) {
	float mean[3] = {};
	for (int i = 0; i < 16; i++) {
		for (int c = 0; c < 3; c++) {
			mean[c] += px[i][c] / 16.0f;
		}
	}
	float cov[3][3] = {};
	for (int i = 0; i < 16; i++) {
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) {
				cov[a][b] += (px[i][a] - mean[a]) * (px[i][b] - mean[b]);
			}
		}
	}
	float axis[3] = {1, 1, 1};
	for (int it = 0; it < 8; it++) {
		float nx[3] = {};
		for (int a = 0; a < 3; a++) {
			for (int b = 0; b < 3; b++) {
				nx[a] += cov[a][b] * axis[b];
			}
		}
		const float len = std::sqrt(nx[0] * nx[0] + nx[1] * nx[1] + nx[2] * nx[2]);
		if (len < 1e-6f) {
			break;
		}
		for (int a = 0; a < 3; a++) {
			axis[a] = nx[a] / len;
		}
	}
	float lo = 1e9f, hi = -1e9f;
	for (int i = 0; i < 16; i++) {
		float t = 0;
		for (int c = 0; c < 3; c++) {
			t += (px[i][c] - mean[c]) * axis[c];
		}
		lo = std::min(lo, t);
		hi = std::max(hi, t);
	}
	auto to565 = [](const float* f) {
		const int r = std::clamp(static_cast<int>(std::lround(f[0] * 31.0f / 255.0f)), 0, 31);
		const int g = std::clamp(static_cast<int>(std::lround(f[1] * 63.0f / 255.0f)), 0, 63);
		const int b = std::clamp(static_cast<int>(std::lround(f[2] * 31.0f / 255.0f)), 0, 31);
		return static_cast<uint16_t>((r << 11) | (g << 5) | b);
	};
	auto from565 = [](uint16_t c, int* o) {
		o[0] = ((c >> 11) & 31) * 255 / 31;
		o[1] = ((c >> 5) & 63) * 255 / 63;
		o[2] = (c & 31) * 255 / 31;
	};
	float e0[3], e1[3];
	for (int c = 0; c < 3; c++) {
		e0[c] = mean[c] + axis[c] * hi;
		e1[c] = mean[c] + axis[c] * lo;
	}
	uint16_t c0 = to565(e0), c1 = to565(e1);
	if (c0 < c1) {
		std::swap(c0, c1);
	}
	uint32_t bits = 0;
	if (c0 == c1) { // flat block: all index 0
		bits = 0;
	} else {
		int p[4][3];
		from565(c0, p[0]);
		from565(c1, p[1]);
		for (int c = 0; c < 3; c++) {
			p[2][c] = (2 * p[0][c] + p[1][c]) / 3;
			p[3][c] = (p[0][c] + 2 * p[1][c]) / 3;
		}
		for (int i = 0; i < 16; i++) {
			int bj = 0, bd = INT32_MAX;
			for (int j = 0; j < 4; j++) {
				int d = 0;
				for (int c = 0; c < 3; c++) {
					const int t = p[j][c] - px[i][c];
					d += t * t;
				}
				if (d < bd) {
					bd = d;
					bj = j;
				}
			}
			bits |= static_cast<uint32_t>(bj) << (i * 2);
		}
	}
	std::memcpy(out, &c0, 2);
	std::memcpy(out + 2, &c1, 2);
	std::memcpy(out + 4, &bits, 4);
}

// Loads an image file, scaled (box filter) to 256x256 RGBA and opaque, then encodes and swizzles it.
bool BuildIcon(const std::string& path, std::vector<uint8_t>* out, std::vector<uint8_t>* out_bc1) {
	int   w = 0, h = 0, n = 0;
	auto* d = stbi_load(path.c_str(), &w, &h, &n, 4);
	if (d == nullptr || w < 16 || h < 16) {
		if (d != nullptr) {
			stbi_image_free(d);
		}
		return false;
	}
	std::vector<uint8_t> rgba(256 * 256 * 4);
	for (int y = 0; y < 256; y++) {
		const int y0 = y * h / 256, y1 = std::max(y0 + 1, (y + 1) * h / 256);
		for (int x = 0; x < 256; x++) {
			const int x0 = x * w / 256, x1 = std::max(x0 + 1, (x + 1) * w / 256);
			uint32_t  acc[4] = {}, cnt = 0;
			for (int sy = y0; sy < y1; sy++) {
				for (int sx = x0; sx < x1; sx++) {
					const uint8_t* p = d + (static_cast<size_t>(sy) * w + sx) * 4;
					for (int c = 0; c < 4; c++) {
						acc[c] += p[c];
					}
					cnt++;
				}
			}
			uint8_t* o = &rgba[(static_cast<size_t>(y) * 256 + x) * 4];
			for (int c = 0; c < 3; c++) {
				o[c] = static_cast<uint8_t>(acc[c] * acc[3] / (cnt * cnt * 255u)); // composited onto black
			}
			o[3] = 255;
		}
	}
	stbi_image_free(d);
	out->assign(ICON_BYTES, 0);
	out_bc1->assign(ICON_BYTES / 2, 0);
	for (int by = 0; by < 64; by++) {
		for (int bx = 0; bx < 64; bx++) {
			uint8_t blk[16][4];
			for (int i = 0; i < 16; i++) {
				std::memcpy(blk[i], &rgba[((static_cast<size_t>(by) * 4 + i / 4) * 256 + bx * 4 + i % 4) * 4], 4);
			}
			EncodeBc7Mode6(blk, out->data() + IconBlockOffset(bx, by));
			EncodeBc1(blk, out_bc1->data() + IconBlockOffsetBc1(bx, by));
		}
	}
	return true;
}

// Keeps the replaced station's icon showing the song's cover, or the Spotify logo when it is not the station playing
// or there is no song. Called from the watcher every tick: changing station shows at once, the rest is checked every
// 250 ms (a 16-byte compare when nothing changed).
void UpdateIcon(uint64_t mgr, uint32_t hash, bool tuned, FILE* log) {
	static const bool on = [] {
		const char* v = std::getenv("KYTY_RADIO_ICON");
		return v == nullptr || std::strcmp(v, "0") != 0;
	}();
	struct Picture {
		std::string          src;
		long long            stamp = -1;
		std::vector<uint8_t> bc7, bc1;
	};
	static Picture  logo_pic, cover_pic; // both kept ready
	static Picture* shown       = nullptr;
	static bool     want_cover  = false;
	static int64_t  tuned_since = 0;
	static auto     next        = std::chrono::steady_clock::time_point {};
	static uint64_t last_px     = 0;
	static bool     dumped      = false;
	static int      verbose     = 3;
	if (!on || hash == 0) {
		return;
	}
	if (!tuned) {
		tuned_since = 0;
	} else if (tuned_since == 0) {
		tuned_since = NowMs();
	}
	// Just tuned in, Spotify still says "paused" for a moment: the song is about to go on.
	const bool want = tuned && (g_has_song.load() || (g_has_track.load() && NowMs() - tuned_since < 3000));
	if (want == want_cover && std::chrono::steady_clock::now() < next) {
		return;
	}
	want_cover = want;
	next       = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);

	const char*       rt    = std::getenv("XDG_RUNTIME_DIR");
	const std::string cover = std::string(rt != nullptr && *rt != '\0' ? rt : "/tmp") + "/kyty-spotify-cover.jpg";
	const char*       logo  = std::getenv("KYTY_RADIO_LOGO");
	const auto        load  = [log](Picture& p, const std::string& src, long long stamp) {
        if (src != p.src || stamp != p.stamp) {
            std::vector<uint8_t> a, b;
            if (!BuildIcon(src, &a, &b)) {
                return false;
            }
            p.bc7.swap(a);
            p.bc1.swap(b);
            p.src   = src;
            p.stamp = stamp;
            last_px = 0; // rewrite
            std::fprintf(log, "[Icon] picture from %s\n", src.c_str());
            std::fflush(log);
        }
        return true;
	};
	const bool  have_logo = logo != nullptr && *logo != '\0' && load(logo_pic, logo, 0);
	struct stat st {};
	Picture*    pic = have_logo ? &logo_pic : nullptr;
	if (want && stat(cover.c_str(), &st) == 0 && st.st_size > 0 &&
	    load(cover_pic, cover, static_cast<long long>(st.st_mtim.tv_sec) * 1000000000ll + st.st_mtim.tv_nsec)) {
		pic = &cover_pic;
	}
	if (pic == nullptr) {
		return;
	}
	if (pic != shown) {
		shown   = pic;
		last_px = 0;
		std::fprintf(log, "[Icon] %lld.%03lld showing the %s\n", static_cast<long long>(NowMs() / 1000), static_cast<long long>(NowMs() % 1000),
		             pic == &cover_pic ? "cover" : "logo");
		std::fflush(log);
	}

	static bool listed = false;
	if (!listed && g_st_open.load()) {
		listed = true;
		ListIconSlots(log);
	}
	const uint64_t px = FindIconPixels(mgr, hash, log, verbose > 0);
	if (verbose > 0) {
		verbose--;
	}
	if (px == 0) {
		return;
	}
	if (!dumped) { // the original, once, to check the swizzle offline
		dumped = true;
		const std::string f = std::string(rt != nullptr && *rt != '\0' ? rt : "/tmp") + "/kyty-icon-original.bin";
		if (FILE* o = std::fopen(f.c_str(), "wb"); o != nullptr) {
			std::vector<uint8_t> was(g_icon_bytes.load());
			if (GuestCopy(was.data(), reinterpret_cast<const void*>(px), was.size())) {
				std::fwrite(was.data(), 1, was.size(), o);
			}
			std::fclose(o);
		}
	}
	// Rewritten when the picture or the texture changed, or when the game reloaded it (first block differs).
	const std::vector<uint8_t>& use = g_icon_bytes.load() == 0x8000 ? pic->bc1 : pic->bc7;
	uint8_t first[16];
	if (!GuestCopy(first, reinterpret_cast<const void*>(px), sizeof(first)) ||
	    (px == last_px && std::memcmp(first, use.data(), sizeof(first)) == 0)) {
		return;
	}
	if (!GuestCopy(reinterpret_cast<void*>(px), use.data(), use.size())) {
		return;
	}
	if (px != last_px) {
		std::fprintf(log, "[Icon] written to 0x%llx (%s)\n", static_cast<unsigned long long>(px), g_icon_bytes.load() == 0x8000 ? "BC1" : "BC7");
		std::fflush(log);
	}
	last_px = px;
}

// ---- Live label refresh (radio305 notes): the wheel builds a station's label on a queued "focus" script event for
// listener 0x2C790E9C in the queued-script-event manager [0xE7688E0]. Manager: +0x30 bucket count (low 28 bits), +0x38
// buckets of 0x210 bytes = 16 control bytes + 16 slots {u32 key, u32, u32 cap, u32 count, u32 head, u32 tail, u64 ring};
// ring of 24-byte events {u32 0x984750E7, u32 list index, u64 list (low half 0x25F3C684), u32 0, u32 7}.
// Focus on the station already selected is served but builds nothing, so the focus goes to the next station and back:
// both events at once, or one after the other if that built nothing. Copies of the wheel's own event are queued (event
// first, then count/head/tail), only with the wheel open on our station, the queue empty and still, the buttons still,
// once per text change, 0.6 s apart; not served in 2 s = taken back; 2 failures = off.
uint64_t RVA_EVENT_MGR    = 0xE7688E0;
constexpr uint32_t WHEEL_LISTENER   = 0x2C790E9C;
constexpr uint32_t EVENT_FOCUS      = 0x984750E7;
constexpr uint32_t EVENT_RADIO_LIST = 0x25F3C684;
uint64_t RVA_PAD0         = 0xE063630;

uint64_t FindWheelQueue() {
	uint64_t mgr = 0, buckets = 0;
	uint32_t nb  = 0;
	if (!Peek(g_base + RVA_EVENT_MGR, &mgr) || mgr == 0 || !Peek(mgr + 0x30, &nb) || !Peek(mgr + 0x38, &buckets) || buckets == 0) {
		return 0;
	}
	nb &= 0x0FFFFFFF;
	for (uint32_t b = 0; b < nb && b < 4096; b++) {
		for (int k = 0; k < 16; k++) {
			const uint64_t slot = buckets + b * 0x210ull + 16 + k * 32ull;
			uint32_t       key  = 0;
			if (Peek(slot, &key) && key == WHEEL_LISTENER) {
				return slot;
			}
		}
	}
	return 0;
}

void RefreshLabel(FILE* log, bool open_on_ours) {
	struct Q {
		uint32_t cap, count, head, tail;
		uint64_t ring;
	};
	enum Stage { IDLE, BOTH, AWAY, BACK, CHECK };
	static const bool on = [] {
		const char* v = std::getenv("KYTY_RADIO_REFRESH");
		return v == nullptr || std::strcmp(v, "0") != 0;
	}();
	static uint64_t qslot = 0;
	static int      done_gen = 0, failures = 0;
	static int64_t  last_post = 0, still_since = 0, posted_at = 0, checked_from = 0;
	static Q        prev {};
	static uint32_t prev_pad = 0xFFFFFFFF, posted_n = 0, posted_tail = 0;
	static Stage    stage = IDLE;
	static bool     both = true;
	static uint8_t  focus[24]; // the wheel's own last selection of a station
	static bool     have_focus = false;
	const int64_t   now        = NowMs();
	const auto      say        = [log](const char* what) {
        std::fprintf(log, "[Refresh] %s\n", what);
        std::fflush(log);
	};
	if (!on || failures >= 2) {
		return;
	}
	if (!open_on_ours) {
		still_since = now;
		done_gen    = g_text_gen.load(); // a fresh selection builds the label anyway
		if (stage == IDLE) {
			return;
		}
	}
	if (stage == CHECK) {
		if (g_label_ms.load() >= checked_from) {
			stage = IDLE;
			say("label rebuilt");
		} else if (now - posted_at > 300) {
			stage = IDLE;
			if (both) {
				both     = false;
				done_gen = g_text_gen.load() - 1; // again, one by one
				say("label not rebuilt; next time one event after the other");
			} else {
				say("label not rebuilt");
			}
		}
		return;
	}
	uint32_t key = 0;
	if (qslot == 0 || !Peek(qslot, &key) || key != WHEEL_LISTENER) { // the wheel makes it when it opens
		qslot = FindWheelQueue();
		if (qslot == 0) {
			stage = IDLE;
			return;
		}
	}
	Q q {};
	if (!Peek(qslot + 8, &q.cap) || !Peek(qslot + 12, &q.count) || !Peek(qslot + 16, &q.head) || !Peek(qslot + 20, &q.tail) ||
	    !Peek(qslot + 24, &q.ring) || q.cap == 0 || q.cap > 64 || q.tail >= q.cap || q.ring == 0) {
		qslot = 0;
		stage = IDLE;
		return;
	}
	const auto post = [&](const int* index, uint32_t n) {
		for (uint32_t i = 0; i < n; i++) {
			uint8_t ev[24];
			std::memcpy(ev, focus, sizeof(ev));
			std::memcpy(ev + 4, &index[i], 4);
			std::memcpy(reinterpret_cast<void*>(q.ring + ((q.tail + i) % q.cap) * 24ull), ev, sizeof(ev));
		}
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		posted_n              = n;
		posted_tail           = (q.tail + n) % q.cap;
		const uint32_t upd[3] = {n, q.head, posted_tail};
		std::memcpy(reinterpret_cast<void*>(qslot + 12), upd, sizeof(upd));
		posted_at = now;
	};
	const int ours = g_target_index.load(), next = ours > 0 ? ours - 1 : ours + 1;
	if (stage != IDLE) {
		if (q.count == 0 && q.head == q.tail) { // served
			if (stage == AWAY) {
				stage        = BACK;
				checked_from = now;
				post(&ours, 1);
				return;
			}
			failures = 0;
			stage    = CHECK;
		} else if (now - posted_at > 2000) {
			if (q.count == posted_n && q.tail == posted_tail) { // still ours alone: take it back
				const uint32_t back[3] = {0, q.head, q.head};
				std::memcpy(reinterpret_cast<void*>(qslot + 12), back, sizeof(back));
			}
			stage = IDLE;
			failures++;
			say("not served in 2 s");
		}
		return;
	}
	// The wheel's last selection of a station (other events, such as radio on/off, may follow it).
	int selected = -1;
	for (uint32_t k = 1; k <= q.cap && selected < 0; k++) {
		const uint64_t at = q.ring + ((q.tail + q.cap - k) % q.cap) * 24ull;
		uint64_t       ev[3];
		if (!Peek(at, &ev[0]) || !Peek(at + 8, &ev[1]) || !Peek(at + 16, &ev[2])) {
			return;
		}
		if (static_cast<uint32_t>(ev[0]) == EVENT_FOCUS && static_cast<uint32_t>(ev[1]) == EVENT_RADIO_LIST) {
			std::memcpy(focus, ev, sizeof(focus));
			have_focus = true;
			selected   = static_cast<int>(ev[0] >> 32);
		}
	}
	uint32_t pad = 0;
	Peek(g_base + RVA_PAD0 + 0x30, &pad);
	if (std::memcmp(&q, &prev, sizeof(Q)) != 0 || pad != prev_pad) {
		prev        = q;
		prev_pad    = pad;
		still_since = now;
		return;
	}
	const int gen = g_text_gen.load();
	if (gen == done_gen || !have_focus || ours < 0 || (selected >= 0 && selected != ours) || now - still_since < 150 ||
	    now - last_post < 600 || q.count != 0 || q.head != q.tail) {
		return;
	}
	done_gen     = gen;
	last_post    = now;
	checked_from = now;
	if (both && q.cap >= 2) {
		const int pair[2] = {next, ours};
		stage             = BOTH;
		post(pair, 2);
		say("label refresh queued");
	} else {
		stage = AWAY;
		post(&next, 1);
		say("label refresh queued, in two steps");
	}
}

// Debug: $XDG_RUNTIME_DIR/kyty-radio-peek.txt lines "addr len" (hex; addr may be "b+RVA" for the eboot base)
// are answered with a hex dump in kyty-radio-peek.out; the request file is then removed. Read-only.
void ServePeek() {
	const char*       rt  = std::getenv("XDG_RUNTIME_DIR");
	const std::string dir = rt != nullptr ? rt : "/tmp";
	const std::string in  = dir + "/kyty-radio-peek.txt";
	FILE*             f   = std::fopen(in.c_str(), "r");
	if (f == nullptr) {
		return;
	}
	FILE* o = std::fopen((dir + "/kyty-radio-peek.out.tmp").c_str(), "w");
	char  line[128];
	while (o != nullptr && std::fgets(line, sizeof(line), f) != nullptr) {
		char               a[64] = {};
		unsigned long long len   = 0x40;
		if (std::sscanf(line, "%63s %llx", a, &len) < 1) {
			continue;
		}
		unsigned long long addr = 0;
		if (a[0] == 'b' && a[1] == '+') {
			addr = g_base + std::strtoull(a + 2, nullptr, 16);
		} else {
			addr = std::strtoull(a, nullptr, 16);
		}
		len = std::min<unsigned long long>(len, 0x1000);
		std::fprintf(o, "== 0x%llx len 0x%llx\n", addr, len);
		for (unsigned long long i = 0; i < len; i += 16) {
			uint64_t v[2] = {};
			const bool ok = Peek(addr + i, &v[0]) && Peek(addr + i + 8, &v[1]);
			if (!ok) {
				std::fprintf(o, "%llx: unreadable\n", addr + i);
				break;
			}
			std::fprintf(o, "%llx: %016llx %016llx\n", addr + i, static_cast<unsigned long long>(v[0]), static_cast<unsigned long long>(v[1]));
		}
	}
	std::fclose(f);
	std::remove(in.c_str());
	if (o != nullptr) {
		std::fclose(o);
		std::rename((dir + "/kyty-radio-peek.out.tmp").c_str(), (dir + "/kyty-radio-peek.out").c_str());
	}
}

// Debug: $XDG_RUNTIME_DIR/kyty-radio-refs.txt holding a hex value starts a background scan of the guest's
// writable memory for 8-byte words equal to it; results in kyty-radio-refs.out. Read-only (pipe copies).
void ServeRefs(FILE* log) {
	static std::atomic<bool> busy {false};
	const char*       rt  = std::getenv("XDG_RUNTIME_DIR");
	const std::string dir = rt != nullptr ? rt : "/tmp";
	const std::string in  = dir + "/kyty-radio-refs.txt";
	if (busy.load()) {
		return;
	}
	FILE* f = std::fopen(in.c_str(), "r");
	if (f == nullptr) {
		return;
	}
	unsigned long long want = 0;
	const int          got  = std::fscanf(f, "%llx", &want);
	std::fclose(f);
	std::remove(in.c_str());
	if (got != 1 || want == 0) {
		return;
	}
	busy = true;
	std::thread([dir, want, log] {
		std::vector<std::pair<uint64_t, uint64_t>> rs;
		if (FILE* m = std::fopen("/proc/self/maps", "r"); m != nullptr) {
			char line[512];
			while (std::fgets(line, sizeof(line), m) != nullptr) {
				unsigned long long a = 0, b = 0;
				char               perms[8] = {};
				if (std::sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 && perms[0] == 'r' && perms[1] == 'w' && a >= 0x100000000ull &&
				    b <= 0x7E0000000000ull && std::strstr(line, ".so") == nullptr && std::strstr(line, "[") == nullptr) {
					rs.emplace_back(a, b);
				}
			}
			std::fclose(m);
		}
		SafeCopy              rd;
		std::vector<uint64_t> buf((1u << 20) / 8);
		FILE*                 o = std::fopen((dir + "/kyty-radio-refs.out.tmp").c_str(), "w");
		int                   n = 0;
		for (const auto& [a, b]: rs) {
			for (uint64_t p = a; p < b && n < 200; p += (1u << 20)) {
				const size_t len = static_cast<size_t>(std::min<uint64_t>(1u << 20, b - p));
				if (!rd.Read(p, buf.data(), len)) {
					continue;
				}
				for (size_t i = 0; i < len / 8 && n < 200; i++) {
					if (buf[i] == want) {
						if (o != nullptr) {
							std::fprintf(o, "%llx\n", static_cast<unsigned long long>(p + i * 8));
						}
						n++;
					}
				}
			}
		}
		if (o != nullptr) {
			std::fclose(o);
			std::rename((dir + "/kyty-radio-refs.out.tmp").c_str(), (dir + "/kyty-radio-refs.out").c_str());
		}
		std::fprintf(log, "[Refs] 0x%llx: %d references\n", want, n);
		std::fflush(log);
		busy = false;
	}).detach();
}

// Debug: $XDG_RUNTIME_DIR/kyty-radio-find.txt holding a text starts a background scan of guest memory for it
// as bytes, in upper case and as UTF-16LE; hits (with 48 bytes from 16 before) in kyty-radio-find.out. Read-only.
void ServeFind(FILE* log) {
	static std::atomic<bool> busy {false};
	const char*       rt  = std::getenv("XDG_RUNTIME_DIR");
	const std::string dir = rt != nullptr ? rt : "/tmp";
	const std::string in  = dir + "/kyty-radio-find.txt";
	if (busy.load()) {
		return;
	}
	FILE* f = std::fopen(in.c_str(), "rb");
	if (f == nullptr) {
		return;
	}
	char   b[128] = {};
	size_t n      = std::fread(b, 1, sizeof(b) - 1, f);
	std::fclose(f);
	std::remove(in.c_str());
	while (n > 0 && (b[n - 1] == '\n' || b[n - 1] == '\r')) {
		b[--n] = 0;
	}
	if (n < 4) {
		return;
	}
	std::vector<std::string> pats;
	pats.emplace_back(b, n);
	std::string up(b, n);
	for (char& c: up) {
		c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	}
	pats.push_back(up);
	std::string w16;
	for (size_t i = 0; i < n; i++) {
		w16 += b[i];
		w16 += '\0';
	}
	pats.push_back(w16);
	std::string u16;
	for (char c: up) {
		u16 += c;
		u16 += '\0';
	}
	pats.push_back(u16);
	busy = true;
	std::thread([dir, pats, log] {
		std::vector<std::pair<uint64_t, uint64_t>> rs;
		if (FILE* m = std::fopen("/proc/self/maps", "r"); m != nullptr) {
			char line[512];
			while (std::fgets(line, sizeof(line), m) != nullptr) {
				unsigned long long a = 0, e = 0;
				char               perms[8] = {};
				if (std::sscanf(line, "%llx-%llx %7s", &a, &e, perms) == 3 && perms[0] == 'r' && perms[1] == 'w' && a >= 0x100000000ull &&
				    e <= 0x7E0000000000ull && std::strstr(line, ".so") == nullptr && std::strstr(line, "[") == nullptr) {
					rs.emplace_back(a, e);
				}
			}
			std::fclose(m);
		}
		SafeCopy          rd;
		const size_t      chunk = 1u << 20;
		std::vector<char> buf(chunk + 256);
		FILE*             o   = std::fopen((dir + "/kyty-radio-find.out.tmp").c_str(), "w");
		int               hits = 0;
		for (const auto& [a, e]: rs) {
			for (uint64_t p = a; p < e && hits < 100; p += chunk - 256) { // 256 bytes of overlap
				const size_t len = static_cast<size_t>(std::min<uint64_t>(chunk, e - p));
				if (!rd.Read(p, buf.data(), len)) {
					continue;
				}
				for (size_t k = 0; k < pats.size(); k++) {
					const auto& pt  = pats[k];
					const char* cur = buf.data();
					const char* end = buf.data() + len;
					while (hits < 100) {
						const void* hit = memmem(cur, static_cast<size_t>(end - cur), pt.data(), pt.size());
						if (hit == nullptr) {
							break;
						}
						const size_t off = static_cast<size_t>(static_cast<const char*>(hit) - buf.data());
						if (off >= chunk - 256 && p + chunk < e) { // in the overlap: the next chunk reports it
							cur = static_cast<const char*>(hit) + 1;
							continue;
						}
						const uint64_t at = p + off;
						if (o != nullptr) {
							std::fprintf(o, "%llx kind %zu:", static_cast<unsigned long long>(at), k);
							uint8_t ctx[48] = {};
							if (rd.Read(at - 16, ctx, sizeof(ctx))) {
								for (uint8_t c: ctx) {
									std::fprintf(o, " %02x", c);
								}
							}
							std::fprintf(o, "\n");
						}
						hits++;
						cur = static_cast<const char*>(hit) + 1;
					}
				}
			}
		}
		if (o != nullptr) {
			std::fclose(o);
			std::rename((dir + "/kyty-radio-find.out.tmp").c_str(), (dir + "/kyty-radio-find.out").c_str());
		}
		std::fprintf(log, "[Find] %d hits\n", hits);
		std::fflush(log);
		busy = false;
	}).detach();
}

// Debug: $XDG_RUNTIME_DIR/kyty-radio-poke.txt lines "addr text" write the text (plus a NUL) at addr, only
// if the 64 bytes there are readable; or "addr #hexbytes" writes raw bytes. The request file is then removed.
void ServePoke(FILE* log) {
	const char*       rt = std::getenv("XDG_RUNTIME_DIR");
	const std::string in = std::string(rt != nullptr ? rt : "/tmp") + "/kyty-radio-poke.txt";
	FILE*             f  = std::fopen(in.c_str(), "r");
	if (f == nullptr) {
		return;
	}
	char line[256];
	while (std::fgets(line, sizeof(line), f) != nullptr) {
		char* sp = std::strchr(line, ' ');
		if (sp == nullptr) {
			continue;
		}
		*sp                       = 0;
		const unsigned long long a = std::strtoull(line, nullptr, 16);
		std::string              v = sp + 1;
		while (!v.empty() && (v.back() == '\n' || v.back() == '\r')) {
			v.pop_back();
		}
		std::string bytes;
		if (!v.empty() && v[0] == '#') {
			for (size_t i = 1; i + 1 < v.size(); i += 2) {
				bytes += static_cast<char>(std::strtoul(v.substr(i, 2).c_str(), nullptr, 16));
			}
		} else {
			bytes = v;
			bytes += '\0';
		}
		if (a < 0x100000000ull || bytes.empty() || bytes.size() > 200 || !GuestCopy(reinterpret_cast<void*>(a), bytes.data(), bytes.size())) {
			std::fprintf(log, "[Poke] refused 0x%llx\n", a);
			continue;
		}
		std::fprintf(log, "[Poke] %zu bytes at 0x%llx\n", bytes.size(), a);
	}
	std::fclose(f);
	std::remove(in.c_str());
	std::fflush(log);
}

// ---- The wheel's own copy of the line: on tuning in, the UI copies the line text, upper-cased (markup kept), into
// one of its elements and never reads the text object again. That copy is found (by content) and rewritten in
// place on each song change: only if it still holds exactly the previous text, and never past the space the
// original copy had (its length plus the NUL bytes after it).
std::mutex  g_ui_lock;
struct UiCopy {
	uint64_t    addr = 0;
	size_t      cap  = 0; // bytes usable, NUL included
	std::string text;     // what we left there
};
std::vector<UiCopy> g_ui;      // every copy of the line found
std::string         g_ui_want; // the upper-cased line they should show
std::atomic<bool>   g_ui_busy {false};


// Fits a padded line into cap bytes (NUL included): drops trailing ~s~ first, then cuts with "...".
std::string FitLine(std::string w, size_t cap) {
	while (w.size() + 1 > cap && w.size() >= 3 && w.compare(w.size() - 3, 3, "~s~") == 0) {
		w.resize(w.size() - 3);
	}
	if (w.size() + 1 > cap) {
		size_t cut = cap > 4 ? cap - 4 : 0;
		while (cut > 0 && (static_cast<unsigned char>(w[cut]) & 0xC0) == 0x80) {
			cut--;
		}
		w = w.substr(0, cut) + "...";
	}
	return w;
}

// Background: every place in the guest heap holding the upper-cased line (with its NUL).
void LocateUiCopies(FILE* log, std::string want) {
	if (g_ui_busy.exchange(true)) {
		return;
	}
	std::thread([log, want] {
		std::vector<std::pair<uint64_t, uint64_t>> rs;
		if (FILE* m = std::fopen("/proc/self/maps", "r"); m != nullptr) {
			char line[512];
			while (std::fgets(line, sizeof(line), m) != nullptr) {
				unsigned long long a = 0, e = 0;
				char               perms[8] = {};
				if (std::sscanf(line, "%llx-%llx %7s", &a, &e, perms) == 3 && perms[0] == 'r' && perms[1] == 'w' && a >= 0x1000000000ull &&
				    e <= 0x1400000000ull) {
					rs.emplace_back(a, e);
				}
			}
			std::fclose(m);
		}
		const std::string   pat = want + std::string(1, '\0');
		SafeCopy            rd;
		const size_t        chunk = 1u << 20;
		std::vector<char>   buf(chunk);
		std::vector<UiCopy> found;
		const auto          t0 = std::chrono::steady_clock::now();
		for (const auto& [a, e]: rs) {
			for (uint64_t p = a; p < e && found.size() < 8; p += chunk - 512) {
				const size_t len = static_cast<size_t>(std::min<uint64_t>(chunk, e - p));
				if (!rd.Read(p, buf.data(), len)) {
					continue;
				}
				const char* cur = buf.data();
				while (found.size() < 8) {
					const void* hit = memmem(cur, static_cast<size_t>(buf.data() + len - cur), pat.data(), pat.size());
					if (hit == nullptr) {
						break;
					}
					const size_t off = static_cast<size_t>(static_cast<const char*>(hit) - buf.data());
					cur              = static_cast<const char*>(hit) + 1;
					if (off >= chunk - 512 && p + chunk < e) {
						continue; // the next chunk reports it
					}
					size_t z = off + pat.size();
					while (z < len && z < off + pat.size() + 256 && buf[z] == 0) {
						z++;
					}
					UiCopy c;
					c.addr = p + off;
					c.cap  = z - off;
					if (c.cap > pat.size() + 4) {
						c.cap -= 4; // a margin before whatever follows the NULs
					} else {
						c.cap = pat.size();
					}
					c.text = want;
					found.push_back(c);
				}
			}
		}
		{
			std::lock_guard lk(g_ui_lock);
			if (g_ui.empty() && !found.empty()) {
				g_ui = found;
			}
		}
		for (const auto& c: found) {
			std::fprintf(log, "[UiLine] copy at 0x%llx (space %zu)\n", static_cast<unsigned long long>(c.addr), c.cap);
		}
		std::fprintf(log, "[UiLine] %zu copies found in %.1f s\n", found.size(),
		             std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
		std::fflush(log);
		g_ui_busy = false;
	}).detach();
}

// Called every tick with the line we want: keeps every UI copy equal to it.
// full: our line as the game copies it (to find the copies); line: what they must hold now.
void UpdateUiCopy(FILE* log, const std::string& full, const std::string& line, bool tuned_ours) {
	static auto       next_locate = std::chrono::steady_clock::time_point {};
	static int64_t    seen_event  = 0;
	const std::string up          = GameUpper(line);
	std::lock_guard   lk(g_ui_lock);
	// A new copy may exist (label built, show started): look again 1 s later, once the copy is made.
	if (const int64_t ev = g_copy_event_ms.load(); ev != seen_event && NowMs() - ev > 1000 && !g_ui_busy.load()) {
		seen_event = ev;
		g_ui.clear();
		next_locate = {};
	}
	if (g_ui.empty()) {
		if (tuned_ours && !full.empty() && !g_ui_busy.load() && std::chrono::steady_clock::now() > next_locate) {
			next_locate = std::chrono::steady_clock::now() + std::chrono::seconds(10);
			g_ui_want   = GameUpper(full);
			LocateUiCopies(log, g_ui_want);
		}
		return;
	}
	if (up == g_ui_want) {
		return;
	}
	g_ui_want = up;
	for (auto it = g_ui.begin(); it != g_ui.end();) {
		// Still exactly what we left there?
		std::vector<char> cur(it->text.size() + 1);
		if (!GuestCopy(cur.data(), reinterpret_cast<const void*>(it->addr), cur.size()) ||
		    std::memcmp(cur.data(), it->text.c_str(), cur.size()) != 0) {
			std::fprintf(log, "[UiLine] copy at 0x%llx changed; dropped\n", static_cast<unsigned long long>(it->addr));
			it = g_ui.erase(it);
			continue;
		}
		const std::string w = FitLine(up, it->cap);
		std::vector<char> bytes(std::max(it->text.size(), w.size()) + 1, '\0');
		std::memcpy(bytes.data(), w.data(), w.size());
		if (!GuestCopy(reinterpret_cast<void*>(it->addr), bytes.data(), bytes.size())) {
			it = g_ui.erase(it);
			continue;
		}
		it->text = w;
		std::fprintf(log, "[UiLine] rewrote 0x%llx: \"%.60s\"\n", static_cast<unsigned long long>(it->addr), w.c_str());
		++it;
	}
	std::fflush(log);
}

// ---- Text lookup hook: the wheel's bottom line on a talk station is the text "<marker>A" of the segment playing.
// Only WKTT's show segment has one, so in ads and the rest the line was empty. The game's lookup (0x8BE9B30,
// (u32 store, u32 hash) -> text object or 0) is wrapped: a miss for a "<n>A" hash while the replaced station is
// tuned and on returns our line's text object. Everything else is the game's answer.
// Text by hash: 0x1F6B340 (u64 handle*, u32 hash, u32, u64) -> text object or 0; it checks the text map and then
// every loaded text store (each through 0x8BE9B30), so 0 means the text exists nowhere.
uint64_t RVA_TEXT_LOOKUP = 0x1F6B340;
using LookupFn                     = uint64_t KYTY_SYSV_ABI (*)(uint64_t, uint32_t, uint32_t, uint64_t);
uint64_t                         g_lookup_tramp = 0;
std::atomic<uint64_t>            g_lookup_subst {0};


// Diagnostics: the last 1024 lookups made while the replaced station is tuned (lock-free ring).
struct LookupRec {
	uint32_t store, hash;
	uint64_t result;
	int64_t  ms;
	uint64_t caller; // module-relative return address
};
std::atomic<int>      g_hook_mode {0}; // 0: never substitute (substituting made a game loop spin); 1, 2: tests
uint64_t              WHEEL_LABEL_CALLER = 0x3E7AEC4; // the wheel's label code (module-relative return address)
uint64_t              HUD_LINE_CALLER    = 0x6D1096B; // the radio HUD's line (module-relative return address)
constexpr uint32_t    SHOW_LINE_HASH     = 0x75224C64; // "3102A": WKTT's show line, the only segment with one
std::atomic<uint32_t> g_wheel_missing {0};             // a text the wheel asked for that exists nowhere
std::atomic<uint64_t> g_hook_only_caller {0}; // if set (module-relative), substitute only for this caller
LookupRec             g_lrec[1024];
std::atomic<uint32_t> g_lrec_n {0};
std::atomic<bool>     g_lrec_on {false};

// WKTT's two shows, 3101 (Richard Bastion) and 3102 (Brick). "<n>A"/"<n>S" are artist and title of what plays on
// EVERY station (n = 31xx is WKTT, 1001.. to 15102 the others and the podcasts), so only these are ours to empty.
constexpr uint32_t WKTT_SOUND_ID    = 33;
constexpr uint32_t kWkttShowTexts[] = {0x65EF30EE, 0xE43AAB83, SHOW_LINE_HASH, 0x4B907935}; // 3101A, 3101S, 3102A, 3102S
constexpr char     kEmptyLine[]     = "";

bool IsWkttShowText(uint32_t hash) {
	return std::find(std::begin(kWkttShowTexts), std::end(kWkttShowTexts), hash) != std::end(kWkttShowTexts);
}

// The game's script natives that give the text ids of the song ("<n>S") and artist ("<n>A") that a radio plays (the
// player's, another car's, one in the street): n comes from the marker list of what its station plays, 0 = nothing to
// show (WKTT's ads). For our station they give the ids of one of WKTT's two shows, whose texts are ours (TextLookupHook).
// ctx = {u64* arguments, u64* result, ..}. (radio305 notes, "Native path and pair derivation")
uint64_t RVA_SONG_TITLE  = 0x6AD3D60;
uint64_t RVA_SONG_ARTIST = 0x6AD67A0;
using NativeFn                     = void     KYTY_SYSV_ABI (*)(uint64_t* ctx);
uint64_t              g_title_tramp = 0, g_artist_tramp = 0;
std::atomic<uint32_t> g_song_given {0}, g_song_given_other {0}; // the second: for a radio that is not the player's

// Which station the radio is on, the native finds out halfway: it calls a function with the station object. That call
// comes through StationAsked, which keeps it for the native running on the same thread. (No thread_local: here the
// thread is the game's.)
constexpr uint64_t SONG_STATION_CALL = 0xD7; // from the start of either native
using StationFn                      = uint64_t KYTY_SYSV_ABI (*)(uint64_t station);
uint64_t g_station_fn = 0;
struct Asked {
	std::atomic<int> thread {0};
	uint64_t         station = 0;
};
Asked g_asked[8];

int ThisThread() { return static_cast<int>(syscall(SYS_gettid)); }

uint64_t KYTY_SYSV_ABI StationAsked(uint64_t station) {
	const int me = ThisThread();
	for (Asked& a: g_asked) {
		if (a.thread.load(std::memory_order_relaxed) == me) {
			a.station = station;
			break;
		}
	}
	return reinterpret_cast<StationFn>(g_station_fn)(station);
}

// The game draws a song again only if its ids are new to it, and there are two pairs: a song takes the pair that was
// not the last one given. (Taking turns by song, two songs nobody asked about left the old text on the screen.)
int PairFor(uint32_t song) {
	static std::atomic<uint64_t> last {0}; // the last song given and, in the lowest bit, its pair
	uint64_t                     was = last.load(std::memory_order_relaxed);
	while (was >> 1u != song) {
		const uint64_t now = static_cast<uint64_t>(song) << 1u | ((was & 1u) ^ 1u);
		if (last.compare_exchange_weak(was, now, std::memory_order_relaxed)) {
			was = now;
		}
	}
	return static_cast<int>(was & 1u);
}

void GiveSong(uint64_t* ctx, uint64_t native, bool artist) {
	Asked* mine = nullptr;
	for (Asked& a: g_asked) {
		int none = 0;
		if (a.thread.compare_exchange_strong(none, ThisThread(), std::memory_order_relaxed)) {
			mine          = &a;
			mine->station = 0;
			break;
		}
	}
	reinterpret_cast<NativeFn>(native)(ctx);
	const uint64_t asked = mine != nullptr ? mine->station : 0;
	if (mine != nullptr) {
		mine->thread.store(0, std::memory_order_relaxed);
	}
	const uint64_t mgr   = *reinterpret_cast<const volatile uint64_t*>(g_base + RVA_RADIO_MGR);
	const uint64_t tuned = mgr != 0 ? *reinterpret_cast<const volatile uint64_t*>(mgr + MGR_TUNED) : 0;
	const uint64_t st    = asked != 0 ? asked : tuned;
	if (!g_line_mode.load(std::memory_order_relaxed) || st == 0) {
		return;
	}
	const uint32_t id = *reinterpret_cast<const volatile uint16_t*>(st + ST_SOUND_ID);
	if (id != WKTT_SOUND_ID && (!g_club_ours.load(std::memory_order_relaxed) || !g_club_on.load(std::memory_order_relaxed) || id == NO_SOUND_ID ||
	                            std::none_of(std::begin(g_club), std::end(g_club), [&](const auto& c) { return c.load(std::memory_order_relaxed) == id; }))) {
		return;
	}
	auto*          result = reinterpret_cast<uint64_t*>(ctx[1]);
	const uint32_t given  = static_cast<uint32_t>(*result);
	if (asked == 0 && given != 0 && !IsWkttShowText(given)) { // another station's (the tuned one is changing)
		return;
	}
	const uint32_t song = g_song_no.load(std::memory_order_relaxed);
	*result             = song == 0 ? 0 : kWkttShowTexts[PairFor(song) * 2 + (artist ? 0 : 1)];
	(asked == 0 || asked == tuned ? g_song_given : g_song_given_other).fetch_add(1, std::memory_order_relaxed);
}

void KYTY_SYSV_ABI SongTitleHook(uint64_t* ctx) { GiveSong(ctx, g_title_tramp, false); }

void KYTY_SYSV_ABI SongArtistHook(uint64_t* ctx) { GiveSong(ctx, g_artist_tramp, true); }

uint64_t KYTY_SYSV_ABI TextLookupHook(uint64_t handle, uint32_t hash, uint32_t flags, uint64_t extra) {
	if (hash == APP_NAME_HASH && g_app_name.vtable != 0) {
		return reinterpret_cast<uint64_t>(&g_app_name);
	}
	if (g_line_mode.load(std::memory_order_relaxed) && IsWkttShowText(hash)) {
		const uint32_t song = g_song_no.load(std::memory_order_relaxed); // either pair is the song of now
		const auto     i    = static_cast<size_t>(std::find(std::begin(kWkttShowTexts), std::end(kWkttShowTexts), hash) - kWkttShowTexts);
		SongTexts&     now  = g_song[song % std::size(g_song)];
		GameText&      t    = (i & 1) == 0 ? now.artist : now.title;
		if (song != 0 && t.vtable != 0) {
			return reinterpret_cast<uint64_t>(&t);
		}
	}
	const uint64_t r     = reinterpret_cast<LookupFn>(g_lookup_tramp)(handle, hash, flags, extra);
	const uint32_t store = flags;
	// Only labels built with the radio on count (off, the wheel builds it without the line whatever the segment).
	if (reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base == WHEEL_LABEL_CALLER && g_st_on.load(std::memory_order_relaxed)) {
		if (hash == g_target_hash.load(std::memory_order_relaxed)) { // the wheel builds our station's label
			g_label_line.store(false, std::memory_order_relaxed);
			g_label_ms.store(NowMs(), std::memory_order_relaxed);
		} else if (hash == SHOW_LINE_HASH || (r != 0 && r == g_line_obj_for_hook.load(std::memory_order_relaxed))) {
			// ... and it shows our line (its segment has one)
			g_label_line.store(true, std::memory_order_relaxed);
			g_copy_event_ms.store(NowMs(), std::memory_order_relaxed);
		}
	}
	// WKTT's show names are emptied for good the first time anyone asks for them. Not only while WKTT is tuned: the wheel
	// can ask just before that, and it keeps the copy it made. Mission names and other stations' songs stay as they are.
	if (r != 0 && IsWkttShowText(hash) && g_target.load(std::memory_order_relaxed) == WKTT_SOUND_ID &&
	    *reinterpret_cast<const volatile uint64_t*>(r) == g_base + RVA_TEXT_VT && r != g_name_obj.load(std::memory_order_relaxed)) {
		if (hash == SHOW_LINE_HASH) {
			g_show_obj.store(r, std::memory_order_relaxed); // the memory scan finds it by its text, gone from now on
		}
		const char* cur = *reinterpret_cast<const char* const volatile*>(r + 8);
		if (cur != nullptr && *cur != '\0') {
			__atomic_store_n(reinterpret_cast<uint64_t*>(r + 8), reinterpret_cast<uint64_t>(&kEmptyLine[0]), __ATOMIC_SEQ_CST);
		}
	}
	// The radio HUD polls the current segment's line (HUD_LINE_CALLER, ~6 times a second): when WKTT's show
	// starts, it makes a new copy of our line, which must be found (and emptied if the name holds the song).
	if (reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base == HUD_LINE_CALLER) {
		static std::atomic<uint32_t> last_seg {0};
		if (last_seg.exchange(hash, std::memory_order_relaxed) != hash && hash == SHOW_LINE_HASH) {
			g_copy_event_ms.store(NowMs(), std::memory_order_relaxed);
		}
	}
	if (g_lrec_on.load(std::memory_order_relaxed)) {
		const uint32_t i = g_lrec_n.fetch_add(1, std::memory_order_relaxed) & 1023u;
		g_lrec[i]        = {store, hash, r, NowMs(), reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base};
	}
	if (r != 0) {
		return r;
	}
	const uint64_t obj  = g_line_obj_for_hook.load(std::memory_order_relaxed);
	const int mode = g_hook_mode.load(std::memory_order_relaxed);
	if (obj == 0 || mode == 0 || (hash == 0 && mode < 2)) { // hash 0 = no text wanted
		return r;
	}
	if (const uint64_t only = g_hook_only_caller.load(std::memory_order_relaxed);
	    only != 0 && reinterpret_cast<uint64_t>(__builtin_return_address(0)) - g_base != only) {
		return r;
	}
	// The replaced station tuned and the radio on (plain reads of live game data).
	const uint64_t mgr = *reinterpret_cast<const volatile uint64_t*>(g_base + RVA_RADIO_MGR);
	if (mgr == 0 || *reinterpret_cast<const volatile uint8_t*>(mgr + MGR_RADIO_ON) != 1) {
		return r;
	}
	const uint64_t st = *reinterpret_cast<const volatile uint64_t*>(mgr + MGR_TUNED);
	if (st == 0 || *reinterpret_cast<const volatile uint16_t*>(st + ST_SOUND_ID) != g_target.load(std::memory_order_relaxed)) {
		return r;
	}
	g_lookup_subst.fetch_add(1, std::memory_order_relaxed);
	return obj;
}

// Sends the function at rva to hook. Its first bytes must be the expected ones (checks this game version); the first
// `keep` of them (whole instructions, 12 or more, none relative) go to a trampoline that runs the original.
bool HookFunction(uint64_t rva, const uint8_t* expect, size_t check, size_t keep, uint64_t hook, uint64_t* tramp) {
	auto* fn = reinterpret_cast<uint8_t*>(g_base + rva);
	for (size_t i = 0; i < check; i++) {
		uint8_t b = 0;
		if (!Peek(reinterpret_cast<uint64_t>(fn) + i, &b) || b != expect[i]) {
			return false;
		}
	}
	// Trampoline: the kept bytes, then jmp [rip] to the rest.
	void* t = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (t == MAP_FAILED) {
		return false;
	}
	auto* tp = static_cast<uint8_t*>(t);
	std::memcpy(tp, expect, keep);
	const uint8_t jmp[6] = {0xFF, 0x25, 0, 0, 0, 0};
	std::memcpy(tp + keep, jmp, 6);
	const uint64_t back = reinterpret_cast<uint64_t>(fn) + keep;
	std::memcpy(tp + keep + 6, &back, 8);
	*tramp = reinterpret_cast<uint64_t>(tp);
	// The page stays rwx, as Kyty maps the game image: r-x here split the mapping and BC Trainer refused the game.
	const uint64_t page = reinterpret_cast<uint64_t>(fn) & ~0xFFFull;
	if (mprotect(reinterpret_cast<void*>(page), 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
		return false;
	}
	// Patch: mov rax, hook / jmp rax. A 2-byte self-jump first, so no thread runs half a patch.
	uint8_t patch[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
	std::memcpy(patch + 2, &hook, 8);
	__atomic_store_n(reinterpret_cast<uint16_t*>(fn), static_cast<uint16_t>(0xFEEB), __ATOMIC_SEQ_CST); // jmp $
	std::memcpy(fn + 2, patch + 2, 10);
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	__atomic_store_n(reinterpret_cast<uint16_t*>(fn), static_cast<uint16_t>(0xB848), __ATOMIC_SEQ_CST);
	return true;
}

// Sends one call (E8, its target within reach) to hook, by way of 12 unused bytes between two functions near it.
bool HookCall(uint64_t rva, uint64_t hook, uint64_t* original) {
	const uint64_t at = g_base + rva;
	uint8_t        op = 0;
	int32_t        to = 0;
	if (((at + 1) & 3) != 0 || !Peek(at, &op) || op != 0xE8 || !Peek(at + 1, &to)) {
		return false;
	}
	const uint64_t target = at + 5 + static_cast<uint64_t>(static_cast<int64_t>(to));
	if (target < g_base || target >= g_base + g_size) {
		return false;
	}
	if (*original != 0 && *original != target) {
		return false;
	}
	static uint64_t                   step = 0; // the same for all the calls
	constexpr uint64_t                NEAR = 0x4000;
	static std::array<uint8_t, NEAR * 2> code;
	const uint64_t                    from = (at & ~15ull) - NEAR;
	if (step == 0 && Peek(from, &code)) {
		for (size_t end = 16; end < code.size() && step == 0; end += 16) { // the padding up to where the next function starts
			const bool free = std::all_of(code.begin() + static_cast<ptrdiff_t>(end) - 14, code.begin() + static_cast<ptrdiff_t>(end), [](uint8_t b) { return b == 0xCC; });
			if (free && code[end] == 0x55) {
				step = from + end - 12;
			}
		}
		if (step != 0) {
			if (mprotect(reinterpret_cast<void*>(step & ~0xFFFull), 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
				step = 0;
				return false;
			}
			uint8_t jump[12] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0}; // mov rax, hook / jmp rax
			std::memcpy(jump + 2, &hook, 8);
			std::memcpy(reinterpret_cast<void*>(step), jump, sizeof(jump));
			__atomic_thread_fence(__ATOMIC_SEQ_CST);
		}
	}
	if (step == 0 || mprotect(reinterpret_cast<void*>(at & ~0xFFFull), 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
		return false;
	}
	*original = target;
	__atomic_store_n(reinterpret_cast<int32_t*>(at + 1), static_cast<int32_t>(static_cast<int64_t>(step - (at + 5))), __ATOMIC_SEQ_CST);
	return true;
}

void InstallLookupHook(FILE* log) {
	const auto on = [](const char* name) {
		const char* v = std::getenv(name);
		return v == nullptr || std::strcmp(v, "0") != 0;
	};
	if (!on("KYTY_RADIO_LOOKUP")) {
		return;
	}
	// push rbp / mov rbp,rsp / push r15, r14, r13, r12 / then push rbx / sub rsp,..
	static const uint8_t lookup[14] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48};
	if (!HookFunction(RVA_TEXT_LOOKUP, lookup, 14, 12, reinterpret_cast<uint64_t>(&TextLookupHook), &g_lookup_tramp)) {
		std::fprintf(log, "[Lookup] text lookup not hooked\n");
		std::fflush(log);
		return;
	}
	std::fprintf(log, "[Lookup] text-by-hash hooked\n");
	// push rbp / mov rbp,rsp / push r15, r14, r12, rbx / sub rsp,0x30
	static const uint8_t native[15] = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x30};
	if (on("KYTY_RADIO_LINE") && g_target.load() == WKTT_SOUND_ID) {
		g_line_mode = HookFunction(RVA_SONG_TITLE, native, 15, 15, reinterpret_cast<uint64_t>(&SongTitleHook), &g_title_tramp) &&
		              HookFunction(RVA_SONG_ARTIST, native, 15, 15, reinterpret_cast<uint64_t>(&SongArtistHook), &g_artist_tramp);
		std::fprintf(log, "[Lookup] song %s\n", g_line_mode ? "in its own lines, as the other stations" : "lines not hooked; it goes in the name");
		if (g_line_mode) {
			const auto ours = reinterpret_cast<uint64_t>(&StationAsked);
			const bool all  = HookCall(RVA_SONG_TITLE + SONG_STATION_CALL, ours, &g_station_fn) && HookCall(RVA_SONG_ARTIST + SONG_STATION_CALL, ours, &g_station_fn);
			std::fprintf(log, "[Lookup] song %s\n", all ? "on any radio of the world" : "only on the player's radio");
		}
	}
	std::fflush(log);
}

// ---- Adding a text to the game's text store tables (data only): store slot i -> [[pool + i*stride]] = header
// {u32 group count, .., +8 groups}; group = 16 control bytes + 16 entries {u32 hash, u32, u64 text object};
// group index (hash >> 7) & (count-1), control byte hash & 0x7F, negative = free; probing goes to the next
// group and stops at the first group with a free byte (as the game's 0x8BE9B30 does).
uint64_t RVA_STORE_COUNT  = 0xE76B244;
uint64_t RVA_STORE_BITMAP = 0xE76B258;
uint64_t RVA_STORE_POOL   = 0xE76B238;
uint64_t RVA_STORE_STRIDE = 0xE76B240;

uint64_t StoreHeader(uint32_t idx) {
	uint32_t count = 0, stride = 0;
	uint64_t bitmap = 0, pool = 0, p = 0, hdr = 0;
	uint8_t  bits = 0;
	if (!Peek(g_base + RVA_STORE_COUNT, &count) || idx >= count || !Peek(g_base + RVA_STORE_BITMAP, &bitmap) || bitmap == 0 ||
	    !Peek(bitmap + idx / 8, &bits) || ((bits >> (idx & 7)) & 1) == 0 || !Peek(g_base + RVA_STORE_POOL, &pool) || pool == 0 ||
	    !Peek(g_base + RVA_STORE_STRIDE, &stride) || !Peek(pool + static_cast<uint64_t>(idx) * stride, &p) || p == 0 || !Peek(p, &hdr)) {
		return 0;
	}
	return hdr;
}

// Returns the entry address holding hash (0 if absent); *free_slot gets where it would go.
uint64_t StoreFind(uint64_t hdr, uint32_t hash, uint64_t* free_ctrl, uint64_t* free_entry) {
	uint32_t n      = 0;
	uint64_t groups = 0;
	if (hdr == 0 || !Peek(hdr, &n) || n == 0 || (n & (n - 1)) != 0 || n > (1u << 20) || !Peek(hdr + 8, &groups) || groups == 0) {
		return 0;
	}
	uint32_t g = (hash >> 7) & (n - 1);
	for (uint32_t step = 0; step < n && step < 64; step++, g = (g + 1) & (n - 1)) {
		const uint64_t grp = groups + static_cast<uint64_t>(g) * 0x110;
		uint8_t        ctrl[16];
		for (int k = 0; k < 16; k++) {
			if (!Peek(grp + k, &ctrl[k])) {
				return 0;
			}
		}
		for (int k = 0; k < 16; k++) {
			uint32_t h = 0;
			if (ctrl[k] == (hash & 0x7F) && Peek(grp + 0x10 + k * 16ull, &h) && h == hash) {
				return grp + 0x10 + k * 16ull;
			}
		}
		for (int k = 0; k < 16; k++) {
			if ((ctrl[k] & 0x80) != 0) {
				if (free_ctrl != nullptr) {
					*free_ctrl  = grp + k;
					*free_entry = grp + 0x10 + k * 16ull;
				}
				return 0;
			}
		}
	}
	return 0;
}

// Adds hash -> obj to the store that holds the wheel's "~1~" template (hash 0x22509B7E), once per hash.
void AddWheelText(FILE* log, uint32_t hash, uint64_t obj) {
	static std::vector<uint32_t> done;
	static uint32_t              store = 0xFFFFFFFF;
	if (hash == 0 || obj == 0 || std::find(done.begin(), done.end(), hash) != done.end()) {
		return;
	}
	done.push_back(hash);
	uint32_t count = 0;
	Peek(g_base + RVA_STORE_COUNT, &count);
	if (store == 0xFFFFFFFF) {
		for (uint32_t i = 0; i < count && i < 0x10000; i++) {
			if (StoreFind(StoreHeader(i), 0x22509B7Eu, nullptr, nullptr) != 0) {
				store = i;
				break;
			}
		}
	}
	const uint64_t hdr = store != 0xFFFFFFFF ? StoreHeader(store) : 0;
	uint64_t       fc = 0, fe = 0;
	if (hdr == 0 || StoreFind(hdr, hash, &fc, &fe) != 0 || fc == 0) {
		std::fprintf(log, "[Text] 0x%08x not added (store %d, header 0x%llx)\n", hash, static_cast<int>(store),
		             static_cast<unsigned long long>(hdr));
		std::fflush(log);
		return;
	}
	*reinterpret_cast<volatile uint32_t*>(fe)     = hash;
	*reinterpret_cast<volatile uint32_t*>(fe + 4) = 0;
	*reinterpret_cast<volatile uint64_t*>(fe + 8) = obj;
	__atomic_thread_fence(__ATOMIC_SEQ_CST);
	*reinterpret_cast<volatile uint8_t*>(fc) = static_cast<uint8_t>(hash & 0x7F);
	std::fprintf(log, "[Text] added 0x%08x -> our line to text store %u (entry 0x%llx)\n", hash, store,
	             static_cast<unsigned long long>(fe));
	std::fflush(log);
}

int TargetWheelPos(uint64_t mgr) {
	uint32_t n = 0;
	if (!Peek(mgr + MGR_STATION_CNT, &n) || n == 0 || n > 512) {
		return -1;
	}
	for (uint32_t i = 0; i < n; i++) {
		uint64_t st = 0, asset = 0;
		uint16_t id = 0;
		uint32_t pos = 0;
		if (Peek(mgr + MGR_STATIONS + i * 8ull, &st) && st != 0 && Peek(st + ST_SOUND_ID, &id) &&
		    id == g_target.load() && Peek(st + ST_ASSET, &asset) && asset != 0 && Peek(asset + ASSET_WHEEL_POS, &pos)) {
			uint32_t h = 0;
			if (Peek(asset + ASSET_NAME_HASH, &h) && h != 0) {
				g_target_hash = h;
			}
			g_target_index = static_cast<int>(i);
			return static_cast<int>(pos / 1000);
		}
	}
	return -1;
}

// The club's stations, by name: their sound ids are not the same in every version of the game, and while it loads they
// have none yet (0xFFFF, as every sound that is not a station).
void FindClub(uint64_t mgr, FILE* log) {
	uint32_t n = 0;
	if (!Peek(mgr + MGR_STATION_CNT, &n) || n == 0 || n > 512) {
		return;
	}
	uint32_t found[CLUB_SET] = {NO_SOUND_ID, NO_SOUND_ID, NO_SOUND_ID};
	for (uint32_t i = 0; i < n; i++) {
		uint64_t st = 0, asset = 0;
		uint32_t hash = 0;
		uint16_t id   = 0;
		if (!Peek(mgr + MGR_STATIONS + i * 8ull, &st) || st == 0 || !Peek(st + ST_ASSET, &asset) || asset == 0 || !Peek(asset + ASSET_NAME_HASH, &hash)) {
			continue;
		}
		for (int k = 0; k < CLUB_SET; k++) {
			if (hash == CLUB_STATIONS[k] && Peek(st + ST_SOUND_ID, &id) && id != 0 && id != g_target.load()) {
				found[k] = id;
			}
		}
	}
	bool news = false;
	for (int k = 0; k < CLUB_SET; k++) {
		news |= g_club[k].exchange(found[k]) != found[k];
	}
	if (news) {
		std::fprintf(log, "[Club] The Vault's stations are %u, %u and %u (65535 = not yet)\n", found[0], found[1], found[2]);
		std::fflush(log);
	}
}

void Watch() {
	FILE* log = OpenLog();
	if (log == nullptr) {
		return;
	}
	std::fprintf(log, "[Radio] watch on, eboot base 0x%llx size 0x%llx\n", static_cast<unsigned long long>(g_base),
	             static_cast<unsigned long long>(g_size));
	std::fflush(log);
	const bool spotify = g_mode_spotify;
	Tuned last;
	bool  first     = true;
	bool  on_target = false;
	int   tick      = 0;
	int   target_pos = -1;
	bool  was_open  = false;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(30));
		if (spotify) {
			const Tuned w = ReadTuned();
			if (w.mgr != 0) {
				if (target_pos < 0 && (tick % 30) == 0) {
					target_pos = TargetWheelPos(w.mgr);
					if (target_pos >= 0) {
						std::fprintf(log, "[Radio] station %u is at wheel position %d\n", g_target.load(), target_pos);
						std::fflush(log);
					}
				}
				static const bool club_on = [] {
					const char* v = std::getenv("KYTY_RADIO_CLUB");
					return v == nullptr || std::strcmp(v, "0") != 0;
				}();
				if (club_on && (tick % 100) == 0) { // every 3 s: loading a game may number them again
					FindClub(w.mgr, log);
				}
				g_club_on = club_on;
				uint32_t wc = 0;
				Peek(w.mgr + MGR_WHEEL_CNT, &wc);
				const bool open = WheelOpen(w.mgr, log);
				if (open != was_open) {
					was_open = open;
					if (open) {
						g_open_at_ms = NowMs();
					}
					std::fprintf(log, "[Radio] wheel %s\n", open ? "open" : "closed");
					std::fflush(log);
				}
				static int scan_wait = -1;
				static const bool scan_on = [] {
					const char* v = std::getenv("KYTY_RADIO_SCAN");
					return v == nullptr || std::strcmp(v, "0") != 0;
				}();
				// Once the station list is loaded (~10 s in), and again a minute later if the name object went away.
				static auto last_scan = std::chrono::steady_clock::time_point {};
				if (scan_on && scan_wait < 0 && g_target_hash.load() != 0 && g_name_obj.load() == 0 &&
				    std::chrono::steady_clock::now() - last_scan > std::chrono::seconds(60)) {
					scan_wait = 330;
				}
				// The show's line exists once the station plays: look for it 2 s after tuning in.
				if (scan_on && scan_wait < 0 && g_show_obj.load() == 0 && w.sound_id == g_target.load() && w.radio_on == 1 &&
				    std::chrono::steady_clock::now() - last_scan > std::chrono::seconds(30)) {
					scan_wait = 66;
				}
				if (scan_wait > 0 && --scan_wait == 0) {
					scan_wait            = -1;
					last_scan            = std::chrono::steady_clock::now();
					const uint32_t h     = g_target_hash.load();
					std::thread([log, h]() {
						RunInBackground();
						ScanTexts(log, h);
					}).detach();
				}
				static const bool dump_on = [] {
					const char* v = std::getenv("KYTY_RADIO_DUMP");
					return v != nullptr && std::strcmp(v, "1") == 0;
				}();
				if (dump_on && open) { // which manager fields change while the wheel is browsed
					static uint64_t prev[0x1200 / 8] = {};
					static bool     have = false;
					uint64_t        cur[0x1200 / 8];
					bool            ok = true;
					for (size_t i = 0; i < std::size(cur) && ok; i++) {
						ok = Peek(w.mgr + i * 8, &cur[i]);
					}
					if (ok) {
						if (have) {
							int n = 0;
							for (size_t i = 0; i < std::size(cur); i++) {
								if (cur[i] != prev[i] && n < 24) {
									std::fprintf(log, "[Dump] +0x%03zx: 0x%llx -> 0x%llx\n", i * 8,
									             static_cast<unsigned long long>(prev[i]), static_cast<unsigned long long>(cur[i]));
									n++;
								}
							}
							if (n > 0) {
								std::fprintf(log, "[Dump] ---- tuned=%u\n", w.sound_id);
								std::fflush(log);
							}
						}
						std::memcpy(prev, cur, sizeof(cur));
						have = true;
					}
				}
				UpdateTexts(log);
				if (w.sound_id == g_target.load() && w.hash != 0) {
					g_target_hash = w.hash;
				}
				g_lrec_on = w.radio_on == 1 && w.sound_id == g_target.load();

				{ // $XDG_RUNTIME_DIR/kyty-radio-hook.txt: "<mode> [caller hex]" (read and removed)
					const char*       rt = std::getenv("XDG_RUNTIME_DIR");
					const std::string f  = std::string(rt != nullptr ? rt : "/tmp") + "/kyty-radio-hook.txt";
					if (FILE* q = std::fopen(f.c_str(), "r"); q != nullptr) {
						int                mode   = 1;
						unsigned long long caller = 0;
						const int          got    = std::fscanf(q, "%d %llx", &mode, &caller);
						std::fclose(q);
						std::remove(f.c_str());
						if (got >= 1) {
							g_hook_mode        = mode;
							g_hook_only_caller = got >= 2 ? caller : 0;
							std::fprintf(log, "[Lookup] mode %d, caller 0x%llx\n", mode, caller);
							std::fflush(log);
						}
					}
				}
				{
					const char*       rt = std::getenv("XDG_RUNTIME_DIR");
					const std::string d  = rt != nullptr ? rt : "/tmp";
					if (FILE* q = std::fopen((d + "/kyty-radio-lookups.txt").c_str(), "r"); q != nullptr) {
						std::fclose(q);
						std::remove((d + "/kyty-radio-lookups.txt").c_str());
						if (FILE* o = std::fopen((d + "/kyty-radio-lookups.out").c_str(), "w"); o != nullptr) {
							const uint32_t n   = g_lrec_n.load();
							const uint32_t cnt = n < 1024 ? n : 1024;
							for (uint32_t k = 0; k < cnt; k++) {
								const LookupRec& e = g_lrec[(n - cnt + k) & 1023u];
								std::fprintf(o, "%lld store %u hash %08x -> %llx caller %llx\n", static_cast<long long>(e.ms), e.store, e.hash,
								             static_cast<unsigned long long>(e.result), static_cast<unsigned long long>(e.caller));
							}
							std::fprintf(o, "now %lld total %u\n", static_cast<long long>(NowMs()), n);
							std::fclose(o);
						}
					}
				}
				// The radio manager often has no station while ours plays (the radio at home, some cars): the sound decides too.
				UpdateIcon(w.mgr, g_target_hash.load(),
				           (w.radio_on == 1 && w.sound_id == g_target.load()) || (g_inject.load() && g_heard.load()), log);
				{
					static uint64_t said = 0;
					const uint64_t  n    = g_lookup_subst.load();
					if (n != said) {
						said = n;
						std::fprintf(log, "[Lookup] our line given for a missing segment line (%llu times)\n", static_cast<unsigned long long>(n));
						std::fflush(log);
					}
				}
				RefreshLabel(log, open && w.radio_on == 1 && w.sound_id == g_target.load());
				{ // live gain: $XDG_RUNTIME_DIR/kyty-radio-gain.txt ("1.8"); levels to the log every 10 s
					static int64_t next_lvl = 0;
					const char*    rt       = std::getenv("XDG_RUNTIME_DIR");
					const std::string gf    = std::string(rt != nullptr ? rt : "/tmp") + "/kyty-radio-gain.txt";
					if (FILE* f = std::fopen(gf.c_str(), "r"); f != nullptr) {
						float v = 0;
						if (std::fscanf(f, "%f", &v) == 1 && v > 0.05f && v < 8.0f && v != g_gain.load()) {
							g_gain = v;
							std::fprintf(log, "[Inject] gain %.2f\n", v);
						}
						std::fclose(f);
					}
					if (NowMs() > next_lvl) {
						next_lvl = NowMs() + 10000;
						const uint64_t on = g_lvl_ours_n.exchange(0), os = g_lvl_ours_sq.exchange(0);
						const uint64_t gn = g_lvl_game_n.exchange(0), gs = g_lvl_game_sq.exchange(0);
						auto db = [](uint64_t sq, uint64_t n) { return n == 0 ? -99.0 : 10.0 * std::log10(sq / 1e9 / n + 1e-12); };
						if (on != 0 || gn != 0) {
							std::fprintf(log, "[Level] spotify %.1f dB (gain %.2f) | other stations %.1f dB | underruns %u\n", db(os, on),
							             g_gain.load(), db(gs, gn), g_underruns.load());
							std::fflush(log);
						}
					}
				}
				{
					static uint32_t said = 0;
					if (const uint32_t n = g_song_given.load(); said == 0 && n != 0) {
						said = n;
						std::fprintf(log, "[Lookup] the game asks for our song\n");
						std::fflush(log);
					}
					static uint32_t other = 0;
					static int64_t  other_at = 0;
					if (const uint32_t n = g_song_given_other.load(); n != other && NowMs() > other_at) {
						std::fprintf(log, "[Lookup] the game asks for our song, for a radio that is not the player's (%u times)\n", n);
						std::fflush(log);
						other    = n;
						other_at = NowMs() + 30000;
					}
				}
				ServePeek();
				ServeRefs(log);
				ServeFind(log);
				ServePoke(log);
				{
					std::string ln, full;
					{
						std::lock_guard lk(g_line_lock);
						ln = g_line_now;
					}
					full = ln;
					// The wheel shows its copy of the line even when the segment has none (then the song is in the
					// name): empty it then. A label being built (last 300 ms) keeps the previous decision.
					static bool has_line = false;
					if (NowMs() - g_label_ms.load() > 300) {
						has_line = g_label_line.load();
					}
					if (!has_line) {
						ln.clear();
					}
					UpdateUiCopy(log, full, ln, w.radio_on == 1 && w.sound_id == g_target.load());
				}
				g_st_on     = w.radio_on == 1;
				g_st_open   = open;
				g_st_tuned  = w.station != 0 ? static_cast<int>(w.wheel / 1000) : -1;
				g_st_target = target_pos;
				g_st_count  = static_cast<int>(wc);
				g_st_active = true;
			} else {
				g_st_active = false;
			}
		}
		if (++tick % 8 != 0) {
			continue; // the rest every 240 ms
		}
		if (spotify && !g_hooked) {
			TryInstallHook(log);
		}
		static bool lookup_done = false;
		if (spotify && g_hooked && !lookup_done) { // the module is loaded and verified by now
			lookup_done = true;
			InstallLookupHook(log);
		}
		if (spotify) {
			const Tuned now = ReadTuned();
			// The station must really be playing: its wave player makes blocks (getting into a car with the radio
			// off leaves it "on" and tuned, but silent).
			static uint64_t last_blocks = 0;
			static auto     last_audio  = std::chrono::steady_clock::time_point {};
			const uint64_t  blocks      = g_silenced.load();
			if (blocks != last_blocks) {
				last_blocks = blocks;
				last_audio  = std::chrono::steady_clock::now();
			}
			bool audible = std::chrono::steady_clock::now() - last_audio < std::chrono::milliseconds(600);
			// The club's players come and go with its songs: Spotify goes on through a gap of a few seconds.
			static uint64_t last_club = 0;
			static int64_t  club_ms   = -1000000;
			if (const uint64_t n = g_club_blocks.load(); n != last_club) {
				last_club = n;
				club_ms   = NowMs();
			}
			const bool in_club = NowMs() - club_ms < 3000;
			const bool guest   = in_club && g_guest_alone.load(); // another mod plays there now: Spotify waits
			audible            = audible || (in_club && !guest);
			g_heard            = audible;
			const int64_t quiet = NowMs() - g_sound_ms.load();
			const bool    ours  = quiet < 4000 || (g_has_song.load() && quiet < 15000);
			static bool   was_club = false, was_ours = false, was_guest = false;
			if (in_club != was_club || (in_club && ours != was_ours)) {
				std::fprintf(log, "[Club] %s\n", !in_club ? "left" : ours ? "inside: Spotify" : "inside: its own music (nothing from Spotify)");
				std::fflush(log);
			}
			if (guest != was_guest) {
				was_guest = guest;
				std::fprintf(log, "[Club] %s\n", guest ? "another mod plays its own music: Spotify waits" : "the other mod's music ended");
				std::fflush(log);
			}
			static uint32_t rooms = 0, long_id = 0;
			if (const uint32_t now_in = g_club_heard.exchange(0); now_in != 0 && now_in != rooms) {
				rooms = now_in;
				std::fprintf(log, "[Club] music near: %s%s%s%s\n", now_in & 1 ? "station 1 " : "", now_in & 2 ? "station 2 " : "", now_in & 4 ? "station 3 " : "",
				             now_in & 8 ? "the DJ set" : "");
				std::fflush(log);
			}
			if (const uint32_t id = g_long_id.load(); id != long_id) {
				long_id = id;
				std::fprintf(log, "[Club] another long piece near: id %u, %u samples (left as it is)\n", id, g_long_length.load());
				std::fflush(log);
			}
			was_club    = in_club;
			was_ours    = ours;
			g_club_ours = ours;
			const bool want    = g_inject.load() ? audible : now.radio_on == 1 && now.sound_id == g_target.load() && audible;
			if (want != on_target) {
				on_target = want;
				Playerctl(want ? "play" : "pause");
				std::fprintf(log, "[Radio] %s -> Spotify %s (muted blocks so far %llu)\n", want ? "station tuned" : "station left",
				             want ? "play" : "pause", static_cast<unsigned long long>(g_silenced.load()));
				std::fflush(log);
			}
		}
		g_peek_fail   = 0;
		const Tuned t = ReadTuned();
		const int   fails = g_peek_fail;
		if (!first && t == last) {
			continue;
		}
		first = false;
		last  = t;
		struct timespec ts {};
		clock_gettime(CLOCK_MONOTONIC, &ts);
		std::fprintf(log,
		             "%lld.%03ld [Radio] mgr=0x%llx on=%u station=0x%llx sound_id=%u hash=0x%08x wheel=%u fails=%d\n",
		             static_cast<long long>(ts.tv_sec), ts.tv_nsec / 1000000, static_cast<unsigned long long>(t.mgr),
		             t.radio_on, static_cast<unsigned long long>(t.station), t.sound_id, t.hash, t.wheel, fails);
		std::fflush(log);
	}
}

// The song's cover, for the station's icon: $XDG_RUNTIME_DIR/kyty-spotify-cover.jpg, new at each song.
void CoverThread() {
	const char*       rt    = std::getenv("XDG_RUNTIME_DIR");
	const std::string cover = std::string(rt != nullptr && *rt != '\0' ? rt : "/tmp") + "/kyty-spotify-cover.jpg";
	const std::string tmp   = cover + ".part";
	const std::string host  = "https://i.scdn.co/image/"; // only Spotify's own image host, only plain characters
	std::string       last;
	auto              retry_at = std::chrono::steady_clock::time_point {};
	for (;;) {
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		Track now;
		if (std::chrono::steady_clock::now() < retry_at || !ReadTrack(&now)) {
			continue;
		}
		const std::string url = now.cover;
		if (url == last || url.size() > 200 || url.size() <= host.size() || url.compare(0, host.size(), host) != 0 ||
		    !std::all_of(url.begin() + static_cast<long>(host.size()), url.end(), [](unsigned char c) { return std::isalnum(c) != 0; })) {
			continue;
		}
		std::string small = url; // the 640 px cover's id -> the 300 px one (the icon is 256)
		if (const auto at = small.find("ab67616d0000b273"); at != std::string::npos) {
			small.replace(at, 16, "ab67616d00001e02");
		}
		unlink(tmp.c_str());
		const char* c[] = {"curl", "-fsSL", "--max-time", "6", "-o", tmp.c_str(), small.c_str(), nullptr};
		std::string none;
		CaptureBig(c, &none, 4096, 8000);
		struct stat st {};
		if (stat(tmp.c_str(), &st) == 0 && st.st_size > 0 && std::rename(tmp.c_str(), cover.c_str()) == 0) {
			last = url;
		} else {
			retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		}
	}
}

// Just enough JSON for the speaker's events.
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

// One event of the speaker into g_track.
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
		struct timespec ts {};
		clock_gettime(CLOCK_REALTIME, &ts);
		const int64_t old = ts.tv_sec * 1000ll + ts.tv_nsec / 1000000 - number(at["timestamp_ms"], 0);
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

// Runs the speaker while the game lives, and follows its events.
void SpeakerThread() {
	const std::string pid = std::to_string(getpid());
	{
		const char* rt   = std::getenv("XDG_RUNTIME_DIR");
		const auto  path = std::string(rt != nullptr && *rt != '\0' ? rt : "/tmp") + "/kyty-speaker.log";
		const char* argv[] = {"setsid", Speaker(), "run", pid.c_str(), nullptr};
		posix_spawn_file_actions_t fa;
		posix_spawn_file_actions_init(&fa);
		posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
		posix_spawn_file_actions_adddup2(&fa, STDOUT_FILENO, STDERR_FILENO);
		pid_t child = 0;
		posix_spawnp(&child, "setsid", &fa, nullptr, const_cast<char* const*>(argv), ChildEnv());
		posix_spawn_file_actions_destroy(&fa);
	}
	for (;;) {
		std::this_thread::sleep_for(std::chrono::seconds(2));
		FILE* f = popen("exec \"$KYTY_RADIO_SPEAKER\" ctl trace 2>/dev/null", "r"); // "<ms> <json>" a line
		if (f == nullptr) {
			continue;
		}
		// read(), not getline(): waiting inside a FILE keeps it locked, and the game's exit() would wait for it.
		std::string in;
		char        buf[4096];
		for (ssize_t n = 0; (n = read(fileno(f), buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR);) {
			in.append(buf, n > 0 ? static_cast<size_t>(n) : 0);
			for (size_t end = 0; (end = in.find('\n')) != std::string::npos; in.erase(0, end + 1)) {
				const std::string line = in.substr(0, end);
				const char*       p    = std::strchr(line.c_str(), '{');
				Json              e;
				if (p != nullptr && ParseJson(p, &e)) {
					SpeakerEvent(e);
				}
			}
		}
		pclose(f);
		g_speaker_active = false;
		std::lock_guard lk(g_track_lock);
		g_track = {};
	}
}

#include "phone.inl"

// PPSA01547 01.003.001: the same code and tables, at other addresses.
void UseVersion0103() {
	RVA_RADIO_MGR     = 0xDC08A10;
	RVA_CALLBACK_VT   = 0xA24A5E8;
	RVA_TEXT_VT       = 0xA313E10;
	RVA_WAVE_VTABLE   = 0xA2F1688;
	RVA_GENERATEFRAME = 0x5CC5E0;
	RVA_MIXER         = 0xDC5F198;
	RVA_ICON_BUCKETS  = 0xE296290;
	RVA_ICON_COUNTS   = 0xE294280;
	RVA_ICON_PAGES    = 0xE293280;
	RVA_ICON_SLOTS    = 0xE68B960;
	RVA_ICON_TEX_VT   = 0xA2F4D40;
	RVA_EVENT_MGR     = 0xE684FF0;
	RVA_PAD0          = 0xDF7FCB0;
	RVA_TEXT_LOOKUP   = 0x1E19C40;
	RVA_SONG_TITLE    = 0x69F5BB0;
	RVA_SONG_ARTIST   = 0x69F85E0;
	RVA_STORE_COUNT   = 0xE687974;
	RVA_STORE_BITMAP  = 0xE687988;
	RVA_STORE_POOL    = 0xE687968;
	RVA_STORE_STRIDE  = 0xE687970;
	WHEEL_LABEL_CALLER = 0x3E73E04;
	HUD_LINE_CALLER    = 0x6C2AEAB;
}

// Waits for the game in memory (Kyty maps its image at 0x900000000), checks that it is a version we know, then starts.
void WaitForGame() {
	constexpr uint64_t base       = 0x900000000;
	uint64_t           image_size = 0x8F6C000; // code
	constexpr uint8_t  code[14]   = {0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x53, 0x48};
	struct Bytes {
		uint8_t b[14];
	};
	for (int i = 0; i < 900; i++) { // 3 minutes
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		Bytes    now {};
		uint64_t slot = 0;
		if (Peek(base + 0xA2F1688, &slot) && slot == base + 0x5CC5E0) { // 01.003.001's wave player vtable
			UseVersion0103();
			image_size = 0x8ECC000;
		}
		// The text lookup's first bytes, and a vtable entry that is right only once the image is relocated.
		if (Peek(base + RVA_TEXT_LOOKUP, &now) && std::memcmp(now.b, code, sizeof(code)) == 0 && Peek(base + RVA_WAVE_VTABLE, &slot) &&
		    slot == base + RVA_GENERATEFRAME) {
			g_base = base;
			g_size = image_size;
			if (g_mode_spotify) {
				std::thread(CoverThread).detach();
				if (Speaker() != nullptr) {
					std::thread(SpeakerThread).detach();
				}
				if (image_size == 0x8ECC000) { // 01.003.001
					std::thread(Phone::Start).detach();
				}
			}
			Watch();
			return;
		}
	}
	if (FILE* log = OpenLog(); log != nullptr) {
		std::fprintf(log, "[Radio] GTA VI 01.002.001 or 01.003.001 not found in memory: the mod stays off, nothing was changed\n");
		std::fclose(log);
	}
}

// Every program the launcher script runs loads this library too: only an emulator that runs a game goes on.
bool IsGameProcess() {
	char          exe[4096] = {};
	const ssize_t n         = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	const char*   name      = n > 0 ? std::strrchr(exe, '/') : nullptr;
	if (name == nullptr || std::strncmp(name, "/kyty_emulator", 14) != 0) {
		return false;
	}
	FILE* f = std::fopen("/proc/self/cmdline", "r");
	if (f == nullptr) {
		return false;
	}
	std::string args;
	char        b[1024];
	size_t      got = 0;
	while ((got = std::fread(b, 1, sizeof(b), f)) > 0) {
		args.append(b, got);
	}
	std::fclose(f);
	return args.find(std::string("\0--game\0", 8)) != std::string::npos;
}

__attribute__((constructor)) void OnLoad() {
	if (!IsGameProcess()) {
		return;
	}
	const char* m = std::getenv("KYTY_RADIO_MOD");
	if ((m != nullptr && std::strcmp(m, "0") == 0) || g_started.exchange(true)) {
		return;
	}
	g_mode_spotify = m == nullptr || std::strcmp(m, "watch") != 0;
	if (const char* t = std::getenv("KYTY_RADIO_TARGET"); t != nullptr && *t != '\0') {
		g_target = static_cast<uint32_t>(std::strtoul(t, nullptr, 0));
	}
	std::thread(WaitForGame).detach();
}

} // namespace

// For another mod in the same process: its own music for the club, or nullptr for none (see ClubGuest).
extern "C" __attribute__((visibility("default"))) void kyty_club_guest(float (*guest)(float* left, float* right)) {
	g_guest.store(guest, std::memory_order_release);
}
