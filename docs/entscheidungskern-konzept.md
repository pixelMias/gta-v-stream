# Konzept: Lernender Entscheidungskern für den GTA-V-Agenten

> **Für Claude Code:** Dieses Dokument beschreibt, *was* gebaut werden soll und *warum*. Sieh dir zuerst die bestehende Repo-Struktur an (Sprache, Mod-Bridge, wie der Agent heute entscheidet, wie Skills umgesetzt sind) und passe Dateipfade, Sprache und Namen daran an. Baue in den unten genannten Phasen, jede Phase mit Tests, und committe pro Phase.

## Umsetzung im Repo (Stand Phase 1, 4.12.2026)

- Sprache C#, Studio-Host: `studio/GtaStream.Studio/Player/`. Statt `agent/` gelten diese Pfade; Tests in
  `studio/GtaStream.Studio.Tests` (xUnit, `cd studio && dotnet test`).
- LLM: Claude Haiku über das Anthropic-SDK (`ClaudePlayerBrain`), kein lokaler Server. Structured Outputs mit
  JSON-Schema: `command.cmd` ist ein enum der gerade verfügbaren Skills, `place` ein enum der erlaubten Orte.
- Skills = Mod-Befehle aus `hello.commands` (siehe `docs/mod-protokoll.md`), Fallback `none` (der Mod macht weiter bzw.
  folgt der Mission). `exit_vehicle` ist bewusst nicht registriert.
- `Situation.cs` (strukturierter Zustand + Tags; `road:*` entfällt, der Mod liefert keinen Straßentyp),
  `SkillRegistry.cs` (Vorbedingungen, früher nachträglich in `PlayerLimits.Sanitize`), `Decider.cs`
  (LLM → ein Retry mit Fehler → `RulePlayerBrain` → `none`; Timeout 8 s ohne Retry).
- Abweichung zu 3.3 Schritt 2: Derselbe Aufruf liefert auch Gedanke und Sprachzeile. Bei genau einer Option steht der
  Skill ohne LLM fest (`source only_option`); Claude wird nur gerufen, wenn eine Sprachzeile fällig ist, mit einem
  Schema ohne `command`.
- `source` ∈ `llm`, `llm_retry`, `rules`, `only_option`, `fallback`.

## Stand Phase 2, erster Teil (6.12.2026)

- Entscheidungslog `decisions.jsonl` im Repo-Ordner (gitignored, `GTASTREAM_DECISIONS` = Pfad oder `off`),
  geschrieben von `Player/DecisionLog.cs`: pro Entscheidung `type: decision` mit `id`, Anlass, Modus, Tags, Lage,
  Optionen (inkl. `none`), Orten, `source`, Befehl, Gedanke; bei gesendetem Befehl `task` (Mod-ID), `accepted`,
  ggf. `rejected`; `sent: same_as_running`, wenn der gleiche Befehl schon lief; `dropped`, wenn das Sicherheitsnetz
  einen Befehl verwarf. Das Ergebnis kommt als eigene Zeile `type: outcome` mit `of` = Entscheidungs-ID und dem
  `status` aus dem Mod-`result` (`done`, `failed`, `cancelled`, `replaced`) oder `rejected`. Die Datei wird nur
  angehängt, nie umgeschrieben.
- Das Lernjournal `incidents.jsonl` verweist mit `decision` auf die letzte Entscheidung und sagt mit `ownTask`, ob
  gerade ein Befehl von Viktor lief. Es gibt also ein Log für Entscheidungen und eins für Fehlschläge, verbunden
  über die ID, statt zwei getrennter Wahrheiten.
