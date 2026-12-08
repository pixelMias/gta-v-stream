#!/usr/bin/env python3
"""Wertet die Aufnahmen des eigenen Durchspielens aus (GtaStream-Aufnahme/*.jsonl im GTA-Ordner, geschrieben vom Mod).

  tools/aufnahme.py                      Übersicht: jede Mission mit Versuch, Ergebnis, Dauer, Strecke, Kämpfen
  tools/aufnahme.py plan armenian1       Missionsplan (JSON) aus dem letzten bestandenen Versuch dieser Mission
  tools/aufnahme.py plan --alle -o DIR   Pläne aller bestandenen Missionen nach DIR/<script>.json
  tools/aufnahme.py dialoge              Dialoge je Mission (Text aus dialogues.jsonl, Sprecher vom Mod)
  tools/aufnahme.py dialoge --figur franklin   nur seine Sätze (Material für Viktors Stimme und Sprechweise)
  tools/aufnahme.py --dir PFAD ...       anderer Ordner (Standard: GTA-Ordner unter Steam, oder GTA_DIR)

Ein Plan ist eine Liste von Schritten (Ziel anfahren, einsteigen, Kampf, Zwischensequenz ...) mit Positionen und
ausgedünnter Route, keine Tastenfolge: Viktor soll ihn mit seinen eigenen Fähigkeiten abarbeiten.
"""
import argparse
import json
import math
import os
import pathlib
import sys

GTA = pathlib.Path(os.environ.get("GTA_DIR", pathlib.Path.home() / ".local/share/Steam/steamapps/common/Grand Theft Auto V"))

# Skriptname -> Missionsname (englisch, wie im Spiel-Wiki). Unbekannte Skripte erscheinen unter ihrem Namen.
NAMES = {
    "prologue1": "Prologue", "armenian1": "Franklin and Lamar", "armenian2": "Repossession",
    "armenian3": "Complications", "franklin0": "Chop", "family1": "Father/Son", "family2": "Daddy's Little Girl",
    "lester1": "Friend Request", "family3": "Marriage Counseling", "jewelry_setup1": "Casing the Jewel Store",
    "jewelry_prep1a": "Carbine Rifles", "jewelry_prep1b": "BZ Gas Grenades", "jewelry_prep2a": "Bugstars Equipment",
    "jewelry_heist": "The Jewel Store Job", "lamar1": "The Long Stretch", "trevor1": "Mr. Philips",
    "trevor2": "Nervous Ron", "chinese1": "Trevor Philips Industries", "chinese2": "Crystal Maze",
    "trevor3": "Friends Reunited", "family4": "Fame or Shame", "fbi1": "Dead Man Walking", "fbi2": "Three's Company",
    "family5": "Did Somebody Say Yoga?", "franklin1": "Hood Safari", "fbi3": "By the Book",
    "carsteal1": "I Fought the Law...", "carsteal2": "Eye in the Sky", "carsteal3": "Deep Inside",
    "carsteal4": "Pack Man", "docks_setup": "Scouting the Port", "docks_prep1": "Minisub",
    "docks_prep2b": "Cargobob", "docks_heista": "The Merryweather Heist (Offshore)",
    "docks_heistb": "The Merryweather Heist (Freighter)", "family6": "Reuniting the Family",
    "trevor4": "Hang Ten", "michael1": "Bury the Hatchet", "michael2": "Fresh Meat", "michael3": "The Wrap Up",
    "michael4": "Meltdown", "exile1": "Minor Turbulence", "exile2": "Predator", "exile3": "Derailed",
    "rural_bank_setup": "Paleto Score Setup", "rural_bank_prep1": "Military Hardware",
    "rural_bank_heist": "The Paleto Score", "fbi4_intro": "Blitz Play (Intro)", "fbi4_prep1": "Garbage Truck",
    "fbi4_prep2": "Tow Truck", "fbi4_prep3": "Masks", "fbi4_prep4": "Boiler Suits", "fbi4_prep5": "Getaway Vehicle",
    "fbi4": "Blitz Play", "fbi5a": "Monkey Business", "agency_heist1": "The Bureau Raid (Setup)",
    "agency_prep1": "Fire Truck", "agency_heist2": "Architect's Plans", "agency_heist3a": "The Bureau Raid (Fire Crew)",
    "agency_heist3b": "The Bureau Raid (Roof)", "franklin2": "Lamar Down", "solomon1": "Mr. Richards",
    "solomon2": "The Ballad of Rocco", "solomon3": "Legal Trouble", "martin1": "Caida Libre",
    "assassin_valet": "The Hotel Assassination", "assassin_multi": "The Multi Target Assassination",
    "assassin_hooker": "The Vice Assassination", "assassin_bus": "The Bus Assassination",
    "assassin_construction": "The Construction Assassination", "finale_intro": "The Big Score (Setup)",
    "finale_heist1": "The Big Score (Planning)", "finale_heist2a": "The Big Score (Subtle)",
    "finale_heist2b": "The Big Score (Obvious)", "finalea": "Something Sensible", "finaleb": "The Time's Come",
    "finalec1": "The Third Way", "finalec2": "The Third Way (Part 2)",
}


