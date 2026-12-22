#!/bin/sh
# Lanza GTA VI con el Kyty OFICIAL (el de pacman) y carga el mod externo spotify-fm.so. No necesita root ni un Kyty
# compilado, y usa las mismas partidas, ajustes y licencias DLC que siempre.
#   KYTY_RADIO_MOD=0 lanzar-gta.sh  : sin el mod        KYTY_LOG=1 lanzar-gta.sh : registro detallado de Kyty
MOD=$(cd "$(dirname "$0")" && pwd)
# Ajustes de este PC, que no se suben a GitHub (ver ajustes.ejemplo)
JUEGO=$HOME/Games/PS5/PPSA38500.zar USUARIO=Jugador
[ -f "$MOD/ajustes.local" ] && . "$MOD/ajustes.local"
PKG=${XDG_DATA_HOME:-$HOME/.local/share}/KytyPS5-Native/package

if [ "${KYTY_RADIO_MOD:-spotify}" != 0 ]; then
	[ -f "$MOD/spotify-fm.so" ] || { echo "Falta $MOD/spotify-fm.so (se crea con: make -C $MOD)" >&2; exit 1; }
	pgrep -x spotify >/dev/null || setsid -f spotify-launcher >/dev/null 2>&1
	export KYTY_RADIO_MOD=${KYTY_RADIO_MOD:-spotify}
	export KYTY_RADIO_LOGO=${KYTY_RADIO_LOGO:-$MOD/spotify-logo.png}
	export LD_PRELOAD="$MOD/spotify-fm.so${LD_PRELOAD:+:$LD_PRELOAD}"
fi
# Lectura anticipada de texturas (opción del Kyty oficial): quita casi todo el emborronado al conducir rápido
export KYTY_APR_LOOKAHEAD=${KYTY_APR_LOOKAHEAD:-3}
if [ "${KYTY_LOG:-0}" = 1 ]; then PRINTF=Console; else PRINTF=Silent; fi
PRESENT=$(sed -n "s/^present_mode=//p" "$HOME/.config/Kyty/Kyty.ini" 2>/dev/null); PRESENT=${PRESENT:-Fifo}
# Licencias DLC: una por línea en este archivo (el lanzador oficial no las añade en modo --launcher)
DLC=$HOME/.config/KytyPS5-Native/addcont/PPSA38500; [ -f "$DLC" ] || DLC=/dev/null
while read -r dlc _; do
	case "$dlc" in ''|'#'*) continue ;; esac
	set -- --addcont "$dlc" "$@"
done < "$DLC"
mkdir -p "$PKG" && cd "$PKG" || exit 1
# /usr/bin/kytyps5-run pone al día la copia del usuario si pacman ha actualizado Kyty, y lanza el juego
exec /usr/bin/kytyps5-run "$JUEGO" --launcher -- \
	--screen-width 1920 --screen-height 1080 --user-name "$USUARIO" --user-id 1000 \
	--controller-volume 50 --controller-vibration 94 --keyboard-player 0 --present-mode "$PRESENT" --gpu 0 \
	--fullscreen --hide-cursor --flush-draws 0 --trophy-duration 6 --shader-cache --vblank-frequency 60 \
	--console-language 3 --shader-log-direction Silent --shader-log-folder _Shaders \
	--command-buffer-dump-folder _Buffers --printf-direction "$PRINTF" --printf-output-file _kyty.txt \
	--game "$JUEGO" \
	--game-patch "$HOME/.config/KytyPS5-Native/patches/PPSA38500.xml" "$@"
