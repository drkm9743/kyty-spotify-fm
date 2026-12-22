#!/bin/sh
# "GTA VI" as a Spotify speaker, with Soloist, Spotify's own program.
#   ./speaker.sh setup    download it, save your key and pair it (only once)
#   ./speaker.sh pair     pair it again, e.g. with another account
#   ./speaker.sh update   get the latest build (each one expires after 90 days; it also updates on its own)
# "run" and "ctl" are for the mod.
msg() { # English, or Spanish on a Spanish system
	case "${LC_ALL:-${LC_MESSAGES:-$LANG}}" in es*) echo "$2" ;; *) echo "$1" ;; esac
}
NAME=${SPEAKER_NAME:-GTA VI}
BASE=${XDG_DATA_HOME:-$HOME/.local/share}/kyty-spotify-fm
DATA=$BASE/data
CACHE=${XDG_CACHE_HOME:-$HOME/.cache}/kyty-spotify-fm
BIN=$BASE/soloist
URL=https://soloist-builds.spotifycdn.com/soloist_release_x86_64.tar.gz

download() {
	mkdir -p "$BASE" && tmp=$(mktemp -d "$BASE/.new.XXXXXX") || return 1
	if curl -fsSL --max-time 120 -o "$tmp/s.tgz" "$URL" && tar -xzf "$tmp/s.tgz" -C "$tmp" soloist && "$tmp/soloist" --version; then
		mv -f "$tmp/soloist" "$BIN"; ok=0
	else
		ok=1
	fi
	rm -rf "$tmp"
	return $ok
}

age() { # age of the installed build, in days
	f=$("$BIN" --version 2>/dev/null | sed -n 's/.* build \([0-9]*\) .*/\1/p')
	echo $((($(date +%s) - ${f:-0}) / 86400))
}

pair() {
	"$BIN" -n "$NAME" --data-dir "$DATA" --cache-dir "$CACHE" --pair > "$BASE/pair.log" 2>&1 &
	s=$!
	net= port=
	trap '[ -n "$net" ] && sudo ufw delete allow from "$net" to any port "$port" proto tcp >/dev/null; kill $s 2>/dev/null' EXIT
	trap 'exit 1' INT TERM
	if systemctl is-active -q ufw; then
		for _ in 1 2 3 4 5 6 7 8 9 10; do
			port=$(ss -tlnp | grep "pid=$s," | sed -n 's/.* 0\.0\.0\.0:\([0-9]*\) .*/\1/p' | head -1)
			[ -n "$port" ] && break
			sleep 1
		done
		dev=$(ip -4 route show default | sed -n 's/.* dev \([^ ]*\).*/\1/p' | head -1)
		r=$(ip -4 route show dev "$dev" scope link | awk '$1 ~ /\// {print $1; exit}')
		if [ -n "$port" ] && [ -n "$r" ]; then
			msg "Opening the firewall for your network only ($r), just while pairing:" "El cortafuegos se abre solo para tu red ($r) y solo mientras emparejas:"
			sudo ufw allow from "$r" to any port "$port" proto tcp >/dev/null && net=$r
		fi
	fi
	echo
	msg "Open Spotify on your phone or another PC in your network, tap the devices icon and pick \"$NAME\"." \
		"Abre Spotify en el móvil o en otro PC de tu red, toca el icono de dispositivos y elige \"$NAME\"."
	msg "Waiting... (Ctrl+C to cancel)" "Esperando... (Ctrl+C para cancelar)"
	if wait $s; then
		touch "$BASE/paired"; msg "Paired." "Emparejado."
	else
		msg "Pairing failed:" "No se ha podido emparejar:"; tail -5 "$BASE/pair.log"; exit 1
	fi
}

case "$1" in
setup)
	if [ -f "$DATA/soloist.pid" ] && kill -0 "$(cat "$DATA/soloist.pid")" 2>/dev/null; then
		msg "Close the game first." "Cierra antes el juego." >&2; exit 1
	fi
	[ -x "$BIN" ] || { msg "Downloading Soloist from Spotify..." "Descargando Soloist de Spotify..."; download || { msg "Download failed" "No se ha podido descargar" >&2; exit 1; }; }
	mkdir -p "$DATA" "$CACHE" && chmod 700 "$BASE" "$DATA" || exit 1
	msg "Create your key at https://developer.spotify.com/dashboard, under \"Spotify Soloist API Key\" (Premium account)." \
		"Crea tu clave en https://developer.spotify.com/dashboard, apartado \"Spotify Soloist API Key\" (con cuenta Premium)."
	msg "Paste it here and press Enter; it won't show as you type:" "Pégala aquí y pulsa Intro; no se verá al escribir:"
	"$BIN" setup-api-key --data-dir "$DATA" || exit 1
	pair
	;;
pair) pair ;;
update) download ;;
ready) [ -x "$BIN" ] && [ -f "$BASE/paired" ] ;;
ctl) shift; exec "$BIN" ctl "$@" --data-dir "$DATA" ;;
run) # run PID: on while the game runs
	[ "$(age)" -gt 60 ] && download
	for _ in 1 2 3 4 5 6 7 8 9 10; do
		pactl list short sinks | grep -q kyty_spotify && break
		sleep 1
	done
	while kill -0 "$2" 2>/dev/null; do
		"$BIN" -n "$NAME" --data-dir "$DATA" --cache-dir "$CACHE" --cache-size 1024 --ws 127.0.0.1:0 \
			--audio-device kyty_spotify --initial-volume 100 &
		s=$!
		while kill -0 "$2" 2>/dev/null && kill -0 $s 2>/dev/null; do sleep 2; done
		kill $s 2>/dev/null
		wait $s
		[ $? = 10 ] && download
		sleep 3
	done
	;;
*) sed -n '2,6p' "$0"; exit 1 ;;
esac
