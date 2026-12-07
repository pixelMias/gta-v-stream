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
  umgebung      Kurz vorher kam ein Zuschauer-Eingriff.
  mensch        Ein Mensch hat übernommen: sagt, dass etwas nicht lief, aber nicht was.
  info          "wehrt sich": der Mod startet in Schießereien bei jedem neuen Gegner seinen Kampf neu. Kein
                Fehlschlag, nur gezählt.

Episoden: Derselbe Fehlschlag am selben Ort mit weniger als 10 Minuten Abstand zählt als eine Episode
(eine Mission 30-mal neu gestartet, ein Auto, das alle 25 s "steckt fest" meldet). Die Brennpunkte zeigen,
wo die meisten Episoden und Einträge liegen.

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
        return "info", "Mod kämpft (wehrt sich)"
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


def place(e):
    """Street and area from the state line ("Figur X. im Auto (…), 103 km/h. Street, Area. draußen …")."""
    parts = [p.strip() for p in (e.get("state") or "").split(". ")]
    for p in parts[2:4]:
        if "," in p and "km/h" not in p:
            return p
    return "?"


def minutes(at):
    try:
        d, t = at.split(" ")
        y, mo, da = map(int, d.split("-"))
        h, mi, se = map(int, t.split(":"))
        return (((y * 400 + mo * 31 + da) * 24 + h) * 60 + mi) + se / 60
    except (ValueError, AttributeError):
        return 0.0


rows = [(e, *blame(e)) for e in incidents]
# Episodes: same what at the same place, less than 10 minutes after the previous entry of that kind.
episode_of, last_seen, n_episodes = [], {}, 0
for e, b, why in rows:
    key = (e.get("what"), place(e))
    t = minutes(e.get("at", ""))
    prev = last_seen.get(key)
    if prev is None or t - prev[0] > 10:
        n_episodes += 1
        prev = (t, n_episodes)
    last_seen[key] = (t, prev[1])
    episode_of.append(prev[1])
print(f"Lernjournal: {len(incidents)} Einträge{' seit ' + args.seit if args.seit else ''}, "
      f"davon {sum(1 for e in incidents if e.get('decision'))} mit Verweis auf eine Entscheidung")
if rows:
    total = collections.Counter(b for _, b, _ in rows)
    eps = collections.Counter()
    for b, ep in {(b, ep) for (_, b, _), ep in zip(rows, episode_of)}:
        eps[b] += 1
    counted = sum(n for b, n in eps.items() if b in ("entscheidung", "skill", "umgebung"))
    print("\nUrsache: Einträge, Episoden, Anteil der Episoden (ohne Übernahmen und info):")
    for b in ("entscheidung", "skill", "umgebung", "mensch", "info"):
        n = total.get(b, 0)
        pct = f"{100 * eps[b] / counted:5.1f} %" if b in ("entscheidung", "skill", "umgebung") and counted else "       "
        print(f"  {b:13s} {n:5d} {eps[b]:5d}  {pct}")
    print("\nBrennpunkte (Ereignis am Ort: Episoden / Einträge):")
    spots = collections.defaultdict(lambda: [set(), 0])
    for (e, b, _), ep in zip(rows, episode_of):
        if b in ("skill", "entscheidung"):
            s = spots[(e.get("what"), place(e))]
            s[0].add(ep)
            s[1] += 1
    for (what, where), (es, n) in sorted(spots.items(), key=lambda kv: (-len(kv[1][0]), -kv[1][1]))[:15]:
        print(f"  {len(es):4d} / {n:5d}  {what} | {where}")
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
                print(f"     Entscheidung: {' '.join(e['lastDecision'].split())[:200]}")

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
