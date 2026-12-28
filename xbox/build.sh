#!/bin/sh
# Builds SpotifyFM.asi and volume.exe from Linux or WSL with zig (pip install ziglang).
#   VICEHOOK_SDK=/path/to/ViceHook/SDK ./build.sh
# out/ is then what goes into Vodka's mods folder.
set -eu
A=$(cd "$(dirname "$0")" && pwd)
SDK=${VICEHOOK_SDK:?set VICEHOOK_SDK to the SDK folder of ViceHook}
D=$A/out/SpotifyFM
mkdir -p "$A/obj" "$D/fonts"
CXX="python3 -m ziglang c++ -target x86_64-windows-gnu -mcpu=x86_64_v3 -std=c++23 -O2 -g0 -Wall -Wextra -Wno-nullability-completeness -DNOMINMAX -DWIN32_LEAN_AND_MEAN -I$A/src -I$A/../src -I$SDK/inc"
$CXX -shared -s -o "$A/obj/SpotifyFM.dll" "$A/src/core.cpp" "$A/src/station.cpp" "$A/src/tiles.cpp" "$A/src/phone.cpp" "$A/src/windows.cpp" "$A/src/plugin.cpp" \
	"$SDK/lib/ViceHook.lib" -luser32 -lkernel32 -lole32 -lwinhttp
$CXX -s -Wl,--subsystem,windows -o "$A/obj/volume.exe" "$A/src/volume.cpp" -lole32 -lshell32 -luser32
cp "$A/obj/SpotifyFM.dll" "$A/out/SpotifyFM.asi"
cp "$A/obj/volume.exe" "$A/../spotify-logo.png" "$A/speaker.cmd" "$A/letters.py" "$D/"
cp "$A"/fonts/* "$D/fonts/"
ls -la "$A/out" "$D"
