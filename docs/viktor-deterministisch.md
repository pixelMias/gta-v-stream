# Umbau-Plan: Viktor spielt deterministisch, KI nur als Rettung

Stand 8.12.2026, zur Abstimmung mit Matthias. Ersetzt die Phasen 3–5 aus `entscheidungskern-konzept.md`.

## Ziel

- Viktor spielt Story-Missionen wie ein NPC nach **vorbereiteten Missionsplänen**, die aus Matthias' Aufnahmen
  entstehen. Im Normalfall ruft niemand ein Sprachmodell.
- Die KI (Claude) springt nur ein, wenn ein Plan **hängt** (kein Fortschritt, wiederholter Tod am selben Schritt,
  unbekannte Lage). Sie wählt dann aus wenigen Rettungs-Optionen, danach läuft der Plan weiter.
- Viktors Stimme besteht überwiegend aus **vorgefertigten Sätzen** (ElevenLabs, einmal erzeugt, als MP3 abgelegt),
  zufällig je Ereignis. KI-Sätze werden nur eingestreut, vor allem bei Zuschauer-Eingriffen.

Warum: Befund 7.12. (4387 Journal-Einträge) unter 1 % Entscheidungsfehler, ~77 % Ausführung (goto steckt fest,
Hänger in Missionen). 65 h KI-Spiel ergaben 4,5 % Fortschritt. Das Problem ist nicht *was* Viktor will, sondern
*wie* er es tut, und dafür fehlt ihm missionsspezifisches Wissen, das Matthias' Durchspielen jetzt liefert.

## Architektur

```
 Aufnahme (Mod) ─┐
 dialogues.jsonl ┼─▶ tools/aufnahme.py plan ─▶ Rohplan ─▶ tools/plan_bauen.py (Claude, einmal je Mission)
 missions.json  ─┘                                              │  + Review durch Matthias / Claude Code
                                                                ▼
                                                  plans/<skript>.json  (im Repo, versioniert)
                                                                │ install.sh kopiert in den GTA-Ordner
                                                                ▼
 GTA V + Mod:  PlanRunner (neu, C++)  ── führt Schritte aus, nutzt vorhandene Fähigkeiten (goto, Route,
                │                        Verfolgung, enter_vehicle, fight, Hinweise, Zwischensequenz)
                │  state.plan {step, n, kind, sinceProgressS}  /  event plan_stuck, plan_step, plan_done
                ▼
 Studio-Host:   PlanWatcher (neu)  ── normal: nur zusehen, Stimme auslösen
                │  plan_stuck ─▶ Rescue (bestehender Decider + SkillRegistry, Claude Haiku)
                │                ─▶ plan.skip / plan.retry_step / goto / fight / flee / Mission neu starten
                ▼
                VoiceBank (neu) ── Ereignis → zufällige vorgefertigte Zeile, Cooldowns, keine Wiederholung
                                   KI-Satz nur bei Zuschauer-Eingriff, Rettung oder seltener Würze (Budget)
```

### 1. Missionsplan-Format (`plans/<skript>.json`)

Ein Plan ist eine Liste von Schritten mit **Auslöser** und **Aktion**, keine Tastenfolge. Der Runner ordnet sich
über das Missionsziel des Spiels neu ein (Blip-Position, Art, Hilfetext), nicht über die Uhr. Damit verträgt er
Abweichungen: Tod und Checkpoint, anders geparktes Auto, andere Ampeln.

```json
{ "script": "armenian1", "name": "Franklin and Lamar", "character": "franklin", "version": 1,
  "source": { "recording": "2026-12-09.jsonl", "attempt": 2 },
  "steps": [
    { "id": "s1", "when": { "objective": "vehicle", "near": [-60, -1100, 26], "r": 40 },
      "do": "enter_vehicle", "model": "rapidgt" },
    { "id": "s2", "when": { "objective": "person", "model": "lamar" },
      "do": "follow", "target": "objective", "gapM": [15, 40], "style": "reckless",
      "route": [[...], [...]], "notes": "Im Filmstudio den Aliens ausweichen" },
    { "id": "s3", "when": { "wanted": ">0" }, "do": "lose_wanted", "style": "careful" },
    { "id": "s4", "when": { "objective": "marker", "near": [-30, -1090, 26], "r": 30 },
      "do": "goto", "target": "objective", "stopInMarker": true }
  ],
  "rescue": { "maxStuckS": 45, "maxDeathsPerStep": 2, "hints": ["Auto nicht zerstören", "Lamar nicht abhängen"] } }
```

