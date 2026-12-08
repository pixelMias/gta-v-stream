# Mod-Protokoll (Studio-Host ↔ GtaStream.asi), Version 1

Der Mod `GtaStream.asi` läuft im GTA-Prozess (Script Hook V, ASI-Loader `dinput8.dll`) und ist der einzige
spielspezifische Teil. Er öffnet einen WebSocket **nur auf diesem Rechner**:

```
ws://127.0.0.1:7777/agent
```

Der Studio-Host verbindet sich als Client und versucht es von selbst weiter, wenn das Spiel noch nicht läuft oder
abstürzt. Ein neuer Client ersetzt den alten. Natives laufen nur im Skript-Thread des Mods, das Netz in einem eigenen
Thread.

## Umschlag

Jede Nachricht ist ein JSON-Objekt:

```json
{ "v": 1, "type": "state", "id": "m-412", "ts": 1795367000123, "ref": "c-17", "body": { } }
```

`ref` nur bei `ack` und `result` (die `id` des Befehls). Zeiten in ms seit 1970.

## Mod → Studio-Host

| type | Wann | body |
|---|---|---|
| `hello` | nach jedem Verbinden und nach jedem Skript-Neustart (Spielstand geladen) | `game`, `adapter`, `gameVersion`, `commands`, `effects`, `requires` (z. B. `{"tyre_burst":["in_vehicle"]}`), `places` (`[{id,name}]`), `modes` |
| `state` | 2-mal pro Sekunde | siehe unten |
| `event` | sofort | `name`, `data` |
| `ack` | sofort auf `command` | `accepted`, `reason?` |
| `result` | wenn der Befehl endet | `status` (`done`, `failed`, `cancelled`, `replaced`), `reason?` |
| `pong` | auf `ping` | – |

```json
{ "player": { "pos": [-1034.2, -2733.1, 13.8], "heading": 112, "speedKmh": 87, "health": 0.64, "armor": 0.2,
              "wanted": 2, "inVehicle": true, "dead": false, "character": "franklin", "playTimeMin": 1234 },
  "vehicle": { "model": "Buffalo", "damage": 0.35 },
  "world": { "area": "Flughafen", "street": "New Empire Way", "time": "22:41", "weather": "rain" },
  "flags": { "cutscene": false, "loading": false, "mission": true, "paused": false },
  "mode": "autopilot",
  "effects": [ { "id": "c-21", "effect": "moon_gravity", "endsInMs": 23000 } ],
  "task": { "id": "c-17", "cmd": "goto", "place": "pier", "distM": 1300 } }
```

`player.playTimeMin`: gesamte Story-Spielzeit in Minuten aus den Spielstatistiken (`TOTAL_PLAYING_TIME`, sonst Summe `SP0/1/2_TOTAL_PLAYING_TIME`; fehlt, wenn keine lesbar). `nextMission` (`distM`): im freien Spiel der nächste Story-Missionsstart in der Farbe der gespielten Figur (42 Michael, 43 Franklin, 44 Trevor; ohne Fragezeichen-Nebenmissionen), Ziel von `goto next_mission`. Dazu `world.indoors` (in einem Gebäude) und `objective` (`kind` `marker`/`vehicle`/`person`, `distM`, `route`): das
Missionsziel, wie die Karte es zeigt (Blip mit GPS-Route, sonst gelb, blau, grün; nächstes zuerst). Bei `person`
zusätzlich `hostile` (roter Blip oder greift die Figur an; sonst ein Begleiter wie Lamar) und `armed` (trägt eine
Schusswaffe). `player.stealth`: der Mod schleicht sich gerade an ein unbewaffnetes Ziel an oder das Spiel verlangt
Schleichen (`mission.hint sneak`); kommt das Anschleichen 20 s keinen Meter näher, lässt er das Ziel 90 s in Ruhe. `player.armed` (eine
Schusswaffe im Inventar, nicht nur in der Hand) und `player.inCombat` (die Figur kämpft gerade). In einer Mission läuft
`fight` über den gezielten Kampf gegen den nächsten Gegner und endet nach 3 s mit `no_enemy`, wenn keiner da ist.
`vehicle`, `task` und `objective` sind `null`, wenn es nichts gibt. `area`, `street` und Fahrzeugnamen kommen in der Sprache des Spiels.

### Ereignisse

`died`, `busted`, `wanted_changed` (`from`, `to`), `low_health` (unter 30 %), `attacked` (höchstens alle 10 s),
`vehicle_entered` / `vehicle_exited` (`model`), `cutscene_started` / `cutscene_ended`, `mission_started` /
`mission_ended`, `character_switched` (`character`), `big_air` (`seconds`, Auto länger als 1,5 s in der Luft),
`arrived` (`ref`, `place`), `task_failed` (`ref`, `cmd`, `reason`), `stuck` (15 s ohne Bewegung trotz Fahrbefehl;
der Mod versucht es einmal neu, beim zweiten Mal scheitert der Befehl), `effect_started` (`ref`, `effect`, `viewer`,
`strength`), `effect_ended` (`ref`, `effect`, `why`), `mode_changed` (`from`, `mode`, `reason`: `input`, `recording`,
`hotkey`, `studio`).

