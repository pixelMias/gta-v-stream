#!/bin/bash
# Baut GtaStreamCore.dll lokal mit mingw-w64 (sudo apt install mingw-w64) und kopiert sie in den GTA-Ordner.
# Der Lader (GtaStream.asi, MSVC aus GitHub Actions) lädt den neuen Kern im laufenden Spiel nach (GTA muss vorne sein).
#   mod/build-local.sh          bauen, installieren, auf "Core geladen" warten
set -euo pipefail
cd "$(dirname "$0")/GtaStream.Mod"
G="$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto V"; L="$G/GtaStream.log"
OUT="$(mktemp -d)/GtaStreamCore.dll"
x86_64-w64-mingw32-g++-posix -std=c++20 -O2 -shared -static -static-libgcc -static-libstdc++ \
  -DGTASTREAM_CORE -D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -DWIN32_LEAN_AND_MEAN -Isrc \
  src/core.cpp src/game.cpp src/recorder.cpp src/server.cpp -o "$OUT" -lws2_32
n=$(stat -c %s "$L" 2>/dev/null || echo 0)
cp "$OUT" "$G/GtaStreamCore.dll"
for _ in $(seq 40); do tail -c +$((n+1)) "$L" 2>/dev/null | grep -q 'Core geladen' && { echo "Kern neu geladen"; exit 0; }; sleep 1; done
echo "Kern kopiert, aber noch nicht geladen (GTA im Hintergrund oder nicht gestartet?)"