- `blame` (3.5) zunächst ohne LLM, als Auszählung: `tools/schuld.py` ordnet jeden Journal-Eintrag `entscheidung`,
  `skill`, `umgebung` oder `mensch` zu (Regeln im Kopf des Skripts; alte Einträge über `task`/`lastDecision`) und
  zeigt aus dem Entscheidungslog Quellen, Zahl der echten Optionen, Ausgänge und vom Mod abgelehnte Befehle.
  Ziel: entscheiden, ob Phase 3 bis 5 (Lektionen, Reflector, Replay) sich lohnen oder die Arbeit in den Mod gehört.
- Noch offen aus Phase 2: Commitment (neu entscheiden nur bei Skill-Ende oder Trigger), der Agent entscheidet weiter
  alle 30 s.

---

## 1. Problem

- Das Modell im Spiel trifft schlechte Entscheidungen.
- Fehler, die in früheren Sessions schon „gelernt“ wurden, passieren wieder.

**Ursachen (Annahme):**
1. Das Modell sieht Optionen, die in der aktuellen Situation gar nicht sinnvoll oder möglich sind.
2. Gelerntes liegt als Fließtext vor (oder nur im Kontext einer Session) und wird überlesen oder geht verloren.
3. Es gibt keinen Weg zu prüfen, ob eine Änderung die Entscheidungen besser oder schlechter macht, ohne das Spiel zu starten.

## 2. Leitprinzipien

1. **Eingeschränkte Auswahl:** Das Modell wählt nur aus Skills, deren Vorbedingungen *jetzt* erfüllt sind. Die meisten schlechten Entscheidungen sind Optionen, die es gar nicht hätte sehen dürfen.
2. **Strukturiert rein, strukturiert raus:** Zustand als kompaktes JSON, Antwort als striktes JSON mit festem Schema.
3. **Gelerntes wird persistent und gezielt eingespielt:** Lektionen liegen in einer Datei im Repo. In den Prompt kommen nur die 2–3, die zur aktuellen Situation passen.
4. **Eskalation von Text zu Code:** Eine Lektion, die wiederholt verletzt wird, wird zu einem harten Guard (Vorbedingung im Skill) plus Regressionstest. *Eine Lektion gilt erst als gelernt, wenn sie Code ist.*
5. **Alles wird geloggt:** Jede Entscheidung mit Zustand, Optionen, verwendeten Lektionen und Ergebnis.
6. **Testbar ohne GTA:** Geloggte Entscheidungssituationen werden zu Replay-Tests, die nur das Modell aufrufen.

## 3. Architektur

```
 GTA V + Mod  ──state/events──▶  Agent-Loop  ──decide()──▶  Decider
     ▲                              │                         │
     └──────── skill ausführen ─────┘          ┌──────────────┼──────────────┐
                                               ▼              ▼              ▼
                                        SkillRegistry   LessonStore     LLM-Client
                                        (Vorbedingungen) (lessons.jsonl) (lokales Modell)
                                               │              ▲
                         Episode fehlgeschlagen│              │
                                               ▼              │
                                           Reflector ─────────┘
                                               │ (Lektion ≥ N× verletzt)
                                               ▼
                                        guards_todo.md  ──▶  Claude Code baut Guard + Test
```

### 3.1 Situation-Tags

Eine Funktion leitet aus dem Spielzustand wenige, stabile Tags ab. Über diese Tags werden Lektionen gefunden.

Beispiele (an das tatsächliche State-JSON des Mods anpassen):

| Tag | Bedingung |
|---|---|
| `in_vehicle` / `on_foot` | Spieler im Fahrzeug oder nicht |
| `wanted` / `not_wanted` | Wanted-Level > 0 |
| `wanted_high` | Wanted-Level ≥ 3 |
| `low_health` | Gesundheit < 40 % |
| `fast` | Geschwindigkeit > 60 km/h |
| `vehicle_damaged` | Fahrzeugschaden > 60 % |
| `road:<typ>` | highway, city, offroad … |
| `goal:<typ>` | reach_location, escape … |

**Regel:** lieber wenige, grobe Tags als viele feine. Zu feine Tags führen dazu, dass Lektionen nie wieder passen.