## Studio-Host → Mod

`command` mit `body.cmd`, sonst `ping`.

### Befehle des KI-Spielers

Nur im Modus `autopilot`, sonst `ack` mit `human_driving` bzw. `director_pause`. Ein neuer Befehl ersetzt den laufenden
(`result` mit `replaced`). Ohne Befehl fährt die Figur weiter oder streift herum (bei Fahndung schneller). In einer
Story-Mission folgt sie stattdessen dem Missionsziel: in das blau markierte Auto steigen, sonst zum Ziel fahren oder
laufen; ohne Ziel auf der Karte (Dialog, Zwischensequenz) wartet sie.

| cmd | Felder | Ende |
|---|---|---|
| `goto` | `target.place` (Ort-ID aus `hello`, `waypoint` = Wegpunkt auf der Karte, `objective` = Missionsziel; fährt oder läuft es gerade, `ack` mit `objective_moving`: die Verfolgung macht der Mod selbst; in einer Mission im Autopilot mit erkanntem Ziel `mission_default`, weil der Mod dem Ziel ohnehin folgt) oder `target.pos` `[x,y,z]`; `mode` `drive`/`walk`/`run`; `style` `careful`/`normal`/`reckless`; `timeoutS` (Standard 600) | `done` bei Ankunft (+ `arrived`), sonst `failed` |
| `enter_vehicle` | – (das Auto des Missionsziels, sonst das nächste fahrbereite im Umkreis von 80 m) | `done`, wenn sie sitzt |
| `exit_vehicle` | – | `done`, wenn sie draußen ist |
| `wander` | `style`; `timeoutS` (120) | `done` nach Ablauf |
| `flee` | `timeoutS` (60) | `done` nach Ablauf oder wenn die Fahndung weg ist |
| `fight` | `timeoutS` (30) | `done` nach Ablauf oder sobald niemand mehr kämpft (`no_enemy`); außerhalb von Missionen ohne Gegner in 60 m gleich abgelehnt (`no_enemy`) |
| `idle` | `seconds` (2–60) | `done` nach Ablauf |
| `stop` | – | sofort `done`, 10 s keine Standard-Fahrt |

### Effekte und Steuerung

| cmd | Felder | Antwort |
|---|---|---|
| `effect.start` | `effect` (Katalog-ID), `strength` (1–10), `durationMs` (0 = Standard des Effekts), `viewer` | `ack`, dann gleich `result` `done`, sobald der Effekt läuft |
| `effect.stop` | `effect` | Effekt sofort zurücksetzen |
| `effect.stop_all` | – | Notabschaltung: alle Effekte zurück, erzeugte Gegner und Objekte weg |
| `mode.set` | `mode` `autopilot`/`copilot`/`pause` | – |
| `cutscene.skip` | – | laufende Zwischensequenz überspringen (`no_cutscene`, wenn keine läuft) |
| `mission.hint` | `action` (`wait`\|`exit`\|`climb`\|`sneak`\|`detach`\|`takedown`), `seconds` (3–45, Standard 20; `sneak` bis 300) | Hinweis aus der Anweisungszeile unten bzw. dem Hilfe-Kasten oben links (vom Studio gelesen): kurz warten, aussteigen, zum Ziel gehen und dort klettern („über das Auto aufs Dach“), oder schleichen und unbewaffnete Bewohner, die nichts bemerkt haben, in Ruhe lassen, oder ein abgeschlepptes Auto am Ziel absetzen, `takedown` (bis 180 s) wird nur protokolliert. Unbewaffnete mit rotem Blip sind nur Ziele, wenn sie selbst das Missionsziel sind oder angreifen, sonst Leute, die man meidet (die Familie in „Komplikationen“; der Gärtner muss nicht ausgeschaltet werden); nur in einer Story-Mission (`no_mission`), wirkt nur im Autopilot |
| `player.control_on` | – | Notfall: gibt dem Spieler die Steuerung zurück, wenn ein Missionsskript sie nicht mehr freigibt |

Der Modus (autopilot/copilot/pause) steht in `GtaStream.mode` und übersteht so ein Neuladen des Kerns (Datei jünger als 30 min).

Zwischensequenzen, die schon einmal liefen (gemerkt in `GtaStream.seen.txt` im Spielordner, erkannt an Ort und Länge),
überspringt der Mod im Autopilot nach 3 s von selbst und meldet `cutscene_skipped`. Beim ersten Mal sehen die
Zuschauer sie ganz.

Ablehnungsgründe bei `effect.start`: `unsupported`, `not_in_vehicle`, `cutscene`, `paused`, `loading`,
`player_dead`, `player_busted`, `too_many_effects` (höchstens 3 zeitgleich), `too_many_objects` (höchstens 20 erzeugte),
`effect_unavailable`. Derselbe Effekt nochmal verlängert den laufenden und erhöht die Stärke. Der Mod setzt zeitliche
Effekte selbst zurück, auch ohne Studio-Host.

