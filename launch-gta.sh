#!/bin/sh
# Starts GTA VI on the stock Kyty with spotify-fm.so loaded. No root, same saves, settings and DLC licences as always.
#   KYTY_RADIO_MOD=0 ./launch-gta.sh : without the mod        KYTY_LOG=1 ./launch-gta.sh : detailed Kyty log
MOD=$(cd "$(dirname "$0")" && pwd)
# Settings for this PC, see settings.example
GAME=$HOME/Games/PS5/PPSA38500.zar PLAYER=Player SOURCE=app
[ -f "$MOD/settings.local" ] && . "$MOD/settings.local"
ID=$(basename "$GAME" | grep -oE "PPSA[0-9]{5}" | head -n 1); ID=${ID:-PPSA38500}
PKG=${XDG_DATA_HOME:-$HOME/.local/share}/KytyPS5-Native/package

if [ "${KYTY_RADIO_MOD:-spotify}" != 0 ]; then
	[ -f "$MOD/spotify-fm.so" ] || { echo "$MOD/spotify-fm.so is missing (build it with: make -C $MOD)" >&2; exit 1; }
	if [ "$SOURCE" = speaker ]; then
		"$MOD/speaker.sh" ready || { echo "Set up the speaker first: $MOD/speaker.sh setup" >&2; exit 1; }
		export KYTY_RADIO_SPEAKER="$MOD/speaker.sh" ${SPEAKER_NAME:+SPEAKER_NAME="$SPEAKER_NAME"}
	else
		pgrep -x spotify >/dev/null || setsid -f spotify-launcher >/dev/null 2>&1
	fi
	export KYTY_RADIO_MOD=${KYTY_RADIO_MOD:-spotify}
	export KYTY_RADIO_LOGO=${KYTY_RADIO_LOGO:-$MOD/spotify-logo.png}
	export LD_PRELOAD="$MOD/spotify-fm.so${LD_PRELOAD:+:$LD_PRELOAD}"
fi
# Texture read-ahead (a stock Kyty option): far fewer blurry textures when driving fast
export KYTY_APR_LOOKAHEAD=${KYTY_APR_LOOKAHEAD:-3}
if [ "${KYTY_LOG:-0}" = 1 ]; then PRINTF=Console; else PRINTF=Silent; fi
PRESENT=$(sed -n "s/^present_mode=//p" "$HOME/.config/Kyty/Kyty.ini" 2>/dev/null); PRESENT=${PRESENT:-Fifo}
# DLC licences, one per line in this file (the stock launcher skips them in --launcher mode)
DLC=$HOME/.config/KytyPS5-Native/addcont/$ID; [ -f "$DLC" ] || DLC=/dev/null
while read -r dlc _; do
	case "$dlc" in ''|'#'*) continue ;; esac
	set -- --addcont "$dlc" "$@"
done < "$DLC"
PATCH=$HOME/.config/KytyPS5-Native/patches/$ID.xml
[ -f "$PATCH" ] && set -- --game-patch "$PATCH" "$@"
mkdir -p "$PKG" && cd "$PKG" || exit 1
# /usr/bin/kytyps5-run refreshes the user's copy after a Kyty update, then starts the game
exec /usr/bin/kytyps5-run "$GAME" --launcher -- \
	--screen-width 1920 --screen-height 1080 --user-name "$PLAYER" --user-id 1000 \
	--controller-volume 50 --controller-vibration 94 --keyboard-player 0 --present-mode "$PRESENT" --gpu 0 \
	--fullscreen --hide-cursor --flush-draws 0 --trophy-duration 6 --shader-cache --vblank-frequency 60 \
	--console-language 3 --shader-log-direction Silent --shader-log-folder _Shaders \
	--command-buffer-dump-folder _Buffers --printf-direction "$PRINTF" --printf-output-file _kyty.txt \
	--game "$GAME" "$@"