### 3.2 SkillRegistry

Jeder Skill hat:

- `name`, `description` (ein Satz, für das Modell)
- `params` (Name → Beschreibung)
- `precondition(state) -> bool`
- optional `tags`

`available(state)` liefert nur Skills mit erfüllter Vorbedingung. Eine Vorbedingung, die eine Exception wirft, heißt: Skill nicht verfügbar.

Es gibt genau einen **Fallback-Skill** (z. B. `wait` oder `continue_current`), der immer verfügbar ist.

### 3.3 Decider

Ablauf von `decide(state, goal)`:

1. Verfügbare Skills ermitteln.
2. Keine Option → Fallback. Genau eine Option → diese, **ohne** LLM-Aufruf.
3. Passende Lektionen holen (siehe 3.4).
4. Prompt bauen: Ziel, Zustand (JSON), verfügbare Skills, Lektionen.
5. LLM mit JSON-Schema aufrufen. Das Feld `skill` ist ein `enum` der verfügbaren Skill-Namen (Constrained Decoding, wenn der lokale Server es unterstützt).
6. Antwort validieren. Ungültig → **ein** Retry mit Hinweis auf den Fehler. Immer noch ungültig → Fallback.
7. Entscheidung loggen (siehe 4.2).

Antwortschema:

```json
{ "skill": "<einer der verfügbaren Namen>", "args": { }, "reason": "<ein Satz>" }
```

**Commitment:** Ein gewählter Skill läuft, bis er fertig ist, fehlschlägt oder ein Timeout erreicht. Neu entschieden wird nur bei Skill-Ende oder bei definierten Ereignissen (z. B. Wanted-Level steigt, Gesundheit fällt stark, Fahrzeug zerstört). Kein Entscheiden in jedem Tick: Das verhindert Hin-und-her-Springen.

### 3.4 LessonStore

Datei `agent/memory/lessons.jsonl`, eine Lektion pro Zeile:

```json
{
  "id": "exit_vehicle|fast,in_vehicle,road:highway",
  "tags": ["fast", "in_vehicle", "road:highway"],
  "situation": "Auf der Autobahn bei hoher Geschwindigkeit",
  "wrong": "exit_vehicle",
  "right": "drive_to: erst Ausfahrt nehmen und anhalten",
  "why": "Figur wurde beim Aussteigen überfahren",
  "hits": 1,
  "created": 1764800000,
  "guard_requested": false
}
```

- **Schlüssel** = `wrong` + sortierte Tags. Gleicher Schlüssel → `hits` erhöhen statt Duplikat anlegen.
- **Abruf** (`relevant(tags, option_names, k=3)`):
  - nur Lektionen, deren `wrong`-Skill gerade wählbar ist
  - nur Lektionen, deren Tags alle in den aktuellen Situation-Tags enthalten sind
  - Sortierung: spezifischste zuerst (mehr Tags), dann nach `hits`
  - maximal 3
- **Eskalation:** Erreicht `hits` die Schwelle (Standard 3) und ist noch kein Guard angefordert, wird ein Eintrag an `agent/memory/guards_todo.md` angehängt und `guard_requested = true` gesetzt.
- Schreiben atomar (temporäre Datei, dann umbenennen).

### 3.5 Reflector

Wird nach einer fehlgeschlagenen Episode bzw. einem fehlgeschlagenen Skill aufgerufen.

