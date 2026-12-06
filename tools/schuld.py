#!/usr/bin/env python3
"""Wer war schuld? Zählt Viktors Lernjournal (incidents.jsonl) nach Ursache aus, mit den Entscheidungen aus
decisions.jsonl, wo es sie schon gibt.
  python3 tools/schuld.py [--seit 2026-12-01] [--beispiele 5] [--journal incidents.jsonl] [--entscheidungen decisions.jsonl]

Ursachen (Entscheidungskern-Konzept 3.5, "blame"):
  entscheidung  Viktors eigener Befehl lief, als es schiefging (gestorben, verhaftet, Mission fehlgeschlagen),
                oder er war bei Fahndung im freien Spiel und hat fliehen nicht gewählt, obwohl es wählbar war.
                Das ist ein Verdacht, kein Beweis: genau diese Fälle lohnen den Blick.
  skill         Der Mod hat selbst gespielt oder ist mit einem Befehl gescheitert: steckt fest, Hänger,
                Befehl gescheitert, oder eine Mission ging schief, ohne dass ein Befehl von Viktor lief.
  umgebung      Jemand hat angegriffen (wehrt sich) oder kurz vorher kam ein Zuschauer-Eingriff.
  mensch        Ein Mensch hat übernommen: sagt, dass etwas nicht lief, aber nicht was.

Dazu aus decisions.jsonl: woher die Entscheidungen kamen (llm, rules, ...), wie viele Optionen Viktor
im Schnitt hatte, und welche Befehle der Mod abgelehnt hat (das sind Lücken in den Vorbedingungen).
Ältere Journal-Einträge ohne "decision" werden aus "task" und "lastDecision" eingeordnet."""
import argparse, collections, json, os

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
ap = argparse.ArgumentParser(description="Lernjournal nach Ursache auszählen")
ap.add_argument("--journal", default=os.path.join(root, "incidents.jsonl"))
ap.add_argument("--entscheidungen", default=os.path.join(root, "decisions.jsonl"))
ap.add_argument("--seit", default="", help="nur Einträge ab diesem Datum (JJJJ-MM-TT)")
ap.add_argument("--beispiele", type=int, default=5, help="Beispiele je Ursache")
args = ap.parse_args()


def read(path):
    out = []
    if not os.path.exists(path):
        return out
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.strip():
                try:
                    e = json.loads(line)
                except json.JSONDecodeError:
                    continue
                if e.get("at", "") >= args.seit:
                    out.append(e)
    return out


incidents = read(args.journal)
records = read(args.entscheidungen)
decisions = {d["id"]: d for d in records if d.get("type") == "decision"}
outcomes = {o["of"]: o for o in records if o.get("type") == "outcome"}


def last_command(e):
    """The command of the decision before the incident: from decisions.jsonl, else from the old text field."""
    d = decisions.get(e.get("decision") or "")
    if d is not None:
        return (d.get("command") or {}).get("cmd")
    text = e.get("lastDecision") or ""
    if "→" not in text:
        return None
    cmd = text.split("→", 1)[1].split("|", 1)[0].strip().split(" ")[0]
    return None if cmd in ("", "weiter") else cmd


def blame(e):
    """(Ursache, Begründung) for one journal entry."""
    event = e.get("event")
    if event == "mode_changed":
        return "mensch", "Mensch hat übernommen"
    if event == "defending":
        return "umgebung", "wurde angegriffen"
    if any("EINGRIFF" in r for r in e.get("recent") or []):
        return "umgebung", "Zuschauer-Eingriff kurz vorher"
    if event in ("stuck", "hang", "task_failed"):
        return "skill", f"{e.get('what')}" + (f" bei {e['task'].get('cmd')}" if e.get("task") else "")
    # died, busted, mission_failed: was a command of Viktor's running?
    own = e.get("ownTask")
    if own is None:   # old entry: every task in the mod's state was started by the agent
        own = bool(e.get("task"))
    if own:
        cmd = (e.get("task") or {}).get("cmd") or last_command(e) or "?"
        return "entscheidung", f"eigener Befehl {cmd} lief"
    d = decisions.get(e.get("decision") or "")
    if d is not None:
        s = d.get("situation") or {}
        if event in ("busted", "died") and s.get("wanted", 0) > 0 and not s.get("mission") \
                and "flee" in (d.get("options") or []) and (d.get("command") or {}).get("cmd") != "flee":
            return "entscheidung", "Fahndung, fliehen war wählbar, nicht gewählt"
    return "skill", "kein eigener Befehl, der Mod spielte selbst"


