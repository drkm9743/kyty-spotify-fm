# kyty-spotify-fm

[Español](README.es.md)

Spotify on the GTA VI radio (KytyPS5-Native, BC-250 on Linux). It takes over WKTT: you hear whatever your Spotify (Spicetify should be compatible too) is playing, with the cover on the radio wheel and the song name below. Leave the car or change station and it pauses.

The one for the Xbox build on Windows (Vodka) is in [`xbox`](xbox/README.md).

An alternative version for Premium users that doesn't require the Spotify app in the background is also provided.

![Radio at home](preview-radio-home.jpg)

![Car radio](preview-radio-car.jpg)

Works with **PPSA01547 01.003.001** and **PPSA38500 01.002.001**. On any other version it does nothing.

## Install

You need KytyPS5-Native, `playerctl`, `curl`, `pactl`/`parec` and `g++`.

```
make
cp settings.example settings.local
./launch-gta.sh
```

Set the game path (`GAME`), your user name (`PLAYER`) and the music source (`SOURCE`) in `settings.local`.

## Music source

### `EXTERNAL APP`

The Spotify app for Linux, open on the same PC. This is the default (`SOURCE=app` in `settings.local`) and needs no setup. The launcher opens it if it's closed.

[Spicetify](https://spicetify.app) should work too (untested)

### `SPEAKER (PREMIUM)`
  
The game shows up in Spotify as a speaker called "GTA VI", and you control it from your phone, another PC or wherever you have Spotify. You don't need the app on this PC. It uses [Soloist](https://developer.spotify.com/documentation/soloist), Spotify's own program for this.

Set it up once, with the game closed:

```
./speaker.sh setup
```

1. It downloads Soloist from Spotify.
2. It asks for a key. Create one in the [developer dashboard](https://developer.spotify.com/dashboard), under "Spotify Soloist API Key". You need Premium to create it, but free accounts can listen too.
3. Open Spotify on another device in the same network and pick "GTA VI" from the device list.

Then set `SOURCE=speaker` in `settings.local`. The speaker is only on while you play.

If you use `ufw`, the script opens the port to your network while pairing and closes it afterwards. To use another account, run `./speaker.sh pair`. To rename it, set `SPEAKER_NAME="Other name"` in `settings.local`.

The key is personal, don't share it. It's stored in `~/.local/share/kyty-spotify-fm`. Each Soloist build expires after 90 days; the script updates it on its own.

## Phone app

The in-game phone has a "Spotify Connect" app with the cover, playback buttons, shuffle, repeat and volume. Only on PPSA01547 for now.

![Icon on the phone](preview-phone.jpg)

![The app](preview-phone-2.jpg)

Left and right to move, X to press, up and down for the volume, circle to close. Hold X on next or previous to move through the song. With the speaker, triangle shows the queue.

It uses the Noto font. If you have the Spotify app installed, `python3 letters.py` (needs `python-fonttools`) makes it use Spotify's.

To play without the app: `KYTY_RADIO_PHONE=0 ./launch-gta.sh`

## The Vault

The club The Vault plays your Spotify too, in all its rooms. If Spotify has nothing to play, the club keeps its own music. Tested on PPSA01547.

To leave the club alone: `KYTY_RADIO_CLUB=0 ./launch-gta.sh`

## Other stuff

To play without the mod: `KYTY_RADIO_MOD=0 ./launch-gta.sh`

If something breaks, the logs are in `$XDG_RUNTIME_DIR`: `kyty-radio.log`, `kyty-phone.log` and, with the speaker, `kyty-speaker.log`.

## Thanks

[MastaG](https://github.com/MastaG/KytyPS5-Native) for KytyPS5-Native, radio305-ps5 for documenting the game's radio, and [stb_image and stb_truetype](https://github.com/nothings/stb).

## Disclaimer

Unofficial fan project, made for personal and educational use. Not affiliated with, endorsed by or sponsored by Rockstar Games, Take-Two Interactive, Sony Interactive Entertainment or Spotify. All trademarks, logos and the game shown in the screenshots belong to their owners.

This repo has no game files, firmware, keys or music, and doesn't help you get them. You need your own legally obtained copy of the game and your own Spotify account. The mod only changes the game in memory while it runs.

Provided as is, with no warranty. Use it at your own risk; following the laws of your country and the terms of the services you use is up to you.