- **Eingabe:** der Log-Eintrag der Entscheidung und das Ergebnis (`success`, `reason`, relevante Events).
- **LLM-Aufruf** mit Schema `{situation, wrong, right, why}`; `situation` maximal 12 Wörter, keine Koordinaten.
- **Wichtig:** `wrong` und `tags` werden **nicht** vom Modell übernommen, sondern aus dem Log-Eintrag (tatsächlich gewählter Skill, tatsächliche Tags). Das Modell formuliert nur Situation, Alternative und Begründung.
- Ergebnis über `LessonStore.add()` speichern.
- Nicht jeder Fehlschlag ist eine schlechte Entscheidung (z. B. Skill-Bug, Zufall im Verkehr). Die Ursache aus dem Ergebnis mitgeben, damit das Modell das unterscheiden kann. Optional ein Feld `"blame": "decision" | "skill" | "environment"` ins Schema aufnehmen und nur bei `decision` eine Lektion speichern; bei `skill` einen Eintrag in `agent/memory/skill_bugs.md` schreiben.

### 3.6 guards_todo.md (Brücke zu Claude Code)

Jeder Eintrag enthält:

- betroffener Skill
- Situation-Tags und Beschreibung
- was stattdessen richtig ist und warum
- Aufgabe: Vorbedingung des Skills so erweitern, dass er in dieser Situation nicht mehr wählbar ist, **und** einen Replay-Test plus (wenn möglich) ein Spielszenario anlegen

Nach Umsetzung: Eintrag als erledigt markieren. Die Lektion kann im Store bleiben, wird aber durch den Guard ohnehin nicht mehr eingespielt, weil der Skill in dieser Situation nicht mehr wählbar ist.

## 4. Datenformate

### 4.1 State (vom Mod)

Kompaktes JSON, nur entscheidungsrelevante Felder. Beispiel:

```json
{
  "in_vehicle": true,
  "speed_kmh": 95,
  "vehicle_damage": 0.2,
  "health": 80,
  "wanted": 0,
  "road_type": "highway",
  "goal_type": "reach_location",
  "distance_to_goal_m": 1200,
  "nearby": { "police": 0, "hostiles": 0 }
}
```

Keine Rohdaten wie lange Entity-Listen oder Koordinaten-Arrays an das Modell geben: Das verschlechtert die Entscheidungen kleiner Modelle deutlich.

### 4.2 Entscheidungslog

`agent/logs/decisions.jsonl`, pro Entscheidung:

```json
{
  "ts": 1764800000.0,
  "episode_id": "…",
  "goal": "Fahre zum Flughafen",
  "state": { },
  "tags": ["fast", "in_vehicle", "road:highway"],
  "options": ["drive_to", "exit_vehicle", "wait"],
  "decision": { "skill": "drive_to", "args": { }, "reason": "…", "lessons_used": ["…"], "source": "llm" },
  "outcome": null
}
```

`source` ∈ `llm`, `llm_retry`, `only_option`, `fallback`. Das `outcome` wird nachgetragen bzw. per `episode_id` zugeordnet, sobald der Skill endet.

### 4.3 Replay-Testfälle

`agent/tests/decision_cases.jsonl`:

```json
{
  "name": "nicht auf der Autobahn aussteigen",
  "goal": "Erreiche den Flughafen",
  "state": { },
  "expect_any": ["drive_to"],
  "forbid": ["exit_vehicle"]
}
```

## 5. Replay-Tests (Entscheidungsqualität ohne GTA)

- Ein Runner lädt alle Fälle, ruft `decide()` auf und prüft `expect_any` / `forbid`.
- Ausgabe: bestanden/gesamt plus pro Fall gewählter Skill und Begründung.
- Da das Modell nicht deterministisch ist: jeden Fall **3×** laufen lassen; bestanden nur bei 3/3 (oder konfigurierbar 2/3). Temperatur niedrig (0,2).
- **Neue Fälle entstehen aus:**
  - jedem Guard-Eintrag (Pflicht)
  - fehlgeschlagenen Entscheidungen aus dem Log (Werkzeug: Log-Eintrag → Testfall konvertieren, `forbid` = gewählter Skill)
- Der Replay-Runner ist der schnelle Check nach jeder Änderung an Prompt, Tags, Skills oder Modell. Das Spiel wird nur für die echte Szenario-Suite gebraucht.

## 6. LLM-Anbindung