## Übernahme

Lenken, Gas oder Bremse (zu Fuß: Laufen, Springen, Schießen) länger als 1 s schaltet auf `copilot`: der Mod bricht die
Aufgabe der Figur ab, der Mensch fährt. Zurück an die KI geht es nur mit **F9**, nie von selbst (auch nicht nach einem Neustart von GTA). **F9** schaltet zwischen KI
und Mensch, **F10** schaltet die Regie-Pause an und aus. Jeder Wechsel erscheint als Meldung oben links im Spiel.

## Aufnahme beim eigenen Durchspielen

Die Aufnahme ist immer an (seit 8.12.), damit beim Durchspielen nichts fehlt. **F11** schaltet sie aus und wieder an
(oder `record off` / `record on` in `GtaStream.cmd`); „aus“ merkt sich die Datei `GtaStream.recording.off` im
Spielordner. Solange sie läuft, spielt der Mensch: Modus `copilot`, F9 gibt Viktor bewusst das Steuer, die Aufnahme
vermerkt das. **F8** setzt eine Markierung („hier war es schwierig“). `flags.recording` im Zustand sagt es dem
Studio-Host.

Der Mod schreibt eine JSON-Zeile pro Ereignis nach `GtaStream-Aufnahme/<Datum>.jsonl` (Zeitstempel `t`, Art `ev`,
in einer Mission `m` mit dem Skriptnamen): `session`, `mission_start` / `mission_named` / `mission_end` (Ergebnis,
Dauer, Tode, Spielfortschritt), `script_start` / `script_end` (laufende Missionsskripte), `objective` (Art, Position,
GPS-Route, Modell, Blip-Farbe), `vehicle_enter` / `vehicle_exit`, `weapon`, `fight_start` / `fight_end` (Schüsse,
Kills, Gegner, Schaden, Deckung, Zielen), `cutscene_start` / `cutscene_end`, `death`, `busted`, `wanted`,
`character`, `control`, `fade`, `waypoint`, `help`, `phone_ringing`, `call_start` / `call_end`, `mode`, `mark`,
`conversation_start` / `conversation_end` und `speech` (wer gerade spricht: `michael`, `franklin`, `trevor` oder der
Modell-Hash, mit Zeilennummer des Gesprächs), und
Proben `s` (jede Sekunde in Missionen, alle 5 s sonst: Position, Fahrzeug, Tempo, Waffe, Zustand, gedrückte Tasten,
Abstand zum Ziel). Etwa 25 MB für 40 Stunden.

Den Text der Untertitel kann der Mod nicht lesen. Ihn schreibt der Studio-Host im Profil Aufnahme mit
(`studio/host.sh start aufnahme`, beim Anmelden automatisch mit `studio/host.sh autostart on`): kleine Ausschnitte des
Untertitelstreifens, von Claude gelesen, nach `dialogues.jsonl` (Dialoge und Missionsanweisungen, mit Zeit `t`).
Untertitel müssen im Spiel eingeschaltet sein (`session.subtitles`).

Auswertung: `tools/aufnahme.py` (Übersicht je Missionsversuch), `tools/aufnahme.py dialoge [--figur franklin]`
(Dialoge je Mission, Sprecher vom Mod), `tools/aufnahme.py plan <skript>` (Missionsplan aus
dem letzten bestandenen Versuch: Schritte mit Ziel, Route, Fahrzeug, Kampf, Zwischensequenz).

## Bauen und installieren

Die Windows-DLL baut GitHub Actions (`.github/workflows/mod.yml`, MSVC); lokal laufen nur die Tests für JSON und
WebSocket:

```
g++ -std=c++20 -I mod/GtaStream.Mod/src mod/GtaStream.Mod/tests/test_main.cpp -o /tmp/modtests && /tmp/modtests
mod/install.sh            # neuestes .asi von main in den GTA-Ordner
mod/install.sh --remove   # wieder entfernen
```

Schneller zum Testen: `mod/build-local.sh` baut nur den Kern (`GtaStreamCore.dll`) mit mingw-w64 hier und kopiert
ihn ins Spiel, der Lader lädt ihn im laufenden Spiel nach (ca. 15 s statt 2 min über GitHub).

Testbank: eine Datei `GtaStream.cmd` im GTA-Ordner, eine Zeile pro Befehl, wird einmal pro Sekunde gelesen und
gelöscht: `gunmen N M` (N Schützen mit Blipfarbe 49 in M m), `mission on|off` (Kampflogik wie in einer Mission,
Figur bleibt stehen), `aim 0|1` (Kamera aufs Ziel aus/an), `god on|off`, `police off|on`, `arm`, `heal`, `tp x y z`,
`out`, `clear`, `status`. Die Kampf-Spur im Log zählt Schüsse, Treffer und zeigt, was die Sicht blockiert.

Die Natives stehen in `mod/GtaStream.Mod/tools/natives.txt`; `src/natives.h` wird daraus mit der Native-Datenbank von
alloc8or erzeugt (`tools/gen_natives.py`).