Aktionen (Ausbau nach Bedarf, jede einzeln getestet): `goto` (Route aus der Aufnahme als Wegpunkte, Ziel
`objective` oder Position), `enter_vehicle`, `exit_vehicle`, `follow` (Abstand halten), `chase` (Ziel einholen,
rammen), `fight` (mit `cover`, `stealth`), `wait` (Dialog, Zwischensequenz, Hilfetext), `hint` (bestehende
`mission.hint`-Aktionen: klettern, schleichen, absetzen …), `lose_wanted`, `special` (benannte Sonderfälle im Mod
wie heute die Jimmy-Verfolgung in Vater & Sohn).

### 2. Pläne bauen

1. `tools/aufnahme.py plan <skript>` (gibt es) liefert den Rohplan aus dem besten Versuch: Ziele, Routen,
   Fahrzeuge, Kämpfe, Zwischensequenzen, Hilfetexte.
2. Neu `tools/plan_bauen.py <skript>`: ein Claude-Aufruf (einmal je Mission, nicht live) macht daraus einen
   Plan im Format oben. Eingaben: Rohplan, Missionsanweisungen aus `dialogues.jsonl`, Spickzettel aus
   `missions.json`, mehrere Versuche, wenn vorhanden (wo Matthias gestorben ist = Falle).
3. Prüfung ohne Spiel: Schema-Test in CI, plus ein Trockenlauf, der die Aufnahme abspielt und zeigt, dass jeder
   Schritt seinen Auslöser findet.
4. Der Plan landet als Commit im Repo. Was Viktor im Spiel daran scheitern lässt, wird im Plan oder im Mod
   korrigiert, nicht im Prompt.

### 3. PlanRunner im Mod

- Neues Modul `plan.cpp` neben `game.cpp`. Lädt beim `mission_started` den Plan zum Skriptnamen (die
  Skriptnamen-Erkennung aus dem Recorder wird dafür wiederverwendet).
- Jede Sekunde: aktuellen Schritt prüfen, ggf. per Auslöser vor- oder zurückspringen, Aktion ausführen mit den
  vorhandenen Bausteinen aus `missionDefault`/`applyTask` (Fahren entlang GPS/Route, Verfolgen, Kampf, Schleichen).
- **Entscheidung 9.12. (Matthias): Viktor spielt nur Story-Missionen mit Plan.** `goto next_mission` fährt nur zu
  Missionen, für die ein Plan da ist; sonst fährt Viktor frei herum, bis Matthias die nächste aufgenommen hat.
  Gerät er trotzdem in eine Mission ohne Plan, bricht er sie ab (Pausenmenü, Mission beenden) bzw. lässt sie
  scheitern. `missionDefault` bleibt nur als Baukasten.
- Fortschritt messen: Abstand zum Schrittziel nimmt ab, Schritt wechselt, Ziel-Blip wechselt. Kein Fortschritt
  `maxStuckS` lang, zweiter Tod im selben Schritt oder Lage passt zu keinem Schritt → Ereignis `plan_stuck`
  (Schritt, Grund, Lage). Der Mod versucht zuerst selbst einen festen Ablauf (zurücksetzen, Route neu, Schritt
  wiederholen), erst dann meldet er.
- Neue Befehle: `plan.skip`, `plan.retry_step`, `plan.goto_step <id>`, `plan.off` (allgemeines Verhalten).

### 4. Studio-Host: vom Entscheidungs-Loop zur Rettung

- `PlayerAgent` entscheidet **nicht mehr alle 30 s**. Normalbetrieb: kein Claude-Aufruf. Das löst nebenbei das
  offene „Commitment“ aus Phase 2.
- Neu `PlanWatcher`: hört auf `plan_*`-Ereignisse, schreibt das Journal, stößt die Stimme an.
- Rettung bei `plan_stuck` (und bei Lagen ohne Plan, die 60 s nichts bewegen): der **bestehende Decider** mit
  `SkillRegistry`-Vorbedingungen, Claude Haiku, strukturiertes JSON, Fallback Regeln. Neu im Optionsraum: die
  `plan.*`-Befehle; im Prompt: der hängende Schritt, seine Notizen, die Fallen aus dem Plan. Nach drei
  erfolglosen Rettungen: Mission neu starten (`MissionRetry`, gibt es).
- `decisions.jsonl` und `incidents.jsonl` bleiben und bekommen `plan`/`step` dazu. Die stündliche Auswertung
  zählt dann „Schritt X von Mission Y hängt“ statt Skill-Fehler, und ihre Auto-Fixes gehen an Plan und Mod.

