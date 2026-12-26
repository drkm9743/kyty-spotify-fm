# kyty-spotify-fm for Xbox (Vodka)

[Español](README.es.md)

Spotify on the GTA VI radio, for the Xbox build **1.0.2.1** on Windows with the Vodka launcher (ViceHook). This is the `vodka` branch: the one for KytyPS5-Native on Linux is `main`.

You hear whatever your Spotify is playing, with the cover on the radio wheel and the song name below. Leave the car or change station and it pauses.

It is a mod of its own: `SpotifyFM.asi`. It works alone, and [EtherMenu](https://github.com/drkm9743/EtherMenu-GTAVI) has a "Spotify radio" page that drives it.

Unlike the console version it doesn't take over WKTT: it uses a station the game has but hides, so none is lost. It is the last one on the wheel. On any other version of the game it does nothing.

## Install

Copy `SpotifyFM.asi` and the folder `SpotifyFM` into Vodka's `mods` folder. The first start writes `SpotifyFM/settings.txt`; changes to it count at once, with the game open.

| Setting | What it does |
| --- | --- |
| `SOURCE` | `app` or `speaker`, see below |
| `GAIN` | how loud, over Spotify's own level (1.0: the same) |
| `NAME` | the station's name on the wheel |
| `COVER`, `PHONE` | 0 takes away the cover on the wheel, or the phone app |
| `SPEAKER_NAME` | the speaker's name in Spotify |
| `MOD` | 0: the mod does nothing |

## Music source

### `app`

The Spotify app on the same PC. This is the default and needs no setup. The mod opens it if it's closed. While the station plays, the app is almost silent in Windows' volume mixer, because its sound comes out in the game; its volume is given back afterwards. Needs Windows 10 2004 or newer.

### `speaker` (Premium)

The game shows up in Spotify as a speaker called "GTA VI", and you control it from your phone, another PC or wherever you have Spotify. It uses [Soloist](https://developer.spotify.com/documentation/soloist), Spotify's own program for this. Set it up once, with the game closed: open `SpotifyFM/speaker.cmd`.

1. It downloads Soloist from Spotify.
2. It asks for a key. Create one in the [developer dashboard](https://developer.spotify.com/dashboard), under "Spotify Soloist API Key". You need Premium to create it.
3. Open Spotify on another device in the same network and pick "GTA VI" from the device list.

Then set `SOURCE=speaker`. The key is personal, don't share it. It's stored in `%LOCALAPPDATA%\SpotifyFM`. To use another account: `speaker.cmd pair`. Each Soloist build expires after 90 days; the mod updates it on its own.

## Phone app

The in-game phone has a "Spotify Connect" app with the cover, playback buttons, shuffle, repeat and volume.

Left and right to move, A to press, up and down for the volume, B to close. Hold A on next or previous to move through the song. With the speaker, Y shows the queue. On the keyboard: arrows, Enter, Backspace and Tab.

It uses the Noto font. With the Spotify app from spotify.com installed, `py letters.py` (needs `py -m pip install fonttools brotli`) makes it use Spotify's.

## For other mods

On ViceHook's event bus. `spotify_fm_do` asks: `{"do":"station","value":1}`, `tune`, `toggle`, `next`, `prev`, `{"do":"loudness","value":6}` (dB over `GAIN`). `spotify_fm` tells every second: `{"on":true,"heard":true,"song":"...","problem":""}`.

## Build

From Linux or WSL, with `pip install ziglang`: `VICEHOOK_SDK=/path/to/ViceHook/SDK ./build.sh`. The result is in `out/`.

If something breaks, the log is ViceHook's (`ViceHook.log`), in the lines that begin with "Spotify FM".

## Thanks

ViceHook for the hooks, radio305-ps5 for documenting the game's radio, [stb_image and stb_truetype](https://github.com/nothings/stb), and Noto Sans (OFL, in `fonts/`).

## Disclaimer

Unofficial fan project, made for personal and educational use. Not affiliated with, endorsed by or sponsored by Rockstar Games, Take-Two Interactive, Microsoft, Sony Interactive Entertainment or Spotify. All trademarks, logos and the game shown in the screenshots belong to their owners.

This repo has no game files, firmware, keys or music, and doesn't help you get them. You need your own legally obtained copy of the game and your own Spotify account. The mod only changes the game in memory while it runs.

Provided as is, with no warranty. Use it at your own risk; following the laws of your country and the terms of the services you use is up to you.
