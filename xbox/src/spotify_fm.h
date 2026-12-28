// kyty-spotify-fm on Windows: GTA VI for Xbox (1.0.2.1) under Vodka, as a plugin of ViceHook.
// What its parts share: the song, the orders for Spotify, the music on its way to the game, the cover.
//   core.cpp     this, without anything of Windows or the game
//   windows.cpp  the Spotify app and Soloist (the "GTA VI" speaker) on Windows
//   station.cpp  the station on the game's radio
//   tiles.cpp    our pictures inside the game: the wheel's and the phone's
//   phone.cpp    the app on the in-game phone
//   plugin.cpp   the plugin itself and its settings
#pragma once
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace Fm {

int64_t NowMs();

struct Track {
	std::string title, artist, id, cover; // cover: its address (the speaker tells it; the app gives the picture itself)
	bool        playing = false;
};
struct Player {
	int64_t     position_ms = 0, duration_ms = 0, at_ms = 0; // the position, and when it was that (NowMs)
	int         volume  = 100;
	bool        shuffle = false;
	std::string repeat  = "off"; // or context, track
	std::string context;         // the playlist or album it plays from
};
struct Snapshot {
	Track   track;
	Player  player;
	bool    active = false; // the Spotify app answers, or it plays on our speaker
	bool    heard  = false; // the game plays the station
	[[nodiscard]] int64_t position() const;
};

enum Source { kApp, kSpeaker };
extern std::atomic<int>  g_source;
extern std::atomic<bool> g_on;             // the station is there
extern std::atomic<bool> g_heard;          // the station sounds in the game now
extern std::atomic<bool> g_speaker_active; // Spotify plays on our speaker (and not on another device)
extern std::atomic<bool> g_app_there;      // the Spotify app answers
extern std::atomic<int>  g_app_volume;     // 0 to 100: what the phone's arrows change with the app as the source

extern std::mutex g_track_lock; // for the two below
extern Track      g_track;
extern Player     g_player;
Snapshot          Look();
bool              ReadTrack(Track* out); // false: nothing to show

// Orders for Spotify, as Soloist's "ctl" takes them: play, pause, toggle, next, prev, seek MS, volume N, shuffle on|off,
// repeat off|context|track, queue N, activate. They wait for Spotify, so windows.cpp runs them on its own threads.
void                     Ask(std::vector<std::string> order);
std::vector<std::string> NextOrder(int wait_ms); // empty: none came
extern std::mutex               g_queue_lock;
extern std::vector<std::string> g_queue; // "title - artists"
extern std::atomic<int>         g_queue_gen;

// The music: 48 kHz stereo, from the capture thread to the game's audio thread.
void     Push(const float* stereo, size_t frames, float undo); // undo: what brings the captured level back to Spotify's own
bool     PopBlock(float (&block)[2][256]);
void     Flush();
void     SetGain(float gain); // over Spotify's own level (1: as it is)
struct Levels {
	float    ours_db = -99.0f, raw_peak = 0.0f; // what the game got, and the loudest sample as captured
	uint32_t blocks = 0, missing = 0;
};
Levels TakeLevels(); // since the last call

// The cover.
struct Picture {
	int                  w = 0, h = 0;
	std::vector<uint8_t> rgb;
};
bool                           SetCover(const uint8_t* file, size_t size, const std::string& song, bool from_app); // a JPEG or PNG
std::shared_ptr<const Picture> GetCover(int* gen);
void                           NoCover();
std::string                    CoverUrl(const std::string& cover); // the address to fetch, empty when it is not Spotify's own host

// Texts for the wheel.
std::string WheelField(const std::string& in, size_t max); // one line without markup, cut at a letter
std::string GameUpper(const std::string& in);
std::string AmpersandArtists(std::string artists);         // "A, B, C" -> "A, B & C"

// Soloist's events, one JSON object a line.
void SpeakerLine(const std::string& line);
void ReadQueue(const std::string& out); // of "ctl queue"

// ---- windows.cpp
namespace Os {
void        Start();                          // starts the threads, once
void        Stop();                           // ends them and gives Spotify's volume back
bool        SpeakerReady();                   // speaker.cmd has been through
std::string Problem();                        // what keeps the music from coming ("": nothing)
void        SpeakerName(const std::string& name);
} // namespace Os

// ---- station.cpp
bool StationOn();                           // script thread; false: not this version of the game
void RadioFrame(int64_t now);               // script thread, each frame
void DrawWheel(float width, float height); // over the wheel, only what the game does not show yet
void StationOff();                          // everything as it was
void Tune();                                // the player's radio to it

// ---- tiles.cpp
namespace Tiles {
std::vector<uint32_t> LogoTile();                      // 256 x 256, ARGB
std::vector<uint32_t> CoverTile(const Picture& from);
std::vector<uint8_t>  Encode(const std::vector<uint32_t>& argb, int side, bool bc3); // as the game holds it: BC3 or BC7
bool                  Loaded(uint64_t image, uint64_t key);
void                  Start();     // its thread makes them ready
void                  Stop();      // the game's own again
bool                  PhoneIcon(); // the game draws our icon itself
int                   PhoneIconReads(); // how often it took it, -1: it cannot
// Script thread, each frame: the wheel's picture for our station. WANT: 0 the logo, else the cover of that number.
void Wheel(uint64_t image, uint64_t manager, uint32_t station, bool open, int want, int64_t now);
bool Shown(int want, int64_t now); // the wheel has that one
void Leave(uint32_t station);
} // namespace Tiles

// ---- phone.cpp
namespace Phone {
void Start();                          // script thread, once
void Show(bool on);                    // the app on the phone's home screen
void Frame(bool menu);                 // script thread, each frame; menu: a mod's menu is open and has the buttons
bool Key(uint32_t vk, bool down, bool repeated); // true: it was for the app
bool Open();                           // the app is on the phone: the buttons are its own
void Unload();
const std::vector<uint8_t>& Logo(int size); // the logo's disc, RGBA, size x size; empty without the file
} // namespace Phone

} // namespace Fm