### 5. Stimme: VoiceBank

- `studio/GtaStream.Studio/Voice/lines/viktor.json`: Ereignis → 6–10 Varianten, deutsch, Franklin-Ton
  (Straßenslang wie im heutigen System-Prompt). Ca. 40 Ereignisse, also rund 300 Zeilen, z. B. `mission_start`,
  `mission_passed`, `mission_failed`, `died`, `wanted_up`, `wanted_lost`, `crash`, `big_air`, `cutscene_skip`,
  `long_drive`, `fight_start`, `fight_won`, `low_health`, `plan_stuck` („Digga, wo soll ich hier hin?“), je
  Zuschauer-Effekt eine eigene Gruppe (Reifen, Kopfgeldjäger, Mond-Schwerkraft …).
- Dazu **je Mission** ein paar Sätze zum Start und zum Abschluss, aus dem Missionsinhalt geschrieben (kommen mit
  dem Plan, auch vorgefertigt).
- Erzeugen: `tools/stimme.py` schreibt die Zeilen per Claude aus den Franklin-, Michael- und Trevor-Dialogen
  (`tools/aufnahme.py dialoge`), Matthias liest drüber, dann einmal ElevenLabs (voice_id m7FF0IJ09khNYsNZ0PKQ)
  → `voice/viktor/<hash>.mp3`. Nur neue oder geänderte Zeilen kosten Credits.
- Abspielen: zufällige Variante, nicht dieselbe zweimal in Folge, Cooldown je Ereignis und gesamt (z. B. 20 s),
  Lautstärke-Ducking wie heute über das Overlay.
- KI-Sätze (live, ElevenLabs on demand): Zuschauer-Eingriff mit Namen des Zuschauers, Rettung, und höchstens
  ein freier Satz alle ~5 Minuten als Würze. Budget-Grenze im `CostMeter`.

## Was aus dem Entscheidungskern bleibt

| Teil | Zukunft |
|---|---|
| `Situation.cs`, `SkillRegistry.cs`, `Decider.cs` | bleiben, aber nur für die Rettung |
| `ClaudePlayerBrain` | wird Rettungs-Gehirn; Sprachzeile nur noch, wenn ein KI-Satz fällig ist |
| `RulePlayerBrain` | bleibt Fallback |
| `DecisionLog`, `IncidentLog`, `schuld.py`, stündliche Auswertung | bleiben, um Plan-Schritte erweitert |
| `missions.json` (Spickzettel) | Eingabe für `plan_bauen.py`, Hinweise im Rettungs-Prompt |
| 30-s-Entscheidungs-Loop im `PlayerAgent` | entfällt |
| Phasen 3–5 (Lektionen, Reflector, Replay) | entfallen; Gelerntes landet direkt im Plan |
| `missionDefault` im Mod inkl. Sonderfälle | bleibt als Verhalten ohne Plan und als Baukasten |

## Reihenfolge

1. **Planformat + `plan_bauen.py`** mit Schema-Test und Trockenlauf gegen eine echte Aufnahme. Pilot: die erste
   Mission, die Matthias aufgenommen hat (vermutlich „Franklin and Lamar“ / „Repossession“).
2. **PlanRunner im Mod** mit den Aktionen, die der Pilot braucht, plus `plan_stuck`. Test im Spiel: Viktor spielt
   den Pilot ohne Claude durch.
3. **Studio: Loop abschalten, PlanWatcher + Rettung.** Ab hier spielt Viktor die geplanten Missionen
   deterministisch, alles andere wie heute.
4. **VoiceBank**: Zeilen schreiben, Matthias liest drüber, einmal vertonen, Abspielen mit Cooldowns. Kann
   parallel zu 2–3 laufen, sobald genug Dialoge mitgeloggt sind.
5. **Weitere Missionen** im Takt von Matthias' Durchspielen: je Mission Plan bauen, Trockenlauf, einmal im Spiel.
   Neue Aktionen im Runner nur, wenn eine Mission sie braucht.

Fertig heißt je Mission: Viktor besteht sie dreimal hintereinander ohne Rettung.

## Offen / zu klären

- Welche Missionen liegen schon als Aufnahme vor (mit Untertiteln in `dialogues.jsonl`)? Davon hängt der Pilot ab.
- MP3s der Stimme ins Repo (einige MB, reproduzierbar, Credits nur einmal) oder nur lokal auf dem Z440?
