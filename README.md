# kyty-spotify-fm

[English](README.en.md)

Pone Spotify en la radio de GTA VI (KytyPS5-Native, Linux). Sustituye a WKTT: suena lo que tengas en Spotify, con la portada en la rueda y el nombre de la canción debajo. Si sales del coche o cambias de emisora, se pausa.

![preview](preview.jpg)

Se carga con `LD_PRELOAD`, así que vale el Kyty normal, sin compilar nada raro ni usar root.

Solo funciona con **PPSA38500 01.002.001**. Con otra versión no hace nada.

## Instalar

Hace falta KytyPS5-Native, la app de Spotify, `playerctl`, `curl`, `pactl`/`parec` y `g++`.

```
make
cp ajustes.ejemplo ajustes.local
./lanzar-gta.sh
```

En `ajustes.local` va la ruta del juego y tu nombre de usuario.

Para jugar sin el mod: `KYTY_RADIO_MOD=0 ./lanzar-gta.sh`

Si algo falla, el log está en `$XDG_RUNTIME_DIR/kyty-radio.log`.

## Gracias a

[MastaG](https://github.com/MastaG/KytyPS5-Native) por KytyPS5-Native, radio305-ps5 por documentar la radio del juego, y [stb_image](https://github.com/nothings/stb).

No incluye nada del juego.
