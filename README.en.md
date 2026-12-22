# kyty-spotify-fm

[Español](README.md)

Puts Spotify on the GTA VI radio (KytyPS5-Native, Linux). It takes over WKTT: you hear whatever Spotify is playing, with the cover on the radio wheel and the song name below. Leave the car or change station and it pauses.

![preview](preview.jpg)

It loads with `LD_PRELOAD`, so stock Kyty is fine. No custom build, no root.

Only works with **PPSA38500 01.002.001**. On any other version it does nothing.

## Install

You need KytyPS5-Native, the Spotify app, `playerctl`, `curl`, `pactl`/`parec` and `g++`.

```
make
cp ajustes.ejemplo ajustes.local
./lanzar-gta.sh
```

Set the game path (`JUEGO`) and your user name (`USUARIO`) in `ajustes.local`.

To play without the mod: `KYTY_RADIO_MOD=0 ./lanzar-gta.sh`

If something breaks, the log is in `$XDG_RUNTIME_DIR/kyty-radio.log`.

## Thanks

[MastaG](https://github.com/MastaG/KytyPS5-Native) for KytyPS5-Native, radio305-ps5 for documenting the game's radio, and [stb_image](https://github.com/nothings/stb).

No game files included.