rows = [(e, *blame(e)) for e in incidents]
print(f"Lernjournal: {len(incidents)} Einträge{' seit ' + args.seit if args.seit else ''}, "
      f"davon {sum(1 for e in incidents if e.get('decision'))} mit Verweis auf eine Entscheidung")
if rows:
    total = collections.Counter(b for _, b, _ in rows)
    counted = sum(n for b, n in total.items() if b != "mensch")
    print("\nUrsache (ohne Übernahmen in Prozent):")
    for b in ("entscheidung", "skill", "umgebung", "mensch"):
        n = total.get(b, 0)
        pct = f"{100 * n / counted:5.1f} %" if b != "mensch" and counted else "       "
        print(f"  {b:13s} {n:4d}  {pct}")
    print("\nNach Ereignis:")
    by_event = collections.Counter((e.get("what"), b) for e, b, _ in rows)
    for (what, b), n in sorted(by_event.items(), key=lambda kv: -kv[1]):
        print(f"  {n:4d} × {what} → {b}")
    print("\nNach Grund:")
    for (b, why), n in collections.Counter((b, why) for _, b, why in rows).most_common(15):
        print(f"  {n:4d} × [{b}] {why}")
    for b in ("entscheidung", "skill"):
        examples = [(e, why) for e, bb, why in rows if bb == b][-args.beispiele:]
        if not examples:
            continue
        print(f"\nLetzte Beispiele [{b}]:")
        for e, why in examples:
            print(f"  {e.get('at')} {e.get('what')} ({why})")
            print(f"     Lage: {e.get('state')}")
            if e.get("lastDecision"):
                print(f"     Entscheidung: {e['lastDecision']}")

if decisions:
    ds = list(decisions.values())
    print(f"\nEntscheidungen: {len(ds)}")
    for src, n in collections.Counter(d.get("source") for d in ds).most_common():
        print(f"  {n:5d} × {src}")
    real = [len([o for o in d.get("options") or [] if o != "none"]) for d in ds if d.get("mode") in ("autopilot", "quiet")]
    if real:
        hist = collections.Counter(real)
        print("Echte Optionen neben none (autopilot/quiet): " +
              ", ".join(f"{k}: {hist[k]}" for k in sorted(hist)) + f"  (Schnitt {sum(real) / len(real):.1f})")
    chosen = collections.Counter(((d.get("command") or {}).get("cmd") or "none") for d in ds)
    print("Gewählt: " + ", ".join(f"{c} {n}" for c, n in chosen.most_common()))
    status = collections.Counter(o.get("status") for o in outcomes.values())
    sent = sum(1 for d in ds if d.get("task"))
    print(f"Befehle gesendet: {sent}, Ausgang: " + (", ".join(f"{s} {n}" for s, n in status.most_common()) or "keiner"))
    rejected = collections.Counter(((d.get("command") or {}).get("cmd"), d.get("rejected")) for d in ds if d.get("accepted") is False)
    if rejected:
        print("Vom Mod abgelehnt (Vorbedingung zu locker):")
        for (cmd, reason), n in rejected.most_common(10):
            print(f"  {n:4d} × {cmd}: {reason}")
    dropped = collections.Counter(d["dropped"] for d in ds if d.get("dropped"))
    if dropped:
        print("Vom Sicherheitsnetz verworfen: " + ", ".join(f"{c} {n}" for c, n in dropped.most_common(10)))
elif os.path.exists(args.entscheidungen):
    print("\ndecisions.jsonl ist leer oder hat keine Einträge im Zeitraum.")
else:
    print("\nNoch kein decisions.jsonl: das Studio schreibt es ab dieser Version mit.")
