#!/usr/bin/env python3
"""Kurzauswertung von Viktors Lernjournal (incidents.jsonl) und den Auffälligkeiten im Mod-Log.
  python3 tools/review-incidents.py [seit-zeilennummer]"""
import collections, json, os, sys

journal = os.path.join(os.path.dirname(__file__), "..", "incidents.jsonl")
modlog = os.path.expanduser("~/.local/share/Steam/steamapps/common/Grand Theft Auto V/GtaStream.log")
since = int(sys.argv[1]) if len(sys.argv) > 1 else 0

entries = []
if os.path.exists(journal):
    with open(journal, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            if n > since and line.strip():
                try:
                    entries.append((n, json.loads(line)))
                except json.JSONDecodeError:
                    pass
print(f"Journal: {len(entries)} neue Einträge (ab Zeile {since + 1})")
for what, count in collections.Counter(e["what"] for _, e in entries).most_common():
    print(f"  {count:3d} × {what}")
print()
for n, e in entries[-15:]:
    obj = e.get("objective") or {}
    print(f"[{n}] {e['at']} {e['what']} | Modus {e.get('mode')} | Ziel {obj.get('kind', '-')} {obj.get('distM', '')}")
    print(f"     Lage: {e.get('state')}")
    if e.get("lastDecision"):
        print(f"     Letzte Entscheidung: {e['lastDecision']}")
    if e.get("recent"):
        print(f"     Zuvor: {' / '.join(e['recent'][-3:])}")
if os.path.exists(modlog):
    lines = open(modlog, encoding="utf-8", errors="replace").read().splitlines()
    odd = [l for l in lines if any(k in l for k in ("kein Ziel", "abgelehnt", "fehlgeschlagen", "Fehler", "ohne Ziel"))]
    print(f"\nMod-Log (aktuelle Spielsitzung): {len(odd)} auffällige Zeilen, letzte:")
    for l in odd[-8:]:
        print("  " + l[:220])
print("\nUrsachen (Entscheidung, Skill, Umgebung) und Entscheidungslog: python3 tools/schuld.py --seit JJJJ-MM-TT")
