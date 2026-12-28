# kyty-spotify-fm para Xbox (Vodka)

[English](README.md)

Spotify en la radio de GTA VI, para la versión de Xbox **1.0.2.1** en Windows con el launcher Vodka (ViceHook). Para KytyPS5-Native en Linux, mira [el README principal](../README.es.md).

Suena lo que tengas en tu Spotify, con la portada en la rueda y el nombre de la canción debajo. Solo suena con la radio encendida y en su emisora, esté el motor en marcha o no: si la apagas, sales del coche o cambias de emisora, se pausa.

Es un mod aparte: `SpotifyFM.asi`. Funciona solo, y un menú de mods puede manejarlo (mira [Para otros mods](#para-otros-mods)).

Ocupa el sitio de WKTT, la emisora de tertulias, como la versión de consola: mientras el mod está puesto, sus programas no se oyen, tampoco en otros coches. Las emisoras de música no se tocan. En la rueda sale el logotipo de Spotify, y la portada cuando suena una canción. Con otra versión del juego no hace nada.

## Instalar

[Compílalo](#compilar) y copia `SpotifyFM.asi` y la carpeta `SpotifyFM` en la carpeta `mods` de Vodka. Al arrancar por primera vez se crea `SpotifyFM/settings.txt`; los cambios valen al momento, con el juego abierto.

| Ajuste | Qué hace |
| --- | --- |
| `SOURCE` | `app` o `speaker`, mira abajo |
| `GAIN` | el volumen respecto al del propio Spotify (1.0: igual) |
| `NAME` | el nombre de la emisora en la rueda |
| `COVER`, `PHONE` | con 0 quitas la portada de la rueda (queda el logotipo) o la app del móvil |
| `SPEAKER_NAME` | el nombre del altavoz en Spotify |
| `MOD` | 0: el mod no hace nada |

## De dónde sale la música

### `app`

La app de Spotify en el mismo PC. Es lo que viene puesto y no hay que preparar nada. Si está cerrada, el mod la abre. Mientras el juego está abierto, la app queda casi muda en el mezclador de Windows: como en la versión de consola, su sonido sale solo por las radios del juego. Si le das al play sin una radio puesta, la canción avanza pero no se oye. Al cerrar el juego, o si se cuelga, Spotify se pausa y recupera su volumen. Hace falta Windows 10 2004 o posterior.

### `speaker` (Premium)

El juego sale en Spotify como un altavoz llamado «GTA VI», y lo controlas desde el móvil, otro PC o donde tengas Spotify. Usa [Soloist](https://developer.spotify.com/documentation/soloist), el programa de Spotify para esto. Se prepara una vez, con el juego cerrado: abre `SpotifyFM/speaker.cmd`.

1. Descarga Soloist de Spotify.
2. Te pide una clave. Créala en el [panel de desarrolladores](https://developer.spotify.com/dashboard), en «Spotify Soloist API Key». Hace falta Premium para crearla.
3. Abre Spotify en otro dispositivo de la misma red y elige «GTA VI» en la lista de dispositivos.

Luego pon `SOURCE=speaker`. La clave es personal, no la compartas. Se guarda en `%LOCALAPPDATA%\SpotifyFM`. Para usar otra cuenta: `speaker.cmd pair`. Cada versión de Soloist caduca a los 90 días; el mod la renueva solo.

## App del móvil

El móvil del juego tiene una app «Spotify Connect» con la portada, los botones de reproducción, aleatorio, repetir y volumen.

Izquierda y derecha para moverte, A para pulsar, arriba y abajo para el volumen, B para cerrar. Mantén A en siguiente o anterior para avanzar o retroceder la canción. Con el altavoz, Y enseña la cola. Con el teclado: flechas, Intro, Retroceso y Tabulador.

Usa la letra Noto. Con la app de Spotify de spotify.com instalada, `py letters.py` (necesita `py -m pip install fonttools brotli`) usa la de Spotify.

## Para otros mods

Por los eventos de ViceHook. `spotify_fm_do` pide: `{"do":"station","value":1}`, `tune`, `toggle`, `next`, `prev`, `{"do":"loudness","value":6}` (dB sobre `GAIN`). `spotify_fm` cuenta cada segundo: `{"on":true,"heard":true,"song":"...","problem":""}`.

## Compilar

Desde Linux o WSL, con `pip install ziglang`: `VICEHOOK_SDK=/ruta/a/ViceHook/SDK ./build.sh`. El resultado queda en `out/`.

Si algo falla, el registro es el de ViceHook (`ViceHook.log`), en las líneas que empiezan por «Spotify FM».

## Gracias a

[abekone1](https://github.com/abekone1), que ha hecho esta versión, [ViceHook](https://github.com/0x000NULL/vicehook) por los enganches, radio305-ps5 por documentar la radio del juego, [stb_image y stb_truetype](https://github.com/nothings/stb), y Noto Sans (OFL, en `fonts/`).

## Aviso legal

Proyecto no oficial hecho por aficionados, para uso personal y educativo. No está afiliado a Rockstar Games, Take-Two Interactive, Microsoft, Sony Interactive Entertainment ni Spotify, ni cuenta con su respaldo o patrocinio. Las marcas, los logotipos y el juego que aparece en las capturas son de sus dueños.

Este repositorio no incluye archivos del juego, firmware, claves ni música, ni ayuda a conseguirlos. Necesitas tu propia copia del juego, obtenida legalmente, y tu propia cuenta de Spotify. El mod solo modifica el juego en memoria mientras está abierto.

Se ofrece tal cual, sin garantías. Úsalo bajo tu responsabilidad: cumplir las leyes de tu país y las condiciones de los servicios que uses es cosa tuya.
