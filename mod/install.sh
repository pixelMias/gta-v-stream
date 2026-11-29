#!/bin/bash
# Installs GtaStream.asi (the game mod) into the GTA V folder, next to ScriptHookV.dll and dinput8.dll.
# Downloads the newest build of main from GitHub Actions (needs the gh CLI, logged in).
#   mod/install.sh            install or update
#   mod/install.sh --remove   remove it again
#   mod/install.sh path/to/GtaStream.asi   install a local file
set -euo pipefail
GTA="${GTA_DIR:-$HOME/.local/share/Steam/steamapps/common/Grand Theft Auto V}"
REPO="pixelMias/gta-v-stream"

if [ ! -f "$GTA/GTA5.exe" ]; then echo "GTA5.exe nicht gefunden in: $GTA (GTA_DIR setzen)"; exit 1; fi
if [ "${1:-}" = "--remove" ]; then
  rm -v "$GTA/GtaStream.asi" "$GTA/GtaStream.log" 2>/dev/null || true
  echo "GtaStream entfernt. ScriptHook V bleibt (Rückbau: ~/Dokumente/gta/scripthookv/uninstall.sh)."
  exit 0
fi
if [ ! -f "$GTA/ScriptHookV.dll" ] || [ ! -f "$GTA/dinput8.dll" ]; then
  echo "ScriptHook V fehlt im Spielordner (ScriptHookV.dll + dinput8.dll). Erst ScriptHook V installieren."; exit 1
fi

if [ -n "${1:-}" ]; then
  SRC="$1"
else
  TMP=$(mktemp -d)
  trap 'rm -rf "$TMP"' EXIT
  RUN=$(gh run list --repo "$REPO" --workflow mod.yml --branch "${BRANCH:-main}" --status success --limit 1 --json databaseId -q '.[0].databaseId')
  if [ -z "$RUN" ]; then echo "Kein erfolgreicher Mod-Build auf ${BRANCH:-main} gefunden."; exit 1; fi
  gh run download "$RUN" --repo "$REPO" -n GtaStream-asi -D "$TMP"
  SRC="$TMP/GtaStream.asi"
  echo "Build $RUN geladen"
fi
cp -v "$SRC" "$GTA/GtaStream.asi"
echo "Fertig. Spiel starten (Story-Modus); Log: $GTA/GtaStream.log"