- OpenAI-kompatible Chat-Completions-API (lokaler Server: llama.cpp, vLLM oder Ollama, je nachdem, was im Repo schon verwendet wird).
- `response_format` mit JSON-Schema verwenden, wenn der Server es unterstützt; sonst JSON aus dem Text extrahieren (auch aus Code-Fences) und trotzdem validieren.
- Konfigurierbar: Basis-URL, Modellname, Timeout, Temperatur, max. Tokens.
- Timeout oder Fehler darf den Agenten nie blockieren → Fallback-Skill.

## 7. Konfiguration

Eine Konfigurationsdatei (bestehendes Format im Repo verwenden), mindestens:

- LLM: URL, Modell, Timeout, Temperatur
- Lessons: Pfad, max. Lektionen im Prompt (3), Guard-Schwelle (3)
- Pfade für Logs, `guards_todo.md`, Testfälle
- Liste der Ereignisse, die eine neue Entscheidung auslösen

## 8. Umsetzungsphasen

**Phase 1: Grundgerüst**
- Situation-Tags, SkillRegistry mit Vorbedingungen, Decider mit Schema, Validierung, Retry, Fallback
- Bestehende Skills in die Registry überführen; für jeden eine sinnvolle Vorbedingung
- Unit-Tests mit einem Fake-LLM (kein echtes Modell nötig)

**Phase 2: Logging und Commitment**
- Entscheidungslog inkl. `outcome`
- Commitment-Logik im Agent-Loop: neu entscheiden nur bei Skill-Ende oder Trigger-Ereignis

**Phase 3: Lektionen**
- LessonStore (Speichern, Deduplizieren, Abruf, Eskalation)
- Lektionen im Prompt
- Unit-Tests: Abruf-Filter, Dedupe, Eskalation schreibt `guards_todo.md` genau einmal

**Phase 4: Reflexion**
- Reflector nach Fehlschlag; `wrong`/`tags` aus dem Log, nicht vom Modell
- Optional `blame`-Klassifikation

**Phase 5: Replay-Tests**
- Runner mit Mehrfachdurchlauf
- Werkzeug „Log-Eintrag → Testfall“
- Startset: 10–20 Fälle aus bekannten Fehlern

**Phase 6: Workflow für Claude Code**
- In `CLAUDE.md` (kurz) aufnehmen:
  - Nach Änderungen an Decider, Prompt, Tags oder Skills immer den Replay-Runner laufen lassen.
  - Offene Einträge in `guards_todo.md` haben Vorrang: Guard bauen, Testfall anlegen, Eintrag abhaken.
- Optional: Stop-Hook, der den Replay-Runner ausführt und bei Rückschritt das „fertig“ blockiert.

## 9. Abnahmekriterien

- Das Modell kann nie einen Skill wählen, dessen Vorbedingung nicht erfüllt ist (Test mit Fake-LLM, das einen ungültigen Skill liefert → Retry → Fallback).
- Bei genau einer Option wird das LLM nicht aufgerufen.
- Eine Lektion erscheint im Prompt nur, wenn ihr Skill wählbar ist und alle ihre Tags zutreffen; nie mehr als 3.
- Dieselbe Lektion dreimal hinzugefügt → `hits = 3`, genau ein Eintrag in `guards_todo.md`.
- Lektionen überleben einen Neustart des Agenten.
- Der Replay-Runner läuft ohne GTA und liefert eine Erfolgsquote.
- LLM-Timeout führt zum Fallback, nicht zum Hängen.

## 10. Nicht Teil dieses Konzepts

- Training oder Fine-Tuning eines Modells
- Low-Level-Steuerung (Fahren, Zielen): bleibt in deterministischen Skills im Mod
- Die Szenario-Suite im Spiel selbst (Startzustand setzen, Erfolgskriterien messen). Sie ergänzt die Replay-Tests und sollte als eigener Schritt folgen.
