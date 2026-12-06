#!/usr/bin/env python3
"""Wie lange Viktor wirklich gespielt hat, Missionswiederholungen mitgezählt (aus studio.log).
  python3 tools/spielzeit.py [pfad/zu/studio.log]

Solange das Spiel läuft, trifft Viktor etwa alle 30 s eine Entscheidung ([spieler/...]-Zeile). Steht das Spiel
(Pausenmenü, Fenster im Hintergrund, Mod getrennt), kommen keine. Gezählt werden die Abstände zwischen zwei
Entscheidungen bis 75 s, solange der Mod verbunden ist. Wer steuert, folgt aus den Übergaben (F9):
"Ein Mensch hat das Steuer übernommen" / "Du hast das Steuer wieder"; vor der ersten Übergabe gilt Viktor.
Die Regie-Pause (F10) erkennt die Zählung nicht: eher ein paar Minuten zu viel als zu wenig.

Die Spielstatistik im Pausenmenü zeigt viel weniger: jeder Neustart nach "Mission fehlgeschlagen" springt auf einen
früheren Stand zurück, die Zeit seitdem fällt dort weg. Steam zählt dagegen auch Stillstand mit."""
import os, re, sys

path = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "studio.log")
line_rx = re.compile(r"^(\d\d):(\d\d):(\d\d) \[([^\]]+)\] (.*)")
MAX_GAP = 75

mode, connected, prev = "autopilot", True, None
total = {"autopilot": 0, "copilot": 0}
fails = days = 0
with open(path, encoding="utf-8", errors="replace") as f:
    for line in f:
        m = line_rx.match(line)
        if not m:
            continue
        h, mi, s, tag, text = m.groups()
        t = int(h) * 3600 + int(mi) * 60 + int(s)
        if tag == "spiel":
            if "getrennt" in text or "nicht erreichbar" in text:
                connected = False
            elif "verbunden mit dem Mod" in text:
                connected = True
            if "fehlgeschlagen erkannt" in text:
                fails += 1
        if not tag.startswith("spieler/"):
            continue
        new_mode = mode
        if "Ein Mensch hat das Steuer übernommen" in text:
            new_mode = "copilot"
        elif "Du hast das Steuer wieder" in text:
            new_mode = "autopilot"
        if prev is not None:
            if t < prev:
                days += 1          # the log has no dates: a time going back means a new day
            elif connected and t - prev <= MAX_GAP:
                total[mode] += t - prev
        prev, mode = t, new_mode


def hm(sec):
    return f"{sec // 3600} h {sec % 3600 // 60:02d} min"


print(f"Viktor am Steuer:        {hm(total['autopilot'])}")
print(f"Mensch am Steuer:        {hm(total['copilot'])}")
print(f"Zusammen gespielt:       {hm(total['autopilot'] + total['copilot'])}")
print(f"Mission neu gestartet:   {fails}-mal")
print(f"Tage im Log:             {days + 1}")
