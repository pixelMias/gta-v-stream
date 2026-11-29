#!/bin/bash
# Startet, stoppt oder startet den Studio-Host im Hintergrund neu (ohne Terminal). Log: studio.log im Repo-Ordner.
#   studio/host.sh start | stop | restart | status
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PIDFILE="$ROOT/.studio-host.pid"

running() { [ -f "$PIDFILE" ] && kill -0 "$(cat "$PIDFILE")" 2>/dev/null; }

case "${1:-status}" in
  start)
    if running; then echo "läuft schon (PID $(cat "$PIDFILE"))"; exit 0; fi
    if pgrep -f "bin/[A-Za-z]*/net8.0/GtaStream.Studio" >/dev/null; then echo "Ein anderer Studio-Host läuft (z. B. im Terminal). Erst dort beenden."; exit 1; fi
    cd "$ROOT"
    dotnet build studio/GtaStream.Studio -c Release -v q -nologo >/dev/null || { echo "Build fehlgeschlagen"; exit 1; }
    GTASTREAM_LOG="$ROOT/studio.log" nohup dotnet studio/GtaStream.Studio/bin/Release/net8.0/GtaStream.Studio.dll >/dev/null 2>&1 &
    echo $! > "$PIDFILE"
    echo "gestartet (PID $!), Log: $ROOT/studio.log"
    ;;
  stop)
    if running; then
      PID=$(cat "$PIDFILE"); kill -INT "$PID"   # like Ctrl+C: the host shuts down cleanly
      for _ in $(seq 20); do kill -0 "$PID" 2>/dev/null || break; sleep 0.5; done
      kill -0 "$PID" 2>/dev/null && kill -9 "$PID"
      rm -f "$PIDFILE"; echo "gestoppt"
    else echo "läuft nicht"; fi
    ;;
  restart)
    "$0" stop; "$0" start
    ;;
  status)
    if running; then echo "läuft (PID $(cat "$PIDFILE"))"; else echo "läuft nicht"; fi
    ;;
esac
