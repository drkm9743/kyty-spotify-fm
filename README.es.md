# kyty-spotify-fm

[English](README.md)

Spotify en la radio de GTA VI (KytyPS5-Native, BC-250 con Linux). Sustituye a WKTT: suena lo que tengas en tu Spotify (Spicetify también debería ser compatible), con la portada en la rueda y el nombre de la canción debajo. Si sales del coche o cambias de emisora, se pausa.

La de la versión de Xbox en Windows (Vodka) está en [`xbox`](xbox/README.es.md).

También hay una versión alternativa para usuarios Premium que no necesita la app de Spotify en segundo plano.

![Radio de casa](preview-radio-home.jpg)

![Radio del coche](preview-radio-car.jpg)

Funciona con **PPSA01547 01.003.001** y **PPSA38500 01.002.001**. Con otra versión no hace nada.

## Instalar

Hace falta KytyPS5-Native, `playerctl`, `curl`, `pactl`/`parec` y `g++`.

```
make
cp settings.example settings.local
./launch-gta.sh
```

En `settings.local` va la ruta del juego (`GAME`), tu nombre de usuario (`PLAYER`) y de dónde sale la música (`SOURCE`).

## De dónde sale la música

### `APP EXTERNA`

La de siempre: la app de Spotify para Linux abierta en el mismo PC. Es la opción por defecto (`SOURCE=app` en `settings.local`) y no hay que configurar nada. Si está cerrada, el lanzador la abre.

Con [Spicetify](https://spicetify.app) también debería funcionar (sin probar)

### `ALTAVOZ (PREMIUM)`

El juego aparece en Spotify como un altavoz llamado "GTA VI" y lo manejas desde el móvil, otro PC o donde tengas Spotify. No hace falta la app en este PC. Usa [Soloist](https://developer.spotify.com/documentation/soloist), el programa oficial de Spotify para esto.

Se configura una vez, con el juego cerrado:

```
./speaker.sh setup
```

1. Descarga Soloist de la web de Spotify.
2. Te pide una clave. Se crea en el [panel de desarrolladores](https://developer.spotify.com/dashboard), en "Spotify Soloist API Key". Para crearla hace falta Premium; para escuchar vale también una cuenta gratis.
3. Abre Spotify en otro dispositivo de la misma red y elige "GTA VI" en la lista de dispositivos.

Luego pon `SOURCE=speaker` en `settings.local`. El altavoz solo está encendido mientras juegas.

Si usas `ufw`, el script abre el puerto para tu red mientras emparejas y lo cierra al terminar. Para usarlo con otra cuenta, `./speaker.sh pair`. Para cambiarle el nombre, `SPEAKER_NAME="Otro nombre"` en `settings.local`.

La clave es personal, no la compartas. Se guarda en `~/.local/share/kyty-spotify-fm`. Cada versión de Soloist caduca a los 90 días; el script la renueva solo.

## App del móvil

El móvil del juego tiene una app "Spotify Connect" con la portada, los botones de reproducción, aleatorio, repetir y volumen. De momento solo en PPSA01547.

![Icono en el móvil](preview-phone.jpg)

![La app](preview-phone-2.jpg)

Izquierda y derecha para moverte, X para pulsar, arriba y abajo para el volumen, círculo para cerrar. Mantén X en siguiente o anterior para avanzar o retroceder la canción. Con el altavoz, triángulo enseña la cola.

Usa la letra Noto. Si tienes instalada la app de Spotify, con `python3 letters.py` (necesita `python-fonttools`) usa la de Spotify.

Para jugar sin la app: `KYTY_RADIO_PHONE=0 ./launch-gta.sh`

## The Vault

En el club The Vault también suena tu Spotify, en todas sus salas. Si Spotify no tiene nada que poner, el club sigue con su música. Probado en PPSA01547.

Para dejar el club como estaba: `KYTY_RADIO_CLUB=0 ./launch-gta.sh`

## Otras cosas

Para jugar sin el mod: `KYTY_RADIO_MOD=0 ./launch-gta.sh`

Si algo falla, los logs están en `$XDG_RUNTIME_DIR`: `kyty-radio.log`, `kyty-phone.log` y, con el altavoz, `kyty-speaker.log`.

## Gracias a

[MastaG](https://github.com/MastaG/KytyPS5-Native) por KytyPS5-Native, radio305-ps5 por documentar la radio del juego, y [stb_image y stb_truetype](https://github.com/nothings/stb).

## Aviso legal

Proyecto no oficial hecho por aficionados, para uso personal y educativo. No está afiliado a Rockstar Games, Take-Two Interactive, Sony Interactive Entertainment ni Spotify, ni cuenta con su respaldo o patrocinio. Las marcas, los logotipos y el juego que aparece en las capturas son de sus dueños.

Este repositorio no incluye archivos del juego, firmware, claves ni música, ni ayuda a conseguirlos. Necesitas tu propia copia del juego, obtenida legalmente, y tu propia cuenta de Spotify. El mod solo modifica el juego en memoria mientras está abierto.

Se ofrece tal cual, sin garantías. Úsalo bajo tu responsabilidad: cumplir las leyes de tu país y las condiciones de los servicios que uses es cosa tuya.