# Sprecher, die der Mod nur als Modell-Hash kennt: bekannte Story-Figuren (ig_ im Spiel, cs_ in Zwischensequenzen).
FIGUREN = ["lamardavis", "lestercrest", "siemonyetarian", "jimmydisanto", "amandatownley", "tracydisanto",
           "davenorton", "stevehains", "wade", "devin", "solomon", "martinmadrazo", "molly", "patricia", "floyd",
           "nervousron", "denise", "tanisha", "chengsr", "taocheng", "fabien", "mrs_thornhill", "josh", "nigel",
           "omega", "barry", "maude", "hunter", "chef", "brad", "andreas", "ortega", "tonya", "mrsphillips"]


def joaat(s):
    h = 0
    for c in s.lower().encode():
        h = (h + c) & 0xFFFFFFFF
        h = (h + (h << 10)) & 0xFFFFFFFF
        h ^= h >> 6
    h = (h + (h << 3)) & 0xFFFFFFFF
    h ^= h >> 11
    return (h + (h << 15)) & 0xFFFFFFFF


MODELLE = {f"{joaat(p + n):08x}": n for n in FIGUREN for p in ("ig_", "cs_")}


def name(script):
    return NAMES.get(script or "", script or "?")


def d2(a, b):
    return math.hypot(a[0] - b[0], a[1] - b[1])


def load(folder):
    files = sorted(pathlib.Path(folder).glob("*.jsonl"))
    if not files:
        sys.exit(f"Keine Aufnahmen in {folder}")
    events = []
    for f in files:
        for n, line in enumerate(f.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if not line.strip():
                continue
            try:
                events.append(json.loads(line))
            except json.JSONDecodeError:
                print(f"{f.name}:{n}: kaputte Zeile übersprungen", file=sys.stderr)   # Absturz mitten im Schreiben
    events.sort(key=lambda e: e.get("t", 0))
    return events


def attempts(events):
    """Zerlegt die Aufnahme in Missionsversuche: mission_start bis mission_end (oder bis zum nächsten Start)."""
    out, cur = [], None
    for e in events:
        ev = e.get("ev")
        if ev == "mission_start":
            if cur:
                cur["result"] = cur.get("result") or "abgebrochen"
                out.append(cur)
            cur = {"start": e, "events": [], "script": e.get("script"), "result": None}
        elif cur is None:
            continue
        elif ev == "mission_named" and not cur["script"]:
            cur["script"] = e.get("script")
        elif ev == "mission_end":
            cur["end"] = e
            cur["result"] = e.get("result")
            cur["script"] = cur["script"] or e.get("script")
            out.append(cur)
            cur = None
            continue
        if cur is not None:
            cur["events"].append(e)
    if cur:
        cur["result"] = "läuft"
        out.append(cur)
    # Versuche pro Skript durchzählen
    seen = {}
    for a in out:
        seen[a["script"]] = seen.get(a["script"], 0) + 1
        a["attempt"] = seen[a["script"]]
    return out


def stats(a):
    samples = [e for e in a["events"] if e.get("ev") == "s" and "pos" in e]
    car = foot = 0.0
    for p, q in zip(samples, samples[1:]):
        d = d2(p["pos"], q["pos"])
        if d > 500:   # Teleport (Neustart am Checkpoint, Charakterwechsel)
            continue
        if q.get("veh"):
            car += d
        else:
            foot += d
    ev = lambda name: [e for e in a["events"] if e.get("ev") == name]
    fights = ev("fight_end")
    cuts = ev("cutscene_end")
    end = a.get("end", {})
    dur = end.get("durationS")
    if dur is None and a["events"]:
        dur = (a["events"][-1]["t"] - a["start"]["t"]) / 1000
    return {
        "script": a["script"], "name": name(a["script"]), "attempt": a["attempt"], "result": a["result"],
        "durationS": round(dur or 0), "deaths": end.get("deaths", len(ev("death"))),
        "carKm": round(car / 1000, 2), "footKm": round(foot / 1000, 2),
        "vehicles": sorted({e.get("model", "?") for e in ev("vehicle_enter")}),
        "fights": len(fights), "kills": sum(f.get("kills", 0) for f in fights),
        "fightS": sum(f.get("durationS", 0) for f in fights),
        "cutscenes": len(cuts), "skipped": sum(1 for c in cuts if c.get("skipped")),
        "objectives": len(ev("objective")), "marks": len(ev("mark")),
        "progressGain": end.get("progressGain"), "character": a["start"].get("character"),
    }


def overview(events, as_json):
    rows = [stats(a) for a in attempts(events)]
    if as_json:
        print(json.dumps(rows, ensure_ascii=False, indent=1))
        return
    sess = [e for e in events if e.get("ev") == "session"]
    samples = [e for e in events if e.get("ev") == "s"]
    print(f"{len(events)} Einträge, {len(sess)} Sitzungen, {len(rows)} Missionsversuche")
    prog = [e.get("progress") for e in events if isinstance(e.get("progress"), (int, float)) and e.get("progress") >= 0]
    if prog:
        print(f"Spielfortschritt: {prog[0]:.1f} % -> {prog[-1]:.1f} %")
    if samples:
        print(f"Aufgenommen von {fmt_t(events[0]['t'])} bis {fmt_t(events[-1]['t'])}")
    print()
    print(f"{'Mission':38} {'Vers':>4} {'Ergebnis':11} {'Dauer':>6} {'Tode':>4} {'Auto km':>7} {'Fuß km':>6} "
          f"{'Kämpfe':>6} {'Kills':>5} {'Seq':>5} Fahrzeuge")
    for r in rows:
        label = f"{r['name']} ({r['script']})" if r["script"] else "? (Skript unbekannt)"
        print(f"{label[:38]:38} {r['attempt']:>4} {r['result'] or '?':11} {mmss(r['durationS']):>6} {r['deaths']:>4} "
              f"{r['carKm']:>7} {r['footKm']:>6} {r['fights']:>6} {r['kills']:>5} "
              f"{r['cutscenes'] - r['skipped']}/{r['cutscenes']:<3} {', '.join(r['vehicles'])}")
    passed = {r["script"] for r in rows if r["result"] == "passed"}
    print(f"\nBestanden: {len(passed)} verschiedene Missionen")


def fmt_t(ms):
    import datetime
    return datetime.datetime.fromtimestamp(ms / 1000).strftime("%d.%m. %H:%M")


def mmss(s):
    return f"{int(s) // 60}:{int(s) % 60:02d}"


def thin(points, step=60.0):
    """Route ausdünnen: ein Punkt alle ~step Meter und an Richtungswechseln über 35 Grad."""
    if not points:
        return []
    out = [points[0]]
    for i in range(1, len(points) - 1):
        p, last, nxt = points[i], out[-1], points[i + 1]
        if d2(p, last) >= step:
            out.append(p)
            continue
        a1 = math.atan2(p[1] - last[1], p[0] - last[0])
        a2 = math.atan2(nxt[1] - p[1], nxt[0] - p[0])
        turn = abs((a2 - a1 + math.pi) % (2 * math.pi) - math.pi)
        if d2(p, last) > 15 and turn > math.radians(35):
            out.append(p)
    if len(points) > 1 and points[-1] != out[-1]:
        out.append(points[-1])
    return out


def plan(a):
    """Schritte aus einem Missionsversuch. Ein Schritt endet, wenn ein neues Ziel, ein Kampf, ein Fahrzeugwechsel
    oder eine Zwischensequenz kommt. Bewegungsschritte tragen die gefahrene/gelaufene Route mit."""
    steps, cur = [], None
    t0 = a["start"]["t"]

    def close():
        nonlocal cur
        if cur:
            pts = cur.pop("_pts", [])
            if pts:
                cur["route"] = [[round(p[0]), round(p[1]), round(p[2])] for p in thin(pts)]
                cur["distM"] = round(sum(d2(p, q) for p, q in zip(pts, pts[1:]) if d2(p, q) < 500))
            cur["durationS"] = round((cur.pop("_last") - cur["_t"]) / 1000)
            cur["atS"] = round((cur.pop("_t") - t0) / 1000)
            steps.append(cur)
        cur = None

    def start(what, e, **kw):
        nonlocal cur
        close()
        cur = {"do": what, "_t": e["t"], "_last": e["t"], **kw}

    for e in a["events"]:
        ev = e.get("ev")
        if cur:
            cur["_last"] = e["t"]
        if ev == "objective":
            start("objective", e, kind=e.get("kind"), target=e.get("pos"), gpsRoute=e.get("route"),
                  model=e.get("model"), blipColour=e.get("blipColour"))
        elif ev == "vehicle_enter":
            start("enter_vehicle", e, model=e.get("model"), pos=e.get("pos"), driver=e.get("driver"),
                  missionVehicle="blipColour" in e, jacked=e.get("jacked"))
        elif ev == "vehicle_exit":
            start("exit_vehicle", e, model=e.get("model"), pos=e.get("pos"))
        elif ev == "fight_start":
            start("fight", e, pos=e.get("pos"), inVehicle=e.get("inVehicle"))
        elif ev == "fight_end" and cur and cur["do"] == "fight":
            for k in ("shots", "kills", "enemiesMax", "damage", "coverS", "aimS", "vehicleS", "meleeS", "stealthS",
                      "weapons", "died"):
                cur[k] = e.get(k)
            cur["endPos"] = e.get("pos")
            close()
        elif ev == "cutscene_start":
            start("cutscene", e, pos=e.get("pos"), totalS=e.get("totalS"))
        elif ev == "cutscene_end" and cur and cur["do"] == "cutscene":
            cur["skipped"] = e.get("skipped")
            close()
        elif ev in ("death", "busted", "mark", "weapon", "character", "wanted", "control", "call_start", "help"):
            note = {"at": round((e["t"] - t0) / 1000), "ev": ev}
            for k in ("pos", "weapon", "character", "to", "on"):
                if k in e:
                    note[k] = e[k]
            if cur:
                cur.setdefault("notes", []).append(note)
            else:
                steps.append({"do": "note", **note})
        elif ev == "s" and "pos" in e:
            if cur is None:
                start("move", e)
            if cur["do"] in ("objective", "move", "enter_vehicle", "exit_vehicle", "fight"):
                cur.setdefault("_pts", []).append(e["pos"])
                if e.get("veh"):
                    cur.setdefault("vehicles", set()).add(e["veh"])
                if "st" in e:
                    for flag, word in (("K", "stealth"), ("C", "cover"), ("S", "sprint"), ("X", "special"),
                                       ("W", "swim"), ("L", "climb"), ("P", "parachute"), ("O", "scripted")):
                        if flag in e["st"]:
                            cur.setdefault("_how", set()).add(word)
                if e.get("kmh"):
                    cur["maxKmh"] = max(cur.get("maxKmh", 0), e["kmh"])
    close()
    for s in steps:
        if "vehicles" in s:
            s["vehicles"] = sorted(s["vehicles"])
        if "_how" in s:
            s["how"] = sorted(s.pop("_how"))
    st = stats(a)
    return {"script": a["script"], "name": name(a["script"]), "character": st["character"],
            "fromAttempt": a["attempt"], "result": a["result"], "durationS": st["durationS"],
            "startPos": a["start"].get("startBlip") or a["start"].get("pos"), "steps": steps}


def load_dialogues(path):
    out = []
    p = pathlib.Path(path)
    if not p.exists():
        sys.exit(f"{path} fehlt (schreibt der Studio-Host im Profil Aufnahme: studio/host.sh start aufnahme)")
    import datetime
    for line in p.read_text(encoding="utf-8", errors="replace").splitlines():
        try:
            e = json.loads(line)
        except json.JSONDecodeError:
            continue
        if "t" not in e and "at" in e:   # ältere Zeilen ohne Zeitstempel in ms
            e["t"] = int(datetime.datetime.strptime(e["at"], "%Y-%m-%d %H:%M:%S").timestamp() * 1000)
        e.setdefault("kind", "dialog")
        out.append(e)
    return sorted(out, key=lambda e: e["t"])


def dialogue_lines(events, dialogues):
    """Ordnet jede Untertitelzeile dem Sprecher zu, den der Mod kurz davor gemeldet hat (speech), sonst der Farbe,
    und der Mission, in der sie fiel."""
    speech = [e for e in events if e.get("ev") == "speech"]
    att = attempts(events)
    out, k = [], 0
    for d in dialogues:
        while k + 1 < len(speech) and speech[k + 1]["t"] <= d["t"] + 500:
            k += 1
        who = d.get("speaker")
        if speech and speech[k]["t"] <= d["t"] + 500 and d["t"] - speech[k]["t"] < 8000:
            who = speech[k]["who"]
        mission = next((a for a in att if a["start"]["t"] <= d["t"] <= (a.get("end") or {}).get("t", a["start"]["t"] + 4 * 3600000)), None)
        who = MODELLE.get((who or "?").lower(), (who or "?").lower())
        out.append({"t": d["t"], "kind": d["kind"], "who": who if d["kind"] == "dialog" else None,
                    "text": d.get("text", ""), "action": d.get("action"),
                    "script": mission["script"] if mission else None, "attempt": mission["attempt"] if mission else None})
    return out


def show_dialogues(events, path, figur, as_json):
    lines = dialogue_lines(events, load_dialogues(path))
    if figur:
        lines = [l for l in lines if l["kind"] == "dialog" and l["who"] == figur.lower()]
    if as_json:
        print(json.dumps(lines, ensure_ascii=False, indent=1))
        return
    last = object()
    for l in lines:
        key = (l["script"], l["attempt"])
        if key != last:
            title = f"{name(l['script'])} ({l['script']}, Versuch {l['attempt']})" if l["script"] else "Freies Spiel"
            print(f"\n== {title}")
            last = key
        if l["kind"] == "ziel":
            print(f"   [Ziel] {l['text']}")
        else:
            print(f"   {l['who'].capitalize()}: {l['text']}")
    who = {}
    for l in lines:
        if l["kind"] == "dialog":
            who[l["who"]] = who.get(l["who"], 0) + 1
    print("\nZeilen je Sprecher: " + ", ".join(f"{k} {v}" for k, v in sorted(who.items(), key=lambda x: -x[1])))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", nargs="?", default="übersicht", choices=["übersicht", "plan", "dialoge"])
    ap.add_argument("script", nargs="?")
    ap.add_argument("--dir", default=str(GTA / "GtaStream-Aufnahme"))
    ap.add_argument("--alle", action="store_true", help="plan: alle bestandenen Missionen")
    ap.add_argument("-o", "--out", help="plan: Zielordner (sonst Ausgabe auf stdout)")
    ap.add_argument("--json", action="store_true", help="Übersicht als JSON")
    ap.add_argument("--dialoge", default=str(pathlib.Path(__file__).resolve().parent.parent / "dialogues.jsonl"),
                    help="Untertitel-Datei des Studio-Hosts")
    ap.add_argument("--figur", help="dialoge: nur michael, franklin oder trevor")
    args = ap.parse_args()
    events = load(args.dir)
    if args.cmd == "übersicht":
        overview(events, args.json)
        return
    if args.cmd == "dialoge":
        show_dialogues(events, args.dialoge, args.figur, args.json)
        return
    att = attempts(events)
    if args.alle:
        wanted = sorted({a["script"] for a in att if a["result"] == "passed" and a["script"]})
    elif args.script:
        wanted = [args.script]
    else:
        sys.exit("plan braucht einen Skriptnamen (siehe Übersicht) oder --alle")
    for script in wanted:
        cands = [a for a in att if a["script"] == script]
        if not cands:
            print(f"{script}: keine Aufnahme", file=sys.stderr)
            continue
        best = ([a for a in cands if a["result"] == "passed"] or cands)[-1]
        p = plan(best)
        text = json.dumps(p, ensure_ascii=False, indent=1)
        if args.out:
            pathlib.Path(args.out).mkdir(parents=True, exist_ok=True)
            (pathlib.Path(args.out) / f"{script}.json").write_text(text + "\n", encoding="utf-8")
            print(f"{script}: {len(p['steps'])} Schritte -> {args.out}/{script}.json")
        else:
            print(text)


if __name__ == "__main__":
    main()
